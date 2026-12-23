// The answer line (status.c): a question a key asks on a client's status line, the keys that type
// and edit its line, and the function each answer calls, for every way entry's keys ask one (copy
// mode's search up and down, a jump to a character, goto line, the repeat count, a new session's
// name, a tab's new name).
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/key_bindings.h"
#include "sessions/parse.h"
#include "sessions/status.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "vt/grid.h"
#include "vt/screen.h"
#include "vt/utf8.h"

// Each answer, in order, joined by |.
static struct buf ask_answers;

static void ask_answered(struct sessions_core *core, const struct sessions_key_press *press, str text) {
    (void)core;
    (void)press;
    if (ask_answers.len != 0) {
        buf_put_byte(&ask_answers, '|');
    }
    buf_put(&ask_answers, text);
}

// A world with one session and tab, and a client of 80 by 24 on it.
static struct sessions_core *ask_world(uint32_t *client) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 1, "main", 0);
    world_tab(core, s, 0, 1, "pond", 1, 1);
    *client = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, *client);
    c->has_session = true;
    c->session = s;
    c->tty->sx = 80;
    c->tty->sy = 24;
    buf_init(&ask_answers, core->a);
    buf_clear(&ask_answers);
    return core;
}

static void ask_done(struct sessions_core *core) {
    buf_drop(&ask_answers);
    sessions_core_drop(core);
}

static bool ask(struct sessions_core *core, uint32_t client, const char *question, const char *initial,
                struct sessions_prompt_ask how) {
    struct sessions_key_press press = {.has_client = true, .client = client};
    return sessions_status_ask(core, &press, str_from(question), str_from(initial),
                               how.incremental ? STR("search") : STR("command"), how, ask_answered);
}

static int key(struct sessions_core *core, uint32_t client, platform_key_code k) {
    return sessions_status_prompt_key(core, client, k);
}

static void type(struct sessions_core *core, uint32_t client, const char *text) {
    for (size_t i = 0; text[i] != '\0'; i++) {
        EXPECT_EQ(key(core, client, (platform_key_code)(uint8_t)text[i]), 0);
    }
}

#define CTRL(c) ((platform_key_code)(c) | PLATFORM_KEYC_CTRL)

TEST(a_jump_is_answered_by_one_key) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    CHECK(ask(core, client, "(jump forward)", "", (struct sessions_prompt_ask){.one_key = true}));
    CHECK(sessions_status_prompt_active(core, client));
    // A second question waits for the first.
    EXPECT(!ask(core, client, "(goto line)", "", (struct sessions_prompt_ask){0}));
    // A key that types nothing is no answer.
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_UP), 0);
    EXPECT(sessions_status_prompt_active(core, client));
    EXPECT_EQ(key(core, client, 'x'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("x"));
    EXPECT(!sessions_status_prompt_active(core, client));
    ask_done(core);
}

TEST(a_repeat_count_is_answered_at_the_first_other_key_which_goes_on) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    CHECK(ask(core, client, "(repeat)", "3", (struct sessions_prompt_ask){.numeric = true}));
    EXPECT_EQ(key(core, client, '4'), 0);
    EXPECT_EQ(ask_answers.len, 0U);
    EXPECT_EQ(key(core, client, 'j'), 1);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("34"));
    EXPECT(!sessions_status_prompt_active(core, client));
    ask_done(core);
}

TEST(a_search_answers_each_change_and_steps_with_c_r_and_c_s) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    CHECK(ask(core, client, "(search up)", "foo", (struct sessions_prompt_ask){.incremental = true}));
    CHECK_STR_EQ(buf_str(&ask_answers), STR("="));
    type(core, client, "ab");
    EXPECT_EQ(key(core, client, CTRL('r')), 0);
    EXPECT_EQ(key(core, client, CTRL('s')), 0);
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_BSPACE), 0);
    EXPECT_EQ(key(core, client, CTRL('u')), 0);
    // On an empty line, the last search comes back.
    EXPECT_EQ(key(core, client, CTRL('r')), 0);
    // Enter ends it, with no answer of its own.
    EXPECT_EQ(key(core, client, '\r'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("=|=a|=ab|-ab|+ab|=a|=|=foo"));
    EXPECT(!sessions_status_prompt_active(core, client));
    ask_done(core);
}

TEST(a_name_is_typed_and_edited_and_answered_at_enter) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    CHECK(ask(core, client, "(tab rename)", "pond", (struct sessions_prompt_ask){0}));
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_BSPACE), 0);
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_HOME), 0);
    type(core, client, "X");
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_RIGHT), 0);
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_DC), 0);
    EXPECT_EQ(key(core, client, CTRL('e')), 0);
    type(core, client, " lake");
    EXPECT_EQ(key(core, client, CTRL('w')), 0);
    type(core, client, "river");
    // Tab completes nothing: command words went with the typed prompt.
    EXPECT_EQ(key(core, client, '\t'), 0);
    EXPECT_EQ(ask_answers.len, 0U);

    // It draws as the question and the line, on the status line.
    EXPECT(sessions_status_prompt_redraw(core, client));
    const struct sessions_client_status *st = sessions_status_get(core, client);
    CHECK(st != nullptr && st->has_active);
    struct buf row;
    buf_init(&row, core->a);
    uint32_t y = sessions_status_prompt_line_at(core, client);
    for (uint32_t x = 0; x < st->active.grid.sx; x++) {
        struct vt_grid_cell gc;
        vt_grid_get_cell(&st->active.grid, x, y, &gc);
        buf_put(&row, vt_utf8_bytes(&gc.data));
    }
    EXPECT(str_starts_with(buf_str(&row), STR("(tab rename) Xpn river ")));
    buf_drop(&row);
    EXPECT_EQ(sessions_status_prompt_cursor(core, client), 22U);

    EXPECT_EQ(key(core, client, '\r'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("Xpn river"));
    EXPECT(!sessions_status_prompt_active(core, client));
    ask_done(core);
}

// A key's sequence's calls, in order, as letters.
static struct buf seq_calls;

static void seq_rec(struct sessions_core *core, const struct sessions_key_press *press, const void *data) {
    (void)core;
    (void)press;
    buf_put_byte(&seq_calls, *(const char *)data);
}

static void seq_ask(struct sessions_core *core, const struct sessions_key_press *press, const void *data) {
    (void)data;
    buf_put_byte(&seq_calls, '?');
    (void)sessions_status_ask(core, press, STR("(name)"), STR(""), STR("command"), (struct sessions_prompt_ask){0},
                              ask_answered);
}

// The functions text names, as one action.
static struct sessions_action seq_typed(struct sessions_core *core, const char *text) {
    struct sessions_actions read;
    sessions_actions_init(&read);
    struct error err;
    EXPECT(sessions_parse_config_to_functions(core->a, str_from(text), nullptr, &read, nullptr, &err) == status_ok);
    struct sessions_action seq = sessions_action_sequence();
    seq.sequence = read;
    return seq;
}

// A key whose sequence asks a question in its middle, then waits on a channel: what comes before runs, the question
// is up with nothing held for it, its answer is the answer's own (the prompt keeps it), and the rest of the sequence
// waits in the key's run until the channel is signalled, then goes on in order.
TEST(a_paste_goes_on_the_line_and_not_to_the_pane) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    CHECK(ask(core, client, "(tab rename)", "", (struct sessions_prompt_ask){0}));
    sessions_client_paste(core, client, STR("caf\xc3\xa9 one\r\ntwo"));
    EXPECT(sessions_status_prompt_active(core, client));
    EXPECT_EQ(key(core, client, '\r'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("caf\xc3\xa9 one"));
    ask_done(core);
}

TEST(a_keys_sequence_asks_in_its_middle_and_goes_on_after_its_wait) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    struct error err;
    CHECK(sessions_commands_register(core->registry, &err) == status_ok);
    buf_init(&seq_calls, core->a);
    struct sessions_binding b = {.key = 'k', .action = sessions_action_sequence()};
    sessions_actions_push(core->a, &b.action.sequence, sessions_action_call(core->a, "rec", seq_rec, "a", 1));
    sessions_actions_push(core->a, &b.action.sequence, sessions_action_call(core->a, "ask", seq_ask, nullptr, 0));
    sessions_actions_push(core->a, &b.action.sequence, seq_typed(core, "channel wait seq"));
    sessions_actions_push(core->a, &b.action.sequence, sessions_action_call(core->a, "rec", seq_rec, "b", 1));
    sessions_key_bindings_dispatch(core, &b, &client, nullptr, nullptr);
    EXPECT_STR_EQ(buf_str(&seq_calls), STR("a?"));
    CHECK(sessions_status_prompt_active(core, client));
    EXPECT(sessions_runs_waiting(core));

    // The question is answered while the sequence waits.
    type(core, client, "pond");
    EXPECT_EQ(key(core, client, '\r'), 0);
    EXPECT_STR_EQ(buf_str(&ask_answers), STR("pond"));
    (void)sessions_runs_pass(core);
    EXPECT_STR_EQ(buf_str(&seq_calls), STR("a?"));

    // The signal wakes the key's run: the loop's next pass goes on with it.
    struct sessions_origin origin = {0};
    struct sessions_actions signal;
    sessions_actions_init(&signal);
    sessions_actions_push(core->a, &signal, seq_typed(core, "channel signal seq"));
    sessions_run(core, &origin, &signal);
    EXPECT_STR_EQ(buf_str(&seq_calls), STR("a?"));
    (void)sessions_runs_pass(core);
    EXPECT_STR_EQ(buf_str(&seq_calls), STR("a?b"));
    EXPECT(!sessions_runs_waiting(core));
    sessions_action_drop(core->a, &b.action);
    buf_drop(&seq_calls);
    ask_done(core);
}

TEST(escape_c_c_and_c_g_cancel_with_no_answer) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    platform_key_code cancels[] = {0x1b, CTRL('c'), CTRL('g')};
    for (size_t i = 0; i < sizeof cancels / sizeof cancels[0]; i++) {
        CHECK(ask(core, client, "new session name:", "", (struct sessions_prompt_ask){0}));
        type(core, client, "work");
        EXPECT_EQ(key(core, client, cancels[i]), 0);
        EXPECT(!sessions_status_prompt_active(core, client));
    }
    EXPECT_EQ(ask_answers.len, 0U);
    ask_done(core);
}

TEST(up_and_down_bring_back_each_kinds_earlier_answers) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    // Two names, then a search: each kind keeps its own.
    CHECK(ask(core, client, "new session name:", "", (struct sessions_prompt_ask){0}));
    type(core, client, "work\r");
    CHECK(ask(core, client, "(tab rename)", "", (struct sessions_prompt_ask){0}));
    type(core, client, "pond\r");
    CHECK(ask(core, client, "(search up)", "", (struct sessions_prompt_ask){.incremental = true}));
    type(core, client, "zebra\r");
    buf_clear(&ask_answers);

    CHECK(ask(core, client, "new session name:", "", (struct sessions_prompt_ask){0}));
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_UP), 0);
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_UP), 0);
    EXPECT_EQ(key(core, client, PLATFORM_KEYC_DOWN), 0);
    EXPECT_EQ(key(core, client, '\r'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("pond"));

    buf_clear(&ask_answers);
    CHECK(ask(core, client, "(search up)", "", (struct sessions_prompt_ask){.incremental = true}));
    EXPECT_EQ(key(core, client, CTRL('p')), 0);
    EXPECT_EQ(key(core, client, '\r'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("=|=zebra"));
    ask_done(core);
}

#define META(c) ((platform_key_code)(c) | PLATFORM_KEYC_META)

TEST(the_emacs_editing_keys_work_on_the_line) {
    uint32_t client;
    struct sessions_core *core = ask_world(&client);
    CHECK(ask(core, client, "(tab rename)", "big lake", (struct sessions_prompt_ask){0}));
    // M-b to the start of lake; C-t swaps the space and the l.
    EXPECT_EQ(key(core, client, META('b')), 0);
    EXPECT_EQ(key(core, client, CTRL('t')), 0);
    // M-b to the start, M-f past bigl, then C-v and a C-a typed as itself.
    EXPECT_EQ(key(core, client, META('b')), 0);
    EXPECT_EQ(key(core, client, META('b')), 0);
    EXPECT_EQ(key(core, client, META('f')), 0);
    EXPECT_EQ(key(core, client, CTRL('v')), 0);
    EXPECT_EQ(key(core, client, CTRL('a')), 0);
    // C-w then C-y puts back what it cut.
    EXPECT_EQ(key(core, client, CTRL('e')), 0);
    EXPECT_EQ(key(core, client, CTRL('w')), 0);
    EXPECT_EQ(key(core, client, CTRL('y')), 0);
    EXPECT_EQ(key(core, client, '\r'), 0);
    CHECK_STR_EQ(buf_str(&ask_answers), STR("bigl\x01 ake"));
    ask_done(core);
}
