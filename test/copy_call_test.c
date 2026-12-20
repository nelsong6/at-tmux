// Copy mode's commands called directly (copy_commands.c, kb ix-is-functions-commands-only-in-the-shell): what a key,
// the mouse, a menu entry or a prompt's answer holds is the command itself, called by sessions_copy_call with its
// arguments, with no name looked up and no words read.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/copy.h"
#include "sessions/input.h"
#include "sessions/paste.h"
#include "sessions/ui.h"

// A world with one pane, %1 (40 by 24), holding three lines, in copy mode.
static struct sessions_core *copy_world(uint32_t *session) {
    struct sessions_core *core = world_core();
    *session = world_session(core, 1, "main", 0);
    world_tab(core, *session, 0, 1, "pond", 1, 1);
    sessions_core_pane(core, 1)->input = sessions_input_parser_new(core, 1);
    sessions_input_parse(core, 1, STR("alpha beta\r\ngamma delta\r\nfish lake"));
    if (!sessions_pane_copy_mode_enter(core, 1, 1, false, false)) {
        fault("%s", "no copy mode");
    }
    return core;
}

// The command called in %1 with arguments (nargs of them) and a count (0 for none).
static bool call(struct sessions_core *core, uint32_t *session, const struct sessions_copy_command *command,
                 const str *args, size_t nargs, uint32_t count) {
    struct sessions_mode_command cmd = {
        .args = args, .nargs = nargs, .has_count = count != 0, .count = count, .session = session};
    return sessions_copy_call(core, 1, command, &cmd);
}

static const struct sessions_copy_mode *mode(const struct sessions_core *core) {
    return sessions_copy_of(core, 1);
}

TEST(the_keys_commands_move_select_and_copy) {
    uint32_t s;
    struct sessions_core *core = copy_world(&s);
    CHECK(mode(core) != nullptr);
    EXPECT_EQ(mode(core)->cy, 2U);
    CHECK(call(core, &s, &sessions_copy_cmd_start_of_line, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cx, 0U);
    CHECK(call(core, &s, &sessions_copy_cmd_cursor_up, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cy, 1U);
    CHECK(call(core, &s, &sessions_copy_cmd_begin_selection, nullptr, 0, 0));
    CHECK(call(core, &s, &sessions_copy_cmd_next_word_end, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cx, 5U);
    // C-w, M-w and a drag's end: copied, and copy mode left.
    CHECK(call(core, &s, &sessions_copy_cmd_copy_pipe_and_cancel, nullptr, 0, 0));
    EXPECT(mode(core) == nullptr);
    const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
    CHECK(pb != nullptr);
    EXPECT_STR_EQ(buf_str(&pb->data), STR("gamma"));
    // Out of copy mode, a call does nothing and says so.
    EXPECT(!call(core, &s, &sessions_copy_cmd_cursor_up, nullptr, 0, 0));
    sessions_core_drop(core);
}

TEST(a_count_repeats_the_command_once_given) {
    uint32_t s;
    struct sessions_core *core = copy_world(&s);
    CHECK(call(core, &s, &sessions_copy_cmd_cursor_up, nullptr, 0, 2));
    EXPECT_EQ(mode(core)->cy, 0U);
    CHECK(call(core, &s, &sessions_copy_cmd_cursor_down, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cy, 1U);
    // C-c, Escape and q leave.
    CHECK(call(core, &s, &sessions_copy_cmd_cancel, nullptr, 0, 0));
    EXPECT(mode(core) == nullptr);
    sessions_core_drop(core);
}

TEST(an_answer_is_the_commands_one_argument) {
    uint32_t s;
    struct sessions_core *core = copy_world(&s);
    // Search For and the searches: back to "gamma".
    str gamma = STR("gamma");
    CHECK(call(core, &s, &sessions_copy_cmd_search_backward, &gamma, 1, 0));
    EXPECT_EQ(mode(core)->cy, 1U);
    EXPECT_EQ(mode(core)->cx, 0U);
    // f: on to the next "d".
    str d = STR("d");
    CHECK(call(core, &s, &sessions_copy_cmd_jump_forward, &d, 1, 0));
    EXPECT_EQ(mode(core)->cx, 6U);
    // An answer starting with '-' is the text, not a flag.
    str dash = STR("-a");
    CHECK(call(core, &s, &sessions_copy_cmd_search_forward, &dash, 1, 0));
    EXPECT(mode(core) != nullptr);
    // A command given the wrong number of arguments does nothing but what follows every command.
    CHECK(call(core, &s, &sessions_copy_cmd_start_of_line, nullptr, 0, 0));
    CHECK(call(core, &s, &sessions_copy_cmd_jump_forward, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cx, 0U);
    str two[] = {STR("a"), STR("b")};
    CHECK(call(core, &s, &sessions_copy_cmd_jump_forward, two, 2, 0));
    EXPECT_EQ(mode(core)->cx, 0U);
    sessions_core_drop(core);
}

// The prompt keys go to a line its shell marked as a prompt's start (OSC 133;A), never to one marked as output's
// (133;C): no caller asks for output's since send-keys -X went. Copying keeps the text as a paste buffer.
TEST(the_prompt_keys_go_to_prompts_and_a_copy_is_kept) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 1, "main", 0);
    world_tab(core, s, 0, 1, "pond", 1, 1);
    sessions_core_pane(core, 1)->input = sessions_input_parser_new(core, 1);
    sessions_input_parse(core, 1,
                         STR("\x1b]133;A\x07$ one\r\n\x1b]133;C\x07out one\r\n\x1b]133;A\x07$ two\r\n\x1b]133;C\x07out two"));
    CHECK(sessions_pane_copy_mode_enter(core, 1, 1, false, false));
    EXPECT_EQ(mode(core)->cy, 3U);
    CHECK(call(core, &s, &sessions_copy_cmd_previous_prompt, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cy, 2U);
    CHECK(call(core, &s, &sessions_copy_cmd_previous_prompt, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cy, 0U);
    CHECK(call(core, &s, &sessions_copy_cmd_next_prompt, nullptr, 0, 0));
    EXPECT_EQ(mode(core)->cy, 2U);
    CHECK(call(core, &s, &sessions_copy_cmd_select_line, nullptr, 0, 0));
    CHECK(call(core, &s, &sessions_copy_cmd_copy_selection, nullptr, 0, 0));
    const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
    CHECK(pb != nullptr);
    EXPECT_STR_EQ(buf_str(&pb->data), STR("$ two"));
    sessions_core_drop(core);
}

// Every command, each called with no arguments in a fresh copy mode: none faults, and each is called.
TEST(every_command_can_be_called) {
    static const struct sessions_copy_command *const all[] = {
        &sessions_copy_cmd_append_selection,
        &sessions_copy_cmd_append_selection_and_cancel,
        &sessions_copy_cmd_back_to_indentation,
        &sessions_copy_cmd_begin_selection,
        &sessions_copy_cmd_bottom_line,
        &sessions_copy_cmd_cancel,
        &sessions_copy_cmd_clear_selection,
        &sessions_copy_cmd_copy_end_of_line,
        &sessions_copy_cmd_copy_end_of_line_and_cancel,
        &sessions_copy_cmd_copy_pipe_end_of_line,
        &sessions_copy_cmd_copy_pipe_end_of_line_and_cancel,
        &sessions_copy_cmd_copy_line,
        &sessions_copy_cmd_copy_line_and_cancel,
        &sessions_copy_cmd_copy_pipe_line,
        &sessions_copy_cmd_copy_pipe_line_and_cancel,
        &sessions_copy_cmd_copy_pipe_no_clear,
        &sessions_copy_cmd_copy_pipe,
        &sessions_copy_cmd_copy_pipe_and_cancel,
        &sessions_copy_cmd_copy_selection_no_clear,
        &sessions_copy_cmd_copy_selection,
        &sessions_copy_cmd_copy_selection_and_cancel,
        &sessions_copy_cmd_cursor_down,
        &sessions_copy_cmd_cursor_down_and_cancel,
        &sessions_copy_cmd_cursor_left,
        &sessions_copy_cmd_cursor_right,
        &sessions_copy_cmd_cursor_up,
        &sessions_copy_cmd_cursor_centre_vertical,
        &sessions_copy_cmd_cursor_centre_horizontal,
        &sessions_copy_cmd_end_of_line,
        &sessions_copy_cmd_goto_line,
        &sessions_copy_cmd_halfpage_down,
        &sessions_copy_cmd_halfpage_down_and_cancel,
        &sessions_copy_cmd_halfpage_up,
        &sessions_copy_cmd_history_bottom,
        &sessions_copy_cmd_history_top,
        &sessions_copy_cmd_jump_again,
        &sessions_copy_cmd_jump_backward,
        &sessions_copy_cmd_jump_forward,
        &sessions_copy_cmd_jump_reverse,
        &sessions_copy_cmd_jump_to_backward,
        &sessions_copy_cmd_jump_to_forward,
        &sessions_copy_cmd_jump_to_mark,
        &sessions_copy_cmd_next_prompt,
        &sessions_copy_cmd_previous_prompt,
        &sessions_copy_cmd_middle_line,
        &sessions_copy_cmd_next_matching_bracket,
        &sessions_copy_cmd_next_paragraph,
        &sessions_copy_cmd_next_space,
        &sessions_copy_cmd_next_space_end,
        &sessions_copy_cmd_next_word,
        &sessions_copy_cmd_next_word_end,
        &sessions_copy_cmd_other_end,
        &sessions_copy_cmd_page_down,
        &sessions_copy_cmd_page_down_and_cancel,
        &sessions_copy_cmd_page_up,
        &sessions_copy_cmd_pipe_no_clear,
        &sessions_copy_cmd_pipe,
        &sessions_copy_cmd_pipe_and_cancel,
        &sessions_copy_cmd_previous_matching_bracket,
        &sessions_copy_cmd_previous_paragraph,
        &sessions_copy_cmd_previous_space,
        &sessions_copy_cmd_previous_word,
        &sessions_copy_cmd_rectangle_on,
        &sessions_copy_cmd_rectangle_off,
        &sessions_copy_cmd_rectangle_toggle,
        &sessions_copy_cmd_refresh_from_pane,
        &sessions_copy_cmd_scroll_bottom,
        &sessions_copy_cmd_scroll_down,
        &sessions_copy_cmd_scroll_down_and_cancel,
        &sessions_copy_cmd_scroll_middle,
        &sessions_copy_cmd_scroll_to_mouse,
        &sessions_copy_cmd_scroll_top,
        &sessions_copy_cmd_scroll_up,
        &sessions_copy_cmd_search_again,
        &sessions_copy_cmd_search_backward,
        &sessions_copy_cmd_search_backward_text,
        &sessions_copy_cmd_search_backward_incremental,
        &sessions_copy_cmd_search_forward,
        &sessions_copy_cmd_search_forward_text,
        &sessions_copy_cmd_search_forward_incremental,
        &sessions_copy_cmd_search_reverse,
        &sessions_copy_cmd_select_line,
        &sessions_copy_cmd_select_word,
        &sessions_copy_cmd_selection_mode,
        &sessions_copy_cmd_set_mark,
        &sessions_copy_cmd_start_of_line,
        &sessions_copy_cmd_stop_selection,
        &sessions_copy_cmd_toggle_position,
        &sessions_copy_cmd_top_line,
    };
    EXPECT_EQ(sizeof all / sizeof all[0], 89U);
    uint32_t s;
    struct sessions_core *core = copy_world(&s);
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (mode(core) == nullptr) {
            CHECK(sessions_pane_copy_mode_enter(core, 1, 1, false, false));
        }
        EXPECT(call(core, &s, all[i], nullptr, 0, 0));
    }
    sessions_core_drop(core);
}
