// The environment (environ.c): global and per session, and what a started program gets.
//
// Names compare without case on Windows, as the system does: its "Path" is the PATH the world looks
// for, and a separate "PATH" left panes with an empty one. A variable removed with `-r` is kept with
// no value, so it is removed from what a program gets.
#ifndef SESSIONS_ENVIRONMENT_H
#define SESSIONS_ENVIRONMENT_H

#include "base.h"

#include "sessions/map.h"

#include "platform.h"

struct sessions_core;

// ENVIRON_HIDDEN: kept, shown by `environment show -h`, never given to a program.
#define SESSIONS_ENVIRON_HIDDEN 0x1u

// One variable: the name as first set (a later set with other case keeps it, as the C's tree did),
// and its value unless removed (`-r`).
struct sessions_environment_entry {
    struct buf name;
    bool has_value;
    struct buf value;
    uint32_t flags;
};

// The variables in environ_cmp's order (struct sessions_environment_entry).
struct sessions_environment {
    struct allocator *a;
    struct sessions_map vars;
};

// How environ_change changes a variable.
enum sessions_environment_change : uint8_t {
    // To a value, with flags.
    SESSIONS_ENVIRONMENT_SET,
    // `-u`: gone from the environment.
    SESSIONS_ENVIRONMENT_UNSET,
    // `-r`: removed from what programs get.
    SESSIONS_ENVIRONMENT_REMOVE,
};

// Which of the world's environments a change is to: the global one, or a session's.
struct sessions_environment_which {
    bool has_session;
    uint32_t session;
};

// An empty environment from a, and one freed with what it owns (environ_create, environ_free).
struct sessions_environment *sessions_environment_new(struct allocator *a);
void sessions_environment_free(struct allocator *a, struct sessions_environment *env);

size_t sessions_environment_count(const struct sessions_environment *env);
// The i-th entry in name order (environ_first/environ_next).
const struct sessions_environment_entry *sessions_environment_at(const struct sessions_environment *env, size_t i);
// environ_find: nullptr if absent.
const struct sessions_environment_entry *sessions_environment_find(const struct sessions_environment *env, str name);
// environ_set.
void sessions_environment_set(struct sessions_environment *env, str name, uint32_t flags, str value);
// environ_clear: the variable stays, with no value (`-r`). A new one gets no flags; an existing one
// keeps its flags.
void sessions_environment_clear(struct sessions_environment *env, str name);
// environ_put: from NAME=VALUE; nothing without an `=`.
void sessions_environment_put(struct sessions_environment *env, str var, uint32_t flags);
// environ_unset.
void sessions_environment_unset(struct sessions_environment *env, str name);
// environ_copy: every entry of src into dst, a removed one removed there.
void sessions_environment_copy_into(const struct sessions_environment *src, struct sessions_environment *dst);
// What a program started from env has for name (environ_visible_copy): false if absent, removed or
// hidden; *value views env's copy.
bool sessions_environment_visible(const struct sessions_environment *env, str name, str *value);
// What a started program gets (environ_push's set): every variable with a value and a name, not
// hidden, in name order, as views into env; *vars from a (nullptr for none), *count of them.
void sessions_environment_for_program(const struct sessions_environment *env, struct allocator *a,
                                      struct platform_env_var **vars, size_t *count);
// environ_log: each variable with a value, prefixed.
void sessions_environment_log(const struct sessions_environment *env, const char *prefix);

// The environment which names, if it still exists.
struct sessions_environment *sessions_environment_get(const struct sessions_core *core,
                                                      struct sessions_environment_which which);

// The one way the world's environments change (environ_change; kb ordos-environment-changed-event):
// environment set and a config file's VAR=value come here. When what a program would start with
// for name differs after, SESSIONS_EVENT_ENVIRONMENT_CHANGED is raised. A set to the value it had
// and a hidden variable tell nothing; nor does anything before the startup config has finished,
// whose assignments are the starting environment. value is read for a set alone.
void sessions_environment_change(struct sessions_core *core, struct sessions_environment_which which, str name,
                                 enum sessions_environment_change how, uint32_t flags, str value);
// environ_change of a NAME=VALUE string (a config file's assignment).
void sessions_environment_change_put(struct sessions_core *core, struct sessions_environment_which which, str var,
                                     uint32_t flags);

// A program's environment from the world (environ_for_session), from core->a: the global one, then
// the session's (none: nullptr), then TERM and its kind unless no_term, then IX (where the world
// is, which session) and IX_ENVIRONMENT (the number of the last change, to subscribe after).
struct sessions_environment *sessions_environment_for_session(struct sessions_core *core, const uint32_t *session,
                                                              bool no_term);

#endif
