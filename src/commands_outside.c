// What the world's processes are and use, and outside open (ORD-817 PR 6, from roles' commands.c;
// kb ordos-records-processes-per-role, c-world-outside-doors). The record is ix/platform's: the
// world's jobs (every process started under a pane or by a program the world started) and what
// each job uses, and every outsider started through its one door (platform_run_outsider). The
// world's apps run as threads of the world's own process, with no process of their own, so they
// aren't listed here.
//
// - `role processes`: every process recorded (-r a holder's name, -p a pid, -t a pane, -R only
//   the running), a line each: its holder and pane, pid and parent, when it started and ended
//   (with its exit) or that it runs, and what it ran. On Linux only what runs now is recorded.
// - `role usage`: a line a job: its CPU time, memory now and at its peak, and how many processes it
//   runs now and has ever run (on Linux memory and processes only now).
// - `outside open`: hands a file, folder or link to the OS (platform_open_outside), never the
//   world's own file, which a role is started from by the role call.
//
// A job's holder is named by its program: the outsider it is (that program's name), else the pane
// it runs in (the role the world's file runs there, or the pane's program's name), else none.
#include "sessions/commands.h"

#include <inttypes.h>

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/format_time.h"
#include "sessions/pane.h"
#include "sessions/query.h"
#include "sessions/registry.h"
#include "sessions/status.h"

#include "platform/core.h"
#include "platform/file.h"
#include "platform/jobs.h"
#include "platform/process.h"
#include "platform/text.h"
#include "platform/thread.h"

// ---- names

void sessions_outside_program_name(str program, struct buf *out) {
    size_t base = 0;
    for (size_t i = 0; i < program.len; i++) {
        if (program.ptr[i] == '/' || program.ptr[i] == '\\') {
            base = i + 1;
        }
    }
    str name = str_slice(program, base, program.len - base);
    if (name.len > 4 && name.ptr[name.len - 4] == '.') {
        bool exe = true;
        for (size_t i = 0; i < 3 && exe; i++) {
            char c = name.ptr[name.len - 3 + i];
            c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
            exe = c == "exe"[i];
        }
        if (exe) {
            name.len -= 4;
        }
    }
    buf_put(out, name);
}

bool sessions_outside_role_of_words(const str *words, size_t count, struct buf *role) {
    if (count == 0 || words[0].len == 0) {
        return false;
    }
    struct buf name;
    buf_init(&name, role->a);
    sessions_outside_program_name(words[0], &name);
    bool named = false;
    if (!platform_is_world_name(buf_str(&name))) {
        buf_put(role, buf_str(&name));
        named = true;
    } else if (count > 1 && words[1].len > 0 && words[1].ptr[0] != '-') {
        // The world's file runs the role its first argument names.
        buf_put(role, words[1]);
        named = true;
    }
    buf_drop(&name);
    return named;
}

bool sessions_outside_is_link(str target) {
    size_t i = str_find(target, STR(":"));
    if (i == target.len || i <= 1) {
        return false;
    }
    for (size_t k = 0; k < i; k++) {
        char c = target.ptr[k];
        bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && c != '+' && c != '-' && c != '.') {
            return false;
        }
    }
    return true;
}

// ---- holders

// The role a pane's program is, appended to role.
static void outside_pane_role(const struct sessions_core *core, uint32_t pane, struct buf *role) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nwords == 0) {
        return;
    }
    struct allocator *a = role->a;
    if (p->nwords == 1) {
        // One command line, its program its first word.
        str first = platform_first_word(buf_str(&p->words[0]));
        (void)sessions_outside_role_of_words(&first, 1, role);
        return;
    }
    str *words = ALLOC(a, str, p->nwords);
    for (size_t i = 0; i < p->nwords; i++) {
        words[i] = buf_str(&p->words[i]);
    }
    (void)sessions_outside_role_of_words(words, p->nwords, role);
    ALLOC_DROP(a, words, p->nwords);
}

// The holder (appended to role) and pane + 1 of a job's program (owner).
static void outside_holder(const struct sessions_core *core, const struct platform_outsider_starts *starts,
                           uint32_t owner, struct buf *role, uint32_t *pane) {
    *pane = 0;
    if (owner == 0) {
        return;
    }
    uint32_t p;
    bool in_pane = sessions_query_pane_of_pid(core, owner, false, &p);
    if (in_pane) {
        *pane = p + 1;
    }
    for (size_t i = starts->len; i > 0; i--) {
        if (starts->items[i - 1].pid == owner) {
            sessions_outside_program_name(buf_str(&starts->items[i - 1].program), role);
            return;
        }
    }
    if (in_pane) {
        outside_pane_role(core, p, role);
    }
}

// A time of day, `%H:%M:%S` in local time, or "?" for none.
static void outside_clock(int64_t ms, struct buf *out) {
    if (ms == 0) {
        buf_put(out, STR("?"));
        return;
    }
    int64_t s = ms / 1000 - (ms % 1000 < 0 ? 1 : 0);
    struct sessions_tm tm = sessions_localtime(s);
    sessions_strftime(STR("%H:%M:%S"), &tm, out);
}

// ---- role processes, role usage

void sessions_outside_processes(struct sessions_core *core, struct allocator *a, const struct lang_role_processes *which,
                                struct lang_processes *out) {
    struct platform_world_processes list;
    platform_jobs_processes(core->a, &list);
    struct platform_outsider_starts starts;
    platform_outsider_starts(core->a, &starts);
    struct buf role;
    buf_init(&role, core->a);
    for (size_t i = 0; i < list.len; i++) {
        const struct platform_world_process *wp = &list.items[i];
        if ((which->has_pid && which->pid != wp->pid) || (which->running && wp->ended)) {
            continue;
        }
        buf_clear(&role);
        uint32_t pane;
        outside_holder(core, &starts, wp->owner, &role, &pane);
        if ((which->role.len > 0 && !str_eq(buf_str(&role), which->role)) ||
            (which->has_pane && pane != which->pane + 1)) {
            continue;
        }
        struct lang_process_record *r = lang_list_push(a, &lang_process_record_desc, &out->processes);
        r->pid = wp->pid;
        r->parent = wp->parent;
        r->image = lang_str_copy(a, buf_str(&wp->image));
        r->command_line = lang_str_copy(a, buf_str(&wp->line));
        r->started = wp->started;
        r->ended = wp->ended_at;
        r->has_exit = wp->ended;
        r->exit = wp->ended ? wp->exit : 0;
        r->role = lang_str_copy(a, buf_str(&role));
        r->has_pane = pane != 0;
        r->pane = pane != 0 ? pane - 1 : 0;
        r->owner = wp->owner;
    }
    buf_drop(&role);
    platform_outsider_starts_drop(&starts);
    platform_world_processes_drop(&list);
}

static enum sessions_cmd_result outside_processes(struct sessions_core *core, struct sessions_sink *sink,
                                                  const struct lang_request *request) {
    const struct lang_role_processes *req = lang_request_get_role_processes(request);
    if (req == nullptr) {
        return SESSIONS_CMD_ERROR;
    }
    struct allocator *a = core->a;
    struct lang_processes *m = lang_new(a, &lang_processes_desc);
    sessions_outside_processes(core, a, req, m);
    struct buf line;
    buf_init(&line, a);
    for (size_t i = 0; i < m->processes.len; i++) {
        const struct lang_process_record *r = &m->processes.items[i];
        buf_clear(&line);
        buf_put(&line, r->role.len == 0 ? STR("-") : r->role);
        if (r->has_pane) {
            buf_format(&line, " %%%" PRIu32, r->pane);
        }
        buf_format(&line, " pid %" PRIu32 " parent %" PRIu32 " ", r->pid, r->parent);
        outside_clock(r->started, &line);
        buf_put_byte(&line, '-');
        if (r->has_exit) {
            outside_clock(r->ended, &line);
            buf_format(&line, " exit %" PRId64, r->exit);
        } else {
            buf_put(&line, STR(" running"));
        }
        buf_put(&line, STR(": "));
        buf_put(&line, r->command_line.len == 0 ? r->image : r->command_line);
        sessions_sink_print(sink, buf_str(&line));
    }
    buf_drop(&line);
    lang_free(a, &lang_processes_desc, m);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result outside_usage(struct sessions_core *core, struct sessions_sink *sink,
                                              const struct lang_request *request) {
    (void)request;
    struct allocator *a = core->a;
    struct platform_world_usage *list = nullptr;
    size_t count = 0;
    platform_jobs_usages(a, &list, &count);
    struct platform_outsider_starts starts;
    platform_outsider_starts(a, &starts);
    struct buf role;
    struct buf line;
    buf_init(&role, a);
    buf_init(&line, a);
    for (size_t i = 0; i < count; i++) {
        const struct platform_world_usage *wu = &list[i];
        buf_clear(&role);
        uint32_t pane;
        outside_holder(core, &starts, wu->owner, &role, &pane);
        str shown = role.len == 0 ? STR("-") : buf_str(&role);
        buf_clear(&line);
        buf_format(&line,
                   "%.*s pid %" PRIu32 ": cpu %" PRId64 " ms, memory %" PRIu64 " KB",
                   (int)shown.len, shown.ptr, wu->owner, wu->cpu_ms, wu->memory / 1024);
        if (wu->peak > 0) {
            buf_format(&line, " (peak %" PRIu64 " KB)", wu->peak / 1024);
        }
        buf_format(&line, ", %" PRIu32 " running", wu->running);
        if (wu->started > 0) {
            buf_format(&line, " of %" PRIu32 " started", wu->started);
        }
        sessions_sink_print(sink, buf_str(&line));
    }
    buf_drop(&line);
    buf_drop(&role);
    platform_outsider_starts_drop(&starts);
    if (list != nullptr) {
        // platform_jobs_usages gives one even for none.
        ALLOC_DROP(a, list, count > 0 ? count : 1);
    }
    return SESSIONS_CMD_NORMAL;
}

// ---- outside open

// Whether target, from dir, is the world's own file.
static bool outside_is_world(str target, str dir) {
    struct allocator *a = alloc_heap();
    struct buf me;
    buf_init(&me, a);
    if (!platform_self_path(&me)) {
        buf_drop(&me);
        return false;
    }
    struct platform_buf_list candidates;
    platform_buf_list_init(&candidates, a);
    struct buf path;
    buf_init(&path, a);
    if (dir.len > 0 && !platform_path_is_absolute(target)) {
        platform_path_join(&path, dir, target);
        platform_buf_list_push(&candidates, buf_str(&path));
    }
    platform_buf_list_push(&candidates, target);
#ifdef _WIN32
    buf_clear(&path);
    if (platform_child_application(target, nullptr, 0, nullptr, 0, &path) == platform_found_path) {
        platform_buf_list_push(&candidates, buf_str(&path));
    }
#endif
    bool is = false;
    for (size_t i = 0; i < candidates.len; i++) {
        str c = buf_str(&candidates.items[i]);
        if (platform_file_exists(c)) {
            is = platform_same_file(c, buf_str(&me));
            break;
        }
    }
    buf_drop(&path);
    platform_buf_list_drop(&candidates);
    buf_drop(&me);
    return is;
}

enum status sessions_outside_open(str target, const str *args, size_t count, str dir, struct error *err) {
    if (target.len == 0) {
        error_set(err, "nothing to open");
        return status_failed;
    }
    if (!sessions_outside_is_link(target) && outside_is_world(target, dir)) {
        error_set(err,
                  "%.*s is the world's own file: an app of the world is typed by its name in ix's shell, never handed "
                  "outside",
                  (int)target.len, target.ptr);
        return status_failed;
    }
    struct error why;
    bool ok = platform_open_outside_args(target, args, count, dir, &why) == status_ok;
    if (!ok) {
        error_set(err, "can't open %.*s: %s", (int)target.len, target.ptr, why.text);
        return status_failed;
    }
    return status_ok;
}

static struct platform_mutex outside_lock = PLATFORM_MUTEX_INIT;
static struct sessions_door_line *outside_line;

static void outside_shown(struct sessions_core *core, void *data) {
    struct buf *text = data;
    uint32_t client;
    bool shown = sessions_find_best_client(core, nullptr, &client);
    sessions_status_message_set_for(core, shown ? &client : nullptr, -1, true, false, false, buf_str(text));
    buf_drop(text);
    ALLOC_DROP(alloc_heap(), text, 1);
}

void sessions_outside_say(str said) {
    struct buf *text = ALLOC(alloc_heap(), struct buf, 1);
    buf_init(text, alloc_heap());
    buf_put(text, said);
    platform_mutex_lock(&outside_lock);
    bool told = outside_line != nullptr && sessions_door_line_call(outside_line, outside_shown, text);
    platform_mutex_unlock(&outside_lock);
    if (!told) {
        buf_drop(text);
        ALLOC_DROP(alloc_heap(), text, 1);
    }
}

void sessions_outside_say_begin(struct sessions_core *core) {
    struct sessions_door_line *line = sessions_door_line(core, alloc_heap());
    platform_mutex_lock(&outside_lock);
    struct sessions_door_line *before = outside_line;
    outside_line = line;
    platform_mutex_unlock(&outside_lock);
    sessions_door_line_free(before);
}

void sessions_outside_say_end(void) {
    platform_mutex_lock(&outside_lock);
    struct sessions_door_line *line = outside_line;
    outside_line = nullptr;
    platform_mutex_unlock(&outside_lock);
    sessions_door_line_free(line);
}

static enum sessions_cmd_result outside_open(struct sessions_core *core, struct sessions_sink *sink,
                                             const struct lang_request *request) {
    (void)core;
    const struct lang_outside_open *req = lang_request_get_outside_open(request);
    if (req == nullptr) {
        return SESSIONS_CMD_ERROR;
    }
    const struct lang_strs empty = {0};
    const struct lang_strs *argv = req->program != nullptr ? &req->program->argv : &empty;
    str target = argv->len > 0 ? argv->items[0] : (str){0};
    str dir = req->program != nullptr ? req->program->working_directory : (str){0};
    struct error err;
    if (sessions_outside_open(target, argv->len > 0 ? &argv->items[1] : nullptr, argv->len > 0 ? argv->len - 1 : 0,
                              dir, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

// ---- the entries

const struct sessions_command_entry sessions_cmd_role_processes = {
    .piece = "sessions",
    .noun = "role",
    .verb = "processes",
    .old_name = "list-processes",
    .call = outside_processes,
};

const struct sessions_command_entry sessions_cmd_role_usage = {
    .piece = "sessions",
    .noun = "role",
    .verb = "usage",
    .old_name = "role-usage",
    .call = outside_usage,
};

const struct sessions_command_entry sessions_cmd_outside_open = {
    .piece = "sessions",
    .noun = "outside",
    .verb = "open",
    .old_name = "hand-outside",
    .call = outside_open,
};

const struct sessions_command_entry *const sessions_cmd_outside_entries[] = {
    &sessions_cmd_role_processes,
    &sessions_cmd_role_usage,
    &sessions_cmd_outside_open,
};
const size_t sessions_cmd_outside_entries_count =
    sizeof sessions_cmd_outside_entries / sizeof sessions_cmd_outside_entries[0];

enum status sessions_commands_register_outside(struct sessions_registry *r, struct error *err) {
    for (size_t i = 0; i < sessions_cmd_outside_entries_count; i++) {
        const struct sessions_command_entry *e = sessions_cmd_outside_entries[i];
        if (sessions_registry_command(r, str_from(e->piece), e, err) != status_ok) {
            return status_failed;
        }
    }
    return status_ok;
}
