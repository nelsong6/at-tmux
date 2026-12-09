// What the ported chunks call of the ones not ported yet: each stub has its real signature and
// names its chunk. Most fault; those in the empty world answer as a world with nothing in it. A
// chunk that ports one deletes its stub here.
#include "sessions/command.h"
#include "sessions/format.h"
#include "sessions/input.h"
#include "sessions/job.h"
#include "sessions/objects.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

// --- The empty world ----------------------------------------------------------------------------
//
// What the objects (chunks 4 and 5) reach of later chunks answers as a world with no clients, no
// hooks, no queue, no log and nothing to tell (ORD-253's amendment to rule 3). Each names the chunk
// that ports it.

// Chunk 6: no target is found from nothing.
void sessions_find_from_nothing(const struct sessions_core *core, struct sessions_found *out) {
    (void)core;
    *out = (struct sessions_found){0};
}

// Chunk 6: no target is found for a tab.
void sessions_find_from_tab(const struct sessions_core *core, uint32_t tab, struct sessions_found *out) {
    (void)core;
    (void)tab;
    *out = (struct sessions_found){0};
}

// Chunk 6: no target is found for a pane.
void sessions_find_from_pane(const struct sessions_core *core, uint32_t pane, struct sessions_found *out) {
    (void)core;
    (void)pane;
    *out = (struct sessions_found){0};
}

// Chunk 6: no command is running.
bool sessions_queue_running_without_hooks(const struct sessions_core *core) {
    (void)core;
    return false;
}

// Chunk 6: no queue runs hooks.
void sessions_queue_hook(struct sessions_core *core, str name, const struct sessions_found *target) {
    (void)core;
    (void)name;
    (void)target;
}


// Chunk 9: no log is open.
void sessions_log_debug(const char *format, ...) {
    (void)format;
}

// Chunk 9: no pane is marked.
bool sessions_server_check_marked(const struct sessions_core *core) {
    (void)core;
    return false;
}

// Chunk 9: no pane is marked.
bool sessions_server_marked_winlink(const struct sessions_core *core, uint32_t *session, uint32_t *idx) {
    (void)core;
    (void)session;
    (void)idx;
    return false;
}

// Chunk 9: no pane is marked.
bool sessions_server_marked_pane(const struct sessions_core *core, uint32_t *pane) {
    (void)core;
    (void)pane;
    return false;
}

// Chunk 9: no pane is marked, so none moves.
void sessions_server_set_marked_winlink(struct sessions_core *core, uint32_t session, uint32_t idx) {
    (void)core;
    (void)session;
    (void)idx;
}

// Chunk 10: no client shows a status line.
void sessions_server_status_session(struct sessions_core *core, uint32_t session) {
    (void)core;
    (void)session;
}

// Chunk 11: no client views the tab.
void sessions_tty_update_window_offset(struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
}

// Chunk 12: no status line caches anything.
void sessions_status_update_cache(struct sessions_core *core, uint32_t session) {
    (void)core;
    (void)session;
}

// Chunk 12: no sessions row is drawn.
void sessions_status_sessions_changed(struct sessions_core *core) {
    (void)core;
}

// Chunk 14: no new-window -W waits.
void sessions_new_tab_draw_end(struct sessions_core *core, uint32_t pane, const char *why) {
    (void)core;
    (void)pane;
    (void)why;
}

// Chunk 17: no session set is kept.
void sessions_restore_set_closed(struct sessions_core *core) {
    (void)core;
}

// Chunk 17: no session set is kept.
void sessions_restore_set_tab_destroyed(struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
}

// Chunk 17: no move is under way.
bool sessions_restore_handing_over(const struct sessions_core *core) {
    (void)core;
    return false;
}

// Chunk 17: no session set is kept.
void sessions_restore_set_changed(struct sessions_core *core) {
    (void)core;
}

// Chunk 15: no client sees a window bar.
void sessions_needs_window_status_seen(struct sessions_core *core) {
    (void)core;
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

void sessions_item_target(const struct sessions_item *item, struct sessions_found *out) {
    (void)item;
    (void)out;
    fault("sessions_item_target: unported (chunk 6)");
}

bool sessions_item_client(const struct sessions_item *item, uint32_t *client) {
    (void)item;
    (void)client;
    fault("sessions_item_client: unported (chunk 6)");
}

void sessions_queue_insert_actions_after(struct sessions_core *core, const struct sessions_item *item,
                                         struct sessions_actions *actions) {
    (void)core;
    (void)item;
    (void)actions;
    fault("sessions_queue_insert_actions_after: unported (chunk 6)");
}

void sessions_find_from_client(const struct sessions_core *core, uint32_t client, struct sessions_found *out) {
    (void)core;
    (void)client;
    (void)out;
    fault("sessions_find_from_client: unported (chunk 6)");
}

void sessions_stringify_argv(const str *argv, size_t argc, struct buf *out) {
    (void)argv;
    (void)argc;
    (void)out;
    fault("sessions_stringify_argv: unported (chunk 6)");
}

// --- Chunk 7: formats ------------------------------------------------------------------------------

void sessions_format_tree_expand(const struct sessions_format_tree *ft, str fmt, struct buf *out) {
    (void)ft;
    (void)fmt;
    (void)out;
    fault("sessions_format_tree_expand: unported (chunk 7)");
}

void sessions_format_expand_context(struct sessions_core *core, const uint32_t *client, const uint32_t *session,
                                    const uint32_t *tab, const uint32_t *pane, str fmt, struct buf *out) {
    (void)core;
    (void)client;
    (void)session;
    (void)tab;
    (void)pane;
    (void)fmt;
    (void)out;
    fault("sessions_format_expand_context: unported (chunk 7)");
}

// --- Chunk 8: input ---------------------------------------------------------------------------------

void sessions_input_parser_free(struct allocator *a, struct sessions_input_parser *parser) {
    (void)a;
    (void)parser;
    fault("sessions_input_parser_free: unported (chunk 8)");
}

void sessions_input_parse(struct sessions_core *core, uint32_t pane, str data) {
    (void)core;
    (void)pane;
    (void)data;
    fault("sessions_input_parse: unported (chunk 8)");
}

STATUS enum status sessions_input_key_pane(struct sessions_core *core, uint32_t pane, platform_key_code key,
                                           const struct sessions_mouse *mouse) {
    (void)core;
    (void)pane;
    (void)key;
    (void)mouse;
    fault("sessions_input_key_pane: unported (chunk 8)");
}

struct sessions_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_input_parser_new: unported (chunk 8)");
}

void sessions_input_pane_puts_bottom(struct sessions_core *core, uint32_t pane, str text) {
    (void)core;
    (void)pane;
    (void)text;
    fault("sessions_input_pane_puts_bottom: unported (chunk 8)");
}

// --- Chunk 9: the log ------------------------------------------------------------------------------

void sessions_log_fatalx(str text) {
    fault("sessions_log_fatalx: unported (chunk 9): %.*s", (int)text.len, text.ptr);
}

void sessions_server_clear_marked(struct sessions_core *core) {
    (void)core;
    fault("sessions_server_clear_marked: unported (chunk 9)");
}

str sessions_socket_path(const struct sessions_core *core) {
    (void)core;
    fault("sessions_socket_path: unported (chunk 9)");
}

str sessions_version(void) {
    fault("sessions_version: unported (chunk 9)");
}

STATUS enum status sessions_needs_pane_read_client_stdin(struct sessions_core *core, uint32_t pane,
                                                         struct sessions_item *item, bool *reading,
                                                         struct error *err) {
    (void)core;
    (void)pane;
    (void)item;
    (void)reading;
    (void)err;
    fault("sessions_needs_pane_read_client_stdin: unported (chunk 9)");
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

int32_t sessions_client_tty_bg(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_tty_bg: unported (chunk 10)");
}

int32_t sessions_client_tty_fg(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_tty_fg: unported (chunk 10)");
}

enum sessions_theme sessions_client_theme(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_theme: unported (chunk 10)");
}

bool sessions_client_cell_wait(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_cell_wait: unported (chunk 10)");
}

void sessions_client_tty_size(const struct sessions_client *c, uint32_t *sx, uint32_t *sy, uint32_t *xpixel,
                              uint32_t *ypixel) {
    (void)c;
    (void)sx;
    (void)sy;
    (void)xpixel;
    (void)ypixel;
    fault("sessions_client_tty_size: unported (chunk 10)");
}

bool sessions_client_tab_size(const struct sessions_client *c, uint32_t tab, uint32_t *sx, uint32_t *sy) {
    (void)c;
    (void)tab;
    (void)sx;
    (void)sy;
    fault("sessions_client_tab_size: unported (chunk 10)");
}

void sessions_client_set_status_off(struct sessions_client *c, bool off) {
    (void)c;
    (void)off;
    fault("sessions_client_set_status_off: unported (chunk 10)");
}

struct sessions_client_sort_key sessions_client_sort_key(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_sort_key: unported (chunk 10)");
}

void sessions_server_lock_session(struct sessions_core *core, uint32_t session) {
    (void)core;
    (void)session;
    fault("sessions_server_lock_session: unported (chunk 10)");
}

void sessions_server_redraw_window(struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
    fault("sessions_server_redraw_window: unported (chunk 10)");
}

void sessions_server_redraw_window_borders(struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
    fault("sessions_server_redraw_window_borders: unported (chunk 10)");
}

void sessions_server_status_window(struct sessions_core *core, uint32_t tab) {
    (void)core;
    (void)tab;
    fault("sessions_server_status_window: unported (chunk 10)");
}

void sessions_server_destroy_pane(struct sessions_core *core, uint32_t pane, bool notify) {
    (void)core;
    (void)pane;
    (void)notify;
    fault("sessions_server_destroy_pane: unported (chunk 10)");
}

void sessions_client_cwd(const struct sessions_core *core, const uint32_t *client, const uint32_t *session,
                         struct buf *out) {
    (void)core;
    (void)client;
    (void)session;
    (void)out;
    fault("sessions_client_cwd: unported (chunk 10)");
}

bool sessions_client_name(const struct sessions_core *core, uint32_t client, struct buf *out) {
    (void)core;
    (void)client;
    (void)out;
    fault("sessions_client_name: unported (chunk 10)");
}

void sessions_server_client_remove_pane(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_server_client_remove_pane: unported (chunk 10)");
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

void sessions_tty_pane_styles(const struct sessions_core *core, uint32_t pane, struct sessions_grid_cell *normal,
                              struct sessions_grid_cell *active) {
    (void)core;
    (void)pane;
    (void)normal;
    (void)active;
    fault("sessions_tty_pane_styles: unported (chunk 11)");
}

void sessions_client_bell(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_bell: unported (chunk 11)");
}

// --- Chunk 12: the status line ---------------------------------------------------------------------

void sessions_status_timer_start_all(struct sessions_core *core) {
    (void)core;
    fault("sessions_status_timer_start_all: unported (chunk 12)");
}

uint32_t sessions_status_line_size(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_line_size: unported (chunk 12)");
}

str sessions_mode_name(const struct sessions_mode *mode) {
    (void)mode;
    fault("sessions_mode_name: unported (chunk 12)");
}

void sessions_mode_resize(struct sessions_mode *mode, uint32_t sx, uint32_t sy) {
    (void)mode;
    (void)sx;
    (void)sy;
    fault("sessions_mode_resize: unported (chunk 12)");
}

void sessions_mode_free(struct sessions_mode *mode) {
    (void)mode;
    fault("sessions_mode_free: unported (chunk 12)");
}

void sessions_status_message_set(struct sessions_core *core, uint32_t client, str text) {
    (void)core;
    (void)client;
    (void)text;
    fault("sessions_status_message_set: unported (chunk 12)");
}

void sessions_needs_mode_key(struct sessions_core *core, uint32_t pane, uint32_t client, const uint32_t *session,
                             const uint32_t *winlink, platform_key_code key, const struct sessions_mouse *mouse) {
    (void)core;
    (void)pane;
    (void)client;
    (void)session;
    (void)winlink;
    (void)key;
    (void)mouse;
    fault("sessions_needs_mode_key: unported (chunk 12)");
}

// --- Chunk 14: pipe-pane -------------------------------------------------------------------------

STATUS enum status sessions_job_start_captured(platform_source_id id, const struct platform_spawn *spawn,
                                               struct platform_queue *to_loop, struct platform_started *started,
                                               struct error *err) {
    (void)id;
    (void)spawn;
    (void)to_loop;
    (void)started;
    (void)err;
    fault("sessions_job_start_captured: unported (chunk 14)");
}

// --- Chunk 15: arguments -------------------------------------------------------------------------

STATUS enum status sessions_string_percentage(str s, int64_t min, int64_t max, int64_t curval, int64_t *out,
                                              struct error *err) {
    (void)s;
    (void)min;
    (void)max;
    (void)curval;
    (void)out;
    (void)err;
    fault("sessions_string_percentage: unported (chunk 15)");
}

// --- Chunk 17: restore ---------------------------------------------------------------------------

void sessions_restore_set_output(struct sessions_core *core) {
    (void)core;
    fault("sessions_restore_set_output: unported (chunk 17)");
}

void sessions_restore_set_start_failed(struct sessions_core *core, str cause) {
    (void)core;
    (void)cause;
    fault("sessions_restore_set_start_failed: unported (chunk 17)");
}
