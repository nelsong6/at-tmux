// The session, client, buffer and message commands (the unit tests of commands/session.rs,
// client.rs, buffer.rs and message.rs, and mod.rs's registration test for them): their helpers
// checked against the C's readings, and the commands run by their entries, as the queue runs them,
// on a test world with no programs.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/server.h"

static struct lang_target *session_target(uint32_t s) {
    struct allocator *a = alloc_heap();
    struct lang_target *target = lang_new(a, &lang_target_desc);
    struct lang_session_id *id = lang_new(a, &lang_session_id_desc);
    id->id = s;
    lang_target_set_session(target, id);
    return target;
}

static struct lang_target *client_target(const char *name) {
    struct allocator *a = alloc_heap();
    struct lang_target *target = lang_new(a, &lang_target_desc);
    struct lang_client_id *id = lang_new(a, &lang_client_id_desc);
    id->name = lang_str_copy(a, str_from(name));
    lang_target_set_client(target, id);
    return target;
}

static struct lang_request *new_request(void) {
    return lang_new(alloc_heap(), &lang_request_desc);
}

// Runs a request (taken) by its entry, as cmdq_fire_command calls exec; the item, with what it
// gave, freed by the caller.
static struct sessions_item *run(struct sessions_core *core, const struct sessions_command_entry *entry,
                                 struct lang_request *request, enum sessions_cmd_result *result) {
    struct sessions_item *item = sessions_item_with_entry(core, entry, request);
    *result = entry->exec(core, item);
    return item;
}

// Whether the item gave exactly one error, this one; or nothing with want nullptr.
static bool gave_error(const struct sessions_item *item, const char *want) {
    if (want == nullptr) {
        return item->nout == 0;
    }
    return item->nout == 1 && item->out[0].kind == SESSIONS_OUT_ERROR &&
           str_eq(buf_str(&item->out[0].text), str_from(want));
}

// Runs a request and checks its result and the one error it gave (none for nullptr).
static void check_run(struct sessions_core *core, const struct sessions_command_entry *entry,
                      struct lang_request *request, enum sessions_cmd_result want, const char *error) {
    enum sessions_cmd_result result;
    struct sessions_item *item = run(core, entry, request, &result);
    CHECK(result == want);
    CHECK(gave_error(item, error));
    sessions_item_free(item);
}

// --- session (session.rs) -----------------------------------------------------------------------

static bool row_is(const uint32_t *start, uint32_t s, enum sessions_session_place place, uint32_t other,
                   bool after, const uint32_t *want) {
    uint32_t row[4];
    for (size_t i = 0; i < 4; i++) {
        row[i] = start[i];
    }
    sessions_session_reorder_row(row, 4, s, place, other, after);
    for (size_t i = 0; i < 4; i++) {
        if (row[i] != want[i]) {
            return false;
        }
    }
    return true;
}

TEST(reorder_moves_a_session_as_the_c_does) {
    const uint32_t row[4] = {1, 2, 3, 4};
    CHECK(row_is(row, 3, SESSIONS_SESSION_PLACE_FRONT, 0, false, (const uint32_t[]){3, 1, 2, 4}));
    CHECK(row_is(row, 3, SESSIONS_SESSION_PLACE_BACK, 0, false, (const uint32_t[]){1, 2, 4, 3}));
    CHECK(row_is(row, 3, SESSIONS_SESSION_PLACE_FORWARD, 0, false, (const uint32_t[]){1, 3, 2, 4}));
    CHECK(row_is(row, 3, SESSIONS_SESSION_PLACE_BACKWARD, 0, false, (const uint32_t[]){1, 2, 4, 3}));
    // Already first or last: forward and backward stay.
    CHECK(row_is(row, 1, SESSIONS_SESSION_PLACE_FORWARD, 0, false, row));
    CHECK(row_is(row, 4, SESSIONS_SESSION_PLACE_BACKWARD, 0, false, row));
    // Before or after another.
    CHECK(row_is(row, 3, SESSIONS_SESSION_PLACE_AT, 1, false, (const uint32_t[]){3, 1, 2, 4}));
    CHECK(row_is(row, 3, SESSIONS_SESSION_PLACE_AT, 1, true, (const uint32_t[]){1, 3, 2, 4}));
    CHECK(row_is(row, 1, SESSIONS_SESSION_PLACE_AT, 4, true, (const uint32_t[]){2, 3, 4, 1}));
    CHECK(row_is(row, 4, SESSIONS_SESSION_PLACE_AT, 2, false, (const uint32_t[]){1, 4, 2, 3}));
}

TEST(places_by_name) {
    enum sessions_session_place place;
    CHECK(sessions_session_place_from_name(STR("front"), &place));
    CHECK(place == SESSIONS_SESSION_PLACE_FRONT);
    CHECK(sessions_session_place_from_name(STR("backward"), &place));
    CHECK(place == SESSIONS_SESSION_PLACE_BACKWARD);
    CHECK(!sessions_session_place_from_name(STR("Front"), &place));
    CHECK(!sessions_session_place_from_name(STR("up"), &place));
}

// The menu item's typed reorder, or nullptr.
static const struct lang_session_reorder *reorder_of(const struct lang_menu_item *mi) {
    if (mi->action == nullptr || mi->action->action_case != lang_action_is_request) {
        return nullptr;
    }
    const struct lang_request *r = lang_action_get_request(mi->action);
    return r == nullptr ? nullptr : lang_request_get_session_reorder(r);
}

TEST(the_reorder_menu_runs_typed_reorders) {
    struct allocator *a = alloc_heap();
    struct lang_target *source = sessions_session_target(a, 7);
    struct lang_menu_open *menu = sessions_session_reorder_menu(a, source);
    lang_free(a, &lang_target_desc, source);
    CHECK(menu->has_title);
    CHECK_STR_EQ(menu->title, STR(" reorder session "));
    CHECK_EQ(menu->items.len, 4);
    const char *const keys[4] = {"f", "w", "s", "b"};
    for (size_t i = 0; i < 4; i++) {
        CHECK_STR_EQ(menu->items.items[i].key, str_from(keys[i]));
    }
    const struct lang_session_reorder *r = reorder_of(&menu->items.items[2]);
    CHECK(r != nullptr);
    CHECK(r->has_place);
    CHECK_STR_EQ(r->place, STR("backward"));
    struct buf text;
    buf_init(&text, a);
    CHECK(sessions_find_target_text(r->source, &text));
    CHECK_STR_EQ(buf_str(&text), STR("$7"));
    buf_drop(&text);
    lang_free(a, &lang_menu_open_desc, menu);

    menu = sessions_session_reorder_menu(a, nullptr);
    for (size_t i = 0; i < menu->items.len; i++) {
        r = reorder_of(&menu->items.items[i]);
        CHECK(r != nullptr && r->source == nullptr);
    }
    lang_free(a, &lang_menu_open_desc, menu);
}

static void size_is(const char *value, bool has_client, uint32_t client, const char *what, uint32_t want) {
    uint32_t out;
    struct error err;
    CHECK(sessions_session_size_flag(str_from(value), has_client, client, 80, what, &out, &err) == status_ok);
    CHECK_EQ(out, want);
}

static void size_fails(const char *value, const char *what, const char *want) {
    uint32_t out;
    struct error err;
    CHECK(sessions_session_size_flag(str_from(value), false, 0, 80, what, &out, &err) == status_failed);
    CHECK_STR_EQ(error_text(&err), str_from(want));
}

TEST(sizes_read_as_the_c_reads_them) {
    size_is("-", true, 120, "width", 120);
    size_is("-", false, 0, "width", 80);
    size_is("100", false, 0, "width", 100);
    size_fails("0", "width", "width too small");
    size_fails("70000", "height", "height too large");
    size_fails("x", "width", "width invalid");
    uint32_t x;
    uint32_t y;
    CHECK(sessions_session_parse_size(STR("80x24"), &x, &y));
    CHECK(x == 80 && y == 24);
    CHECK(!sessions_session_parse_size(STR("80x"), &x, &y));
    CHECK(sessions_session_parse_size(STR("200x50junk"), &x, &y));
    CHECK(x == 200 && y == 50);
}

TEST(statuses_and_their_values) {
    const char *value;
    CHECK(sessions_session_status_value(lang_work_status_working, &value));
    CHECK_STR_EQ(str_from(value), STR("working"));
    CHECK(sessions_session_status_value(lang_work_status_attention, &value));
    CHECK_STR_EQ(str_from(value), STR("attention"));
    CHECK(sessions_session_status_value(lang_work_status_done, &value));
    CHECK(value == nullptr);
    CHECK(!sessions_session_status_value(lang_work_status_none, &value));
}

TEST(an_unknown_status_is_refused_with_the_c_words) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "a", 1);
    world_tab(core, s, 1, 1, "w", 1, 1);
    struct lang_request *r = new_request();
    struct lang_session_set_status *m = lang_new(alloc_heap(), &lang_session_set_status_desc);
    m->target = session_target(0);
    m->status = lang_work_status_none;
    lang_request_set_session_set_status(r, m);
    check_run(core, &sessions_cmd_session_set_status, r, SESSIONS_CMD_ERROR,
              "unknown status none: working, waiting, attention or done");
    sessions_core_drop(core);
}

// --- client (client.rs) -------------------------------------------------------------------------

static void kind_is(const char *text, enum sessions_target_kind want_kind, uint32_t want_flags) {
    str t = text == nullptr ? STR("") : str_from(text);
    enum sessions_target_kind kind;
    uint32_t flags;
    sessions_commands_switch_kind(text == nullptr ? nullptr : &t, &kind, &flags);
    CHECK(kind == want_kind);
    CHECK_EQ(flags, want_flags);
}

TEST(switch_finds_a_pane_only_when_the_text_names_one) {
    kind_is(nullptr, SESSIONS_TARGET_SESSION, SESSIONS_FIND_PREFER_UNATTACHED);
    kind_is("work", SESSIONS_TARGET_SESSION, SESSIONS_FIND_PREFER_UNATTACHED);
    kind_is("work:2", SESSIONS_TARGET_PANE, 0);
    kind_is("%3", SESSIONS_TARGET_PANE, 0);
    kind_is("=", SESSIONS_TARGET_PANE, 0);
    kind_is("=work", SESSIONS_TARGET_SESSION, SESSIONS_FIND_PREFER_UNATTACHED);
}

TEST(a_pane_report_names_its_pane) {
    uint32_t pane;
    str report;
    CHECK(sessions_commands_pane_report(STR("%3:rgb:00/00/00"), &pane, &report));
    CHECK_EQ(pane, 3);
    CHECK_STR_EQ(report, STR("rgb:00/00/00"));
    CHECK(!sessions_commands_pane_report(STR("%3"), &pane, &report));
    CHECK(!sessions_commands_pane_report(STR("3:x"), &pane, &report));
    CHECK(!sessions_commands_pane_report(STR("%x:y"), &pane, &report));
    CHECK(sessions_commands_pane_report(STR("%12abc:y"), &pane, &report));
    CHECK_EQ(pane, 12);
    CHECK_STR_EQ(report, STR("y"));
}

TEST(panning_stops_at_the_edges) {
    uint32_t ox = 5;
    uint32_t oy = 5;
    sessions_commands_pan_move(&ox, &oy, 100, 50, 80, 40, 'L', 3);
    CHECK_EQ(ox, 2);
    sessions_commands_pan_move(&ox, &oy, 100, 50, 80, 40, 'L', 3);
    CHECK_EQ(ox, 0);
    sessions_commands_pan_move(&ox, &oy, 100, 50, 80, 40, 'R', 50);
    CHECK_EQ(ox, 20);
    sessions_commands_pan_move(&ox, &oy, 100, 50, 80, 40, 'D', 1);
    CHECK_EQ(oy, 6);
    sessions_commands_pan_move(&ox, &oy, 100, 50, 80, 40, 'D', 100);
    CHECK_EQ(oy, 10);
    sessions_commands_pan_move(&ox, &oy, 100, 50, 80, 40, 'U', 100);
    CHECK_EQ(oy, 0);
}

TEST(refresh_refuses_a_control_clients_requests) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "a", 1);
    world_tab(core, s, 1, 1, "w", 1, 1);
    uint32_t c = sessions_client_create(core, nullptr);
    struct sessions_client *cl = sessions_core_client(core, c);
    buf_clear(&cl->name);
    buf_put(&cl->name, STR("c0"));
    cl->has_session = true;
    cl->session = s;
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_client_refresh *m = lang_new(a, &lang_client_refresh_desc);
    m->has_size = true;
    m->size = lang_str_copy(a, STR("80x24"));
    m->target = client_target("c0");
    lang_request_set_client_refresh(r, m);
    check_run(core, &sessions_cmd_client_refresh, r, SESSIONS_CMD_ERROR, "not a control client");
    sessions_core_drop(core);
}

// --- buffer (buffer.rs) -------------------------------------------------------------------------

static void paste_is(str data, str separator, bool bracket, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_commands_paste_bytes(data, separator, bracket, &out);
    CHECK_STR_EQ(buf_str(&out), want);
    buf_drop(&out);
}

TEST(a_paste_ends_lines_with_the_separator) {
    paste_is(STR("a\nb\nc"), STR("\r"), false, STR("a\rb\rc"));
    paste_is(STR("a\nb\n"), STR("\r"), false, STR("a\rb\r"));
    paste_is(STR("one"), STR("\r"), true, STR("\x1b[200~one\x1b[201~"));
    paste_is(STR("x\ny"), STR("--"), false, STR("x--y"));
    paste_is(STR(""), STR("\r"), false, STR(""));
}

static struct lang_request *delete_request(const char *name) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_buffer_delete *m = lang_new(a, &lang_buffer_delete_desc);
    m->has_buffer = name != nullptr;
    if (name != nullptr) {
        m->buffer = lang_str_copy(a, str_from(name));
    }
    lang_request_set_buffer_delete(r, m);
    return r;
}

static struct lang_request *show_request(const char *name) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_buffer_show *m = lang_new(a, &lang_buffer_show_desc);
    m->has_buffer = name != nullptr;
    if (name != nullptr) {
        m->buffer = lang_str_copy(a, str_from(name));
    }
    lang_request_set_buffer_show(r, m);
    return r;
}

TEST(delete_and_rename_name_what_is_missing) {
    struct sessions_core *core = world_core();
    check_run(core, &sessions_cmd_buffer_delete, delete_request("x"), SESSIONS_CMD_ERROR, "unknown buffer: x");
    check_run(core, &sessions_cmd_buffer_delete, delete_request(nullptr), SESSIONS_CMD_ERROR, "no buffer");
    check_run(core, &sessions_cmd_buffer_save, show_request(nullptr), SESSIONS_CMD_ERROR, "no buffers");
    check_run(core, &sessions_cmd_buffer_show, show_request("y"), SESSIONS_CMD_ERROR, "no buffer y");
    sessions_core_drop(core);
}

static struct lang_request *set_request(const char *data) {
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_buffer_set *m = lang_new(a, &lang_buffer_set_desc);
    m->has_data = data != nullptr;
    if (data != nullptr) {
        m->data = lang_str_copy(a, str_from(data));
    }
    lang_request_set_buffer_set(r, m);
    return r;
}

TEST(set_needs_data_and_empty_data_does_nothing) {
    struct sessions_core *core = world_core();
    check_run(core, &sessions_cmd_buffer_set, set_request(nullptr), SESSIONS_CMD_ERROR, "no data specified");
    check_run(core, &sessions_cmd_buffer_set, set_request(""), SESSIONS_CMD_NORMAL, nullptr);
    CHECK_EQ(sessions_paste_count(core->buffers), 0);
    sessions_core_drop(core);
}

// --- message (message.rs) -----------------------------------------------------------------------

TEST(a_format_and_text_together_are_refused) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "a", 1);
    world_tab(core, s, 1, 1, "w", 1, 1);
    struct allocator *a = alloc_heap();
    struct lang_request *r = new_request();
    struct lang_message_show *m = lang_new(a, &lang_message_show_desc);
    m->text = lang_str_copy(a, STR("x"));
    m->has_format = true;
    m->format = lang_str_copy(a, STR("y"));
    lang_request_set_message_show(r, m);
    check_run(core, &sessions_cmd_message_show, r, SESSIONS_CMD_ERROR, "only one of -F or argument must be given");
    sessions_core_drop(core);
}

// A tool's caller as requests' caller facts would name it.
static enum sessions_caller_pane_kind caller_kind;
static struct sessions_caller_pane caller_is(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    return (struct sessions_caller_pane){.kind = caller_kind};
}

// The answer a tool, client 7, gets to a query of {caller}'s pane id (taken by the queue).
static const struct lang_answer *caller_query(struct sessions_core *core) {
    struct allocator *a = alloc_heap();
    struct lang_caller caller = {0};
    struct lang_target target = {0};
    lang_target_set_caller(&target, &caller);
    struct lang_field_ref field = {.field.known = lang_field_pane_id, .field_case = lang_field_ref_is_known};
    struct lang_query q = {.target = &target, .fields = {.items = &field, .len = 1}};
    struct lang_request *r = new_request();
    lang_request_set_query(r, lang_copy(a, &lang_query_desc, &q));
    struct sessions_item *item = sessions_item_with_entry(core, &sessions_cmd_message_show, r);
    uint32_t client = 7;
    struct sessions_origin o = {.has_answer = true, .answer = 1};
    sessions_queue_append_with(core, nullptr, &client, &o, &item, 1);
    sessions_queue_run(core);
    return core->queue->nanswered == 1 ? core->queue->answered[0].answer : nullptr;
}

// A tool in this world but in no pane (a program a role start ran) is answered a record with no
// pane, not the current pane's; one not in this world is told its caller isn't found.
TEST(a_caller_in_no_pane_has_no_pane_and_one_not_here_is_not_found) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "a", 1);
    world_tab(core, s, 1, 1, "w", 1, 1);
    core->registry->caller_pane = caller_is;

    caller_kind = SESSIONS_CALLER_NO_PANE;
    const struct lang_answer *answer = caller_query(core);
    CHECK(answer != nullptr && answer->answer_case == lang_answer_is_record);
    bool has_pane = false;
    const struct lang_record *got = answer == nullptr ? nullptr : lang_answer_get_record(answer);
    for (size_t i = 0; got != nullptr && i < got->values.len; i++) {
        const struct lang_value *v = got->values.items[i].value;
        has_pane = has_pane || (v != nullptr && lang_value_get_pane(v) != nullptr);
    }
    CHECK(!has_pane);

    caller_kind = SESSIONS_CALLER_NOT_HERE;
    sessions_queue_clear_undelivered(core->queue);
    answer = caller_query(core);
    CHECK(answer != nullptr && answer->answer_case == lang_answer_is_error);
    CHECK(answer != nullptr && lang_answer_get_error(answer)->kind == lang_error_not_found);
    sessions_core_drop(core);
}

// --- Registration (mod.rs) ----------------------------------------------------------------------

// Whether s7b registers a language command: every session, client, buffer and message command but
// choose (the choose screens aren't ported), session close and copy-name (s7a's) and session
// system (the roles'); tab set-status; and ix lock.
static bool s7b_wants(str name) {
    if (str_ends_with(name, STR(" choose")) || str_eq(name, STR("session close")) ||
        str_eq(name, STR("session copy-name")) || str_eq(name, STR("session system"))) {
        return false;
    }
    if (str_eq(name, STR("tab set-status")) || str_eq(name, STR("ix lock")) || str_eq(name, STR("menu open")) ||
        str_eq(name, STR("popup open")) || str_eq(name, STR("picker open")) || str_eq(name, STR("palette open"))) {
        return true;
    }
    return str_starts_with(name, STR("session ")) || str_starts_with(name, STR("client ")) ||
           str_starts_with(name, STR("buffer ")) || str_starts_with(name, STR("message "));
}

TEST(s7b_registers_the_languages_chunk_15_commands) {
    struct allocator *a = alloc_heap();
    struct sessions_registry r;
    sessions_registry_init(&r, a);
    struct error err;
    CHECK(sessions_commands_register_s7b(&r, &err) == status_ok);
    size_t wanted = 0;
    struct buf have;
    buf_init(&have, a);
    for (size_t i = 0; i < lang_command_count; i++) {
        str name = str_from(lang_commands[i].name);
        if (!s7b_wants(name)) {
            continue;
        }
        wanted++;
        bool found = false;
        for (size_t k = 0; k < r.commands.len && !found; k++) {
            const struct sessions_command_entry *e = r.commands.items[k];
            buf_clear(&have);
            buf_format(&have, "%s %s", e->noun, e->verb);
            if (str_eq(buf_str(&have), name)) {
                found = true;
                // Each with the language's usage.
                CHECK_STR_EQ(str_from(e->usage), str_from(lang_commands[i].usage));
            }
        }
        CHECK(found);
    }
    buf_drop(&have);
    CHECK_EQ(r.commands.len, wanted);
    sessions_registry_drop(&r);
}
