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

// --- Chunk 17: moving a pane between servers (upgrade.rs, the next PR) -----------------------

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
