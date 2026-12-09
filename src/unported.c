// What the ported chunks call of the ones not ported yet: each stub has its real signature and
// names its chunk. Most fault; those in the empty world answer as a world with nothing in it. A
// chunk that ports one deletes its stub here.
#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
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

// --- Chunk 16: channel ---------------------------------------------------------------------------

void sessions_channel_flush(struct sessions_core *core) {
    (void)core;
    fault("sessions_channel_flush: unported (chunk 16)");
}

size_t sessions_channel_cancel_client(struct sessions_core *core, uint32_t client) {
    (void)core;
    (void)client;
    fault("sessions_channel_cancel_client: unported (chunk 16)");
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

bool sessions_restore_set_last(const struct sessions_core *core, str *out) {
    (void)core;
    (void)out;
    fault("sessions_restore_set_last: unported (chunk 17)");
}

enum status sessions_restore_set_restore(struct sessions_core *core, const str *paths, size_t n,
                                         const uint32_t *client, const uint64_t *item, const uint32_t *item_client,
                                         struct error *err) {
    (void)core;
    (void)paths;
    (void)n;
    (void)client;
    (void)item;
    (void)item_client;
    (void)err;
    fault("sessions_restore_set_restore: unported (chunk 17)");
}

enum status sessions_restore_set_reopen(struct sessions_core *core, bool show, struct sessions_actions *out,
                                        struct error *err) {
    (void)core;
    (void)show;
    (void)out;
    (void)err;
    fault("sessions_restore_set_reopen: unported (chunk 17)");
}

enum status sessions_restore_import_pane(struct sessions_core *core, uint32_t pane, str file, struct error *err) {
    (void)core;
    (void)pane;
    (void)file;
    (void)err;
    fault("sessions_restore_import_pane: unported (chunk 17)");
}

enum status sessions_restore_export_pane(struct sessions_core *core, uint32_t pane, uint32_t server_pid, str file,
                                         struct error *err) {
    (void)core;
    (void)pane;
    (void)server_pid;
    (void)file;
    (void)err;
    fault("sessions_restore_export_pane: unported (chunk 17)");
}

// --- fzt-automate's C port: the palette's pipes ---------------------------------------------------
//
// Piping the palette's rows to the picker and reading its pick back is one world program capturing
// another's output; the palette goes through the world's menu service, the resident, once
// fzt-automate is ported (ORD-395, ORD-157). Until then it opens no popup, and palette open says
// it can't.
bool sessions_palette_pipes(struct sessions_core *core, uint32_t client, const struct sessions_popup_spec *spec,
                            const str *argv, size_t argc, const str *cwd, str rows,
                            const struct sessions_palette_callback *cb, uint64_t *id) {
    (void)client;
    (void)spec;
    (void)argv;
    (void)argc;
    (void)cwd;
    (void)rows;
    (void)id;
    if (cb != nullptr && cb->drop != nullptr) {
        cb->drop(core->a, cb->data);
    }
    return false;
}
