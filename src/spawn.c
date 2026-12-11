// Making tabs and panes and starting their programs.
//
// From tmux's spawn.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/spawn.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/format.h"
#include "sessions/input.h"
#include "sessions/names.h"
#include "sessions/native.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/start.h"
#include "sessions/world_shell.h"

#include "platform.h"

// _PATH_DEFPATH.
#ifdef _WIN32
#define SPAWN_PATH_DEFPATH ""
#else
#define SPAWN_PATH_DEFPATH "/usr/bin:/bin"
#endif

struct sessions_spawn_context sessions_spawn_context(uint32_t session) {
    return (struct sessions_spawn_context){.command = "server", .session = session, .idx = -1};
}

// spawn_log.
static void spawn_log(const char *from, const struct sessions_spawn_context *sc) {
    sessions_log_debug("%s: %s, flags=%#x", from, sc->command, sc->flags);
    struct buf tmp;
    buf_init(&tmp, alloc_heap());
    if (sc->has_wl) {
        buf_format(&tmp, "wl=%u", sc->wl);
    } else {
        buf_put(&tmp, STR("wl=none"));
    }
    if (sc->has_wp0) {
        buf_format(&tmp, " wp0=%%%u", sc->wp0);
    } else {
        buf_put(&tmp, STR(" wp0=none"));
    }
    sessions_log_debug("%s: s=$%u %.*s idx=%d", from, sc->session, (int)tmp.len, tmp.ptr, sc->idx);
    str name = sc->name == nullptr ? STR("none") : *sc->name;
    sessions_log_debug("%s: name=%.*s", from, (int)name.len, name.ptr);
    buf_drop(&tmp);
}

void sessions_spawn_pane_died(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr && !sessions_pane_has_terminal(wp) && (wp->flags & SESSIONS_PANE_EXITED) != 0) {
        sessions_server_destroy_pane(core, pane, true);
    }
}

// spawn_respawn_failed: the pane reads as one whose program printed why and exited 1.
static void spawn_respawn_failed(struct sessions_core *core, uint32_t pane, str cause) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    if (wp->pty != nullptr) {
        platform_pty_free(wp->pty);
        wp->pty = nullptr;
    }
    // The old program's exit, still to come, is not this pane's.
    wp->has_pid = false;
    wp->pid = 0;
    // A respawn freed the parser; a dead pane still needs one.
    if (wp->input == nullptr) {
        wp->input = sessions_input_parser_new(core, pane);
    }
    // At the bottom, so remain-on-exit's line scrolls it up, not away.
    sessions_pane_release(core, pane);
    sessions_input_pane_puts_bottom(core, pane, cause);
    wp = sessions_core_pane(core, pane);
    wp->status = (struct platform_exit_status){.kind = platform_exit_code, .code = 1};
    wp->flags |= SESSIONS_PANE_STATUSREADY | SESSIONS_PANE_EXITED;
    sessions_objects_arm(core, SESSIONS_TIMER_PANE_DIED, pane, 0);
}

// Copies list's words into out (empty).
static void spawn_words_from(struct allocator *a, const str *list, size_t count, struct sessions_words *out) {
    *out = (struct sessions_words){0};
    if (count == 0) {
        return;
    }
    out->words = ALLOC(a, struct buf, count);
    out->count = count;
    for (size_t i = 0; i < count; i++) {
        buf_init(&out->words[i], a);
        buf_put(&out->words[i], list[i]);
    }
}

// The words as one line, joined by spaces as given (the Windows build's command line).
static void spawn_join(const str *words, size_t count, struct buf *out) {
    for (size_t i = 0; i < count; i++) {
        if (i != 0) {
            buf_put_byte(out, ' ');
        }
        buf_put(out, words[i]);
    }
}

// Several words as a role call: as they are when the world's file is first, else their line in the
// world's shell.
static void spawn_role_words(struct allocator *a, const str *words, size_t count, struct sessions_words *out) {
    struct buf file;
    buf_init(&file, a);
    sessions_shell_file(&file);
    if (count >= 2 && str_eq(words[0], buf_str(&file))) {
        spawn_words_from(a, words, count, out);
    } else {
        struct buf line;
        buf_init(&line, a);
        spawn_join(words, count, &line);
        sessions_shell_line_words(a, buf_str(&line), out);
        buf_drop(&line);
    }
    buf_drop(&file);
}

void sessions_spawn_program_words(const struct sessions_core *core, const str *list, size_t count,
                                  struct sessions_words *out) {
    struct allocator *a = core->a;
    if (count == 0) {
        sessions_shell_words(a, out);
        return;
    }
    if (count == 1) {
        // A role of the world's with no shell syntax is its own process (TMUX-292).
        struct lang_strs role = {0};
        bool (*pane_line)(const struct sessions_core *, str, struct allocator *, struct lang_strs *) =
            core->registry->pane_line;
        if (pane_line != nullptr && pane_line(core, list[0], a, &role)) {
            spawn_role_words(a, role.items, role.len, out);
            lang_strs_drop(a, &role);
        } else {
            sessions_shell_line_words(a, list[0], out);
        }
    } else {
        spawn_role_words(a, list, count, out);
    }
}

void sessions_spawn_start_folder(const str *cwd, struct buf *out) {
    str dir = cwd == nullptr ? STR(".") : *cwd;
    if (platform_is_dir(dir)) {
        buf_put(out, dir);
        return;
    }
    struct buf home;
    buf_init(&home, out->a);
    bool found = sessions_find_home(&home);
#ifdef _WIN32
    if (found) {
        buf_put(out, buf_str(&home));
    } else {
        buf_put(out, dir);
    }
#else
    if (found && platform_is_dir(buf_str(&home))) {
        buf_put(out, buf_str(&home));
    } else {
        buf_put(out, STR("/"));
    }
#endif
    buf_drop(&home);
}

// The pane's words replaced by argv's.
static void spawn_set_words(struct sessions_pane *wp, const str *argv, size_t argc) {
    for (size_t i = 0; i < wp->nwords; i++) {
        buf_drop(&wp->words[i]);
    }
    if (argc > wp->words_cap) {
        if (wp->words_cap != 0) {
            ALLOC_DROP(wp->a, wp->words, wp->words_cap);
        }
        wp->words = ALLOC(wp->a, struct buf, argc);
        wp->words_cap = argc;
    }
    for (size_t i = 0; i < argc; i++) {
        buf_init(&wp->words[i], wp->a);
        buf_put(&wp->words[i], argv[i]);
    }
    wp->nwords = argc;
}

// Why a program couldn't start (spawn_win32_error, fork failed).
static void spawn_start_error(str program, const struct error *e, struct buf *out) {
    str text = error_text(e);
#ifdef _WIN32
    while (text.len != 0) {
        char c = text.ptr[text.len - 1];
        if (c != ' ' && c != '\r' && c != '\n' && c != '.') {
            break;
        }
        text = str_slice(text, 0, text.len - 1);
    }
    buf_format(out, "can't start %.*s: %.*s", (int)program.len, program.ptr, (int)text.len, text.ptr);
#else
    (void)program;
    buf_format(out, "fork failed: %.*s", (int)text.len, text.ptr);
#endif
}

static uint16_t spawn_u16(uint32_t v) {
    return v > UINT16_MAX ? UINT16_MAX : (uint16_t)v;
}

// spawn_pane's `complete:`: the pane's program runs (or none, for an empty pane), told as
// PANE_SPAWNED for a respawn, made active and the layout told for a new pane.
static void spawn_complete(struct sessions_core *core, const struct sessions_spawn_context *sc, uint32_t t,
                           uint32_t new_wp, uint32_t pid) {
    struct sessions_pane *wp = sessions_core_pane(core, new_wp);
    wp->flags &= ~SESSIONS_PANE_EXITED;
    if (wp->input == nullptr) {
        wp->input = sessions_input_parser_new(core, new_wp);
    }

    if ((sc->flags & SESSIONS_SPAWN_RESPAWN) != 0) {
        // A pane the world waits on (the move's) runs an instance now.
        struct sessions_event ev = {.kind = SESSIONS_EVENT_PANE_SPAWNED};
        ev.pane_spawned.pane = new_wp;
        ev.pane_spawned.pid = pid;
        sessions_core_raise(core, &ev);
        return;
    }
    const struct sessions_tab *w = sessions_core_tab(core, t);
    if ((sc->flags & SESSIONS_SPAWN_DETACHED) == 0 || (w != nullptr && !w->has_active)) {
        sessions_tab_set_active_pane(core, t, new_wp, (sc->flags & SESSIONS_SPAWN_NONOTIFY) == 0);
    }
    if ((sc->flags & SESSIONS_SPAWN_NONOTIFY) == 0) {
        sessions_notify_tab(core, "window-layout-changed", t);
    }
}

// The folder a pane starts in (as given, a format relative to the client's; else the client's;
// else for a respawn the pane's own), into out; false for the pane's own.
static bool spawn_cwd(struct sessions_core *core, const struct sessions_spawn_context *sc, const uint32_t *ts,
                      struct buf *out) {
    if (sc->cwd != nullptr) {
        struct buf cwd;
        buf_init(&cwd, core->a);
        sessions_format_expand_context(core, sc->client, ts, nullptr, nullptr, *sc->cwd, &cwd);
        if (platform_path_is_absolute(buf_str(&cwd))) {
            buf_put(out, buf_str(&cwd));
        } else {
            sessions_client_cwd(core, sc->client, ts, out);
            if (cwd.len != 0) {
                buf_put_byte(out, '/');
            }
            buf_put(out, buf_str(&cwd));
        }
        buf_drop(&cwd);
        return true;
    }
    if ((sc->flags & SESSIONS_SPAWN_RESPAWN) == 0) {
        sessions_client_cwd(core, sc->client, ts, out);
        return true;
    }
    return false;
}

// Starts the pane's program on a terminal of its own; false with why into cause.
static bool spawn_start(struct sessions_core *core, uint32_t new_wp, struct sessions_environment *child,
                        struct buf *cause) {
    struct allocator *a = core->a;
    struct sessions_pane *wp = sessions_core_pane(core, new_wp);
    struct buf folder;
    buf_init(&folder, a);
    str pane_cwd = buf_str(&wp->cwd);
    sessions_spawn_start_folder(wp->has_cwd ? &pane_cwd : nullptr, &folder);
    sessions_environment_set(child, STR("PWD"), 0, buf_str(&folder));

    struct sessions_words words;
    str *list = wp->nwords == 0 ? nullptr : ALLOC(a, str, wp->nwords);
    for (size_t i = 0; i < wp->nwords; i++) {
        list[i] = buf_str(&wp->words[i]);
    }
    sessions_spawn_program_words(core, list, wp->nwords, &words);
    if (list != nullptr) {
        ALLOC_DROP(a, list, wp->nwords);
    }
    size_t nargs = words.count > 2 ? words.count - 2 : 0;
    str *args = nargs == 0 ? nullptr : ALLOC(a, str, nargs);
    for (size_t i = 0; i < nargs; i++) {
        args[i] = buf_str(&words.words[i + 2]);
    }
    struct platform_env_var *env;
    size_t env_count;
    sessions_environment_for_program(child, a, &env, &env_count);
    struct platform_spawn spawn = {
        .run = platform_run_role,
        .role = words.count > 1 ? buf_str(&words.words[1]) : STR(""),
        .args = args,
        .arg_count = nargs,
        .cwd = buf_str(&folder),
        .env = env,
        .env_count = env_count,
    };

    const struct vt_grid *g = &wp->base.grid;
    uint64_t source = sessions_source_encode((struct sessions_source){.kind = SESSIONS_SOURCE_PANE, .n = new_wp});
    struct platform_pty *pty;
    struct platform_started started;
    struct error err;
    bool ok;
    // The world's shell is an app of the world's: it draws in its pane, a native pane (ORD-856).
    if (sessions_words_are_shell(&words)) {
        wp->native = true;
    }
    if (wp->native) {
        // No terminal: its app draws on its channel (native.h).
        ok = sessions_native_start(core, new_wp, &spawn, &err) == status_ok;
        if (!ok) {
            spawn_start_error(words.count != 0 ? buf_str(&words.words[0]) : STR(""), &err, cause);
        }
        if (env != nullptr) {
            ALLOC_DROP(a, env, env_count);
        }
        if (args != nullptr) {
            ALLOC_DROP(a, args, nargs);
        }
        sessions_words_drop(&words);
        buf_drop(&folder);
        return ok;
    }
    ok = platform_pty_open(source, &spawn, spawn_u16(g->sx), spawn_u16(g->sy), nullptr, core->reactor->queue, &pty,
                           &started, &err) == status_ok;
    if (ok) {
        wp->has_pid = true;
        wp->pid = started.pid;
        buf_clear(&wp->tty);
#ifdef _WIN32
        buf_put(&wp->tty, STR("conpty"));
#else
        (void)platform_pty_path(pty, &wp->tty);
#endif
        wp->pty = pty;
    } else {
        spawn_start_error(words.count != 0 ? buf_str(&words.words[0]) : STR(""), &err, cause);
    }
    if (env != nullptr) {
        ALLOC_DROP(a, env, env_count);
    }
    if (args != nullptr) {
        ALLOC_DROP(a, args, nargs);
    }
    sessions_words_drop(&words);
    buf_drop(&folder);
    return ok;
}

enum status sessions_spawn_pane(struct sessions_core *core, struct sessions_spawn_context *sc, uint32_t *pane,
                                struct error *err) {
    struct allocator *a = core->a;
    spawn_log("spawn_pane", sc);
    uint32_t s = sc->session;
    const uint32_t *ts = sc->target_session != nullptr ? sc->target_session : &s;
    if (!sc->has_wl) {
        fault("sessions_spawn_pane: no winlink");
    }
    uint32_t wl = sc->wl;
    struct sessions_session *sess = sessions_core_session(core, s);
    uint32_t t = sessions_session_winlink(sess, wl)->tab;

    struct buf cwd;
    buf_init(&cwd, a);
    bool has_cwd = spawn_cwd(core, sc, ts, &cwd);

    int64_t hl = sessions_opts_session_number(core, &s, STR("history-limit"));
    uint32_t hlimit = hl < 0 ? 0 : hl > UINT32_MAX ? UINT32_MAX : (uint32_t)hl;
    uint32_t new_wp;
    if ((sc->flags & SESSIONS_SPAWN_RESPAWN) != 0) {
        if (!sc->has_wp0) {
            fault("sessions_spawn_pane: a respawn names its pane");
        }
        uint32_t wp0 = sc->wp0;
        struct sessions_pane *wp = sessions_core_pane(core, wp0);
        if (sessions_pane_has_terminal(wp) && (sc->flags & SESSIONS_SPAWN_KILL) == 0) {
            uint32_t idx = 0;
            if (!sessions_tab_pane_index(core, wp0, &idx)) {
                idx = 0;
            }
            sess = sessions_core_session(core, s);
            error_set(err, "pane %.*s:%u.%u still active", (int)sess->name.len, sess->name.ptr, wl, idx);
            buf_drop(&cwd);
            return status_failed;
        }
        if (wp->pty != nullptr) {
            // The pseudo-console, its threads and the old process go with it.
            platform_pty_close(wp->pty);
            platform_pty_free(wp->pty);
            wp->pty = nullptr;
        }
        // A native pane's old app and its channel go. The pane is native exactly when the
        // respawn says -N: new words bring their own kind (preview's native placeholder becomes
        // the person's program in a terminal); a relaunch and the world's role-call respawn pass
        // the pane's own kind. An app that asked for its own pane's respawn is let go: it ends
        // by itself once answered, and its end then finds the pane running another instance.
        sessions_native_stop(core, wp, (sc->flags & SESSIONS_SPAWN_LET_GO) == 0);
        wp->native = (sc->flags & SESSIONS_SPAWN_NATIVE) != 0;
        wp->native_title_set = false;
        sessions_pane_reset_mode_all(core, wp0);
        sessions_pane_hold(core, wp0);
        wp = sessions_core_pane(core, wp0);
        vt_screen_reinit(&wp->base);
        if (wp->input != nullptr) {
            sessions_input_parser_free(wp->a, wp->input);
            wp->input = nullptr;
        }
        wp->flags &= ~(SESSIONS_PANE_STATUSREADY | SESSIONS_PANE_STATUSDRAWN | SESSIONS_PANE_DREW);
        new_wp = wp0;
        // The old program's spare-space request goes (ATT-37).
        struct sessions_event ev = {.kind = SESSIONS_EVENT_PANE_RESET, .pane = new_wp};
        sessions_core_raise(core, &ev);
    } else if (!sc->has_lc) {
        new_wp = sessions_tab_add_pane(core, t, nullptr, hlimit, sc->flags);
        sessions_layout_init_pane(core, t, new_wp);
        sessions_core_pane(core, new_wp)->native = (sc->flags & SESSIONS_SPAWN_NATIVE) != 0;
    } else {
        new_wp = sessions_tab_add_pane(core, t, sc->has_wp0 ? &sc->wp0 : nullptr, hlimit, sc->flags);
        sessions_layout_assign_pane(core, t, sc->lc, new_wp, (sc->flags & SESSIONS_SPAWN_ZOOM) != 0);
        sessions_core_pane(core, new_wp)->native = (sc->flags & SESSIONS_SPAWN_NATIVE) != 0;
    }

    // The words: as given, or default-command for a new pane, or (respawn) what it had.
    struct sessions_pane *wp = sessions_core_pane(core, new_wp);
    if (sc->argc == 0 && (sc->flags & SESSIONS_SPAWN_RESPAWN) == 0) {
        str cmd = sessions_opts_session_string(core, &s, STR("default-command"));
        if (cmd.len != 0) {
            spawn_set_words(wp, &cmd, 1);
        }
    } else if (sc->argc != 0) {
        spawn_set_words(wp, sc->argv, sc->argc);
    }
    if (has_cwd) {
        buf_clear(&wp->cwd);
        buf_put(&wp->cwd, buf_str(&cwd));
        wp->has_cwd = true;
    }
    buf_drop(&cwd);
    // The start environment: what -e gave; a respawn adds its own to the one the pane was started
    // with, so every later copy starts alike.
    if ((sc->flags & SESSIONS_SPAWN_RESPAWN) == 0 || wp->start_environment == nullptr) {
        if (wp->start_environment != nullptr) {
            sessions_environment_free(wp->a, wp->start_environment);
        }
        wp->start_environment = sessions_environment_new(wp->a);
    }
    if (sc->environment != nullptr) {
        sessions_environment_copy_into(sc->environment, wp->start_environment);
    }

    struct sessions_environment *child = sessions_environment_for_session(core, &s, false);
    sessions_environment_copy_into(wp->start_environment, child);
    if (sessions_environment_find(child, STR("PATH")) == nullptr) {
        sessions_environment_set(child, STR("PATH"), 0, STR(SPAWN_PATH_DEFPATH));
    }

    // The shell: the world's, for a new pane and a respawn alike (ORD-109), whatever an older
    // build's pane carried. Its programs' SHELL is the world's shell too.
    buf_clear(&wp->shell);
    buf_put(&wp->shell, STR(SESSIONS_SHELL_ROLE));
    wp->has_shell = true;
    struct buf link;
    buf_init(&link, a);
    sessions_shell_link(&link);
    sessions_environment_set(child, STR("SHELL"), 0, buf_str(&link));
    buf_drop(&link);

    sessions_log_debug("spawn_pane: shell=%s", SESSIONS_SHELL_ROLE);
    if (wp->nwords != 0) {
        struct buf cmd;
        buf_init(&cmd, a);
        str *list = ALLOC(a, str, wp->nwords);
        for (size_t i = 0; i < wp->nwords; i++) {
            list[i] = buf_str(&wp->words[i]);
        }
        sessions_stringify_argv(list, wp->nwords, &cmd);
        ALLOC_DROP(a, list, wp->nwords);
        sessions_log_debug("spawn_pane: cmd=%.*s", (int)cmd.len, cmd.ptr);
        buf_drop(&cmd);
    }
    sessions_log_debug("spawn_pane: cwd=%.*s", wp->has_cwd ? (int)wp->cwd.len : 0, wp->cwd.ptr);
    sessions_environment_log(child, "spawn_pane: environment ");

    // An empty pane runs nothing.
    if ((sc->flags & SESSIONS_SPAWN_EMPTY) != 0) {
        wp->flags |= SESSIONS_PANE_EMPTY;
        wp->base.mode &= ~VT_MODE_CURSOR;
        wp->base.mode |= VT_MODE_CRLF;
        sessions_environment_free(a, child);
        spawn_complete(core, sc, t, new_wp, 0);
        *pane = new_wp;
        return status_ok;
    }

    struct buf cause;
    buf_init(&cause, a);
    for (;;) {
        buf_clear(&cause);
        if (spawn_start(core, new_wp, child, &cause)) {
            uint32_t pid = sessions_core_pane(core, new_wp)->pid;
            sessions_environment_free(a, child);
            buf_drop(&cause);
            spawn_complete(core, sc, t, new_wp, pid);
            *pane = new_wp;
            return status_ok;
        }
        wp = sessions_core_pane(core, new_wp);
        // A set's program that can't start falls back to the shell, once.
        if (wp->nwords != 0 && (sc->flags & SESSIONS_SPAWN_SHELLFALLBACK) != 0) {
            sessions_restore_set_start_failed(core, buf_str(&cause));
            spawn_set_words(sessions_core_pane(core, new_wp), nullptr, 0);
            continue;
        }
        break;
    }
    sessions_environment_free(a, child);
    if ((sc->flags & SESSIONS_SPAWN_RESPAWN) == 0) {
        sessions_server_client_remove_pane(core, new_wp);
        sessions_layout_close_pane(core, new_wp);
        sessions_tab_remove_pane(core, t, new_wp);
    } else {
        spawn_respawn_failed(core, new_wp, buf_str(&cause));
    }
    error_set(err, "%.*s", (int)cause.len, cause.ptr);
    buf_drop(&cause);
    return status_failed;
}

// The respawn's first steps (spawn_window): the winlink's tab reduced to its first pane; failed if
// a pane still runs and the respawn may not kill it.
STATUS static enum status spawn_window_respawn(struct sessions_core *core, struct sessions_spawn_context *sc,
                                               struct error *err) {
    uint32_t s = sc->session;
    if (!sc->has_wl) {
        fault("sessions_spawn_window: a respawn names its winlink");
    }
    uint32_t wl = sc->wl;
    struct sessions_session *sess = sessions_core_session(core, s);
    uint32_t t = sessions_session_winlink(sess, wl)->tab;
    struct sessions_tab *w = sessions_core_tab(core, t);
    if ((sc->flags & SESSIONS_SPAWN_KILL) == 0) {
        for (size_t i = 0; i < w->panes.len; i++) {
            if (sessions_pane_has_terminal(sessions_core_pane(core, w->panes.items[i]))) {
                error_set(err, "window %.*s:%u still active", (int)sess->name.len, sess->name.ptr, wl);
                return status_failed;
            }
        }
    }
    uint32_t first = w->panes.items[0];
    sc->has_wp0 = true;
    sc->wp0 = first;
    sessions_id_list_remove_at(&w->panes, 0);
    sessions_layout_free(core, t);
    sessions_tab_destroy_panes(core, t);
    w = sessions_core_tab(core, t);
    sessions_id_list_insert(core->a, &w->panes, 0, first);
    sessions_pane_resize(core, first, w->sx, w->sy);
    sessions_layout_init_pane(core, t, first);
    w = sessions_core_tab(core, t);
    w->has_active = false;
    sessions_tab_set_active_pane(core, t, first, false);
    return status_ok;
}

enum status sessions_spawn_window(struct sessions_core *core, struct sessions_spawn_context *sc, uint32_t *wl_out,
                                  struct error *err) {
    spawn_log("spawn_window", sc);
    uint32_t s = sc->session;
    bool respawn = (sc->flags & SESSIONS_SPAWN_RESPAWN) != 0;

    if (respawn && spawn_window_respawn(core, sc, err) != status_ok) {
        return status_failed;
    }

    // A new tab: an index given that is in use is refused, or killed with SPAWN_KILL.
    if (!respawn && sc->idx != -1) {
        uint32_t idx = (uint32_t)sc->idx;
        struct sessions_winlink *existing = sessions_session_winlink(sessions_core_session(core, s), idx);
        if (existing != nullptr && (sc->flags & SESSIONS_SPAWN_KILL) == 0) {
            error_set(err, "index %d in use", sc->idx);
            return status_failed;
        }
        if (existing != nullptr) {
            uint32_t t = existing->tab;
            // Not session_detach, which would destroy a session this empties.
            existing->flags &= ~SESSIONS_WINLINK_ALERTFLAGS;
            sessions_notify_session_tab(core, "tab-unlinked", s, t);
            sessions_winlink_stack_remove(core, s, idx);
            sessions_winlink_remove(core, s, idx);
            struct sessions_session *sess = sessions_core_session(core, s);
            if (sess->has_current && sess->current == idx) {
                sess->has_current = false;
                sc->flags &= ~SESSIONS_SPAWN_DETACHED;
            }
        }
    }

    bool has_w = false;
    uint32_t w = 0;
    if (!respawn) {
        int32_t idx = sc->idx;
        if (idx == -1) {
            idx = -1 - (int32_t)sessions_opts_session_number(core, &s, STR("base-index"));
        }
        uint32_t free_idx;
        if (!sessions_winlink_free_index(sessions_core_session(core, s), idx, &free_idx)) {
            error_set(err, "couldn't add window %d", idx);
            return status_failed;
        }
        uint32_t sx;
        uint32_t sy;
        uint32_t xp;
        uint32_t yp;
        sessions_resize_default_window_size(core, sc->tc, s, nullptr, nullptr, &sx, &sy, &xp, &yp);
        uint32_t t = sessions_tab_create(core, sx, sy, xp, yp);
        uint32_t wl;
        if (!sessions_winlink_add(core, s, idx, t, &wl)) {
            fault("sessions_spawn_window: index %d was free", idx);
        }
        sc->has_wl = true;
        sc->wl = wl;
        struct sessions_session *sess = sessions_core_session(core, s);
        if (!sess->has_current) {
            sess->has_current = true;
            sess->current = wl;
        }
        struct sessions_tab *tab = sessions_core_tab(core, t);
        tab->has_latest = sc->tc != nullptr;
        tab->latest = sc->tc != nullptr ? *sc->tc : 0;
        has_w = true;
        w = t;
    }
    sc->flags |= SESSIONS_SPAWN_NONOTIFY;

    uint32_t pane;
    if (sessions_spawn_pane(core, sc, &pane, err) != status_ok) {
        if (!respawn && sc->has_wl) {
            sessions_winlink_remove(core, s, sc->wl);
        }
        return status_failed;
    }
    uint32_t wl = sc->wl;

    // Name the new tab: as given (a format, no automatic rename after) or from its program.
    if (has_w) {
        struct buf name;
        buf_init(&name, core->a);
        if (sc->name != nullptr) {
            sessions_format_expand_context(core, sc->client, &s, nullptr, nullptr, *sc->name, &name);
            struct sessions_tab *tab = sessions_core_tab(core, w);
            buf_clear(&tab->name);
            buf_put(&tab->name, buf_str(&name));
            sessions_opts_set_tab_number(core, w, STR("automatic-rename"), 0);
        } else {
            sessions_names_default(core, w, &name);
            struct sessions_tab *tab = sessions_core_tab(core, w);
            buf_clear(&tab->name);
            buf_put(&tab->name, buf_str(&name));
        }
        buf_drop(&name);
    }

    if ((sc->flags & SESSIONS_SPAWN_DETACHED) == 0) {
        sessions_session_select(core, s, wl);
    }
    if (has_w) {
        sessions_notify_session_tab(core, "tab-linked", s, w);
    }
    sessions_session_group_synchronize_from(core, s);
    *wl_out = wl;
    return status_ok;
}

enum status sessions_spawn_relaunch(struct sessions_core *core, struct sessions_item *item, uint32_t session,
                                    uint32_t idx, uint32_t pane, struct error *err) {
    struct sessions_spawn_context sc = sessions_spawn_context(session);
    uint32_t client;
    struct sessions_found target;
    if (item != nullptr) {
        if (sessions_item_client(item, &client)) {
            sc.client = &client;
        }
        sessions_item_target(item, &target);
        if (target.has_session) {
            sc.target_session = &target.session;
        }
    }
    sc.has_wl = true;
    sc.wl = idx;
    sc.has_wp0 = true;
    sc.wp0 = pane;
    sc.idx = -1;
    sc.flags = SESSIONS_SPAWN_RESPAWN;
    // The same words again, so the pane keeps its kind.
    const struct sessions_pane *was = sessions_core_pane(core, pane);
    if (was != nullptr && was->native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    uint32_t made;
    enum status r = sessions_spawn_pane(core, &sc, &made, err);
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        wp->flags |= SESSIONS_PANE_REDRAW;
        uint32_t t = wp->tab;
        sessions_server_redraw_window_borders(core, t);
        sessions_server_status_window(core, t);
    }
    return r;
}

enum status sessions_spawn_keep_alive_window(struct sessions_core *core, uint32_t session, str name, uint32_t *idx,
                                             struct error *err) {
    struct sessions_spawn_context sc = sessions_spawn_context(session);
    sc.name = &name;
    sc.idx = -1;
    return sessions_spawn_window(core, &sc, idx, err);
}
