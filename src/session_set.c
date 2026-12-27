// house: counter
// The session set (session-set.c): a server whose global option @session-set-dir is set keeps its set in its save
// (gen/save/save.proto, ix/save's "sessions" in the world's saves folder): everything needed to rebuild its sessions,
// tabs and panes after a reboot or a crash, written by the server itself whenever something it holds changes
// (sessions_restore_set_changed, from every command, notification and reported folder, and every typed call that sets
// an option or changes what a pane runs, written only when the result
// differs from the last one). What each pane runs is looked up apart from that, a second after a pane prints
// (sessions_restore_set_output). Before the save the set was files in @session-set-dir; they are read into it once,
// and left as they are (set_save, sessions_set_carry). The snapshot files `session restore` is given are read from
// disk, so this file is counter code.
//
// A set is made as the snapshot's text was (set_field escapes its tab-separated fields): start, pid, seen, closed,
// stopped, restoring, attached and socket, then one line per tab, sessions in the sessions row's order: "window", its
// place in its session, its size, and the line that brings the tab back. That last line is kept on the tab too: when
// a tab is destroyed (killed, or its last pane exited, but not moved) it goes first among the save's tabs closed, and
// `tab reopen` takes it off again. Nothing is recorded while the server itself shuts down, while Windows ends the
// session, or while the saves are lent to a new build in a move.
//
// The set an earlier server of the same name left is the previous set: the first write sets it aside (ix/save's
// save_aside_put), and the first client to attach is offered it in a menu. Restore rebuilds it in place of the fresh
// session the client opened in; Start fresh archives it; until one or the other, it stays the offer, whatever later
// servers leave. `session restore` rebuilds an archived set by its name, or any snapshot file, the same way, beside
// the server's own sessions. The archive (ix/save's save_archive_put) keeps the last SESSIONS_SET_ARCHIVE_MAX. A
// server that took over a running one (upgrade-server) lost nothing, so its own set is never an offer; one the old
// build had open holds no hand-over, and is shown again (ORD-114).
//
// A restore is a job of steps, one a tab, run on its timer with a turn of the server's
// loop between them, so clients are answered while it runs. Each step is what it does as plain data
// (a session made, a tab opened, its panes split, its layout and name, its active pane by its place),
// done by calling the functions that do the work as the step runs: nothing is queued, no request is
// built and nothing is printed (kb ix-is-functions-commands-only-in-the-shell). A reopen is the same,
// done at once. A new server whose only session is the fresh shell it opened with rebuilds the previous set with no
// offer (a silent restore), after a reboot or a crash alike; one the person has already changed is offered instead,
// never overwritten. The save's tried keeps a set that failed from running again unasked.
//
// What a pane comes back as is decided when it is saved. A pane with a Claude Code or Codex
// session (the pane options @claude-session and @claude-cwd, or the @codex- pair) resumes it
// (claude-harness's window, typed, resuming it: sessions_set_resume_run; `codex --no-daemon resume <id>`). The world's
// shell comes back as it was, from the save its pane option @shell-session names (ShellResume, typed; ix/shell). A
// pane holding its app's run typed (pane.h's run) saves that run (SESSIONS_SET_RUN) and starts it again. Any other pane
// started with a command saves it and reruns it, unless set_pane_rerun says not to; one a build before saved running an
// app of ours by its words comes back holding that app's run, read once from them (the registry's pane_carry). A set
// holding the system session has the
// world make it first, its windows the world's own (sessions_set_system_first). The rest are shells in
// their folders, as is a pane whose program can't start (`tab new -R`), which
// sessions_restore_set_start_failed reports.
//
// From tmux's session-set.c (this fork's own file, which names no copyright holder).
// ISC licence: see COPYING.
#include "sessions/restore.h"

#include "base/ascii.h"
#include "base/codec.h"

#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/environment.h"
#include "sessions/format_time.h"
#include "sessions/ids.h"
#include "sessions/job.h"
#include "sessions/layout.h"
#include "sessions/log.h"
#include "sessions/menu.h"
#include "sessions/menus.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/spawn.h"
#include "sessions/status.h"
#include "sessions/tab.h"
#include "sessions/ui.h"
#include "sessions/world_shell.h"

#include "save.h"
#include "save/save.h"
#include "save/save.inc"
#include "platform/core.h"
#include "platform/jobs.h"
#include "platform/system.h"

#include <stdckdint.h>

// --- Arithmetic and small helpers --------------------------------------------------------------------

static size_t set_minus(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("session set: %zu - %zu is below zero", a, b);
    }
    return r;
}

static size_t set_plus(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("session set: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t set_times(size_t a, size_t b) {
    size_t r;
    if (ckd_mul(&r, a, b)) {
        fault("session set: %zu * %zu overflows", a, b);
    }
    return r;
}

static struct sessions_set_state *set_state(const struct sessions_core *core) {
    return &core->restore->set;
}

static int64_t set_now(void) {
    return platform_unix_ns() / 1000000000;
}

static str set_at(const struct platform_buf_list *l, size_t i) {
    return buf_str(&l->items[i]);
}

static bool set_list_contains(const struct platform_buf_list *l, str s) {
    for (size_t i = 0; i < l->len; i++) {
        if (str_eq(set_at(l, i), s)) {
            return true;
        }
    }
    return false;
}

static void set_copy(struct buf *to, str from) {
    buf_clear(to);
    buf_put(to, from);
}

int64_t sessions_set_strtoll(str s) {
    size_t i = 0;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t' || s.ptr[i] == '\n' || s.ptr[i] == '\r' ||
                         s.ptr[i] == '\v' || s.ptr[i] == '\f')) {
        i++;
    }
    bool negative = false;
    if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
        negative = s.ptr[i] == '-';
        i++;
    }
    int64_t v = 0;
    for (; i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9'; i++) {
        int64_t next;
        if (ckd_mul(&next, v, (int64_t)10) || ckd_add(&next, next, (int64_t)(s.ptr[i] - '0'))) {
            v = INT64_MAX;
            continue;
        }
        v = next;
    }
    return negative ? -v : v;
}

// --- Options -------------------------------------------------------------------------------------------

// A user option's text held at a place itself, not inherited (options_get_only then
// options_get_string), into out.
static bool set_own_option(const struct sessions_core *core, struct sessions_place place, str name, struct buf *out) {
    const struct sessions_options *oo = sessions_options_at(core, place);
    if (oo == nullptr) {
        return false;
    }
    const struct sessions_option_item *o = sessions_options_get_only(oo, name);
    if (o == nullptr) {
        return false;
    }
    buf_clear(out);
    sessions_options_to_string(out, o, nullptr, false);
    return true;
}

// ss_dir: the folder the set is kept in, false if @session-set-dir is unset or empty.
static bool set_dir(const struct sessions_core *core, struct buf *out) {
    return set_own_option(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0}, STR("@session-set-dir"),
                          out) &&
           out->len != 0;
}

static bool set_has_dir(const struct sessions_core *core) {
    struct buf d;
    buf_init(&d, core->a);
    bool has = set_dir(core, &d);
    buf_drop(&d);
    return has;
}

// ss_pane_option: a pane's own option's text, false if unset or empty.
static bool set_pane_option(const struct sessions_core *core, uint32_t pane, str name, struct buf *out) {
    return set_own_option(core, (struct sessions_place){SESSIONS_PLACE_PANE, pane}, name, out) && out->len != 0;
}

// The last part of a path, after a slash or backslash.
static str set_base_name(str p) {
    size_t start = 0;
    for (size_t i = 0; i < p.len; i++) {
        if (p.ptr[i] == '/' || p.ptr[i] == '\\') {
            start = set_plus(i, 1);
        }
    }
    return str_slice(p, start, set_minus(p.len, start));
}

// ss_socket_name: the socket's file name.
static str set_socket_name(const struct sessions_core *core) {
    return set_base_name(sessions_socket_path(core));
}

// --- The files before the save -----------------------------------------------------------------------
//
// Before its save the set was files in @session-set-dir: live/<socket>.set, live/<socket>-previous.set and
// live/<socket>-previous.tried, closed-windows and archive/*.set. They are read once, into the save (sessions_set_carry),
// and never written, moved or removed. `session restore` still reads a snapshot file it is given.

// ss_read_file: false if it can't be read.
static bool set_read_file(str path, struct buf *out) {
    struct error err;
    buf_clear(out);
    return platform_file_read(path, out, &err) == status_ok;
}

// The old live/<socket><suffix>.set.
static void set_snapshot_path(str dir, str socket, str suffix, struct buf *out) {
    buf_clear(out);
    buf_format(out, "%.*s/live/%.*s%.*s.set", (int)dir.len, dir.ptr, (int)socket.len, socket.ptr, (int)suffix.len,
               suffix.ptr);
}

// --- Fields --------------------------------------------------------------------------------------------

void sessions_set_field(struct buf *out, const str *s) {
    buf_put_byte(out, '\t');
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; i < s->len; i++) {
        switch (s->ptr[i]) {
        case '\\':
            buf_put(out, STR("\\\\"));
            break;
        case '\t':
            buf_put(out, STR("\\t"));
            break;
        case '\n':
            buf_put(out, STR("\\n"));
            break;
        case '\r':
            buf_put(out, STR("\\r"));
            break;
        default:
            buf_put_byte(out, s->ptr[i]);
            break;
        }
    }
}

// A field from text that may be absent.
static void set_field_buf(struct buf *out, bool has, const struct buf *b) {
    if (!has) {
        sessions_set_field(out, nullptr);
        return;
    }
    str s = buf_str(b);
    sessions_set_field(out, &s);
}

static void set_field_str(struct buf *out, str s) {
    sessions_set_field(out, &s);
}

void sessions_set_unfield(str s, struct buf *out) {
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '\\' && set_plus(i, 1) < s.len) {
            i++;
            switch (s.ptr[i]) {
            case 't':
                buf_put_byte(out, '\t');
                break;
            case 'n':
                buf_put_byte(out, '\n');
                break;
            case 'r':
                buf_put_byte(out, '\r');
                break;
            default:
                buf_put_byte(out, s.ptr[i]);
                break;
            }
            continue;
        }
        buf_put_byte(out, c);
    }
}

void sessions_set_split(str line, struct platform_buf_list *out) {
    size_t start = 0;
    struct buf f;
    buf_init(&f, out->a);
    for (size_t i = 0; i <= line.len; i++) {
        if (i < line.len && line.ptr[i] != '\t') {
            continue;
        }
        buf_clear(&f);
        sessions_set_unfield(str_slice(line, start, set_minus(i, start)), &f);
        platform_buf_list_push(out, buf_str(&f));
        start = set_plus(i, 1);
    }
    buf_drop(&f);
}

bool sessions_set_fields_ok(size_t n, size_t marks) {
    size_t panes = set_plus(marks, 2);
    return n >= set_plus(panes, SESSIONS_SET_PANE_FIELDS) && set_minus(n, panes) % SESSIONS_SET_PANE_FIELDS == 0;
}

void sessions_set_snap_init(struct sessions_set_snap *snap, struct allocator *a) {
    *snap = (struct sessions_set_snap){0};
    buf_init(&snap->attached, a);
    buf_init(&snap->socket, a);
}

void sessions_set_snap_drop(struct sessions_set_snap *snap) {
    struct allocator *a = snap->attached.a;
    for (size_t i = 0; i < snap->nwindows; i++) {
        platform_buf_list_drop(&snap->windows[i]);
    }
    if (snap->windows != nullptr) {
        ALLOC_DROP(a, snap->windows, snap->windows_cap);
    }
    buf_drop(&snap->attached);
    buf_drop(&snap->socket);
    sessions_set_snap_init(snap, a);
}

// A new window line's fields, at the snapshot's end.
static struct platform_buf_list *set_snap_window_push(struct sessions_set_snap *snap) {
    struct allocator *a = snap->attached.a;
    if (snap->nwindows == snap->windows_cap) {
        size_t cap = snap->windows_cap == 0 ? 8 : set_times(snap->windows_cap, 2);
        snap->windows = snap->windows == nullptr ? ALLOC(a, struct platform_buf_list, cap)
                                                 : ALLOC_RESIZE(a, snap->windows, snap->windows_cap, cap);
        snap->windows_cap = cap;
    }
    struct platform_buf_list *w = &snap->windows[snap->nwindows];
    snap->nwindows++;
    platform_buf_list_init(w, a);
    return w;
}

// The next line of data from *at, without its newline; false at the end.
static bool set_next_line(str data, size_t *at, bool *done, str *line) {
    if (*done) {
        return false;
    }
    size_t rest = set_minus(data.len, *at);
    str tail = str_slice(data, *at, rest);
    size_t nl = str_find(tail, STR("\n"));
    *line = str_slice(tail, 0, nl);
    if (nl == tail.len) {
        *done = true;
        *at = data.len;
    } else {
        *at = set_plus(set_plus(*at, nl), 1);
    }
    return true;
}

bool sessions_set_parse_snap(str data, struct sessions_set_snap *snap) {
    struct allocator *a = snap->attached.a;
    bool first = true;
    size_t at = 0;
    bool done = false;
    str line;
    struct platform_buf_list f;
    platform_buf_list_init(&f, a);
    bool ok = true;
    while (ok && set_next_line(data, &at, &done, &line)) {
        if (line.len != 0 && line.ptr[set_minus(line.len, 1)] == '\r') {
            line = str_slice(line, 0, set_minus(line.len, 1));
        }
        if (first) {
            ok = str_eq(line, STR(SESSIONS_SET_VERSION));
            first = false;
            continue;
        }
        if (line.len == 0) {
            continue;
        }
        platform_buf_list_drop(&f);
        platform_buf_list_init(&f, a);
        sessions_set_split(line, &f);
        if (str_eq(set_at(&f, 0), STR("window"))) {
            if (!sessions_set_fields_ok(f.len, SESSIONS_SET_WINDOW_MARKS)) {
                ok = false;
                continue;
            }
            struct platform_buf_list *w = set_snap_window_push(snap);
            for (size_t i = 0; i < f.len; i++) {
                platform_buf_list_push(w, set_at(&f, i));
            }
            continue;
        }
        if (f.len != 2) {
            continue;
        }
        str key = set_at(&f, 0);
        str v = set_at(&f, 1);
        if (str_eq(key, STR("start"))) {
            snap->start = sessions_set_strtoll(v);
        } else if (str_eq(key, STR("pid"))) {
            snap->pid = sessions_set_strtoll(v);
        } else if (str_eq(key, STR("seen"))) {
            snap->seen = sessions_set_strtoll(v);
        } else if (str_eq(key, STR("closed"))) {
            snap->closed = sessions_set_strtoll(v);
        } else if (str_eq(key, STR("stopped"))) {
            snap->stopped = sessions_set_strtoll(v);
        } else if (str_eq(key, STR("restoring"))) {
            snap->restoring = sessions_set_strtoll(v);
        } else if (str_eq(key, STR("attached"))) {
            set_copy(&snap->attached, v);
        } else if (str_eq(key, STR("socket"))) {
            set_copy(&snap->socket, v);
        }
    }
    platform_buf_list_drop(&f);
    if (!ok || first || snap->start == 0) {
        sessions_set_snap_drop(snap);
        return false;
    }
    return true;
}

void sessions_set_parse_closed(str data, struct buf *out) {
    if (str_starts_with(data, STR(SESSIONS_SET_VERSION "\n"))) {
        size_t n = sizeof SESSIONS_SET_VERSION;
        buf_put(out, str_slice(data, n, set_minus(data.len, n)));
    }
}

// The old closed-windows.
static void set_closed_path(str dir, struct buf *out) {
    buf_clear(out);
    buf_format(out, "%.*s/closed-windows", (int)dir.len, dir.ptr);
}

// --- Programs ------------------------------------------------------------------------------------------

void sessions_set_program_name(str path, struct buf *out) {
    str name = set_base_name(path);
    size_t dot = name.len;
    for (size_t i = 0; i < name.len; i++) {
        if (name.ptr[i] == '.') {
            dot = i;
        }
    }
    if (dot != name.len && ascii_same_fold(str_slice(name, dot, set_minus(name.len, dot)), STR(".exe"))) {
        buf_put(out, str_slice(name, 0, dot));
        return;
    }
    buf_put(out, name);
}

// A pane's words as the program it runs and its arguments, onto out: its app and the app's words,
// and the line's own words where the world's shell was given a line to run or the pane one word.
static void set_pane_line(const struct sessions_core *core, const struct sessions_pane *p, struct platform_buf_list *out) {
    size_t at = 0;
    if (p->nwords == 3 && str_eq(buf_str(&p->words[0]), STR(SESSIONS_SHELL_ROLE)) &&
        str_eq(buf_str(&p->words[1]), STR("-c"))) {
        at = 2;
    }
    struct lang_strs words = {0};
    struct error err;
    if (p->nwords == set_plus(at, 1) && lang_words_split(core->a, buf_str(&p->words[at]), &words, &err) == status_ok) {
        for (size_t i = 0; i < words.len; i++) {
            platform_buf_list_push(out, words.items[i]);
        }
    } else {
        for (size_t i = at; i < p->nwords; i++) {
            platform_buf_list_push(out, buf_str(&p->words[i]));
        }
    }
    lang_strs_drop(core->a, &words);
}

// Whether a line starts an agent, which a resume brings back and its own command mustn't (it can be the
// brief it was opened on): codex, claude-harness, or one of fzt-automate's. Any other app of the world's is
// run again as any program is.
static bool set_line_agent(const struct platform_buf_list *line) {
    static const char *const agents[] = {"codex",        "claude-harness", "launch-claude", "launch-codex",
                                         "resume-claude", "resume-codex",  "work-on-app"};
    struct buf name;
    buf_init(&name, line->a);
    sessions_set_program_name(set_at(line, 0), &name);
    size_t word = ascii_same_fold(buf_str(&name), STR("fzt-automate")) ? 1 : 0;
    str given = word == 0 ? buf_str(&name) : set_at(line, word);
    bool agent = false;
    for (size_t i = 0; i < sizeof agents / sizeof agents[0] && !agent; i++) {
        agent = ascii_same_fold(given, str_from(agents[i]));
    }
    buf_drop(&name);
    return agent;
}

// Whether a pane runs the world's shell for a person to type at: no words, or the shell's alone.
static bool set_pane_is_shell(const struct sessions_core *core, const struct sessions_pane *p) {
    if (p->run != nullptr) {
        return false;
    }
    struct platform_buf_list line;
    platform_buf_list_init(&line, core->a);
    set_pane_line(core, p, &line);
    bool shell = line.len == 0 || (line.len == 1 && str_eq(set_at(&line, 0), STR(SESSIONS_SHELL_ROLE)));
    platform_buf_list_drop(&line);
    return shell;
}

// Is a pane one that an app opened beside its own, which ends with it: guitar-tabs' song view (its token was its
// songbook's, which is gone) or fzt's --pane split (FztPane: its folder and its asker are gone)? It is left out of
// what comes back, since its app opens it again; a shell stood there for good.
static bool set_pane_helper(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->run == nullptr) {
        return false;
    }
    enum lang_app_run_run_case c = p->run->run_case;
    return c == lang_app_run_is_guitar_tabs_view || c == lang_app_run_is_fzt_pane;
}

// ss_pane_rerun: is a pane's start command what should bring it back? Not a dead pane's (a one-shot
// that already ended), not one a launcher marked @session-set-shell on the pane or its tab (its
// rerun would repeat what it did), and not an agent's that has no session to resume (its command
// can be the brief it was opened on), unless it marked @session-set-rerun on the pane (claude-harness
// on its repo list).
static bool set_pane_rerun(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || set_pane_is_shell(core, p)) {
        return false;
    }
    struct sessions_place place = {SESSIONS_PLACE_PANE, pane};
    if (!sessions_pane_has_terminal(p) &&
        sessions_options_get_number(core, place, STR("remain-on-exit")) != SESSIONS_REMAIN_ON_EXIT_RELAUNCH) {
        return false;
    }
    struct buf v;
    buf_init(&v, core->a);
    bool agent = set_pane_option(core, pane, STR("@claude-session"), &v) ||
                 set_pane_option(core, pane, STR("@codex-session"), &v);
    buf_drop(&v);
    if (agent) {
        return false;
    }
    if (sessions_options_get_item(core, place, STR("@session-set-shell"), nullptr) != nullptr) {
        return false;
    }
    if (p->run != nullptr) {
        // Its app's run, typed, brought back by itself; but never a helper's, alone in its tab, and an agent's start (a
        // Claude window's with no session to resume, or one of fzt-automate's that starts an agent) only when it marked
        // @session-set-rerun (on its repo list): its run can be the brief it was opened on, or start one again.
        if (set_pane_helper(core, pane)) {
            return false;
        }
        enum lang_app_run_run_case c = p->run->run_case;
        bool agent_start = c == lang_app_run_is_claude_harness_window || c == lang_app_run_is_fzt_automate_launch_claude ||
                           c == lang_app_run_is_fzt_automate_launch_codex ||
                           c == lang_app_run_is_fzt_automate_work_on_app;
        return !agent_start || sessions_options_get_item(core, place, STR("@session-set-rerun"), nullptr) != nullptr;
    }
    struct platform_buf_list line;
    platform_buf_list_init(&line, core->a);
    set_pane_line(core, p, &line);
    bool by_itself = !set_line_agent(&line);
    platform_buf_list_drop(&line);
    return by_itself || sessions_options_get_item(core, place, STR("@session-set-rerun"), nullptr) != nullptr;
}

// ss_pane_command: what a pane runs: what its last look at the process table found, or before that
// its shell's name; false for neither.
static bool set_pane_command(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    buf_clear(out);
    if (p == nullptr) {
        return false;
    }
    if (p->has_session_set_command) {
        buf_put(out, buf_str(&p->session_set_command));
        return true;
    }
    if (p->has_shell) {
        sessions_set_program_name(buf_str(&p->shell), out);
        return true;
    }
    return false;
}

// What a pane runs now, from the process table (Windows: the pane's job's processes, kept by
// platform_jobs_pane_command), elsewhere its terminal's foreground process.
static bool set_pane_command_now(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    buf_clear(out);
    if (p == nullptr) {
        return false;
    }
#ifdef _WIN32
    return p->has_pid && platform_jobs_pane_command(p->pid, out) && out->len != 0;
#else
    return p->pty != nullptr && platform_pty_current_command(p->pty, out) && out->len != 0;
#endif
}

// The folder a pane's program is in (osdep_get_cwd), or false.
static bool set_pane_folder(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    buf_clear(out);
    if (p == nullptr) {
        return false;
    }
    if (p->pty != nullptr && platform_pty_current_folder(p->pty, out)) {
        return true;
    }
    buf_clear(out);
    return p->has_pid && platform_process_folder(p->pid, out);
}

// ss_pane_cwd: a pane's folder, with forward slashes: an agent's own folder, else where its program
// is, else the folder it was started in.
static void set_pane_cwd(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    struct buf id;
    buf_init(&id, core->a);
    buf_clear(out);
    bool agent =
        (set_pane_option(core, pane, STR("@codex-session"), &id) && set_pane_option(core, pane, STR("@codex-cwd"), out)) ||
        (set_pane_option(core, pane, STR("@claude-session"), &id) && set_pane_option(core, pane, STR("@claude-cwd"), out));
    if (!agent && !set_pane_folder(core, pane, out)) {
        buf_clear(out);
    }
    buf_drop(&id);
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (out->len == 0 && p != nullptr && p->has_cwd) {
        buf_put(out, buf_str(&p->cwd));
    }
    struct buf fixed;
    buf_init(&fixed, core->a);
    for (size_t i = 0; i < out->len; i++) {
        buf_put_byte(&fixed, out->ptr[i] == '\\' ? '/' : out->ptr[i]);
    }
    set_copy(out, buf_str(&fixed));
    buf_drop(&fixed);
}

// ss_window_marks: a tab's @<name>-window options, a name=value to a line, and its remain-on-exit
// when that is relaunch.
static void set_window_marks(const struct sessions_core *core, uint32_t tab, struct buf *out) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr) {
        return;
    }
    bool first = true;
    for (size_t i = 0; i < sessions_options_count(&w->options); i++) {
        const struct sessions_option_item *o = sessions_options_item_at(&w->options, i);
        str name = buf_str(&o->name);
        if (!str_starts_with(name, STR("@")) || name.len <= 7 || !str_ends_with(name, STR("-window"))) {
            continue;
        }
        if (!first) {
            buf_put_byte(out, '\n');
        }
        first = false;
        buf_put(out, name);
        buf_put_byte(out, '=');
        sessions_options_to_string(out, o, nullptr, false);
    }
    if (sessions_options_get_only(&w->options, STR("remain-on-exit")) != nullptr &&
        sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab}, STR("remain-on-exit")) ==
            SESSIONS_REMAIN_ON_EXIT_RELAUNCH) {
        if (!first) {
            buf_put_byte(out, '\n');
        }
        buf_put(out, STR("remain-on-exit=relaunch"));
    }
}

// cmd_stringify_argv: a pane's words as one line, its app then the app's words, each quoted where it
// needs to be. (A build before this one wrote ix.exe's file first, as SESSIONS_SET_WORLD: the restore
// reads that once and drops it.)
static void set_stringify(const struct sessions_core *core, const struct sessions_pane *p, struct buf *out) {
    if (p->run != nullptr) {
        // Its app's run, typed: no words.
        sessions_set_run_start(p->run, out);
        return;
    }
    struct allocator *a = core->a;
    str *words = ALLOC(a, str, p->nwords);
    for (size_t i = 0; i < p->nwords; i++) {
        words[i] = buf_str(&p->words[i]);
    }
    lang_words_join(words, p->nwords, out);
    ALLOC_DROP(a, words, p->nwords);
}

// --- The snapshot --------------------------------------------------------------------------------------

// ss_window: one tab's line in the snapshot (appended to out), and the line that reopens it, which
// the caller keeps on the tab (into line; false for none). A restore's stand-in session is left out
// of both; a tab whose every pane runs the at menu is not offered for reopening.
static bool set_window_line(struct sessions_core *core, uint32_t s, uint32_t idx, uint32_t position, struct buf *out,
                            struct buf *line) {
    struct allocator *a = core->a;
    const struct sessions_session *session = sessions_core_session(core, s);
    if (session == nullptr || str_starts_with(buf_str(&session->name), STR("restoring-"))) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(session, idx);
    if (wl == nullptr) {
        return false;
    }
    uint32_t tab = wl->tab;
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr) {
        return false;
    }
    struct sessions_place tp = {SESSIONS_PLACE_TAB, tab};
    uint64_t flags = 0;
    if (sessions_options_get_number(core, tp, STR("automatic-rename")) != 0) {
        flags |= SESSIONS_SET_AUTONAME;
    }
    struct buf layout;
    buf_init(&layout, a);
    if (w->layout.saved_root != SESSIONS_NO_CELL) {
        flags |= SESSIONS_SET_ZOOMED;
        if (!sessions_layout_dump(core, tab, w->layout.saved_root, &layout)) {
            buf_clear(&layout);
        }
    } else if (w->layout.root != SESSIONS_NO_CELL && !sessions_layout_dump(core, tab, w->layout.root, &layout)) {
        buf_clear(&layout);
    }
    int64_t place = 0;
    if (session->has_current && session->current == idx) {
        place = SESSIONS_SET_CURRENT;
    } else if (session->last.len != 0 && session->last.items[0] == idx) {
        place = SESSIONS_SET_LAST;
    }

    buf_clear(line);
    set_field_str(line, buf_str(&session->name));
    set_field_str(line, buf_str(&session->cwd));
    buf_format(line, "\t%u\t%llu", position, (unsigned long long)flags);
    set_field_str(line, buf_str(&w->name));
    set_field_str(line, buf_str(&layout));
    // The panes that come back, in their order: the helpers only where they are alone in the tab. A restore closes the
    // layout's cells that no pane is left for.
    size_t helpers = 0;
    for (size_t i = 0; i < w->panes.len; i++) {
        helpers = set_plus(helpers, set_pane_helper(core, w->panes.items[i]) ? 1 : 0);
    }
    uint32_t *panes = ALLOC(a, uint32_t, set_plus(w->panes.len, 1));
    size_t npanes = 0;
    for (size_t i = 0; i < w->panes.len; i++) {
        if (helpers == w->panes.len || !set_pane_helper(core, w->panes.items[i])) {
            panes[npanes++] = w->panes.items[i];
        }
    }
    size_t active = 0;
    for (size_t i = 0; w->has_active && i < npanes; i++) {
        if (panes[i] == w->active) {
            active = i;
            break;
        }
    }
    buf_format(line, "\t%zu", active);
    struct buf v;
    buf_init(&v, a);
    set_window_marks(core, tab, &v);
    set_field_str(line, buf_str(&v));
    bool has_effect = set_own_option(core, tp, STR(SESSIONS_SET_AMBIENCE_EFFECT_OPTION), &v);
    set_field_buf(line, has_effect, &v);
    bool only_menu = true;
    struct buf cwd;
    buf_init(&cwd, a);
    struct buf command;
    buf_init(&command, a);
    for (size_t i = 0; i < npanes; i++) {
        uint32_t p = panes[i];
        set_pane_cwd(core, p, &cwd);
        bool has_command = set_pane_command(core, p, &command);
        if (!has_command || !str_eq(buf_str(&command), STR("fzt-automate"))) {
            only_menu = false;
        }
        set_field_str(line, buf_str(&cwd));
        // A tagged Codex ID selects its own resume.
        buf_clear(&v);
        struct buf id;
        buf_init(&id, a);
        if (set_pane_option(core, p, STR("@codex-session"), &id)) {
            buf_put(&v, STR("codex:"));
            buf_put(&v, buf_str(&id));
            set_field_str(line, buf_str(&v));
        } else if (set_pane_option(core, p, STR("@claude-session"), &id)) {
            set_field_str(line, buf_str(&id));
        } else if (set_pane_option(core, p, STR("@shell-session"), &id)) {
            buf_put(&v, STR(SESSIONS_SET_SHELL_ID));
            buf_put(&v, buf_str(&id));
            set_field_str(line, buf_str(&v));
        } else {
            sessions_set_field(line, nullptr);
        }
        buf_drop(&id);
        const struct sessions_pane *sp = sessions_core_pane(core, p);
        if (set_pane_rerun(core, p)) {
            set_field_buf(line, has_command, &command);
            buf_clear(&v);
            set_stringify(core, sp, &v);
            set_field_str(line, buf_str(&v));
        } else {
            // What can't be run again is named, for the restore to say it came back as a shell.
            buf_clear(&v);
            if (sp != nullptr && sp->run != nullptr) {
                sessions_pane_app(core, sp, &v);
            } else if (sp != nullptr && !set_pane_is_shell(core, sp)) {
                struct platform_buf_list ran;
                platform_buf_list_init(&ran, a);
                set_pane_line(core, sp, &ran);
                sessions_set_program_name(set_at(&ran, 0), &v);
                platform_buf_list_drop(&ran);
            } else if (has_command) {
                buf_put(&v, buf_str(&command));
            }
            set_field_str(line, buf_str(&v));
            sessions_set_field(line, nullptr);
        }
        if (sp != nullptr && sp->native) {
            set_field_str(line, STR("1"));
        } else {
            sessions_set_field(line, nullptr);
        }
    }
    ALLOC_DROP(a, panes, set_plus(w->panes.len, 1));
    buf_drop(&command);
    buf_drop(&cwd);
    buf_drop(&v);
    buf_drop(&layout);

    buf_format(out, "window\t%lld\t%u\t%u", (long long)place, w->sx, w->sy);
    buf_put(out, buf_str(line));
    buf_put_byte(out, '\n');
    return !only_menu;
}

// A tab's reopen line found by set_sessions_text.
struct set_tab_line {
    uint32_t tab;
    bool has;
    struct buf line;
};

// ss_sessions: the window lines of every session, in the sessions row's order, appended to out,
// each tab's reopen line kept on it (a closing tab keeps the one it had when asked to close).
static void set_sessions_text(struct sessions_core *core, struct buf *out) {
    struct allocator *a = core->a;
    size_t nsessions = vt_map_count(&core->sessions);
    uint32_t *order = nsessions == 0 ? nullptr : ALLOC(a, uint32_t, nsessions);
    size_t n = 0;
    for (size_t i = 0; i < nsessions; i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (sessions_session_hidden(e->session)) {
            continue;
        }
        // Insertion by (order, id).
        size_t at = n;
        while (at > 0) {
            const struct sessions_session *prev = sessions_core_session(core, order[set_minus(at, 1)]);
            if (prev->order < e->session->order || (prev->order == e->session->order && prev->id < e->session->id)) {
                break;
            }
            order[at] = order[set_minus(at, 1)];
            at--;
        }
        order[at] = e->id;
        n++;
    }
    struct set_tab_line *lines = nullptr;
    size_t nlines = 0;
    size_t lines_cap = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_session *s = sessions_core_session(core, order[i]);
        size_t ntabs = vt_map_count(&s->tabs);
        uint32_t *idxs = ntabs == 0 ? nullptr : ALLOC(a, uint32_t, ntabs);
        uint32_t *tabs = ntabs == 0 ? nullptr : ALLOC(a, uint32_t, ntabs);
        for (size_t k = 0; k < ntabs; k++) {
            const struct sessions_winlink *wl = vt_map_at(&s->tabs, k);
            idxs[k] = wl->idx;
            tabs[k] = wl->tab;
        }
        for (size_t k = 0; k < ntabs; k++) {
            if (sessions_menus_is_main(core, tabs[k])) {
                continue; // the main menu is for now, not for after a restart
            }
            if (nlines == lines_cap) {
                size_t cap = lines_cap == 0 ? 16 : set_times(lines_cap, 2);
                lines = lines == nullptr ? ALLOC(a, struct set_tab_line, cap)
                                         : ALLOC_RESIZE(a, lines, lines_cap, cap);
                lines_cap = cap;
            }
            struct set_tab_line *l = &lines[nlines];
            nlines++;
            l->tab = tabs[k];
            buf_init(&l->line, a);
            l->has = set_window_line(core, order[i], idxs[k], (uint32_t)set_plus(k, 1), out, &l->line);
        }
        if (ntabs != 0) {
            ALLOC_DROP(a, idxs, ntabs);
            ALLOC_DROP(a, tabs, ntabs);
        }
    }
    // Hidden sessions' tabs and the stand-in's lose theirs too, as ss_window cleared first.
    for (size_t i = 0; i < vt_map_count(&core->tabs); i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        if (sessions_tab_closing(core, e->id)) {
            continue;
        }
        const struct set_tab_line *found = nullptr;
        for (size_t k = nlines; k > 0; k--) {
            if (lines[set_minus(k, 1)].tab == e->id) {
                found = &lines[set_minus(k, 1)];
                break;
            }
        }
        if (found == nullptr && !e->tab->has_session_set_line) {
            continue;
        }
        buf_clear(&e->tab->session_set_line);
        e->tab->has_session_set_line = found != nullptr && found->has;
        if (e->tab->has_session_set_line) {
            buf_put(&e->tab->session_set_line, buf_str(&found->line));
        }
    }
    for (size_t i = 0; i < nlines; i++) {
        buf_drop(&lines[i].line);
    }
    if (lines != nullptr) {
        ALLOC_DROP(a, lines, lines_cap);
    }
    if (order != nullptr) {
        ALLOC_DROP(a, order, nsessions);
    }
}

// The snapshot's text (ss_write's buffer), appended to out.
static void set_snapshot_text(const struct sessions_core *core, str sessions, int64_t closed, int64_t stopped,
                              struct buf *out) {
    const struct sessions_set_state *st = set_state(core);
    int restoring = st->job != nullptr && st->job->previous ? 1 : 0;
    buf_format(out,
               SESSIONS_SET_VERSION "\nstart\t%lld\npid\t%u\nseen\t%lld\nclosed\t%lld\nstopped\t%lld\nrestoring\t%d\n"
                                    "attached",
               (long long)(core->start_time / 1000000000), platform_process_id(), (long long)set_now(),
               (long long)closed, (long long)stopped, restoring);
    set_field_buf(out, st->has_attached, &st->attached);
    buf_put(out, STR("\nsocket"));
    set_field_str(out, sessions_socket_path(core));
    buf_put_byte(out, '\n');
    buf_put(out, sessions);
}

// --- The save ------------------------------------------------------------------------------------------
//
// The set is sessions' save (gen/save/save.proto, ix/save): this server's set, the tabs closed, the marker of a restore
// unasked and the answer lines' history, with the set the last server left set aside to offer and the archive of
// earlier sets as ix/save's earlier saves beside it, each a Set. It is opened the first time it is needed, and the
// files kept before it are read into it then, once. A save another world holds, or one with saves none of which is
// whole, is never written over: nothing is kept until ix starts again, and the log says so.

#define SET_SAVE_APP "sessions"
// A job's file that is the set set aside (set_job_start_previous's).
#define SET_PREVIOUS "previous"
// An archived set's name in `session restore`: archive/<its name>.
#define SET_ARCHIVE_DIR "archive/"

static void set_log_error(str what, struct error *err) {
    struct sessions_log_field fields[] = {{STR("error"), error_text(err), false}};
    sessions_log_message(what, fields, 1);
}

// A line's fields as a save's line, borrowing them; its list from a.
static void set_line_message(struct allocator *a, const struct platform_buf_list *f, struct sessions_save_line *out) {
    *out = (struct sessions_save_line){0};
    if (f->len == 0) {
        return;
    }
    out->fields.items = ALLOC(a, str, f->len);
    out->fields.len = f->len;
    for (size_t k = 0; k < f->len; k++) {
        out->fields.items[k] = set_at(f, k);
    }
}

static void set_lines_drop(struct allocator *a, struct sessions_save_line_list *l) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i].fields.items != nullptr) {
            ALLOC_DROP(a, l->items[i].fields.items, l->items[i].fields.len);
        }
    }
    if (l->items != nullptr) {
        ALLOC_DROP(a, l->items, l->len);
    }
    *l = (struct sessions_save_line_list){0};
}

// snap as a save's Set, borrowing its text; its lists from a, which set_lines_drop frees (out->windows).
static void set_message(struct allocator *a, const struct sessions_set_snap *snap, struct sessions_save_set *out) {
    *out = (struct sessions_save_set){.start = snap->start,
                                      .pid = snap->pid,
                                      .seen = snap->seen,
                                      .closed = snap->closed,
                                      .stopped = snap->stopped,
                                      .restoring = snap->restoring,
                                      .attached = buf_str(&snap->attached),
                                      .socket = buf_str(&snap->socket)};
    if (snap->nwindows == 0) {
        return;
    }
    out->windows.items = ALLOC(a, struct sessions_save_line, snap->nwindows);
    out->windows.len = snap->nwindows;
    for (size_t i = 0; i < snap->nwindows; i++) {
        set_line_message(a, &snap->windows[i], &out->windows.items[i]);
    }
}

// A save's Set as a snapshot, into snap (initialised): false for one with no start, which no server wrote.
static bool set_snap_of(const struct sessions_save_set *m, struct sessions_set_snap *snap) {
    snap->start = m->start;
    snap->pid = m->pid;
    snap->seen = m->seen;
    snap->closed = m->closed;
    snap->stopped = m->stopped;
    snap->restoring = m->restoring;
    set_copy(&snap->attached, m->attached);
    set_copy(&snap->socket, m->socket);
    for (size_t i = 0; i < m->windows.len; i++) {
        struct platform_buf_list *w = set_snap_window_push(snap);
        for (size_t k = 0; k < m->windows.items[i].fields.len; k++) {
            platform_buf_list_push(w, m->windows.items[i].fields.items[k]);
        }
    }
    return snap->start != 0;
}

// The name an archived set goes by: its server's socket and start, <socket>-<start>.set.
static void set_archive_name(const struct sessions_core *core, const struct sessions_set_snap *snap, struct buf *out) {
    str name = snap->socket.len != 0 ? set_base_name(buf_str(&snap->socket)) : set_socket_name(core);
    buf_clear(out);
    buf_format(out, "%.*s-%lld.set", (int)name.len, name.ptr, (long long)snap->start);
}

// The set's save, opened the first time (the old files read in, once); nullptr when it can't be.
static struct save_file *set_save(struct sessions_core *core);

// What a change makes of the save (under ix/save's lock: it calls nothing of ix/save's).
struct set_change_box {
    void (*change)(struct sessions_save_save *write, void *context);
    void *context;
};

static void set_change_call(void *write, void *context) {
    const struct set_change_box *b = context;
    b->change(write, b->context);
}

// The save changed as change says, the rest kept: false when it isn't written (no save, or lent to a new build in a
// move, when nothing may be written: the next change after the move writes it all).
static bool set_change(struct sessions_core *core, void (*change)(struct sessions_save_save *write, void *context),
                       void *context) {
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return false;
    }
    struct sessions_save_save read = {0};
    struct sessions_save_save write = {0};
    struct set_change_box box = {change, context};
    struct error err = {0};
    enum status st = save_update(f, core->a, &sessions_save_save_desc, &read, &write, set_change_call, &box, &err);
    lang_clear(core->a, &sessions_save_save_desc, &read);
    if (st != status_ok) {
        set_log_error(STR("the session set's save can't be written"), &err);
    }
    return st == status_ok;
}

// The save as it is, into m (zeroed; the caller clears it from core->a): false for none.
static bool set_read(struct sessions_core *core, struct sessions_save_save *m) {
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return false;
    }
    enum save_got got;
    struct error err = {0};
    if (save_read(f, core->a, &sessions_save_save_desc, m, &got, &err) != status_ok) {
        set_log_error(STR("the session set's save can't be read"), &err);
        return false;
    }
    return true;
}

static void set_put_set(struct sessions_save_save *w, void *context) {
    w->set = context;
}

static void set_put_set_soon(void *write, void *part) {
    ((struct sessions_save_save *)write)->set = ((const struct sessions_save_save *)part)->set;
}

// set_change of the set while tabs run: it changes as a tab or a pane's program does, on the loop that answers keys, which
// waits for no disk.
static bool set_change_soon(struct sessions_core *core, struct sessions_save_set *m) {
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return false;
    }
    const struct sessions_save_save part = {.set = m};
    struct error err = {0};
    if (save_update_soon(f, &sessions_save_save_desc, &part, set_put_set_soon, &err) != status_ok) {
        set_log_error(STR("the session set's save can't be written"), &err);
        return false;
    }
    return true;
}

static void set_put_tried(struct sessions_save_save *w, void *context) {
    w->tried = *(const bool *)context;
}

// Whether a restore unasked has started on the set set aside.
static bool set_tried(struct sessions_core *core) {
    struct sessions_save_save m = {0};
    bool tried = set_read(core, &m) && m.tried;
    lang_clear(core->a, &sessions_save_save_desc, &m);
    return tried;
}

static void set_mark_tried(struct sessions_core *core, bool tried) {
    (void)set_change(core, set_put_tried, &tried);
}

// The set set aside, into snap (initialised): false for none.
static bool set_previous(struct sessions_core *core, struct sessions_set_snap *snap) {
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return false;
    }
    struct sessions_save_set m = {0};
    bool found = false;
    struct error err = {0};
    if (save_aside_read(f, core->a, &sessions_save_set_desc, &m, &found, &err) != status_ok) {
        set_log_error(STR("the session set set aside can't be read"), &err);
    }
    bool ok = found && set_snap_of(&m, snap);
    lang_clear(core->a, &sessions_save_set_desc, &m);
    return ok;
}

// snap is the set set aside, to offer.
static void set_put_previous(struct sessions_core *core, const struct sessions_set_snap *snap) {
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return;
    }
    struct sessions_save_set m;
    set_message(core->a, snap, &m);
    struct error err = {0};
    if (save_aside_put(f, &sessions_save_set_desc, &m, &err) != status_ok) {
        set_log_error(STR("the session set can't be set aside"), &err);
    }
    set_lines_drop(core->a, &m.windows);
}

// ss_archive: snap put first in the archive, by its name, keeping the newest SESSIONS_SET_ARCHIVE_MAX; the set set
// aside too when previous, which is then done with. With none set aside, no restore unasked has started on one.
static void set_archive(struct sessions_core *core, const struct sessions_set_snap *snap, bool previous) {
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return;
    }
    struct buf name;
    buf_init(&name, core->a);
    set_archive_name(core, snap, &name);
    struct error err = {0};
    enum status st;
    if (previous) {
        str as = buf_str(&name);
        st = save_aside_end(f, &as, SESSIONS_SET_ARCHIVE_MAX, &err);
    } else {
        struct sessions_save_set m;
        set_message(core->a, snap, &m);
        st = save_archive_put(f, buf_str(&name), &sessions_save_set_desc, &m, SESSIONS_SET_ARCHIVE_MAX, &err);
        set_lines_drop(core->a, &m.windows);
    }
    buf_drop(&name);
    if (st != status_ok) {
        set_log_error(STR("a session set can't be archived"), &err);
        return;
    }
    struct sessions_set_snap left;
    sessions_set_snap_init(&left, core->a);
    if (!set_previous(core, &left)) {
        set_mark_tried(core, false);
    }
    sessions_set_snap_drop(&left);
}

// A snapshot file's old text, if it is this world's: false for one missing, and for one that isn't (its first line
// isn't today's, as the Rust ix's), which is said in the log and passed over.
static bool set_read_snap(struct allocator *a, str path, struct sessions_set_snap *snap) {
    struct buf data;
    buf_init(&data, a);
    sessions_set_snap_init(snap, a);
    bool read = set_read_file(path, &data);
    bool ok = read && sessions_set_parse_snap(buf_str(&data), snap);
    if (read && !str_starts_with(buf_str(&data), STR(SESSIONS_SET_VERSION "\n"))) {
        struct sessions_log_field fields[] = {{STR("file"), path, false}};
        sessions_log_event(STR("a saved set of tabs that this ix didn't write is passed over"), fields, 1);
    }
    buf_drop(&data);
    return ok;
}

// The history file's text (kind:line lines, sessions_prompt_history_file_text's) as the save's answer lines,
// borrowing it, into out; its list from a, room for the count returned.
static size_t set_answered_of(struct allocator *a, str text, struct sessions_save_answered_list *out) {
    *out = (struct sessions_save_answered_list){0};
    if (text.len == 0) {
        return 0;
    }
    size_t n = 1;
    for (size_t i = 0; i < text.len; i++) {
        n = text.ptr[i] == '\n' ? set_plus(n, 1) : n;
    }
    out->items = ALLOC(a, struct sessions_save_answered, n);
    while (text.len != 0 && out->len < n) {
        size_t nl = str_find(text, STR("\n"));
        str line = str_slice(text, 0, nl);
        size_t colon = str_find(line, STR(":"));
        bool kind = colon != line.len;
        out->items[out->len++] = (struct sessions_save_answered){
            .kind = kind ? str_slice(line, 0, colon) : STR(""),
            .line = kind ? str_slice(line, set_plus(colon, 1), set_minus(line.len, set_plus(colon, 1))) : line};
        text = nl == text.len ? STR("") : str_slice(text, set_plus(nl, 1), set_minus(text.len, set_plus(nl, 1)));
    }
    return n;
}

static void set_put_answered(struct sessions_save_save *w, void *context) {
    w->answered = *(const struct sessions_save_answered_list *)context;
}

bool sessions_restore_history_read(struct sessions_core *core, struct buf *text) {
    struct sessions_save_save m = {0};
    bool read = set_read(core, &m);
    for (size_t i = 0; read && i < m.answered.len; i++) {
        const struct sessions_save_answered *e = &m.answered.items[i];
        if (e->kind.len != 0) {
            buf_format(text, "%.*s:", (int)e->kind.len, e->kind.ptr);
        }
        buf_format(text, "%.*s\n", (int)e->line.len, e->line.ptr);
    }
    lang_clear(core->a, &sessions_save_save_desc, &m);
    return read;
}

void sessions_restore_history_write(struct sessions_core *core, str text) {
    struct sessions_save_answered_list l;
    size_t n = set_answered_of(core->a, text, &l);
    (void)set_change(core, set_put_answered, &l);
    if (l.items != nullptr) {
        ALLOC_DROP(core->a, l.items, n);
    }
}

// The carry's whole change: what the old files held, and that they were read.
struct set_carried {
    struct sessions_save_set *set;
    bool tried;
    struct sessions_save_line_list closed;
    struct sessions_save_answered_list answered;
};

static void set_put_carried(struct sessions_save_save *w, void *context) {
    const struct set_carried *c = context;
    w->set = c->set;
    w->tried = c->tried;
    w->closed = c->closed;
    w->answered = c->answered;
    w->carried = true;
}

// An archived file, for the carry's order: oldest first, by modification time (whole seconds), then name.
struct set_archived {
    int64_t mtime;
    struct buf name;
};

static bool set_archived_before(const struct set_archived *x, const struct set_archived *y) {
    if (x->mtime != y->mtime) {
        return x->mtime < y->mtime;
    }
    return str_compare(buf_str(&x->name), buf_str(&y->name)) < 0;
}

// The archive's files put by in s's archive, the oldest first, so the newest SESSIONS_SET_ARCHIVE_MAX stay.
static void set_carry_archive(struct allocator *a, struct save_file *s, str dir) {
    struct buf folder;
    buf_init(&folder, a);
    buf_format(&folder, "%.*s/archive", (int)dir.len, dir.ptr);
    struct platform_buf_list names;
    platform_buf_list_init(&names, a);
    struct error err;
    if (platform_dir_list(buf_str(&folder), &names, &err) != status_ok) {
        platform_buf_list_drop(&names);
        buf_drop(&folder);
        return;
    }
    struct set_archived *entries = names.len == 0 ? nullptr : ALLOC(a, struct set_archived, names.len);
    size_t n = 0;
    struct buf path;
    buf_init(&path, a);
    for (size_t i = 0; i < names.len; i++) {
        str name = set_at(&names, i);
        buf_clear(&path);
        buf_format(&path, "%.*s/%.*s", (int)folder.len, folder.ptr, (int)name.len, name.ptr);
        int64_t mtime;
        if (!str_ends_with(name, STR(".set")) || !platform_is_file(buf_str(&path)) ||
            platform_file_modified(buf_str(&path), &mtime, &err) != status_ok) {
            continue;
        }
        struct set_archived e = {.mtime = mtime};
        buf_init(&e.name, a);
        buf_put(&e.name, name);
        size_t at = n;
        while (at > 0 && set_archived_before(&e, &entries[set_minus(at, 1)])) {
            entries[at] = entries[set_minus(at, 1)];
            at--;
        }
        entries[at] = e;
        n++;
    }
    for (size_t i = 0; i < n; i++) {
        buf_clear(&path);
        buf_format(&path, "%.*s/%.*s", (int)folder.len, folder.ptr, (int)entries[i].name.len, entries[i].name.ptr);
        struct sessions_set_snap snap;
        if (set_plus(i, SESSIONS_SET_ARCHIVE_MAX) >= n && set_read_snap(a, buf_str(&path), &snap)) {
            struct sessions_save_set m;
            set_message(a, &snap, &m);
            if (save_archive_put(s, buf_str(&entries[i].name), &sessions_save_set_desc, &m, SESSIONS_SET_ARCHIVE_MAX,
                                 &err) != status_ok) {
                set_log_error(STR("an archived session set can't be carried into the save"), &err);
            }
            set_lines_drop(a, &m.windows);
            sessions_set_snap_drop(&snap);
        }
        buf_drop(&entries[i].name);
    }
    if (entries != nullptr) {
        ALLOC_DROP(a, entries, names.len);
    }
    buf_drop(&path);
    platform_buf_list_drop(&names);
    buf_drop(&folder);
}

enum status sessions_set_carry(struct allocator *a, struct save_file *s, const str *dir, str socket,
                               const str *history, struct error *err) {
    struct sessions_set_snap live;
    sessions_set_snap_init(&live, a);
    struct sessions_save_set live_m = {0};
    struct set_carried c = {0};
    struct buf path;
    buf_init(&path, a);
    struct buf data;
    buf_init(&data, a);
    struct buf body;
    buf_init(&body, a);
    enum status st = status_ok;
    if (dir != nullptr) {
        // The archive and the set set aside go first: a carry cut short is made again whole, by the same names.
        set_carry_archive(a, s, *dir);
        set_snapshot_path(*dir, socket, STR("-previous"), &path);
        struct sessions_set_snap previous;
        if (set_read_snap(a, buf_str(&path), &previous)) {
            struct sessions_save_set m;
            set_message(a, &previous, &m);
            st = save_aside_put(s, &sessions_save_set_desc, &m, err);
            set_lines_drop(a, &m.windows);
            sessions_set_snap_drop(&previous);
        }
        set_snapshot_path(*dir, socket, STR(""), &path);
        if (set_read_snap(a, buf_str(&path), &live)) {
            set_message(a, &live, &live_m);
            c.set = &live_m;
        }
        buf_clear(&path);
        buf_format(&path, "%.*s/live/%.*s-previous.tried", (int)dir->len, dir->ptr, (int)socket.len, socket.ptr);
        c.tried = platform_file_exists(buf_str(&path));
        set_closed_path(*dir, &path);
        if (set_read_file(buf_str(&path), &data)) {
            sessions_set_parse_closed(buf_str(&data), &body);
        }
    }
    // closed-windows' lines, newest first, each its time and its reopen line's fields.
    size_t nclosed = 0;
    for (size_t i = 0; i < body.len; i++) {
        nclosed = body.ptr[i] == '\n' ? set_plus(nclosed, 1) : nclosed;
    }
    struct platform_buf_list *lines = nclosed == 0 ? nullptr : ALLOC(a, struct platform_buf_list, nclosed);
    struct sessions_save_line *closed = nclosed == 0 ? nullptr : ALLOC_ZEROED(a, struct sessions_save_line, nclosed);
    c.closed.items = closed;
    str rest = buf_str(&body);
    while (c.closed.len < nclosed && rest.len != 0) {
        size_t nl = str_find(rest, STR("\n"));
        platform_buf_list_init(&lines[c.closed.len], a);
        sessions_set_split(str_slice(rest, 0, nl), &lines[c.closed.len]);
        set_line_message(a, &lines[c.closed.len], &closed[c.closed.len]);
        c.closed.len++;
        rest = nl == rest.len ? STR("") : str_slice(rest, set_plus(nl, 1), set_minus(rest.len, set_plus(nl, 1)));
    }
    // The history file's kind:line lines.
    struct buf history_text;
    buf_init(&history_text, a);
    size_t nanswered = 0;
    if (history != nullptr && set_read_file(*history, &history_text)) {
        nanswered = set_answered_of(a, buf_str(&history_text), &c.answered);
    }
    struct sessions_save_save read = {0};
    struct sessions_save_save write = {0};
    struct set_change_box box = {set_put_carried, &c};
    if (st == status_ok) {
        st = save_update(s, a, &sessions_save_save_desc, &read, &write, set_change_call, &box, err);
    }
    lang_clear(a, &sessions_save_save_desc, &read);
    if (c.answered.items != nullptr) {
        ALLOC_DROP(a, c.answered.items, nanswered);
    }
    buf_drop(&history_text);
    for (size_t i = 0; i < c.closed.len; i++) {
        if (closed[i].fields.items != nullptr) {
            ALLOC_DROP(a, closed[i].fields.items, closed[i].fields.len);
        }
        platform_buf_list_drop(&lines[i]);
    }
    if (nclosed != 0) {
        ALLOC_DROP(a, closed, nclosed);
        ALLOC_DROP(a, lines, nclosed);
    }
    set_lines_drop(a, &live_m.windows);
    sessions_set_snap_drop(&live);
    buf_drop(&body);
    buf_drop(&data);
    buf_drop(&path);
    return st;
}

// What ix/save gave of the set home kept, on its way to the loop.
struct set_came_box {
    struct allocator *a;
    struct buf bytes;
};

// On the loop: brought beside what is here.
static void set_came_on_loop(struct sessions_core *core, void *data) {
    struct set_came_box *b = data;
    struct error err = {0};
    if (sessions_restore_set_came_back(core, buf_str(&b->bytes), &err) != status_ok) {
        set_log_error(STR("the session set home kept came, and isn't brought back: it stays where it is kept"), &err);
    }
    buf_drop(&b->bytes);
    ALLOC_DROP(b->a, b, 1);
}

// On ix/save's thread, under its lock (save_on_came): a copy posted to the loop, and nothing more.
static void set_came(void *context, str bytes) {
    struct allocator *a = alloc_process();
    struct set_came_box *b = ALLOC(a, struct set_came_box, 1);
    b->a = a;
    buf_init(&b->bytes, a);
    buf_put(&b->bytes, bytes);
    if (!sessions_door_line_call(context, set_came_on_loop, b)) {
        buf_drop(&b->bytes);
        ALLOC_DROP(a, b, 1);
    }
}

static struct save_file *set_save(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->save != nullptr || st->save_refused || save_lent()) {
        return st->save;
    }
    struct save_file *f = ALLOC_ZEROED(core->a, struct save_file, 1);
    bool held = false;
    struct error err = {0};
    struct sessions_save_save m = {0};
    enum save_got got = save_got_none;
    enum status s = save_open(STR(SET_SAVE_APP), sessions_save_save_declaration, f, &held, &err);
    if (s == status_ok) {
        s = save_read(f, core->a, &sessions_save_save_desc, &m, &got, &err);
        if (s != status_ok) {
            save_close(f);
        }
    }
    if (s != status_ok) {
        // Another world holds it, or it has saves and none is whole: never written over.
        set_log_error(STR("the session set's save can't be opened: no set is kept until ix starts again"), &err);
        save_without(STR(SET_SAVE_APP), &err); // so ix/roles says it on every PC: here all looks as ever
        st->save_refused = true;
        ALLOC_DROP(core->a, f, 1);
        return nullptr;
    }
    bool carried = m.carried;
    lang_clear(core->a, &sessions_save_save_desc, &m);
    st->save = f;
    // The set home kept, if it comes after this open found none (home out of reach as ix started): ix/save gives it on
    // its own thread, and it is brought beside what is here on the loop (backend 4.1, 4.4).
    st->came_line = sessions_door_line(core, core->a);
    save_on_came(f, set_came, st->came_line);
    if (!carried) {
        struct buf dir;
        buf_init(&dir, core->a);
        struct buf history;
        buf_init(&history, core->a);
        str d = {0};
        str h = {0};
        bool has_dir = set_dir(core, &dir);
        if (has_dir) {
            d = buf_str(&dir);
        }
        bool has_history = sessions_status_history_file(core, &history);
        if (has_history) {
            h = buf_str(&history);
        }
        if (sessions_set_carry(core->a, f, has_dir ? &d : nullptr, set_socket_name(core), has_history ? &h : nullptr,
                               &err) != status_ok) {
            set_log_error(STR("the session set's old files can't be carried into its save: they are read again at the "
                              "next start"),
                          &err);
        } else {
            sessions_log_event(STR("the session set's old files are carried into its save, and left as they were"),
                               nullptr, 0);
        }
        buf_drop(&history);
        buf_drop(&dir);
    }
    return f;
}

// ss_take_earlier: before the first write, the set an earlier server of this name left becomes the set set aside, to
// offer. One that ended with its last session, that no client ever showed, or left by a server that died in a
// restore unasked, is archived instead, and so is any while a set is set aside that nobody has taken or turned down
// (a second crash): that one stays offered. An upgraded server keeps its start time, so its own set stays and the
// session its client showed carries over.
static void set_take_earlier(struct sessions_core *core) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    st->set_aside = true;
    st->new_server = true;
    struct sessions_save_save m = {0};
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    bool has = set_read(core, &m) && m.set != nullptr && set_snap_of(m.set, &snap);
    bool tried = m.tried;
    lang_clear(a, &sessions_save_save_desc, &m);
    if (has && snap.start == core->start_time / 1000000000) {
        st->new_server = false;
        if (!st->has_attached && snap.attached.len != 0) {
            st->has_attached = true;
            set_copy(&st->attached, buf_str(&snap.attached));
        }
        // The window opens anew in each build, on the session it always opens on: put on the one it showed.
        if (st->upgraded && snap.attached.len != 0) {
            st->has_show = true;
            set_copy(&st->show, buf_str(&snap.attached));
        }
    } else if (has) {
        struct sessions_set_snap old;
        sessions_set_snap_init(&old, a);
        if (snap.restoring != 0 || snap.closed != 0 || snap.attached.len == 0 || tried || set_previous(core, &old)) {
            // Neither taken nor turned down yet, the one set aside stays the offer.
            set_archive(core, &snap, false);
        } else {
            set_put_previous(core, &snap);
        }
        sessions_set_snap_drop(&old);
        // The earlier server's set is this one's no longer.
        (void)set_change(core, set_put_set, nullptr);
    }
    sessions_set_snap_drop(&snap);
}

void sessions_set_snapshot(struct sessions_core *core, struct buf *out) {
    struct buf sessions;
    buf_init(&sessions, core->a);
    set_sessions_text(core, &sessions);
    set_snapshot_text(core, buf_str(&sessions), 0, 0, out);
    buf_drop(&sessions);
}

// ss_write: the set's text (set_snapshot_text) as the save's set.
static bool set_write(struct sessions_core *core, str sessions, int64_t closed, int64_t stopped) {
    struct allocator *a = core->a;
    if (!set_state(core)->set_aside) {
        set_take_earlier(core);
    }
    struct buf text;
    buf_init(&text, a);
    set_snapshot_text(core, sessions, closed, stopped, &text);
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    bool written = false;
    if (sessions_set_parse_snap(buf_str(&text), &snap)) {
        struct sessions_save_set m;
        set_message(a, &snap, &m);
        written = closed == 0 && stopped == 0 ? set_change_soon(core, &m) : set_change(core, set_put_set, &m);
        set_lines_drop(a, &m.windows);
        sessions_set_snap_drop(&snap);
    }
    buf_drop(&text);
    return written;
}

static uint64_t set_timer_id(uint8_t kind) {
    return sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, kind, 0});
}

static void set_arm(struct sessions_core *core, uint8_t kind, uint64_t after_ms) {
    platform_reactor_timer(core->reactor, set_timer_id(kind), after_ms);
}

static void set_disarm(struct sessions_core *core, uint8_t kind) {
    platform_reactor_cancel_timer(core->reactor, set_timer_id(kind));
}

static void set_schedule(struct sessions_core *core, uint64_t after_ms) {
    set_state(core)->pending = true;
    set_arm(core, SESSIONS_TIMER_SET_FLUSH, after_ms);
}

// A client attached to a session.
static bool set_client_shows_session(const struct sessions_client *c) {
    return c->has_session;
}

// A client that can show a menu: it has a session, shows no overlay, and isn't dead, exiting or
// suspended.
static bool set_client_can_show(const struct sessions_client *c) {
    return c->has_session && c->overlay == nullptr &&
           (c->flags & (SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXIT | SESSIONS_CLIENT_SUSPENDED)) == 0;
}

static void set_offer_soon(struct sessions_core *core);

// ss_flush: write the set if anything in it has changed since the last one written. One that can't be begun is tried
// again a second later. Nothing is written while the saves are lent to a new build in a move: one that fails calls
// sessions_restore_set_changed as the old build carries on.
static void set_flush(struct sessions_core *core) {
    struct allocator *a = core->a;
    uint64_t started = platform_timer_ms();
    struct sessions_set_state *st = set_state(core);
    st->pending = false;
    if (st->stopped || platform_shutting_down() || vt_map_count(&core->sessions) == 0 || !set_has_dir(core) ||
        save_lent()) {
        return;
    }
    // The session the window shows; a closing window's is kept.
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (!set_client_shows_session(e->client)) {
            continue;
        }
        const struct sessions_session *s = sessions_core_session(core, e->client->session);
        if (s != nullptr && (!st->has_attached || !str_eq(buf_str(&st->attached), buf_str(&s->name)))) {
            st->has_attached = true;
            set_copy(&st->attached, buf_str(&s->name));
            st->written = false;
        }
        break;
    }
    struct buf current;
    buf_init(&current, a);
    set_sessions_text(core, &current);
    if (!st->has_last_sessions || !str_eq(buf_str(&st->last_sessions), buf_str(&current))) {
        st->has_last_sessions = true;
        set_copy(&st->last_sessions, buf_str(&current));
        st->written = false;
    }
    buf_drop(&current);
    if (st->written) {
        return;
    }
    struct buf sessions;
    buf_init(&sessions, a);
    buf_put(&sessions, buf_str(&st->last_sessions));
    bool written = set_write(core, buf_str(&sessions), 0, 0);
    buf_drop(&sessions);
    if (!written) {
        if (set_state(core)->save != nullptr && !save_lent()) {
            set_schedule(core, 1000);
        }
        return;
    }
    st->written = true;
    sessions_log_debug("session-set: snapshot written in %llu ms",
                       (unsigned long long)(platform_timer_ms() - started));
    if (st->new_server) {
        set_offer_soon(core);
    }
}

void sessions_restore_set_changed(struct sessions_core *core) {
    const struct sessions_set_state *st = set_state(core);
    if (st->stopped || st->pending || !set_has_dir(core)) {
        return;
    }
    set_schedule(core, 0);
}

void sessions_restore_set_output(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || st->programs_pending || !set_has_dir(core)) {
        return;
    }
    st->programs_pending = true;
    set_arm(core, SESSIONS_TIMER_SET_PROGRAMS, 1000);
}

// ss_programs: what every pane runs, in one look at the process table, and a snapshot written if
// any pane's program changed. Runs a second after a pane prints, at most once a second, so a
// snapshot itself never reads the process table.
static void set_programs(struct sessions_core *core) {
    uint64_t started = platform_timer_ms();
    struct sessions_set_state *st = set_state(core);
    st->programs_pending = false;
    if (st->stopped || !set_has_dir(core)) {
        return;
    }
    bool changed = false;
    struct buf name;
    buf_init(&name, core->a);
    for (size_t i = 0; i < vt_map_count(&core->tabs); i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        for (size_t k = 0; k < e->tab->panes.len; k++) {
            struct sessions_pane *p = sessions_core_pane(core, e->tab->panes.items[k]);
            if (p == nullptr || !set_pane_command_now(core, e->tab->panes.items[k], &name)) {
                continue;
            }
            if (p->has_session_set_command && str_eq(buf_str(&p->session_set_command), buf_str(&name))) {
                continue;
            }
            p->has_session_set_command = true;
            set_copy(&p->session_set_command, buf_str(&name));
            changed = true;
        }
    }
    buf_drop(&name);
    sessions_log_debug("session-set: programs read in %llu ms%s", (unsigned long long)(platform_timer_ms() - started),
                       changed ? ", changed" : "");
    if (changed) {
        sessions_restore_set_changed(core);
    }
}

static void set_job_end(struct sessions_core *core, bool done);

void sessions_restore_set_stop(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (!st->stopped && !platform_shutting_down() && st->has_last_sessions && set_has_dir(core)) {
        struct buf sessions;
        buf_init(&sessions, core->a);
        buf_put(&sessions, buf_str(&st->last_sessions));
        (void)set_write(core, buf_str(&sessions), 0, set_now());
        buf_drop(&sessions);
    }
    st->stopped = true;
    set_job_end(core, false);
}

void sessions_restore_set_closed(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || platform_shutting_down() || !st->has_last_sessions || !set_has_dir(core)) {
        return;
    }
    struct buf sessions;
    buf_init(&sessions, core->a);
    buf_put(&sessions, buf_str(&st->last_sessions));
    (void)set_write(core, buf_str(&sessions), set_now(), 0);
    buf_drop(&sessions);
    st->stopped = true;
}

// A closed tab's line put first among the tabs closed, keeping SESSIONS_SET_CLOSED_MAX.
static void set_put_closed(struct sessions_save_save *w, void *context) {
    struct sessions_save_line_list *made = context;
    size_t n = set_plus(w->closed.len, 1) < SESSIONS_SET_CLOSED_MAX ? set_plus(w->closed.len, 1) : SESSIONS_SET_CLOSED_MAX;
    // made holds the line first; the rest are borrowed from what was read.
    for (size_t i = 1; i < n; i++) {
        made->items[i] = w->closed.items[set_minus(i, 1)];
    }
    made->len = n;
    w->closed = *made;
}

void sessions_restore_set_closed_text(struct sessions_core *core, struct buf *out) {
    struct sessions_save_save m = {0};
    if (set_has_dir(core) && set_read(core, &m)) {
        for (size_t i = 0; i < m.closed.len; i++) {
            const struct sessions_save_line *l = &m.closed.items[i];
            for (size_t k = 0; k < l->fields.len; k++) {
                if (k != 0) {
                    buf_put(out, STR("\t"));
                }
                buf_put(out, l->fields.items[k]);
            }
            buf_put(out, STR("\n"));
        }
    }
    lang_clear(core->a, &sessions_save_save_desc, &m);
}

// The tab closed last taken off them.
static void set_take_closed(struct sessions_save_save *w, void *context) {
    (void)context;
    if (w->closed.len != 0) {
        w->closed = (struct sessions_save_line_list){&w->closed.items[1], set_minus(w->closed.len, 1)};
    }
}

void sessions_restore_set_tab_destroyed(struct sessions_core *core, uint32_t tab) {
    struct allocator *a = core->a;
    struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr || !w->has_session_set_line) {
        return;
    }
    const struct sessions_set_state *st = set_state(core);
    if (st->job != nullptr) {
        return;
    }
    if (!st->stopped && !platform_shutting_down() && set_has_dir(core)) {
        // Its time, then its reopen line's fields.
        struct buf text;
        buf_init(&text, a);
        buf_format(&text, "%lld", (long long)set_now());
        buf_put(&text, buf_str(&w->session_set_line));
        struct platform_buf_list f;
        platform_buf_list_init(&f, a);
        sessions_set_split(buf_str(&text), &f);
        struct sessions_save_line_list made = {.items = ALLOC_ZEROED(a, struct sessions_save_line, SESSIONS_SET_CLOSED_MAX)};
        set_line_message(a, &f, &made.items[0]);
        struct sessions_save_line first = made.items[0];
        (void)set_change(core, set_put_closed, &made);
        if (first.fields.items != nullptr) {
            ALLOC_DROP(a, first.fields.items, first.fields.len);
        }
        ALLOC_DROP(a, made.items, SESSIONS_SET_CLOSED_MAX);
        platform_buf_list_drop(&f);
        buf_drop(&text);
    }
    w->has_session_set_line = false;
    buf_clear(&w->session_set_line);
}

// --- What a restore does --------------------------------------------------------------------------------

// Where a do goes: a session's current tab, or a tab by its index.
struct set_where {
    str session;
    bool has_idx;
    uint32_t idx;
};

// A new do at the end of out, of kind, for where, the rest empty.
static struct sessions_set_do *set_do_push(struct allocator *a, struct sessions_set_dos *out,
                                           enum sessions_set_do_kind kind, struct set_where where) {
    if (out->len == out->cap) {
        size_t cap = out->cap == 0 ? 8 : set_times(out->cap, 2);
        out->items = out->items == nullptr ? ALLOC(a, struct sessions_set_do, cap)
                                           : ALLOC_RESIZE(a, out->items, out->cap, cap);
        out->cap = cap;
    }
    struct sessions_set_do *d = &out->items[out->len];
    out->len++;
    *d = (struct sessions_set_do){.kind = kind, .has_idx = where.has_idx, .idx = where.idx};
    buf_init(&d->session, a);
    buf_put(&d->session, where.session);
    buf_init(&d->text, a);
    buf_init(&d->width, a);
    buf_init(&d->height, a);
    return d;
}

void sessions_set_dos_drop(struct allocator *a, struct sessions_set_dos *dos) {
    for (size_t i = 0; i < dos->len; i++) {
        struct sessions_set_do *d = &dos->items[i];
        buf_drop(&d->session);
        buf_drop(&d->text);
        buf_drop(&d->width);
        buf_drop(&d->height);
        lang_free(a, &lang_program_desc, d->program);
        lang_free(a, &lang_app_run_desc, d->run);
        while (d->options.len != 0) {
            lang_pairs_remove(a, &d->options, d->options.items[0].key);
        }
    }
    if (dos->items != nullptr) {
        ALLOC_DROP(a, dos->items, dos->cap);
    }
    *dos = (struct sessions_set_dos){0};
}

// The tab a do names in session s: idx's, or the session's current one; its winlink index too.
STATUS static enum status set_do_tab(const struct sessions_core *core, const struct sessions_set_do *d, uint32_t s,
                                     uint32_t *tab, uint32_t *idx, struct error *err) {
    const struct sessions_session *session = sessions_core_session(core, s);
    const struct sessions_winlink *wl = nullptr;
    if (session != nullptr) {
        wl = d->has_idx ? sessions_session_winlink(session, d->idx)
                        : session->has_current ? sessions_session_winlink(session, session->current) : nullptr;
    }
    if (wl == nullptr) {
        if (d->has_idx) {
            error_set(err, "no tab %.*s:%u", (int)d->session.len, d->session.ptr, d->idx);
        } else {
            error_set(err, "session %.*s has no tab", (int)d->session.len, d->session.ptr);
        }
        return status_failed;
    }
    *tab = wl->tab;
    *idx = wl->idx;
    return status_ok;
}

// The active pane of the tab a do names.
STATUS static enum status set_do_pane(const struct sessions_core *core, const struct sessions_set_do *d, uint32_t s,
                                      uint32_t *pane, struct error *err) {
    uint32_t tab;
    uint32_t idx;
    if (set_do_tab(core, d, s, &tab, &idx, err) != status_ok) {
        return status_failed;
    }
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || !sessions_tab_active_pane(t, pane)) {
        error_set(err, "tab %.*s:%u has no pane", (int)d->session.len, d->session.ptr, idx);
        return status_failed;
    }
    return status_ok;
}

static bool set_client_named(const struct sessions_core *core, str name, uint32_t *out);

// What a step's pane is opened with: its program and run as saved, or, for a pane a build before saved running an app
// of ours by its words, that app's run, read once from them (the registry's pane_carry), and its folder without the
// words.
struct set_opened {
    const struct lang_program *program;
    const struct lang_app_run *run;
    struct lang_program folder;
    struct lang_app_run *carried; // the run read from the words, owned; nullptr for none
};

static struct set_opened set_carry(struct sessions_core *core, const struct sessions_set_do *d) {
    struct set_opened c = {.program = d->program, .run = d->run};
    struct lang_app_run *(*carry)(struct sessions_core *, struct allocator *, const str *, size_t, str) =
        core->registry->pane_carry;
    if (d->run != nullptr || d->program == nullptr || d->program->argv.len == 0 || carry == nullptr) {
        return c;
    }
    c.carried = carry(core, core->a, d->program->argv.items, d->program->argv.len, d->program->working_directory);
    if (c.carried != nullptr) {
        c.folder = *d->program;
        c.folder.argv = (struct lang_strs){0};
        c.program = &c.folder;
        c.run = c.carried;
    }
    return c;
}

static void set_opened_drop(struct sessions_core *core, struct set_opened *c) {
    lang_free(core->a, &lang_app_run_desc, c->carried);
    c->carried = nullptr;
}

enum status sessions_set_do_run(struct sessions_core *core, const struct sessions_set_do *d, const uint32_t *client,
                                struct error *err) {
    str session = buf_str(&d->session);
    uint32_t s = 0;
    if (d->kind != SESSIONS_SET_DO_SESSION_NEW && !sessions_session_find(core, session, &s)) {
        error_set(err, "no session %.*s", (int)session.len, session.ptr);
        return status_failed;
    }
    uint32_t tab;
    uint32_t idx;
    uint32_t pane;
    switch (d->kind) {
    case SESSIONS_SET_DO_SESSION_NEW: {
        // A shell in the session's folder stands in until the tabs are made.
        struct lang_program folder = {.working_directory = buf_str(&d->text)};
        str width = buf_str(&d->width);
        str height = buf_str(&d->height);
        struct sessions_session_new_how how = {.name = session,
                                               .program = &folder,
                                               .detached = true,
                                               .width = width.len != 0 ? &width : nullptr,
                                               .height = height.len != 0 ? &height : nullptr};
        return sessions_session_new(core, &how, &s, err);
    }
    case SESSIONS_SET_DO_TAB_OPEN: {
        struct set_opened c = set_carry(core, d);
        struct sessions_tab_open_how how = {.session = s,
                                            .at = d->has_idx ? &d->idx : nullptr,
                                            .after = d->after,
                                            .before = d->before,
                                            .app = buf_str(&d->text),
                                            .program = c.program,
                                            .run = c.run,
                                            .options = &d->options,
                                            .detached = d->detached,
                                            .native = d->native,
                                            .keep_shell_on_failure = true,
                                            .client = client};
        enum status st = sessions_tab_open(core, &how, &tab, nullptr, err);
        set_opened_drop(core, &c);
        return st;
    }
    case SESSIONS_SET_DO_KEEP_FAILURE: {
        if (set_do_pane(core, d, s, &pane, err) != status_ok) {
            return status_failed;
        }
        str value = STR("failed");
        return sessions_options_from_string(core, (struct sessions_place){SESSIONS_PLACE_PANE, pane},
                                            sessions_options_table_find(core, STR("remain-on-exit")),
                                            STR("remain-on-exit"), &value, false, err);
    }
    case SESSIONS_SET_DO_PANE_SPLIT: {
        if (set_do_pane(core, d, s, &pane, err) != status_ok) {
            return status_failed;
        }
        struct set_opened c = set_carry(core, d);
        struct sessions_pane_split_how how = {.client = client,
                                              .pane = pane,
                                              .program = c.program,
                                              .run = c.run,
                                              .native = d->native,
                                              .keep_shell_on_failure = true};
        enum status st = sessions_pane_split_with(core, &how, nullptr, err);
        set_opened_drop(core, &c);
        return st;
    }
    case SESSIONS_SET_DO_LAYOUT:
        if (set_do_tab(core, d, s, &tab, &idx, err) != status_ok) {
            return status_failed;
        }
        return sessions_layout_select_named(core, tab, buf_str(&d->text), err);
    case SESSIONS_SET_DO_TAB_RENAME:
        if (set_do_tab(core, d, s, &tab, &idx, err) != status_ok) {
            return status_failed;
        }
        sessions_tab_rename(core, tab, buf_str(&d->text));
        return status_ok;
    case SESSIONS_SET_DO_TAB_SELECT:
        if (set_do_tab(core, d, s, &tab, &idx, err) != status_ok) {
            return status_failed;
        }
        return sessions_tab_go(core, s, SESSIONS_TAB_GO_INDEX, idx, false, client, err);
    case SESSIONS_SET_DO_TAB_KILL:
        if (set_do_tab(core, d, s, &tab, &idx, err) != status_ok) {
            return status_failed;
        }
        sessions_server_kill_window(core, tab, true);
        return status_ok;
    case SESSIONS_SET_DO_SESSION_KILL:
        sessions_session_kill(core, s);
        return status_ok;
    case SESSIONS_SET_DO_SESSION_RENAME:
        return sessions_session_rename(core, s, buf_str(&d->text), err);
    case SESSIONS_SET_DO_CLIENT_SWITCH: {
        uint32_t c;
        if (d->text.len != 0) {
            if (!set_client_named(core, buf_str(&d->text), &c)) {
                error_set(err, "can't find client %.*s", (int)d->text.len, d->text.ptr);
                return status_failed;
            }
        } else if (client != nullptr) {
            c = *client;
        } else {
            return status_ok;
        }
        struct sessions_found found;
        sessions_find_from_session(core, s, &found);
        sessions_client_show_tab(core, c, &found);
        return status_ok;
    }
    case SESSIONS_SET_DO_SELECT: {
        // The pane by its place now; a tab that came back with fewer panes keeps the one it has.
        if (set_do_tab(core, d, s, &tab, &idx, err) != status_ok) {
            return status_ok;
        }
        const struct sessions_tab *t = sessions_core_tab(core, tab);
        if (t == nullptr || d->pane >= t->panes.len) {
            return status_ok;
        }
        pane = t->panes.items[d->pane];
        sessions_pane_select(core, client, pane);
        if (d->zoomed) {
            sessions_pane_zoom_toggle(core, pane);
        }
        return status_ok;
    }
    }
    return status_ok;
}

// Runs dos in order, for client; the first that fails ends the rest, with why.
STATUS static enum status set_dos_run(struct sessions_core *core, const struct sessions_set_dos *dos,
                                      const uint32_t *client, struct error *err) {
    for (size_t i = 0; i < dos->len; i++) {
        if (sessions_set_do_run(core, &dos->items[i], client, err) != status_ok) {
            return status_failed;
        }
    }
    return status_ok;
}

struct lang_program *sessions_set_resume_program(struct allocator *a, str id) {
    if (id.len == 0) {
        return nullptr;
    }
    struct lang_program *p = lang_new(a, &lang_program_desc);
    if (str_starts_with(id, STR(SESSIONS_SET_SHELL_ID))) {
        // The world's shell, typed, taking up its save (sessions_set_resume_run): no words.
        return p;
    }
    if (str_starts_with(id, STR("codex:"))) {
#ifdef _WIN32
        lang_strs_push(a, &p->argv, STR("codex.exe"));
#else
        lang_strs_push(a, &p->argv, STR("codex"));
#endif
        lang_strs_push(a, &p->argv, STR("--no-daemon"));
        lang_strs_push(a, &p->argv, STR("resume"));
        lang_strs_push(a, &p->argv, str_slice(id, 6, set_minus(id.len, 6)));
        return p;
    }
    // A Claude session's: claude-harness's window, typed (sessions_set_resume_run), with no words.
    return p;
}

struct lang_app_run *sessions_set_resume_run(struct allocator *a, str folder, bool windows, str id) {
    if (id.len == 0 || str_starts_with(id, STR("codex:"))) {
        return nullptr;
    }
    if (str_starts_with(id, STR(SESSIONS_SET_SHELL_ID))) {
        size_t tag = STR(SESSIONS_SET_SHELL_ID).len;
        struct lang_shell_resume resume = {.id = str_slice(id, tag, set_minus(id.len, tag)),
                                           .folder = windows ? folder : (str){0}};
        struct lang_app_run shell = {0};
        lang_app_run_set_shell_resume(&shell, &resume);
        return lang_copy(a, &lang_app_run_desc, &shell);
    }
    struct lang_claude_harness_window window = {.dir = folder, .resume = id};
    struct lang_app_run run = {0};
    lang_app_run_set_claude_harness_window(&run, &window);
    return lang_copy(a, &lang_app_run_desc, &run);
}

struct lang_program *sessions_set_pane_program(struct allocator *a, str folder, str id, str start, bool *rerun) {
    struct lang_program *p = sessions_set_resume_program(a, id);
    if (p != nullptr) {
        p->working_directory = lang_str_copy(a, folder);
        *rerun = false;
        return p;
    }
    p = lang_new(a, &lang_program_desc);
    if (str_starts_with(start, STR(SESSIONS_SET_RUN))) {
        // Its app's run, typed (sessions_set_pane_run's): no words.
        struct lang_app_run *run = sessions_set_pane_run(a, start);
        *rerun = run != nullptr;
        lang_free(a, &lang_app_run_desc, run);
        p->working_directory = lang_str_copy(a, folder);
        return p;
    }
    if (start.len != 0) {
        struct lang_strs words = {0};
        struct error err;
        if (lang_words_split(a, start, &words, &err) != status_ok) {
            lang_strs_drop(a, &words);
            lang_strs_push(a, &words, start);
        }
        // A build before this one wrote ix.exe's file first: read once, it goes (the app is next).
        for (size_t i = sessions_words_app_at(words.items, words.len); i < words.len; i++) {
            lang_strs_push(a, &p->argv, words.items[i]);
        }
        lang_strs_drop(a, &words);
    }
    *rerun = p->argv.len != 0;
    p->working_directory = lang_str_copy(a, folder);
    return p;
}

struct lang_app_run *sessions_set_pane_run(struct allocator *a, str start) {
    if (!str_starts_with(start, STR(SESSIONS_SET_RUN))) {
        return nullptr;
    }
    size_t prefix = sizeof SESSIONS_SET_RUN - 1;
    struct buf bytes;
    buf_init(&bytes, a);
    struct lang_app_run *run = lang_new(a, &lang_app_run_desc);
    struct error err;
    if (!base64_decode(&bytes, base64_standard, str_slice(start, prefix, set_minus(start.len, prefix))) ||
        lang_decode(a, &lang_app_run_desc, buf_str(&bytes), run, &err) != status_ok ||
        run->run_case == 0) {
        lang_free(a, &lang_app_run_desc, run);
        run = nullptr;
    }
    buf_drop(&bytes);
    return run;
}

void sessions_set_run_start(const struct lang_app_run *run, struct buf *out) {
    struct buf bytes;
    buf_init(&bytes, out->a);
    lang_encode(&lang_app_run_desc, run, &bytes);
    buf_put(out, STR(SESSIONS_SET_RUN));
    base64_encode(out, base64_standard, buf_str(&bytes));
    buf_drop(&bytes);
}

void sessions_set_tab_options(struct allocator *a, str marks, str effect, struct lang_pairs *out) {
    size_t at = 0;
    bool done = false;
    str line;
    while (set_next_line(marks, &at, &done, &line)) {
        if (line.len == 0) {
            continue;
        }
        size_t eq = str_find(line, STR("="));
        if (eq == line.len) {
            lang_pairs_set(a, out, line, STR(""));
        } else {
            lang_pairs_set(a, out, str_slice(line, 0, eq), str_slice(line, set_plus(eq, 1), set_minus(line.len, set_plus(eq, 1))));
        }
    }
    if (effect.len != 0) {
        lang_pairs_set(a, out, STR(SESSIONS_SET_AMBIENCE_EFFECT_OPTION), effect);
    }
}

bool sessions_set_marks_relaunch(str marks) {
    size_t at = 0;
    bool done = false;
    str line;
    while (set_next_line(marks, &at, &done, &line)) {
        if (str_eq(line, STR("remain-on-exit=relaunch"))) {
            return true;
        }
    }
    return false;
}

// ss_add_keep_failure: a tab's first pane keeps a rerun program's failure on screen, or the tab
// would go with no word of why.
static void set_keep_failure(struct allocator *a, struct sessions_set_dos *out, struct set_where where) {
    (void)set_do_push(a, out, SESSIONS_SET_DO_KEEP_FAILURE, where);
}

static void set_kill_tab(struct allocator *a, struct sessions_set_dos *out, str name, uint32_t idx) {
    (void)set_do_push(a, out, SESSIONS_SET_DO_TAB_KILL, (struct set_where){name, true, idx});
}

static void set_kill_session(struct allocator *a, struct sessions_set_dos *out, str name) {
    (void)set_do_push(a, out, SESSIONS_SET_DO_SESSION_KILL, (struct set_where){name, false, 0});
}

// Session from named to from now on.
static void set_session_rename(struct allocator *a, struct sessions_set_dos *out, str to, str from) {
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_SESSION_RENAME, (struct set_where){from, false, 0});
    buf_put(&d->text, to);
}

static void set_session_new(struct allocator *a, struct sessions_set_dos *out, str name, const str *width,
                            const str *height, str folder) {
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_SESSION_NEW, (struct set_where){name, false, 0});
    if (width != nullptr) {
        buf_put(&d->width, *width);
    }
    if (height != nullptr) {
        buf_put(&d->height, *height);
    }
    buf_put(&d->text, folder);
}

static void set_tab_select(struct allocator *a, struct sessions_set_dos *out, str name, uint32_t idx) {
    (void)set_do_push(a, out, SESSIONS_SET_DO_TAB_SELECT, (struct set_where){name, true, idx});
}

// client nullptr: the one the reopen is for.
static void set_client_switch(struct allocator *a, struct sessions_set_dos *out, const str *client, str session) {
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_CLIENT_SWITCH, (struct set_where){session, false, 0});
    if (client != nullptr) {
        buf_put(&d->text, *client);
    }
}

// Whether the pane whose fields start at at was native.
static bool set_pane_native(const struct platform_buf_list *f, size_t at) {
    return str_eq(set_at(f, set_plus(at, 4)), STR("1"));
}

// The run of the pane whose fields start at at, typed, as a new run from a: its Claude session resumed in
// claude-harness's window, else its start command's run; nullptr for neither.
static struct lang_app_run *set_pane_run_at(struct allocator *a, const struct platform_buf_list *f, size_t at) {
    struct buf folder;
    buf_init(&folder, a);
    const bool windows = sessions_spawn_folder_here(set_at(f, at), &folder);
    struct lang_app_run *run = sessions_set_resume_run(a, buf_str(&folder), windows, set_at(f, set_plus(at, 1)));
    buf_drop(&folder);
    return run != nullptr ? run : sessions_set_pane_run(a, set_at(f, set_plus(at, 3)));
}

// A tab opened at where, its first pane's program from the fields of f at panes_at, its marks and effect as
// options; app ("" none) an app with one place.
static void set_tab_open(struct allocator *a, struct sessions_set_dos *out, struct set_where where,
                         const struct platform_buf_list *f, size_t panes_at, size_t marks_at, size_t effect_at,
                         str app, bool detached, bool *rerun) {
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_TAB_OPEN, where);
    d->detached = detached;
    buf_put(&d->text, app);
    sessions_set_tab_options(a, set_at(f, marks_at), set_at(f, effect_at), &d->options);
    d->program = sessions_set_pane_program(a, set_at(f, panes_at), set_at(f, set_plus(panes_at, 1)),
                                           set_at(f, set_plus(panes_at, 3)), rerun);
    d->run = set_pane_run_at(a, f, panes_at);
    d->native = set_pane_native(f, panes_at);
}

// A tab's name, its panes after its first and its layout: what finishes a tab made at where, from its
// fields f (a window line's or a closed-windows line's), panes at panes_at.
static void set_finish_tab(struct allocator *a, struct sessions_set_dos *out, struct set_where where,
                           const struct platform_buf_list *f, size_t panes_at, str layout, str name, uint64_t flags) {
    // First: a pane or a layout that can't be made ends the tab's steps, and the name a person gave it isn't lost with it.
    if ((flags & SESSIONS_SET_AUTONAME) == 0) {
        struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_TAB_RENAME, where);
        buf_put(&d->text, name);
    }
    size_t panes = set_minus(f->len, panes_at) / SESSIONS_SET_PANE_FIELDS;
    for (size_t p = 1; p < panes; p++) {
        size_t at = set_plus(panes_at, set_times(p, SESSIONS_SET_PANE_FIELDS));
        bool rerun;
        struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_PANE_SPLIT, where);
        d->program = sessions_set_pane_program(a, set_at(f, at), set_at(f, set_plus(at, 1)), set_at(f, set_plus(at, 3)),
                                               &rerun);
        d->run = set_pane_run_at(a, f, at);
        d->native = set_pane_native(f, at);
        // Each split halves the pane before it, so the sixth finds no row left in a tab of 50: tiled, they all fit,
        // until the saved layout places them.
        if (p >= 3 && set_plus(p, 1) < panes) {
            d = set_do_push(a, out, SESSIONS_SET_DO_LAYOUT, where);
            buf_put(&d->text, STR("tiled"));
        }
    }
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_LAYOUT, where);
    buf_put(&d->text, layout);
}

// A new step at the end, doing nothing yet.
static struct sessions_set_step *set_step_push(struct allocator *a, struct sessions_set_steps *steps) {
    if (steps->len == steps->cap) {
        size_t cap = steps->cap == 0 ? 8 : set_times(steps->cap, 2);
        steps->items = steps->items == nullptr ? ALLOC(a, struct sessions_set_step, cap)
                                               : ALLOC_RESIZE(a, steps->items, steps->cap, cap);
        steps->cap = cap;
    }
    struct sessions_set_step *s = &steps->items[steps->len];
    steps->len++;
    *s = (struct sessions_set_step){0};
    return s;
}

static void set_select_drop(struct sessions_set_select *sel) {
    buf_drop(&sel->session);
}

void sessions_set_steps_drop(struct allocator *a, struct sessions_set_steps *steps) {
    for (size_t i = 0; i < steps->len; i++) {
        struct sessions_set_step *s = &steps->items[i];
        sessions_set_dos_drop(a, &s->dos);
        if (s->has_window) {
            buf_drop(&s->window.session);
            buf_drop(&s->window.name);
            buf_drop(&s->window.lost);
        }
        if (s->has_select) {
            set_select_drop(&s->select);
        }
    }
    if (steps->items != nullptr) {
        ALLOC_DROP(a, steps->items, steps->cap);
    }
    *steps = (struct sessions_set_steps){0};
}

// The tab a step makes from window line w, in session name: what its panes ran that isn't run again (an
// agent with no session to resume, a one-shot that had ended) is named, for the result to say.
static void set_step_window(struct allocator *a, struct sessions_set_step *step, const struct platform_buf_list *w,
                            str name) {
    step->has_window = true;
    struct sessions_set_step_window *made = &step->window;
    buf_init(&made->session, a);
    buf_put(&made->session, name);
    buf_init(&made->name, a);
    buf_put(&made->name, set_at(w, 8));
    buf_init(&made->lost, a);
    made->panes = (uint32_t)(set_minus(w->len, SESSIONS_SET_WINDOW_PANES) / SESSIONS_SET_PANE_FIELDS);
    for (size_t at = SESSIONS_SET_WINDOW_PANES; at < w->len; at = set_plus(at, SESSIONS_SET_PANE_FIELDS)) {
        str ran = set_at(w, set_plus(at, 2));
        if (set_at(w, set_plus(at, 1)).len != 0 || set_at(w, set_plus(at, 3)).len != 0 || ran.len == 0 ||
            str_eq(ran, STR(SESSIONS_SHELL_ROLE))) {
            continue;
        }
        buf_format(&made->lost, "%s%.*s", made->lost.len == 0 ? "" : ", ", (int)ran.len, ran.ptr);
    }
}

// The app a tab's marks name (@<app>-window=1); none is "".
static str set_marks_app(str marks) {
    size_t at = 0;
    bool done = false;
    str line;
    while (set_next_line(marks, &at, &done, &line)) {
        str name = str_slice(line, 0, str_find(line, STR("=")));
        if (str_starts_with(name, STR("@")) && str_ends_with(name, STR("-window")) && name.len > 8) {
            return str_slice(name, 1, set_minus(name.len, 8));
        }
    }
    return STR("");
}

// The steps that put a saved session's tabs in name, a session that is there (the system one, which the
// world makes by itself too): an app's tab only when it isn't open, any other as one more.
static void set_join_session(struct allocator *a, struct sessions_set_steps *steps,
                             const struct sessions_set_snap *snap, str from, str name) {
    for (size_t i = 0; i < snap->nwindows; i++) {
        const struct platform_buf_list *w = &snap->windows[i];
        if (!str_eq(set_at(w, 4), from)) {
            continue;
        }
        struct sessions_set_step *step = set_step_push(a, steps);
        struct set_where current = {name, false, 0};
        str app = set_marks_app(set_at(w, SESSIONS_SET_WINDOW_MARKS));
        bool rerun;
        set_tab_open(a, &step->dos, current, w, SESSIONS_SET_WINDOW_PANES, SESSIONS_SET_WINDOW_MARKS,
                     SESSIONS_SET_WINDOW_EFFECT, app, false, &rerun);
        if (app.len == 0) {
            if (rerun && !sessions_set_marks_relaunch(set_at(w, SESSIONS_SET_WINDOW_MARKS))) {
                set_keep_failure(a, &step->dos, current);
            }
            set_finish_tab(a, &step->dos, current, w, SESSIONS_SET_WINDOW_PANES, set_at(w, 9), set_at(w, 8),
                           (uint64_t)sessions_set_strtoll(set_at(w, 7)));
        }
        set_step_window(a, step, w, name);
    }
}

// ss_restore_session: the steps that build one saved session's tabs as session name, one step a
// tab. Each tab has its own index, so nothing a client does between steps can change where the next
// one goes. Then the tab shown before the current one (so `tab select -l` goes back), the current
// one and the stand-in's end, each a step of its own, since an error ends the rest of its step and
// either tab may have failed.
static void set_restore_session(struct allocator *a, struct sessions_set_steps *steps,
                                const struct sessions_set_snap *snap, str from, str name, uint32_t base) {
    uint32_t k = 0;
    uint32_t active = 0;
    uint32_t last = 0;
    bool first = true;
    for (size_t i = 0; i < snap->nwindows; i++) {
        const struct platform_buf_list *w = &snap->windows[i];
        if (!str_eq(set_at(w, 4), from)) {
            continue;
        }
        struct sessions_set_step *step = set_step_push(a, steps);
        if (first) {
            // The session's folder and size, and a tab to stand in.
            str width = set_at(w, 2);
            str height = set_at(w, 3);
            set_session_new(a, &step->dos, name, &width, &height, set_at(w, 5));
            first = false;
        }
        k++;
        uint64_t place = (uint64_t)sessions_set_strtoll(set_at(w, 1));
        if ((place & SESSIONS_SET_CURRENT) != 0) {
            active = k;
        } else if ((place & SESSIONS_SET_LAST) != 0) {
            last = k;
        }
        uint32_t idx = base + k;
        struct set_where where = {name, true, idx};
        bool rerun;
        set_tab_open(a, &step->dos, where, w, SESSIONS_SET_WINDOW_PANES, SESSIONS_SET_WINDOW_MARKS,
                     SESSIONS_SET_WINDOW_EFFECT, STR(""), true, &rerun);
        if (rerun && !sessions_set_marks_relaunch(set_at(w, SESSIONS_SET_WINDOW_MARKS))) {
            set_keep_failure(a, &step->dos, where);
        }
        uint64_t flags = (uint64_t)sessions_set_strtoll(set_at(w, 7));
        set_finish_tab(a, &step->dos, where, w, SESSIONS_SET_WINDOW_PANES, set_at(w, 9), set_at(w, 8), flags);
        set_step_window(a, step, w, name);
        step->window.has_idx = true;
        step->window.idx = idx;
        int64_t pane = sessions_set_strtoll(set_at(w, 10));
        step->has_select = true;
        buf_init(&step->select.session, a);
        buf_put(&step->select.session, name);
        step->select.has_idx = true;
        step->select.idx = idx;
        step->select.pane = pane < 0 ? 0 : (uint32_t)pane;
        step->select.zoomed = (flags & SESSIONS_SET_ZOOMED) != 0;
    }
    if (last != 0) {
        set_tab_select(a, &set_step_push(a, steps)->dos, name, base + last);
    }
    if (active != 0) {
        set_tab_select(a, &set_step_push(a, steps)->dos, name, base + active);
    }
    set_kill_tab(a, &set_step_push(a, steps)->dos, name, base);
}

// Does any saved server in snaps have a primary session (ss_set_has_primary)?
static bool set_has_primary(const struct sessions_set_snap *snaps, size_t n) {
    for (size_t i = 0; i < n; i++) {
        for (size_t k = 0; k < snaps[i].nwindows; k++) {
            if (str_eq(set_at(&snaps[i].windows[k], 4), STR("primary"))) {
                return true;
            }
        }
    }
    return false;
}

void sessions_set_snap_sessions(const struct sessions_set_snap *snap, struct platform_buf_list *out) {
    struct platform_buf_list rest;
    platform_buf_list_init(&rest, out->a);
    bool primary = false;
    for (size_t i = 0; i < snap->nwindows; i++) {
        str s = set_at(&snap->windows[i], 4);
        if (str_eq(s, STR("primary"))) {
            primary = true;
        } else if (!set_list_contains(&rest, s)) {
            platform_buf_list_push(&rest, s);
        }
    }
    if (primary) {
        platform_buf_list_push(out, STR("primary"));
    }
    for (size_t i = 0; i < rest.len; i++) {
        platform_buf_list_push(out, set_at(&rest, i));
    }
    platform_buf_list_drop(&rest);
}

void sessions_set_plan_drop(struct allocator *a, struct sessions_set_plan *plan) {
    sessions_set_steps_drop(a, &plan->steps);
    platform_buf_list_drop(&plan->made);
    buf_drop(&plan->show);
}

void sessions_set_plan_make(struct allocator *a, const struct sessions_set_snap *snaps, size_t n,
                            sessions_set_taken *taken, const void *arg, const str *replace, str aside,
                            const str *client, uint32_t base, struct sessions_set_plan *plan) {
    *plan = (struct sessions_set_plan){0};
    platform_buf_list_init(&plan->made, a);
    buf_init(&plan->show, a);
    bool keep_primary = replace != nullptr && str_eq(*replace, STR("primary")) && !set_has_primary(snaps, n);
    if (replace != nullptr) {
        set_session_rename(a, &set_step_push(a, &plan->steps)->dos, aside, *replace);
    }
    struct buf name;
    buf_init(&name, a);
    for (size_t i = 0; i < n; i++) {
        struct platform_buf_list from;
        platform_buf_list_init(&from, a);
        sessions_set_snap_sessions(&snaps[i], &from);
        for (size_t k = 0; k < from.len; k++) {
            str f = set_at(&from, k);
            set_copy(&name, f);
            bool join = str_eq(f, STR(SESSIONS_SET_SYSTEM)) && taken(arg, f) &&
                        (replace == nullptr || !str_eq(f, *replace));
            uint32_t j = 2;
            while (!join && ((taken(arg, buf_str(&name)) && (replace == nullptr || !str_eq(buf_str(&name), *replace))) ||
                             set_list_contains(&plan->made, buf_str(&name)))) {
                buf_clear(&name);
                buf_format(&name, "%.*s-%u", (int)f.len, f.ptr, j);
                j++;
            }
            platform_buf_list_push(&plan->made, buf_str(&name));
            if (!plan->has_show && i == 0 && str_eq(f, buf_str(&snaps[i].attached))) {
                plan->has_show = true;
                set_copy(&plan->show, buf_str(&name));
            }
            if (join) {
                set_join_session(a, &plan->steps, &snaps[i], f, buf_str(&name));
            } else {
                set_restore_session(a, &plan->steps, &snaps[i], f, buf_str(&name), base);
            }
        }
        platform_buf_list_drop(&from);
    }
    buf_drop(&name);
    bool has_shown = plan->has_show || plan->made.len != 0;
    str shown = plan->has_show ? buf_str(&plan->show) : plan->made.len != 0 ? set_at(&plan->made, 0) : STR("");
    if (client != nullptr && has_shown) {
        set_client_switch(a, &set_step_push(a, &plan->steps)->dos, client, shown);
    }
    if (replace != nullptr) {
        if (keep_primary) {
            set_session_rename(a, &set_step_push(a, &plan->steps)->dos, STR("primary"), aside);
        } else {
            set_kill_session(a, &set_step_push(a, &plan->steps)->dos, aside);
        }
    }
}

// --- Reopen --------------------------------------------------------------------------------------------

void sessions_set_reopen_dos(struct allocator *a, const struct platform_buf_list *f, const uint32_t *indexes,
                             size_t nindexes, bool has_session, uint32_t base, bool show, struct sessions_set_dos *out) {
    str name = set_at(f, 1);
    int64_t pos = sessions_set_strtoll(set_at(f, 3));
    size_t position = pos < 0 ? 0 : (size_t)pos;
    uint64_t flags = (uint64_t)sessions_set_strtoll(set_at(f, 4));
    bool has_placeholder = false;
    bool has_first = false;
    uint32_t first = 0;
    bool has_before = false;
    uint32_t before = 0;
    if (!has_session) {
        set_session_new(a, out, name, nullptr, nullptr, set_at(f, 2));
        has_placeholder = true;
    } else {
        if (nindexes != 0) {
            has_first = true;
            first = indexes[0];
        }
        if (position >= 2 && set_minus(position, 2) < nindexes) {
            has_before = true;
            before = indexes[set_minus(position, 2)];
        }
    }
    // The session's current tab, as `=name:` was.
    struct set_where current = {name, false, 0};
    struct set_where t = current;
    bool after = false;
    bool before_flag = false;
    if (position <= 1 && has_first) {
        t = (struct set_where){name, true, first};
        before_flag = true;
    } else if (has_before) {
        t = (struct set_where){name, true, before};
        after = true;
    }
    bool rerun;
    set_tab_open(a, out, t, f, SESSIONS_SET_CLOSED_PANES, SESSIONS_SET_CLOSED_MARKS, SESSIONS_SET_CLOSED_EFFECT,
                 STR(""), false, &rerun);
    out->items[set_minus(out->len, 1)].after = after;
    out->items[set_minus(out->len, 1)].before = before_flag;
    if (rerun && !sessions_set_marks_relaunch(set_at(f, SESSIONS_SET_CLOSED_MARKS))) {
        set_keep_failure(a, out, current);
    }
    set_finish_tab(a, out, current, f, SESSIONS_SET_CLOSED_PANES, set_at(f, 6), set_at(f, 5), flags);
    // Its active pane, by its place among the panes (the C added pane-base-index to make a target), and its zoom.
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_SELECT, current);
    int64_t pane = sessions_set_strtoll(set_at(f, 7));
    d->pane = pane < 0 ? 0 : (uint32_t)pane;
    d->zoomed = (flags & SESSIONS_SET_ZOOMED) != 0;
    if (has_placeholder) {
        set_kill_tab(a, out, name, base);
    }
    if (show) {
        set_client_switch(a, out, nullptr, name);
    }
}

enum status sessions_restore_set_reopen(struct sessions_core *core, const uint32_t *client, bool show,
                                        struct error *err) {
    struct allocator *a = core->a;
    if (!set_has_dir(core)) {
        error_set(err, "@session-set-dir is not set");
        return status_failed;
    }
    if (!set_state(core)->set_aside) {
        set_take_earlier(core);
    }
    enum status st = status_ok;
    struct platform_buf_list f;
    platform_buf_list_init(&f, a);
    struct sessions_save_save m = {0};
    if (!set_read(core, &m) || m.closed.len == 0) {
        error_set(err, "no closed tab to reopen");
        st = status_failed;
    } else {
        // closedAt session path position flags name layout active marks effect panes...
        for (size_t i = 0; i < m.closed.items[0].fields.len; i++) {
            platform_buf_list_push(&f, m.closed.items[0].fields.items[i]);
        }
        if (!set_change(core, set_take_closed, nullptr)) {
            error_set(err, "can't take the tab off the closed ones");
            st = status_failed;
        } else if (!sessions_set_fields_ok(f.len, SESSIONS_SET_CLOSED_MARKS)) {
            error_set(err, "a closed tab's line is malformed");
            st = status_failed;
        }
    }
    lang_clear(a, &sessions_save_save_desc, &m);
    if (st == status_ok) {
        uint32_t s;
        bool has_session = sessions_session_find(core, set_at(&f, 1), &s);
        uint32_t *indexes = nullptr;
        size_t nindexes = 0;
        if (has_session) {
            const struct sessions_session *session = sessions_core_session(core, s);
            nindexes = vt_map_count(&session->tabs);
            indexes = nindexes == 0 ? nullptr : ALLOC(a, uint32_t, nindexes);
            for (size_t i = 0; i < nindexes; i++) {
                indexes[i] = ((const struct sessions_winlink *)vt_map_at(&session->tabs, i))->idx;
            }
        }
        int64_t base =
            sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0}, STR("base-index"));
        struct sessions_set_dos dos = {0};
        sessions_set_reopen_dos(a, &f, indexes, nindexes, has_session, (uint32_t)base, show, &dos);
        if (indexes != nullptr) {
            ALLOC_DROP(a, indexes, nindexes);
        }
        st = set_dos_run(core, &dos, client, err);
        sessions_set_dos_drop(a, &dos);
    }
    platform_buf_list_drop(&f);
    return st;
}

// --- The job -------------------------------------------------------------------------------------------

// ss_lone_pane: the pane of a session that is one tab with one pane.
static bool set_lone_pane(const struct sessions_core *core, uint32_t s, uint32_t *pane) {
    const struct sessions_session *session = sessions_core_session(core, s);
    if (session == nullptr || vt_map_count(&session->tabs) != 1) {
        return false;
    }
    const struct sessions_winlink *wl = vt_map_at(&session->tabs, 0);
    const struct sessions_tab *w = sessions_core_tab(core, wl->tab);
    if (w == nullptr || w->panes.len != 1) {
        return false;
    }
    *pane = w->panes.items[0];
    return true;
}

// ss_lone_shell: is a session one tab with one pane running its shell?
static bool set_lone_shell(const struct sessions_core *core, uint32_t s) {
    uint32_t p;
    if (!set_lone_pane(core, s, &p)) {
        return false;
    }
    const struct sessions_pane *wp = sessions_core_pane(core, p);
    if (wp == nullptr || !wp->has_shell) {
        return false;
    }
    struct buf command;
    buf_init(&command, core->a);
    struct buf shell;
    buf_init(&shell, core->a);
    sessions_set_program_name(buf_str(&wp->shell), &shell);
    bool lone = set_pane_command(core, p, &command) && ascii_same_fold(buf_str(&command), buf_str(&shell));
    buf_drop(&shell);
    buf_drop(&command);
    return lone;
}

// ss_job_show: the restore's progress on every attached client. It takes no key from the tabs that just came back, and
// they are drawn under it: as ix starts, the person types at once.
static void set_job_show(struct sessions_core *core, str status, int64_t delay) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (set_client_shows_session(e->client)) {
            uint32_t c = e->id;
            sessions_status_message_set_for(core, &c, delay, false, false, true, status);
        }
    }
}

// The aside name a restore with a replace uses.
static void set_aside_name(struct buf *out) {
    buf_format(out, "restoring-%u", platform_process_id());
}

static void set_restore_tell(struct sessions_core *core);

static bool set_core_taken(const void *arg, str name) {
    uint32_t s;
    return sessions_session_find(arg, name, &s);
}

static void set_job_free(struct allocator *a, struct sessions_set_job *job) {
    sessions_set_steps_drop(a, &job->steps);
    buf_drop(&job->failures);
    buf_drop(&job->shells);
    buf_drop(&job->elsewhere);
    platform_buf_list_drop(&job->files);
    for (size_t i = 0; i < job->nsnaps; i++) {
        sessions_set_snap_drop(&job->snaps[i]);
    }
    if (job->snaps != nullptr) {
        ALLOC_DROP(a, job->snaps, job->nsnaps);
    }
    buf_drop(&job->fresh);
    ALLOC_DROP(a, job, 1);
}

// The system session made first by the world for snaps holding it (restore.h).
void sessions_set_system_first(struct sessions_core *core, const struct sessions_set_snap *snaps, size_t nsnaps) {
    uint32_t s;
    if (core->registry->system_session == nullptr || sessions_session_find(core, STR(SESSIONS_SET_SYSTEM), &s)) {
        return;
    }
    bool holds = false;
    for (size_t i = 0; i < nsnaps && !holds; i++) {
        for (size_t k = 0; k < snaps[i].nwindows && !holds; k++) {
            holds = str_eq(set_at(&snaps[i].windows[k], 4), STR(SESSIONS_SET_SYSTEM));
        }
    }
    struct error why;
    if (holds && sessions_session_system(core, &why) != status_ok) {
        sessions_log_debug("session set: the system session: %s", why.text);
    }
}

// ss_job_start: start a job that rebuilds snaps (taken, read from files, taken).
static void set_job_start(struct sessions_core *core, struct sessions_set_snap *snaps, size_t nsnaps,
                          struct platform_buf_list *files, const uint32_t *replace, const uint32_t *client,
                          const uint64_t *run, const uint32_t *run_client, bool silent) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    struct buf replace_name;
    buf_init(&replace_name, a);
    bool has_replace = replace != nullptr && set_lone_shell(core, *replace);
    if (has_replace) {
        buf_put(&replace_name, buf_str(&sessions_core_session(core, *replace)->name));
    }
    const struct sessions_client *cl = client != nullptr ? sessions_core_client(core, *client) : nullptr;
    str client_name = cl != nullptr ? buf_str(&cl->name) : STR("");
    int64_t base =
        sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0}, STR("base-index"));
    struct buf aside;
    buf_init(&aside, a);
    set_aside_name(&aside);
    str rn = buf_str(&replace_name);
    sessions_set_system_first(core, snaps, nsnaps);
    struct sessions_set_plan plan;
    sessions_set_plan_make(a, snaps, nsnaps, set_core_taken, core, has_replace ? &rn : nullptr, buf_str(&aside),
                           cl != nullptr ? &client_name : nullptr, (uint32_t)base, &plan);
    buf_drop(&aside);

    struct sessions_set_job *job = ALLOC_ZEROED(a, struct sessions_set_job, 1);
    buf_init(&job->failures, a);
    buf_init(&job->shells, a);
    buf_init(&job->elsewhere, a);
    buf_init(&job->fresh, a);
    for (size_t i = 0; i < plan.steps.len; i++) {
        if (plan.steps.items[i].has_window) {
            job->total++;
        }
    }
    job->steps = plan.steps;
    plan.steps = (struct sessions_set_steps){0};
    job->snaps = snaps;
    job->nsnaps = nsnaps;
    if (run != nullptr) {
        job->has_run = true;
        job->run = *run;
        job->has_run_client = run_client != nullptr;
        job->run_client = run_client != nullptr ? *run_client : 0;
    }
    if (silent && has_replace) {
        job->has_fresh = true;
        buf_put(&job->fresh, buf_str(&replace_name));
    }
    job->previous = set_list_contains(files, STR(SET_PREVIOUS));
    job->files = *files;
    *files = (struct platform_buf_list){0};
    if (client == nullptr && has_replace && plan.made.len != 0) {
        str shown = plan.has_show ? buf_str(&plan.show) : set_at(&plan.made, 0);
        st->has_attached = true;
        set_copy(&st->attached, shown);
        st->has_show = true;
        set_copy(&st->show, shown);
    }
    sessions_set_plan_drop(a, &plan);
    buf_drop(&replace_name);
    uint32_t total = job->total;
    st->job = job;
    set_restore_tell(core);
    struct buf message;
    buf_init(&message, a);
    buf_format(&message, "session restore: restoring %u windows", total);
    sessions_server_add_message(core, buf_str(&message));
    buf_drop(&message);

    // Marked now, so a crash from here leaves the previous set offered.
    st->written = false;
    set_flush(core);
    set_arm(core, SESSIONS_TIMER_SET_STEP, 0);
}

// A step's active pane, picked once what it does is done: the pane by its place now, and its zoom.
static void set_step_select(struct sessions_core *core, const struct sessions_set_select *sel) {
    struct allocator *a = core->a;
    struct sessions_set_dos dos = {0};
    struct sessions_set_do *d =
        set_do_push(a, &dos, SESSIONS_SET_DO_SELECT, (struct set_where){buf_str(&sel->session), sel->has_idx, sel->idx});
    d->pane = sel->pane;
    d->zoomed = sel->zoomed;
    struct error ignored;
    (void)set_dos_run(core, &dos, nullptr, &ignored);
    sessions_set_dos_drop(a, &dos);
}

static void set_job_stepped(struct sessions_core *core);

// ss_job_step: run the job's next step, or end it. A step is done by calls, here and now; the first that fails ends
// the rest of it, a line in ix's log says why, and the tab it was making is counted as failed when it isn't whole.
static void set_job_step(struct sessions_core *core) {
    struct sessions_set_job *job = set_state(core)->job;
    if (job == nullptr) {
        return;
    }
    if (job->next == job->steps.len) {
        set_job_end(core, true);
        return;
    }
    const struct sessions_set_step *step = &job->steps.items[job->next];
    job->next++;
    struct error err;
    if (set_dos_run(core, &step->dos, nullptr, &err) != status_ok) {
        struct sessions_log_field fields[] = {{STR("why"), error_text(&err), false}};
        sessions_log_message(STR("a step of the session restore failed"), fields, 1);
    } else if (step->has_select) {
        set_step_select(core, &step->select);
    }
    set_job_stepped(core);
}

// ss_step_made: is a step's tab there, with all its panes?
static bool set_step_made(const struct sessions_core *core, const struct sessions_set_step_window *w) {
    uint32_t s;
    if (!sessions_session_find(core, buf_str(&w->session), &s)) {
        return false;
    }
    const struct sessions_session *session = sessions_core_session(core, s);
    if (session == nullptr || (!w->has_idx && !session->has_current)) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(session, w->has_idx ? w->idx : session->current);
    if (wl == nullptr) {
        return false;
    }
    const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
    return t != nullptr && t->panes.len == w->panes;
}

static void set_job_undo(struct sessions_core *core);

// ss_job_stepped: a step is done: count it, and let the server go round.
static void set_job_stepped(struct sessions_core *core) {
    struct sessions_set_job *job = set_state(core)->job;
    if (job == nullptr || job->next == 0) {
        return;
    }
    const struct sessions_set_step *step = &job->steps.items[set_minus(job->next, 1)];
    if (step->has_window) {
        const struct sessions_set_step_window *w = &step->window;
        bool made = set_step_made(core, w);
        job->done++;
        if (!made) {
            job->failed++;
            if (job->failed != 1) {
                buf_put(&job->failures, STR(", "));
            }
            buf_format(&job->failures, "%.*s:%u (%.*s)", (int)w->session.len, w->session.ptr, w->idx,
                       (int)w->name.len, w->name.ptr);
        }
        if (made && w->lost.len != 0) {
            buf_format(&job->shells, "%s%.*s in %.*s", job->shells.len == 0 ? "" : "; ", (int)w->lost.len, w->lost.ptr,
                       (int)w->session.len, w->session.ptr);
        }
        bool undo = job->has_fresh && job->failed != 0;
        struct buf status;
        buf_init(&status, core->a);
        sessions_restore_set_status(core, &status);
        set_job_show(core, buf_str(&status), 0);
        buf_drop(&status);
        if (undo) {
            set_job_undo(core);
            return;
        }
    }
    set_arm(core, SESSIONS_TIMER_SET_STEP, 0);
}

// ss_job_undo: a restore with no offer lost a tab, so it stops: the fresh session comes back, what
// was made goes, and the set stays for the offer.
static void set_job_undo(struct sessions_core *core) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    st->has_attached = false;
    buf_clear(&st->attached);
    st->has_show = false;
    buf_clear(&st->show);
    struct buf aside;
    buf_init(&aside, a);
    set_aside_name(&aside);
    // Every session but the one aside goes, by name, since each going changes the list; then the fresh one comes back.
    struct sessions_set_dos dos = {0};
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (!str_eq(buf_str(&e->session->name), buf_str(&aside))) {
            set_kill_session(a, &dos, buf_str(&e->session->name));
        }
    }
    str fresh = st->job != nullptr && st->job->has_fresh ? buf_str(&st->job->fresh) : STR("");
    set_session_rename(a, &dos, fresh, buf_str(&aside));
    buf_drop(&aside);
    for (size_t i = 0; i < dos.len; i++) {
        struct error err;
        if (sessions_set_do_run(core, &dos.items[i], nullptr, &err) != status_ok) {
            struct sessions_log_field fields[] = {{STR("why"), error_text(&err), false}};
            sessions_log_message(STR("the failed session restore wasn't undone whole"), fields, 1);
        }
    }
    sessions_set_dos_drop(a, &dos);
    set_job_end(core, true);
}

// The job's result line: how many tabs came back, which failed, which programs are shells.
static void set_job_result(const struct sessions_set_job *job, struct buf *out) {
    if (job->failed != 0) {
        buf_format(out, "restored %u of %u windows, failed: %.*s", job->total - job->failed, job->total,
                   (int)job->failures.len, job->failures.ptr);
    } else {
        buf_format(out, "restored %u of %u windows", job->total, job->total);
    }
    if (job->shells.len != 0) {
        buf_format(out, ", a shell in place of: %.*s", (int)job->shells.len, job->shells.ptr);
    }
    if (job->elsewhere.len != 0) {
        buf_format(out, ", started in another folder: %.*s", (int)job->elsewhere.len, job->elsewhere.ptr);
    }
}

// ss_job_end: the job is over. done means it ran to its end, so its snapshots go to the archive; a
// job ended by the server shutting down leaves them to be offered again. Everything waiting on it
// carries on.
static void set_came_back_start(struct sessions_core *core);

// What a set restored unasked comes back after, for the log and the messages.
static str set_after(bool lost, enum sessions_ending_how how) {
    return !lost                             ? STR("a reboot")
           : how == SESSIONS_ENDING_WINDOWS ? STR("being told to end")
           : how == SESSIONS_ENDING_KILLED  ? STR("being killed")
                                             : STR("a crash");
}

static void set_job_end(struct sessions_core *core, bool done) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    struct sessions_set_job *job = st->job;
    if (job == nullptr) {
        return;
    }
    st->job = nullptr;
    set_disarm(core, SESSIONS_TIMER_SET_STEP);
    bool undone = job->has_fresh && job->failed != 0;
    struct buf result;
    buf_init(&result, a);
    set_job_result(job, &result);
    bool problem = job->failed != 0 || job->shells.len != 0 || job->elsewhere.len != 0;
    if (done) {
        st->has_job_last = true;
        set_copy(&st->job_last, buf_str(&result));
        struct buf message;
        buf_init(&message, a);
        buf_format(&message, "session restore: %.*s", (int)result.len, result.ptr);
        sessions_server_add_message(core, buf_str(&message));
        buf_drop(&message);
        if (problem) {
            struct sessions_log_field fields[] = {{STR("result"), buf_str(&result), false}};
            sessions_log_message(STR("session restore had problems"), fields, 1);
        }
        set_job_show(core, buf_str(&result), problem ? 0 : -1); // what didn't come back is there until a key
        if (!undone) {
            for (size_t i = 0; i < job->files.len && i < job->nsnaps; i++) {
                set_archive(core, &job->snaps[i], str_eq(set_at(&job->files, i), STR(SET_PREVIOUS)));
            }
        }
        if (job->has_fresh) {
            str after = set_after(job->lost, job->how);
            struct buf message;
            buf_init(&message, a);
            buf_format(&message, "session-set: %s after %.*s", undone ? "restore failed" : "restored", (int)after.len,
                       after.ptr);
            sessions_server_add_message(core, buf_str(&message));
            struct sessions_log_field fields[] = {{STR("result"), buf_str(&result), false}};
            sessions_log_event(buf_str(&message), fields, 1);
            buf_drop(&message);
            set_offer_soon(core);
        }
    }
    if (job->has_run) {
        bool dead = false;
        if (job->has_run_client) {
            const struct sessions_client *c = sessions_core_client(core, job->run_client);
            dead = c != nullptr && (c->flags & SESSIONS_CLIENT_DEAD) != 0;
        }
        if (done && problem && !dead) {
            struct sessions_sink *sink = sessions_run_sink(core, job->run);
            if (sink != nullptr) {
                sessions_sink_fail(sink, buf_str(&result));
            }
        }
        sessions_run_continue(core, job->run);
    }
    buf_drop(&result);
    set_job_free(a, job);
    st->written = false;
    sessions_restore_set_changed(core);
    set_restore_tell(core);
    // The set home kept, that came while this one ran.
    set_came_back_start(core);
}

void sessions_restore_set_start_failed(struct sessions_core *core, str cause) {
    struct sessions_set_job *job = set_state(core)->job;
    if (job != nullptr && job->next != 0 && job->steps.items[set_minus(job->next, 1)].has_window) {
        const struct sessions_set_step_window *w = &job->steps.items[set_minus(job->next, 1)].window;
        if (job->shells.len != 0) {
            buf_put(&job->shells, STR("; "));
        }
        buf_format(&job->shells, "%.*s:%u (%.*s), %.*s", (int)w->session.len, w->session.ptr, w->idx,
                   (int)w->name.len, w->name.ptr, (int)cause.len, cause.ptr);
        return;
    }
    struct buf message;
    buf_init(&message, core->a);
    buf_format(&message, "tab reopen: a shell in place of: %.*s", (int)cause.len, cause.ptr);
    sessions_server_add_message(core, buf_str(&message));
    struct sessions_log_field fields[] = {{STR("cause"), cause, false}};
    sessions_log_message(STR("tab reopen started a shell"), fields, 1);
    set_job_show(core, buf_str(&message), 0);
    buf_drop(&message);
}

void sessions_restore_set_started_elsewhere(struct sessions_core *core, str where) {
    struct sessions_log_field fields[] = {{STR("where"), where, false}};
    sessions_log_message(STR("a pane's folder isn't there: its program started in another"), fields, 1);
    struct sessions_set_job *job = set_state(core)->job;
    if (job != nullptr) {
        buf_format(&job->elsewhere, "%s%.*s", job->elsewhere.len == 0 ? "" : "; ", (int)where.len, where.ptr);
        return;
    }
    struct buf message;
    buf_init(&message, core->a);
    buf_format(&message, "started in %.*s", (int)where.len, where.ptr);
    sessions_server_add_message(core, buf_str(&message));
    set_job_show(core, buf_str(&message), 0);
    buf_drop(&message);
}

// The archived set named name, into snap (initialised from core's allocator): false for none.
static bool set_archived(struct sessions_core *core, str name, struct sessions_set_snap *snap) {
    sessions_set_snap_init(snap, core->a);
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        return false;
    }
    struct sessions_save_set m = {0};
    bool found = false;
    struct error err = {0};
    if (save_archive_read(f, name, core->a, &sessions_save_set_desc, &m, &found, &err) != status_ok) {
        set_log_error(STR("an archived session set can't be read"), &err);
    }
    bool ok = found && set_snap_of(&m, snap);
    lang_clear(core->a, &sessions_save_set_desc, &m);
    if (!ok) {
        sessions_set_snap_drop(snap);
    }
    return ok;
}

enum status sessions_restore_set_restore(struct sessions_core *core, const str *paths, size_t n,
                                         const uint32_t *client, const uint64_t *run, const uint32_t *run_client,
                                         struct error *err) {
    struct allocator *a = core->a;
    struct buf dir;
    buf_init(&dir, a);
    if (!set_dir(core, &dir)) {
        buf_drop(&dir);
        error_set(err, "@session-set-dir is not set");
        return status_failed;
    }
    if (set_state(core)->job != nullptr) {
        struct buf status;
        buf_init(&status, a);
        sessions_restore_set_status(core, &status);
        error_set(err, "%.*s", (int)status.len, status.ptr);
        buf_drop(&status);
        buf_drop(&dir);
        return status_failed;
    }
    struct sessions_set_snap *snaps = n == 0 ? nullptr : ALLOC(a, struct sessions_set_snap, n);
    struct platform_buf_list files;
    platform_buf_list_init(&files, a);
    struct buf file;
    buf_init(&file, a);
    for (size_t i = 0; i < n; i++) {
        str p = paths[i];
        buf_clear(&file);
        // An archived set by its name (archive/<name> as its file was), else a snapshot file.
        str name = str_starts_with(p, STR(SET_ARCHIVE_DIR))
                       ? str_slice(p, sizeof SET_ARCHIVE_DIR - 1, set_minus(p.len, sizeof SET_ARCHIVE_DIR - 1))
                       : p;
        if (set_archived(core, name, &snaps[i])) {
            buf_format(&file, SET_ARCHIVE_DIR "%.*s", (int)name.len, name.ptr);
            platform_buf_list_push(&files, buf_str(&file));
            continue;
        }
        if ((p.len != 0 && (p.ptr[0] == '/' || p.ptr[0] == '\\')) || (p.len > 1 && p.ptr[1] == ':')) {
            buf_put(&file, p);
        } else {
            buf_format(&file, "%.*s/%.*s", (int)dir.len, dir.ptr, (int)p.len, p.ptr);
        }
        if (!set_read_snap(a, buf_str(&file), &snaps[i])) {
            error_set(err, "%.*s is not a session-set snapshot", (int)file.len, file.ptr);
            for (size_t k = 0; k < i; k++) {
                sessions_set_snap_drop(&snaps[k]);
            }
            ALLOC_DROP(a, snaps, n);
            platform_buf_list_drop(&files);
            buf_drop(&file);
            buf_drop(&dir);
            return status_failed;
        }
        platform_buf_list_push(&files, buf_str(&file));
    }
    buf_drop(&file);
    buf_drop(&dir);
    set_job_start(core, snaps, n, &files, nullptr, client, run, run_client, false);
    return status_ok;
}

// --- The set home kept, come late (backend 4.4) ---------------------------------------------------------------------

// The tabs closed of the set home kept, after this server's own, which are newer: SESSIONS_SET_CLOSED_MAX in all.
struct set_closed_after {
    const struct sessions_save_line_list *kept;
    struct sessions_save_line *room; // SESSIONS_SET_CLOSED_MAX
};

static void set_put_closed_after(struct sessions_save_save *w, void *context) {
    const struct set_closed_after *c = context;
    size_t n = 0;
    for (size_t i = 0; i < w->closed.len && n < SESSIONS_SET_CLOSED_MAX; i++) {
        c->room[n++] = w->closed.items[i];
    }
    for (size_t i = 0; i < c->kept->len && n < SESSIONS_SET_CLOSED_MAX; i++) {
        c->room[n++] = c->kept->items[i];
    }
    w->closed = (struct sessions_save_line_list){c->room, n};
}

// The set that came, by its name in the archive, rebuilt beside the sessions there now, once no restore runs.
static void set_came_back_start(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (!st->has_came_back || st->job != nullptr || st->stopped) {
        return;
    }
    st->has_came_back = false;
    struct sessions_set_snap *snaps = ALLOC(core->a, struct sessions_set_snap, 1);
    if (!set_archived(core, buf_str(&st->came_back), &snaps[0])) {
        ALLOC_DROP(core->a, snaps, 1);
        return;
    }
    struct platform_buf_list files;
    platform_buf_list_init(&files, core->a);
    set_job_start(core, snaps, 1, &files, nullptr, nullptr, nullptr, nullptr, false);
}

enum status sessions_restore_set_came_back(struct sessions_core *core, str kept, struct error *err) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    if (!set_has_dir(core)) {
        error_set(err, "@session-set-dir is not set");
        return status_failed;
    }
    struct save_file *f = set_save(core);
    if (f == nullptr || save_lent()) {
        error_set(err, "the session set's save isn't open here, so the set home kept stays where it is");
        return status_failed;
    }
    struct sessions_save_save m = {0};
    if (lang_decode(a, &sessions_save_save_desc, kept, &m, err) != status_ok) {
        return status_failed;
    }
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    bool tabs = m.set != nullptr && set_snap_of(m.set, &snap) && snap.nwindows != 0;
    bool own = tabs && snap.start == core->start_time / 1000000000;
    struct buf name;
    buf_init(&name, a);
    enum status s = status_ok;
    bool came = false;
    if (tabs && !own) {
        set_archive_name(core, &snap, &name);
        struct sessions_set_snap had;
        if (set_archived(core, buf_str(&name), &had)) {
            sessions_set_snap_drop(&had); // it came before
        } else {
            struct sessions_save_set put;
            set_message(a, &snap, &put);
            s = save_archive_put(f, buf_str(&name), &sessions_save_set_desc, &put, SESSIONS_SET_ARCHIVE_MAX, err);
            set_lines_drop(a, &put.windows);
            came = s == status_ok;
        }
    }
    if (came) {
        if (m.closed.len != 0) {
            struct sessions_save_line *room = ALLOC_ZEROED(a, struct sessions_save_line, SESSIONS_SET_CLOSED_MAX);
            struct set_closed_after after = {&m.closed, room};
            (void)set_change(core, set_put_closed_after, &after);
            ALLOC_DROP(a, room, SESSIONS_SET_CLOSED_MAX);
        }
        if (m.answered.len != 0) {
            struct buf text;
            buf_init(&text, a);
            for (size_t i = 0; i < m.answered.len; i++) {
                const struct sessions_save_answered *e = &m.answered.items[i];
                if (e->kind.len != 0) {
                    buf_format(&text, "%.*s:", (int)e->kind.len, e->kind.ptr);
                }
                buf_format(&text, "%.*s\n", (int)e->line.len, e->line.ptr);
            }
            sessions_status_prompt_history_before(core, buf_str(&text));
            buf_drop(&text);
        }
        struct buf message;
        buf_init(&message, a);
        buf_format(&message, "session-set: home answered, and the %zu tabs it kept come back beside these",
                   snap.nwindows);
        sessions_server_add_message(core, buf_str(&message));
        struct sessions_log_field fields[] = {{STR("set"), buf_str(&name), false}};
        sessions_log_event(STR("the session set home kept came, after this server started without it: its tabs come "
                               "back beside the ones opened meanwhile"),
                           fields, 1);
        buf_drop(&message);
        set_copy(&st->came_back, buf_str(&name));
        st->has_came_back = true;
        set_came_back_start(core);
    }
    buf_drop(&name);
    sessions_set_snap_drop(&snap);
    lang_clear(a, &sessions_save_save_desc, &m);
    return s;
}

void sessions_restore_set_status(const struct sessions_core *core, struct buf *out) {
    const struct sessions_set_state *st = set_state(core);
    if (st->job != nullptr) {
        buf_format(out, "restoring %u of %u windows", st->job->done, st->job->total);
    }
}

bool sessions_restore_set_last(const struct sessions_core *core, str *out) {
    const struct sessions_set_state *st = set_state(core);
    if (!st->has_job_last) {
        return false;
    }
    *out = buf_str(&st->job_last);
    return true;
}

bool sessions_restore_set_restoring(const struct sessions_core *core) {
    return set_state(core)->job != nullptr;
}

// ss_restore_tell: signal SESSIONS_SET_RESTORED_CHANNEL while the restore has ended, and only then.
static void set_restore_tell(struct sessions_core *core) {
    const struct sessions_set_state *st = set_state(core);
    if (!st->started_seen) {
        return;
    }
    bool on = st->job == nullptr;
    sessions_channel_latch(core, STR(SESSIONS_SET_RESTORED_CHANNEL), on);
}

// --- The start -----------------------------------------------------------------------------------------

// What the server runs as it starts (start, nullptr for nothing), then the restore told.
static void set_started(struct sessions_core *core, void (*start)(struct sessions_core *core)) {
    set_state(core)->started_seen = true;
    if (start != nullptr) {
        start(core);
    }
    set_restore_tell(core);
}

// The start, as the run that holds it gets to it: data is the function (in a box, as a step's data is a pointer).
struct set_start_box {
    void (*start)(struct sessions_core *core);
};

static enum sessions_cmd_result set_started_step(struct sessions_core *core, struct sessions_sink *sink, void *data) {
    (void)sink;
    set_started(core, ((struct set_start_box *)data)->start);
    return SESSIONS_CMD_NORMAL;
}

static void set_start_box_drop(struct allocator *a, void *data) {
    ALLOC_DROP(a, (struct set_start_box *)data, 1);
}

void sessions_restore_set_started_later(struct sessions_core *core, void (*start)(struct sessions_core *core)) {
    struct set_start_box *box = ALLOC(core->a, struct set_start_box, 1);
    box->start = start;
    struct sessions_origin origin = {0};
    sessions_run_then(core, &origin, nullptr, set_started_step, box, set_start_box_drop, true);
}

// A menu of the session set's closed without a choice.
static void set_menu_closed(struct sessions_core *core, uint32_t client) {
    struct sessions_set_state *st = set_state(core);
    if (st->has_offer_client && st->offer_client == client) {
        st->has_offer_client = false;
        sessions_log_debug("session-set: offer closed without a choice");
    }
}

// A menu line with no key or action.
static struct sessions_menu_entry set_label(str label) {
    return (struct sessions_menu_entry){.label = label};
}

static struct sessions_menu_entry set_choice(str label, str key, struct sessions_action action) {
    return (struct sessions_menu_entry){.label = label, .has_key = true, .key = key, .has_action = true, .action = action};
}

// --- The offer -----------------------------------------------------------------------------------------

// ss_menu_text: text for a menu item, whose name is expanded as a format, appended to out.
static void set_menu_text(str text, struct buf *out) {
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '#') {
            buf_put_byte(out, '#');
        }
        buf_put_byte(out, text.ptr[i]);
    }
}

void sessions_set_ended_drop(struct sessions_set_ended *e) {
    buf_drop(&e->line);
    buf_drop(&e->report);
}

void sessions_set_ended_make(struct allocator *a, enum sessions_ending_how how, const str *report, const str *crash,
                             int64_t stopped, struct sessions_set_ended *e) {
    *e = (struct sessions_set_ended){0};
    buf_init(&e->line, a);
    buf_init(&e->report, a);
    if (how != SESSIONS_ENDING_UNKNOWN) {
        e->has_report = true;
        buf_put(&e->report, STR("-Report: "));
        set_menu_text(report != nullptr ? *report : STR(""), &e->report);
    }
    e->has_line = true;
    switch (how) {
    case SESSIONS_ENDING_CRASHED:
        buf_put(&e->line, STR("-ix crashed: "));
        set_menu_text(crash != nullptr ? *crash : STR(""), &e->line);
        e->title = " ix crashed ";
        e->logged = "after a crash";
        break;
    case SESSIONS_ENDING_KILLED:
        buf_put(&e->line, STR("-Something outside ix ended it: it left no crash record"));
        e->title = " ix was ended ";
        e->logged = "after an outside kill";
        break;
    case SESSIONS_ENDING_WINDOWS:
        buf_put(&e->line, STR("-Windows ended the session, and ix with it"));
        e->title = " Ended with Windows ";
        e->logged = "after Windows ended the session";
        break;
    case SESSIONS_ENDING_SIGNED_IN:
#ifdef _WIN32
        buf_put(&e->line, STR("-ix ended before this Windows sign-in, with no word from Windows"));
#else
        buf_put(&e->line, STR("-ix ended before this sign-in"));
#endif
        e->title = " Previous session set ";
        e->logged = "after an end before this sign-in";
        break;
    case SESSIONS_ENDING_UNKNOWN:
        if (stopped != 0) {
            buf_put(&e->line, STR("-ix was told to end"));
            e->title = " ix ended ";
            e->logged = "after being told to exit";
        } else {
            buf_put(&e->line, STR("-ix stopped while this PC was running, and nothing says why"));
            e->title = " Previous session set ";
            e->logged = "after a stop with no report";
        }
        break;
    }
}

// Appends s padded with spaces to width characters, as Rust's {:<width}.
static void set_pad(struct buf *out, str s, size_t width) {
    size_t chars = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (((unsigned)(unsigned char)s.ptr[i] & 0xC0u) != 0x80u) {
            chars++;
        }
    }
    buf_put(out, s);
    for (; chars < width; chars++) {
        buf_put_byte(out, ' ');
    }
}

void sessions_set_offer_lines(const struct sessions_set_snap *snap, const struct sessions_set_ended *ended, str when,
                              str day, struct platform_buf_list *out) {
    struct allocator *a = out->a;
    if (ended->has_line) {
        platform_buf_list_push(out, buf_str(&ended->line));
    }
    if (ended->has_report) {
        platform_buf_list_push(out, buf_str(&ended->report));
    }
    if (str_starts_with(when, STR("0"))) {
        when = str_slice(when, 1, set_minus(when.len, 1));
    }
    struct buf line;
    buf_init(&line, a);
    buf_format(&line, "-Last saved %.*s %.*s", (int)when.len, when.ptr, (int)day.len, day.ptr);
    platform_buf_list_push(out, buf_str(&line));
    platform_buf_list_push(out, STR(""));
    struct platform_buf_list seen;
    platform_buf_list_init(&seen, a);
    struct buf name;
    buf_init(&name, a);
    for (size_t i = 0; i < snap->nwindows; i++) {
        str session = set_at(&snap->windows[i], 4);
        if (set_list_contains(&seen, session)) {
            continue;
        }
        platform_buf_list_push(&seen, session);
        uint32_t windows = 0;
        uint32_t claude = 0;
        for (size_t k = 0; k < snap->nwindows; k++) {
            const struct platform_buf_list *x = &snap->windows[k];
            if (!str_eq(set_at(x, 4), session)) {
                continue;
            }
            windows++;
            for (size_t f = SESSIONS_SET_WINDOW_PANES + 1; f < x->len; f = set_plus(f, SESSIONS_SET_PANE_FIELDS)) {
                str id = buf_str(&x->items[f]);
                if (id.len != 0 && !str_starts_with(id, STR(SESSIONS_SET_SHELL_ID))) {
                    claude++;
                }
            }
        }
        buf_clear(&name);
        set_menu_text(session, &name);
        buf_clear(&line);
        buf_put_byte(&line, '-');
        set_pad(&line, buf_str(&name), 20);
        buf_format(&line, "%u window%s", windows, windows == 1 ? "" : "s");
        if (claude != 0) {
            buf_format(&line, ", %u Claude", claude);
        }
        platform_buf_list_push(out, buf_str(&line));
    }
    buf_drop(&name);
    platform_buf_list_drop(&seen);
    buf_drop(&line);
}

// The offer's two choices, the calls its menu entries hold (below).
static void set_offer_restore(struct sessions_core *core, const struct sessions_key_press *press, const void *data);
static void set_offer_fresh(struct sessions_core *core, const struct sessions_key_press *press, const void *data);

// ss_offer_menu: the offer, shown on client: false if it doesn't fit.
static bool set_offer_show(struct sessions_core *core, uint32_t client, const struct sessions_set_snap *snap,
                           const struct sessions_set_ended *ended) {
    struct allocator *a = core->a;
    struct sessions_tm now = sessions_localtime(set_now());
    struct sessions_tm seen = sessions_localtime(snap->seen);
    struct buf when;
    buf_init(&when, a);
    sessions_strftime(STR("%I:%M %p"), &seen, &when);
    struct buf day;
    buf_init(&day, a);
    if (seen.year == now.year && seen.yday == now.yday) {
        buf_put(&day, STR("today"));
    } else if (seen.year == now.year && seen.yday + 1 == now.yday) {
        buf_put(&day, STR("yesterday"));
    } else {
        sessions_strftime(STR("%A %b %d"), &seen, &day);
    }
    struct platform_buf_list lines;
    platform_buf_list_init(&lines, a);
    sessions_set_offer_lines(snap, ended, buf_str(&when), buf_str(&day), &lines);
    size_t count = set_plus(lines.len, 3);
    struct sessions_menu_entry *entries = ALLOC(a, struct sessions_menu_entry, count);
    for (size_t i = 0; i < lines.len; i++) {
        entries[i] = set_label(set_at(&lines, i));
    }
    entries[lines.len] = set_label(STR(""));
    struct sessions_action restore = sessions_action_call(a, SESSIONS_SET_OFFER_RESTORE, set_offer_restore, nullptr, 0);
    struct sessions_action fresh = sessions_action_call(a, SESSIONS_SET_OFFER_FRESH, set_offer_fresh, nullptr, 0);
    entries[set_plus(lines.len, 1)] = set_choice(STR("Restore"), STR("Enter"), restore);
    entries[set_plus(lines.len, 2)] = set_choice(STR("Start fresh"), STR("Escape"), fresh);
    bool shown = sessions_menu_show(core, client, str_from(ended->title), entries, count, set_menu_closed);
    ALLOC_DROP(a, entries, count);
    platform_buf_list_drop(&lines);
    buf_drop(&day);
    buf_drop(&when);
    return shown;
}

static void set_job_start_previous(struct sessions_core *core, struct sessions_set_snap *snap,
                                   const uint32_t *replace, const uint32_t *client, bool silent) {
    struct allocator *a = core->a;
    struct sessions_set_snap *snaps = ALLOC(a, struct sessions_set_snap, 1);
    snaps[0] = *snap;
    sessions_set_snap_init(snap, a);
    struct platform_buf_list files;
    platform_buf_list_init(&files, a);
    platform_buf_list_push(&files, STR(SET_PREVIOUS));
    set_job_start(core, snaps, 1, &files, replace, client, nullptr, nullptr, silent);
}

// ss_offer_choice: Enter restores the previous set in place of the client's session, or says how
// far the running restore is; Escape archives it.
static void set_offer_choice(struct sessions_core *core, const struct sessions_key_press *press, bool restore) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    st->has_offer_client = false;
    if (!press->has_client || !set_has_dir(core)) {
        return;
    }
    uint32_t client = press->client;
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    if (!set_previous(core, &snap)) {
        sessions_set_snap_drop(&snap);
        return;
    }
    const struct sessions_client *c = sessions_core_client(core, client);
    bool has_session = c != nullptr && c->has_session;
    uint32_t session = has_session ? c->session : 0;
    if (restore && st->job != nullptr) {
        struct buf status;
        buf_init(&status, a);
        sessions_restore_set_status(core, &status);
        sessions_status_message_set_for(core, &client, -1, false, false, true, buf_str(&status));
        buf_drop(&status);
    } else if (restore && has_session) {
        set_job_start_previous(core, &snap, &session, &client, false);
    } else {
        set_archive(core, &snap, true);
    }
    sessions_set_snap_drop(&snap);
}

static void set_offer_restore(struct sessions_core *core, const struct sessions_key_press *press, const void *data) {
    (void)data;
    set_offer_choice(core, press, true);
}

static void set_offer_fresh(struct sessions_core *core, const struct sessions_key_press *press, const void *data) {
    (void)data;
    set_offer_choice(core, press, false);
}

// ss_signed_in: when this sign-in began (@session-set-signin stands in for it in tests).
static int64_t set_signed_in(const struct sessions_core *core) {
    struct buf v;
    buf_init(&v, core->a);
    int64_t t = 0;
    if (set_own_option(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0}, STR("@session-set-signin"),
                       &v)) {
        t = sessions_set_strtoll(buf_str(&v));
    } else if (core->registry->has_flight && core->registry->flight.signed_in != nullptr) {
        t = core->registry->flight.signed_in();
    }
    buf_drop(&v);
    return t;
}

// ss_fresh_session: a new server's only session, if nothing is running in its shell now. Hidden sessions (a run's
// own, which the set never holds) aren't the person's and don't count.
static bool set_fresh_session(const struct sessions_core *core, uint32_t *out) {
    size_t shown = 0;
    uint32_t s = 0;
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (!sessions_session_hidden(e->session)) {
            shown = set_plus(shown, 1);
            s = e->id;
        }
    }
    if (shown != 1) {
        return false;
    }
    uint32_t p;
    if (!set_lone_shell(core, s) || !set_lone_pane(core, s, &p)) {
        return false;
    }
    const struct sessions_pane *wp = sessions_core_pane(core, p);
    if (wp == nullptr || wp->nwords != 0 || wp->run != nullptr || !wp->has_shell) {
        return false;
    }
    bool fresh;
    if (wp->native) {
        // The world's shell on a thread, with no process to look at: fresh while it is at its first start and the
        // person hasn't typed to it.
        fresh = wp->native_running && wp->native_starts == 1 && !wp->typed;
    } else {
        struct buf shell;
        buf_init(&shell, core->a);
        sessions_set_program_name(buf_str(&wp->shell), &shell);
        struct buf command;
        buf_init(&command, core->a);
        fresh = set_pane_command_now(core, p, &command) && ascii_same_fold(buf_str(&command), buf_str(&shell));
        buf_drop(&command);
        buf_drop(&shell);
    }
    if (fresh) {
        *out = s;
    }
    return fresh;
}

// How the server that saved snap ended, as the flight record says.
static enum sessions_ending_how set_ending(const struct sessions_core *core, const struct sessions_set_snap *snap) {
    if (!core->registry->has_flight || core->registry->flight.ended == nullptr) {
        return SESSIONS_ENDING_UNKNOWN;
    }
    struct sessions_flight_ending fe = {.how = SESSIONS_ENDING_UNKNOWN};
    buf_init(&fe.report, core->a);
    buf_init(&fe.reason, core->a);
    core->registry->flight.ended((uint32_t)snap->pid, snap->seen, &fe);
    buf_drop(&fe.report);
    buf_drop(&fe.reason);
    return fe.how;
}

// ss_restore_silent: rebuild the previous set (taken on success) in place of a new server's session, unasked, the
// save's tried marked first so a restore that fails or kills the server is offered next time. lost: the server that
// left it ended while the PC stayed up, said when it is done: a crash, or told to by the OS (a sign-out and in again so
// soon that the PC's sign-in began before it, or ix stopped by its service).
static bool set_restore_silent(struct sessions_core *core, struct sessions_set_snap *snap, uint32_t s,
                               const uint32_t *client, bool lost) {
    bool tried = true;
    if (!set_change(core, set_put_tried, &tried)) {
        return false;
    }
    const enum sessions_ending_how how = lost ? set_ending(core, snap) : SESSIONS_ENDING_UNKNOWN;
    struct sessions_log_field fields[] = {{STR("after"), set_after(lost, how), false}};
    sessions_log_event(STR("the previous session set is restored unasked"), fields, 1);
    set_job_start_previous(core, snap, &s, client, true);
    if (set_state(core)->job != nullptr) {
        set_state(core)->job->lost = lost;
        set_state(core)->job->how = how;
    }
    return true;
}

// The first client that can show the offer or the wait (with a name other than skip, if given).
static bool set_offer_target(const struct sessions_core *core, const str *skip, uint32_t *out) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (!set_client_can_show(e->client)) {
            continue;
        }
        if (skip != nullptr && str_eq(*skip, buf_str(&e->client->name))) {
            continue;
        }
        *out = e->id;
        return true;
    }
    return false;
}

// The client named name; false for none.
static bool set_client_named(const struct sessions_core *core, str name, uint32_t *out) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (str_eq(buf_str(&e->client->name), name)) {
            *out = e->id;
            return true;
        }
    }
    return false;
}

// How the server that saved snap ended, into ended: what the flight record says when it was lost while the PC
// stayed up, else the plain previous set's.
static void set_ended(struct sessions_core *core, const struct sessions_set_snap *snap, bool lost,
                      struct sessions_set_ended *ended_out) {
    struct allocator *a = core->a;
    struct sessions_set_ended ended;
    if (lost) {
        struct sessions_flight_ending fe = {.how = SESSIONS_ENDING_UNKNOWN};
        buf_init(&fe.report, a);
        buf_init(&fe.reason, a);
        if (core->registry->has_flight && core->registry->flight.ended != nullptr) {
            core->registry->flight.ended((uint32_t)snap->pid, snap->seen, &fe);
        }
        str report = buf_str(&fe.report);
        str reason = buf_str(&fe.reason);
        sessions_set_ended_make(a, fe.how, fe.has_report ? &report : nullptr, fe.has_reason ? &reason : nullptr,
                                snap->stopped, &ended);
        buf_drop(&fe.report);
        buf_drop(&fe.reason);
    } else {
        ended = (struct sessions_set_ended){.title = " Previous session set ", .logged = "as the previous set"};
        buf_init(&ended.line, a);
        buf_init(&ended.report, a);
    }
    *ended_out = ended;
}

// Offers the previous set on client c, how the server that saved it ended told if lost.
static void set_offer_on(struct sessions_core *core, uint32_t c, const struct sessions_set_snap *snap, bool lost) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    struct sessions_set_ended ended;
    set_ended(core, snap, lost, &ended);
    const struct sessions_client *cl = sessions_core_client(core, c);
    struct buf name;
    buf_init(&name, a);
    if (cl != nullptr) {
        buf_put(&name, buf_str(&cl->name));
    }
    if (!set_offer_show(core, c, snap, &ended)) {
        sessions_log_debug("session-set: %.*s too small for the offer", (int)name.len, name.ptr);
    } else {
        sessions_log_debug("session-set: offered on %.*s", (int)name.len, name.ptr);
        bool carried = st->has_offer_carried;
        st->has_offer_carried = false;
        buf_clear(&st->offer_carried);
        struct buf message;
        buf_init(&message, a);
        buf_format(&message, "session-set: offered %s%s", ended.logged,
                   carried ? ", carried over the hand-over" : "");
        sessions_server_add_message(core, buf_str(&message));
        buf_drop(&message);
        struct sessions_log_field fields[] = {{STR("as"), str_from(ended.logged), false}};
        sessions_log_event(STR("the previous session set is offered"), fields, 1);
        st->has_offer_client = true;
        st->offer_client = c;
    }
    buf_drop(&name);
    sessions_set_ended_drop(&ended);
}

void sessions_restore_set_offer_try(struct sessions_core *core) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || st->has_offer_client || st->job != nullptr || !set_has_dir(core) ||
        vt_map_count(&core->sessions) == 0) {
        return;
    }
    if (!st->set_aside) {
        set_take_earlier(core);
    }
    bool new_server = st->new_server && !st->upgraded;
    st->new_server = false;

    // The session to show is kept until a client can be put on it: the pass after a restore with no
    // client (the job's end's offer) would otherwise lose it.
    uint32_t c = 0;
    bool has_c = set_offer_target(core, nullptr, &c);
    if (has_c && st->has_show) {
        st->has_show = false;
        uint32_t s;
        if (sessions_session_find(core, buf_str(&st->show), &s)) {
            const struct sessions_client *cl = sessions_core_client(core, c);
            if (cl != nullptr && (!cl->has_session || cl->session != s)) {
                sessions_client_set_session(core, c, &s);
            }
        }
        buf_clear(&st->show);
    }

    // The offer the old build was showing goes back to the same client, if that client came across;
    // the world's window opens anew with each build, so then it is the first that can show it.
    uint32_t carried;
    if (st->has_offer_carried && set_client_named(core, buf_str(&st->offer_carried), &carried)) {
        c = carried;
        has_c = set_client_can_show(sessions_core_client(core, c));
    }

    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    if (!set_previous(core, &snap)) {
        sessions_set_snap_drop(&snap);
        st->has_offer_carried = false;
        buf_clear(&st->offer_carried);
        return;
    }
    // A crash's set comes back as a reboot's does, when nothing has been done in the new server yet: a set the person
    // has changed is offered, never overwritten.
    bool lost = snap.seen >= set_signed_in(core);
    uint32_t s;
    if (new_server && snap.nwindows != 0 && !set_tried(core) && set_fresh_session(core, &s) &&
        set_restore_silent(core, &snap, s, has_c ? &c : nullptr, lost)) {
        sessions_set_snap_drop(&snap);
        return;
    }
    if (has_c) {
        set_offer_on(core, c, &snap, lost);
    }
    sessions_set_snap_drop(&snap);
}

bool sessions_restore_set_offer_shown_on(const struct sessions_core *core, uint32_t client) {
    const struct sessions_set_state *st = set_state(core);
    return st->has_offer_client && st->offer_client == client;
}

bool sessions_restore_set_offer_carry(const struct sessions_core *core, str *name) {
    const struct sessions_set_state *st = set_state(core);
    if (!st->has_offer_client) {
        return false;
    }
    const struct sessions_client *c = sessions_core_client(core, st->offer_client);
    if (c == nullptr) {
        return false;
    }
    *name = buf_str(&c->name);
    return true;
}

void sessions_restore_set_upgraded(struct sessions_core *core, const str *offer) {
    struct sessions_set_state *st = set_state(core);
    st->upgraded = true;
    st->has_offer_carried = false;
    buf_clear(&st->offer_carried);
    if (offer != nullptr && offer->len != 0) {
        st->has_offer_carried = true;
        buf_put(&st->offer_carried, *offer);
    }
}

// Whether the world has no session of the person's (hidden ones are a run's own).
static bool set_nobody_there(const struct sessions_core *core) {
    bool nobody = true;
    for (size_t i = 0; i < vt_map_count(&core->sessions) && nobody; i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        nobody = sessions_session_hidden(e->session);
    }
    return nobody;
}

void sessions_restore_set_moved(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    // The old build began with the PC and nobody has signed in since: the set before it is still to come back.
    st->upgraded = st->upgraded && !set_nobody_there(core);
    if (st->has_offer_carried) {
        set_offer_soon(core);
    }
}

// session_set_offer_soon.
static void set_offer_soon(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || st->has_offer_client || !set_has_dir(core)) {
        return;
    }
    if (!st->offer_pending) {
        st->offer_pending = true;
        set_arm(core, SESSIONS_TIMER_SET_OFFER, 0);
    }
}

void sessions_restore_set_offer_soon(struct sessions_core *core) {
    set_offer_soon(core);
}

void sessions_restore_set_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    (void)n;
    switch (kind) {
    case SESSIONS_TIMER_SET_FLUSH:
        set_flush(core);
        break;
    case SESSIONS_TIMER_SET_PROGRAMS:
        set_programs(core);
        break;
    case SESSIONS_TIMER_SET_STEP:
        set_job_step(core);
        break;
    case SESSIONS_TIMER_SET_OFFER:
        set_state(core)->offer_pending = false;
        sessions_restore_set_offer_try(core);
        set_restore_tell(core);
        break;
    default:
        break;
    }
}

// What is typed as ix starts goes to the tab that was in front, not to the fresh shell whose place the set takes: the set
// is put back first, here and now. One that will be offered waits for its timer: what is typed would choose in its menu.
void sessions_restore_set_typed(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->offer_pending && st->job == nullptr && !st->upgraded) {
        if (!st->set_aside) {
            set_take_earlier(core);
        }
        uint32_t s;
        if (st->new_server && !set_tried(core) && set_fresh_session(core, &s)) {
            sessions_restore_set_timer(core, SESSIONS_TIMER_SET_OFFER, 0);
        }
    }
    while (st->job != nullptr && st->job->has_fresh) {
        set_job_step(core);
    }
}

bool sessions_restore_handing_over(const struct sessions_core *core) {
    return core->restore->upgrading;
}

// --- The state -----------------------------------------------------------------------------------------

struct sessions_restore_state *sessions_restore_state_new(struct allocator *a) {
    struct sessions_restore_state *st = ALLOC_ZEROED(a, struct sessions_restore_state, 1);
    sessions_handover_state_init(&st->handover, a);
    sessions_upgrade_state_init(&st->upgrade, a);
    struct sessions_set_state *s = &st->set;
    buf_init(&s->attached, a);
    buf_init(&s->show, a);
    buf_init(&s->last_sessions, a);
    buf_init(&s->job_last, a);
    buf_init(&s->offer_carried, a);
    buf_init(&s->came_back, a);
    return st;
}

void sessions_restore_state_free(struct allocator *a, struct sessions_restore_state *st) {
    if (st == nullptr) {
        return;
    }
    struct sessions_set_state *s = &st->set;
    if (s->job != nullptr) {
        set_job_free(a, s->job);
    }
    buf_drop(&s->attached);
    buf_drop(&s->show);
    buf_drop(&s->last_sessions);
    buf_drop(&s->job_last);
    buf_drop(&s->offer_carried);
    buf_drop(&s->came_back);
    if (s->save != nullptr) {
        save_close(s->save);
        ALLOC_DROP(a, s->save, 1);
    }
    if (s->came_line != nullptr) {
        sessions_door_line_free(s->came_line); // after the save's close, which stops its came
    }
    sessions_held_drop(a, &st->held);
    sessions_upgrade_state_drop(&st->upgrade);
    sessions_handover_state_drop(a, &st->handover);
    ALLOC_DROP(a, st, 1);
}

void sessions_restore_register(struct sessions_registry *r) {
    static const struct {
        const char *name;
        const char *note;
        sessions_call_fn *call;
    } handlers[] = {
        {SESSIONS_SET_OFFER_RESTORE, "restore the previous session set", set_offer_restore},
        {SESSIONS_SET_OFFER_FRESH, "archive the previous session set", set_offer_fresh},
    };
    for (size_t i = 0; i < sizeof handlers / sizeof handlers[0]; i++) {
        sessions_registry_handler(
            r, (struct sessions_handler){.name = handlers[i].name, .note = handlers[i].note, .tags = "",
                                         .call = handlers[i].call});
    }
}
