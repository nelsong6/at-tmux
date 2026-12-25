// A function typed in ix's own shell, or asked of a replicant's world by its typed request (calls.h's
// sessions_call_function; ix.md 4.2; kb ix-names-concepts-not-words):
// the shell names the function by its first words and hands it the rest, and the core calls it, on its own thread, as
// a person's command: no line is parsed and nothing is looked up by name as it runs. What it printed is the
// answer, given to the shell to show in its pane; a function that waits for something (`channel wait`) waits in its
// run, and is answered when it goes on, or "gone" as the core ends first.
#include "sessions/calls.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/key_bindings.h"
#include "sessions/registry.h"

#include "platform/thread.h"

// What the asker is told: from the C runtime's heap, as the call may outlive the asker.
struct function_told {
    bool gone;
    bool failed;
    struct buf text;
};

struct function_call {
    const struct sessions_call_function *how;
    struct platform_queue *told;
    bool refused;
    struct error why;
};

enum status sessions_function_find(const str *words, size_t count, size_t *function, struct error *err) {
    const struct lang_command *c = nullptr;
    size_t used = 0;
    char flag = 0;
    if (lang_words_find(words, count, &c, &used, &flag, err) != status_ok) {
        return status_failed;
    }
    if (!sessions_function_named(str_from(c->name), function)) {
        fault("sessions: the language's command %s is not in its own table", c->name);
    }
    return status_ok;
}

// The run's teller, on the core's thread: what the function printed, a line each, and its failure (one stays: a later
// one is the answer), until it has done (or never will) and the answer is sent once. From the C runtime's heap, as the
// answer is.
struct function_teller {
    struct platform_queue *told;
    bool failed;
    struct buf printed;
    struct buf failure;
};

static void function_print(void *ctx, str text) {
    struct function_teller *t = ctx;
    buf_put(&t->printed, text);
    buf_put_byte(&t->printed, '\n');
}

static void function_fail(void *ctx, str text) {
    struct function_teller *t = ctx;
    t->failed = true;
    buf_clear(&t->failure);
    buf_put(&t->failure, text);
}

static void function_done(void *ctx, bool gone) {
    struct function_teller *t = ctx;
    struct function_told told = {.gone = gone, .failed = !gone && t->failed};
    if (told.failed) {
        told.text = t->failure;
        buf_drop(&t->printed);
    } else {
        told.text = t->printed;
        buf_drop(&t->failure);
    }
    if (told.gone) {
        buf_clear(&told.text);
    }
    if (!platform_queue_send(t->told, &told)) {
        buf_drop(&told.text);
    }
    platform_queue_unref(t->told);
    ALLOC_DROP(alloc_heap_runtime(), t, 1);
}

static void function_work(struct sessions_core *core, void *data) {
    struct function_call *c = data;
    const struct sessions_call_function *how = c->how;
    // Its arguments: the typed request given, or the one the language reads from the words after its name.
    struct lang_request *args = nullptr;
    if (how->request != nullptr) {
        args = sessions_request_clone(core->a, how->request);
    } else {
        args = lang_new(core->a, &lang_request_desc);
        if (lang_words_parse(core->a, how->words, how->count, args, &c->why) != status_ok) {
            lang_free(core->a, &lang_request_desc, args);
            c->refused = true;
            return;
        }
    }
    struct sessions_action action;
    if (sessions_action_function(core->a, args, &action, &c->why) != status_ok) {
        c->refused = true;
        return;
    }
    if (how->request != nullptr && action.kind != SESSIONS_ACTION_FUNCTION) {
        sessions_action_drop(core->a, &action);
        error_set(&c->why, "it asks for more than one function");
        c->refused = true;
        return;
    }
    if (how->request == nullptr && (action.kind != SESSIONS_ACTION_FUNCTION || action.function != how->function)) {
        sessions_action_drop(core->a, &action);
        error_set(&c->why, "%s: these words are no call of it", lang_commands[how->function].name);
        c->refused = true;
        return;
    }
    // A person's command, in a run of its own told to the teller; the teller's own reference to the queue, let go
    // once told.
    struct function_teller *t = ALLOC(alloc_heap_runtime(), struct function_teller, 1);
    *t = (struct function_teller){.told = platform_queue_ref(c->told)};
    buf_init(&t->printed, alloc_heap_runtime());
    buf_init(&t->failure, alloc_heap_runtime());
    struct sessions_origin origin = {
        .command = true,
        .has_teller = true,
        .teller = {.print = function_print, .fail = function_fail, .done = function_done, .ctx = t},
    };
    if (how->has_caller) {
        sessions_find_from_pane(core, how->caller, &origin.current);
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    const struct sessions_by was = core->by;
    if (action.kind == SESSIONS_ACTION_FUNCTION) {
        (void)sessions_by_set(core, SESSIONS_BY_COMMAND, PLATFORM_KEYC_NONE,
                              str_from(lang_commands[action.function].name));
    }
    sessions_actions_push(core->a, &actions, action);
    core->typed_in = how->folder;
    sessions_run(core, &origin, &actions);
    core->typed_in = (str){0};
    core->by = was;
}

enum status sessions_call_function(struct sessions_door_line *line, const struct sessions_call_function *how,
                                   struct buf *out, struct sessions_call_error *err) {
    struct function_call c = {.how = how, .told = platform_queue_new(alloc_heap_runtime(), sizeof(struct function_told))};
    enum status st = status_failed;
    struct function_told told = {0};
    bool got = false;
    if (how->request == nullptr && how->function >= lang_command_count) {
        err->kind = sessions_call_failed;
        error_set(&err->error, "no such function");
    } else if (line == nullptr || !sessions_door_line_run(line, function_work, &c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
    } else if (c.refused) {
        err->kind = sessions_call_failed;
        err->error = c.why;
    } else {
        got = platform_queue_recv(c.told, &told);
        if (!got || told.gone) {
            err->kind = sessions_call_no_core;
            error_set(&err->error, "ix's core ended before the function was done");
        } else if (told.failed) {
            err->kind = sessions_call_failed;
            error_set(&err->error, "%.*s", (int)told.text.len, (const char *)told.text.ptr);
        } else {
            buf_put(out, buf_str(&told.text));
            st = status_ok;
        }
    }
    if (got) {
        buf_drop(&told.text);
    }
    platform_queue_unref(c.told);
    return st;
}
