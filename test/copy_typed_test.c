// Typing over a pane scrolled back is its program's: no letter is lost to copy mode's own keys, so no command runs
// without its first word.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/copy.h"
#include "sessions/input.h"
#include "sessions/ui.h"

static bool typed(struct sessions_core *core, platform_key_code key, uint64_t now, platform_key_code want_before) {
    platform_key_code before;
    bool left = sessions_copy_typed(core, 1, key, now, &before);
    EXPECT(before == want_before);
    EXPECT(left == !sessions_pane_in_copy_mode(core, 1));
    return left;
}

static void scroll_back(struct sessions_core *core) {
    CHECK(sessions_pane_copy_mode_enter(core, 1, 1, true, false));
}

static void search(struct sessions_core *core, str text) {
    struct sessions_mode_command cmd = {.args = &text, .nargs = 1};
    CHECK(sessions_copy_call(core, 1, &sessions_copy_cmd_search_backward, &cmd));
}

TEST(typing_over_the_history_is_never_lost) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 1, "main", 0);
    (void)world_tab(core, s, 1, 1, "edit", 1, 1);
    sessions_core_pane(core, 1)->input = sessions_input_parser_new(core, 1);
    sessions_input_parse(core, 1, STR("one apple\r\ntwo apples\r\n"));

    // Each letter of the first word counts, also those copy mode has a use for, and Enter does.
    static const platform_key_code first[] = {'e', 'g', 'n', 'r', 'f', 't', 'q', 'N', ' ', 0xe9, PLATFORM_C0_CR,
                                              PLATFORM_KEYC_BSPACE};
    for (size_t i = 0; i < sizeof first / sizeof *first; i++) {
        scroll_back(core);
        EXPECT(typed(core, first[i], 1000, 0));
    }
    // What moves the view stays the view's.
    static const platform_key_code moves[] = {PLATFORM_KEYC_UP, PLATFORM_KEYC_HOME, 'r' | PLATFORM_KEYC_CTRL,
                                              'v' | PLATFORM_KEYC_META, PLATFORM_C0_ESC};
    scroll_back(core);
    for (size_t i = 0; i < sizeof moves / sizeof *moves; i++) {
        EXPECT(!typed(core, moves[i], 1000, 0));
    }

    // Over a search n goes to the next match, Enter runs nothing, and a word that starts with n is whole.
    search(core, STR("apple"));
    CHECK(sessions_copy_of(core, 1)->searchmark != nullptr);
    EXPECT(!typed(core, PLATFORM_C0_CR, 1000, 0));
    EXPECT(!typed(core, 'n', 1000, 0));
    EXPECT(typed(core, 'p', 1150, 'n'));
    scroll_back(core);
    search(core, STR("apple"));
    EXPECT(!typed(core, 'n', 2000, 0));
    EXPECT(typed(core, 'l', 5000, 0));
    sessions_core_drop(core);
}
