// Native panes (native.h): a program faked on a real connection, this test's process standing for
// the pane's, says PaneUp, draws, and is sent the person's input typed; a stranger is refused; and a
// native pane started for real (this test program as the world's file) runs with no terminal, and
// its end is its pane's, with remain-on-exit's message. In the one process, a pane whose words name
// an app the registry's starter knows runs it on a thread instead: no pid, its end posted to the
// loop, a respawn's new instance apart from the old, and a killed pane's app asked to end.
#include <ammon_test.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/door.h"
#include "sessions/environment.h"
#include "vt/grid.h"
#include "vt/image.h"
#include "vt/image_sixel.h"
#include "sessions/native.h"
#include "sessions/objects.h"
#include "sessions/proto.h"
#include "sessions/query.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "vt/utf8.h"
#include "vt/wire.h"

#include <platform/ipc.h>
#include <platform/reactor.h>

#define NATIVE_DEADLINE ((platform_source_id)0x7e58u)
#define NATIVE_WAIT_MS 10000U

// The native pane's program started for real: it ends at once (its body returning, so its leak
// check runs as it ends).
CHILD(native_ends_at_once) {}

// --- The fake program ----------------------------------------------------------------------------

struct fake {
    struct sessions_core *core;
    struct platform_listener *listener;
    struct platform_stream far;
    uint32_t client;
    struct sessions_proto_decoder in;
};

// The next input, or false once the deadline passes; the caller frees it.
static bool next_input(struct sessions_core *core, struct platform_input *in) {
    *in = platform_reactor_next(core->reactor);
    if (in->kind == platform_input_timer) {
        platform_input_free(in);
        return false;
    }
    return true;
}

// A client accepted on a real connection, its far end the fake program's.
static bool fake_connect(struct fake *f, const char *name) {
    struct sessions_core *core = f->core;
    sessions_proto_decoder_init(&f->in, core->a);
    f->far = (struct platform_stream){-1};
    struct buf label;
    buf_init(&label, core->a);
    buf_format(&label, "ix-native-%s-%u", name, platform_process_id());
    struct error err;
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    enum status st = platform_listener_listen(buf_str(&label), q, &f->listener, &err);
    platform_queue_unref(q);
    enum platform_connect_failure why;
    bool ok = st == status_ok && platform_ipc_connect(buf_str(&label), &f->far, &why, &err) == status_ok;
    buf_drop(&label);
    if (!ok) {
        return false;
    }
    platform_reactor_timer(core->reactor, NATIVE_DEADLINE, NATIVE_WAIT_MS);
    struct platform_input in;
    while (next_input(core, &in)) {
        if (in.kind == platform_input_connected) {
            sessions_server_accept(core, platform_input_take_connection(&in));
            platform_listener_connection_handled(f->listener);
            platform_reactor_cancel_timer(core->reactor, NATIVE_DEADLINE);
            const struct sessions_core_client_entry *e = vt_map_at(&core->clients, 0);
            f->client = e->id;
            return true;
        }
        platform_input_free(&in);
    }
    return false;
}

static void fake_drop(struct fake *f) {
    sessions_proto_decoder_drop(&f->in);
    if (f->far.socket != -1) {
        platform_stream_close(&f->far);
    }
    sessions_core_drop(f->core);
    if (f->listener != nullptr) {
        platform_listener_free(f->listener);
    }
}

// The fake program sends sessions a FromPane (taken), as the world's dispatch hands it over: to the
// handler registered for LANG_MSG_PANE, with the caller's pid.
static void fake_say(struct fake *f, uint32_t pid, struct lang_from_pane *from) {
    struct allocator *a = f->core->a;
    struct lang_to_sessions ts = {0};
    ts.caller = lang_new(a, &lang_caller_facts_desc);
    ts.caller->pid = pid;
    lang_to_sessions_set_pane(&ts, from);
    struct buf bytes;
    buf_init(&bytes, a);
    lang_encode(&lang_to_sessions_desc, &ts, &bytes);
    lang_clear(a, &lang_to_sessions_desc, &ts);
    const struct sessions_registry *r = f->core->registry;
    bool taken = false;
    for (size_t i = 0; i < r->connections.len && !taken; i++) {
        const struct sessions_registry_connection *h = &r->connections.items[i];
        if (h->first <= LANG_MSG_PANE && LANG_MSG_PANE <= h->last) {
            taken = h->handler(f->core, f->client, LANG_MSG_PANE, buf_str(&bytes));
        }
    }
    CHECK(taken);
    buf_drop(&bytes);
}

static struct lang_from_pane *up(struct allocator *a) {
    struct lang_from_pane *from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_up(from, lang_new(a, &lang_pane_up_desc));
    return from;
}

// The next ToPane sessions sent the fake program (the caller frees it), or nullptr after 10 s.
static struct lang_to_pane *fake_hear(struct fake *f) {
    struct allocator *a = f->core->a;
    for (;;) {
        uint32_t kind = 0;
        str payload = {0};
        struct error err;
        enum sessions_proto_next next = sessions_proto_decoder_next(&f->in, &kind, &payload, &err);
        if (next == sessions_proto_frame) {
            EXPECT_EQ(kind, (uint32_t)LANG_MSG_PANE);
            struct lang_from_sessions fs = {0};
            if (lang_decode(a, &lang_from_sessions_desc, payload, &fs, &err) != status_ok) {
                return nullptr;
            }
            struct lang_to_pane *to = lang_take(&lang_from_sessions_desc, &fs, lang_from_sessions_is_pane);
            lang_clear(a, &lang_from_sessions_desc, &fs);
            return to;
        }
        if (next == sessions_proto_bad) {
            return nullptr;
        }
        char chunk[4096];
        size_t got = 0;
        enum platform_stream_failure sf;
        if (platform_stream_read_within(f->far, chunk, sizeof chunk, NATIVE_WAIT_MS, &got, &sf, &err) != status_ok ||
            got == 0) {
            return nullptr;
        }
        sessions_proto_decoder_push(&f->in, (str){chunk, got});
    }
}

// A core with session s, its tab w and pane 0 (40x24), native and running as this process.
static struct sessions_core *native_world(void) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    struct sessions_pane *p = sessions_core_pane(core, 0);
    p->native = true;
    p->native_running = true;
    p->has_pid = true;
    p->pid = platform_process_id();
    return core;
}

// --- Cells ---------------------------------------------------------------------------------------

static void run_of(struct allocator *a, struct lang_draw *d, uint32_t col, uint32_t row, const char *text) {
    struct lang_run *run = lang_new(a, &lang_run_desc);
    run->col = col;
    run->row = row;
    str t = str_from(text);
    for (size_t i = 0; i < t.len; i++) {
        struct lang_cell *c = lang_list_push(a, &lang_cell_desc, &run->cells);
        c->text = lang_str_copy(a, str_slice(t, i, 1));
        c->width = 1;
    }
    lang_draw_op_set_run(lang_list_push(a, &lang_draw_op_desc, &d->ops), run);
}

static void row_text(const struct vt_screen *s, uint32_t y, struct buf *out) {
    buf_clear(out);
    for (uint32_t x = 0; x < s->grid.sx; x++) {
        struct vt_grid_cell gc;
        vt_grid_get_cell(&s->grid, x, y, &gc);
        buf_put(out, vt_utf8_bytes(&gc.data));
    }
}

// --- Tests ---------------------------------------------------------------------------------------

TEST(a_native_program_draws_its_pane_and_is_sent_input_typed) {
    struct fake f = {.core = native_world()};
    struct allocator *a = f.core->a;
    CHECK(fake_connect(&f, "draws"));
    uint32_t me = platform_process_id();

    // PaneUp from the pane's own process: its pane and size come back.
    fake_say(&f, me, up(a));
    struct lang_to_pane *to = fake_hear(&f);
    const struct lang_pane_started *started = to == nullptr ? nullptr : lang_to_pane_get_started(to);
    CHECK(started != nullptr);
    if (started != nullptr) {
        EXPECT_EQ(started->pane, 0U);
        EXPECT_EQ(started->size->cols, 40U);
        EXPECT_EQ(started->size->rows, 24U);
    }
    lang_free(a, &lang_to_pane_desc, to);
    struct sessions_pane *p = sessions_core_pane(f.core, 0);
    EXPECT(p->has_native_client && p->native_client == f.client);
    EXPECT(sessions_pane_has_terminal(p));

    // What it draws is on the pane's screen.
    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 2, 1, "hello");
    struct lang_from_pane *from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_draw(from, d);
    fake_say(&f, me, from);
    struct buf row;
    buf_init(&row, a);
    row_text(&sessions_core_pane(f.core, 0)->base, 1, &row);
    EXPECT(str_starts_with(buf_str(&row), STR("  hello")));

    // Its title, and an empty one puts the pane's own back.
    p = sessions_core_pane(f.core, 0);
    struct buf own;
    buf_init(&own, a);
    buf_put(&own, buf_str(&p->base.title));
    struct lang_title *title = lang_new(a, &lang_title_desc);
    title->text = lang_str_copy(a, STR("building"));
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_title(from, title);
    fake_say(&f, me, from);
    CHECK_STR_EQ(buf_str(&sessions_core_pane(f.core, 0)->base.title), STR("building"));
    title = lang_new(a, &lang_title_desc);
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_title(from, title);
    fake_say(&f, me, from);
    CHECK_STR_EQ(buf_str(&sessions_core_pane(f.core, 0)->base.title), buf_str(&own));

    // The mouse it asks for is the pane's mode.
    struct lang_mode *mode = lang_new(a, &lang_mode_desc);
    mode->mouse = lang_mouse_mode_any;
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_mode(from, mode);
    fake_say(&f, me, from);
    EXPECT((sessions_core_pane(f.core, 0)->base.mode & VT_MODE_MOUSE_ALL) != 0);

    // A key, a paste, a size and the focus go to it typed.
    sessions_native_key(f.core, 0, 'a');
    to = fake_hear(&f);
    const struct lang_key *key = to == nullptr ? nullptr : lang_to_pane_get_key(to);
    const str *text = key == nullptr ? nullptr : lang_key_get_text(key);
    CHECK(text != nullptr);
    if (text != nullptr) {
        CHECK_STR_EQ(*text, STR("a"));
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_paste(f.core, 0, STR("pasted"));
    to = fake_hear(&f);
    const struct lang_paste *paste = to == nullptr ? nullptr : lang_to_pane_get_paste(to);
    CHECK(paste != nullptr);
    if (paste != nullptr) {
        CHECK_STR_EQ(paste->text, STR("pasted"));
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_resize(f.core, 0, 30, 10, 8, 16);
    to = fake_hear(&f);
    const struct lang_resize *size = to == nullptr ? nullptr : lang_to_pane_get_resize(to);
    CHECK(size != nullptr);
    if (size != nullptr) {
        EXPECT_EQ(size->cols, 30U);
        EXPECT_EQ(size->rows, 10U);
        EXPECT_EQ(size->cell_width, 8U);
        EXPECT_EQ(size->cell_height, 16U);
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_focus(f.core, 0, true);
    to = fake_hear(&f);
    const struct lang_focus *focus = to == nullptr ? nullptr : lang_to_pane_get_focus(to);
    CHECK(focus != nullptr);
    if (focus != nullptr) {
        EXPECT(focus->focused);
    }
    lang_free(a, &lang_to_pane_desc, to);

    // Its end hangs up its connection, and the pane no longer runs.
    p = sessions_core_pane(f.core, 0);
    sessions_native_stop(f.core, p, false);
    EXPECT(!p->native_running && !p->has_native_client);
    EXPECT(!sessions_pane_has_terminal(p));
    EXPECT(sessions_core_client(f.core, f.client)->peer.bad);

    buf_drop(&own);
    buf_drop(&row);
    fake_drop(&f);
}

// A width by height picture of opaque red, filling cols by rows cells, stored as id.
static struct lang_image_store *red_picture(struct allocator *a, uint32_t id, uint32_t width, uint32_t height,
                                            uint32_t cols, uint32_t rows) {
    struct buf px;
    buf_init(&px, a);
    for (uint32_t i = 0; i < width * height; i++) {
        buf_put(&px, STR("\xff\x00\x00\xff"));
    }
    struct lang_image_store *store = lang_new(a, &lang_image_store_desc);
    store->id = id;
    store->width = width;
    store->height = height;
    store->cols = cols;
    store->rows = rows;
    store->format = lang_pixel_format_rgba;
    store->pixels = lang_str_copy(a, buf_str(&px));
    buf_drop(&px);
    return store;
}

static struct lang_image_place *placement(struct allocator *a, uint32_t id, uint32_t col, uint32_t row,
                                          uint32_t src_col, uint32_t cols) {
    struct lang_image_place *pl = lang_new(a, &lang_image_place_desc);
    pl->id = id;
    pl->col = col;
    pl->row = row;
    pl->src_col = src_col;
    pl->cols = cols;
    return pl;
}

TEST(a_stored_picture_is_checked_and_a_placement_cut_from_it) {
    struct allocator *a = alloc_heap();
    struct sessions_native_images s = {0};
    str why = STR("");
    // 9 by 4 pixels in 4 by 2 cells: each cell 2 by 2, the last column's 3 wide.
    struct lang_image_store *store = red_picture(a, 7, 9, 4, 4, 2);
    CHECK(sessions_native_image_store(a, &s, store, &why));
    CHECK_EQ(s.len, 1);
    // A second store of the id replaces it.
    CHECK(sessions_native_image_store(a, &s, store, &why));
    CHECK_EQ(s.len, 1);
    lang_free(a, &lang_image_store_desc, store);

    // Pixels that aren't width by height, none, and more cells than pixels are refused.
    store = red_picture(a, 8, 9, 4, 4, 2);
    store->height = 5;
    EXPECT(!sessions_native_image_store(a, &s, store, &why));
    store->height = 4;
    store->cols = 10;
    EXPECT(!sessions_native_image_store(a, &s, store, &why));
    store->cols = 0;
    EXPECT(!sessions_native_image_store(a, &s, store, &why));
    lang_free(a, &lang_image_store_desc, store);
    EXPECT_EQ(s.len, 1);

    // The last column's cells, to the edge: 3 pixels wide, the whole height.
    struct lang_image_place *pl = placement(a, 7, 0, 0, 3, 0);
    struct sessions_native_cut cut;
    CHECK(sessions_native_image_cut(a, &s, pl, &cut));
    EXPECT_EQ(cut.width, 3);
    EXPECT_EQ(cut.height, 4);
    // 3 by 4 pixels of 4 bytes.
    EXPECT_EQ(cut.pixels.len, 48);
    buf_drop(&cut.pixels);
    vt_sixel_drop(&cut.sixel);
    // Two cells from the second: 4 pixels; past the picture or a picture not stored, nothing.
    pl->src_col = 1;
    pl->cols = 2;
    CHECK(sessions_native_image_cut(a, &s, pl, &cut));
    EXPECT_EQ(cut.width, 4);
    buf_drop(&cut.pixels);
    vt_sixel_drop(&cut.sixel);
    pl->src_col = 4;
    EXPECT(!sessions_native_image_cut(a, &s, pl, &cut));
    pl->src_col = 0;
    pl->id = 9;
    EXPECT(!sessions_native_image_cut(a, &s, pl, &cut));
    lang_free(a, &lang_image_place_desc, pl);

    sessions_native_image_drop(&s, 7);
    EXPECT_EQ(s.len, 0);
    sessions_native_images_drop(a, &s);
}

static void say_place(struct fake *f, uint32_t me, struct lang_image_place *pl) {
    struct allocator *a = f->core->a;
    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    lang_draw_op_set_image_place(lang_list_push(a, &lang_draw_op_desc, &d->ops), pl);
    struct lang_from_pane *from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_draw(from, d);
    fake_say(f, me, from);
}

TEST(a_native_program_places_its_pictures_on_its_pane) {
    struct fake f = {.core = native_world()};
    struct allocator *a = f.core->a;
    CHECK(fake_connect(&f, "pictures"));
    uint32_t me = platform_process_id();
    fake_say(&f, me, up(a));
    lang_free(a, &lang_to_pane_desc, fake_hear(&f));

    // Stored: 8 by 4 pixels in 4 by 2 cells.
    struct lang_from_pane *from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_image_store(from, red_picture(a, 7, 8, 4, 4, 2));
    fake_say(&f, me, from);
    CHECK_EQ(sessions_core_pane(f.core, 0)->native_images.len, 1);

    // Two of its cells at (3, 2): on the screen there, the cursor where it was.
    const struct vt_screen *s = &sessions_core_pane(f.core, 0)->base;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    say_place(&f, me, placement(a, 7, 3, 2, 1, 2));
    s = &sessions_core_pane(f.core, 0)->base;
    CHECK_EQ(s->images.images.len, 1);
    const struct vt_image *im = &s->images.images.items[0];
    EXPECT_EQ(im->px, 3);
    EXPECT_EQ(im->py, 2);
    EXPECT_EQ(im->sx, 2);
    EXPECT_EQ(im->sy, 2);
    EXPECT_EQ(im->id, 7);
    EXPECT_EQ(s->cx, cx);
    EXPECT_EQ(s->cy, cy);

    // Placed again, whole, it moves; one not stored, or outside the pane, places nothing.
    say_place(&f, me, placement(a, 7, 10, 5, 0, 0));
    say_place(&f, me, placement(a, 9, 0, 0, 0, 0));
    say_place(&f, me, placement(a, 7, 40, 0, 0, 0));
    s = &sessions_core_pane(f.core, 0)->base;
    CHECK_EQ(s->images.images.len, 1);
    im = &s->images.images.items[0];
    EXPECT_EQ(im->px, 10);
    EXPECT_EQ(im->py, 5);
    EXPECT_EQ(im->sx, 4);

    // Dropped, it is forgotten and off the screen.
    struct lang_image_drop *drop = lang_new(a, &lang_image_drop_desc);
    drop->id = 7;
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_image_drop(from, drop);
    fake_say(&f, me, from);
    EXPECT_EQ(sessions_core_pane(f.core, 0)->native_images.len, 0);
    EXPECT_EQ(sessions_core_pane(f.core, 0)->base.images.images.len, 0);

    // Its end forgets what it stored.
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_image_store(from, red_picture(a, 3, 2, 2, 1, 1));
    fake_say(&f, me, from);
    EXPECT_EQ(sessions_core_pane(f.core, 0)->native_images.len, 1);
    sessions_native_stop(f.core, sessions_core_pane(f.core, 0), false);
    EXPECT_EQ(sessions_core_pane(f.core, 0)->native_images.len, 0);
    fake_drop(&f);
}

TEST(a_native_panes_state_and_pictures_are_carried_by_the_move) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    struct sessions_pane *p = sessions_core_pane(core, 0);
    p->has_native_client = true;
    p->native_client = 5;
    p->native_title_set = true;
    struct lang_image_store *store = red_picture(a, 7, 4, 2, 2, 1);
    str why = STR("");
    CHECK(sessions_native_image_store(a, &p->native_images, store, &why));
    lang_free(a, &lang_image_store_desc, store);
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_native(&w, p);

    // The new build's pane, before its record is read.
    sessions_native_images_drop(a, &p->native_images);
    p->native = false;
    p->native_running = false;
    p->has_native_client = false;
    p->native_client = 0;
    p->native_title_set = false;
    struct vt_wire_reader r = vt_wire_reader_init(buf_str(&w));
    CHECK(sessions_upgrade_restore_native(core, &r, 0));
    CHECK_EQ(vt_wire_left(&r), 0);
    p = sessions_core_pane(core, 0);
    EXPECT(p->native && p->native_running && p->has_native_client && p->native_title_set);
    EXPECT_EQ(p->native_client, 5);
    CHECK_EQ(p->native_images.len, 1);
    const struct sessions_native_image *im = &p->native_images.items[0];
    EXPECT_EQ(im->id, 7);
    EXPECT_EQ(im->width, 4);
    EXPECT_EQ(im->height, 2);
    EXPECT_EQ(im->cols, 2);
    EXPECT_EQ(im->bpp, 4);
    EXPECT_EQ(im->pixels.len, 32);

    // A record from a build before native panes has none: the pane stays as it was.
    sessions_native_images_drop(a, &p->native_images);
    p->native = false;
    r = vt_wire_reader_init(STR(""));
    CHECK(sessions_upgrade_restore_native(core, &r, 0));
    EXPECT(!sessions_core_pane(core, 0)->native);
    // One cut short is refused.
    buf_clear(&w);
    vt_wire_put_u32(&w, 1);
    vt_wire_put_u32(&w, 0);
    vt_wire_put_u32(&w, 2);
    r = vt_wire_reader_init(buf_str(&w));
    EXPECT(!sessions_upgrade_restore_native(core, &r, 0));

    buf_drop(&w);
    sessions_core_drop(core);
}

TEST(a_connection_that_isnt_a_running_native_panes_is_refused) {
    struct fake f = {.core = native_world()};
    struct allocator *a = f.core->a;
    CHECK(fake_connect(&f, "refused"));
    uint32_t me = platform_process_id();

    // Its first word must be PaneUp.
    struct lang_from_pane *from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_bell(from, lang_new(a, &lang_bell_desc));
    fake_say(&f, me, from);
    struct lang_to_pane *to = fake_hear(&f);
    CHECK(to != nullptr && to->message_case == lang_to_pane_is_refused);
    lang_free(a, &lang_to_pane_desc, to);

    // And its connection is ended once that has gone.
    EXPECT(sessions_core_client(f.core, f.client)->peer.bad);

    // A pane whose program isn't running has no program to be.
    sessions_core_pane(f.core, 0)->native_running = false;
    EXPECT(!sessions_core_pane(f.core, 0)->has_native_client);
    EXPECT(sessions_native_identify(f.core, &(struct lang_caller_facts){.pid = me}) == 0);

    // Nor does a pane that isn't native.
    struct sessions_pane *p = sessions_core_pane(f.core, 0);
    p->native = false;
    p->native_running = true;
    EXPECT(sessions_native_identify(f.core, &(struct lang_caller_facts){.pid = me}) == 0);
    p->native = true;
    EXPECT(sessions_native_identify(f.core, &(struct lang_caller_facts){.pid = me}) == 1);
    fake_drop(&f);
}

// The process pid has ended and the server was told, as its loop tells it; false after a minute.
static bool native_ended(struct sessions_core *core, uint32_t pid) {
    platform_reactor_timer(core->reactor, NATIVE_DEADLINE, 60000);
    bool ended = false;
    bool late = false;
    while (!ended && !late) {
        // Another timer (a respawn's hold) is passed over: only the deadline ends the wait.
        struct platform_input in = platform_reactor_next(core->reactor);
        if (in.kind == platform_input_exited && platform_input_exited_pid(&in) == pid) {
            sessions_server_child_exited(core, pid, platform_input_exit_status(&in));
            ended = true;
        } else if (in.kind == platform_input_timer && platform_input_timer_id(&in) == NATIVE_DEADLINE) {
            late = true;
        }
        platform_input_free(&in);
    }
    if (!late) {
        platform_reactor_cancel_timer(core->reactor, NATIVE_DEADLINE);
    }
    return ended;
}

// Whether the pane's screen shows remain-on-exit's message for a program that exited with 0.
static bool native_shows_dead(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    struct buf all;
    buf_init(&all, core->a);
    struct buf row;
    buf_init(&row, core->a);
    for (uint32_t y = 0; p != nullptr && y < p->base.grid.sy; y++) {
        row_text(&p->base, y, &row);
        buf_put(&all, buf_str(&row));
    }
    bool dead = str_find(buf_str(&all), STR("Pane is dead (status 0,")) != all.len;
    buf_drop(&row);
    buf_drop(&all);
    return dead;
}

TEST(a_native_panes_program_runs_with_no_terminal_and_its_end_is_the_panes) {
    struct sessions_core *core = world_core();
    // The global environment is this process's, as a server's is (server_init).
    struct platform_env_snapshot env;
    platform_env_snapshot(core->a, &env);
    for (size_t i = 0; i < env.len; i++) {
        sessions_environment_set(core->environment, env.vars[i].name, 0, env.vars[i].value);
    }
    platform_env_snapshot_drop(&env);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str words[] = {buf_str(&world), STR("--child"), STR("native_ends_at_once")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = words;
    sc.argc = 3;
    sc.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, 0);
    uint32_t pane = e->id;
    struct sessions_pane *p = e->pane;
    CHECK(p->native && p->native_running && p->has_pid && p->pty == nullptr);

    // Its end is the pane's, and remain-on-exit keeps it with its message.
    CHECK(native_ended(core, p->pid));
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr);
    EXPECT(!p->native_running && !sessions_pane_has_terminal(p) && p->native);
    EXPECT(native_shows_dead(core, pane));

    // A respawn with -N keeps it native, and starts its program again with no terminal.
    struct sessions_spawn_context again = sessions_spawn_context(s);
    again.has_wl = true;
    again.wl = wl;
    again.has_wp0 = true;
    again.wp0 = pane;
    again.idx = -1;
    again.flags = SESSIONS_SPAWN_RESPAWN | SESSIONS_SPAWN_NATIVE;
    uint32_t respawned = 0;
    CHECK(sessions_spawn_pane(core, &again, &respawned, &err) == status_ok);
    EXPECT_EQ(respawned, pane);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_running && p->pty == nullptr);
    CHECK(native_ended(core, p->pid));
    EXPECT(native_shows_dead(core, pane));

    buf_drop(&world);
    sessions_core_drop(core);
#ifdef _WIN32
    platform_jobs_finish();
#endif
}

// --- An app in the one process, on its channel ---------------------------------------------------

// The app's next record from the core, already sent (none waits): nullptr once the channel ended.
static struct lang_to_pane *app_hears(struct lang_channel *ch) {
    void *got = nullptr;
    return lang_channel_recv(ch, &got) ? got : nullptr;
}

// The app's channel, opened and run through the door: the core's first answer is taken.
static struct lang_channel *app_opens(struct sessions_core *core, struct lang_world *w, struct lang_to_pane **answer) {
    struct lang_channel *ch = nullptr;
    struct lang_world_error werr;
    EXPECT(lang_world_channel(w, lang_channel_pane, &ch, &werr) == status_ok);
    sessions_door_run(core);
    *answer = app_hears(ch);
    return ch;
}

static const struct lang_app_caller in_pane_0 = {.has_pane = true, .pane = 0};

TEST(a_native_app_in_process_draws_its_pane_and_is_sent_input_on_its_channel) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), &in_pane_0, &w, &werr) == status_ok);

    // Its channel opened: its pane and size come back, and it is the pane's program.
    struct lang_to_pane *to = nullptr;
    struct lang_channel *ch = app_opens(core, w, &to);
    const struct lang_pane_started *started = to == nullptr ? nullptr : lang_to_pane_get_started(to);
    CHECK(started != nullptr);
    if (started != nullptr) {
        EXPECT_EQ(started->pane, 0U);
        EXPECT_EQ(started->size->cols, 40U);
        EXPECT_EQ(started->size->rows, 24U);
    }
    lang_free(a, &lang_to_pane_desc, to);
    CHECK(sessions_core_pane(core, 0)->native_outlet != nullptr);

    // A record: its title.
    struct lang_title title = {.text = STR("building")};
    struct lang_from_pane m = {0};
    lang_from_pane_set_title(&m, &title);
    CHECK(lang_channel_send(ch, &m));
    // Frames published one over another: the core draws the latest.
    struct lang_from_pane *frame = lang_new(a, &lang_from_pane_desc);
    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 2, 1, "first");
    lang_from_pane_set_draw(frame, d);
    CHECK(lang_channel_publish(ch, frame));
    frame = lang_new(a, &lang_from_pane_desc);
    d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 2, 1, "hello");
    lang_from_pane_set_draw(frame, d);
    CHECK(lang_channel_publish(ch, frame));
    sessions_door_run(core);
    CHECK_STR_EQ(buf_str(&sessions_core_pane(core, 0)->base.title), STR("building"));
    struct buf row;
    buf_init(&row, a);
    row_text(&sessions_core_pane(core, 0)->base, 1, &row);
    EXPECT(str_starts_with(buf_str(&row), STR("  hello")));

    // A key and a size go to it on its channel.
    sessions_native_key(core, 0, 'a');
    to = app_hears(ch);
    const struct lang_key *key = to == nullptr ? nullptr : lang_to_pane_get_key(to);
    const str *text = key == nullptr ? nullptr : lang_key_get_text(key);
    CHECK(text != nullptr);
    if (text != nullptr) {
        CHECK_STR_EQ(*text, STR("a"));
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_resize(core, 0, 30, 10, 8, 16);
    to = app_hears(ch);
    const struct lang_resize *size = to == nullptr ? nullptr : lang_to_pane_get_resize(to);
    CHECK(size != nullptr);
    if (size != nullptr) {
        EXPECT_EQ(size->cols, 30U);
        EXPECT_EQ(size->rows, 10U);
    }
    lang_free(a, &lang_to_pane_desc, to);

    // It closes its channel: the pane stays as it was drawn.
    lang_channel_free(ch);
    sessions_door_run(core);
    CHECK(sessions_core_pane(core, 0)->native_outlet == nullptr);
    row_text(&sessions_core_pane(core, 0)->base, 1, &row);
    EXPECT(str_starts_with(buf_str(&row), STR("  hello")));

    // Opened again, its pane's end ends it: the app's recv ends.
    ch = app_opens(core, w, &to);
    CHECK(to != nullptr && lang_to_pane_get_started(to) != nullptr);
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_stop(core, sessions_core_pane(core, 0), false);
    CHECK(sessions_core_pane(core, 0)->native_outlet == nullptr);
    CHECK(app_hears(ch) == nullptr);
    lang_channel_free(ch);
    sessions_door_run(core);

    buf_drop(&row);
    lang_world_free(w);
    sessions_core_drop(core);
}

// An app in no pane, or in a pane that isn't native, is refused, and its channel ended.
TEST(an_app_whose_pane_isnt_native_is_refused_on_its_channel) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    sessions_core_pane(core, 0)->native = false;
    for (int i = 0; i < 2; i++) {
        struct lang_world *w;
        struct lang_world_error werr;
        CHECK(lang_world_in_process(a, sessions_door(core), i == 0 ? &in_pane_0 : nullptr, &w, &werr) == status_ok);
        struct lang_to_pane *to = nullptr;
        struct lang_channel *ch = app_opens(core, w, &to);
        const struct lang_pane_refused *refused = to == nullptr ? nullptr : lang_to_pane_get_refused(to);
        CHECK(refused != nullptr && refused->message.len != 0);
        lang_free(a, &lang_to_pane_desc, to);
        CHECK(app_hears(ch) == nullptr);
        CHECK(sessions_core_pane(core, 0)->native_outlet == nullptr);
        lang_channel_free(ch);
        sessions_door_run(core);
        lang_world_free(w);
    }
    sessions_core_drop(core);
}

// --- An app started in its pane, in the one process ------------------------------------------------

// The fake starter: "app" is an app here, "broken" one that won't start, and anything else none.
struct fake_starter {
    uint32_t starts;
    uint64_t next;
    uint32_t pane;
    size_t count;
    struct buf arg;
    uint64_t stopped;
};

static enum sessions_app_start fake_start(struct sessions_core *core, void *ctx, str app, size_t count,
                                          const str *args, uint32_t pane, uint64_t *instance, struct error *err) {
    (void)core;
    struct fake_starter *f = ctx;
    if (str_eq(app, STR("broken"))) {
        error_set(err, "broken won't start");
        return sessions_app_failed;
    }
    if (!str_eq(app, STR("app"))) {
        return sessions_app_not_one;
    }
    f->starts++;
    f->pane = pane;
    f->count = count;
    buf_clear(&f->arg);
    if (count > 0) {
        buf_put(&f->arg, args[0]);
    }
    *instance = ++f->next;
    return sessions_app_started;
}

static void fake_stop(struct sessions_core *core, void *ctx, uint64_t instance) {
    (void)core;
    ((struct fake_starter *)ctx)->stopped = instance;
}

// What the app's thread posts when its run returns.
struct app_end {
    uint32_t pane;
    uint64_t instance;
    int code;
    struct allocator *a;
};

static void app_end_run(struct sessions_core *core, void *data) {
    struct app_end *e = data;
    sessions_native_app_ended(core, e->pane, e->instance,
                              (struct platform_exit_status){.kind = platform_exit_code, .code = e->code});
    ALLOC_DROP(e->a, e, 1);
}

struct app_thread {
    struct sessions_door_line *line;
    struct app_end *end;
};

static void app_thread_ends(void *arg) {
    struct app_thread *t = arg;
    EXPECT(sessions_door_line_call(t->line, app_end_run, t->end));
}

// The app's run returns on a thread of its own, and its end reaches the loop through the line.
static void app_ends(struct sessions_core *core, struct sessions_door_line *line, uint32_t pane, uint64_t instance,
                     int code) {
    struct app_end *end = ALLOC(core->a, struct app_end, 1);
    *end = (struct app_end){.pane = pane, .instance = instance, .code = code, .a = core->a};
    struct app_thread at = {.line = line, .end = end};
    struct platform_thread *t = nullptr;
    struct error err;
    CHECK(platform_thread_start(app_thread_ends, &at, 0, "app", &t, &err) == status_ok);
    platform_thread_join(t);
    sessions_door_run(core);
}

TEST(a_native_pane_runs_a_world_app_in_process) {
    struct sessions_core *core = world_core();
    struct fake_starter f = {0};
    buf_init(&f.arg, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start = fake_start, .stop = fake_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str words[] = {buf_str(&world), STR("app"), STR("--flag")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = words;
    sc.argc = 3;
    sc.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, 0);
    uint32_t pane = e->id;
    struct sessions_pane *p = e->pane;
    // Started on a thread, in its pane, with its arguments: no process, no pid, no terminal.
    CHECK(f.starts == 1 && f.pane == pane && f.count == 1);
    CHECK_STR_EQ(buf_str(&f.arg), STR("--flag"));
    CHECK(p->native && p->native_running && p->native_app && !p->has_pid && p->pty == nullptr);
    EXPECT(p->native_instance == 1);

    // A take-over's start leaves an app in process running: the world's entry started it again in
    // its pane as the new build took over (ORD-817), and it has no process to watch.
    const struct sessions_registry *reg = core->registry;
    for (size_t i = 0; i < reg->parts.len; i++) {
        if (str_eq(str_from(reg->parts.items[i]->name), STR("sessions"))) {
            reg->parts.items[i]->start(core, reg->parts.items[i]->self);
        }
    }
    p = sessions_core_pane(core, pane);
    EXPECT(p->native_running && p->native_app && p->native_instance == 1);

    // Its end, from its thread, is the pane's, and remain-on-exit keeps it with its message.
    app_ends(core, line, pane, 1, 0);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr);
    EXPECT(!p->native_running && !p->native_app && p->native);
    EXPECT(native_shows_dead(core, pane));

    // A respawn starts it again, a new instance; the old instance's end, late, changes nothing.
    struct sessions_spawn_context again = sessions_spawn_context(s);
    again.has_wl = true;
    again.wl = wl;
    again.has_wp0 = true;
    again.wp0 = pane;
    again.idx = -1;
    again.flags = SESSIONS_SPAWN_RESPAWN | SESSIONS_SPAWN_NATIVE;
    uint32_t respawned = 0;
    CHECK(sessions_spawn_pane(core, &again, &respawned, &err) == status_ok);
    p = sessions_core_pane(core, pane);
    CHECK(f.starts == 2 && p->native_running && p->native_instance == 2);
    app_ends(core, line, pane, 1, 1);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && p->native_running && p->native_instance == 2);

    // Respawned with -k while it runs: the running instance is asked to end, and a third starts.
    again.flags = SESSIONS_SPAWN_RESPAWN | SESSIONS_SPAWN_KILL | SESSIONS_SPAWN_NATIVE;
    CHECK(sessions_spawn_pane(core, &again, &respawned, &err) == status_ok);
    EXPECT(f.stopped == 2);
    p = sessions_core_pane(core, pane);
    CHECK(f.starts == 3 && p->native_running && p->native_instance == 3);
    app_ends(core, line, pane, 2, 0);
    CHECK(sessions_core_pane(core, pane)->native_running);

    // One that won't start fails the spawn, saying why; a role it doesn't know starts as a process
    // as before (not tried here: the test's starter only counts).
    str broken[] = {buf_str(&world), STR("broken")};
    struct sessions_spawn_context bad = sessions_spawn_context(s);
    bad.argv = broken;
    bad.argc = 2;
    bad.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl2 = 0;
    struct buf cause;
    buf_init(&cause, core->a);
    EXPECT(sessions_spawn_window(core, &bad, &wl2, &err) != status_ok);
    EXPECT(str_find(error_text(&err), STR("broken won't start")) != error_text(&err).len);
    buf_drop(&cause);

    buf_drop(&world);
    buf_drop(&f.arg);
    sessions_core_drop(core);
    sessions_door_line_free(line);
}

// --- A respawn's kind ----------------------------------------------------------------------------

// A respawn request's program: its words.
static struct lang_program *program_of(const str *words, size_t count) {
    struct allocator *a = alloc_heap();
    struct lang_program *prog = lang_new(a, &lang_program_desc);
    for (size_t i = 0; i < count; i++) {
        lang_strs_push(a, &prog->argv, words[i]);
    }
    return prog;
}

// Runs a request (taken) by its entry, as the queue does, from client (nullptr: the server); its
// result.
static enum sessions_cmd_result run_request_from(struct sessions_core *core, const struct sessions_command_entry *entry,
                                                 struct lang_request *request, const uint32_t *client) {
    struct sessions_item *item = sessions_item_with_entry(core, entry, request);
    if (client != nullptr) {
        item->has_client = true;
        item->client = *client;
    }
    enum sessions_cmd_result result = entry->exec(core, item);
    sessions_item_free(item);
    return result;
}

static enum sessions_cmd_result run_request(struct sessions_core *core, const struct sessions_command_entry *entry,
                                            struct lang_request *request) {
    return run_request_from(core, entry, request, nullptr);
}

// PaneRespawn -k on pane with words, native when -N, from client (nullptr: the server).
static enum sessions_cmd_result pane_respawn_from(struct sessions_core *core, uint32_t pane, const str *words,
                                                  size_t count, bool native, const uint32_t *client) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = lang_new(a, &lang_request_desc);
    struct lang_pane_respawn *m = lang_new(a, &lang_pane_respawn_desc);
    m->target = lang_new(a, &lang_target_desc);
    struct lang_pane_id *id = lang_new(a, &lang_pane_id_desc);
    id->id = pane;
    lang_target_set_pane(m->target, id);
    m->kill = true;
    m->native = native;
    m->program = program_of(words, count);
    lang_request_set_pane_respawn(r, m);
    return run_request_from(core, &sessions_cmd_pane_respawn, r, client);
}

// PaneRespawn -k on pane with words, native when -N.
static enum sessions_cmd_result pane_respawn(struct sessions_core *core, uint32_t pane, const str *words,
                                             size_t count, bool native) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = lang_new(a, &lang_request_desc);
    struct lang_pane_respawn *m = lang_new(a, &lang_pane_respawn_desc);
    m->target = lang_new(a, &lang_target_desc);
    struct lang_pane_id *id = lang_new(a, &lang_pane_id_desc);
    id->id = pane;
    lang_target_set_pane(m->target, id);
    m->kill = true;
    m->native = native;
    m->program = program_of(words, count);
    lang_request_set_pane_respawn(r, m);
    return run_request(core, &sessions_cmd_pane_respawn, r);
}

// TabRespawn -k on tab with words, native when -N.
static enum sessions_cmd_result tab_respawn(struct sessions_core *core, uint32_t tab, const str *words, size_t count,
                                            bool native) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = lang_new(a, &lang_request_desc);
    struct lang_tab_respawn *m = lang_new(a, &lang_tab_respawn_desc);
    m->target = lang_new(a, &lang_target_desc);
    struct lang_tab_id *id = lang_new(a, &lang_tab_id_desc);
    id->id = tab;
    lang_target_set_tab(m->target, id);
    m->kill = true;
    m->native = native;
    m->program = program_of(words, count);
    lang_request_set_tab_respawn(r, m);
    return run_request(core, &sessions_cmd_tab_respawn, r);
}

// PaneRespawn and TabRespawn bring new words, so the pane is native exactly when they say -N (a
// native placeholder becomes a program with a terminal); a relaunch and the world's role-call
// respawn run the same kind of words again, so the pane keeps its kind.
TEST(a_respawn_with_new_words_takes_its_kind_from_dash_n_and_a_relaunch_keeps_it) {
    struct sessions_core *core = world_core();
    struct fake_starter f = {0};
    buf_init(&f.arg, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start = fake_start, .stop = fake_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str app[] = {buf_str(&world), STR("app")};
    str child[] = {buf_str(&world), STR("--child"), STR("native_ends_at_once")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = app;
    sc.argc = 2;
    sc.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    const struct sessions_core_pane_entry *first = vt_map_at(&core->panes, 0);
    uint32_t pane = first->id;
    uint32_t tab = sessions_core_pane(core, pane)->tab;
    CHECK(f.starts == 1);

    // keep-relaunch, once its app ended: native still, the app started again.
    app_ends(core, line, pane, 1, 0);
    CHECK(sessions_spawn_relaunch(core, nullptr, s, wl, pane, &err) == status_ok);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app && p->pty == nullptr);
    EXPECT(f.starts == 2);

    // The world's role-call respawn into the pane: native still.
    CHECK(sessions_query_pane_respawn(core, pane, app, 2, nullptr, &err) == status_ok);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app && p->pty == nullptr);
    EXPECT(f.starts == 3);

    // PaneRespawn and TabRespawn with -N: native.
    CHECK(pane_respawn(core, pane, app, 2, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app);
    EXPECT(f.starts == 4);
    CHECK(tab_respawn(core, tab, app, 2, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app);
    EXPECT(f.starts == 5);

    // TabRespawn without -N: a terminal, its app asked to end and none started.
    CHECK(tab_respawn(core, tab, child, 3, false) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(!p->native && !p->native_app && p->pty != nullptr);
    EXPECT(f.starts == 5 && f.stopped == 5);

    // PaneRespawn with -N makes it native again, and without -N a terminal.
    CHECK(pane_respawn(core, pane, app, 2, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app && p->pty == nullptr);
    EXPECT(f.starts == 6);
    CHECK(pane_respawn(core, pane, child, 3, false) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(!p->native && !p->native_app && p->pty != nullptr);
    EXPECT(f.starts == 6 && f.stopped == 6);

    // The world's role-call respawn keeps a terminal pane's kind too.
    CHECK(sessions_query_pane_respawn(core, pane, child, 3, nullptr, &err) == status_ok);
    p = sessions_core_pane(core, pane);
    CHECK(!p->native && p->pty != nullptr);
    EXPECT(f.starts == 6);

    buf_drop(&world);
    buf_drop(&f.arg);
    sessions_core_drop(core);
    sessions_door_line_free(line);
#ifdef _WIN32
    platform_jobs_finish();
#endif
}

// --- exec in the world's shell (ORD-827) ---------------------------------------------------------

// The fake caller facts: the one client that is the pane's app is in its pane; any other is in
// none.
static uint32_t own_app_client;
static uint32_t own_app_pane;

static struct sessions_caller_pane own_app_caller(const struct sessions_core *core, uint32_t client) {
    (void)core;
    if (client == own_app_client) {
        return (struct sessions_caller_pane){.kind = SESSIONS_CALLER_PANE, .pane = own_app_pane};
    }
    return (struct sessions_caller_pane){.kind = SESSIONS_CALLER_NO_PANE};
}

// `exec spt` in the world's shell: the shell's app asks for its own pane's respawn into the world
// app. It is let go, not asked to end, so its World is open for the answer, and its end once
// answered changes nothing; a respawn anyone else asks for still ends the app running.
TEST(a_respawn_a_panes_own_app_asks_for_lets_that_app_go) {
    struct sessions_core *core = world_core();
    struct fake_starter f = {0};
    buf_init(&f.arg, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start = fake_start, .stop = fake_stop, .ctx = &f};
    core->registry->caller_pane = own_app_caller;
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str shell[] = {buf_str(&world), STR("app")};
    str app[] = {buf_str(&world), STR("app"), STR("--flag")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = shell;
    sc.argc = 2;
    sc.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    uint32_t pane = ((const struct sessions_core_pane_entry *)vt_map_at(&core->panes, 0))->id;
    CHECK(f.starts == 1);
    own_app_client = sessions_client_create(core, nullptr);
    own_app_pane = pane;
    uint32_t other = sessions_client_create(core, nullptr);

    // The pane's own app asks: the world app runs in its pane, a new instance with its words, and
    // the app that asked is never asked to end.
    CHECK(pane_respawn_from(core, pane, app, 3, true, &own_app_client) == SESSIONS_CMD_NORMAL);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_running && p->native_app && p->native_instance == 2);
    EXPECT(f.starts == 2 && f.stopped == 0 && f.pane == pane);
    CHECK_STR_EQ(buf_str(&f.arg), STR("--flag"));
    // Its run returns once answered: the pane runs the new instance still.
    app_ends(core, line, pane, 1, 0);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && p->native_running && p->native_instance == 2);
    EXPECT(!native_shows_dead(core, pane));

    // Another caller's respawn asks the running app to end, as before.
    CHECK(pane_respawn_from(core, pane, app, 3, true, &other) == SESSIONS_CMD_NORMAL);
    EXPECT(f.stopped == 2 && f.starts == 3);

    // A world role that writes escape codes (no -N): the pane becomes a terminal, the app that
    // asked is let go, and its end leaves the terminal's program running.
    str child[] = {buf_str(&world), STR("--child"), STR("native_ends_at_once")};
    CHECK(pane_respawn_from(core, pane, child, 3, false, &own_app_client) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(!p->native && !p->native_app && p->pty != nullptr);
    EXPECT(f.stopped == 2 && f.starts == 3);
    app_ends(core, line, pane, 3, 0);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && p->pty != nullptr);
    EXPECT((p->flags & SESSIONS_PANE_EXITED) == 0);

    // Back to an app, then one that can't start: the respawn fails, saying why in the pane as a
    // failed respawn does, and the app that asked was still let go.
    CHECK(pane_respawn_from(core, pane, shell, 2, true, nullptr) == SESSIONS_CMD_NORMAL);
    CHECK(f.starts == 4 && sessions_core_pane(core, pane)->native_instance == 4);
    str broken[] = {buf_str(&world), STR("broken")};
    CHECK(pane_respawn_from(core, pane, broken, 2, true, &own_app_client) == SESSIONS_CMD_ERROR);
    EXPECT(f.stopped == 2);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && !p->native_running);
    EXPECT((p->flags & SESSIONS_PANE_EXITED) != 0 && p->status.kind == platform_exit_code && p->status.code == 1);

    buf_drop(&world);
    buf_drop(&f.arg);
    sessions_core_drop(core);
    sessions_door_line_free(line);
#ifdef _WIN32
    platform_jobs_finish();
#endif
}
