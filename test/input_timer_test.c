// A string a pane's program starts and never ends (a title, a clipboard set): ix/vt gives it 5 seconds, and
// the core's timer asks for them, so what the program writes after shows again.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/input.h"
#include "sessions/objects.h"
#include "sessions/server.h"

#include "vt/grid.h"
#include "vt/input.h"
#include "vt/utf8.h"

#include <platform/reactor.h>

static bool shows(const struct sessions_core *core, uint32_t pane, str text) {
    const struct vt_screen *s = &sessions_core_pane(core, pane)->base;
    for (size_t i = 0; i < text.len; i++) {
        struct vt_grid_cell gc;
        vt_grid_get_cell(&s->grid, (uint32_t)i, s->grid.hsize, &gc);
        if (!str_eq(vt_utf8_bytes(&gc.data), str_slice(text, i, 1))) {
            return false;
        }
    }
    return true;
}

TEST(an_unended_string_hides_output_for_its_limit_only) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 1, "main", 0);
    world_tab(core, s, 0, 1, "pond", 1, 1);
    sessions_core_pane(core, 1)->input = sessions_input_parser_new(core, 1);
    platform_source_id id = sessions_source_encode((struct sessions_source){
        .kind = SESSIONS_SOURCE_TIMER, .timer_kind = SESSIONS_TIMER_PANE_INPUT, .n = 1});
    struct platform_input fired = {.kind = platform_input_timer, .u.timer = id};

    // Text and a whole title wait on nothing.
    sessions_input_parse(core, 1, STR("ab\x1b]0;title\x07"));
    EXPECT(shows(core, 1, STR("ab")));
    EXPECT(!platform_reactor_timer_pending(core->reactor, id));

    // A title never ended takes what follows, and its limit is asked for.
    sessions_input_parse(core, 1, STR("\x1b]0;never ended"));
    sessions_input_parse(core, 1, STR("lost"));
    EXPECT(!shows(core, 1, STR("ablost")));
    CHECK(platform_reactor_timer_pending(core->reactor, id));

    // Too early: still waited on, and asked for again.
    platform_reactor_cancel_timer(core->reactor, id);
    sessions_server_handle(core, &fired);
    CHECK(platform_reactor_timer_pending(core->reactor, id));

    // Due, with no wait in the test: given up, and the program's output shows.
    sessions_core_pane(core, 1)->input->ground_deadline = 0;
    platform_reactor_cancel_timer(core->reactor, id);
    sessions_server_handle(core, &fired);
    EXPECT(!platform_reactor_timer_pending(core->reactor, id));
    sessions_input_parse(core, 1, STR("cd"));
    EXPECT(shows(core, 1, STR("abcd")));

    // One open as a move happens has its limit in the new build too.
    sessions_input_parse(core, 1, STR("\x1b]0;open over a move"));
    struct sessions_pane *p = sessions_core_pane(core, 1);
    struct buf w;
    buf_init(&w, core->a);
    vt_input_handover_save(p->input, &w, nullptr);
    sessions_input_parser_free(p->a, p->input);
    platform_reactor_cancel_timer(core->reactor, id);
    p->input = sessions_input_parser_new(core, 1);
    struct vt_wire_reader r = vt_wire_reader_init(buf_str(&w));
    vt_input_handover_restore(p->input, &r, nullptr);
    buf_drop(&w);
    CHECK(!r.error);
    sessions_input_pane_restored(core, 1);
    CHECK(platform_reactor_timer_pending(core->reactor, id));
    p->input->ground_deadline = 0;
    sessions_server_handle(core, &fired);
    sessions_input_parse(core, 1, STR("ef"));
    EXPECT(shows(core, 1, STR("abcdef")));
    sessions_core_drop(core);
}
