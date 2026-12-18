// house: counter
// The session set (session-set.c): a server whose global option @session-set-dir names a folder
// keeps live/<socket>.set there, everything needed to rebuild its sessions, tabs and panes after a
// reboot or a crash, written by the server itself whenever something it holds changes
// (sessions_restore_set_changed, from every command, notification and reported folder, written
// only when the result differs from the last one). What each pane runs is looked up apart from
// that, a second after a pane prints (sessions_restore_set_output). The snapshots, closed-windows
// and the ready file are read from disk, so this file is counter code.
//
// A snapshot is lines of tab-separated fields (set_field escapes them): a version line, then
// start, pid, seen, closed, stopped, restoring, attached and socket, then one line per tab,
// sessions in the sessions row's order: "window", its place in its session, its size, and the line
// that brings the tab back. That last line is kept on the tab too: when a tab is destroyed (killed,
// or its last pane exited, but not moved) it goes on top of closed-windows in the same folder, and
// `tab reopen` takes it off again. Nothing is recorded while the server itself shuts down, or
// while Windows ends the session. The files are laid out as tmux's session-set.c's are, under a first
// line of our own: a file with any other is not this world's, and is set aside (set_not_ours).
//
// The snapshot an earlier server of the same name left is the previous set: the first write sets
// it aside as live/<socket>-previous.set, and the first client to attach is offered it in a menu.
// Restore rebuilds it in place of the fresh session the client opened in; Start fresh archives
// it; until one or the other, it stays the offer, whatever later servers leave. `session restore`
// rebuilds any snapshot the same way, beside the server's own sessions.
// archive/ keeps the last SESSIONS_SET_ARCHIVE_MAX. A server that took over a running one
// (upgrade-server) lost nothing, so its own snapshot is never an offer; one the old build had open
// holds no hand-over, and is shown again (ORD-114).
//
// A restore is a job of steps, one a tab, run off the global queue with a turn of the server's
// loop between them, so clients are answered while it runs. Each step is what it does as plain data
// (a session made, a tab opened, its panes split, its layout and name, its active pane by its place),
// done by calling the functions that do the work as the step runs: nothing is queued, no request is
// built and nothing is printed (kb ix-is-functions-commands-only-in-the-shell). A reopen is the same,
// done at once. A set last saved before this sign-in is
// rebuilt with no offer (a silent restore), and a marker, live/<socket>-previous.tried, keeps one
// that failed from running again unasked.
//
// What a pane comes back as is decided when it is saved. A pane with a Claude Code or Codex
// session (the pane options @claude-session and @claude-cwd, or the @codex- pair) resumes it
// (`ix fzt-automate resume-claude <id>`, `codex --no-daemon resume <id>`). The world's shell comes back
// as it was, from the save its pane option @shell-session names (`shell --resume <id>`, ix/shell). Any other pane started
// with a command saves it and reruns it, unless set_pane_rerun says not to. The rest are shells in
// their folders, as is a pane whose program can't start (`tab new -R`), which
// sessions_restore_set_start_failed reports.
//
// The hold (AHT-206) looks at its ready file from a reactor timer in the loop, every
// SESSIONS_SET_READY_EVERY_MS, where the Rust watched it from a thread of its own.
//
// From tmux's session-set.c (this fork's own file, which names no copyright holder).
// ISC licence: see COPYING.
#include "sessions/restore.h"

#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/core.h"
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
#include "sessions/status.h"
#include "sessions/tab.h"
#include "sessions/world_shell.h"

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

static bool set_eq_ignore_case(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i];
        char y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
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

// --- Files ---------------------------------------------------------------------------------------------

static void set_mkdir(str path) {
    struct error err;
    (void)platform_dir_create_all(path, &err);
}

// ss_write_file: a file replaced as one step, through <path>.tmp.
STATUS static enum status set_write_file(struct allocator *a, str path, str data, struct error *err) {
    struct buf tmp;
    buf_init(&tmp, a);
    buf_put(&tmp, path);
    buf_put(&tmp, STR(".tmp"));
    enum status st = platform_file_write(buf_str(&tmp), data, err);
    if (st == status_ok) {
        st = platform_file_rename(buf_str(&tmp), path, err);
    }
    if (st != status_ok) {
        struct error ignored;
        (void)platform_file_remove(buf_str(&tmp), &ignored);
    }
    buf_drop(&tmp);
    return st;
}

// ss_read_file: false if it can't be read.
static bool set_read_file(str path, struct buf *out) {
    struct error err;
    buf_clear(out);
    return platform_file_read(path, out, &err) == status_ok;
}

// ss_snapshot_path: live/<socket><suffix>.set, making the folders.
static void set_snapshot_path(const struct sessions_core *core, str dir, str suffix, struct buf *out) {
    struct buf live;
    buf_init(&live, core->a);
    buf_format(&live, "%.*s/live", (int)dir.len, dir.ptr);
    set_mkdir(dir);
    set_mkdir(buf_str(&live));
    str socket = set_socket_name(core);
    buf_clear(out);
    buf_format(out, "%.*s/%.*s%.*s.set", (int)live.len, live.ptr, (int)socket.len, socket.ptr, (int)suffix.len,
               suffix.ptr);
    buf_drop(&live);
}

static void set_tried_path(const struct sessions_core *core, str dir, struct buf *out) {
    str socket = set_socket_name(core);
    buf_clear(out);
    buf_format(out, "%.*s/live/%.*s-previous.tried", (int)dir.len, dir.ptr, (int)socket.len, socket.ptr);
}

// ss_tried: has a silent restore already started on the previous set?
static bool set_tried(const struct sessions_core *core, str dir) {
    struct buf p;
    buf_init(&p, core->a);
    set_tried_path(core, dir, &p);
    bool tried = platform_file_exists(buf_str(&p));
    buf_drop(&p);
    return tried;
}

// An archived snapshot, for the prune's order.
struct set_archived {
    int64_t mtime;
    struct buf name;
};

// Newest first: later modification time (whole seconds), then later name.
static bool set_archived_before(const struct set_archived *x, const struct set_archived *y) {
    if (x->mtime != y->mtime) {
        return x->mtime > y->mtime;
    }
    return str_compare(buf_str(&x->name), buf_str(&y->name)) > 0;
}

void sessions_set_prune(str archive) {
    struct allocator *a = alloc_heap();
    struct platform_buf_list names;
    platform_buf_list_init(&names, a);
    struct error err;
    if (platform_dir_list(archive, &names, &err) != status_ok) {
        platform_buf_list_drop(&names);
        return;
    }
    struct set_archived *entries = names.len == 0 ? nullptr : ALLOC(a, struct set_archived, names.len);
    size_t n = 0;
    struct buf path;
    buf_init(&path, a);
    for (size_t i = 0; i < names.len; i++) {
        str name = set_at(&names, i);
        if (!str_ends_with(name, STR(".set"))) {
            continue;
        }
        buf_clear(&path);
        buf_format(&path, "%.*s/%.*s", (int)archive.len, archive.ptr, (int)name.len, name.ptr);
        int64_t mtime;
        if (!platform_is_file(buf_str(&path)) || platform_file_modified(buf_str(&path), &mtime, &err) != status_ok) {
            continue;
        }
        struct set_archived e = {.mtime = mtime};
        buf_init(&e.name, a);
        buf_put(&e.name, name);
        // Insertion into place, newest first.
        size_t at = n;
        while (at > 0 && set_archived_before(&e, &entries[set_minus(at, 1)])) {
            entries[at] = entries[set_minus(at, 1)];
            at--;
        }
        entries[at] = e;
        n++;
    }
    for (size_t i = 0; i < n; i++) {
        if (i >= SESSIONS_SET_ARCHIVE_MAX) {
            buf_clear(&path);
            buf_format(&path, "%.*s/%.*s", (int)archive.len, archive.ptr, (int)entries[i].name.len,
                       entries[i].name.ptr);
            (void)platform_file_remove(buf_str(&path), &err);
        }
        buf_drop(&entries[i].name);
    }
    buf_drop(&path);
    if (entries != nullptr) {
        ALLOC_DROP(a, entries, names.len);
    }
    platform_buf_list_drop(&names);
}

// ss_archive: a snapshot moved to archive/, named by its server's socket and start time.
static void set_archive(const struct sessions_core *core, str dir, str path, const struct sessions_set_snap *snap) {
    struct allocator *a = core->a;
    str name = snap != nullptr && snap->socket.len != 0 ? set_base_name(buf_str(&snap->socket)) : set_socket_name(core);
    int64_t start = snap != nullptr ? snap->start : set_now();
    struct buf archive;
    buf_init(&archive, a);
    buf_format(&archive, "%.*s/archive", (int)dir.len, dir.ptr);
    set_mkdir(buf_str(&archive));
    struct buf to;
    buf_init(&to, a);
    buf_format(&to, "%.*s/%.*s-%lld.set", (int)archive.len, archive.ptr, (int)name.len, name.ptr, (long long)start);
    struct error err;
    if (!str_eq(path, buf_str(&to)) && platform_file_rename(path, buf_str(&to), &err) != status_ok) {
        sessions_log_debug("session-set: can't archive %.*s", (int)path.len, path.ptr);
    }
    sessions_set_prune(buf_str(&archive));
    struct buf previous;
    buf_init(&previous, a);
    set_snapshot_path(core, dir, STR("-previous"), &previous);
    if (!platform_file_exists(buf_str(&previous))) {
        set_tried_path(core, dir, &previous);
        (void)platform_file_remove(buf_str(&previous), &err);
    }
    buf_drop(&previous);
    buf_drop(&to);
    buf_drop(&archive);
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

// ss_snap_read: false if the file is missing or is not a snapshot.
static bool set_read_snap(struct allocator *a, str path, struct sessions_set_snap *snap) {
    struct buf data;
    buf_init(&data, a);
    sessions_set_snap_init(snap, a);
    bool ok = set_read_file(path, &data) && sessions_set_parse_snap(buf_str(&data), snap);
    buf_drop(&data);
    return ok;
}

void sessions_set_parse_closed(str data, struct buf *out) {
    if (str_starts_with(data, STR(SESSIONS_SET_VERSION "\n"))) {
        size_t n = sizeof SESSIONS_SET_VERSION;
        buf_put(out, str_slice(data, n, set_minus(data.len, n)));
    }
}

// ss_closed_path.
static void set_closed_path(str dir, struct buf *out) {
    set_mkdir(dir);
    buf_clear(out);
    buf_format(out, "%.*s/closed-windows", (int)dir.len, dir.ptr);
}

// ss_closed_write.
STATUS static enum status set_closed_write(struct allocator *a, str path, str body, struct error *err) {
    struct buf text;
    buf_init(&text, a);
    buf_put(&text, STR(SESSIONS_SET_VERSION "\n"));
    buf_put(&text, body);
    enum status st = set_write_file(a, path, buf_str(&text), err);
    buf_drop(&text);
    return st;
}

void sessions_set_closed_push(str old, int64_t time, str line, struct buf *out) {
    size_t kept = 0;
    size_t end = old.len;
    for (size_t i = 0; i < old.len; i++) {
        if (kept == SESSIONS_SET_CLOSED_MAX - 1) {
            end = i;
            break;
        }
        if (old.ptr[i] == '\n') {
            kept++;
        }
    }
    buf_format(out, "%lld", (long long)time);
    buf_put(out, line);
    buf_put_byte(out, '\n');
    buf_put(out, str_slice(old, 0, end));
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
    if (dot != name.len && set_eq_ignore_case(str_slice(name, dot, set_minus(name.len, dot)), STR(".exe"))) {
        buf_put(out, str_slice(name, 0, dot));
        return;
    }
    buf_put(out, name);
}

void sessions_set_line_program(str line, struct buf *out) {
    char quote = 0;
    if (line.len != 0 && (line.ptr[0] == '"' || line.ptr[0] == '\'')) {
        quote = line.ptr[0];
        line = str_slice(line, 1, set_minus(line.len, 1));
    }
    size_t end = line.len;
    for (size_t i = 0; i < line.len; i++) {
        char c = line.ptr[i];
        if (quote != 0 ? c == quote : c == ' ' || c == '\t') {
            end = i;
            break;
        }
    }
    sessions_set_program_name(str_slice(line, 0, end), out);
}

// Is a pane's program the world's own file?
static bool set_pane_runs_world(const struct sessions_core *core, const struct sessions_pane *p) {
    if (p->nwords == 0) {
        return false;
    }
    struct buf program;
    buf_init(&program, core->a);
    sessions_set_line_program(buf_str(&p->words[0]), &program);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    struct buf name;
    buf_init(&name, core->a);
    sessions_set_program_name(buf_str(&world), &name);
    bool is = set_eq_ignore_case(buf_str(&name), buf_str(&program));
    buf_drop(&name);
    buf_drop(&world);
    buf_drop(&program);
    return is;
}

// A pane's words as the program it runs and its arguments, onto out: without the world's file before one of
// its apps, and the line's own words where the world's shell was given a line to run or the pane one word.
static void set_pane_line(const struct sessions_core *core, const struct sessions_pane *p, struct platform_buf_list *out) {
    size_t at = p->nwords > 1 && set_pane_runs_world(core, p) ? 1 : 0;
    if (p->nwords == set_plus(at, 3) && str_eq(buf_str(&p->words[at]), STR(SESSIONS_SHELL_ROLE)) &&
        str_eq(buf_str(&p->words[set_plus(at, 1)]), STR("-c"))) {
        at = set_plus(at, 2);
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
    size_t word = set_eq_ignore_case(buf_str(&name), STR("fzt-automate")) ? 1 : 0;
    str given = word == 0 ? buf_str(&name) : set_at(line, word);
    bool agent = false;
    for (size_t i = 0; i < sizeof agents / sizeof agents[0] && !agent; i++) {
        agent = set_eq_ignore_case(given, str_from(agents[i]));
    }
    buf_drop(&name);
    return agent;
}

// Whether a pane runs the world's shell for a person to type at: no words, or the shell's alone.
static bool set_pane_is_shell(const struct sessions_core *core, const struct sessions_pane *p) {
    struct platform_buf_list line;
    platform_buf_list_init(&line, core->a);
    set_pane_line(core, p, &line);
    bool shell = line.len == 0 || (line.len == 1 && str_eq(set_at(&line, 0), STR(SESSIONS_SHELL_ROLE)));
    platform_buf_list_drop(&line);
    return shell;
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

// cmd_stringify_argv: a pane's words as one line, each quoted where it needs to be. The world's own file
// is written SESSIONS_SET_WORLD, since the build that runs the line again isn't the one that ran it.
static void set_stringify(const struct sessions_core *core, const struct sessions_pane *p, struct buf *out) {
    struct allocator *a = core->a;
    str *words = ALLOC(a, str, p->nwords);
    for (size_t i = 0; i < p->nwords; i++) {
        words[i] = buf_str(&p->words[i]);
    }
    if (set_pane_runs_world(core, p)) {
        words[0] = STR(SESSIONS_SET_WORLD);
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
    size_t active = 0;
    for (size_t i = 0; w->has_active && i < w->panes.len; i++) {
        if (w->panes.items[i] == w->active) {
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
    for (size_t i = 0; i < w->panes.len; i++) {
        uint32_t p = w->panes.items[i];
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
            if (sp != nullptr && !set_pane_is_shell(core, sp)) {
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

// A file here that this world can't have written (its first line isn't today's) is set aside: renamed
// beside itself, and said in the log. The Rust ix's are, whose tabs name programs that are gone.
static void set_not_ours(struct allocator *a, str path) {
    struct buf data;
    buf_init(&data, a);
    if (set_read_file(path, &data) && !str_starts_with(buf_str(&data), STR(SESSIONS_SET_VERSION "\n"))) {
        struct buf to;
        buf_init(&to, a);
        buf_format(&to, "%.*s.not-ours-%lld", (int)path.len, path.ptr, (long long)set_now());
        struct error err;
        bool moved = platform_file_rename(path, buf_str(&to), &err) == status_ok;
        struct sessions_log_field fields[] = {{STR("file"), path, false},
                                              {moved ? STR("to") : STR("error"), moved ? buf_str(&to) : error_text(&err), false}};
        if (moved) {
            sessions_log_event(STR("a saved set of tabs that this ix didn't write is set aside"), fields, 2);
        } else {
            sessions_log_message(STR("a saved set of tabs that this ix didn't write can't be set aside"), fields, 2);
        }
        buf_drop(&to);
    }
    buf_drop(&data);
}

// ss_take_earlier: before the first write, the snapshot an earlier server of this name left
// becomes the previous set. One that ended with its last session, that no client ever showed, or
// left by a server that died in a silent restore, is archived instead, and so is any while a
// previous set is there that nobody has taken or turned down (a second crash): that one stays offered.
// An upgraded server keeps its start time, so its own snapshot stays and the session its client
// showed carries over.
static void set_take_earlier(struct sessions_core *core, str dir) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    st->set_aside = true;
    st->new_server = true;
    struct buf path;
    buf_init(&path, a);
    set_closed_path(dir, &path);
    set_not_ours(a, buf_str(&path));
    set_snapshot_path(core, dir, STR("-previous"), &path);
    set_not_ours(a, buf_str(&path));
    set_snapshot_path(core, dir, STR(""), &path);
    set_not_ours(a, buf_str(&path));
    set_snapshot_path(core, dir, STR(""), &path);
    struct sessions_set_snap snap;
    struct buf data;
    buf_init(&data, a);
    if (!set_read_snap(a, buf_str(&path), &snap)) {
        if (set_read_file(buf_str(&path), &data)) {
            set_archive(core, dir, buf_str(&path), nullptr);
        }
    } else if (snap.start == core->start_time / 1000000000) {
        st->new_server = false;
        if (!st->has_attached && snap.attached.len != 0) {
            st->has_attached = true;
            set_copy(&st->attached, buf_str(&snap.attached));
        }
    } else if (snap.restoring != 0 || snap.closed != 0 || snap.attached.len == 0 || set_tried(core, dir)) {
        set_archive(core, dir, buf_str(&path), &snap);
    } else {
        struct buf previous;
        buf_init(&previous, a);
        set_snapshot_path(core, dir, STR("-previous"), &previous);
        struct sessions_set_snap old;
        if (set_read_snap(a, buf_str(&previous), &old)) {
            // Neither taken nor turned down yet: it stays the offer.
            set_archive(core, dir, buf_str(&path), &snap);
            sessions_set_snap_drop(&old);
        } else {
            if (set_read_file(buf_str(&previous), &data)) {
                set_archive(core, dir, buf_str(&previous), nullptr);
            }
            struct error err;
            if (platform_file_rename(buf_str(&path), buf_str(&previous), &err) != status_ok) {
                sessions_log_debug("session-set: can't set aside %.*s", (int)path.len, path.ptr);
            }
        }
        buf_drop(&previous);
    }
    sessions_set_snap_drop(&snap);
    buf_drop(&data);
    buf_drop(&path);
}

// ss_write.
STATUS static enum status set_write(struct sessions_core *core, str dir, str sessions, int64_t closed,
                                    int64_t stopped) {
    struct allocator *a = core->a;
    if (!set_state(core)->set_aside) {
        set_take_earlier(core, dir);
    }
    struct buf path;
    buf_init(&path, a);
    set_snapshot_path(core, dir, STR(""), &path);
    struct buf text;
    buf_init(&text, a);
    set_snapshot_text(core, sessions, closed, stopped, &text);
    struct error err;
    enum status st = set_write_file(a, buf_str(&path), buf_str(&text), &err);
    if (st != status_ok) {
        sessions_log_debug("session-set: can't write %.*s: %.*s", (int)path.len, path.ptr, (int)error_text(&err).len, error_text(&err).ptr);
    }
    buf_drop(&text);
    buf_drop(&path);
    return st;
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

// A client attached to a session and not a control client.
static bool set_client_shows_session(const struct sessions_client *c) {
    return c->has_session && (c->flags & SESSIONS_CLIENT_CONTROL) == 0;
}

// A client that can show a menu: it has a session, shows no overlay, and isn't a control client,
// dead, exiting or suspended.
static bool set_client_can_show(const struct sessions_client *c) {
    return c->has_session && c->overlay == nullptr &&
           (c->flags & (SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXIT |
                        SESSIONS_CLIENT_SUSPENDED)) == 0;
}

static void set_offer_soon(struct sessions_core *core);

// ss_flush: write the snapshot if anything in it has changed since the last one written. A write
// that fails (a reader holding the file) is tried again a second later.
static void set_flush(struct sessions_core *core) {
    struct allocator *a = core->a;
    uint64_t started = platform_timer_ms();
    struct sessions_set_state *st = set_state(core);
    st->pending = false;
    if (st->stopped || platform_shutting_down() || vt_map_count(&core->sessions) == 0) {
        return;
    }
    struct buf dir;
    buf_init(&dir, a);
    if (!set_dir(core, &dir)) {
        buf_drop(&dir);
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
        buf_drop(&dir);
        return;
    }
    struct buf sessions;
    buf_init(&sessions, a);
    buf_put(&sessions, buf_str(&st->last_sessions));
    enum status written = set_write(core, buf_str(&dir), buf_str(&sessions), 0, 0);
    buf_drop(&sessions);
    buf_drop(&dir);
    if (written != status_ok) {
        set_schedule(core, 1000);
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
    if (!st->stopped && !platform_shutting_down() && st->has_last_sessions) {
        struct buf dir;
        buf_init(&dir, core->a);
        if (set_dir(core, &dir)) {
            struct buf sessions;
            buf_init(&sessions, core->a);
            buf_put(&sessions, buf_str(&st->last_sessions));
            (void)set_write(core, buf_str(&dir), buf_str(&sessions), 0, set_now());
            buf_drop(&sessions);
        }
        buf_drop(&dir);
    }
    st->stopped = true;
    set_job_end(core, false);
}

void sessions_restore_set_closed(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || platform_shutting_down() || !st->has_last_sessions) {
        return;
    }
    struct buf dir;
    buf_init(&dir, core->a);
    if (!set_dir(core, &dir)) {
        buf_drop(&dir);
        return;
    }
    struct buf sessions;
    buf_init(&sessions, core->a);
    buf_put(&sessions, buf_str(&st->last_sessions));
    (void)set_write(core, buf_str(&dir), buf_str(&sessions), set_now(), 0);
    buf_drop(&sessions);
    buf_drop(&dir);
    st->stopped = true;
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
    struct buf dir;
    buf_init(&dir, a);
    if (!st->stopped && !platform_shutting_down() && set_dir(core, &dir)) {
        struct buf path;
        buf_init(&path, a);
        set_closed_path(buf_str(&dir), &path);
        struct buf data;
        buf_init(&data, a);
        struct buf old;
        buf_init(&old, a);
        if (set_read_file(buf_str(&path), &data)) {
            sessions_set_parse_closed(buf_str(&data), &old);
        }
        struct buf body;
        buf_init(&body, a);
        sessions_set_closed_push(buf_str(&old), set_now(), buf_str(&w->session_set_line), &body);
        struct error err;
        if (set_closed_write(a, buf_str(&path), buf_str(&body), &err) != status_ok) {
            sessions_log_debug("session-set: can't write %.*s", (int)path.len, path.ptr);
        }
        buf_drop(&body);
        buf_drop(&old);
        buf_drop(&data);
        buf_drop(&path);
    }
    buf_drop(&dir);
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
        struct sessions_tab_open_how how = {.session = s,
                                            .at = d->has_idx ? &d->idx : nullptr,
                                            .after = d->after,
                                            .before = d->before,
                                            .app = buf_str(&d->text),
                                            .program = d->program,
                                            .options = &d->options,
                                            .detached = d->detached,
                                            .native = d->native,
                                            .keep_shell_on_failure = true,
                                            .client = client};
        return sessions_tab_open(core, &how, &tab, nullptr, err);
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
        struct sessions_pane_split_how how = {.client = client,
                                              .pane = pane,
                                              .program = d->program,
                                              .native = d->native,
                                              .keep_shell_on_failure = true};
        return sessions_pane_split_with(core, &how, nullptr, err);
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
        size_t tag = STR(SESSIONS_SET_SHELL_ID).len;
        lang_strs_push(a, &p->argv, STR("shell"));
        lang_strs_push(a, &p->argv, STR("--resume"));
        lang_strs_push(a, &p->argv, str_slice(id, tag, set_minus(id.len, tag)));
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
    struct buf world;
    buf_init(&world, a);
    platform_world_file(&world);
    lang_strs_push(a, &p->argv, buf_str(&world));
    buf_drop(&world);
    lang_strs_push(a, &p->argv, STR("fzt-automate"));
    lang_strs_push(a, &p->argv, STR("resume-claude"));
    lang_strs_push(a, &p->argv, id);
    return p;
}

struct lang_program *sessions_set_pane_program(struct allocator *a, str folder, str id, str start, bool *rerun) {
    struct lang_program *p = sessions_set_resume_program(a, id);
    if (p != nullptr) {
        p->working_directory = lang_str_copy(a, folder);
        *rerun = false;
        return p;
    }
    p = lang_new(a, &lang_program_desc);
    if (start.len != 0) {
        struct lang_strs words = {0};
        struct error err;
        if (lang_words_split(a, start, &words, &err) != status_ok) {
            lang_strs_drop(a, &words);
            lang_strs_push(a, &words, start);
        }
        struct buf world;
        buf_init(&world, a);
        platform_world_file(&world);
        for (size_t i = 0; i < words.len; i++) {
            bool file = i == 0 && str_eq(words.items[i], STR(SESSIONS_SET_WORLD));
            lang_strs_push(a, &p->argv, file ? buf_str(&world) : words.items[i]);
        }
        buf_drop(&world);
        lang_strs_drop(a, &words);
    }
    *rerun = p->argv.len != 0;
    p->working_directory = lang_str_copy(a, folder);
    return p;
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
    d->native = set_pane_native(f, panes_at);
}

// A tab's panes after its first, its layout and name: what finishes a tab made at where, from its
// fields f (a window line's or a closed-windows line's), panes at panes_at.
static void set_finish_tab(struct allocator *a, struct sessions_set_dos *out, struct set_where where,
                           const struct platform_buf_list *f, size_t panes_at, str layout, str name, uint64_t flags) {
    size_t panes = set_minus(f->len, panes_at) / SESSIONS_SET_PANE_FIELDS;
    for (size_t p = 1; p < panes; p++) {
        size_t at = set_plus(panes_at, set_times(p, SESSIONS_SET_PANE_FIELDS));
        bool rerun;
        struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_PANE_SPLIT, where);
        d->program = sessions_set_pane_program(a, set_at(f, at), set_at(f, set_plus(at, 1)), set_at(f, set_plus(at, 3)),
                                               &rerun);
        d->native = set_pane_native(f, at);
    }
    struct sessions_set_do *d = set_do_push(a, out, SESSIONS_SET_DO_LAYOUT, where);
    buf_put(&d->text, layout);
    if ((flags & SESSIONS_SET_AUTONAME) == 0) {
        d = set_do_push(a, out, SESSIONS_SET_DO_TAB_RENAME, where);
        buf_put(&d->text, name);
    }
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
    struct buf dir;
    buf_init(&dir, a);
    if (!set_dir(core, &dir)) {
        buf_drop(&dir);
        error_set(err, "@session-set-dir is not set");
        return status_failed;
    }
    if (!set_state(core)->set_aside) {
        set_take_earlier(core, buf_str(&dir));
    }
    struct buf path;
    buf_init(&path, a);
    set_closed_path(buf_str(&dir), &path);
    buf_drop(&dir);
    struct buf raw;
    buf_init(&raw, a);
    struct buf data;
    buf_init(&data, a);
    if (set_read_file(buf_str(&path), &raw)) {
        sessions_set_parse_closed(buf_str(&raw), &data);
    }
    buf_drop(&raw);
    enum status st = status_ok;
    struct platform_buf_list f;
    platform_buf_list_init(&f, a);
    if (data.len == 0) {
        error_set(err, "no closed window to reopen");
        st = status_failed;
    } else {
        str all = buf_str(&data);
        size_t nl = str_find(all, STR("\n"));
        str first = str_slice(all, 0, nl);
        str rest = nl == all.len ? STR("") : str_slice(all, set_plus(nl, 1), set_minus(all.len, set_plus(nl, 1)));
        struct error werr;
        if (set_closed_write(a, buf_str(&path), rest, &werr) != status_ok) {
            error_set(err, "can't update closed-windows");
            st = status_failed;
        } else {
            // closedAt session path position flags name layout active marks effect panes...
            sessions_set_split(first, &f);
            if (!sessions_set_fields_ok(f.len, SESSIONS_SET_CLOSED_MARKS)) {
                error_set(err, "a closed-windows line is malformed");
                st = status_failed;
            }
        }
    }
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
    buf_drop(&data);
    buf_drop(&path);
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
    bool lone = set_pane_command(core, p, &command) && set_eq_ignore_case(buf_str(&command), buf_str(&shell));
    buf_drop(&shell);
    buf_drop(&command);
    return lone;
}

// ss_job_show: the restore's progress on every attached client.
static void set_job_show(struct sessions_core *core, str status, int64_t delay) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (set_client_shows_session(e->client)) {
            uint32_t c = e->id;
            sessions_status_message_set_for(core, &c, delay, false, true, false, status);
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
    platform_buf_list_drop(&job->files);
    for (size_t i = 0; i < job->nsnaps; i++) {
        sessions_set_snap_drop(&job->snaps[i]);
    }
    if (job->snaps != nullptr) {
        ALLOC_DROP(a, job->snaps, job->nsnaps);
    }
    if (job->held != nullptr) {
        ALLOC_DROP(a, job->held, job->held_cap);
    }
    buf_drop(&job->fresh);
    ALLOC_DROP(a, job, 1);
}

// ss_job_start: start a job that rebuilds snaps (taken, read from files, taken).
static void set_job_start(struct sessions_core *core, struct sessions_set_snap *snaps, size_t nsnaps,
                          struct platform_buf_list *files, const uint32_t *replace, const uint32_t *client,
                          const uint64_t *item, const uint32_t *item_client, bool silent) {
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
    struct sessions_set_plan plan;
    sessions_set_plan_make(a, snaps, nsnaps, set_core_taken, core, has_replace ? &rn : nullptr, buf_str(&aside),
                           cl != nullptr ? &client_name : nullptr, (uint32_t)base, &plan);
    buf_drop(&aside);

    struct sessions_set_job *job = ALLOC_ZEROED(a, struct sessions_set_job, 1);
    buf_init(&job->failures, a);
    buf_init(&job->shells, a);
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
    if (item != nullptr) {
        job->has_item = true;
        job->item = *item;
        job->has_item_client = item_client != nullptr;
        job->item_client = item_client != nullptr ? *item_client : 0;
    }
    if (silent && has_replace) {
        job->has_fresh = true;
        buf_put(&job->fresh, buf_str(&replace_name));
    }
    struct buf dir;
    buf_init(&dir, a);
    if (set_dir(core, &dir)) {
        struct buf previous;
        buf_init(&previous, a);
        set_snapshot_path(core, buf_str(&dir), STR("-previous"), &previous);
        job->previous = set_list_contains(files, buf_str(&previous));
        buf_drop(&previous);
    }
    buf_drop(&dir);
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
}

// ss_job_end: the job is over. done means it ran to its end, so its snapshots go to the archive; a
// job ended by the server shutting down leaves them to be offered again. Everything waiting on it
// carries on.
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
    bool problem = job->failed != 0 || job->shells.len != 0;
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
        set_job_show(core, buf_str(&result), -1);
        struct buf dir;
        buf_init(&dir, a);
        if (set_dir(core, &dir) && !undone) {
            for (size_t i = 0; i < job->files.len && i < job->nsnaps; i++) {
                set_archive(core, buf_str(&dir), set_at(&job->files, i), &job->snaps[i]);
            }
        }
        buf_drop(&dir);
        if (job->has_fresh) {
            sessions_server_add_message(core, undone ? STR("session-set: restore after a reboot failed")
                                                     : STR("session-set: restored after a reboot"));
            set_offer_soon(core);
        } else if (st->after_hold) {
            // The restore the hold kept.
            set_offer_soon(core);
        }
    }
    if (job->has_item) {
        bool dead = false;
        if (job->has_item_client) {
            const struct sessions_client *c = sessions_core_client(core, job->item_client);
            dead = c != nullptr && (c->flags & SESSIONS_CLIENT_DEAD) != 0;
        }
        if (done && problem && !dead) {
            struct sessions_item *item = sessions_queue_find(core, job->item);
            if (item != nullptr) {
                sessions_item_error(item, buf_str(&result));
            }
        }
        sessions_queue_continue(core, job->item);
    }
    for (size_t i = 0; i < job->held_len; i++) {
        sessions_queue_continue(core, job->held[i]);
    }
    buf_drop(&result);
    set_job_free(a, job);
    st->written = false;
    sessions_restore_set_changed(core);
    set_restore_tell(core);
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
    set_job_show(core, buf_str(&message), -1);
    buf_drop(&message);
}

enum status sessions_restore_set_restore(struct sessions_core *core, const str *paths, size_t n,
                                         const uint32_t *client, const uint64_t *item, const uint32_t *item_client,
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
    set_job_start(core, snaps, n, &files, nullptr, client, item, item_client, false);
    return status_ok;
}

void sessions_restore_set_status(const struct sessions_core *core, struct buf *out) {
    const struct sessions_set_state *st = set_state(core);
    if (st->job != nullptr) {
        buf_format(out, "restoring %u of %u windows", st->job->done, st->job->total);
    } else if (st->holding) {
        buf_put(out, STR("waiting for the NAS"));
    } else if (st->after_hold) {
        buf_put(out, STR("starting"));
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
    bool on = st->job == nullptr && !st->holding && !st->after_hold;
    sessions_channel_latch(core, STR(SESSIONS_SET_RESTORED_CHANNEL), on);
}

// The session a target names, into name; false for none.
static bool set_target_session(const struct sessions_core *core, const struct lang_target *t, struct buf *name) {
    if (t == nullptr) {
        return false;
    }
    const struct sessions_session *s = nullptr;
    switch (t->target_case) {
    case lang_target_is_session_named:
        buf_put(name, *lang_target_get_session_named(t));
        return true;
    case lang_target_is_tab_in: {
        const struct lang_tab_in *ti = lang_target_get_tab_in(t);
        switch (ti->session_case) {
        case lang_tab_in_is_session_name:
            buf_put(name, *lang_tab_in_get_session_name(ti));
            return true;
        case lang_tab_in_is_session_id:
            s = sessions_core_session(core, lang_tab_in_get_session_id(ti)->id);
            break;
        case lang_tab_in_session_none:
            return false;
        }
        break;
    }
    case lang_target_is_session:
        s = sessions_core_session(core, lang_target_get_session(t)->id);
        break;
    case lang_target_is_spec: {
        str spec = *lang_target_get_spec(t);
        if (str_starts_with(spec, STR("="))) {
            spec = str_slice(spec, 1, set_minus(spec.len, 1));
        }
        buf_put(name, str_slice(spec, 0, str_find(spec, STR(":"))));
        return true;
    }
    case lang_target_target_none:
    case lang_target_is_pane:
    case lang_target_is_tab:
    case lang_target_is_client:
    case lang_target_is_caller:
        return false;
    }
    if (s == nullptr) {
        return false;
    }
    buf_put(name, buf_str(&s->name));
    return true;
}

// What a request's session is, for the hold.
enum set_named {
    // Not a request that makes a session or a tab.
    SET_NAMED_NOT,
    // One that names no session.
    SET_NAMED_NONE,
    SET_NAMED_SESSION,
};

// The session a `session new` or `tab new` names (`-s`, or `-t`'s session), into name.
static enum set_named set_request_session(const struct sessions_core *core, const struct lang_request *r,
                                          uint32_t client, struct buf *name) {
    const struct lang_session_new *sn = lang_request_get_session_new(r);
    if (sn != nullptr) {
        if (!sn->has_name) {
            return SET_NAMED_NONE;
        }
        buf_put(name, sn->name);
        return SET_NAMED_SESSION;
    }
    const struct lang_tab_new *tn = lang_request_get_tab_new(r);
    if (tn == nullptr) {
        return SET_NAMED_NOT;
    }
    if (set_target_session(core, tn->target, name)) {
        return SET_NAMED_SESSION;
    }
    const struct sessions_client *c = sessions_core_client(core, client);
    const struct sessions_session *s = c != nullptr && c->has_session ? sessions_core_session(core, c->session) : nullptr;
    if (s == nullptr) {
        return SET_NAMED_NONE;
    }
    buf_put(name, buf_str(&s->name));
    return SET_NAMED_SESSION;
}

// Is a client one a hook's program (a job holding the global queue) runs, by its IX_QUEUE_JOB?
static bool set_holds_queue(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->environment == nullptr) {
        return false;
    }
    const struct sessions_environment_entry *e = sessions_environment_find(c->environment, STR("IX_QUEUE_JOB"));
    return e != nullptr && e->has_value && sessions_job_holds_queue(core, buf_str(&e->value));
}

enum status sessions_restore_set_hold(struct sessions_core *core, const struct sessions_item *item, uint32_t client,
                                      bool *wait, struct error *err) {
    *wait = false;
    struct sessions_set_job *job = set_state(core)->job;
    if (job == nullptr) {
        return status_ok;
    }
    struct buf name;
    buf_init(&name, core->a);
    enum set_named named = item->kind == SESSIONS_WORK_COMMAND && item->request != nullptr
                               ? set_request_session(core, item->request, client, &name)
                               : SET_NAMED_NOT;
    bool hold = false;
    switch (named) {
    case SET_NAMED_NOT:
        hold = true;
        break;
    case SET_NAMED_NONE:
        hold = false;
        break;
    case SET_NAMED_SESSION:
        for (size_t i = 0; i < job->steps.len && !hold; i++) {
            hold = job->steps.items[i].has_window && str_eq(buf_str(&job->steps.items[i].window.session), buf_str(&name));
        }
        break;
    }
    if (hold && set_holds_queue(core, client)) {
        if (named == SET_NAMED_SESSION) {
            error_set(err, "session %.*s is being restored, and the restore is waiting for the hook that ran this",
                      (int)name.len, name.ptr);
        } else {
            error_set(err, "a restore is running, and it is waiting for the hook that ran this");
        }
        buf_drop(&name);
        return status_failed;
    }
    buf_drop(&name);
    if (!hold) {
        return status_ok;
    }
    if (job->held_len == job->held_cap) {
        size_t cap = job->held_cap == 0 ? 8 : set_times(job->held_cap, 2);
        job->held = job->held == nullptr ? ALLOC(core->a, uint64_t, cap)
                                         : ALLOC_RESIZE(core->a, job->held, job->held_cap, cap);
        job->held_cap = cap;
    }
    job->held[job->held_len] = item->id;
    job->held_len++;
    *wait = true;
    return status_ok;
}

// --- The hold ------------------------------------------------------------------------------------------

// ss_run_start: run what the server runs as it starts (taken), after item, or last.
static void set_run_start(struct sessions_core *core, struct sessions_actions *start, const struct sessions_item *item) {
    if (item != nullptr) {
        sessions_queue_insert_actions_after(core, item, start);
        return;
    }
    struct sessions_origin origin = {0};
    sessions_queue_run_actions(core, nullptr, &origin, start);
}

// ss_release: end the hold: run what it held, and restore or offer the previous set.
static void set_release(struct sessions_core *core, str why) {
    struct sessions_set_state *st = set_state(core);
    if (!st->holding) {
        return;
    }
    bool after_hold = set_has_dir(core);
    st->holding = false;
    st->after_hold = after_hold;
    st->has_ready_path = false;
    set_disarm(core, SESSIONS_TIMER_SET_READY);
    sessions_log_debug("session-set: hold ended, %.*s", (int)why.len, why.ptr);
    struct buf message;
    buf_init(&message, core->a);
    buf_format(&message, "session-set: %.*s after %lld s", (int)why.len, why.ptr, (long long)(set_now() - st->held_since));
    sessions_server_add_message(core, buf_str(&message));
    buf_drop(&message);
    if (st->has_wait_client) {
        st->has_wait_client = false;
        sessions_client_clear_overlay(core, st->wait_client);
    }
    st->has_wait_dismissed = false;
    buf_clear(&st->wait_dismissed);
    if (st->has_held_start) {
        st->has_held_start = false;
        struct sessions_actions start = st->held_start;
        sessions_actions_init(&st->held_start);
        set_run_start(core, &start, nullptr);
    }
    set_offer_soon(core);
    set_restore_tell(core);
}

// ss_ready_check: has the ready file read yet? Looked at from the loop every
// SESSIONS_SET_READY_EVERY_MS until it does or the hold ends.
static void set_ready_check(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (!st->holding || !st->has_ready_path) {
        return;
    }
    struct platform_file file;
    struct error err;
    if (platform_file_open(buf_str(&st->ready_path), platform_open_read, &file, &err) == status_ok) {
        platform_file_close(&file);
        set_release(core, STR("ready file read"));
        return;
    }
    set_arm(core, SESSIONS_TIMER_SET_READY, SESSIONS_SET_READY_EVERY_MS);
}

void sessions_restore_set_started(struct sessions_core *core, const struct sessions_item *item,
                                  struct sessions_actions *start) {
    struct sessions_set_state *st = set_state(core);
    struct buf ready;
    buf_init(&ready, core->a);
    if (!set_own_option(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                        STR("@session-set-ready-file"), &ready)) {
        buf_clear(&ready);
    }
    st->started_seen = true;
    if (core->config_finished || ready.len == 0) {
        buf_drop(&ready);
        if (start->len != 0) {
            set_run_start(core, start, item);
        } else {
            sessions_actions_drop(core->a, start);
        }
        set_restore_tell(core);
        return;
    }
    st->holding = true;
    st->held_since = set_now();
    if (start->len != 0) {
        if (st->has_held_start) {
            sessions_actions_drop(core->a, &st->held_start);
        }
        st->has_held_start = true;
        st->held_start = *start;
        sessions_actions_init(start);
    } else {
        sessions_actions_drop(core->a, start);
    }
    st->has_ready_path = true;
    set_copy(&st->ready_path, buf_str(&ready));
    struct buf message;
    buf_init(&message, core->a);
    buf_format(&message, "session-set: holding the restore and starts until %.*s reads", (int)ready.len, ready.ptr);
    sessions_server_add_message(core, buf_str(&message));
    buf_drop(&message);
    buf_drop(&ready);
    set_arm(core, SESSIONS_TIMER_SET_READY, 0);
}

static void set_actions_data_drop(struct allocator *a, void *data) {
    struct sessions_actions *start = data;
    sessions_actions_drop(a, start);
    ALLOC_DROP(a, start, 1);
}

static enum sessions_cmd_result set_started_item(struct sessions_core *core, struct sessions_item *item, void *data) {
    sessions_restore_set_started(core, item, data);
    return SESSIONS_CMD_NORMAL;
}

void sessions_restore_set_queue_started(struct sessions_core *core, struct sessions_actions *start) {
    struct sessions_actions *held = ALLOC(core->a, struct sessions_actions, 1);
    *held = *start;
    sessions_actions_init(start);
    sessions_queue_append(core, nullptr,
                          sessions_item_callback_new(core, "session-set-started", set_started_item, held,
                                                     set_actions_data_drop));
}

// ss_wait_choice's Enter: the hold ends.
static enum sessions_cmd_result set_wait_restore_now(struct sessions_core *core, struct sessions_item *item) {
    (void)item;
    set_state(core)->has_wait_client = false;
    set_release(core, STR("released by Restore now"));
    return SESSIONS_CMD_NORMAL;
}

// ss_wait_choice's Escape: the hold goes on, and this client isn't shown the wait again.
static enum sessions_cmd_result set_wait_keep(struct sessions_core *core, struct sessions_item *item) {
    struct sessions_set_state *st = set_state(core);
    st->has_wait_client = false;
    const struct sessions_client *c = item->has_client ? sessions_core_client(core, item->client) : nullptr;
    if (c != nullptr) {
        struct buf message;
        buf_init(&message, core->a);
        buf_format(&message, "session-set: waiting closed on %.*s, still holding", (int)c->name.len, c->name.ptr);
        sessions_server_add_message(core, buf_str(&message));
        buf_drop(&message);
        st->has_wait_dismissed = true;
        set_copy(&st->wait_dismissed, buf_str(&c->name));
    }
    return SESSIONS_CMD_NORMAL;
}

// A menu of the session set's closed without a choice.
static void set_menu_closed(struct sessions_core *core, uint32_t client) {
    struct sessions_set_state *st = set_state(core);
    if (st->has_wait_client && st->wait_client == client) {
        st->has_wait_client = false;
    }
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

// ss_wait_menu: show the wait on a client.
static void set_wait_menu(struct sessions_core *core, uint32_t client) {
    struct sessions_menu_entry *entries = ALLOC(core->a, struct sessions_menu_entry, 4);
    entries[0] = set_label(STR("-The saved windows come back once it can be reached"));
    entries[1] = set_label(STR(""));
    entries[2] = set_choice(STR("Restore now"), STR("Enter"), sessions_action_handler(SESSIONS_SET_WAIT_RESTORE_NOW));
    entries[3] = set_choice(STR("Keep waiting"), STR("Escape"), sessions_action_handler(SESSIONS_SET_WAIT_KEEP));
    bool shown = sessions_menu_show(core, client, STR(" Waiting for the NAS "), entries, 4, set_menu_closed);
    ALLOC_DROP(core->a, entries, 4);
    if (!shown) {
        return;
    }
    const struct sessions_client *c = sessions_core_client(core, client);
    struct buf message;
    buf_init(&message, core->a);
    buf_format(&message, "session-set: waiting shown on %.*s", c != nullptr ? (int)c->name.len : 0,
               c != nullptr ? c->name.ptr : "");
    sessions_server_add_message(core, buf_str(&message));
    buf_drop(&message);
    struct sessions_set_state *st = set_state(core);
    st->has_wait_client = true;
    st->wait_client = client;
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
        buf_put(&e->line, STR("-The tmux server crashed: "));
        set_menu_text(crash != nullptr ? *crash : STR(""), &e->line);
        e->title = " Server crashed ";
        e->logged = "after a crash";
        break;
    case SESSIONS_ENDING_KILLED:
        buf_put(&e->line, STR("-The tmux server was killed from outside: it left no crash record"));
        e->title = " Server killed ";
        e->logged = "after an outside kill";
        break;
    case SESSIONS_ENDING_WINDOWS:
        buf_put(&e->line, STR("-Windows ended the session, and the tmux server with it"));
        e->title = " Ended with Windows ";
        e->logged = "after Windows ended the session";
        break;
    case SESSIONS_ENDING_SIGNED_IN:
#ifdef _WIN32
        buf_put(&e->line, STR("-The tmux server ended before this Windows sign-in, with no word from Windows"));
#else
        buf_put(&e->line, STR("-The tmux server ended before this sign-in"));
#endif
        e->title = " Previous session set ";
        e->logged = "after an end before this sign-in";
        break;
    case SESSIONS_ENDING_UNKNOWN:
        if (stopped != 0) {
            buf_put(&e->line, STR("-The tmux server was told to exit"));
            e->title = " Server shut down ";
            e->logged = "after being told to exit";
        } else {
            buf_put(&e->line, STR("-The tmux server stopped while this PC was running, and nothing says why"));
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
    entries[set_plus(lines.len, 1)] = set_choice(STR("Restore"), STR("Enter"), sessions_action_handler(SESSIONS_SET_OFFER_RESTORE));
    entries[set_plus(lines.len, 2)] = set_choice(STR("Start fresh"), STR("Escape"), sessions_action_handler(SESSIONS_SET_OFFER_FRESH));
    bool shown = sessions_menu_show(core, client, str_from(ended->title), entries, count, set_menu_closed);
    ALLOC_DROP(a, entries, count);
    platform_buf_list_drop(&lines);
    buf_drop(&day);
    buf_drop(&when);
    return shown;
}

static void set_job_start_previous(struct sessions_core *core, str dir, struct sessions_set_snap *snap,
                                   const uint32_t *replace, const uint32_t *client, bool silent) {
    struct allocator *a = core->a;
    struct sessions_set_snap *snaps = ALLOC(a, struct sessions_set_snap, 1);
    snaps[0] = *snap;
    sessions_set_snap_init(snap, a);
    struct platform_buf_list files;
    platform_buf_list_init(&files, a);
    struct buf previous;
    buf_init(&previous, a);
    set_snapshot_path(core, dir, STR("-previous"), &previous);
    platform_buf_list_push(&files, buf_str(&previous));
    buf_drop(&previous);
    set_job_start(core, snaps, 1, &files, replace, client, nullptr, nullptr, silent);
}

// ss_offer_choice: Enter restores the previous set in place of the client's session, or says how
// far the running restore is; Escape archives it.
static enum sessions_cmd_result set_offer_choice(struct sessions_core *core, struct sessions_item *item,
                                                 bool restore) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    st->has_offer_client = false;
    if (!item->has_client) {
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t client = item->client;
    struct buf dir;
    buf_init(&dir, a);
    if (!set_dir(core, &dir)) {
        buf_drop(&dir);
        return SESSIONS_CMD_NORMAL;
    }
    struct buf previous;
    buf_init(&previous, a);
    set_snapshot_path(core, buf_str(&dir), STR("-previous"), &previous);
    struct sessions_set_snap snap;
    if (!set_read_snap(a, buf_str(&previous), &snap)) {
        buf_drop(&previous);
        buf_drop(&dir);
        return SESSIONS_CMD_NORMAL;
    }
    const struct sessions_client *c = sessions_core_client(core, client);
    bool has_session = c != nullptr && c->has_session;
    uint32_t session = has_session ? c->session : 0;
    if (restore && st->job != nullptr) {
        struct buf status;
        buf_init(&status, a);
        sessions_restore_set_status(core, &status);
        sessions_status_message_set_for(core, &client, -1, false, true, false, buf_str(&status));
        buf_drop(&status);
    } else if (restore && has_session) {
        set_job_start_previous(core, buf_str(&dir), &snap, &session, &client, false);
    } else {
        set_archive(core, buf_str(&dir), buf_str(&previous), &snap);
    }
    sessions_set_snap_drop(&snap);
    buf_drop(&previous);
    buf_drop(&dir);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result set_offer_restore(struct sessions_core *core, struct sessions_item *item) {
    return set_offer_choice(core, item, true);
}

static enum sessions_cmd_result set_offer_fresh(struct sessions_core *core, struct sessions_item *item) {
    return set_offer_choice(core, item, false);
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

// ss_fresh_session: a new server's only session, if nothing is running in its shell now.
static bool set_fresh_session(const struct sessions_core *core, uint32_t *out) {
    if (vt_map_count(&core->sessions) != 1) {
        return false;
    }
    uint32_t s = ((const struct sessions_core_session_entry *)vt_map_at(&core->sessions, 0))->id;
    uint32_t p;
    if (!set_lone_shell(core, s) || !set_lone_pane(core, s, &p)) {
        return false;
    }
    const struct sessions_pane *wp = sessions_core_pane(core, p);
    if (wp == nullptr || wp->nwords != 0 || !wp->has_shell) {
        return false;
    }
    struct buf shell;
    buf_init(&shell, core->a);
    sessions_set_program_name(buf_str(&wp->shell), &shell);
    struct buf command;
    buf_init(&command, core->a);
    bool fresh = set_pane_command_now(core, p, &command) && set_eq_ignore_case(buf_str(&command), buf_str(&shell));
    buf_drop(&command);
    buf_drop(&shell);
    if (fresh) {
        *out = s;
    }
    return fresh;
}

// ss_restore_silent: rebuild the previous set (taken on success) in place of a new server's
// session, unasked, the marker down first so a restore that fails or kills the server is offered
// next time.
static bool set_restore_silent(struct sessions_core *core, str dir, struct sessions_set_snap *snap, uint32_t s,
                               const uint32_t *client) {
    struct buf tried;
    buf_init(&tried, core->a);
    set_tried_path(core, dir, &tried);
    struct error err;
    enum status st = set_write_file(core->a, buf_str(&tried), STR("1\n"), &err);
    buf_drop(&tried);
    if (st != status_ok) {
        return false;
    }
    set_job_start_previous(core, dir, snap, &s, client, true);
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

// Offers the previous set on client c, how the server that saved it ended told if lost.
static void set_offer_on(struct sessions_core *core, uint32_t c, const struct sessions_set_snap *snap, bool lost) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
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
        st->has_offer_client = true;
        st->offer_client = c;
    }
    buf_drop(&name);
    sessions_set_ended_drop(&ended);
}

void sessions_restore_set_offer_try(struct sessions_core *core) {
    struct allocator *a = core->a;
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || st->has_offer_client || st->has_wait_client || st->job != nullptr) {
        return;
    }
    if (st->holding) {
        uint32_t c;
        str dismissed = buf_str(&st->wait_dismissed);
        if (set_offer_target(core, st->has_wait_dismissed ? &dismissed : nullptr, &c)) {
            set_wait_menu(core, c);
        }
        return;
    }
    struct buf dir;
    buf_init(&dir, a);
    if (!set_dir(core, &dir)) {
        buf_drop(&dir);
        st->after_hold = false;
        return;
    }
    if (vt_map_count(&core->sessions) == 0) {
        buf_drop(&dir);
        return;
    }
    if (!st->set_aside) {
        set_take_earlier(core, buf_str(&dir));
    }
    bool new_server = st->new_server && !st->upgraded;
    st->new_server = false;
    st->after_hold = false;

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

    struct buf previous;
    buf_init(&previous, a);
    set_snapshot_path(core, buf_str(&dir), STR("-previous"), &previous);
    struct sessions_set_snap snap;
    bool has_snap = set_read_snap(a, buf_str(&previous), &snap);
    buf_drop(&previous);
    if (!has_snap) {
        st->has_offer_carried = false;
        buf_clear(&st->offer_carried);
        buf_drop(&dir);
        return;
    }
    bool lost = snap.seen >= set_signed_in(core);
    uint32_t s;
    if (new_server && !lost && snap.nwindows != 0 && !set_tried(core, buf_str(&dir)) && set_fresh_session(core, &s) &&
        set_restore_silent(core, buf_str(&dir), &snap, s, has_c ? &c : nullptr)) {
        buf_drop(&dir);
        return;
    }
    buf_drop(&dir);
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

void sessions_restore_set_moved(struct sessions_core *core) {
    if (set_state(core)->has_offer_carried) {
        set_offer_soon(core);
    }
}

// session_set_offer_soon.
static void set_offer_soon(struct sessions_core *core) {
    struct sessions_set_state *st = set_state(core);
    if (st->stopped || st->has_offer_client || st->has_wait_client || (!st->holding && !set_has_dir(core))) {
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
    case SESSIONS_TIMER_SET_READY:
        set_ready_check(core);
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
    sessions_actions_init(&s->held_start);
    buf_init(&s->ready_path, a);
    buf_init(&s->wait_dismissed, a);
    buf_init(&s->offer_carried, a);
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
    sessions_actions_drop(a, &s->held_start);
    buf_drop(&s->ready_path);
    buf_drop(&s->wait_dismissed);
    buf_drop(&s->offer_carried);
    sessions_upgrade_state_drop(&st->upgrade);
    sessions_handover_state_drop(a, &st->handover);
    ALLOC_DROP(a, st, 1);
}

void sessions_restore_register(struct sessions_registry *r) {
    static const struct {
        const char *name;
        const char *note;
        enum sessions_cmd_result (*run)(struct sessions_core *core, struct sessions_item *item);
    } handlers[] = {
        {SESSIONS_SET_WAIT_RESTORE_NOW, "end the hold: restore now", set_wait_restore_now},
        {SESSIONS_SET_WAIT_KEEP, "keep the hold", set_wait_keep},
        {SESSIONS_SET_OFFER_RESTORE, "restore the previous session set", set_offer_restore},
        {SESSIONS_SET_OFFER_FRESH, "archive the previous session set", set_offer_fresh},
    };
    for (size_t i = 0; i < sizeof handlers / sizeof handlers[0]; i++) {
        sessions_registry_handler(
            r, (struct sessions_handler){.name = handlers[i].name, .note = handlers[i].note, .tags = "",
                                         .run = handlers[i].run});
    }
}
