// What the ported chunks call of the ones not ported yet: each stub has its real signature and
// names its chunk. Most fault; those in the empty world answer as a world with nothing in it. A
// chunk that ports one deletes its stub here.
#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/draw.h"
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
// hooks, no log and nothing to tell (ORD-253's amendment to rule 3). Each names the chunk
// that ports it.

// Chunk 10: no client shows a status line.
void sessions_server_status_session(struct sessions_core *core, uint32_t session) {
    (void)core;
    (void)session;
}

// Chunk 11: no terminal is known, so a client sends the server no capabilities.
bool sessions_tty_term_capabilities(str term, struct platform_buf_list *out) {
    (void)term;
    (void)out;
    return false;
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

// Chunk 14: no new-window -W waits, so a pane's drawing ends none.
void sessions_new_tab_draw_check(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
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

// Chunk 17: no move is under way, so it has no state to show.
void sessions_restore_set_status(const struct sessions_core *core, struct buf *out) {
    (void)core;
    (void)out;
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

// --- Chunk 10: clients and the server's functions --------------------------------------------------

void sessions_client_print(struct sessions_core *core, const uint32_t *client, bool parse, str text) {
    (void)core;
    (void)client;
    (void)parse;
    (void)text;
    fault("sessions_client_print: unported (chunk 10)");
}

void sessions_server_client_loop(struct sessions_core *core) {
    (void)core;
    fault("sessions_server_client_loop: unported (chunk 10)");
}

void sessions_server_resize_timer(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_server_resize_timer: unported (chunk 10)");
}

void sessions_client_repeat_timer(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_repeat_timer: unported (chunk 10)");
}

void sessions_client_click_timer(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_click_timer: unported (chunk 10)");
}

void sessions_client_hold_timer(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_hold_timer: unported (chunk 10)");
}

void sessions_client_free_unreferenced(struct sessions_core *core) {
    (void)core;
    fault("sessions_client_free_unreferenced: unported (chunk 10)");
}

void sessions_draw_dialect_drop(struct sessions_core *core, uint32_t picture) {
    (void)core;
    (void)picture;
    fault("sessions_draw_dialect_drop: unported (chunk 10)");
}

void sessions_client_report_theme(struct sessions_core *core, uint32_t client, enum sessions_theme theme) {
    (void)core;
    (void)client;
    (void)theme;
    fault("sessions_client_report_theme: unported (chunk 10)");
}

void sessions_client_clear_overlay(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_clear_overlay: unported (chunk 10)");
}

void sessions_server_status_client(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_server_status_client: unported (chunk 10)");
}

platform_key_code sessions_client_check_mouse(struct sessions_core *core, uint32_t client, struct sessions_client_key *event) {
    (void)core;
    (void)client;
    (void)event;
    fault("sessions_client_check_mouse: unported (chunk 10)");
}

void sessions_client_lost(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_lost: unported (chunk 10)");
}

void sessions_client_set_session(struct sessions_core *core, uint32_t client, const uint32_t *session) {
    (void)core;
    (void)client;
    (void)session;
    fault("sessions_client_set_session: unported (chunk 10)");
}

void sessions_client_update_latest(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_update_latest: unported (chunk 10)");
}

void sessions_client_after_resize(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_after_resize: unported (chunk 10)");
}

void sessions_client_set_name(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_set_name: unported (chunk 10)");
}

void sessions_client_unref(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_client_unref: unported (chunk 10)");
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

void sessions_server_client_remove_pane(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_server_client_remove_pane: unported (chunk 10)");
}

void sessions_client_format_facts(const struct sessions_core *core, uint32_t client,
                                  struct sessions_client_facts *out) {
    (void)core;
    (void)client;
    (void)out;
    fault("sessions_client_format_facts: unported (chunk 10)");
}

bool sessions_client_tty_started(const struct sessions_client *c) {
    (void)c;
    fault("sessions_client_tty_started: unported (chunk 10)");
}

// --- Chunk 11: the terminal ------------------------------------------------------------------------

void sessions_tty_write_all(struct sessions_core *core) {
    (void)core;
    fault("sessions_tty_write_all: unported (chunk 11)");
}

void sessions_tty_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    (void)core;
    (void)kind;
    (void)n;
    fault("sessions_tty_timer: unported (chunk 11)");
}

void sessions_tty_out_create_log(void) {
    fault("sessions_tty_out_create_log: unported (chunk 11)");
}

int32_t sessions_tty_features_from_names(const struct platform_buf_list *names) {
    (void)names;
    fault("sessions_tty_features_from_names: unported (chunk 11)");
}

enum status sessions_tty_init(struct sessions_core *core, uint32_t client, struct error *err) {
    (void)core;
    (void)client;
    (void)err;
    fault("sessions_tty_init: unported (chunk 11)");
}

void sessions_tty_input(struct sessions_core *core, uint32_t client, str bytes) {
    (void)core;
    (void)client;
    (void)bytes;
    fault("sessions_tty_input: unported (chunk 11)");
}

void sessions_tty_resize(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_resize: unported (chunk 11)");
}

void sessions_tty_set_size(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                            uint32_t ypixel) {
    (void)core;
    (void)client;
    (void)sx;
    (void)sy;
    (void)xpixel;
    (void)ypixel;
    fault("sessions_tty_set_size: unported (chunk 11)");
}

void sessions_tty_invalidate(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_invalidate: unported (chunk 11)");
}

void sessions_tty_query_cell_size(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_query_cell_size: unported (chunk 11)");
}

void sessions_tty_repeat_requests(struct sessions_core *core, uint32_t client, bool force) {
    (void)core;
    (void)client;
    (void)force;
    fault("sessions_tty_repeat_requests: unported (chunk 11)");
}

void sessions_tty_start_tty(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_start_tty: unported (chunk 11)");
}

void sessions_tty_close(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_close: unported (chunk 11)");
}

void sessions_tty_send_requests(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_send_requests: unported (chunk 11)");
}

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

bool sessions_tty_window_offset(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                                uint32_t *sx, uint32_t *sy) {
    (void)core;
    (void)client;
    (void)ox;
    (void)oy;
    (void)sx;
    (void)sy;
    fault("sessions_tty_window_offset: unported (chunk 11)");
}

void sessions_tty_default_colours_now(const struct sessions_core *core, uint32_t pane,
                                      struct sessions_grid_cell *gc) {
    (void)core;
    (void)pane;
    (void)gc;
    fault("sessions_tty_default_colours_now: unported (chunk 11)");
}

void sessions_tty_write(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx) {
    (void)core;
    (void)cmd;
    (void)ctx;
    fault("sessions_tty_write: unported (chunk 11)");
}

void sessions_tty_default_colours(struct sessions_core *core, uint32_t pane, struct sessions_grid_cell *gc) {
    (void)core;
    (void)pane;
    (void)gc;
    fault("sessions_tty_default_colours: unported (chunk 11)");
}

void sessions_tty_query_palette(struct sessions_core *core, uint32_t client, int32_t index) {
    (void)core;
    (void)client;
    (void)index;
    fault("sessions_tty_query_palette: unported (chunk 11)");
}

void sessions_tty_query_clipboard(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_tty_query_clipboard: unported (chunk 11)");
}

// --- Chunk 12: the status line ---------------------------------------------------------------------

void sessions_ui_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    (void)core;
    (void)kind;
    (void)n;
    fault("sessions_ui_timer: unported (chunk 12)");
}

void sessions_status_prompt_save_history(struct sessions_core *core) {
    (void)core;
    fault("sessions_status_prompt_save_history: unported (chunk 12)");
}

bool sessions_status_message_active(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_message_active: unported (chunk 12)");
}

bool sessions_status_message_ignore_keys(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_message_ignore_keys: unported (chunk 12)");
}

void sessions_status_message_clear(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_message_clear: unported (chunk 12)");
}

bool sessions_status_prompt_active(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_prompt_active: unported (chunk 12)");
}

int sessions_status_prompt_key(struct sessions_core *core, uint32_t client, platform_key_code key) {
    (void)core;
    (void)client;
    (void)key;
    fault("sessions_status_prompt_key: unported (chunk 12)");
}

int sessions_overlay_key(struct sessions_core *core, uint32_t client, const struct sessions_client_key *event) {
    (void)core;
    (void)client;
    (void)event;
    fault("sessions_overlay_key: unported (chunk 12)");
}

bool sessions_pane_mode_key_table(const struct sessions_core *core, uint32_t pane, struct buf *out) {
    (void)core;
    (void)pane;
    (void)out;
    fault("sessions_pane_mode_key_table: unported (chunk 12)");
}

void sessions_status_prompt_load_history(struct sessions_core *core) {
    (void)core;
    fault("sessions_status_prompt_load_history: unported (chunk 12)");
}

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

void sessions_mode_formats(const struct sessions_mode *mode, const struct sessions_core *core,
                           struct sessions_format_tree *ft) {
    (void)mode;
    (void)core;
    (void)ft;
    fault("sessions_mode_formats: unported (chunk 12)");
}

const struct sessions_screen *sessions_mode_screen(const struct sessions_mode *mode) {
    (void)mode;
    fault("sessions_mode_screen: unported (chunk 12)");
}

bool sessions_status_get_range(const struct sessions_core *core, uint32_t client, uint32_t x, uint32_t y,
                               struct sessions_style_range *out) {
    (void)core;
    (void)client;
    (void)x;
    (void)y;
    (void)out;
    fault("sessions_status_get_range: unported (chunk 12)");
}

int32_t sessions_status_at_line(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_at_line: unported (chunk 12)");
}

// --- Chunk 13: copy mode -------------------------------------------------------------------------

void sessions_copy_drag_timer(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_copy_drag_timer: unported (chunk 13)");
}

void sessions_view_mode_enter(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_view_mode_enter: unported (chunk 13)");
}

void sessions_view_mode_add(struct sessions_core *core, uint32_t pane, bool parse, str line) {
    (void)core;
    (void)pane;
    (void)parse;
    (void)line;
    fault("sessions_view_mode_add: unported (chunk 13)");
}

bool sessions_copy_text_at(const struct sessions_core *core, uint32_t pane, uint32_t x, uint32_t y,
                           enum sessions_copy_text what, struct buf *out) {
    (void)core;
    (void)pane;
    (void)x;
    (void)y;
    (void)what;
    (void)out;
    fault("sessions_copy_text_at: unported (chunk 13)");
}

// --- Chunk 14: pipe-pane -------------------------------------------------------------------------

void sessions_channel_flush(struct sessions_core *core) {
    (void)core;
    fault("sessions_channel_flush: unported (chunk 14)");
}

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

void sessions_restore_set_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    (void)core;
    (void)kind;
    (void)n;
    fault("sessions_restore_set_timer: unported (chunk 17)");
}

void sessions_restore_set_stop(struct sessions_core *core) {
    (void)core;
    fault("sessions_restore_set_stop: unported (chunk 17)");
}

enum status sessions_restore_set_hold(struct sessions_core *core, const struct sessions_item *item, uint32_t client,
                                      bool *wait, struct error *err) {
    (void)core;
    (void)item;
    (void)client;
    (void)wait;
    (void)err;
    fault("sessions_restore_set_hold: unported (chunk 17)");
}

void sessions_restore_set_output(struct sessions_core *core) {
    (void)core;
    fault("sessions_restore_set_output: unported (chunk 17)");
}

void sessions_restore_set_start_failed(struct sessions_core *core, str cause) {
    (void)core;
    (void)cause;
    fault("sessions_restore_set_start_failed: unported (chunk 17)");
}
