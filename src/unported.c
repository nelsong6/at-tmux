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

void sessions_status_free(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_free: unported (chunk 12)");
}

void sessions_status_timer_start(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_timer_start: unported (chunk 12)");
}

void sessions_status_prompt_clear(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_prompt_clear: unported (chunk 12)");
}

uint32_t sessions_status_prompt_line_at(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_prompt_line_at: unported (chunk 12)");
}

uint32_t sessions_status_prompt_cursor(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_prompt_cursor: unported (chunk 12)");
}

uint32_t sessions_status_prompt_mode(const struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_status_prompt_mode: unported (chunk 12)");
}

void sessions_status_message_set_with(struct sessions_core *core, uint32_t client, int32_t delay, bool ignore_styles,
                                      bool ignore_keys, bool no_freeze, str text) {
    (void)core;
    (void)client;
    (void)delay;
    (void)ignore_styles;
    (void)ignore_keys;
    (void)no_freeze;
    (void)text;
    fault("sessions_status_message_set_with: unported (chunk 12)");
}

void sessions_mode_style_changed(struct sessions_core *core, uint32_t pane) {
    (void)core;
    (void)pane;
    fault("sessions_mode_style_changed: unported (chunk 12)");
}

void sessions_screen_redraw_screen(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_screen_redraw_screen: unported (chunk 12)");
}

void sessions_screen_redraw_pane(struct sessions_core *core, uint32_t client, uint32_t pane, bool scrollbar_only) {
    (void)core;
    (void)client;
    (void)pane;
    (void)scrollbar_only;
    fault("sessions_screen_redraw_pane: unported (chunk 12)");
}

bool sessions_menu_centred(struct sessions_core *core, uint32_t client, str title,
                           const struct sessions_client_menu_line *lines, size_t count,
                           sessions_client_menu_choice *choice, void *data) {
    (void)core;
    (void)client;
    (void)title;
    (void)lines;
    (void)count;
    (void)choice;
    (void)data;
    fault("sessions_menu_centred: unported (chunk 12)");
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

size_t sessions_channel_cancel_client(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_channel_cancel_client: unported (chunk 14)");
}

void sessions_new_tab_draw_client_lost(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_new_tab_draw_client_lost: unported (chunk 14)");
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

void sessions_restore_set_offer_soon(struct sessions_core *core) {
    (void)core;
    fault("sessions_restore_set_offer_soon: unported (chunk 17)");
}
