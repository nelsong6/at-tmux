// Native panes (native.h): an app on its pane's channel, this test standing for it, is told its
// pane, draws, and is sent the person's input typed; an app in no native pane is refused; words that
// name no world app get no native pane. A pane whose words name an app the registry's starter knows
// runs it on a thread: no pid, its end posted to the loop, a respawn's new instance apart from the
// old, and a killed pane's app asked to end.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/door.h"
#include "sessions/job.h"
#include "sessions/layout.h"
#include "sessions/mouse.h"
#include "sessions/popup.h"
#include "sessions/status.h"
#include "sessions/tty.h"
#include "sessions/environment.h"
#include "vt/grid.h"
#include "vt/image.h"
#include "vt/image_sixel.h"
#include "sessions/native.h"
#include "sessions/objects.h"
#include "sessions/query.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "sessions/world_shell.h"
#include "vt/utf8.h"
#include "vt/wire.h"
#include "platform/core.h"
#include "platform/jobs.h"

#include <platform/ipc.h>
#include <platform/reactor.h>

// A program for a terminal pane: it ends at once (its body returning, so its leak check runs as
// it ends).
CHILD(native_ends_at_once) {}

// --- The app, on its channel --------------------------------------------------------------------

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

// The app says from (taken) on its channel, and the core takes it.
static void app_says(struct sessions_core *core, struct lang_channel *ch, struct lang_from_pane *from) {
    CHECK(lang_channel_send(ch, from));
    lang_free(core->a, &lang_from_pane_desc, from);
    sessions_door_run(core);
}

static const struct lang_app_caller in_pane_0 = {.has_pane = true, .pane = 0};

// An app in pane 0 of core: its World, and its channel once the core answered PaneStarted.
struct app {
    struct lang_world *world;
    struct lang_channel *channel;
};

static void app_start(struct sessions_core *core, struct app *app) {
    struct lang_world_error werr;
    CHECK(lang_world_in_process(core->a, sessions_door(core), &in_pane_0, &app->world, &werr) == status_ok);
    struct lang_to_pane *to = nullptr;
    app->channel = app_opens(core, app->world, &to);
    CHECK(to != nullptr && lang_to_pane_get_started(to) != nullptr);
    lang_free(core->a, &lang_to_pane_desc, to);
}

static void app_drop(struct sessions_core *core, struct app *app) {
    lang_channel_free(app->channel);
    sessions_door_run(core);
    lang_world_free(app->world);
}

// A core with session s, its tab w and pane 0 (40x24), native and running its app.
static struct sessions_core *native_world(void) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    struct sessions_pane *p = sessions_core_pane(core, 0);
    p->native = true;
    p->native_running = true;
    p->native_app = true;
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

static void hears_key(struct allocator *a, struct lang_channel *ch, const char *text) {
    struct lang_to_pane *to = app_hears(ch);
    const struct lang_key *key = to != nullptr ? lang_to_pane_get_key(to) : nullptr;
    const str *said = key != nullptr ? lang_key_get_text(key) : nullptr;
    CHECK(said != nullptr && str_eq(*said, str_from(text)));
    lang_free(a, &lang_to_pane_desc, to);
}

// What an app left unread as it let its pane go is the next one's to read (the shell it was typed in), before what is typed
// while no app has the pane; also what is typed before the core has heard of that end.
TEST(what_an_app_leaves_unread_is_the_next_ones) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    struct app first;
    app_start(core, &first);
    struct lang_from_pane *last = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_unread(last, lang_new(a, &lang_unread_desc));
    struct lang_key *left = lang_new(a, &lang_key_desc);
    lang_key_set_text(left, lang_str_copy(a, STR("a")));
    lang_to_pane_set_key(lang_list_push(a, &lang_to_pane_desc, &lang_from_pane_get_unread(last)->typed), left);
    lang_channel_end(first.channel, last);
    sessions_native_key(core, 0, 'b');
    sessions_door_run(core);
    sessions_native_key(core, 0, 'c');
    lang_world_free(first.world);

    struct app next;
    app_start(core, &next);
    hears_key(a, next.channel, "a");
    hears_key(a, next.channel, "b");
    hears_key(a, next.channel, "c");
    app_drop(core, &next);
    sessions_core_drop(core);
}

TEST(a_native_app_draws_its_pane_and_is_sent_input_typed) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    struct app app;
    app_start(core, &app);
    struct sessions_pane *p = sessions_core_pane(core, 0);
    EXPECT(p->native_outlet != nullptr);
    EXPECT(sessions_pane_has_terminal(p));

    // What it draws is on the pane's screen.
    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 2, 1, "hello");
    struct lang_from_pane *from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_draw(from, d);
    app_says(core, app.channel, from);
    struct buf row;
    buf_init(&row, a);
    row_text(&sessions_core_pane(core, 0)->base, 1, &row);
    EXPECT(str_starts_with(buf_str(&row), STR("  hello")));

    // Its title, and an empty one puts the pane's own back.
    p = sessions_core_pane(core, 0);
    struct buf own;
    buf_init(&own, a);
    buf_put(&own, buf_str(&p->base.title));
    struct lang_title *title = lang_new(a, &lang_title_desc);
    title->text = lang_str_copy(a, STR("building"));
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_title(from, title);
    app_says(core, app.channel, from);
    CHECK_STR_EQ(buf_str(&sessions_core_pane(core, 0)->base.title), STR("building"));
    title = lang_new(a, &lang_title_desc);
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_title(from, title);
    app_says(core, app.channel, from);
    CHECK_STR_EQ(buf_str(&sessions_core_pane(core, 0)->base.title), buf_str(&own));

    // The mouse it asks for is the pane's mode.
    struct lang_mode *mode = lang_new(a, &lang_mode_desc);
    mode->mouse = lang_mouse_mode_any;
    from = lang_new(a, &lang_from_pane_desc);
    lang_from_pane_set_mode(from, mode);
    app_says(core, app.channel, from);
    EXPECT((sessions_core_pane(core, 0)->base.mode & VT_MODE_MOUSE_ALL) != 0);

    // A key, a paste, a size and the focus go to it typed.
    sessions_native_key(core, 0, 'a');
    struct lang_to_pane *to = app_hears(app.channel);
    const struct lang_key *key = to == nullptr ? nullptr : lang_to_pane_get_key(to);
    const str *text = key == nullptr ? nullptr : lang_key_get_text(key);
    CHECK(text != nullptr);
    if (text != nullptr) {
        CHECK_STR_EQ(*text, STR("a"));
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_paste(core, 0, STR("pasted"));
    to = app_hears(app.channel);
    const struct lang_paste *paste = to == nullptr ? nullptr : lang_to_pane_get_paste(to);
    CHECK(paste != nullptr);
    if (paste != nullptr) {
        CHECK_STR_EQ(paste->text, STR("pasted"));
    }
    lang_free(a, &lang_to_pane_desc, to);
    // A client's empty paste reaches it as one empty paste: claude-harness's "paste the clipboard's image" (ATC-129).
    uint32_t client = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, client);
    c->has_session = true;
    c->session = 0;
    sessions_client_paste(core, client, nullptr, STR(""));
    to = app_hears(app.channel);
    paste = to == nullptr ? nullptr : lang_to_pane_get_paste(to);
    CHECK(paste != nullptr);
    if (paste != nullptr) {
        CHECK_EQ(paste->text.len, 0);
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_resize(core, 0, 30, 10, 8, 16);
    to = app_hears(app.channel);
    const struct lang_resize *size = to == nullptr ? nullptr : lang_to_pane_get_resize(to);
    CHECK(size != nullptr);
    if (size != nullptr) {
        EXPECT_EQ(size->cols, 30U);
        EXPECT_EQ(size->rows, 10U);
        EXPECT_EQ(size->cell_width, 8U);
        EXPECT_EQ(size->cell_height, 16U);
    }
    lang_free(a, &lang_to_pane_desc, to);
    sessions_native_focus(core, 0, true);
    to = app_hears(app.channel);
    const struct lang_focus *focus = to == nullptr ? nullptr : lang_to_pane_get_focus(to);
    CHECK(focus != nullptr);
    if (focus != nullptr) {
        EXPECT(focus->focused);
    }
    lang_free(a, &lang_to_pane_desc, to);

    // Its end ends its channel, and the pane no longer runs.
    p = sessions_core_pane(core, 0);
    sessions_native_stop(core, p, false);
    EXPECT(!p->native_running && p->native_outlet == nullptr);
    EXPECT(!sessions_pane_has_terminal(p));
    EXPECT(app_hears(app.channel) == nullptr);

    buf_drop(&own);
    buf_drop(&row);
    app_drop(core, &app);
    sessions_core_drop(core);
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

TEST(a_stored_picture_is_checked_and_replaced_by_its_id) {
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

    sessions_native_image_drop(&s, 7);
    EXPECT_EQ(s.len, 0);
    sessions_native_images_drop(a, &s);
}

TEST(a_native_panes_state_and_pictures_are_carried_by_the_move) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    struct sessions_pane *p = sessions_core_pane(core, 0);
    p->native_title_set = true;
    struct lang_image_store *store = red_picture(a, 7, 4, 2, 2, 1);
    str why = STR("");
    CHECK(sessions_native_image_store(a, &p->native_images, store, &why));
    lang_free(a, &lang_image_store_desc, store);
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_native(&w, p);
    // The slot a connection's client once had stays in the layout, 0.
    struct vt_wire_reader slot = vt_wire_reader_init(buf_str(&w));
    EXPECT_EQ(vt_wire_get_u32(&slot) & 4U, 0U);
    EXPECT_EQ(vt_wire_get_u32(&slot), 0U);

    // The new build's pane, before its record is read.
    sessions_native_images_drop(a, &p->native_images);
    p->native = false;
    p->native_running = false;
    p->native_title_set = false;
    struct vt_wire_reader r = vt_wire_reader_init(buf_str(&w));
    CHECK(sessions_upgrade_restore_native(core, &r, 0));
    CHECK_EQ(vt_wire_left(&r), 0);
    p = sessions_core_pane(core, 0);
    EXPECT(p->native && p->native_running && p->native_title_set);
    CHECK_EQ(p->native_images.len, 1);
    const struct sessions_native_image *im = &p->native_images.items[0];
    EXPECT_EQ(im->id, 7);
    EXPECT_EQ(im->width, 4);
    EXPECT_EQ(im->height, 2);
    EXPECT_EQ(im->cols, 2);
    EXPECT_EQ(im->bpp, 4);
    EXPECT_EQ(im->pixels.len, 32);

    // A record from a build with connections, its client's flag and number set, reads the same.
    sessions_native_images_drop(a, &p->native_images);
    buf_clear(&w);
    vt_wire_put_u32(&w, 1U | 4U);
    vt_wire_put_u32(&w, 5);
    vt_wire_put_u32(&w, 0);
    r = vt_wire_reader_init(buf_str(&w));
    CHECK(sessions_upgrade_restore_native(core, &r, 0));
    CHECK_EQ(vt_wire_left(&r), 0);
    EXPECT(sessions_core_pane(core, 0)->native);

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

// A pane runs a world app, Claude Code or the world's shell, nothing else (kb
// c-world-strangers-enforced (1)): words no app has (here given in today's command-line form, ix.exe's
// path first, which is read once and dropped) fail, naming the way in, and make no pane; without -N
// too, since every pane that starts is native (kb c-world-native-panes-now, ORD-1049).
TEST(words_that_arent_a_world_app_get_no_native_pane) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "s", 0);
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
    EXPECT(sessions_spawn_window(core, &sc, &wl, &err) != status_ok);
    str want = STR("--child native_ends_at_once isn't a world app; run it from the shell");
    EXPECT(str_find(error_text(&err), want) != error_text(&err).len);
    EXPECT_EQ(vt_map_count(&core->panes), 0);

    sc.flags = 0;
    EXPECT(sessions_spawn_window(core, &sc, &wl, &err) != status_ok);
    want = STR("--child native_ends_at_once isn't a world app; run it from the shell");
    EXPECT(str_find(error_text(&err), want) != error_text(&err).len);
    EXPECT_EQ(vt_map_count(&core->panes), 0);

    buf_drop(&world);
    sessions_core_drop(core);
#ifdef _WIN32
    platform_jobs_finish();
#endif
}

// --- Its records and frames, and a refusal --------------------------------------------------------

TEST(a_native_app_in_process_draws_its_pane_and_is_sent_input_on_its_channel) {
    struct sessions_core *core = native_world();
    struct allocator *a = core->a;
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(a, sessions_door(core), &in_pane_0, &w, &werr) == status_ok);

    // Typed and pasted while the app is still starting: it waits for the channel.
    sessions_native_key(core, 0, 'l');
    sessions_native_paste(core, 0, STR("early"));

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
    to = app_hears(ch);
    const struct lang_key *early = to == nullptr ? nullptr : lang_to_pane_get_key(to);
    const str *early_text = early == nullptr ? nullptr : lang_key_get_text(early);
    CHECK(early_text != nullptr && str_eq(*early_text, STR("l")));
    lang_free(a, &lang_to_pane_desc, to);
    to = app_hears(ch);
    const struct lang_paste *early_paste = to == nullptr ? nullptr : lang_to_pane_get_paste(to);
    CHECK(early_paste != nullptr && str_eq(early_paste->text, STR("early")));
    lang_free(a, &lang_to_pane_desc, to);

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

// The Claude window ended when `shell -c` that Claude's tool ran took its pane: an app that only knows its caller's pane
// is refused it.
TEST(an_app_that_only_knows_its_callers_pane_doesnt_take_it) {
    struct sessions_core *core = native_world();
    struct app window;
    app_start(core, &window);
    const struct lang_outlet *its = sessions_core_pane(core, 0)->native_outlet;
    const struct lang_app_caller named = {.has_pane = true, .pane = 0, .pane_named = true};
    struct lang_world *w;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(core->a, sessions_door(core), &named, &w, &werr) == status_ok);
    struct lang_to_pane *to = nullptr;
    struct lang_channel *ch = app_opens(core, w, &to);
    CHECK(its != nullptr && sessions_core_pane(core, 0)->native_outlet == its);
    lang_free(core->a, &lang_to_pane_desc, to);
    lang_channel_free(ch);
    sessions_door_run(core);
    lang_world_free(w);
    app_drop(core, &window);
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
    uint32_t umask;
    bool has_umask;
    uint64_t stopped;
};

static enum sessions_app_start fake_start(struct sessions_core *core, void *ctx, const struct sessions_app_starting *how,
                                          uint64_t *instance, struct error *err) {
    (void)core;
    struct fake_starter *f = ctx;
    if (str_eq(how->app, STR("broken"))) {
        error_set(err, "broken won't start");
        return sessions_app_failed;
    }
    if (!str_eq(how->app, STR("app"))) {
        return sessions_app_not_one;
    }
    f->starts++;
    f->pane = how->pane;
    f->count = how->count;
    f->has_umask = how->umask != nullptr;
    f->umask = how->umask != nullptr ? *how->umask : 0;
    buf_clear(&f->arg);
    if (how->count > 0) {
        buf_put(&f->arg, how->args[0]);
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

// The fake starter of the world's shell: "shell" is an app here, started with start_in, and what
// it was started with is kept: its words (joined by "|"), its folder, and from its environment
// SESS_X, SHELL and PWD.
struct shell_starter {
    uint32_t starts;
    uint64_t next;
    uint32_t pane;
    struct buf app;
    struct buf args;
    struct buf cwd;
    struct buf sess_x;
    struct buf shell;
    struct buf pwd;
    uint64_t stopped;
};

static void shell_stop(struct sessions_core *core, void *ctx, uint64_t instance) {
    (void)core;
    ((struct shell_starter *)ctx)->stopped = instance;
}

static void shell_starter_init(struct shell_starter *f, struct allocator *a) {
    *f = (struct shell_starter){0};
    buf_init(&f->app, a);
    buf_init(&f->args, a);
    buf_init(&f->cwd, a);
    buf_init(&f->sess_x, a);
    buf_init(&f->shell, a);
    buf_init(&f->pwd, a);
}

static void shell_starter_drop(struct shell_starter *f) {
    buf_drop(&f->app);
    buf_drop(&f->args);
    buf_drop(&f->cwd);
    buf_drop(&f->sess_x);
    buf_drop(&f->shell);
    buf_drop(&f->pwd);
}

static enum sessions_app_start shell_start_in(struct sessions_core *core, void *ctx,
                                              const struct sessions_app_starting *how, uint64_t *instance,
                                              struct error *err) {
    (void)core;
    (void)err;
    struct shell_starter *f = ctx;
    if (!str_eq(how->app, STR(SESSIONS_SHELL_ROLE))) {
        return sessions_app_not_one;
    }
    f->starts++;
    f->pane = how->pane;
    buf_clear(&f->app);
    buf_put(&f->app, how->app);
    buf_clear(&f->args);
    for (size_t i = 0; i < how->count; i++) {
        if (i != 0) {
            buf_put_byte(&f->args, '|');
        }
        buf_put(&f->args, how->args[i]);
    }
    buf_clear(&f->cwd);
    buf_put(&f->cwd, how->cwd);
    buf_clear(&f->sess_x);
    buf_clear(&f->shell);
    buf_clear(&f->pwd);
    for (size_t i = 0; i < how->env_count; i++) {
        str name = how->env[i].name;
        struct buf *into = str_eq(name, STR("SESS_X")) ? &f->sess_x
                           : str_eq(name, STR("SHELL")) ? &f->shell
                           : str_eq(name, STR("PWD"))   ? &f->pwd
                                                        : nullptr;
        if (into != nullptr) {
            buf_put(into, how->env[i].value);
        }
    }
    *instance = ++f->next;
    return sessions_app_started;
}

// The world's shell is an app of the world's (ORD-856): a pane with no program, and a pane's line,
// run it in a native pane through the app starter, in the pane's folder (-c's) with the session's
// environment, SHELL the shell's link and PWD the folder; no pseudo-console and no pid.
TEST(the_worlds_shell_runs_in_a_native_pane) {
    struct sessions_core *core = world_core();
    struct shell_starter f;
    shell_starter_init(&f, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = shell_start_in, .ctx = &f};
    uint32_t s = world_session(core, 0, "s", 0);
    // The session's environment (set-environment's, which it owns).
    struct sessions_session *ss = sessions_core_session(core, s);
    if (ss->environment == nullptr) {
        ss->environment = sessions_environment_new(core->a);
    }
    sessions_environment_set(ss->environment, STR("SESS_X"), 0, STR("1"));
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str folder = platform_path_parent(buf_str(&world));
    struct buf link;
    buf_init(&link, core->a);
    sessions_shell_link(&link);

    // A new window with no program: the shell for a person to type at, in -c's folder.
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.cwd = &folder;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    CHECK(f.starts == 1);
    CHECK_STR_EQ(buf_str(&f.app), STR(SESSIONS_SHELL_ROLE));
    CHECK_STR_EQ(buf_str(&f.args), STR(""));
    CHECK_STR_EQ(buf_str(&f.cwd), folder);
    CHECK_STR_EQ(buf_str(&f.pwd), folder);
    CHECK_STR_EQ(buf_str(&f.sess_x), STR("1"));
    CHECK_STR_EQ(buf_str(&f.shell), buf_str(&link));
    const struct sessions_pane *p = sessions_core_pane(core, f.pane);
    CHECK(p != nullptr && p->native && p->native_running && p->native_app && !p->has_pid && p->pty == nullptr);

    // A pane's line a person gave (one word that names no app; SESSIONS_SPAWN_LINE, as a typed tab new says):
    // `-c line` in the shell, in its native pane, which holds the shell's words.
    str line[] = {STR("echo hi")};
    struct sessions_spawn_context sc2 = sessions_spawn_context(s);
    sc2.argv = line;
    sc2.argc = 1;
    sc2.cwd = &folder;
    sc2.flags = SESSIONS_SPAWN_LINE;
    CHECK(sessions_spawn_window(core, &sc2, &wl, &err) == status_ok);
    CHECK(f.starts == 2);
    CHECK_STR_EQ(buf_str(&f.args), STR("-c|echo hi"));
    p = sessions_core_pane(core, f.pane);
    CHECK(p != nullptr && p->native && p->native_app && p->pty == nullptr);
    CHECK(p->nwords == 3 && str_eq(buf_str(&p->words[0]), STR(SESSIONS_SHELL_ROLE)) &&
          str_eq(buf_str(&p->words[1]), STR("-c")) && str_eq(buf_str(&p->words[2]), STR("echo hi")));
    // The same words from a call, which names its app: no app, so no pane is started.
    struct sessions_spawn_context sc_call = sessions_spawn_context(s);
    sc_call.argv = line;
    sc_call.argc = 1;
    sc_call.cwd = &folder;
    CHECK(sessions_spawn_window(core, &sc_call, &wl, &err) != status_ok);
    CHECK(f.starts == 2);

    // A pane today's build saved in the session set, its start line with ix.exe's token first: the
    // restore reads it once into the app and its words, and the pane holds them typed, never the
    // world's file.
    bool rerun = false;
    struct lang_program *saved =
        sessions_set_pane_program(core->a, folder, STR(""), STR("ix shell -c 'echo old'"), &rerun);
    CHECK(rerun);
    struct sessions_spawn_context sc3 = sessions_spawn_context(s);
    sc3.argv = saved->argv.items;
    sc3.argc = saved->argv.len;
    sc3.cwd = &folder;
    CHECK(sessions_spawn_window(core, &sc3, &wl, &err) == status_ok);
    CHECK(f.starts == 3);
    CHECK_STR_EQ(buf_str(&f.app), STR(SESSIONS_SHELL_ROLE));
    CHECK_STR_EQ(buf_str(&f.args), STR("-c|echo old"));
    p = sessions_core_pane(core, f.pane);
    CHECK(p != nullptr && p->nwords == 3);
    if (p != nullptr && p->nwords == 3) {
        CHECK_STR_EQ(buf_str(&p->words[0]), STR(SESSIONS_SHELL_ROLE));
        CHECK_STR_EQ(buf_str(&p->words[2]), STR("echo old"));
    }
    lang_free(core->a, &lang_program_desc, saved);

    // Words in the command-line form an older build wrote (ix.exe's path, then the app) are read only by the set's
    // restore and the move: a caller that gives them now is refused, as words that name no app are.
    str old_form[] = {buf_str(&world), STR(SESSIONS_SHELL_ROLE), STR("--resume"), STR("r1")};
    struct sessions_spawn_context sc4 = sessions_spawn_context(s);
    sc4.argv = old_form;
    sc4.argc = 4;
    sc4.cwd = &folder;
    CHECK(sessions_spawn_window(core, &sc4, &wl, &err) != status_ok);
    CHECK(f.starts == 3);

    buf_drop(&link);
    buf_drop(&world);
    shell_starter_drop(&f);
    sessions_core_drop(core);
}

// A popup's answer as it closed.
struct popup_closed {
    bool closed;
    int32_t status;
};

static void popup_closed_with(struct sessions_core *core, int32_t status, void *data) {
    (void)core;
    struct popup_closed *c = data;
    c->closed = true;
    c->status = status;
}

// The app in a floating pane at its pane: its channel opened from a World whose caller is that
// pane, and the core's PaneStarted taken (its size into *cols and *rows).
static struct lang_channel *floating_app_opens(struct sessions_core *core, uint32_t pane, struct lang_world **w,
                                               uint32_t *cols, uint32_t *rows) {
    struct lang_app_caller caller = {.has_pane = true, .pane = pane};
    struct lang_world_error werr;
    EXPECT(lang_world_in_process(core->a, sessions_door(core), &caller, w, &werr) == status_ok);
    struct lang_to_pane *to = nullptr;
    struct lang_channel *ch = app_opens(core, *w, &to);
    const struct lang_pane_started *started = to == nullptr ? nullptr : lang_to_pane_get_started(to);
    EXPECT(started != nullptr);
    *cols = started == nullptr ? 0 : started->size->cols;
    *rows = started == nullptr ? 0 : started->size->rows;
    lang_free(core->a, &lang_to_pane_desc, to);
    return ch;
}

// A popup's line runs in the world's shell, an app of the world's (ORD-856): it starts through the
// app starter in a floating pane of the popup's job, in the popup's folder with the session's
// environment, and is no pane of any tab; it draws into the popup, is sent what is typed there on
// its channel, and its end closes the popup with its status. A popup closed first asks its app to
// end, and its floating pane goes.
TEST(a_popups_shell_runs_in_a_floating_pane) {
    struct sessions_core *core = world_core();
    struct allocator *a = core->a;
    struct shell_starter f;
    shell_starter_init(&f, a);
    core->registry->app_starter =
        (struct sessions_app_starter){.start_in = shell_start_in, .stop = shell_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, a);
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    // world_tab numbers its pane itself: the next is past it. Its layout is that one pane.
    core->next.pane = 1;
    sessions_layout_init_pane(core, 0, 0);
    struct sessions_session *ss = sessions_core_session(core, s);
    if (ss->environment == nullptr) {
        ss->environment = sessions_environment_new(a);
    }
    sessions_environment_set(ss->environment, STR("SESS_X"), 0, STR("1"));
    struct buf world;
    buf_init(&world, a);
    platform_world_file(&world);
    str folder = platform_path_parent(buf_str(&world));

    uint32_t client = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, client);
    c->has_session = true;
    c->session = s;
    c->tty->sx = 80;
    c->tty->sy = 24;

    struct popup_closed closed = {0};
    struct sessions_popup_callback cb = {.closed = popup_closed_with, .data = &closed};
    struct sessions_popup_spec spec = {
        .flags = SESSIONS_POPUP_CLOSEEXIT, .lines = VT_BOX_LINES_NONE, .px = 0, .py = 0, .sx = 20, .sy = 5,
        .session = &s};
    str text = STR("echo hi");
    struct sessions_popup_run run = {.shell = &text, .cwd = &folder};
    uint64_t id = 0;
    CHECK(sessions_popup_display(core, client, &spec, &run, &cb, &id));
    CHECK(f.starts == 1);
    CHECK_STR_EQ(buf_str(&f.args), STR("-c|echo hi"));
    CHECK_STR_EQ(buf_str(&f.cwd), folder);
    CHECK_STR_EQ(buf_str(&f.pwd), folder);
    CHECK_STR_EQ(buf_str(&f.sess_x), STR("1"));
    uint32_t pane = f.pane;
    const struct sessions_pane *fp = sessions_core_pane(core, pane);
    CHECK(fp != nullptr && fp->floating && fp->native_app && fp->pty == nullptr && !fp->has_pid);
    CHECK(fp->tab == SESSIONS_PANE_NO_TAB);
    const struct sessions_tab *t = sessions_core_tab(core, 0);
    size_t at = 0;
    CHECK(!sessions_id_list_position(&t->panes, pane, &at));

    // Its channel: the popup's size; it draws into the popup, and a key typed there reaches it.
    struct lang_world *w = nullptr;
    uint32_t cols = 0;
    uint32_t rows = 0;
    struct lang_channel *ch = floating_app_opens(core, pane, &w, &cols, &rows);
    EXPECT_EQ(cols, 20U);
    EXPECT_EQ(rows, 5U);
    struct lang_from_pane *frame = lang_new(a, &lang_from_pane_desc);
    struct lang_draw *d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 1, 2, "hi");
    lang_from_pane_set_draw(frame, d);
    CHECK(lang_channel_publish(ch, frame));
    sessions_door_run(core);
    uint64_t pid = 0;
    CHECK(sessions_popup_of_client(core, client, &pid) && pid == id);
    const struct sessions_ui_popup_entry *pe = vt_map_find(&core->ui->popups, &id);
    CHECK(pe != nullptr);
    const struct sessions_popup *pd = pe->popup;
    struct buf row;
    buf_init(&row, a);
    row_text(&pd->screen, 2, &row);
    EXPECT(str_starts_with(buf_str(&row), STR(" hi")));
    // Nothing reached the floating pane's own screen.
    row_text(&sessions_core_pane(core, pane)->base, 2, &row);
    EXPECT(!str_starts_with(buf_str(&row), STR(" hi")));

    // A string left open in it is given up once it is due, and what follows shows.
    sessions_popup_program_output(core, id, STR("\x1b[H\x1b]0;never ended"));
    platform_source_id late = sessions_source_encode((struct sessions_source){
        .kind = SESSIONS_SOURCE_TIMER, .timer_kind = SESSIONS_TIMER_POPUP_INPUT, .n = (uint32_t)id});
    struct platform_input due = {.kind = platform_input_timer, .u.timer = late};
    CHECK(platform_reactor_timer_pending(core->reactor, late));
    pd->ictx->ground_deadline = 0;
    sessions_server_handle(core, &due);
    sessions_popup_program_output(core, id, STR("yo"));
    row_text(&pd->screen, 0, &row);
    EXPECT(str_starts_with(buf_str(&row), STR("yo")));

    c = sessions_core_client(core, client);
    struct sessions_client_key ev = {.key = 'q'};
    buf_init(&ev.buf, a);
    CHECK_EQ(c->overlay->ops->key(core, client, c->overlay->data, &ev), 0);
    buf_drop(&ev.buf);
    struct lang_to_pane *to = app_hears(ch);
    const struct lang_key *key = to == nullptr ? nullptr : lang_to_pane_get_key(to);
    const str *typed = key == nullptr ? nullptr : lang_key_get_text(key);
    CHECK(typed != nullptr);
    if (typed != nullptr) {
        CHECK_STR_EQ(*typed, STR("q"));
    }
    lang_free(a, &lang_to_pane_desc, to);
    // So does a paste, and not the pane under it.
    sessions_client_paste(core, client, nullptr, STR("pasted"));
    to = app_hears(ch);
    const struct lang_paste *paste = to == nullptr ? nullptr : lang_to_pane_get_paste(to);
    CHECK(paste != nullptr && str_eq(paste->text, STR("pasted")));
    lang_free(a, &lang_to_pane_desc, to);

    // The move waits for it: it can't carry a floating pane.
    EXPECT(sessions_job_still_running(core));

    // Its end (status 3) closes the popup, and the floating pane goes.
    app_ends(core, line, pane, 1, 3);
    CHECK(closed.closed);
    EXPECT_EQ(closed.status, 3);
    CHECK(!sessions_popup_present(core, client));
    CHECK(sessions_core_pane(core, pane) == nullptr);
    EXPECT(f.stopped == 0);
    EXPECT(!sessions_job_still_running(core));
    lang_channel_free(ch);
    sessions_door_run(core);
    lang_world_free(w);

    // A second popup closed before its app ends: the app is asked to end, and its pane goes.
    struct popup_closed closed2 = {0};
    struct sessions_popup_callback cb2 = {.closed = popup_closed_with, .data = &closed2};
    CHECK(sessions_popup_display(core, client, &spec, &run, &cb2, &id));
    CHECK(f.starts == 2);
    pane = f.pane;
    CHECK(sessions_core_pane(core, pane) != nullptr);
    sessions_client_clear_overlay(core, client);
    CHECK(!sessions_popup_present(core, client));
    EXPECT(f.stopped == 2);
    CHECK(sessions_core_pane(core, pane) == nullptr);
    // Its late end changes nothing.
    app_ends(core, line, pane, 2, 0);

    // A third made into a pane from the popup's menu (a right click outside it, then To Horizontal
    // Pane): its floating pane joins the tab's layout with what the popup showed, its app running
    // on, and the job and popup go.
    struct popup_closed closed3 = {0};
    struct sessions_popup_callback cb3 = {.closed = popup_closed_with, .data = &closed3};
    CHECK(sessions_popup_display(core, client, &spec, &run, &cb3, &id));
    CHECK(f.starts == 3);
    pane = f.pane;
    struct lang_world *w3 = nullptr;
    struct lang_channel *ch3 = floating_app_opens(core, pane, &w3, &cols, &rows);
    frame = lang_new(a, &lang_from_pane_desc);
    d = lang_new(a, &lang_draw_desc);
    run_of(a, d, 0, 0, "kept");
    lang_from_pane_set_draw(frame, d);
    CHECK(lang_channel_publish(ch3, frame));
    sessions_door_run(core);
    c = sessions_core_client(core, client);
    struct sessions_client_key click = {.key = PLATFORM_KEYC_MOUSE};
    buf_init(&click.buf, a);
    click.m.x = 30;
    click.m.y = 10;
    click.m.b = SESSIONS_MOUSE_BUTTON_3;
    (void)c->overlay->ops->key(core, client, c->overlay->data, &click);
    click.key = 'h';
    click.m = (struct sessions_mouse){0};
    int closes = c->overlay->ops->key(core, client, c->overlay->data, &click);
    buf_drop(&click.buf);
    EXPECT_EQ(closes, 1);
    sessions_client_clear_overlay(core, client);
    const struct sessions_pane *joined = sessions_core_pane(core, pane);
    CHECK(joined != nullptr);
    EXPECT(!joined->floating && joined->tab == 0 && joined->native_running && joined->native_app);
    t = sessions_core_tab(core, 0);
    EXPECT(sessions_id_list_position(&t->panes, pane, &at));
    row_text(&joined->base, 0, &row);
    EXPECT(str_starts_with(buf_str(&row), STR("kept")));
    EXPECT(f.stopped == 2);
    EXPECT(!sessions_job_still_running(core));
    lang_channel_free(ch3);
    sessions_door_run(core);
    lang_world_free(w3);

    buf_drop(&row);
    buf_drop(&world);
    shell_starter_drop(&f);
    sessions_core_drop(core);
    sessions_door_line_free(line);
}

// A popup of a world app (the world's file with its role first) runs it as the shell's does: an app
// of the world's in a floating pane, never the world's file on a terminal (ORD-1049); its end
// closes the popup with its status.
TEST(a_popups_world_app_runs_in_a_floating_pane) {
    struct sessions_core *core = world_core();
    struct allocator *a = core->a;
    struct fake_starter f = {0};
    buf_init(&f.arg, a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = fake_start, .stop = fake_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, a);
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    core->next.pane = 1;
    sessions_layout_init_pane(core, 0, 0);
    struct buf world;
    buf_init(&world, a);
    platform_world_file(&world);

    uint32_t client = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, client);
    c->has_session = true;
    c->session = s;
    c->tty->sx = 80;
    c->tty->sy = 24;

    struct popup_closed closed = {0};
    struct sessions_popup_callback cb = {.closed = popup_closed_with, .data = &closed};
    struct sessions_popup_spec spec = {
        .flags = SESSIONS_POPUP_CLOSEEXIT, .lines = VT_BOX_LINES_NONE, .px = 0, .py = 0, .sx = 20, .sy = 5,
        .session = &s};
    str app[] = {STR("app"), STR("--flag")};
    struct sessions_popup_run run = {.argv = app, .argc = 2};
    uint64_t id = 0;
    CHECK(sessions_popup_display(core, client, &spec, &run, &cb, &id));
    CHECK(f.starts == 1);
    CHECK_STR_EQ(buf_str(&f.arg), STR("--flag"));
    const struct sessions_pane *fp = sessions_core_pane(core, f.pane);
    CHECK(fp != nullptr && fp->floating && fp->native_app && fp->pty == nullptr && !fp->has_pid);

    app_ends(core, line, f.pane, 1, 4);
    CHECK(closed.closed);
    EXPECT_EQ(closed.status, 4);
    CHECK(!sessions_popup_present(core, client));

    buf_drop(&world);
    buf_drop(&f.arg);
    sessions_core_drop(core);
    sessions_door_line_free(line);
}

TEST(a_native_pane_runs_a_world_app_in_process) {
    struct sessions_core *core = world_core();
    struct fake_starter f = {0};
    buf_init(&f.arg, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = fake_start, .stop = fake_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str words[] = {STR("app"), STR("--flag")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = words;
    sc.argc = 2;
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

    // One a shell gives its pane to has the shell's umask, so what it makes is no more open than the person asked.
    CHECK(!f.has_umask);
    struct lang_program program = {.argv = {.items = words, .len = 2}};
    const uint32_t umask = 077;
    CHECK(sessions_pane_exec(core, pane, &program, &umask, &err) == status_ok);
    CHECK(f.starts == 4 && f.has_umask && f.umask == 077);

    // One that won't start fails the spawn, saying why (a role it doesn't know is refused:
    // words_that_arent_a_world_app_get_no_native_pane).
    str broken[] = {STR("broken")};
    struct sessions_spawn_context bad = sessions_spawn_context(s);
    bad.argv = broken;
    bad.argc = 1;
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

// What a function said, said to no one.
static void said_to_no_one(void *to, enum sessions_out_kind kind, str text) {
    (void)to;
    (void)kind;
    (void)text;
}

// Calls a request (taken) by its entry with a sink of its own, from client (nullptr: the server); its result.
static enum sessions_cmd_result run_request_from(struct sessions_core *core, const struct sessions_command_entry *entry,
                                                 struct lang_request *request, const uint32_t *client) {
    struct sessions_sink sink = {.a = core->a, .put = said_to_no_one};
    if (client != nullptr) {
        sink.has_client = true;
        sink.client = *client;
    }
    enum sessions_cmd_result result = entry->call(core, &sink, request);
    lang_free(alloc_heap(), &lang_request_desc, request);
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

// The move carried a command the pane's shell ran (tab new -d guitar-tabs), and the world's entry
// holds the shell back while it runs (kb c-world-shell-children-and-move): the new build's pane runs
// no app it started, so the command's run is said to hold it, and it gets the keys and the end.
static void sessions_part_start(struct sessions_core *core) {
    const struct sessions_registry *reg = core->registry;
    for (size_t i = 0; i < reg->parts.len; i++) {
        if (str_eq(str_from(reg->parts.items[i]->name), STR("sessions"))) {
            reg->parts.items[i]->start(core, reg->parts.items[i]->self);
        }
    }
}

TEST(a_pane_held_by_a_carried_command_keeps_running_and_ends_with_it) {
    struct sessions_core *core = world_core();
    struct fake_starter f = {0};
    buf_init(&f.arg, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = fake_start, .stop = fake_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str words[] = {STR("app")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = words;
    sc.argc = 1;
    sc.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    uint32_t pane = ((const struct sessions_core_pane_entry *)vt_map_at(&core->panes, 0))->id;

    // The new build's pane as the move's record leaves it: native and running, no app of its own.
    struct sessions_pane *p = sessions_core_pane(core, pane);
    p->native_app = false;
    p->native_instance = 0;
    // Unheld, the take-over's start finds nothing to watch and takes it as ended: its keys go nowhere.
    sessions_part_start(core);
    p = sessions_core_pane(core, pane);
    EXPECT(!p->native_running);

    p->native_running = true;
    p->flags &= ~SESSIONS_PANE_EXITED;
    sessions_native_hold(core, pane, 7);
    sessions_part_start(core);
    p = sessions_core_pane(core, pane);
    CHECK(p->native_running && p->native_app && p->native_instance == 7 && !p->has_pid);
    EXPECT((p->flags & SESSIONS_PANE_EXITED) == 0);

    // Closing the pane ends the command.
    sessions_native_stop(core, p, true);
    EXPECT(f.stopped == 7);

    // Held again, its end is the pane's, with its status.
    sessions_native_hold(core, pane, 8);
    app_ends(core, line, pane, 8, 3);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr);
    EXPECT(!p->native_running && (p->flags & SESSIONS_PANE_STATUSREADY) != 0 && p->status.code == 3);

    // A pane that isn't native is never held.
    p->native = false;
    sessions_native_hold(core, pane, 9);
    EXPECT(!sessions_core_pane(core, pane)->native_running);
    buf_drop(&world);
    buf_drop(&f.arg);
    sessions_core_drop(core);
    sessions_door_line_free(line);
}

// A pane that starts is native, whether or not a respawn says -N: there is no terminal kind to start
// (ORD-1049); words no app has are refused either way. A relaunch and the world's respawn run the same
// words again, native still.
TEST(a_respawned_pane_is_native_with_or_without_dash_n_and_a_relaunch_keeps_it) {
    struct sessions_core *core = world_core();
    struct fake_starter f = {0};
    buf_init(&f.arg, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = fake_start, .stop = fake_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str app[] = {STR("app")};
    str child[] = {buf_str(&world), STR("--child"), STR("native_ends_at_once")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = app;
    sc.argc = 1;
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

    // PaneRespawn and TabRespawn with -N: native.
    CHECK(pane_respawn(core, pane, app, 1, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app);
    EXPECT(f.starts == 3);
    CHECK(tab_respawn(core, tab, app, 1, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app);
    EXPECT(f.starts == 4);

    // TabRespawn with words no app has (ix.exe's path first, a form nothing gives now): refused; its app
    // was asked to end and none started, and the pane is dead with no terminal.
    CHECK(tab_respawn(core, tab, child, 3, false) == SESSIONS_CMD_ERROR);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && !p->native_running && p->pty == nullptr);
    EXPECT((p->flags & SESSIONS_PANE_EXITED) != 0);
    EXPECT(f.starts == 4 && f.stopped == 4);

    // PaneRespawn makes it native again, and with words no app has is refused the same.
    CHECK(pane_respawn(core, pane, app, 1, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app && p->pty == nullptr);
    EXPECT(f.starts == 5);
    CHECK(pane_respawn(core, pane, child, 3, false) == SESSIONS_CMD_ERROR);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && !p->native_running && p->pty == nullptr);
    EXPECT(f.starts == 5 && f.stopped == 5);

    // PaneRespawn without -N and an app's words: native, as every pane that starts is.
    CHECK(pane_respawn(core, pane, app, 1, false) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    CHECK(p->native && p->native_app && p->pty == nullptr);
    EXPECT(f.starts == 6);

    buf_drop(&world);
    buf_drop(&f.arg);
    sessions_core_drop(core);
    sessions_door_line_free(line);
#ifdef _WIN32
    platform_jobs_finish();
#endif
}

// --- A pane holding its app's run typed (kb ix-names-concepts-not-words) -------------------------

// The fake starter of typed runs: feed's FeedView and tuimail's window are apps' runs here, and the world's shell an
// app; the last run started is kept (from the core's allocator), and any other run is no app's.
struct typed_starter {
    uint32_t starts;
    uint32_t shells;
    uint64_t next;
    uint32_t pane;
    size_t count;
    struct lang_app_run *run;
};

static enum sessions_app_start typed_start_in(struct sessions_core *core, void *ctx,
                                              const struct sessions_app_starting *how, uint64_t *instance,
                                              struct error *err) {
    (void)err;
    struct typed_starter *f = ctx;
    if (how->run == nullptr) {
        if (!str_eq(how->app, STR(SESSIONS_SHELL_ROLE))) {
            return sessions_app_not_one;
        }
        f->shells++;
        *instance = ++f->next;
        return sessions_app_started;
    }
    if (how->run->run_case != lang_app_run_is_feed_view && how->run->run_case != lang_app_run_is_tuimail_window) {
        return sessions_app_not_one;
    }
    f->starts++;
    f->pane = how->pane;
    f->count = how->count;
    lang_free(core->a, &lang_app_run_desc, f->run);
    f->run = lang_copy(core->a, &lang_app_run_desc, how->run);
    *instance = ++f->next;
    return sessions_app_started;
}

static void typed_stop(struct sessions_core *core, void *ctx, uint64_t instance) {
    (void)core;
    (void)ctx;
    (void)instance;
}

// The window line of the snapshot whose session is session, its fields into out: false for none.
static bool typed_window_line(const struct sessions_set_snap *snap, str session, const struct platform_buf_list **out) {
    for (size_t i = 0; i < snap->nwindows; i++) {
        if (str_eq(buf_str(&snap->windows[i].items[4]), session)) {
            *out = &snap->windows[i];
            return true;
        }
    }
    return false;
}

static bool typed_taken_none(const void *arg, str name) {
    (void)arg;
    (void)name;
    return false;
}

// A pane started with a run holds it and no words: its app is the one taking the run's case, handed it, and the pane
// is named by the case. A relaunch starts the same run, a respawn with a run replaces it and one with words drops it,
// a run no app takes is refused naming it. The move's record carries it to the new build's pane, and the session
// set saves it as its start command, from which a restore in another world starts the same run again.
TEST(a_panes_typed_run_is_its_app_through_relaunch_move_and_set) {
    struct sessions_core *core = world_core();
    struct allocator *a = core->a;
    struct typed_starter f = {0};
    core->registry->app_starter =
        (struct sessions_app_starter){.start_in = typed_start_in, .stop = typed_stop, .ctx = &f};
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "system", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), SESSIONS_REMAIN_ON_EXIT_RELAUNCH);
    struct lang_feed_view alerts = {.feed = lang_feed_shown_alerts};
    struct lang_app_run alerts_run = {0};
    lang_app_run_set_feed_view(&alerts_run, &alerts);
    struct lang_tuimail_window mail = {};
    struct lang_app_run mail_run = {0};
    lang_app_run_set_tuimail_window(&mail_run, &mail);
    struct lang_spotify_player_window spotify = {};
    struct lang_app_run spotify_run = {0};
    lang_app_run_set_spotify_player_window(&spotify_run, &spotify);

    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.run = &alerts_run;
    sc.flags = SESSIONS_SPAWN_NATIVE;
    uint32_t wl = 0;
    struct error err;
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, 0);
    uint32_t pane = e->id;
    struct sessions_pane *p = e->pane;
    CHECK(f.starts == 1 && f.pane == pane && f.count == 0);
    CHECK(p->run != nullptr && p->nwords == 0 && p->native_app);
    EXPECT(lang_equal(&lang_app_run_desc, p->run, &alerts_run));
    EXPECT(lang_equal(&lang_app_run_desc, f.run, &alerts_run));
    struct buf named;
    buf_init(&named, a);
    sessions_pane_program(p, &named);
    EXPECT_STR_EQ(buf_str(&named), STR("FeedView"));

    // Its app ended: the relaunch starts the same run.
    app_ends(core, line, pane, 1, 0);
    CHECK(sessions_spawn_relaunch(core, nullptr, s, wl, pane, &err) == status_ok);
    p = sessions_core_pane(core, pane);
    CHECK(f.starts == 2 && p->native_app && p->nwords == 0);
    EXPECT(lang_equal(&lang_app_run_desc, f.run, &alerts_run));

    // A respawn with another run holds that one; with words, the words; with a run no app takes, refused by its name.
    CHECK(sessions_pane_respawn_run(core, pane, &mail_run, &err) == status_ok);
    p = sessions_core_pane(core, pane);
    CHECK(f.starts == 3 && p->run != nullptr && lang_equal(&lang_app_run_desc, p->run, &mail_run));
    str shell[] = {STR(SESSIONS_SHELL_ROLE)};
    CHECK(pane_respawn(core, pane, shell, 1, true) == SESSIONS_CMD_NORMAL);
    p = sessions_core_pane(core, pane);
    EXPECT(p->run == nullptr && p->nwords == 1 && f.shells == 1);
    EXPECT(sessions_pane_respawn_run(core, pane, &spotify_run, &err) == status_failed);
    EXPECT(str_find(error_text(&err), STR("SpotifyPlayerWindow")) != error_text(&err).len);
    CHECK(sessions_pane_respawn_run(core, pane, &mail_run, &err) == status_ok);
    p = sessions_core_pane(core, pane);
    CHECK(f.starts == 4 && p->run != nullptr && p->nwords == 0);

    // The move: the new build's pane holds the run its record carried.
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_native(&w, p);
    sessions_pane_set_run(p, nullptr);
    struct vt_wire_reader r = vt_wire_reader_init(buf_str(&w));
    CHECK(sessions_upgrade_restore_native(core, &r, pane));
    CHECK_EQ(vt_wire_left(&r), 0);
    p = sessions_core_pane(core, pane);
    CHECK(p->run != nullptr && lang_equal(&lang_app_run_desc, p->run, &mail_run));

    // The session set: its start command is the run's, and a restore in another world starts that run again.
    struct buf text;
    buf_init(&text, a);
    sessions_set_snapshot(core, &text);
    struct sessions_set_snap snap;
    sessions_set_snap_init(&snap, a);
    CHECK(sessions_set_parse_snap(buf_str(&text), &snap));
    const struct platform_buf_list *window = nullptr;
    CHECK(typed_window_line(&snap, STR("system"), &window));
    str start = buf_str(&window->items[SESSIONS_SET_WINDOW_PANES + 3]);
    struct lang_app_run *saved = sessions_set_pane_run(a, start);
    CHECK(saved != nullptr);
    EXPECT(lang_equal(&lang_app_run_desc, saved, &mail_run));
    lang_free(a, &lang_app_run_desc, saved);

    struct sessions_core *other = world_core();
    struct typed_starter g = {0};
    other->registry->app_starter =
        (struct sessions_app_starter){.start_in = typed_start_in, .stop = typed_stop, .ctx = &g};
    struct sessions_set_plan plan;
    sessions_set_plan_make(other->a, &snap, 1, typed_taken_none, nullptr, nullptr, STR("restoring-1"), nullptr, 0,
                           &plan);
    for (size_t i = 0; i < plan.steps.len; i++) {
        for (size_t k = 0; k < plan.steps.items[i].dos.len; k++) {
            EXPECT(sessions_set_do_run(other, &plan.steps.items[i].dos.items[k], nullptr, &err) == status_ok);
        }
    }
    sessions_set_plan_drop(other->a, &plan);
    EXPECT(g.starts == 1);
    CHECK(g.run != nullptr && lang_equal(&lang_app_run_desc, g.run, &mail_run));
    const struct sessions_pane *restored = sessions_core_pane(other, g.pane);
    CHECK(restored != nullptr && restored->run != nullptr && restored->nwords == 0);
    EXPECT(lang_equal(&lang_app_run_desc, restored->run, &mail_run));
    lang_free(other->a, &lang_app_run_desc, g.run);
    sessions_core_drop(other);

    sessions_set_snap_drop(&snap);
    buf_drop(&text);
    buf_drop(&w);
    buf_drop(&named);
    lang_free(a, &lang_app_run_desc, f.run);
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
    core->registry->app_starter = (struct sessions_app_starter){.start_in = fake_start, .stop = fake_stop, .ctx = &f};
    core->registry->caller_pane = own_app_caller;
    struct sessions_door_line *line = sessions_door_line(core, core->a);
    uint32_t s = world_session(core, 0, "s", 0);
    sessions_options_set_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB},
                                STR("remain-on-exit"), 1);
    struct buf world;
    buf_init(&world, core->a);
    platform_world_file(&world);
    str shell[] = {STR("app")};
    str app[] = {STR("app"), STR("--flag")};
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.argv = shell;
    sc.argc = 1;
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
    CHECK(pane_respawn_from(core, pane, app, 2, true, &own_app_client) == SESSIONS_CMD_NORMAL);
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
    CHECK(pane_respawn_from(core, pane, app, 2, true, &other) == SESSIONS_CMD_NORMAL);
    EXPECT(f.stopped == 2 && f.starts == 3);

    // The world's file without -N: refused, since it never runs on a terminal (ORD-1049); the
    // respawn fails as one that can't start, and the app that asked was still let go.
    str child[] = {buf_str(&world), STR("--child"), STR("native_ends_at_once")};
    CHECK(pane_respawn_from(core, pane, child, 3, false, &own_app_client) == SESSIONS_CMD_ERROR);
    p = sessions_core_pane(core, pane);
    CHECK(p != nullptr && !p->native_running && p->pty == nullptr);
    EXPECT((p->flags & SESSIONS_PANE_EXITED) != 0 && p->status.kind == platform_exit_code && p->status.code == 1);
    EXPECT(f.stopped == 2 && f.starts == 3);
    app_ends(core, line, pane, 3, 0);

    // Back to an app, then one that can't start: the respawn fails, saying why in the pane as a
    // failed respawn does, and the app that asked was still let go.
    CHECK(pane_respawn_from(core, pane, shell, 1, true, nullptr) == SESSIONS_CMD_NORMAL);
    CHECK(f.starts == 4 && sessions_core_pane(core, pane)->native_instance == 4);
    str broken[] = {STR("broken")};
    CHECK(pane_respawn_from(core, pane, broken, 1, true, &own_app_client) == SESSIONS_CMD_ERROR);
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

// Holds each look at its folder back until it is let go, as the kernel does one at a NAS that is off.
#define NAS_FOLDER "/ix-test-nas/files"
static struct {
    struct platform_mutex lock;
    struct platform_cond changed;
    unsigned asked;
    bool answers;
} nas = {.lock = PLATFORM_MUTEX_INIT};

static void nas_look(str path) {
    if (!str_eq(path, STR(NAS_FOLDER))) {
        return;
    }
    platform_mutex_lock(&nas.lock);
    nas.asked++;
    platform_cond_broadcast(&nas.changed);
    while (!nas.answers) {
        platform_cond_wait(&nas.changed, &nas.lock);
    }
    platform_mutex_unlock(&nas.lock);
}

// A tab that starts in a folder of a NAS that is off, or of home's while the laptop isn't there: the loop doesn't wait for the
// folder (it stood still for minutes, and all of ix with it), and the tab is in it once it answers.
TEST(a_tab_in_a_folder_that_does_not_answer_holds_nothing_up) {
    struct sessions_core *core = world_core();
    struct shell_starter f;
    shell_starter_init(&f, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = shell_start_in, .ctx = &f};
    uint32_t s = world_session(core, 0, "s", 0);
    const str folder = STR(NAS_FOLDER);
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.cwd = &folder;
    uint32_t wl = 0;
    struct error err;
    platform_cond_init(&nas.changed);
    sessions_spawn_before_look_for_tests(nas_look);
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok);
    CHECK_STR_EQ(buf_str(&f.cwd), folder);
    CHECK(sessions_spawn_window(core, &sc, &wl, &err) == status_ok); // no second look while the first is out
    CHECK_STR_EQ(buf_str(&f.cwd), folder);
    platform_mutex_lock(&nas.lock);
    while (nas.asked == 0) { // the looking thread may not have begun yet
        platform_cond_wait(&nas.changed, &nas.lock);
    }
    const unsigned asked = nas.asked;
    nas.answers = true;
    platform_cond_broadcast(&nas.changed);
    platform_mutex_unlock(&nas.lock);
    CHECK(f.starts == 2);
    CHECK(asked == 1);
    while (sessions_spawn_is_folder(folder, true)) {
        // the first look isn't over yet: there is no such folder
    }
    sessions_spawn_before_look_for_tests(nullptr);
    shell_starter_drop(&f);
    sessions_core_drop(core);
}

// A client goes to a session by a call, not by a `session new` or `session attach` built as a command
// (what a window's attach and a command client with no request did): to the one named; with create,
// to the one named made first when there is none, its first pane the world's shell.
TEST(a_client_attaches_to_a_session_by_a_call) {
    struct sessions_core *core = world_core();
    struct shell_starter f;
    shell_starter_init(&f, core->a);
    core->registry->app_starter = (struct sessions_app_starter){.start_in = shell_start_in, .ctx = &f};
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    uint32_t t = world_session(core, 1, "t", 0);
    world_tab(core, t, 0, 1, "w2", 1, 1);
    core->next.pane = 2;
    core->next.tab = 2;
    core->next.session = 2;
    uint32_t client = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, client);
    c->has_session = true;
    c->session = s;
    c->tty->sx = 80;
    c->tty->sy = 24;

    struct error err;
    struct sessions_session_attach_how to_t = {.name = STR("t")};
    CHECK(sessions_session_attach_client(core, client, &to_t, &err) == status_ok);
    c = sessions_core_client(core, client);
    CHECK(c != nullptr && c->has_session && c->session == t);

    struct sessions_session_attach_how missing = {.name = STR("nope")};
    CHECK(sessions_session_attach_client(core, client, &missing, &err) != status_ok);

    struct sessions_session_attach_how made = {.name = STR("fresh"), .create = true};
    CHECK(sessions_session_attach_client(core, client, &made, &err) == status_ok);
    uint32_t fresh = 0;
    CHECK(sessions_session_find(core, STR("fresh"), &fresh));
    c = sessions_core_client(core, client);
    CHECK(c != nullptr && c->has_session && c->session == fresh);
    CHECK(f.starts == 1);
    CHECK_STR_EQ(buf_str(&f.app), STR(SESSIONS_SHELL_ROLE));

    // With create and a session of that name there, it is gone to, not made again.
    struct sessions_session_attach_how again = {.name = STR("t"), .create = true};
    CHECK(sessions_session_attach_client(core, client, &again, &err) == status_ok);
    c = sessions_core_client(core, client);
    CHECK(c != nullptr && c->session == t);
    CHECK(f.starts == 1);

    shell_starter_drop(&f);
    sessions_core_drop(core);
}
