// What a client below the server's integrity level may run (low.rs's tests). The requests are
// built on the stack: the gate only reads them.
#include <ammon_test.h>

#include "sessions/core.h"
#include "sessions/low.h"

#include <language.h>

struct low_set {
    struct lang_value value;
    struct lang_option_set set;
    struct lang_request request;
};

static void low_set_init(struct low_set *s, enum lang_option_scope scope, str name, str value) {
    *s = (struct low_set){0};
    s->value.value_case = lang_value_is_text;
    s->value.value.text = value;
    s->set.scope = scope;
    s->set.name = name;
    s->set.value = &s->value;
    lang_request_set_option_set(&s->request, &s->set);
}

static bool low_ok(const struct sessions_core *core, const struct lang_request *r) {
    struct error err;
    return sessions_low_request(core, r, &err) == status_ok;
}

// Whether a request is refused with part in its error.
static bool low_refused_with(const struct sessions_core *core, const struct lang_request *r, str part) {
    struct error err;
    if (sessions_low_request(core, r, &err) == status_ok) {
        return false;
    }
    str text = error_text(&err);
    return str_find(text, part) != text.len;
}

static bool low_set_ok(const struct sessions_core *core, enum lang_option_scope scope, str name, str value) {
    struct low_set s;
    low_set_init(&s, scope, name, value);
    return low_ok(core, &s.request);
}

static bool low_set_refused(const struct sessions_core *core, enum lang_option_scope scope, str name, str value,
                            str part) {
    struct low_set s;
    low_set_init(&s, scope, name, value);
    return low_refused_with(core, &s.request, part);
}

TEST(agents_set_their_own_pane_and_tab_options) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    CHECK(low_set_ok(core, lang_option_scope_pane, STR("@claude"), STR("working")));
    CHECK(low_set_ok(core, lang_option_scope_tab, STR("monitor-bell"), STR("on")));
    CHECK(low_set_ok(core, lang_option_scope_pane, STR("@claude-session"), STR("abc-1.2_3")));
    sessions_core_drop(core);
}

TEST(a_format_value_is_checked_once_expanded) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct low_set s;
    low_set_init(&s, lang_option_scope_pane, STR("@agent-question-sync"), STR("#{e|+:0#{@agent-question-sync},1}"));
    s.set.expand_format = true;
    // option set does the value's check after -F.
    CHECK(low_ok(core, &s.request));
    s.set.name = STR("@at-menu");
    CHECK(low_refused_with(core, &s.request, STR("@at-menu isn't one of the options allowed")));
    sessions_core_drop(core);
}

TEST(agents_read_and_use_channels_as_server_low_c_let_them) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct lang_request r = {0};
    struct lang_session_has has = {0};
    lang_request_set_session_has(&r, &has);
    CHECK(low_ok(core, &r));
    struct lang_channel_signal signal = {.channel = STR("c")};
    lang_request_set_channel_signal(&r, &signal);
    CHECK(low_ok(core, &r));
    struct lang_channel_lock lock = {.channel = STR("c")};
    lang_request_set_channel_lock(&r, &lock);
    CHECK(low_ok(core, &r));
    struct lang_channel_unlock unlock = {.channel = STR("c")};
    lang_request_set_channel_unlock(&r, &unlock);
    CHECK(low_ok(core, &r));
    struct lang_channel_signal job = {.channel = STR("#(x)")};
    lang_request_set_channel_signal(&r, &job);
    CHECK(low_refused_with(core, &r, STR("a format with #() runs a command")));
    sessions_core_drop(core);
}

TEST(what_a_low_client_is_refused_says_why) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct low_set s;
    low_set_init(&s, lang_option_scope_server, STR("@claude"), STR("x"));
    struct error err;
    CHECK(sessions_low_request(core, &s.request, &err) != status_ok);
    CHECK_STR_EQ(error_text(&err),
                 STR("option set: -g and -s set what every pane reads (a client at Low integrity, such as an agent, "
                     "can't)"));
    CHECK(low_set_refused(core, lang_option_scope_session, STR("@claude"), STR("x"),
                          STR("only a window's (-w) or pane's (-p) option is allowed")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@at-menu"), STR("x"),
                          STR("@at-menu isn't one of the options allowed")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@claude"), STR("#{E:x}"),
                          STR("@claude's value has a format, which a status line could expand")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@claude"), STR("#(rm)"),
                          STR("a format with #() runs a command")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@claude-session"), STR("a b"),
                          STR("other than letters, digits, . _ and -")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@claude-cwd"), STR("C:\\x;y"),
                          STR("a quote or a character commands treat specially")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@claude[1]"), STR("x"),
                          STR("an array option's index can't be set")));
    CHECK(low_set_refused(core, lang_option_scope_pane, STR("@claude"), STR("a\nb"), STR("a control character")));
    sessions_core_drop(core);
}

TEST(capture_only_prints_and_messages_send_no_input) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct lang_request r = {0};
    struct lang_pane_capture buffer = {.buffer = STR("b"), .has_buffer = true};
    lang_request_set_pane_capture(&r, &buffer);
    CHECK(low_refused_with(core, &r, STR("only -p")));
    struct lang_pane_capture plain = {0};
    lang_request_set_pane_capture(&r, &plain);
    CHECK(low_refused_with(core, &r, STR("only -p")));
    struct lang_pane_capture print = {.print = true};
    lang_request_set_pane_capture(&r, &print);
    CHECK(low_ok(core, &r));
    struct lang_message_show m = {.input = STR("x")};
    lang_request_set_message_show(&r, &m);
    CHECK(low_refused_with(core, &r, STR("-I sends input")));
    sessions_core_drop(core);
}

TEST(a_batch_is_checked_request_by_request) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct low_set ok;
    struct low_set nope;
    low_set_init(&ok, lang_option_scope_pane, STR("@claude"), STR("ok"));
    low_set_init(&nope, lang_option_scope_pane, STR("@nope"), STR("x"));
    struct lang_request items[2] = {ok.request, nope.request};
    struct lang_batch b = {.requests = {.items = items, .len = 2}};
    struct lang_request r = {0};
    lang_request_set_batch(&r, &b);
    CHECK(!low_ok(core, &r));
    sessions_core_drop(core);
}
