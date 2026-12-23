// server-upgrade.c's records: a pane's screen comes through a move as it was.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/environment.h"
#include "vt/screen.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"

#include "base/codec.h"

#include <platform/ipc.h>
#include <platform/reactor.h>

#include <stdio.h>

static struct vt_wire_reader reader_of(const struct buf *b) {
    return vt_wire_reader_init(buf_str(b));
}

TEST(screens_round_trip) {
    struct allocator *a = alloc_heap();
    struct vt_screen s;
    vt_screen_init(&s, a, 10, 3, 100);
    (void)vt_screen_set_title(&s, STR("a title"));
    vt_screen_set_path(&s, STR("/p"));
    s.cx = 4;
    s.cy = 2;
    s.saved_cx = 1;
    s.mode = 0x30;
    for (size_t i = 0; i < s.ntabs; i++) {
        s.tabs[i] = i == 2;
    }
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_screen(&w, &s);
    struct vt_screen back;
    vt_screen_init(&back, a, 10, 3, 0);
    struct error err;
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_upgrade_restore_screen(&r, &back, &err) == status_ok);
    CHECK_STR_EQ(buf_str(&back.title), STR("a title"));
    CHECK(back.has_path);
    CHECK_STR_EQ(buf_str(&back.path), STR("/p"));
    CHECK(back.cx == 4 && back.cy == 2 && back.saved_cx == 1 && back.mode == 0x30);
    CHECK_EQ(back.ntabs, 10);
    for (size_t i = 0; i < back.ntabs && i < s.ntabs; i++) {
        CHECK_EQ(back.tabs[i], s.tabs[i]);
    }
    CHECK(back.grid.sx == 10 && back.grid.sy == 3);
    // A cursor past the screen is refused.
    s.cy = 3;
    buf_clear(&w);
    sessions_upgrade_save_screen(&w, &s);
    struct vt_screen past;
    vt_screen_init(&past, a, 10, 3, 0);
    r = reader_of(&w);
    CHECK(sessions_upgrade_restore_screen(&r, &past, &err) != status_ok);
    CHECK(r.error);
    vt_screen_drop(&past);
    vt_screen_drop(&back);
    vt_screen_drop(&s);
    buf_drop(&w);
}

#ifdef _WIN32
// The connection tests run where the move hands a connection on as a copy in the new build's
// process (Windows). On Unix the new build inherits the very descriptor, which one process can't
// stage without the old client's closing it under the new.

#endif
