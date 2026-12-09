// house: counter
// What a client below the server's integrity level may run (server-low.c), as the gate.
//
// On Windows an agent runs under the user's own account at Low integrity, so Windows refuses its
// writes outside folders labelled Low; the server runs at the user's level, so anything it ran or
// wrote for such a client would be the agent's write as the user. Such a client opens only the
// server's low pipe and is marked low-trust; its requests carry it, and `config load` passes it
// to the requests it runs.
//
// It may only read, or set a tab's or pane's state the agent tools keep there: nothing that
// starts a program, writes a file, makes a pane or tab, or sends input to a pane, and no argument
// holding `#(`, which a format would run. The options it may set are named here, each value
// checked by what it holds, since the world's built-ins read some of them into what they run.
//
// From tmux's server-low.c (the fork's own):
// Copyright (c) 2026 Nelson Grip
// ISC licence: see COPYING.
#include "sessions/low.h"

#include "sessions/command.h"
#include "sessions/parse.h"

#include <language.h>

#include <inttypes.h>
#include <stdckdint.h>

// What an option a low client may set holds.
enum low_value : uint8_t {
    // Text, which formats may show but not expand.
    LOW_VALUE_TEXT,
    // An agent's session ID: put into what runs.
    LOW_VALUE_ID,
    // An agent's folder: put into what runs.
    LOW_VALUE_PATH,
};

static const struct {
    const char *name;
    enum low_value what;
} low_options[] = {
    // claude-pane: Claude Code and Codex hooks.
    {"@claude", LOW_VALUE_TEXT},
    {"@claude-hold", LOW_VALUE_TEXT},
    {"@claude-session", LOW_VALUE_ID},
    {"@claude-cwd", LOW_VALUE_PATH},
    {"@codex-session", LOW_VALUE_ID},
    {"@codex-cwd", LOW_VALUE_PATH},
    {"@codex-turn", LOW_VALUE_TEXT},
    {"@codex-end-turn", LOW_VALUE_TEXT},
    {"@codex-end-state", LOW_VALUE_TEXT},
    {"@codex-stopped-turn", LOW_VALUE_TEXT},
    {"@codex-monitor-bell", LOW_VALUE_TEXT},
    {"@agent-question-sync", LOW_VALUE_TEXT},
    {"@agent-question-async", LOW_VALUE_TEXT},
    {"@strip-active", LOW_VALUE_ID},
    // strip's panel, and strip-owner's strip.
    {"@strip-panel", LOW_VALUE_TEXT},
    {"@claude-closed", LOW_VALUE_TEXT},
    {"@strip-who", LOW_VALUE_TEXT},
    {"@strip-plan", LOW_VALUE_TEXT},
    {"@strip-pr", LOW_VALUE_TEXT},
    {"@strip-pr-colour", LOW_VALUE_TEXT},
    {"@strip-pr-url", LOW_VALUE_TEXT},
    {"@strip-ticket", LOW_VALUE_TEXT},
    {"@strip-focus-ticket", LOW_VALUE_TEXT},
    {"@strip-more", LOW_VALUE_TEXT},
    {"@strip-followups", LOW_VALUE_TEXT},
    {"@strip-reviews", LOW_VALUE_TEXT},
    {"@strip-agents", LOW_VALUE_TEXT},
    {"@strip-usage", LOW_VALUE_TEXT},
    {"@strip-ci", LOW_VALUE_TEXT},
};

// Options of the world's own a low client may set: none runs or writes anything.
static const char *const low_real_options[] = {
    // claude-pane, while Codex works.
    "monitor-bell",
};

// A refusal: what a client at Low integrity can't do (server_low_refuse).
STATUS static enum status low_refuse(struct error *err, str command, str why) {
    error_set(err, "%.*s: %.*s (a client at Low integrity, such as an agent, can't)", (int)command.len,
              command.ptr, (int)why.len, why.ptr);
    return status_failed;
}

static bool low_has_job(str s) {
    return str_find(s, STR("#(")) != s.len;
}

// No argument may hold a job: a format would run it as the user.
STATUS static enum status low_no_job(struct error *err, str command, const str *strings, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (low_has_job(strings[i])) {
            return low_refuse(err, command, STR("a format with #() runs a command"));
        }
    }
    return status_ok;
}

STATUS static enum status low_no_job1(struct error *err, str command, str s) {
    return low_no_job(err, command, &s, 1);
}

// An option's value as text, appended to out; false for none (unset, or no value).
static bool low_value_text(const struct lang_value *v, struct buf *out) {
    if (v == nullptr) {
        return false;
    }
    switch (v->value_case) {
    case lang_value_value_none:
    case lang_value_is_unset:
        return false;
    case lang_value_is_text:
        buf_put(out, *lang_value_get_text(v));
        return true;
    case lang_value_is_number:
        buf_format(out, "%" PRId64, *lang_value_get_number(v));
        return true;
    case lang_value_is_flag:
        buf_put(out, *lang_value_get_flag(v) ? STR("on") : STR("off"));
        return true;
    case lang_value_is_time:
        buf_format(out, "%" PRId64, *lang_value_get_time(v));
        return true;
    case lang_value_is_pane:
        buf_format(out, "%%%u", lang_value_get_pane(v)->id);
        return true;
    case lang_value_is_tab:
        buf_format(out, "@%u", lang_value_get_tab(v)->id);
        return true;
    case lang_value_is_session:
        buf_format(out, "$%u", lang_value_get_session(v)->id);
        return true;
    }
    return false;
}

// `name[i]`'s name and index.
static str low_split_index(str name, bool *has_idx, uint32_t *idx) {
    *has_idx = false;
    size_t open = str_find(name, STR("["));
    size_t least = 0;
    size_t start = 0;
    size_t count = 0;
    size_t last = 0;
    if (open == name.len || ckd_add(&least, open, 3) || name.len < least || ckd_add(&start, open, 1) || ckd_sub(&count, name.len, start) ||
        ckd_sub(&count, count, 1) || ckd_sub(&last, name.len, 1) || name.ptr[last] != ']') {
        return name;
    }
    str digits = str_slice(name, start, count);
    uint32_t n = 0;
    for (size_t i = 0; i < digits.len; i++) {
        char c = digits.ptr[i];
        if (c < '0' || c > '9' || ckd_mul(&n, n, 10u) || ckd_add(&n, n, (uint32_t)(c - '0'))) {
            return name;
        }
    }
    *has_idx = true;
    *idx = n;
    return str_slice(name, 0, open);
}

static bool low_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// Why value is wrong for an option holding what (server_low_bad_value), or nullptr.
static const char *low_bad_value(enum low_value what, str value) {
    for (size_t i = 0; i < value.len; i++) {
        unsigned char b = (unsigned char)value.ptr[i];
        if (b < 0x20 || b == 0x7f) {
            return "a control character";
        }
    }
    switch (what) {
    case LOW_VALUE_ID:
        if (value.len > 128) {
            return "more than 128 characters";
        }
        for (size_t i = 0; i < value.len; i++) {
            char c = value.ptr[i];
            if (!low_alnum(c) && c != '.' && c != '_' && c != '-') {
                return "other than letters, digits, . _ and -";
            }
        }
        break;
    case LOW_VALUE_PATH:
        for (size_t i = 0; i < value.len; i++) {
            if (str_find(STR("\"'`;#{}$&|<>%^"), (str){&value.ptr[i], 1}) != 14) {
                return "a quote or a character commands treat specially";
            }
        }
        break;
    case LOW_VALUE_TEXT:
        if (str_find(value, STR("#(")) != value.len || str_find(value, STR("#{")) != value.len) {
            return "a format, which a status line could expand";
        }
        break;
    }
    return nullptr;
}

STATUS enum status sessions_low_option(str name, bool has_idx, const str *value, struct error *err) {
    str command = STR("option set");
    if (has_idx) {
        return low_refuse(err, command, STR("an array option's index can't be set"));
    }
    for (size_t i = 0; i < sizeof low_real_options / sizeof low_real_options[0]; i++) {
        if (str_eq(name, str_from(low_real_options[i]))) {
            return status_ok;
        }
    }
    size_t found = sizeof low_options / sizeof low_options[0];
    for (size_t i = 0; i < sizeof low_options / sizeof low_options[0]; i++) {
        if (str_eq(name, str_from(low_options[i].name))) {
            found = i;
            break;
        }
    }
    if (found == sizeof low_options / sizeof low_options[0]) {
        error_set(err,
                  "option set: %.*s isn't one of the options allowed (a client at Low integrity, such as an agent, "
                  "can't)",
                  (int)name.len, name.ptr);
        return status_failed;
    }
    if (value == nullptr) {
        return status_ok;
    }
    const char *bad = low_bad_value(low_options[found].what, *value);
    if (bad != nullptr) {
        error_set(err, "option set: %.*s's value has %s (a client at Low integrity, such as an agent, can't)",
                  (int)name.len, name.ptr, bad);
        return status_failed;
    }
    return status_ok;
}

// An option set's checks (server_low_set_option, server_low_set_pane_option) and its option's
// (server_low_option).
STATUS static enum status low_option_set(const struct lang_option_set *o, struct error *err) {
    str name = STR("option set");
    struct buf value;
    buf_init(&value, alloc_heap());
    bool has_value = low_value_text(o->value, &value);
    str both[2] = {o->name, buf_str(&value)};
    enum status st = low_no_job(err, name, both, 2);
    if (st == status_ok && (o->global || o->scope == lang_option_scope_server)) {
        st = low_refuse(err, name, STR("-g and -s set what every pane reads"));
    }
    if (st == status_ok && o->append) {
        st = low_refuse(err, name, STR("-a appends"));
    }
    if (st == status_ok && o->scope != lang_option_scope_pane && o->scope != lang_option_scope_tab) {
        st = low_refuse(err, name, STR("only a window's (-w) or pane's (-p) option is allowed"));
    }
    if (st == status_ok) {
        bool has_idx;
        uint32_t idx;
        str opt = low_split_index(o->name, &has_idx, &idx);
        // With -F the value is a format until option set expands it, and option set checks what
        // it expands to (server_low_option after -F); here only the name and index are.
        str empty = STR("");
        str v = buf_str(&value);
        const str *checked = o->expand_format ? &empty : has_value ? &v : nullptr;
        st = sessions_low_option(opt, has_idx, checked, err);
    }
    buf_drop(&value);
    return st;
}

STATUS enum status sessions_low_request(const struct sessions_core *core, const struct lang_request *r,
                                        struct error *err) {
    // Reading.
    if (lang_request_get_message_show(r) != nullptr) {
        const struct lang_message_show *m = lang_request_get_message_show(r);
        if (low_no_job1(err, STR("message show"), m->text) != status_ok) {
            return status_failed;
        }
        if (m->input.len != 0) {
            return low_refuse(err, STR("message show"), STR("-I sends input to a pane"));
        }
        return status_ok;
    }
    if (lang_request_get_option_show(r) != nullptr) {
        return low_no_job1(err, STR("option show"), lang_request_get_option_show(r)->name);
    }
    if (lang_request_get_list(r) != nullptr) {
        return low_no_job1(err, STR("list"), lang_request_get_list(r)->order);
    }
    // Whether a session is there: server-low.c's "session has", a read like the lists.
    if (lang_request_get_query(r) != nullptr || lang_request_get_session_has(r) != nullptr) {
        return status_ok;
    }
    if (lang_request_get_command_list(r) != nullptr) {
        const struct lang_command_list *l = lang_request_get_command_list(r);
        struct buf joined;
        buf_init(&joined, alloc_heap());
        for (size_t i = 0; i < l->command.len; i++) {
            if (i != 0) {
                buf_put_byte(&joined, ' ');
            }
            buf_put(&joined, l->command.items[i]);
        }
        str both[2] = {l->format, buf_str(&joined)};
        enum status st = low_no_job(err, STR("command list"), both, 2);
        buf_drop(&joined);
        return st;
    }
    if (lang_request_get_key_list(r) != nullptr) {
        const struct lang_key_list *k = lang_request_get_key_list(r);
        str three[3] = {k->table, k->key, k->prefix};
        return low_no_job(err, STR("key list"), three, 3);
    }
    if (lang_request_get_pane_capture(r) != nullptr) {
        // Only -p (server_low_capture_pane): without it the capture is a paste buffer.
        const struct lang_pane_capture *p = lang_request_get_pane_capture(r);
        if (!p->print || p->has_buffer) {
            return low_refuse(err, STR("pane capture"),
                              STR("only -p, printing it, is allowed; a buffer is pasted into panes"));
        }
        return status_ok;
    }
    // A tab's or pane's state, kept by the agent tools.
    if (lang_request_get_option_set(r) != nullptr) {
        return low_option_set(lang_request_get_option_set(r), err);
    }
    if (lang_request_get_set_options(r) != nullptr) {
        const struct lang_set_options *s = lang_request_get_set_options(r);
        for (size_t i = 0; i < s->options.len; i++) {
            if (low_option_set(&s->options.items[i], err) != status_ok) {
                return status_failed;
            }
        }
        return status_ok;
    }
    if (lang_request_get_tab_set_status(r) != nullptr || lang_request_get_session_set_status(r) != nullptr) {
        return status_ok;
    }
    if (lang_request_get_sound_play(r) != nullptr) {
        const struct lang_sound_play *s = lang_request_get_sound_play(r);
        str both[2] = {s->sound, s->reason};
        return low_no_job(err, STR("sound play"), both, 2);
    }
    // The C's "channel wait" was every channel verb (-S, -L, -U), typed apart here.
    if (lang_request_get_channel_wait(r) != nullptr) {
        return low_no_job1(err, STR("channel wait"), lang_request_get_channel_wait(r)->channel);
    }
    if (lang_request_get_channel_signal(r) != nullptr) {
        return low_no_job1(err, STR("channel signal"), lang_request_get_channel_signal(r)->channel);
    }
    if (lang_request_get_channel_lock(r) != nullptr) {
        return low_no_job1(err, STR("channel lock"), lang_request_get_channel_lock(r)->channel);
    }
    if (lang_request_get_channel_unlock(r) != nullptr) {
        return low_no_job1(err, STR("channel unlock"), lang_request_get_channel_unlock(r)->channel);
    }
    // Running others of these, which are checked in turn.
    if (lang_request_get_config_load(r) != nullptr) {
        const struct lang_config_load *c = lang_request_get_config_load(r);
        return low_no_job(err, STR("config load"), c->paths.items, c->paths.len);
    }
    if (lang_request_get_batch(r) != nullptr) {
        const struct lang_batch *b = lang_request_get_batch(r);
        for (size_t i = 0; i < b->requests.len; i++) {
            const struct lang_request *one = &b->requests.items[i];
            if (one->request_case != lang_request_request_none && sessions_low_request(core, one, err) != status_ok) {
                return status_failed;
            }
        }
        return status_ok;
    }
    return low_refuse(err, sessions_parse_request_command(r), STR("it isn't one of the commands allowed"));
}

STATUS enum status sessions_low_gate(const struct sessions_core *core, const struct sessions_item *item,
                                     struct error *err) {
    if (!item->low_trust || item->request == nullptr) {
        return status_ok;
    }
    return sessions_low_request(core, item->request, err);
}
