// server-upgrade.c's records that don't need a running server or another process (upgrade/tests.rs):
// each written and read back, byte for byte where the C's layout is fixed; a client an older build
// carried on a real connection in this process is closed, not made again.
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

#ifdef _WIN32
// record()'s client as ix/sessions 64445b84 (main before control mode went, SES-1020) wrote it on Windows,
// its flags UTF8 and CELLS with control mode's five bits (0x2000, 0x4000, 0x4000000, 0x100000000,
// 0x200000000): it reads, every bit kept where it was, and is written again byte for byte.
TEST(a_record_from_before_control_mode_went_reads) {
    static const char before[] =
        "030000000102030100000001000000040060010403010000921000000e000000787465726d2d323536636f6c6f7255000000ffffffff"
        "020000000200000054630000000003000000434f4e04000000433a2f78250000000200000004000000474f4e45ffffffff000000000400"
        "00005445524d010000007800000000090000000000000000000000000000000000000000000000000000000000000078000000280000"
        "000a000000140000000200000003000000ffffffff000000000000000000000000111010000c000000";
    struct buf bytes;
    buf_init(&bytes, alloc_heap());
    CHECK(hex_decode(&bytes, STR(before)));
    CHECK_EQ(bytes.len, 204);
    struct sessions_client_record back;
    sessions_client_record_init(&back, alloc_heap());
    struct vt_wire_reader r = reader_of(&bytes);
    EXPECT(sessions_client_record_read(&r, &back));
    EXPECT_EQ(vt_wire_left(&r), 0);
    EXPECT_EQ(back.flags, SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_CELLS | 0x2000ull | 0x4000ull | 0x4000000ull |
                              0x100000000ull | 0x200000000ull);
    EXPECT_EQ(back.pid, 4242);
    EXPECT_EQ(back.session, 3);
    EXPECT_EQ(back.bg, 0x101010);
    EXPECT_EQ(back.id, 12);
    struct buf again;
    buf_init(&again, alloc_heap());
    sessions_client_record_write(&back, &again);
    EXPECT_BYTES_EQ(again.ptr, again.len, bytes.ptr, bytes.len);
    buf_drop(&again);
    sessions_client_record_drop(&back);
    buf_drop(&bytes);
}
#endif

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
    f.key_table = STR("copy-mode");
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
    struct sessions_actions read;
    sessions_actions_init(&read);
    struct error err;
    if (sessions_parse_config_to_functions(alloc_heap(), buf_str(&text), nullptr, &read, nullptr, &err) !=
            status_ok ||
        read.len != 1) {
        fault("select_tab: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
    struct sessions_action a = read.items[0];
    read.items[0] = sessions_action_sequence();
    sessions_actions_drop(alloc_heap(), &read);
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

// A function the registry has by a name, as entry's are: it counts its calls and keeps the data it was given.
static int keys_calls;
static const void *keys_given;
static const int keys_own = 7;

static void keys_rec(struct sessions_core *core, const struct sessions_key_press *press, const void *data) {
    (void)core;
    (void)press;
    keys_calls++;
    keys_given = data;
}

// The move's key record ix/sessions 0691b4ed (before keys held their functions, SES-1020) wrote for root's F8, a
// default bound to the handler test-rec, and F7, a person's binding to it noted "mine" and repeating: the handler by
// its name, as that build held it.
static const char keys_before[] =
    "8a0000000100000004000000726f6f74020000000200000046370000000000000000040000006d696e650100000008000000746573742d72"
    "65630200000046380000000000000000ffffffff0000000008000000746573742d7265630100000004000000726f6f740100000002000000"
    "46380000000000000000ffffffff0000000008000000746573742d726563";

TEST(a_moves_bindings_by_name_hold_their_function_and_nothing_is_looked_up_as_they_run) {
    struct sessions_core *core = world_core();
    sessions_registry_handler(core->registry, (struct sessions_handler){.name = "test-rec", .note = "", .tags = "",
                                                                        .call = keys_rec, .data = &keys_own});
    platform_key_code f7 = key_named("F7");
    platform_key_code f8 = key_named("F8");
    // This build's F8 default holds the function.
    const struct sessions_handler *h = sessions_registry_named(core->registry, STR("test-rec"));
    CHECK(h != nullptr);
    struct sessions_action call = sessions_action_of_handler(h);
    sessions_key_bindings_add(core, STR("root"), f8, nullptr, false, &call);
    struct sessions_key_table *t = sessions_key_bindings_table(core, STR("root"), false);
    bool added = false;
    struct sessions_binding *d = vt_map_put(&t->defaults, &f8, &added);
    *d = (struct sessions_binding){.key = f8, .action = sessions_action_of_handler(h)};
    buf_init(&d->note, core->a);

    struct buf before;
    buf_init(&before, core->a);
    CHECK(hex_decode(&before, STR(keys_before)));
    struct error err;
    struct vt_wire_reader r = reader_of(&before);
    CHECK(sessions_upgrade_restore_keys(core, &r, &err) == status_ok);
    const struct sessions_binding *b7 = sessions_key_bindings_get(core, STR("root"), f7);
    CHECK(b7 != nullptr);
    CHECK(b7->action.kind == SESSIONS_ACTION_CALL);
    EXPECT(b7->action.call == keys_rec);
    EXPECT(b7->action.call_data == &keys_own);
    EXPECT(b7->repeat);
    EXPECT_STR_EQ(buf_str(&b7->note), STR("mine"));
    const struct sessions_binding *b8 = sessions_key_bindings_get(core, STR("root"), f8);
    CHECK(b8 != nullptr);
    EXPECT(b8->action.kind == SESSIONS_ACTION_CALL && b8->action.call == keys_rec);
    EXPECT(sessions_key_bindings_get_default(core, STR("root"), f8) != nullptr);

    // Written again, the record is the one the old build wrote: a new build's move to an older one carries them too.
    struct buf again;
    buf_init(&again, core->a);
    sessions_upgrade_save_keys(core, &again);
    EXPECT_BYTES_EQ(again.ptr, again.len, before.ptr, before.len);

    // A person's `key bind ... handler test-rec`: the name resolved once, as it is bound.
    struct lang_action la = {0};
    lang_action_set_handler(&la, STR("test-rec"));
    bool has = false;
    struct sessions_action typed;
    CHECK(sessions_commands_action_from(core, &la, &has, &typed, &err) == status_ok && has);
    EXPECT(typed.kind == SESSIONS_ACTION_CALL && typed.call == keys_rec && typed.call_data == &keys_own);
    sessions_action_drop(core->a, &typed);
    lang_action_set_handler(&la, STR("no-such-function"));
    EXPECT(sessions_commands_action_from(core, &la, &has, &typed, &err) != status_ok);

    // The name gone from the registry, F7 still calls its function with its data: nothing is looked up as it runs.
    ((struct sessions_handler *)h)->name = "test-rec-gone";
    keys_calls = 0;
    keys_given = nullptr;
    struct sessions_key_event event = sessions_key_event_of_key(f7);
    sessions_key_bindings_dispatch(core, b7, nullptr, &event, nullptr);
    EXPECT_EQ(keys_calls, 1);
    EXPECT(keys_given == &keys_own);
    buf_drop(&again);
    buf_drop(&before);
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

// A connection accepted on a real listener and not started; far is its far end.
static bool accepted_connection(struct sessions_core *core, const char *name, struct platform_listener **listener,
                                struct platform_stream *far, struct platform_connection **conn) {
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
            *conn = platform_input_take_connection(&in);
            platform_listener_connection_handled(*listener);
            platform_reactor_cancel_timer(core->reactor, TEST_DEADLINE);
            return true;
        }
        platform_input_free(&in);
    }
    return false;
}

// Whether far's other end has gone within 10 s: its end read, or the connection dropped.
static bool far_end_gone(struct platform_stream far) {
    char got[8];
    size_t n = 0;
    enum platform_stream_failure sf;
    struct error err;
    enum status st = platform_stream_read_within(far, got, sizeof got, 10000, &n, &sf, &err);
    return (st == status_ok && n == 0) || (st != status_ok && sf == platform_stream_dropped);
}

// Whether far's other end is still open: nothing comes within 100 ms, and nothing ends.
static bool far_end_open(struct platform_stream far) {
    char got[8];
    size_t n = 0;
    enum platform_stream_failure sf;
    struct error err;
    enum status st = platform_stream_read_within(far, got, sizeof got, 100, &n, &sf, &err);
    return st != status_ok && sf == platform_stream_timed_out;
}

// The global place a hook is set at: its sessions' when it has them, else its tabs'.
static struct sessions_place hook_place(const struct sessions_core *core, str hook) {
    const struct sessions_option_entry *e = sessions_options_table_find(core, hook);
    bool session = e != nullptr && (e->scope & SESSIONS_SCOPE_SESSION) != 0;
    return (struct sessions_place){.kind = session ? SESSIONS_PLACE_GLOBAL_SESSION : SESSIONS_PLACE_GLOBAL_TAB};
}

// A hook's item at idx in core, or nullptr.
static const struct sessions_actions *hook_item(const struct sessions_core *core, struct sessions_place place,
                                                str hook, uint32_t idx) {
    const struct sessions_options *oo = sessions_options_at(core, place);
    const struct sessions_option_item *o = oo != nullptr ? sessions_options_get_only(oo, hook) : nullptr;
    const struct sessions_option_value *v = o != nullptr ? sessions_options_array_get(o, idx) : nullptr;
    return v != nullptr && v->kind == SESSIONS_VALUE_COMMANDS ? &v->commands : nullptr;
}

// A hook that calls a compiled function (preview's pane-died) is carried by its stable name and resolved once as the
// next build restores it, as a binding's is; one of typed words is carried as them.
TEST(a_moves_hooks_by_name_hold_their_function) {
    struct sessions_core *core = world_core();
    struct sessions_handler rec = {.name = "test-rec", .note = "", .tags = "", .call = keys_rec, .data = &keys_own};
    sessions_registry_handler(core->registry, rec);
    str hook = STR("pane-died");
    struct sessions_place place = hook_place(core, hook);
    const struct sessions_handler *h = sessions_registry_named(core->registry, STR("test-rec"));
    CHECK(h != nullptr);
    struct error err;
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    sessions_actions_push(core->a, &actions, sessions_action_of_handler(h));
    CHECK(sessions_options_array_add_commands(core, place, hook, nullptr, &actions, &err) == status_ok);
    sessions_actions_drop(core->a, &actions);
    str typed = STR("option set -g @hooked yes");
    uint32_t one = 1;
    CHECK(sessions_options_array_set(core, place, hook, one, &typed, false, &err) == status_ok);

    struct buf w;
    buf_init(&w, core->a);
    sessions_options_upgrade_save(core, place, &w);

    struct sessions_core *next = world_core();
    sessions_registry_handler(next->registry, rec);
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_options_upgrade_restore(next, place, &r, &err) == status_ok);
    const struct sessions_actions *called = hook_item(next, place, hook, 0);
    CHECK(called != nullptr && called->len == 1);
    EXPECT(called->items[0].kind == SESSIONS_ACTION_CALL);
    EXPECT(called->items[0].call == keys_rec && called->items[0].call_data == &keys_own);
    const struct sessions_actions *words = hook_item(next, place, hook, 1);
    CHECK(words != nullptr && words->len == 1);
    EXPECT(words->items[0].kind == SESSIONS_ACTION_FUNCTION);
    struct buf text;
    buf_init(&text, next->a);
    sessions_options_commands_to_text(&text, words);
    EXPECT_STR_EQ(buf_str(&text), typed);
    buf_drop(&text);
    buf_drop(&w);
    sessions_core_drop(next);
    sessions_core_drop(core);
}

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

// The world's pipe takes no client: a command client was the only thing that spoke there, and the
// command line's wire is gone (kb ix-is-functions-commands-only-in-the-shell). A connection to it
// is closed at once, and no client is made.
TEST(a_connection_to_the_pipe_is_closed_at_once) {
    struct sessions_core *core = world_core();
    struct platform_listener *listener = nullptr;
    struct platform_stream far = {-1};
    struct platform_connection *conn = nullptr;
    CHECK(accepted_connection(core, "closed-at-once", &listener, &far, &conn));
    if (conn == nullptr || far.socket == -1) {
        if (listener != nullptr) {
            platform_listener_free(listener);
        }
        sessions_core_drop(core);
        return;
    }
    sessions_server_accept(core, conn);
    CHECK_EQ(vt_map_count(&core->clients), 0);
    CHECK(far_end_gone(far));
    platform_stream_close(&far);
    sessions_core_drop(core);
    platform_listener_free(listener);
}

// A move from a build before this one, which carried a command client on its connection: the
// record still reads, its connection (the new build's own copy) is closed, and nothing is made of
// it, so the client's far end sees its server go.
TEST(an_older_builds_carried_client_is_closed_not_made_again) {
    struct sessions_core *core = world_core();
    struct platform_listener *listener = nullptr;
    struct platform_stream far = {-1};
    struct platform_connection *conn = nullptr;
    CHECK(accepted_connection(core, "carried-closed", &listener, &far, &conn));
    if (conn == nullptr || far.socket == -1) {
        if (listener != nullptr) {
            platform_listener_free(listener);
        }
        sessions_core_drop(core);
        return;
    }
    // The old build's record: its connection copied into the new build's process (this one), as
    // the old build's upgrade_save_client did, a window's flags and size with it.
    struct sessions_client_record rec;
    sessions_client_record_init(&rec, core->a);
    struct error err;
    CHECK(platform_connection_export(conn, platform_process_id(), &rec.peer, &err) == status_ok);
    rec.flags = SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_FOCUSED;
    rec.id = 7;
    rec.sx = 120;
    rec.sy = 40;
    struct buf w;
    buf_init(&w, core->a);
    sessions_client_record_write(&rec, &w);
    sessions_client_record_drop(&rec);
    // The old build goes: its own copy is let go, and the new build's still holds the far end open.
    platform_connection_free(conn);
    CHECK(far_end_open(far));

    struct sessions_client_record back;
    sessions_client_record_init(&back, core->a);
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_client_record_read(&r, &back));
    CHECK_EQ(back.id, 7);
    sessions_upgrade_client_record_close(&back);
    sessions_client_record_drop(&back);
    CHECK_EQ(vt_map_count(&core->clients), 0);
    CHECK(far_end_gone(far));
    buf_drop(&w);
    platform_stream_close(&far);
    sessions_core_drop(core);
    platform_listener_free(listener);
}
#endif

// The move's take-over still arrives with the command line's wire gone (ix.md 7): sessions' part
// saved by one build is restored by the next, its session, tab and pane with it. An app's client,
// with no connection, stays the old build's, and the record carries no client.
TEST(the_moves_take_over_still_arrives) {
    struct sessions_core *old = world_core();
    sessions_upgrade_register(old);
    uint32_t s = world_session(old, 1, "s", 0);
    uint32_t t = world_tab(old, s, 0, 5, "t", 10, 1);
    struct sessions_tab *tab = sessions_core_tab(old, t);
    sessions_cell_id leaf = sessions_layout_create(&tab->layout, SESSIONS_NO_CELL);
    sessions_layout_set_size(old, t, leaf, 40, 24, 0, 0);
    sessions_layout_make_leaf(old, t, leaf, 10);
    tab->layout.root = leaf;
    uint32_t app = sessions_client_create(old, nullptr);
    struct sessions_handover_part *part = &old->restore->upgrade.sessions_part;
    struct error err = {0};
    struct buf w;
    buf_init(&w, old->a);
    CHECK(part->save(old, part->self, &w, &err) == status_ok);
    EXPECT(sessions_core_client(old, app) != nullptr);

    struct sessions_core *next = world_core();
    sessions_upgrade_register(next);
    part = &next->restore->upgrade.sessions_part;
    struct vt_wire_reader r = reader_of(&w);
    enum status got = part->restore(next, part->self, &r, part->version, &err);
    if (got != status_ok) {
        (void)fprintf(stderr, "restore: %s\n", err.text);
    }
    CHECK(got == status_ok);
    uint32_t found = 0;
    CHECK(sessions_session_find(next, STR("s"), &found));
    CHECK(sessions_core_pane(next, 10) != nullptr);
    CHECK_EQ(vt_map_count(&next->clients), 0);
    buf_drop(&w);
    sessions_core_drop(next);
    sessions_core_drop(old);
}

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
