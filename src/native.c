// Native panes: a program that draws its pane's cells over the world's connection (native.h).
#include "sessions/native.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/ids.h"
#include "sessions/input.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "vt/screen.h"
#include "vt/screen_write.h"
#include "sessions/server.h"
#include "sessions/tab.h"
#include "sessions/typed.h"

// Where a native pane's program's output goes: nowhere (it draws on its connection).
#ifdef _WIN32
#define NATIVE_NOWHERE "NUL"
#else
#define NATIVE_NOWHERE "/dev/null"
#endif

// --- Its connection ------------------------------------------------------------------------------

// The native pane whose connection client is, plus one, 0 for none.
static uint32_t native_of_client(const struct sessions_core *core, uint32_t client) {
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (e->pane->native && e->pane->has_native_client && e->pane->native_client == client) {
            return e->id + 1;
        }
    }
    return 0;
}

// Sends a connection a ToPane (taken).
static void native_send_to(struct sessions_core *core, uint32_t client, struct lang_to_pane *to) {
    struct allocator *a = core->a;
    struct lang_from_sessions from = {0};
    lang_from_sessions_set_pane(&from, to);
    struct buf payload;
    buf_init(&payload, a);
    lang_encode(&lang_from_sessions_desc, &from, &payload);
    lang_clear(a, &lang_from_sessions_desc, &from);
    struct sessions_client *c = sessions_client_by_id(core, client);
    if (c == nullptr || !sessions_client_send(c, LANG_MSG_PANE, buf_str(&payload))) {
        sessions_log_debug("native_send: connection %u took nothing", client);
    }
    buf_drop(&payload);
}

// Sends an app's channel a ToPane (taken, from the core's heap): a copy goes into the app's.
static void native_send_out(struct sessions_core *core, struct lang_outlet *o, struct lang_to_pane *to) {
    (void)lang_outlet_send(o, lang_copy(lang_outlet_allocator(o), &lang_to_pane_desc, to));
    lang_free(core->a, &lang_to_pane_desc, to);
}

// Sends a native pane's program a ToPane (taken): nothing while it has no connection or channel.
static void native_send(struct sessions_core *core, uint32_t pane, struct lang_to_pane *to) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr && p->native && p->native_outlet != nullptr) {
        native_send_out(core, p->native_outlet, to);
        return;
    }
    if (p == nullptr || !p->native || !p->has_native_client) {
        lang_free(core->a, &lang_to_pane_desc, to);
        return;
    }
    native_send_to(core, p->native_client, to);
}

// The pane lets go of its app's channel, ending it: the app's recv ends once it has read what was
// sent. Nothing when it has none.
static void native_end_channel(struct sessions_pane *p) {
    if (p->native_outlet == nullptr) {
        return;
    }
    lang_outlet_end(p->native_outlet);
    lang_outlet_free(p->native_outlet);
    p->native_outlet = nullptr;
}

// Ends a connection once what was sent has gone.
static void native_hang_up(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_client_by_id(core, client);
    if (c != nullptr && c->has_peer) {
        sessions_peer_kill(&c->peer);
    }
}

// Tells a connection no pane is its program's, and ends it: the program draws with escape codes.
static void native_refuse(struct sessions_core *core, uint32_t client, str why, uint32_t pid) {
    sessions_log_debug("native: connection %u (pid %u) refused: %.*s", client, pid, (int)why.len, why.ptr);
    struct lang_pane_refused *refused = lang_new(core->a, &lang_pane_refused_desc);
    refused->message = lang_str_copy(core->a, why);
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_refused(to, refused);
    native_send_to(core, client, to);
    native_hang_up(core, client);
}

// The pane's size as its program reads it.
static struct lang_resize *native_size(struct sessions_core *core, const struct sessions_pane *p) {
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    struct lang_resize *size = lang_new(core->a, &lang_resize_desc);
    size->cols = p->base.grid.sx;
    size->rows = p->base.grid.sy;
    size->cell_width = t == nullptr ? 0 : t->xpixel;
    size->cell_height = t == nullptr ? 0 : t->ypixel;
    return size;
}

uint32_t sessions_native_identify(const struct sessions_core *core, const struct lang_caller_facts *caller) {
    if (caller == nullptr || caller->pid == 0) {
        return 0;
    }
    // Its own process first, then one its process started (a world's shell running it): in the
    // pane's job, which is the world's and holds whatever the program started.
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
            const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
            const struct sessions_pane *p = e->pane;
            if (!p->native || !p->native_running || !p->has_pid) {
                continue;
            }
            if (pass == 0 ? p->pid == caller->pid : platform_same_job(caller->pid, p->pid)) {
                return e->id + 1;
            }
        }
    }
    return 0;
}

// A connection's PaneUp: the pane whose program it is takes it (a connection it had before is
// hung up) and is told its pane and size; else it is refused.
static void native_up(struct sessions_core *core, uint32_t client, const struct lang_caller_facts *caller) {
    uint32_t found = sessions_native_identify(core, caller);
    uint32_t pid = caller == nullptr ? 0 : caller->pid;
    if (found == 0) {
        native_refuse(core, client, STR("no native pane's program is the caller"), pid);
        return;
    }
    uint32_t pane = found - 1;
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p->has_native_client && p->native_client != client) {
        native_hang_up(core, p->native_client);
    }
    native_end_channel(p);
    p->has_native_client = true;
    p->native_client = client;
    sessions_log_debug("native: %%%u's program (pid %u) is connection %u", pane, pid, client);
    struct lang_pane_started *started = lang_new(core->a, &lang_pane_started_desc);
    started->pane = pane;
    started->size = native_size(core, p);
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_started(to, started);
    native_send_to(core, client, to);
}

// The mouse mode a program asked for, as the pane's screen keeps it.
static void native_mode(struct sessions_core *core, uint32_t pane, const struct lang_mode *mode) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    uint32_t bits = 0;
    switch (mode->mouse) {
    case lang_mouse_mode_any:
        bits = VT_MODE_MOUSE_ALL;
        break;
    case lang_mouse_mode_button:
        bits = VT_MODE_MOUSE_BUTTON;
        break;
    case lang_mouse_mode_standard:
        bits = VT_MODE_MOUSE_STANDARD;
        break;
    case lang_mouse_mode_none:
        break;
    }
    p->base.mode = (p->base.mode & ~VT_ALL_MOUSE_MODES) | bits;
}

// A program's title for its pane: the pane's own is put aside at the first, and an empty one puts
// it back (as tui's escape backend saves and restores it with CSI 22 and 23 t).
static void native_title(struct sessions_core *core, uint32_t pane, str text) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (text.len == 0) {
        if (p->native_title_set) {
            p->native_title_set = false;
            vt_screen_pop_title(&p->base);
            struct buf back;
            buf_init(&back, core->a);
            buf_put(&back, buf_str(&p->base.title));
            buf_clear(&p->base.title);
            sessions_input_pane_title(core, pane, buf_str(&back));
            buf_drop(&back);
        }
        return;
    }
    if (!p->native_title_set) {
        p->native_title_set = true;
        vt_screen_push_title(&p->base);
    }
    sessions_input_pane_title(core, pane, text);
}

// A picture a native pane's program stores, kept on the pane; one that can't be is logged.
static void native_store(struct sessions_core *core, uint32_t pane, const struct lang_image_store *store) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    str why = STR("");
    if (!sessions_native_image_store(core->a, &p->native_images, store, &why)) {
        sessions_log_debug("native: %%%u's picture %u isn't kept: %.*s", pane, store->id, (int)why.len, why.ptr);
    }
}

void sessions_native_place(struct vt_screen_write *w, struct vt_write_target *h,
                           const struct lang_image_place *place, void *data) {
    const struct sessions_pane *p = data;
    struct vt_screen *s = h->screen;
    struct sessions_native_cut cut;
    if (place->col >= s->grid.sx || place->row >= s->grid.sy ||
        !sessions_native_image_cut(s->a, &p->native_images, place, &cut)) {
        sessions_log_debug("native: %%%u placed picture %u, which it hasn't, or outside the pane", p->id, place->id);
        return;
    }
    vt_screen_write_cursor_move(w, h, (int32_t)place->col, (int32_t)place->row, false);
    const uint8_t *px = (const uint8_t *)cut.pixels.ptr;
    vt_screen_write_place_image(w, h, cut.sixel, place->id, 0, true, px, cut.pixels.len, cut.width, cut.height,
                                      cut.bpp);
    buf_drop(&cut.pixels);
}

// What a native pane's program sent, onto its pane.
static void native_take(struct sessions_core *core, uint32_t pane, const struct lang_from_pane *from) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    const struct lang_draw *draw = lang_from_pane_get_draw(from);
    const struct lang_title *title = lang_from_pane_get_title(from);
    const struct lang_mode *mode = lang_from_pane_get_mode(from);
    const struct lang_clipboard_set *clip = lang_from_pane_get_clipboard_set(from);
    const struct lang_notification *note = lang_from_pane_get_notification(from);
    const struct lang_image_store *store = lang_from_pane_get_image_store(from);
    const struct lang_image_drop *drop = lang_from_pane_get_image_drop(from);
    if (draw != nullptr) {
        sessions_input_pane_draw(core, pane, draw);
    } else if (title != nullptr) {
        native_title(core, pane, title->text);
    } else if (mode != nullptr) {
        native_mode(core, pane, mode);
    } else if (clip != nullptr) {
        sessions_input_pane_set_clipboard(core, pane, clip->targets, clip->text);
        sessions_notify_pane(core, "pane-set-clipboard", pane);
    } else if (lang_from_pane_get_bell(from) != nullptr) {
        sessions_alerts_queue(core, p->tab, SESSIONS_TAB_BELL);
    } else if (note != nullptr) {
        // No window here shows a notification yet (ORD-157 item 17): it rings the pane's bell.
        sessions_log_debug("native: %%%u notifies: %.*s: %.*s", pane, (int)note->title.len, note->title.ptr,
                           (int)note->body.len, note->body.ptr);
        sessions_alerts_queue(core, p->tab, SESSIONS_TAB_BELL);
    } else if (lang_from_pane_get_clipboard_get(from) != nullptr) {
        // The clipboard is read with ORD-490's next part: the answer is empty.
        struct lang_clipboard *answer = lang_new(core->a, &lang_clipboard_desc);
        answer->request = lang_from_pane_get_clipboard_get(from)->request;
        struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
        lang_to_pane_set_clipboard(to, answer);
        native_send(core, pane, to);
    } else if (store != nullptr) {
        native_store(core, pane, store);
    } else if (drop != nullptr) {
        sessions_native_image_drop(&sessions_core_pane(core, pane)->native_images, drop->id);
        sessions_input_pane_drop_image(core, pane, drop->id);
    } else {
        // A word this build doesn't know is passed over.
        sessions_log_debug("native: %%%u sent a word not taken (%d)", pane, (int)from->message_case);
    }
}

// A frame on a world connection of type LANG_MSG_PANE.
static bool native_connection(struct sessions_core *core, uint32_t client, uint32_t type, str bytes) {
    if (type != LANG_MSG_PANE) {
        return false;
    }
    struct allocator *a = core->a;
    struct lang_to_sessions ts = {0};
    struct error err;
    bool read = lang_decode(a, &lang_to_sessions_desc, bytes, &ts, &err) == status_ok;
    struct lang_from_pane *from = read ? lang_take(&lang_to_sessions_desc, &ts, lang_to_sessions_is_pane) : nullptr;
    uint32_t found = native_of_client(core, client);
    if (from == nullptr) {
        native_refuse(core, client, read ? STR("a frame holding no FromPane") : error_text(&err), 0);
        if (found != 0) {
            sessions_core_pane(core, found - 1)->has_native_client = false;
        }
    } else if (lang_from_pane_get_up(from) != nullptr) {
        native_up(core, client, ts.caller);
    } else if (found == 0) {
        native_refuse(core, client, STR("its first frame isn't PaneUp"), 0);
    } else {
        native_take(core, found - 1, from);
    }
    if (from != nullptr) {
        lang_free(a, &lang_from_pane_desc, from);
    }
    lang_clear(a, &lang_to_sessions_desc, &ts);
    return true;
}

// --- Its channel, in the one process ------------------------------------------------------------

// The native pane whose channel e's is, or nullptr: the app's own pane, holding that channel.
static struct sessions_pane *native_of_channel(struct sessions_core *core, const struct lang_envelope *e) {
    const struct lang_app_caller *caller = lang_envelope_caller(e);
    struct sessions_pane *p = caller->has_pane ? sessions_core_pane(core, caller->pane) : nullptr;
    if (p == nullptr || p->native_outlet == nullptr || p->native_world != lang_envelope_world(e) ||
        p->native_channel != lang_envelope_id(e)) {
        return nullptr;
    }
    return p;
}

// An app opened a pane channel: its pane takes it if it is a native pane (a connection or channel
// it had before is let go) and tells it its pane and size; else it is refused and ended.
static void native_opened(struct sessions_core *core, struct lang_envelope *e) {
    struct lang_outlet *o = lang_envelope_outlet(e);
    const struct lang_app_caller *caller = lang_envelope_caller(e);
    struct sessions_pane *p = caller->has_pane ? sessions_core_pane(core, caller->pane) : nullptr;
    if (p == nullptr || !p->native) {
        str why = caller->has_pane ? STR("the app's pane isn't a native pane") : STR("the app is in no pane");
        sessions_log_debug("native: channel %u of world %llu refused: %.*s", lang_envelope_id(e),
                           (unsigned long long)lang_envelope_world(e), (int)why.len, why.ptr);
        struct lang_pane_refused *refused = lang_new(core->a, &lang_pane_refused_desc);
        refused->message = lang_str_copy(core->a, why);
        struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
        lang_to_pane_set_refused(to, refused);
        native_send_out(core, o, to);
        lang_outlet_end(o);
        lang_outlet_free(o);
        return;
    }
    if (p->has_native_client) {
        p->has_native_client = false;
        native_hang_up(core, p->native_client);
    }
    native_end_channel(p);
    p->native_outlet = o;
    p->native_world = lang_envelope_world(e);
    p->native_channel = lang_envelope_id(e);
    sessions_log_debug("native: %%%u's program is channel %u of world %llu", p->id, p->native_channel,
                       (unsigned long long)p->native_world);
    struct lang_pane_started *started = lang_new(core->a, &lang_pane_started_desc);
    started->pane = p->id;
    started->size = native_size(core, p);
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_started(to, started);
    native_send_out(core, o, to);
}

// A pane channel's envelope (the registry's channel handler, on the loop).
static void native_channel(struct sessions_core *core, struct lang_envelope *e) {
    switch (lang_envelope_step(e)) {
    case lang_channel_opened:
        native_opened(core, e);
        break;
    case lang_channel_record: {
        const struct sessions_pane *p = native_of_channel(core, e);
        const struct lang_from_pane *from = lang_envelope_record(e);
        // Its PaneUp was its opening, answered then.
        if (p != nullptr && from != nullptr && lang_from_pane_get_up(from) == nullptr) {
            native_take(core, p->id, from);
        }
        break;
    }
    case lang_channel_frame: {
        // The latest frame it published, drawn whole; one not taken yet comes at a later envelope.
        struct lang_from_pane *frame = lang_envelope_take_frame(e);
        const struct sessions_pane *p = native_of_channel(core, e);
        if (p != nullptr && frame != nullptr) {
            native_take(core, p->id, frame);
        }
        lang_free(lang_envelope_allocator(e), &lang_from_pane_desc, frame);
        break;
    }
    case lang_channel_closed: {
        // As a connection gone: the pane stays as it was drawn.
        struct sessions_pane *p = native_of_channel(core, e);
        if (p != nullptr) {
            sessions_log_debug("native: %%%u's channel %u closed", p->id, p->native_channel);
            lang_outlet_free(p->native_outlet);
            p->native_outlet = nullptr;
        }
        break;
    }
    }
    lang_envelope_free(e);
}

// A connection gone: its pane stays as it was drawn, waiting for its program to dial again.
static void native_listen(struct sessions_core *core, const struct sessions_event *e, void *data) {
    (void)data;
    if (e->kind != SESSIONS_EVENT_CLIENT_LOST) {
        return;
    }
    uint32_t found = native_of_client(core, e->client);
    if (found != 0) {
        sessions_log_debug("native: %%%u's connection %u went", found - 1, e->client);
        sessions_core_pane(core, found - 1)->has_native_client = false;
    }
}

void sessions_native_register(struct sessions_core *core) {
    sessions_registry_connection(core->registry, (struct sessions_registry_connection){
                                                     .first = LANG_MSG_PANE,
                                                     .last = LANG_MSG_PANE,
                                                     .handler = native_connection,
                                                 });
    sessions_registry_listen(core->registry, (struct sessions_listener){native_listen, nullptr});
    sessions_registry_channel(core->registry, (struct sessions_registry_channel){
                                                  .kind = lang_channel_pane,
                                                  .envelope = native_channel,
                                              });
}

// --- Its program ---------------------------------------------------------------------------------

// The pane runs its program now, with no terminal and no connection yet.
static void native_running(struct sessions_pane *p) {
    p->native_running = true;
    p->has_native_client = false;
    buf_clear(&p->tty);
    // A native pane shows no cursor until its program draws one.
    p->base.mode &= ~VT_MODE_CURSOR;
}

// The app the registry's starter knows the words' role as, started in pane: not_one when it knows
// none.
static enum sessions_app_start native_app_start(struct sessions_core *core, uint32_t pane,
                                                const struct platform_spawn *spawn, struct error *err) {
    const struct sessions_app_starter *starter = &core->registry->app_starter;
    if (starter->start == nullptr || spawn->run != platform_run_role || spawn->role.len == 0) {
        return sessions_app_not_one;
    }
    uint64_t instance = 0;
    enum sessions_app_start r =
        starter->start(core, starter->ctx, spawn->role, spawn->arg_count, spawn->args, pane, &instance, err);
    if (r == sessions_app_started) {
        struct sessions_pane *p = sessions_core_pane(core, pane);
        p->has_pid = false;
        p->pid = 0;
        p->native_app = true;
        p->native_instance = instance;
        native_running(p);
        sessions_log_debug("native: %%%u runs app instance %llu", pane, (unsigned long long)instance);
    }
    return r;
}

enum status sessions_native_start(struct sessions_core *core, uint32_t pane, const struct platform_spawn *spawn,
                                  struct error *err) {
    enum sessions_app_start app = native_app_start(core, pane, spawn, err);
    if (app != sessions_app_not_one) {
        return app == sessions_app_started ? status_ok : status_failed;
    }
    struct platform_file nowhere;
    if (platform_file_open(STR(NATIVE_NOWHERE), platform_open_write, &nowhere, err) != status_ok) {
        return status_failed;
    }
    struct platform_spawn s = *spawn;
    s.log = &nowhere;
    s.hidden = true;
    platform_source_id source = sessions_source_encode((struct sessions_source){.kind = SESSIONS_SOURCE_PANE, .n = pane});
    struct platform_started started;
    enum status r = platform_process_start(source, &s, core->reactor->queue, &started, err);
    platform_file_close(&nowhere);
    if (r != status_ok) {
        return r;
    }
    struct sessions_pane *p = sessions_core_pane(core, pane);
    p->has_pid = true;
    p->pid = started.pid;
    p->native_app = false;
    native_running(p);
    return status_ok;
}

void sessions_native_stop(struct sessions_core *core, struct sessions_pane *p, bool kill) {
    if (p == nullptr || !p->native) {
        return;
    }
    if (kill && p->native_running && p->native_app) {
        // An app is asked to end; its end, posted later, finds the pane gone or not running it.
        const struct sessions_app_starter *starter = &core->registry->app_starter;
        if (starter->stop != nullptr) {
            starter->stop(core, starter->ctx, p->native_instance);
        }
    } else if (kill && p->native_running && p->has_pid) {
        platform_job_kill(platform_job_of(p->pid));
    }
    p->native_running = false;
    p->native_app = false;
    // Its ids meant nothing past it: what it placed stays until the screen is cleared.
    sessions_native_images_drop(core->a, &p->native_images);
    if (p->has_native_client) {
        p->has_native_client = false;
        native_hang_up(core, p->native_client);
    }
    native_end_channel(p);
}

void sessions_native_app_ended(struct sessions_core *core, uint32_t pane, uint64_t instance,
                               struct platform_exit_status status) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->native_running || !p->native_app || p->native_instance != instance) {
        return;
    }
    sessions_log_debug("native: %%%u's app instance %llu ended", pane, (unsigned long long)instance);
    sessions_server_pane_ended(core, pane, status);
}

// --- What the person does ------------------------------------------------------------------------

void sessions_native_key(struct sessions_core *core, uint32_t pane, platform_key_code key) {
    struct lang_key *k = nullptr;
    if (!sessions_typed_key(core->a, key, &k)) {
        return;
    }
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_key(to, k);
    native_send(core, pane, to);
}

void sessions_native_mouse(struct sessions_core *core, uint32_t pane, const struct sessions_mouse *m, uint32_t x,
                           uint32_t y) {
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_mouse(to, sessions_typed_mouse(core->a, m, x, y));
    native_send(core, pane, to);
}

void sessions_native_paste(struct sessions_core *core, uint32_t pane, str text) {
    struct lang_paste *paste = lang_new(core->a, &lang_paste_desc);
    paste->text = lang_str_copy(core->a, text);
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_paste(to, paste);
    native_send(core, pane, to);
}

void sessions_native_focus(struct sessions_core *core, uint32_t pane, bool focused) {
    struct lang_focus *focus = lang_new(core->a, &lang_focus_desc);
    focus->focused = focused;
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_focus(to, focus);
    native_send(core, pane, to);
}

void sessions_native_resize(struct sessions_core *core, uint32_t pane, uint32_t sx, uint32_t sy, uint32_t xpixel,
                            uint32_t ypixel) {
    struct lang_resize *size = lang_new(core->a, &lang_resize_desc);
    size->cols = sx;
    size->rows = sy;
    size->cell_width = xpixel;
    size->cell_height = ypixel;
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_resize(to, size);
    native_send(core, pane, to);
}
