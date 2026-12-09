// The environment: global and per session, and what a started program gets.
//
// From tmux's environ.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/environment.h"

#include "sessions/core.h"
#include "sessions/objects.h"
#include "sessions/server.h"
#include "sessions/session.h"

#include "platform.h"

// A byte as environ_cmp folds it: _stricmp lowers ASCII on Windows; strcmp compares bytes.
static unsigned char environment_fold(char c) {
    unsigned char b = (unsigned char)c;
#ifdef _WIN32
    if (b >= 'A' && b <= 'Z') {
        b = (unsigned char)(b - 'A' + 'a');
    }
#endif
    return b;
}

static int environment_name_cmp(str a, str b) {
    size_t n = a.len < b.len ? a.len : b.len;
    for (size_t i = 0; i < n; i++) {
        unsigned char x = environment_fold(a.ptr[i]);
        unsigned char y = environment_fold(b.ptr[i]);
        if (x != y) {
            return x < y ? -1 : 1;
        }
    }
    if (a.len == b.len) {
        return 0;
    }
    return a.len < b.len ? -1 : 1;
}

static int environment_compare(const void *key, const void *entry) {
    const str *k = key;
    const struct sessions_environment_entry *e = entry;
    return environment_name_cmp(*k, buf_str(&e->name));
}

struct sessions_environment *sessions_environment_new(struct allocator *a) {
    struct sessions_environment *env = ALLOC(a, struct sessions_environment, 1);
    env->a = a;
    SESSIONS_MAP_INIT(&env->vars, a, struct sessions_environment_entry, environment_compare);
    return env;
}

static void environment_entry_drop(struct sessions_environment_entry *e) {
    buf_drop(&e->name);
    buf_drop(&e->value);
}

void sessions_environment_free(struct allocator *a, struct sessions_environment *env) {
    for (size_t i = 0; i < sessions_map_count(&env->vars); i++) {
        environment_entry_drop(sessions_map_at(&env->vars, i));
    }
    sessions_map_drop(&env->vars);
    ALLOC_DROP(a, env, 1);
}

size_t sessions_environment_count(const struct sessions_environment *env) {
    return sessions_map_count(&env->vars);
}

const struct sessions_environment_entry *sessions_environment_at(const struct sessions_environment *env, size_t i) {
    return sessions_map_at(&env->vars, i);
}

const struct sessions_environment_entry *sessions_environment_find(const struct sessions_environment *env, str name) {
    return sessions_map_find(&env->vars, &name);
}

// The entry for name, made with no value and no flags if new.
static struct sessions_environment_entry *environment_entry(struct sessions_environment *env, str name) {
    bool added;
    struct sessions_environment_entry *e = sessions_map_put(&env->vars, &name, &added);
    if (added) {
        *e = (struct sessions_environment_entry){0};
        buf_init(&e->name, env->a);
        buf_init(&e->value, env->a);
        buf_put(&e->name, name);
    }
    return e;
}

void sessions_environment_set(struct sessions_environment *env, str name, uint32_t flags, str value) {
    struct sessions_environment_entry *e = environment_entry(env, name);
    e->flags = flags;
    e->has_value = true;
    buf_clear(&e->value);
    buf_put(&e->value, value);
}

void sessions_environment_clear(struct sessions_environment *env, str name) {
    struct sessions_environment_entry *e = environment_entry(env, name);
    e->has_value = false;
    buf_clear(&e->value);
}

void sessions_environment_put(struct sessions_environment *env, str var, uint32_t flags) {
    size_t eq = str_find(var, STR("="));
    if (eq == var.len) {
        return;
    }
    sessions_environment_set(env, str_slice(var, 0, eq), flags, str_slice(var, eq + 1, var.len - eq - 1));
}

void sessions_environment_unset(struct sessions_environment *env, str name) {
    struct sessions_environment_entry e;
    if (sessions_map_remove(&env->vars, &name, &e)) {
        environment_entry_drop(&e);
    }
}

void sessions_environment_copy_into(const struct sessions_environment *src, struct sessions_environment *dst) {
    for (size_t i = 0; i < sessions_map_count(&src->vars); i++) {
        const struct sessions_environment_entry *e = sessions_map_at(&src->vars, i);
        if (e->has_value) {
            sessions_environment_set(dst, buf_str(&e->name), e->flags, buf_str(&e->value));
        } else {
            sessions_environment_clear(dst, buf_str(&e->name));
        }
    }
}

bool sessions_environment_visible(const struct sessions_environment *env, str name, str *value) {
    const struct sessions_environment_entry *e = sessions_environment_find(env, name);
    if (e == nullptr || (e->flags & SESSIONS_ENVIRON_HIDDEN) != 0 || !e->has_value) {
        return false;
    }
    *value = buf_str(&e->value);
    return true;
}

// Whether a started program gets e.
static bool environment_given(const struct sessions_environment_entry *e) {
    return e->name.len != 0 && (e->flags & SESSIONS_ENVIRON_HIDDEN) == 0 && e->has_value;
}

void sessions_environment_for_program(const struct sessions_environment *env, struct allocator *a,
                                      struct platform_env_var **vars, size_t *count) {
    size_t n = 0;
    for (size_t i = 0; i < sessions_map_count(&env->vars); i++) {
        if (environment_given(sessions_map_at(&env->vars, i))) {
            n++;
        }
    }
    *count = n;
    *vars = nullptr;
    if (n == 0) {
        return;
    }
    struct platform_env_var *out = ALLOC(a, struct platform_env_var, n);
    size_t j = 0;
    for (size_t i = 0; i < sessions_map_count(&env->vars); i++) {
        const struct sessions_environment_entry *e = sessions_map_at(&env->vars, i);
        if (environment_given(e)) {
            out[j] = (struct platform_env_var){buf_str(&e->name), buf_str(&e->value)};
            j++;
        }
    }
    *vars = out;
}

void sessions_environment_log(const struct sessions_environment *env, const char *prefix) {
    for (size_t i = 0; i < sessions_map_count(&env->vars); i++) {
        const struct sessions_environment_entry *e = sessions_map_at(&env->vars, i);
        if (e->has_value && e->name.len != 0) {
            sessions_log_debug("%s%.*s=%.*s", prefix, (int)e->name.len, e->name.ptr, (int)e->value.len,
                               e->value.ptr);
        }
    }
}

struct sessions_environment *sessions_environment_get(const struct sessions_core *core,
                                                      struct sessions_environment_which which) {
    if (!which.has_session) {
        return core->environment;
    }
    struct sessions_session *s = sessions_core_session(core, which.session);
    return s == nullptr ? nullptr : s->environment;
}

void sessions_environment_change(struct sessions_core *core, struct sessions_environment_which which, str name,
                                 enum sessions_environment_change how, uint32_t flags, str value) {
    struct sessions_environment *env = sessions_environment_get(core, which);
    if (env == nullptr) {
        return;
    }
    // name and value may view env's own copies, which the change replaces.
    struct buf owned;
    buf_init(&owned, core->a);
    buf_put(&owned, name);
    size_t name_len = name.len;
    buf_put(&owned, value);
    name = str_slice(buf_str(&owned), 0, name_len);
    value = str_slice(buf_str(&owned), name_len, value.len);

    str seen;
    bool had = sessions_environment_visible(env, name, &seen);
    struct buf before;
    buf_init(&before, core->a);
    if (had) {
        buf_put(&before, seen);
    }
    switch (how) {
    case SESSIONS_ENVIRONMENT_SET:
        sessions_environment_set(env, name, flags, value);
        break;
    case SESSIONS_ENVIRONMENT_UNSET:
        sessions_environment_unset(env, name);
        break;
    case SESSIONS_ENVIRONMENT_REMOVE:
        sessions_environment_clear(env, name);
        break;
    }
    str after;
    bool has = sessions_environment_visible(env, name, &after);
    bool changed = had != has || (has && !str_eq(buf_str(&before), after));
    if (core->config_finished && changed) {
        struct sessions_event ev = {.kind = SESSIONS_EVENT_ENVIRONMENT_CHANGED};
        ev.environment_changed.has_session = which.has_session;
        ev.environment_changed.session = which.session;
        ev.environment_changed.name = name;
        ev.environment_changed.has_value = has;
        ev.environment_changed.value = has ? after : STR("");
        sessions_core_raise(core, &ev);
    }
    buf_drop(&before);
    buf_drop(&owned);
}

void sessions_environment_change_put(struct sessions_core *core, struct sessions_environment_which which, str var,
                                     uint32_t flags) {
    size_t eq = str_find(var, STR("="));
    if (eq == var.len) {
        return;
    }
    sessions_environment_change(core, which, str_slice(var, 0, eq), SESSIONS_ENVIRONMENT_SET, flags,
                                str_slice(var, eq + 1, var.len - eq - 1));
}

struct sessions_environment *sessions_environment_for_session(struct sessions_core *core, const uint32_t *session,
                                                              bool no_term) {
    struct sessions_environment *env = sessions_environment_new(core->a);
    if (core->environment != nullptr) {
        sessions_environment_copy_into(core->environment, env);
    }
    struct sessions_session *s = session == nullptr ? nullptr : sessions_core_session(core, *session);
    if (s != nullptr && s->environment != nullptr) {
        sessions_environment_copy_into(s->environment, env);
    }

    if (!no_term) {
        str term = sessions_opts_server_string(core, STR("default-terminal"));
        sessions_environment_set(env, STR("TERM"), 0, term);
        sessions_environment_set(env, STR("TERM_PROGRAM"), 0, STR("ix"));
        sessions_environment_set(env, STR("TERM_PROGRAM_VERSION"), 0, sessions_version());
        sessions_environment_set(env, STR("COLORTERM"), 0, STR("truecolor"));
    }

    int64_t idx = s == nullptr ? -1 : (int64_t)s->id;
    struct buf v;
    buf_init(&v, core->a);
    str path = sessions_socket_path(core);
    buf_format(&v, "%.*s,%u,%lld", (int)path.len, path.ptr, platform_process_id(), (long long)idx);
    sessions_environment_set(env, STR("IX"), 0, buf_str(&v));
    buf_clear(&v);
    buf_format(&v, "%llu", (unsigned long long)sessions_objects_environment_number(core));
    sessions_environment_set(env, STR("IX_ENVIRONMENT"), 0, buf_str(&v));
    buf_drop(&v);
    return env;
}
