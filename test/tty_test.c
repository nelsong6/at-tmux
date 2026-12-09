// The escape-code terminal against a real core (tty/tests.rs): what a client is sent at start, for
// cursor moves, attributes and colours, wrapping, selections and a pane's line, and how a reply it
// sends is read; and the key reader's own tests (tty/keys.rs's).
#include <ammon_test.h>

#include "command_world.h"

#include "sessions/client.h"
#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/grid.h"
#include "sessions/input.h"
#include "sessions/pane.h"
#include "sessions/screen.h"
#include "sessions/session.h"
#include "sessions/term.h"
#include "sessions/tty.h"
#include "sessions/utf8.h"

// A core with one session s, its tab w with pane 0, and client-1 attached to it, its terminal
// opened as ordos-256color.
static struct sessions_core *opened(uint32_t *client) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    uint32_t id = sessions_client_create(core, nullptr);
    struct sessions_client *c = sessions_core_client(core, id);
    buf_put(&c->name, STR("client-1"));
    c->has_session = true;
    c->session = s;
    c->tty->sx = 80;
    c->tty->sy = 24;
    sessions_core_session(core, s)->attached++;
    buf_put(&c->term_name, STR("ordos-256color"));
    struct error err;
    if (sessions_tty_open(core, id, &err) != status_ok) {
        fault("open: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
    *client = id;
    return core;
}

static struct sessions_tty *tty_of(struct sessions_core *core, uint32_t client) {
    return sessions_core_client(core, client)->tty;
}

// What the client was sent since the last take, into out.
static void take(struct sessions_core *core, uint32_t client, struct buf *out) {
    struct sessions_tty *t = tty_of(core, client);
    buf_clear(out);
    buf_put(out, buf_str(&t->output));
    buf_clear(&t->output);
}

static bool contains(const struct buf *b, str needle) {
    return str_find(buf_str(b), needle) != b->len;
}

TEST(a_terminal_is_started_as_the_c_starts_it) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct sessions_tty *t = tty_of(core, c);
    CHECK((t->flags & SESSIONS_TTYF_OPENED) != 0 && (t->flags & SESSIONS_TTYF_STARTED) != 0);
    CHECK(t->has_term && (t->term.flags & SESSIONS_TERM_VT100LIKE) != 0);
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    // Alternate screen, keypad, clear, the mouse off, bracketed paste, theme updates.
    CHECK(str_starts_with(buf_str(&out), STR("\x1b[?1049h\x1b[22;0;0t\x1b[?1h\x1b=\x1b[H\x1b[2J")));
    CHECK(contains(&out, STR("\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?1005l")));
    CHECK(contains(&out, STR("\x1b[?2004h")));
    CHECK(contains(&out, STR("\x1b[?2031h")));
#ifdef _WIN32
    // The cell size is asked at once, and the client sizes no window until it answers.
    CHECK(str_ends_with(buf_str(&out), STR("\x1b[14t")));
    t = tty_of(core, c);
    CHECK((t->flags & SESSIONS_TTYF_WINSIZEQUERY) != 0 && (t->flags & SESSIONS_TTYF_CELLWAIT) != 0);
#endif
    // The start requests.
    sessions_tty_send_requests(core, c);
    take(core, c, &out);
    CHECK_STR_EQ(buf_str(&out), STR("\x1b[c\x1b[>c\x1b[>q\x1b]10;?\x1b\\\x1b]11;?\x1b\\"));
    buf_drop(&out);
    sessions_core_drop(core);
}

TEST(the_cursor_moves_the_cheapest_way) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    struct sessions_ttyw w;
    CHECK(sessions_ttyw_get(core, c, &w));
    sessions_ttyw_cursor(&w, 0, 0);
    // Already there after the start's invalidate: nothing.
    sessions_ttyw_cursor(&w, 5, 0);
    sessions_ttyw_cursor(&w, 0, 1);
    sessions_ttyw_cursor(&w, 4, 1);
    sessions_ttyw_cursor(&w, 3, 1);
    sessions_ttyw_cursor(&w, 10, 10);
    sessions_ttyw_cursor(&w, 10, 9);
    sessions_ttyw_cursor(&w, 200, 9);
    // The start left the position unknown (its region reset), so the first move is absolute; x
    // past the edge is clamped to 79.
    take(core, c, &out);
    CHECK_STR_EQ(buf_str(&out), STR("\x1b[1;1H\x1b[5C\r\n\x1b[4C\x08\x1b[11;11H\x1b[A\x1b[69C"));
    buf_drop(&out);
    sessions_core_drop(core);
}

TEST(attributes_and_colours_change_only_what_changed) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    struct sessions_ttyw w;
    CHECK(sessions_ttyw_get(core, c, &w));
    const struct sessions_grid_cell *dflt = &sessions_grid_default_cell;
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.fg = 1;
    gc.attr = SESSIONS_ATTR_BRIGHT;
    sessions_ttyw_attributes(&w, &gc, dflt, nullptr, nullptr);
    sessions_ttyw_attributes(&w, &gc, dflt, nullptr, nullptr);
    struct sessions_grid_cell gc2 = gc;
    gc2.bg = 200 | SESSIONS_COLOUR_FLAG_256;
    sessions_ttyw_attributes(&w, &gc2, dflt, nullptr, nullptr);
    // Dropping bold resets everything, then sets the colours again.
    struct sessions_grid_cell gc3 = gc2;
    gc3.attr = 0;
    sessions_ttyw_attributes(&w, &gc3, dflt, nullptr, nullptr);
    take(core, c, &out);
    CHECK_STR_EQ(buf_str(&out), STR("\x1b[31m\x1b[1m\x1b[48;5;200m\x1b(B\x1b[m\x1b[31m\x1b[48;5;200m"));
    buf_drop(&out);
    sessions_core_drop(core);
}

TEST(characters_move_the_cursor_and_wrap) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    struct sessions_ttyw w;
    CHECK(sessions_ttyw_get(core, c, &w));
    sessions_ttyw_cursor(&w, 78, 0);
    sessions_ttyw_putc(&w, 'a');
    sessions_ttyw_putc(&w, 'b');
    CHECK_EQ(w.tty->cx, 80);
    CHECK_EQ(w.tty->cy, 0);
    sessions_ttyw_putc(&w, 'c');
    CHECK_EQ(w.tty->cx, 1);
    CHECK_EQ(w.tty->cy, 1);
    sessions_ttyw_putn(&w, STR("\xf0\x9f\x98\x80"), 2);
    CHECK_EQ(w.tty->cx, 3);
    take(core, c, &out);
    CHECK_STR_EQ(buf_str(&out), STR("\x1b[1;79Habc\xf0\x9f\x98\x80"));
    buf_drop(&out);
    sessions_core_drop(core);
}

TEST(a_selection_reaches_the_clipboard_with_the_clipboard_feature) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    struct sessions_ttyw w;
    CHECK(sessions_ttyw_get(core, c, &w));
    sessions_ttyw_set_selection(&w, STR("c"), STR("hi"));
    take(core, c, &out);
    // No Ms without the feature.
    CHECK_EQ(out.len, 0);
    struct sessions_client *cl = sessions_core_client(core, c);
    sessions_term_features_add(&cl->term_features, STR("clipboard"), STR(","));
    sessions_tty_update_features(core, c);
    CHECK(sessions_term_has(&tty_of(core, c)->term, SESSIONS_TTYC_MS));
    take(core, c, &out);
    CHECK(sessions_ttyw_get(core, c, &w));
    sessions_ttyw_set_selection(&w, STR("c"), STR("hi"));
    take(core, c, &out);
    CHECK_STR_EQ(buf_str(&out), STR("\x1b]52;c;aGk=\x07"));
    buf_drop(&out);
    sessions_core_drop(core);
}

TEST(a_pane_line_is_drawn_in_runs) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct sessions_pane *p = sessions_core_pane(core, 0);
    sessions_screen_resize(&p->base, 80, 24, false);
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    const char *hello = "hello";
    for (uint32_t x = 0; x < 5; x++) {
        gc.data = sessions_utf8_one((uint8_t)hello[x]);
        sessions_grid_set_cell(&p->base.grid, x, 0, &gc);
    }
    gc.fg = 2;
    const char *go = "go";
    for (uint32_t x = 0; x < 2; x++) {
        gc.data = sessions_utf8_one((uint8_t)go[x]);
        sessions_grid_set_cell(&p->base.grid, 6 + x, 0, &gc);
    }
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    struct sessions_ttyw w;
    CHECK(sessions_ttyw_get(core, c, &w));
    sessions_ttyw_draw_line(&w, (struct sessions_tty_src){.pane = 0}, 0, 0, 80, 0, 3, &sessions_grid_default_cell,
                            nullptr);
    take(core, c, &out);
    CHECK(contains(&out, STR("hello")));
    CHECK(contains(&out, STR("\x1b[32mgo")));
    // Drawn on row 3, the rest of the line cleared with EL.
    CHECK(contains(&out, STR("\x1b[4;1H")) || contains(&out, STR("\x1b[4d")));
    CHECK(contains(&out, STR("\x1b[K")));
    buf_drop(&out);
    sessions_core_drop(core);
}

TEST(a_primary_da_reply_adds_features_once) {
    uint32_t c;
    struct sessions_core *core = opened(&c);
    struct buf out;
    buf_init(&out, alloc_heap());
    take(core, c, &out);
    // The cell size already answered, so window sizing isn't run.
    tty_of(core, c)->flags &= ~(SESSIONS_TTYF_CELLWAIT | SESSIONS_TTYF_WINSIZEQUERY);
    // In two pieces: the first waits for its rest.
    sessions_tty_input(core, c, STR("\x1b[?64;4;21"));
    CHECK_EQ(tty_of(core, c)->input.len, 10);
    CHECK((tty_of(core, c)->flags & SESSIONS_TTYF_HAVEDA) == 0);
    sessions_tty_input(core, c, STR(";52c"));
    struct sessions_tty *t = tty_of(core, c);
    CHECK((t->flags & SESSIONS_TTYF_HAVEDA) != 0);
    CHECK_EQ(t->input.len, 0);
    struct buf names;
    buf_init(&names, alloc_heap());
    sessions_term_features_names(sessions_core_client(core, c)->term_features, &names);
    CHECK(contains(&names, STR("sixel")) && contains(&names, STR("clipboard")) && contains(&names, STR("margins")));
    CHECK((t->term.flags & SESSIONS_TERM_SIXEL) != 0);
    // A second copy is read and dropped (TMUX-258).
    sessions_tty_input(core, c, STR("\x1b[?62c"));
    CHECK_EQ(tty_of(core, c)->input.len, 0);
    buf_drop(&names);
    buf_drop(&out);
    sessions_core_drop(core);
}

// --- The key reader (keys.rs's tests) -------------------------------------------------------------

TEST(the_tree_finds_keys_and_prefixes) {
    struct sessions_tty_keys *k = sessions_tty_keys_create(alloc_heap());
    sessions_tty_keys_add(k, STR("\x1b[A"), PLATFORM_KEYC_UP);
    sessions_tty_keys_add(k, STR("\x1b[1;5A"), PLATFORM_KEYC_UP | PLATFORM_KEYC_CTRL);
    sessions_tty_keys_add(k, STR("\x1bOA"), PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR);
    platform_key_code key;
    size_t size;
    CHECK(sessions_tty_keys_find(k, STR("\x1b[A"), &key, &size));
    CHECK_EQ(key, PLATFORM_KEYC_UP);
    CHECK_EQ(size, 3);
    // A prefix reaches a node that is no key yet.
    CHECK(sessions_tty_keys_find(k, STR("\x1b[1"), &key, &size));
    CHECK_EQ(key, PLATFORM_KEYC_UNKNOWN);
    CHECK_EQ(size, 3);
    // A key with nothing after it ends the search early.
    CHECK(sessions_tty_keys_find(k, STR("\x1bOAxyz"), &key, &size));
    CHECK_EQ(key, PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR);
    CHECK_EQ(size, 3);
    CHECK(!sessions_tty_keys_find(k, STR("\x1b[Z"), &key, &size));
    // Replacing a key.
    sessions_tty_keys_add(k, STR("\x1b[A"), PLATFORM_KEYC_DOWN);
    CHECK(sessions_tty_keys_find(k, STR("\x1b[A"), &key, &size));
    CHECK_EQ(key, PLATFORM_KEYC_DOWN);
    sessions_tty_keys_destroy(alloc_heap(), k);
}

// A terminal described by the built-in table, its keys built with two user keys.
static struct sessions_tty *keyed(void) {
    struct sessions_tty *t = sessions_tty_create(alloc_heap(), 1);
    sessions_term_create_cells(&t->term, alloc_heap());
    t->has_term = true;
    struct sessions_client c = {.tty = t};
    const struct sessions_tty_user_key keys[] = {{0, STR("\x1b[99~")}, {1, STR("\x1b[9")}};
    sessions_tty_keys_build(&c, keys, 2);
    return t;
}

static int32_t next1(const struct sessions_tty *t, str buf, bool expired, platform_key_code *key, size_t *size) {
    return sessions_tty_keys_next1(t, STR("c"), buf, expired, key, size);
}

TEST(keys_are_looked_up_as_the_c_did) {
    struct sessions_tty *t = keyed();
    platform_key_code key;
    size_t size;
    const platform_key_code m = PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META;
    CHECK_EQ(next1(t, STR("\x1b[1;5A"), false, &key, &size), 0);
    CHECK_EQ(key, PLATFORM_KEYC_UP | PLATFORM_KEYC_CTRL);
    CHECK_EQ(size, 6);
    CHECK_EQ(next1(t, STR("\x1b[1;3D"), false, &key, &size), 0);
    CHECK_EQ(key, PLATFORM_KEYC_LEFT | m);
    CHECK_EQ(size, 6);
    CHECK_EQ(next1(t, STR("\x1b[200~"), false, &key, &size), 0);
    CHECK_EQ(key, PLATFORM_KEYC_PASTE_START | PLATFORM_KEYC_IMPLIED_META);
    CHECK_EQ(size, 6);
    CHECK_EQ(next1(t, STR("\x1b[99~"), false, &key, &size), 0);
    CHECK_EQ(key, PLATFORM_KEYC_USER);
    CHECK_EQ(size, 5);
    // A key that starts a longer one is partial until expired; a prefix that is no key is none
    // here (the reply parsers before it say partial for those).
    CHECK_EQ(next1(t, STR("\x1b[9"), false, &key, &size), 1);
    CHECK_EQ(next1(t, STR("\x1b[9"), true, &key, &size), 0);
    CHECK_EQ(key, PLATFORM_KEYC_USER + 1);
    CHECK_EQ(size, 3);
    CHECK_EQ(next1(t, STR("\x1b[1;"), false, &key, &size), -1);
    CHECK_EQ(next1(t, STR("\x1b"), false, &key, &size), -1);
    // UTF-8.
    CHECK_EQ(next1(t, STR("\xc3\xa9"), false, &key, &size), 0);
    CHECK_EQ(next1(t, STR("\xc3"), false, &key, &size), 1);
    CHECK_EQ(next1(t, STR("\xc3"), true, &key, &size), -1);
    CHECK_EQ(next1(t, STR("a"), false, &key, &size), -1);
    sessions_tty_destroy(t);
}

static enum sessions_tty_parse ext(const struct sessions_tty *t, str buf, size_t *size, platform_key_code *key) {
    *size = 0;
    return sessions_tty_keys_extended_key(t, STR("c"), buf, size, key);
}

TEST(extended_keys_take_their_modifiers) {
    struct sessions_tty *t = keyed();
    platform_key_code key;
    size_t size;
    CHECK_EQ(ext(t, STR("\x1b[97;5u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 7);
    CHECK_EQ(key, 'a' | PLATFORM_KEYC_CTRL);
    CHECK_EQ(ext(t, STR("\x1b[27u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 5);
    CHECK_EQ(key, 27);
    CHECK_EQ(ext(t, STR("\x1b[27;5;105~"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 11);
    CHECK_EQ(key, 'i' | PLATFORM_KEYC_CTRL);
    // Shift alone on a printable is lost; S-Tab is BTab.
    CHECK_EQ(ext(t, STR("\x1b[65;2u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 7);
    CHECK_EQ(key, 'A');
    CHECK_EQ(ext(t, STR("\x1b[9;2u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 6);
    CHECK_EQ(key, PLATFORM_KEYC_BTAB);
    // The kitty keypad, and a key with no name dropped.
    CHECK_EQ(ext(t, STR("\x1b[57414u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 8);
    CHECK_EQ(key, PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD);
    CHECK_EQ(ext(t, STR("\x1b[57376u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 8);
    CHECK_EQ(key, PLATFORM_KEYC_UNKNOWN);
    CHECK_EQ(ext(t, STR("\x1b[127u"), &size, &key), SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 6);
    CHECK_EQ(key, PLATFORM_KEYC_BSPACE);
    CHECK_EQ(ext(t, STR("\x1b[97;"), &size, &key), SESSIONS_TTY_PARSE_PARTIAL);
    CHECK_EQ(ext(t, STR("\x1b[97;u"), &size, &key), SESSIONS_TTY_PARSE_NO);
    CHECK_EQ(ext(t, STR("\x1bOA"), &size, &key), SESSIONS_TTY_PARSE_NO);
    sessions_tty_destroy(t);
}

TEST(replies_are_recognised_by_their_start) {
    CHECK(sessions_tty_keys_reply_start(STR("\x1b[?64;4c")));
    CHECK(sessions_tty_keys_reply_start(STR("\x1bP>|")));
    CHECK(sessions_tty_keys_reply_start(STR("\x1b[4;12;")));
    CHECK(!sessions_tty_keys_reply_start(STR("\x1b[4;12")));
    CHECK(!sessions_tty_keys_reply_start(STR("\x1b[1;5A")));
    struct sessions_tty *t = sessions_tty_create(alloc_heap(), 1);
    CHECK_EQ(sessions_tty_keys_reply_tail(t, STR("0t")), 0);
    sessions_tty_exchanged(t);
    CHECK_EQ(sessions_tty_keys_reply_tail(t, STR("0t")), 2);
    CHECK_EQ(sessions_tty_keys_reply_tail(t, STR("2\x1b\\x")), 3);
    CHECK_EQ(sessions_tty_keys_reply_tail(t, STR("hello")), 0);
    sessions_tty_destroy(t);
}

TEST(colours_and_bodies) {
    struct sessions_tty *t = sessions_tty_create(alloc_heap(), 1);
    int32_t fg = -1;
    int32_t bg = -1;
    size_t size = 0;
    t->flags |= SESSIONS_TTYF_WAITBG;
    CHECK_EQ(sessions_tty_keys_colours(t, STR(""), STR("\x1b]11;rgb:0000/0000/0000\x1b\\"), &fg, &bg, &size),
             SESSIONS_TTY_PARSE_YES);
    CHECK_EQ(size, 25);
    CHECK(bg != -1);
    CHECK_EQ(t->flags & SESSIONS_TTYF_WAITBG, 0);
    CHECK_EQ(sessions_tty_keys_colours(t, STR(""), STR("\x1b]11;rgb:00"), &fg, &bg, &size),
             SESSIONS_TTY_PARSE_PARTIAL);
    CHECK_EQ(sessions_tty_keys_colours(t, STR(""), STR("\x1b]12;x\x07"), &fg, &bg, &size), SESSIONS_TTY_PARSE_NO);
    // Cut short after its number: the Rust sliced past the end here.
    CHECK_EQ(sessions_tty_keys_colours(t, STR(""), STR("\x1b]10"), &fg, &bg, &size), SESSIONS_TTY_PARSE_PARTIAL);
    sessions_tty_destroy(t);
}

// The clipboard reply's base64, b64_pton into (len / 4) * 3 bytes as tty_keys_clipboard asks.
static bool clipboard_decode(str s, struct buf *out) {
    buf_clear(out);
    return sessions_base64_decode(s, (s.len / 4) * 3, out);
}

TEST(base64_as_b64_pton) {
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK(clipboard_decode(STR("aGVsbG8="), &out));
    CHECK_STR_EQ(buf_str(&out), STR("hello"));
    CHECK(clipboard_decode(STR("aGVs bG8h"), &out));
    CHECK_STR_EQ(buf_str(&out), STR("hello!"));
    CHECK(clipboard_decode(STR("aGk="), &out));
    CHECK_STR_EQ(buf_str(&out), STR("hi"));
    CHECK(!clipboard_decode(STR("aGl="), &out));
    CHECK(!clipboard_decode(STR("aGk"), &out));
    CHECK(!clipboard_decode(STR("a="), &out));
    CHECK(!clipboard_decode(STR("a*"), &out));
    buf_drop(&out);
}
