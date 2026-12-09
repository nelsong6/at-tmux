// What the ported chunks call of the ones not ported yet: each stub has its real signature and
// faults naming its chunk. A chunk that ports one deletes its stub here.
#include "sessions/command.h"
#include "sessions/format.h"
#include "sessions/objects.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

// --- Chunk 4: the objects, layout and sizes --------------------------------------------------------

void sessions_session_free(struct sessions_core *core, struct sessions_session *s) {
    (void)core;
    (void)s;
    fault("sessions_session_free: unported (chunk 4)");
}

void sessions_tab_free(struct sessions_core *core, struct sessions_tab *t) {
    (void)core;
    (void)t;
    fault("sessions_tab_free: unported (chunk 4)");
}

void sessions_pane_free(struct sessions_core *core, struct sessions_pane *p) {
    (void)core;
    (void)p;
    fault("sessions_pane_free: unported (chunk 4)");
}

struct sessions_options *sessions_session_options(struct sessions_session *s) {
    (void)s;
    fault("sessions_session_options: unported (chunk 4)");
}

struct sessions_options *sessions_tab_options(struct sessions_tab *t) {
    (void)t;
    fault("sessions_tab_options: unported (chunk 4)");
}

struct sessions_options *sessions_pane_options(struct sessions_pane *p) {
    (void)p;
    fault("sessions_pane_options: unported (chunk 4)");
}

uint32_t sessions_pane_tab_id(const struct sessions_pane *p) {
    (void)p;
    fault("sessions_pane_tab_id: unported (chunk 4)");
}

bool sessions_session_current_tab(const struct sessions_session *s, uint32_t *tab) {
    (void)s;
    (void)tab;
    fault("sessions_session_current_tab: unported (chunk 4)");
}

bool sessions_tab_active_pane(const struct sessions_tab *t, uint32_t *pane) {
    (void)t;
    (void)pane;
    fault("sessions_tab_active_pane: unported (chunk 4)");
}

void sessions_pane_add_flags(struct sessions_pane *p, uint32_t flags) {
    (void)p;
    (void)flags;
    fault("sessions_pane_add_flags: unported (chunk 4)");
}

bool sessions_pane_has_modes(const struct sessions_pane *p) {
    (void)p;
    fault("sessions_pane_has_modes: unported (chunk 4)");
}

struct sessions_colour_palette *sessions_pane_palette(struct sessions_pane *p) {
    (void)p;
    fault("sessions_pane_palette: unported (chunk 4)");
}

struct sessions_screen *sessions_pane_base(struct sessions_pane *p) {
    (void)p;
    fault("sessions_pane_base: unported (chunk 4)");
}

void sessions_pane_default_cursor(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_pane_default_cursor: unported (chunk 4)");
}

void sessions_tab_set_fill_character(struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
    fault("sessions_tab_set_fill_character: unported (chunk 4)");
}

void sessions_layout_fix_panes(struct sessions_core *core, uint32_t tab, const uint32_t *skip) {
    (void)core;
    (void)tab;
    (void)skip;
    fault("sessions_layout_fix_panes: unported (chunk 4)");
}

void sessions_session_update_history(struct sessions_core *core, uint32_t session) {
    (void)core;
    (void)session;
    fault("sessions_session_update_history: unported (chunk 4)");
}

void sessions_resize_recalculate_sizes(struct sessions_core *core) {
    (void)core;
    fault("sessions_resize_recalculate_sizes: unported (chunk 4)");
}

// --- Chunk 5: needs and alerts ---------------------------------------------------------------------

void sessions_needs_window_status_seen(struct sessions_core *core) {
    (void)core;
    fault("sessions_needs_window_status_seen: unported (chunk 5)");
}

void sessions_needs_pane_style_from_options(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_needs_pane_style_from_options: unported (chunk 5)");
}

void sessions_alerts_reset_all(struct sessions_core *core) {
    (void)core;
    fault("sessions_alerts_reset_all: unported (chunk 5)");
}

// --- Chunk 6: commands, the queue, targets and the parser ------------------------------------------

struct sessions_item *sessions_item_error_item(struct sessions_core *core, str error) {
    (void)core;
    (void)error;
    fault("sessions_item_error_item: unported (chunk 6)");
}

void sessions_queue_insert_items_after(struct sessions_core *core, const struct sessions_item *after,
                                       struct sessions_item **items, size_t count) {
    (void)core;
    (void)after;
    (void)items;
    (void)count;
    fault("sessions_queue_insert_items_after: unported (chunk 6)");
}

void sessions_queue_append_with(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                struct sessions_origin *origin, struct sessions_item **items, size_t count) {
    (void)core;
    (void)queue;
    (void)client;
    (void)origin;
    (void)items;
    (void)count;
    fault("sessions_queue_append_with: unported (chunk 6)");
}

void sessions_queue_insert_after_with(struct sessions_core *core, const struct sessions_item *after,
                                      struct sessions_origin *origin, struct sessions_actions *actions) {
    (void)core;
    (void)after;
    (void)origin;
    (void)actions;
    fault("sessions_queue_insert_after_with: unported (chunk 6)");
}

void sessions_queue_run_actions_on(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                   struct sessions_origin *origin, struct sessions_actions *actions) {
    (void)core;
    (void)queue;
    (void)client;
    (void)origin;
    (void)actions;
    fault("sessions_queue_run_actions_on: unported (chunk 6)");
}

bool sessions_find_best_client(const struct sessions_core *core, const uint32_t *session, uint32_t *client) {
    (void)core;
    (void)session;
    (void)client;
    fault("sessions_find_best_client: unported (chunk 6)");
}

STATUS enum status sessions_parse_config_to_requests(struct allocator *a, str text, struct lang_request ***out,
                                                     size_t *count, struct error *err) {
    (void)a;
    (void)text;
    (void)out;
    (void)count;
    (void)err;
    fault("sessions_parse_config_to_requests: unported (chunk 6)");
}

// --- Chunk 7: formats ------------------------------------------------------------------------------

void sessions_format_tree_expand(const struct sessions_format_tree *ft, str fmt, struct buf *out) {
    (void)ft;
    (void)fmt;
    (void)out;
    fault("sessions_format_tree_expand: unported (chunk 7)");
}

// --- Chunk 9: the log ------------------------------------------------------------------------------

void sessions_log_fatalx(str text) {
    fault("sessions_log_fatalx: unported (chunk 9): %.*s", (int)text.len, text.ptr);
}

void sessions_log_debug(const char *format, ...) {
    (void)format;
    fault("sessions_log_debug: unported (chunk 9)");
}

// --- Chunk 10: clients and the server's functions --------------------------------------------------

void sessions_client_free(struct sessions_core *core, struct sessions_client *c) {
    (void)core;
    (void)c;
    fault("sessions_client_free: unported (chunk 10)");
}

uint64_t sessions_client_flags(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_flags: unported (chunk 10)");
}

uint32_t sessions_client_pid(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_pid: unported (chunk 10)");
}

void sessions_client_add_flags(struct sessions_client *c, uint64_t flags) {
    (void)c;
    (void)flags;
    fault("sessions_client_add_flags: unported (chunk 10)");
}

str sessions_client_key_table(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_key_table: unported (chunk 10)");
}

bool sessions_client_has_overlay(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_has_overlay: unported (chunk 10)");
}

bool sessions_client_session(const struct sessions_client *c, uint32_t *session) {
    (void)c;
    (void)session;
    fault("sessions_client_session: unported (chunk 10)");
}

bool sessions_client_tty_opened(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_tty_opened: unported (chunk 10)");
}

void sessions_client_set_key_table(struct sessions_core *core, uint32_t client, const str *name) {
    (void)core;
    (void)client;
    (void)name;
    fault("sessions_client_set_key_table: unported (chunk 10)");
}

void sessions_server_redraw_client(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_server_redraw_client: unported (chunk 10)");
}

// --- Chunk 11: the terminal ------------------------------------------------------------------------

void sessions_tty_update_term(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_update_term: unported (chunk 11)");
}

void sessions_tty_update_extended_keys(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_update_extended_keys: unported (chunk 11)");
}

void sessions_tty_keys_build(struct sessions_client *c, const struct sessions_tty_user_key *keys, size_t count) {
    (void)c;
    (void)keys;
    (void)count;
    fault("sessions_tty_keys_build: unported (chunk 11)");
}

bool sessions_tty_window_pane_styles_changed(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_tty_window_pane_styles_changed: unported (chunk 11)");
}

// --- Chunk 12: the status line ---------------------------------------------------------------------

void sessions_status_timer_start_all(struct sessions_core *core) {
    (void)core;
    fault("sessions_status_timer_start_all: unported (chunk 12)");
}

void sessions_status_update_cache(struct sessions_core *core, uint32_t session) {
    (void)core;
    (void)session;
    fault("sessions_status_update_cache: unported (chunk 12)");
}
