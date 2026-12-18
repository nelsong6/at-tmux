// A picker opened by an app's call (calls_picker.h): picker open's work (commands_menu.c's menu_cmd_picker) without
// an item. The core opens the menu and returns; its close tells a queue the app waits on.
#include "sessions/calls_picker.h"

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/menus.h"
#include "sessions/pane.h"
#include "sessions/server.h"
#include "sessions/world_shell.h"

#include "platform.h"

// What the app is told, through its queue: the text from the C runtime's heap, since the queue may outlive the asker.
struct picker_told {
    bool gone; // the picker went without closing: the core ended
    bool picked;
    uint32_t row;
    bool withdrawn;
    struct buf text;
};

// The open picker's side: the app's queue, referenced until the menu lets it go.
struct picker_waiting {
    struct platform_queue *told;
    bool said;
};

static void picker_send(struct picker_waiting *w, struct picker_told *t) {
    w->said = true;
    if (!platform_queue_send(w->told, t)) buf_drop(&t->text);
}

static void picker_closed(struct sessions_core *core, int32_t status, const struct lang_picker_answer *pick, str out,
                          void *data) {
    (void)core;
    struct picker_waiting *w = data;
    struct picker_told t = {0};
    buf_init(&t.text, alloc_heap_runtime());
    if (pick != nullptr) {
        const uint32_t *r = lang_picker_answer_get_row(pick);
        t.picked = status == 0 && r != nullptr;
        t.row = r != nullptr ? *r : 0;
        t.withdrawn = pick->withdrawn;
        buf_put(&t.text, pick->text);
    } else {
        t.picked = sessions_answer_picker_output(status, out, &t.row, &t.text);
    }
    picker_send(w, &t);
}

static void picker_drop(struct allocator *a, void *data) {
    struct picker_waiting *w = data;
    if (!w->said) {
        struct picker_told t = {.gone = true};
        buf_init(&t.text, alloc_heap_runtime());
        picker_send(w, &t);
    }
    platform_queue_unref(w->told);
    ALLOC_DROP(a, w, 1);
}

struct picker_call {
    // calls.c's calls_done, by its shape: failed, kind and error first.
    bool failed;
    enum sessions_call_failure kind;
    struct error error;
    const struct sessions_call_picker *how;
    struct platform_queue *told;
};

static void picker_fail(struct picker_call *c, enum sessions_call_failure kind, str why) {
    c->failed = true;
    c->kind = kind;
    error_set(&c->error, "%.*s", (int)why.len, why.ptr);
}

static void picker_work(struct sessions_core *core, void *data) {
    struct picker_call *c = data;
    const struct sessions_call_picker *how = c->how;
    const struct sessions_pane *wp = sessions_core_pane(core, how->pane);
    if (wp == nullptr) {
        picker_fail(c, sessions_call_not_found, STR("no such pane to open the picker over"));
        return;
    }
    struct lang_strs args = {(str *)how->args, how->nargs};
    struct sessions_words argv = {0};
    if (!sessions_commands_program_for_capability(core, how->capability, &args, &argv)) {
        struct buf why;
        buf_init(&why, core->a);
        buf_format(&why, "no program has the capability %.*s", (int)how->capability.len, how->capability.ptr);
        picker_fail(c, sessions_call_failed, buf_str(&why));
        buf_drop(&why);
        return;
    }
    size_t argc = argv.count;
    str *words = ALLOC(core->a, str, argc == 0 ? 1 : argc);
    for (size_t i = 0; i < argc; i++) words[i] = buf_str(&argv.words[i]);
    // A role of the world is called by this build's file and its name: the menu is its name's.
    struct buf file;
    buf_init(&file, core->a);
    sessions_shell_file(&file);
    size_t role = argc > 1 && str_eq(words[0], buf_str(&file)) ? 1 : 0;
    buf_drop(&file);
    struct buf cwd;
    buf_init(&cwd, core->a);
    uint32_t session = 0;
    struct sessions_found at;
    sessions_find_from_pane(core, how->pane, &at);
    session = at.session;
    sessions_client_cwd(core, nullptr, at.has_session ? &session : nullptr, &cwd);
    str dir = buf_str(&cwd);
    // Its size is of the pane, as picker open sizes it.
    struct sessions_menus_spec spec = {
        .argv = &words[role],
        .argc = argc - role,
        .cwd = &dir,
        .rows = how->rows,
        .row_count = how->nrows,
        .lines = how->borderless ? VT_BOX_LINES_NONE : VT_BOX_LINES_DEFAULT,
        .sx = wp->sx * 8 / 10,
        .sy = wp->sy * 6 / 10,
    };
    struct picker_waiting *w = ALLOC_ZEROED(core->a, struct picker_waiting, 1);
    w->told = platform_queue_ref(c->told);
    struct sessions_menus_callback cb = {.closed = picker_closed, .drop = picker_drop, .data = w};
    struct error err;
    if (sessions_menus_open_in(core, how->pane, &spec, &cb, &err) != status_ok) {
        // cb was taken: its drop has told the queue "gone", which the failure here outranks.
        picker_fail(c, sessions_call_failed, error_text(&err));
    }
    ALLOC_DROP(core->a, words, argc == 0 ? 1 : argc);
    sessions_words_drop(&argv);
    buf_drop(&cwd);
}

enum status sessions_call_picker(struct sessions_door_line *line, const struct sessions_call_picker *how,
                                 struct sessions_call_picked *out, struct sessions_call_error *err) {
    struct picker_call c = {.how = how, .told = platform_queue_new(alloc_heap_runtime(), sizeof(struct picker_told))};
    *out = (struct sessions_call_picked){0};
    buf_init(&out->text, alloc_heap());
    enum status s = status_ok;
    if (line == nullptr || !sessions_door_line_run(line, picker_work, &c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        s = status_failed;
    } else if (c.failed) {
        err->kind = c.kind;
        err->error = c.error;
        s = status_failed;
    } else {
        // The app waits here, never the core: told once the picker closes, or as the core ends.
        struct picker_told t;
        if (!platform_queue_recv(c.told, &t)) {
            t = (struct picker_told){.gone = true};
            buf_init(&t.text, alloc_heap_runtime());
        }
        if (t.gone) {
            err->kind = sessions_call_no_core;
            error_set(&err->error, "ix's core ended with the picker open");
            s = status_failed;
        } else {
            out->picked = t.picked;
            out->row = t.row;
            out->withdrawn = t.withdrawn;
            buf_put(&out->text, buf_str(&t.text));
        }
        buf_drop(&t.text);
    }
    // A failed open's drop told "gone" into the queue: drained with it.
    struct picker_told left;
    while (platform_queue_try_recv(c.told, &left)) buf_drop(&left.text);
    platform_queue_unref(c.told);
    return s;
}
