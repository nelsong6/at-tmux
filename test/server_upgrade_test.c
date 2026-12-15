// server-upgrade.c's records that don't need a running server or another process (upgrade/tests.rs):
// each written and read back, byte for byte where the C's layout is fixed, and a client recorded and
// made again over a real connection in this process.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/environment.h"
#include "vt/screen.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/parse.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"

#include <platform/ipc.h>
#include <platform/reactor.h>

#include <stdio.h>

static struct vt_wire_reader reader_of(const struct buf *b) {
    return vt_wire_reader_init(buf_str(b));
}

TEST(environments_round_trip_and_clear) {
    struct allocator *a = alloc_heap();
    struct sessions_environment *env = sessions_environment_new(a);
    sessions_environment_set(env, STR("A"), 0, STR("1"));
    sessions_environment_set(env, STR("B"), 1, STR("two words"));
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_environ(&w, env);
    struct sessions_environment *back = sessions_environment_new(a);
    sessions_environment_set(back, STR("C"), 0, STR("gone"));
    // A name with no value clears it.
    struct buf o;
    buf_init(&o, a);
    vt_wire_put_u32(&o, 1);
    str c = STR("C");
    vt_wire_put_str(&o, &c);
    vt_wire_put_str(&o, nullptr);
    vt_wire_put_u32(&o, 0);
    struct buf w2;
    buf_init(&w2, a);
    vt_wire_put_obj(&w2, &o);
    struct error err;
    struct vt_wire_reader r = reader_of(&w2);
    CHECK(sessions_upgrade_restore_environ(&r, back, &err) == status_ok);
    const struct sessions_environment_entry *e = sessions_environment_find(back, STR("C"));
    CHECK(e == nullptr || !e->has_value);
    r = reader_of(&w);
    CHECK(sessions_upgrade_restore_environ(&r, back, &err) == status_ok);
    e = sessions_environment_find(back, STR("A"));
    CHECK(e != nullptr && e->has_value);
    if (e != nullptr) {
        CHECK_STR_EQ(buf_str(&e->value), STR("1"));
    }
    e = sessions_environment_find(back, STR("B"));
    CHECK(e != nullptr && e->has_value);
    if (e != nullptr) {
        CHECK_STR_EQ(buf_str(&e->value), STR("two words"));
        CHECK_EQ(e->flags, 1);
    }
    buf_drop(&w2);
    buf_drop(&o);
    buf_drop(&w);
    sessions_environment_free(a, back);
    sessions_environment_free(a, env);
}

TEST(tab_stops_as_bit_alloc_bits) {
    bool tabs[20] = {0};
    tabs[0] = true;
    tabs[8] = true;
    tabs[19] = true;
    struct buf bits;
    buf_init(&bits, alloc_heap());
    sessions_upgrade_tabs_bits(tabs, 20, 20, &bits);
    CHECK_STR_EQ(buf_str(&bits), ((str){"\x01\x01\x08", 3}));
    bool back[20];
    sessions_upgrade_tabs_from_bits(buf_str(&bits), 20, back);
    for (size_t i = 0; i < 20; i++) {
        CHECK_EQ(back[i], tabs[i]);
    }
    // A shorter record leaves the rest off; a longer one is cut to the screen.
    bool ten[10];
    sessions_upgrade_tabs_from_bits((str){"\xff", 1}, 10, ten);
    for (size_t i = 0; i < 10; i++) {
        CHECK_EQ(ten[i], i < 8);
    }
    buf_drop(&bits);
}

TEST(wait_statuses_as_the_c) {
    CHECK_EQ(sessions_upgrade_status_raw((struct platform_exit_status){platform_exit_code, 75}), 75u << 8);
    CHECK_EQ(sessions_upgrade_status_raw((struct platform_exit_status){platform_exit_signal, 9}), 9);
    struct platform_exit_status s = sessions_upgrade_status_from_raw(75u << 8);
    CHECK(s.kind == platform_exit_code && s.code == 75);
    s = sessions_upgrade_status_from_raw(15);
    CHECK(s.kind == platform_exit_signal && s.code == 15);
    s = sessions_upgrade_status_from_raw(0);
    CHECK(s.kind == platform_exit_code && s.code == 0);
}

TEST(palettes_round_trip) {
    struct allocator *a = alloc_heap();
    struct vt_colour_palette p;
    vt_colour_palette_init(&p, a);
    p.fg = 3;
    p.bg = -1;
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_palette(&w, &p);
    struct vt_colour_palette q;
    vt_colour_palette_init(&q, a);
    struct error err;
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_upgrade_restore_palette(&r, &q, &err) == status_ok);
    CHECK_EQ(q.fg, 3);
    CHECK_EQ(q.bg, -1);
    CHECK(q.palette == nullptr);

    if (p.palette == nullptr) {
        p.palette = ALLOC_ZEROED(a, int32_t, 256);
    }
    p.palette[255] = 0x01000000 | 0x123456;
    buf_clear(&w);
    sessions_upgrade_save_palette(&w, &p);
    CHECK_EQ(w.len, 4 + 4 + 4 + 1024);
    r = reader_of(&w);
    CHECK(sessions_upgrade_restore_palette(&r, &q, &err) == status_ok);
    CHECK(q.palette != nullptr);
    if (q.palette != nullptr) {
        CHECK_EQ(q.palette[255], 0x01000000 | 0x123456);
    }
    buf_drop(&w);
    vt_colour_palette_drop(&q);
    vt_colour_palette_drop(&p);
}

// upgrade/tests.rs's record().
static void record(struct sessions_client_record *rec) {
    sessions_client_record_init(rec, alloc_heap());
    buf_put(&rec->peer, (str){"\x01\x02\x03", 3});
    rec->peer_fd = 7;
    rec->has_tty = true;
    buf_put(&rec->tty, (str){"\x04", 1});
    rec->has_tty_fd = true;
    rec->tty_fd = 8;
    rec->flags = SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_CELLS;
    rec->pid = 4242;
    rec->has_term_name = true;
    buf_put(&rec->term_name, STR("xterm-256color"));
    rec->term_features = 0x55;
    platform_buf_list_push(&rec->term_caps, STR("Tc"));
    platform_buf_list_push(&rec->term_caps, STR(""));
    rec->has_ttyname = true;
    buf_put(&rec->ttyname, STR("CON"));
    rec->has_cwd = true;
    buf_put(&rec->cwd, STR("C:/x"));
    sessions_environment_set(rec->environment, STR("TERM"), 0, STR("x"));
    sessions_environment_clear(rec->environment, STR("GONE"));
    rec->has_created = true;
    rec->created = 9LL * 1000000000;
    rec->sx = 120;
    rec->sy = 40;
    rec->xpixel = 10;
    rec->ypixel = 20;
    rec->theme = 2;
    rec->session = 3;
    rec->last_session = UINT32_MAX;
    rec->fg = -1;
    rec->bg = 0x101010;
    rec->id = 12;
}

TEST(client_records_round_trip) {
    struct sessions_client_record rec;
    record(&rec);
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_client_record_write(&rec, &w);
    struct sessions_client_record back;
    sessions_client_record_init(&back, alloc_heap());
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_client_record_read(&r, &back));
    CHECK_EQ(vt_wire_left(&r), 0);
    // Only one platform's connection fields are written.
#ifdef _WIN32
    CHECK_STR_EQ(buf_str(&back.peer), buf_str(&rec.peer));
    CHECK(back.has_tty);
    CHECK_STR_EQ(buf_str(&back.tty), buf_str(&rec.tty));
    CHECK_EQ(back.peer_fd, 0);
    CHECK(!back.has_tty_fd && !back.has_out_fd);
#else
    CHECK_EQ(back.peer_fd, 7);
    CHECK(back.has_tty_fd && back.tty_fd == 8 && !back.has_out_fd);
    CHECK_EQ(back.peer.len, 0);
    CHECK(!back.has_tty);
#endif
    CHECK_EQ(back.flags, rec.flags);
    CHECK_EQ(back.pid, 4242);
    CHECK(back.has_term_name);
    CHECK_STR_EQ(buf_str(&back.term_name), STR("xterm-256color"));
    CHECK_EQ(back.term_features, 0x55);
    CHECK(!back.has_term_type);
    CHECK_EQ(back.term_caps.len, 2);
    if (back.term_caps.len == 2) {
        CHECK_STR_EQ(buf_str(&back.term_caps.items[0]), STR("Tc"));
        CHECK_STR_EQ(buf_str(&back.term_caps.items[1]), STR(""));
    }
    CHECK_STR_EQ(buf_str(&back.ttyname), STR("CON"));
    CHECK_STR_EQ(buf_str(&back.cwd), STR("C:/x"));
    const struct sessions_environment_entry *e = sessions_environment_find(back.environment, STR("TERM"));
    CHECK(e != nullptr && e->has_value && str_eq(buf_str(&e->value), STR("x")));
    e = sessions_environment_find(back.environment, STR("GONE"));
    CHECK(e != nullptr && !e->has_value);
    CHECK(back.has_created && back.created == 9LL * 1000000000);
    CHECK(!back.has_activity);
    CHECK(back.sx == 120 && back.sy == 40 && back.xpixel == 10 && back.ypixel == 20);
    CHECK_EQ(back.theme, 2);
    CHECK_EQ(back.session, 3);
    CHECK_EQ(back.last_session, UINT32_MAX);
    CHECK_EQ(back.pause_age, 0);
    CHECK_EQ(back.fg, -1);
    CHECK_EQ(back.bg, 0x101010);
    CHECK_EQ(back.id, 12);
    sessions_client_record_drop(&back);
    sessions_client_record_drop(&rec);
    buf_drop(&w);
}

TEST(a_control_clients_record_is_refused) {
    struct sessions_client_record rec;
    record(&rec);
    rec.has_control = true;
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_client_record_write(&rec, &w);
    struct sessions_client_record back;
    sessions_client_record_init(&back, alloc_heap());
    struct vt_wire_reader r = reader_of(&w);
    CHECK(!sessions_client_record_read(&r, &back));
    sessions_client_record_drop(&back);
    sessions_client_record_drop(&rec);
    buf_drop(&w);
}

TEST(an_old_side_panel_is_read_past) {
    struct buf w;
    buf_init(&w, alloc_heap());
    vt_wire_put_u32(&w, 1);
    for (uint32_t v = 1; v <= 5; v++) {
        vt_wire_put_u32(&w, v);
    }
    str gen = STR("gen");
    str item = STR("item");
    str enter = STR("Enter");
    str cmd = STR("cmd");
    str name = STR("name");
    vt_wire_put_str(&w, &gen);
    vt_wire_put_str(&w, nullptr);
    vt_wire_put_u32(&w, 2);
    for (size_t i = 0; i < 2; i++) {
        bool has_key = i == 0;
        vt_wire_put_str(&w, &item);
        vt_wire_put_u32(&w, has_key ? 1u : 0u);
        if (has_key) {
            vt_wire_put_str(&w, &enter);
            vt_wire_put_u64(&w, 0);
        }
        vt_wire_put_str(&w, &cmd);
        vt_wire_put_str(&w, &name);
    }
    vt_wire_put_u32(&w, 0xabcd);
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_upgrade_skip_panel(&r));
    CHECK_EQ(vt_wire_get_u32(&r), 0xabcd);
    // None written: nothing read.
    r = vt_wire_reader_init(STR(""));
    CHECK(sessions_upgrade_skip_panel(&r));
    buf_drop(&w);
}

// client_busy's answer for base changed by one setting, into why (cleared first).
static bool busy_with(struct sessions_upgrade_client_facts f, struct buf *why) {
    buf_clear(why);
    return sessions_upgrade_client_busy(&f, why);
}

TEST(busy_clients_in_the_cs_order) {
    struct sessions_upgrade_client_facts base = {.name = STR("c1"), .attached = true, .key_table = STR("root")};
    struct buf why;
    buf_init(&why, alloc_heap());
    CHECK(!busy_with(base, &why));
    struct sessions_upgrade_client_facts f = base;
    f.closing = true;
    CHECK(busy_with(f, &why));
    CHECK_STR_EQ(buf_str(&why), STR("client c1 is closing"));
    f = base;
    f.tool = true;
    CHECK(!busy_with(f, &why));
    f = base;
    f.attached = false;
    CHECK(busy_with(f, &why));
    CHECK_STR_EQ(buf_str(&why), STR("a tmux command is running"));
    f.waits_on_channel = true;
    CHECK(!busy_with(f, &why));
    // A connection that has sent nothing (an app's World typed outside the world) holds nothing back:
    // requests' part ends it (ORD-997).
    f = base;
    f.attached = false;
    f.silent = true;
    CHECK(!busy_with(f, &why));
    f = base;
    f.overlay = "popup";
    CHECK(busy_with(f, &why));
    CHECK_STR_EQ(buf_str(&why), STR("client c1 has a popup open"));
    f = base;
    f.key_table = STR("copy-mode");
    CHECK(busy_with(f, &why));
    CHECK_STR_EQ(buf_str(&why), STR("client c1 is in key table copy-mode"));
    // The first reason wins.
    f = base;
    f.prompt = true;
    f.sending_keys = true;
    CHECK(busy_with(f, &why));
    CHECK_STR_EQ(buf_str(&why), STR("client c1 has a prompt open"));
    buf_drop(&why);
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

TEST(layouts_round_trip_and_refuse_a_stranger) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 1, "s", 0);
    uint32_t t = world_tab(core, s, 0, 5, "t", 10, 2);
    struct sessions_tab *tab = sessions_core_tab(core, t);
    // A tab split left and right into its two panes.
    sessions_cell_id root = sessions_layout_create(&tab->layout, SESSIONS_NO_CELL);
    sessions_layout_set_size(core, t, root, 81, 24, 0, 0);
    sessions_layout_make_node(core, t, root, SESSIONS_LAYOUT_LEFTRIGHT);
    uint32_t panes[2] = {10, 11};
    uint32_t xs[2] = {0, 41};
    for (size_t i = 0; i < 2; i++) {
        sessions_cell_id lc = sessions_layout_create(&tab->layout, root);
        sessions_layout_set_size(core, t, lc, 40, 24, xs[i], 0);
        sessions_layout_make_leaf(core, t, lc, panes[i]);
        sessions_layout_append(&tab->layout, root, lc);
    }
    struct buf w;
    buf_init(&w, core->a);
    sessions_upgrade_save_layout(&w, &tab->layout, root);
    // C's layout: type, sx, sy, xoff, yoff, pane or UINT32_MAX, children.
    static const char want[28] = {0, 0, 0, 0, 81, 0, 0, 0, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                  (char)255, (char)255, (char)255, (char)255, 2, 0, 0, 0};
    CHECK(w.len >= 28);
    CHECK_STR_EQ(str_slice(buf_str(&w), 0, 28), ((str){want, 28}));

    // Into a fresh arena, the panes holding no cell.
    sessions_layout_drop(&tab->layout);
    sessions_layout_init(&tab->layout, core->a);
    for (size_t i = 0; i < 2; i++) {
        sessions_core_pane(core, panes[i])->layout_cell = SESSIONS_NO_CELL;
    }
    struct error err;
    struct vt_wire_reader r = reader_of(&w);
    sessions_cell_id back = SESSIONS_NO_CELL;
    CHECK(sessions_upgrade_restore_layout(core, &r, t, SESSIONS_NO_CELL, 0, &back, &err) == status_ok);
    const struct sessions_layout_cell *b = sessions_layout_get(&tab->layout, back);
    CHECK(b->kind == SESSIONS_LAYOUT_LEFTRIGHT);
    CHECK_EQ(b->ncells, 2);
    if (b->ncells == 2) {
        const struct sessions_layout_cell *k0 = sessions_layout_get(&tab->layout, b->cells[0]);
        const struct sessions_layout_cell *k1 = sessions_layout_get(&tab->layout, b->cells[1]);
        CHECK(k0->has_pane && k0->pane == 10);
        CHECK(k1->has_pane && k1->pane == 11);
        CHECK_EQ(k1->xoff, 41);
    }

    // A pane read twice, or one of another tab, fails the reader.
    buf_clear(&w);
    uint32_t stranger[7] = {2, 10, 10, 0, 0, 99, 0};
    for (size_t i = 0; i < 7; i++) {
        vt_wire_put_u32(&w, stranger[i]);
    }
    r = reader_of(&w);
    CHECK(sessions_upgrade_restore_layout(core, &r, t, SESSIONS_NO_CELL, 0, &back, &err) != status_ok);
    CHECK(r.error);
    buf_drop(&w);
    sessions_core_drop(core);
}

// tab select of the current session's tab idx, as a binding's action.
static struct sessions_action select_tab(uint32_t idx) {
    struct buf text;
    buf_init(&text, alloc_heap());
    buf_format(&text, "tab select -t :%u", idx);
    struct lang_request **requests = nullptr;
    size_t count = 0;
    struct error err;
    if (sessions_parse_config_to_requests(alloc_heap(), buf_str(&text), &requests, &count, &err) != status_ok ||
        count != 1) {
        fault("select_tab: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
    struct sessions_action a = sessions_action_request(requests[0]);
    ALLOC_DROP(alloc_heap(), requests, count);
    buf_drop(&text);
    return a;
}

static platform_key_code key_named(const char *name) {
    platform_key_code k = 0;
    if (!sessions_key_from_name(str_from(name), &k)) {
        fault("no key %s", name);
    }
    return k;
}

// Binds key in root, its binding kept as the table's default too.
static void bind_default(struct sessions_core *core, platform_key_code key, uint32_t idx) {
    str note = STR("one");
    struct sessions_action a = select_tab(idx);
    sessions_key_bindings_add(core, STR("root"), key, &note, false, &a);
    struct sessions_key_table *t = sessions_key_bindings_table(core, STR("root"), false);
    const struct sessions_binding *b = sessions_key_bindings_get(core, STR("root"), key);
    bool added = false;
    struct sessions_binding *d = vt_map_put(&t->defaults, &key, &added);
    if (!added) {
        sessions_action_drop(core->a, &d->action);
        buf_drop(&d->note);
    }
    d->key = key;
    sessions_action_clone(core->a, &d->action, &b->action);
    d->has_note = b->has_note;
    buf_init(&d->note, core->a);
    buf_put(&d->note, buf_str(&b->note));
    d->repeat = b->repeat;
}

static void action_text(const struct sessions_action *a, struct buf *out) {
    buf_clear(out);
    sessions_upgrade_action_text(alloc_heap(), a, out);
}

TEST(bindings_carry_and_defaults_stay_defaults) {
    struct sessions_core *core = world_core();
    platform_key_code k1 = key_named("F1");
    platform_key_code k2 = key_named("F2");
    platform_key_code k3 = key_named("F3");
    // F1's default, then a person's F2.
    bind_default(core, k1, 1);
    struct sessions_action two = select_tab(2);
    sessions_key_bindings_add(core, STR("root"), k2, nullptr, true, &two);
    struct buf w;
    buf_init(&w, core->a);
    sessions_upgrade_save_keys(core, &w);

    struct sessions_core *next = world_core();
    // This build's F1 default is the same; it has an F3 default the old one didn't.
    bind_default(next, k1, 1);
    bind_default(next, k3, 3);
    struct error err;
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_upgrade_restore_keys(next, &r, &err) == status_ok);
    struct buf got;
    struct buf want;
    buf_init(&got, core->a);
    buf_init(&want, core->a);
    const struct sessions_binding *b1 = sessions_key_bindings_get(next, STR("root"), k1);
    CHECK(b1 != nullptr);
    struct sessions_action one = select_tab(1);
    struct sessions_action two_again = select_tab(2);
    if (b1 != nullptr) {
        action_text(&b1->action, &got);
        action_text(&one, &want);
        CHECK_STR_EQ(buf_str(&got), buf_str(&want));
    }
    const struct sessions_binding *b2 = sessions_key_bindings_get(next, STR("root"), k2);
    CHECK(b2 != nullptr);
    if (b2 != nullptr) {
        CHECK(b2->repeat);
        action_text(&b2->action, &got);
        action_text(&two_again, &want);
        CHECK_STR_EQ(buf_str(&got), buf_str(&want));
    }
    // A default new in this build is added.
    CHECK(sessions_key_bindings_get(next, STR("root"), k3) != nullptr);
    sessions_action_drop(core->a, &one);
    sessions_action_drop(core->a, &two_again);
    buf_drop(&got);
    buf_drop(&want);
    buf_drop(&w);
    sessions_core_drop(next);
    sessions_core_drop(core);
}

#ifdef _WIN32
// The connection tests run where the move hands a connection on as a copy in the new build's
// process (Windows). On Unix the new build inherits the very descriptor, which one process can't
// stage without the old client's closing it under the new.

#define TEST_DEADLINE ((platform_source_id)0x7e57u)

// The next input, or false once the deadline (10 s) passes; the caller frees it.
static bool next_input(struct sessions_core *core, struct platform_input *in) {
    *in = platform_reactor_next(core->reactor);
    if (in->kind == platform_input_timer) {
        platform_input_free(in);
        return false;
    }
    return true;
}

// A client accepted on a real connection; far is the connection's far end.
static bool connected_client(struct sessions_core *core, const char *name, struct platform_listener **listener,
                             struct platform_stream *far, uint32_t *client) {
    struct buf label;
    buf_init(&label, core->a);
    buf_format(&label, "ix-s10-%s-%u", name, platform_process_id());
    struct error err;
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    enum status st = platform_listener_listen(buf_str(&label), q, listener, &err);
    platform_queue_unref(q);
    enum platform_connect_failure why;
    bool ok = st == status_ok && platform_ipc_connect(buf_str(&label), far, &why, &err) == status_ok;
    buf_drop(&label);
    if (!ok) {
        return false;
    }
    platform_reactor_timer(core->reactor, TEST_DEADLINE, 10000);
    struct platform_input in;
    while (next_input(core, &in)) {
        if (in.kind == platform_input_connected) {
            sessions_server_accept(core, platform_input_take_connection(&in));
            platform_listener_connection_handled(*listener);
            platform_reactor_cancel_timer(core->reactor, TEST_DEADLINE);
            const struct sessions_core_client_entry *e = vt_map_at(&core->clients, 0);
            *client = e->id;
            return true;
        }
        platform_input_free(&in);
    }
    return false;
}

// The old build's client gone (the record's connection is a copy of its own).
static void client_gone(struct sessions_core *core, uint32_t client) {
    struct sessions_core_client_entry e;
    if (vt_map_remove(&core->clients, &client, &e)) {
        sessions_client_free(core, e.client);
    }
}

// The platform's part reads the pipes' record a version 1 build wrote, which holds a second pipe
// between the nonces and the socket: the second is closed, and what follows it is read in its place.
TEST(a_version_1_pipes_record_is_read_and_its_second_pipe_closed) {
    struct sessions_core *core = world_core();
    sessions_upgrade_register(core);
    struct sessions_upgrade_state *st = &core->restore->upgrade;
    struct error err;
    for (uint32_t version = 1; version <= 2; version++) {
        struct buf path;
        struct buf leaf;
        buf_init(&path, core->a);
        buf_init(&leaf, core->a);
        platform_temp_dir(&leaf);
        struct buf name;
        buf_init(&name, core->a);
        buf_format(&name, "ix-upgrade-second-%u", platform_process_id());
        platform_path_join(&path, buf_str(&leaf), buf_str(&name));
        struct platform_file second;
        CHECK(platform_file_open(buf_str(&path), platform_open_create, &second, &err) == status_ok);
        struct buf w;
        buf_init(&w, core->a);
        vt_wire_put_u64(&w, 77);
        vt_wire_put_u32(&w, 4242);
        str nonces = STR("nonce");
        vt_wire_put_str(&w, &nonces);
        if (version == 1) {
            vt_wire_put_u64(&w, (uint64_t)second.handle);
        }
        vt_wire_put_data(&w, STR("socket"));
        vt_wire_put_u32(&w, 0);
        struct vt_wire_reader r = vt_wire_reader_init(buf_str(&w));
        CHECK(st->platform_part.restore(core, st->platform_part.self, &r, version, &err) == status_ok);
        CHECK(st->pipes.pipe == 77 && st->pipes.port == 4242);
        CHECK(str_eq(buf_str(&st->pipes.nonces), STR("nonce")) && str_eq(buf_str(&st->pipes.listen), STR("socket")));
        // Closed for version 1, untouched for version 2.
        CHECK((platform_file_write_all(second, STR("x"), &err) == status_ok) == (version == 2));
        if (version == 2) {
            platform_file_close(&second);
        }
        CHECK(platform_file_remove(buf_str(&path), &err) == status_ok);
        buf_drop(&w);
        buf_drop(&name);
        buf_drop(&leaf);
        buf_drop(&path);
    }
    sessions_core_drop(core);
}

// The sessions part reads a version 1 build's panes, but not a console that was a program of its own
// (Windows): it says so, and the old build carries on. That pane's record has another layout, so
// it must never be read as this one's.
TEST(a_version_1_console_is_refused_and_its_other_panes_read) {
    for (uint32_t console = 0; console <= 1; console++) {
        struct sessions_core *old = world_core();
        sessions_upgrade_register(old);
        uint32_t s = world_session(old, 1, "s", 0);
        uint32_t t = world_tab(old, s, 0, 5, "t", 10, 1);
        struct sessions_tab *tab = sessions_core_tab(old, t);
        sessions_cell_id leaf = sessions_layout_create(&tab->layout, SESSIONS_NO_CELL);
        sessions_layout_set_size(old, t, leaf, 40, 24, 0, 0);
        sessions_layout_make_leaf(old, t, leaf, 10);
        tab->layout.root = leaf;
        struct sessions_handover_part *part = &old->restore->upgrade.sessions_part;
        struct error err = {0};
        struct buf w;
        buf_init(&w, old->a);
        CHECK(part->save(old, part->self, &w, &err) == status_ok);
        // What says whether the pane has a terminal comes straight after its screen.
        struct buf screen;
        buf_init(&screen, old->a);
        sessions_upgrade_save_screen(&screen, &sessions_core_pane(old, 10)->base);
        size_t at = 0;
        while (at + screen.len + 4 <= w.len && !str_eq(str_slice(buf_str(&w), at, screen.len), buf_str(&screen))) {
            at++;
        }
        CHECK(at + screen.len + 4 <= w.len);
        w.ptr[at + screen.len] = (char)console;

        struct sessions_core *next = world_core();
        sessions_upgrade_register(next);
        part = &next->restore->upgrade.sessions_part;
        CHECK_EQ(part->version, 2);
        CHECK_EQ(part->oldest, 1);
        struct vt_wire_reader r = reader_of(&w);
        enum status got = part->restore(next, part->self, &r, 1, &err);
        if (console == 0) {
            if (got != status_ok) {
                (void)fprintf(stderr, "restore: %s\n", err.text);
            }
            CHECK(got == status_ok);
            CHECK(sessions_core_pane(next, 10) != nullptr);
        }
#ifdef _WIN32
        else {
            CHECK(got != status_ok);
            str why = error_text(&err);
            CHECK(str_find(why, STR("a program of its own")) < why.len);
        }
#endif
        CHECK(!next->restore->upgrade.old_consoles);
        buf_drop(&screen);
        buf_drop(&w);
        sessions_core_drop(next);
        sessions_core_drop(old);
    }
}

TEST(a_client_is_recorded_and_made_again_on_its_connection) {
    struct sessions_core *core = world_core();
    struct platform_listener *listener = nullptr;
    struct platform_stream far = {-1};
    uint32_t old = 0;
    CHECK(connected_client(core, "made-again", &listener, &far, &old));
    if (listener == nullptr || far.socket == -1) {
        if (listener != nullptr) {
            platform_listener_free(listener);
        }
        sessions_core_drop(core);
        return;
    }
    // The client as identify and its window left it.
    struct sessions_client *cl = sessions_core_client(core, old);
    cl->flags |= SESSIONS_CLIENT_IDENTIFIED | SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_CELLS |
                 SESSIONS_CLIENT_TERMINAL | SESSIONS_CLIENT_REDRAWWINDOW;
    cl->has_pid = true;
    cl->pid = 4242;
    buf_clear(&cl->term_name);
    buf_put(&cl->term_name, STR("xterm-256color"));
    platform_buf_list_push(&cl->term_caps, STR("Tc"));
    buf_clear(&cl->ttyname);
    buf_put(&cl->ttyname, STR("CON"));
    cl->has_cwd = true;
    buf_clear(&cl->cwd);
    buf_put(&cl->cwd, STR("C:/x y"));
    sessions_environment_set(cl->environment, STR("TERM"), 0, STR("xterm"));
    sessions_client_window_tty(core, old);
    cl = sessions_core_client(core, old);
    cl->tty->sx = 120;
    cl->tty->sy = 40;
    cl->tty->xpixel = 10;
    cl->tty->ypixel = 20;
    cl->tty->fg = -1;
    cl->tty->bg = 0x101010;
    cl->theme = VT_THEME_DARK;
    core->restore->handover.child = (struct sessions_handover_child){.has_pid = true, .pid = platform_process_id()};
    struct sessions_client_record rec;
    sessions_client_record_init(&rec, core->a);
    struct error err;
    CHECK(sessions_upgrade_client_record(core, old, &rec, &err) == status_ok);
    // Only what the C's mask carries (a new client is focused): no redraw flag, and no
    // CLIENT_TERMINAL for a window.
    CHECK_EQ(rec.flags, SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_FOCUSED);
    CHECK_EQ(rec.theme, 2);
    CHECK(rec.session == UINT32_MAX && rec.last_session == UINT32_MAX);
    CHECK_EQ(rec.id, old);
    CHECK(!rec.has_tty && !rec.has_tty_fd);
    struct buf w;
    buf_init(&w, core->a);
    sessions_client_record_write(&rec, &w);
    sessions_client_record_drop(&rec);

    client_gone(core, old);
    core->next.client = 0;

    struct sessions_client_record back;
    sessions_client_record_init(&back, core->a);
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_client_record_read(&r, &back));
    uint32_t c = 0;
    CHECK(sessions_upgrade_client_from_record(core, &back, &c, &err) == status_ok);
    sessions_client_record_drop(&back);
    CHECK_EQ(c, old);
    cl = sessions_core_client(core, c);
    CHECK(cl != nullptr);
    if (cl != nullptr) {
        CHECK(sessions_client_has(cl, SESSIONS_CLIENT_IDENTIFIED) && sessions_client_has(cl, SESSIONS_CLIENT_CELLS) &&
              sessions_client_has(cl, SESSIONS_CLIENT_UTF8));
        CHECK(!sessions_client_has(cl, SESSIONS_CLIENT_REDRAWWINDOW));
        CHECK_STR_EQ(buf_str(&cl->name), STR("client-4242"));
        CHECK_STR_EQ(buf_str(&cl->cwd), STR("C:/x y"));
        const struct sessions_environment_entry *e = sessions_environment_find(cl->environment, STR("TERM"));
        CHECK(e != nullptr && e->has_value && str_eq(buf_str(&e->value), STR("xterm")));
        CHECK(cl->tty != nullptr);
        if (cl->tty != nullptr) {
            CHECK(cl->tty->sx == 120 && cl->tty->sy == 40 && cl->tty->xpixel == 10 && cl->tty->ypixel == 20);
            CHECK(((uint32_t)cl->tty->flags & (uint32_t)SESSIONS_TTYF_INHERITED) != 0);
            CHECK(cl->tty->fg == -1 && cl->tty->bg == 0x101010);
        }
        CHECK(cl->theme == VT_THEME_DARK);
    }

    // It reads its connection again, under its number.
    CHECK(platform_stream_write_all(far, STR("hi"), &err) == status_ok);
    platform_source_id source = sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_CLIENT, 0, c});
    struct buf got;
    buf_init(&got, core->a);
    platform_reactor_timer(core->reactor, TEST_DEADLINE, 10000);
    struct platform_input in;
    while (got.len < 2 && next_input(core, &in)) {
        if (in.kind == platform_input_client_frame && platform_input_source(&in) == source) {
            const struct platform_bytes *b = platform_input_bytes(&in);
            for (size_t i = 0; i < b->len; i++) {
                buf_put_byte(&got, (char)b->ptr[i]);
            }
            cl = sessions_core_client(core, c);
            platform_connection_frame_handled(cl->peer.conn);
        }
        platform_input_free(&in);
    }
    platform_reactor_cancel_timer(core->reactor, TEST_DEADLINE);
    CHECK_STR_EQ(buf_str(&got), STR("hi"));
    // And what it is sent reaches the far end.
    cl = sessions_core_client(core, c);
    CHECK(cl != nullptr && cl->has_peer && platform_connection_send(cl->peer.conn, STR("ok"), &err) == status_ok);
    char reply[2] = {0};
    size_t n = 0;
    enum platform_stream_failure sf;
    CHECK(platform_stream_read_within(far, reply, 2, 10000, &n, &sf, &err) == status_ok);
    CHECK_STR_EQ(((str){reply, n}), STR("ok"));
    buf_drop(&got);
    buf_drop(&w);
    platform_stream_close(&far);
    sessions_core_drop(core);
    platform_listener_free(listener);
}

// A record whose terminal is on a connection of its own, attached to a session (a plainly attached
// C client), can't be carried: the move fails, as the C's failed tty_init did.
TEST(a_client_with_its_own_terminal_descriptor_fails_the_move) {
    struct sessions_core *core = world_core();
    struct platform_listener *listener = nullptr;
    struct platform_stream far = {-1};
    uint32_t old = 0;
    CHECK(connected_client(core, "own-terminal", &listener, &far, &old));
    if (listener == nullptr || far.socket == -1) {
        if (listener != nullptr) {
            platform_listener_free(listener);
        }
        sessions_core_drop(core);
        return;
    }
    core->restore->handover.child = (struct sessions_handover_child){.has_pid = true, .pid = platform_process_id()};
    struct sessions_client_record rec;
    sessions_client_record_init(&rec, core->a);
    struct error err;
    CHECK(sessions_upgrade_client_record(core, old, &rec, &err) == status_ok);
    // Attached: a command client's own terminal is closed and the client carried.
    rec.session = 1;
    client_gone(core, old);
    // The C's record: its terminal on a socket of its own.
    rec.has_tty = true;
    buf_put(&rec.tty, buf_str(&rec.peer));
    struct buf w;
    buf_init(&w, core->a);
    sessions_client_record_write(&rec, &w);
    sessions_client_record_drop(&rec);
    struct sessions_client_record back;
    sessions_client_record_init(&back, core->a);
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_client_record_read(&r, &back));
    uint32_t c = 0;
    CHECK(sessions_upgrade_client_from_record(core, &back, &c, &err) != status_ok);
    CHECK_EQ(vt_map_count(&core->clients), 0);
    sessions_client_record_drop(&back);
    buf_drop(&w);
    platform_stream_close(&far);
    sessions_core_drop(core);
    platform_listener_free(listener);
}
#endif

// An app's World is a client with no connection (requests' app.c): the save passes over it, since
// its app starts again in the new build and makes its own, so a world with apps can move (ORD-909,
// found by entry's move tests, ORD-854).
TEST(an_apps_client_with_no_connection_is_passed_over) {
    struct sessions_core *core = world_core();
    uint32_t app = sessions_client_create(core, nullptr);
    CHECK(sessions_core_client(core, app) != nullptr);
    core->restore->handover.child = (struct sessions_handover_child){.has_pid = true, .pid = platform_process_id()};
    struct sessions_handover_part *part = &core->restore->upgrade.sessions_part;
    struct buf w;
    buf_init(&w, core->a);
    struct error err = {0};
    EXPECT(part->save(core, part->self, &w, &err) == status_ok);
    if (err.text[0] != '\0') {
        (void)fprintf(stderr, "save: %s\n", err.text);
    }
    // It stays this build's, whatever the move does.
    EXPECT(sessions_core_client(core, app) != nullptr);
    buf_drop(&w);
    sessions_core_drop(core);
}

// The server's socket is saved in the order move's conductor saves it on each platform: on Windows
// once the new build is started, its process the socket is copied into; on Linux and macOS before
// it is (it inherits the descriptor, kept open across its exec), so with no new build to open
// (ORD-921, found by entry's move tests on Linux, ORD-854).
TEST(the_servers_socket_is_saved_in_the_order_the_move_saves_it) {
    struct sessions_core *core = world_core();
    struct buf label;
    buf_init(&label, core->a);
    buf_format(&label, "ix-s10-socket-save-%u", platform_process_id());
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct error err = {0};
    struct platform_listener *listener = nullptr;
    enum status listening = platform_listener_listen(buf_str(&label), q, &listener, &err);
    platform_queue_unref(q);
    buf_drop(&label);
    CHECK(listening == status_ok);
    core->server->listener = listener;
#ifdef _WIN32
    core->restore->handover.child = (struct sessions_handover_child){.has_pid = true, .pid = platform_process_id()};
#else
    core->restore->handover.child = (struct sessions_handover_child){0};
#endif
    struct sessions_handover_part *part = &core->restore->upgrade.platform_part;
    struct buf w;
    buf_init(&w, core->a);
    EXPECT(part->save(core, part->self, &w, &err) == status_ok);
    if (err.text[0] != '\0') {
        (void)fprintf(stderr, "save: %s\n", err.text);
    }
    EXPECT(w.len > 0);
#ifndef _WIN32
    // The descriptor the new build inherits is among those kept for it.
    EXPECT(core->restore->handover.kept_len == 1);
#endif
    buf_drop(&w);
    sessions_core_drop(core);
}
