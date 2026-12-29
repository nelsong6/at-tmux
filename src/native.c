// Native panes: a world app that draws its pane's cells on its channel (native.h).
#include <string.h>

#include "sessions/native.h"

#include "sessions/copy.h"
#include "sessions/held.h"
#include "sessions/core.h"
#include "sessions/ids.h"
#include "sessions/input.h"
#include "sessions/job.h"
#include "sessions/log.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "vt/image.h"
#include "vt/image_placeholder.h"
#include "vt/image_sixel.h"
#include "vt/screen.h"
#include "vt/screen_write.h"
#include "sessions/server.h"
#include "sessions/tab.h"
#include "sessions/typed.h"

#include "platform/core.h"
#include "platform/heap.h"
#include "platform/system.h"

// --- Its channel ---------------------------------------------------------------------------------

// Sends an app's channel a ToPane (taken, from the core's heap): a copy goes into the app's.
static void native_send_out(struct sessions_core *core, struct lang_outlet *o, struct lang_to_pane *to) {
    (void)lang_outlet_send(o, lang_copy(lang_outlet_allocator(o), &lang_to_pane_desc, to));
    lang_free(core->a, &lang_to_pane_desc, to);
}

void sessions_native_keep(struct sessions_core *core, struct sessions_pane *p, struct lang_to_pane *to) {
    if (p->ntyped_ahead == p->typed_ahead_cap) {
        size_t cap = p->typed_ahead_cap == 0 ? 8 : p->typed_ahead_cap * 2;
        p->typed_ahead = p->typed_ahead_cap == 0
                             ? ALLOC(core->a, struct lang_to_pane *, cap)
                             : ALLOC_RESIZE(core->a, p->typed_ahead, p->typed_ahead_cap, cap);
        p->typed_ahead_cap = cap;
    }
    p->typed_ahead[p->ntyped_ahead++] = to;
}

// Sends a native pane's app a ToPane (taken). While a move holds the apps it waits (held.h). While the pane's program runs
// with no channel (none yet, or an app that is ending has let its own go), a key or a paste waits for the next one; anything
// else goes: a new channel is told its size, and the mouse and the focus are of the moment.
static void native_send(struct sessions_core *core, uint32_t pane, struct lang_to_pane *to) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    const bool held = sessions_held_on(core);
    if (p != nullptr && p->native && p->native_outlet != nullptr && !held &&
        lang_outlet_send(p->native_outlet, lang_copy(lang_outlet_allocator(p->native_outlet), &lang_to_pane_desc, to))) {
        lang_free(core->a, &lang_to_pane_desc, to);
        return;
    }
    if (p != nullptr && p->native && p->native_running &&
        (held || lang_to_pane_get_key(to) != nullptr || lang_to_pane_get_paste(to) != nullptr)) {
        sessions_native_keep(core, p, to);
        return;
    }
    lang_free(core->a, &lang_to_pane_desc, to);
}

void sessions_native_typed_ahead_drop(struct allocator *a, struct sessions_pane *p) {
    for (size_t i = 0; i < p->ntyped_ahead; i++) {
        lang_free(a, &lang_to_pane_desc, p->typed_ahead[i]);
    }
    if (p->typed_ahead_cap != 0) {
        ALLOC_DROP(a, p->typed_ahead, p->typed_ahead_cap);
    }
    p->typed_ahead = nullptr;
    p->ntyped_ahead = p->typed_ahead_cap = 0;
}

// What waits for the pane's app, sent to it in order; and before that what the app before it left unread (nullptr for none).
static void native_give(struct sessions_core *core, struct sessions_pane *p, const struct lang_unread *left) {
    struct lang_to_pane **since = p->typed_ahead;
    const size_t n = p->ntyped_ahead, cap = p->typed_ahead_cap;
    p->typed_ahead = nullptr;
    p->ntyped_ahead = p->typed_ahead_cap = 0;
    for (size_t i = 0; left != nullptr && i < left->typed.len; i++) {
        native_send(core, p->id, lang_copy(core->a, &lang_to_pane_desc, &left->typed.items[i]));
    }
    for (size_t i = 0; i < n; i++) {
        native_send(core, p->id, since[i]);
    }
    if (cap != 0) {
        ALLOC_DROP(core->a, since, cap);
    }
}

void sessions_native_give_typed(struct sessions_core *core) {
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (e->pane->native_outlet != nullptr) {
            native_give(core, e->pane, nullptr);
        }
    }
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
    p->native_left_only = mode->left_only;
}

// A program's title for its pane: the pane's own is put aside at the first, and an empty one puts
// it back (as tui's escape backend saves and restores it with CSI 22 and 23 t).
static void native_title(struct sessions_core *core, uint32_t pane, str text) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (text.len == 0) {
        if (p->native_title_set) {
            p->native_title_set = false;
            const bool kept = p->base.ntitles != 0;
            vt_screen_pop_title(&p->base);
            struct buf back;
            buf_init(&back, core->a);
            if (kept) {
                buf_put(&back, buf_str(&p->base.title));
            } else {
                platform_hostname(&back); // an update carries no title put aside: the one every pane starts with
            }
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

// A picture a native pane's program stores, kept on the pane; one that can't be is logged. It is also
// the pane screen's picture by that id, which the placeholder cells its placements write show (kb
// tmux-owns-placed-images): one picture in as many places as the program puts it.
static void native_store(struct sessions_core *core, uint32_t pane, const struct lang_image_store *store) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    str why = STR("");
    if (!sessions_native_image_store(core->a, &p->native_images, store, &why)) {
        sessions_log_debug("native: %%%u's picture %u isn't kept: %.*s", pane, store->id, (int)why.len, why.ptr);
        return;
    }
    uint32_t bpp = store->format == lang_pixel_format_rgb ? 3 : 4;
    const uint8_t *px = (const uint8_t *)store->pixels.ptr;
    struct vt_sixel_image si;
    if (!vt_sixel_from_pixels(p->base.images.a, px, store->pixels.len, store->width, store->height, bpp,
                              store->width / store->cols, store->height / store->rows, &si)) {
        sessions_log_debug("native: %%%u's picture %u has no sixel", pane, store->id);
        return;
    }
    (void)vt_images_virtual_place(&p->base.images, si, store->id, px, store->pixels.len, store->width, store->height,
                                  bpp, store->cols, store->rows);
}

// A placement a native pane's Draw holds: its cells become the picture's placeholder cells (U+10EEEE,
// its foreground the picture's id, a diacritic for the row and one for the column), text like any
// other. So what is written over them, a scroll or a redraw carries it as text, and one picture shows
// in any number of places; a placement keyed by the picture's id alone kept one, and left it where it
// was once it had moved.
void sessions_native_place(struct vt_screen_write *w, struct vt_write_target *h,
                           const struct lang_image_place *place, void *data) {
    const struct sessions_pane *p = data;
    struct vt_screen *s = h->screen;
    const struct vt_image *im = vt_images_virtual_find(&s->images, place->id);
    if (im == nullptr || place->id > 0xffffff) {
        sessions_log_debug("native: %%%u placed picture %u, which it hasn't", p->id, place->id);
        return;
    }
    uint32_t cols = place->cols != 0 ? place->cols : im->pcols - (place->src_col < im->pcols ? place->src_col : im->pcols);
    uint32_t rows = place->rows != 0 ? place->rows : im->prows - (place->src_row < im->prows ? place->src_row : im->prows);
    struct vt_grid_cell gc = vt_grid_default_cell;
    gc.fg = (int32_t)(VT_COLOUR_FLAG_RGB | place->id);
    for (uint32_t r = 0; r < rows && place->row + r < s->grid.sy; r++) {
        uint32_t ir = place->src_row + r;
        if (ir >= VT_IMAGE_DIACRITICS) {
            break;
        }
        vt_screen_write_cursor_move(w, h, (int32_t)place->col, (int32_t)(place->row + r), false);
        for (uint32_t c = 0; c < cols && place->col + c < s->grid.sx; c++) {
            uint32_t ic = place->src_col + c;
            struct vt_utf8_data row_mark, col_mark;
            if (ic >= VT_IMAGE_DIACRITICS || !vt_utf8_from_codepoint(vt_image_diacritics[ir], &row_mark) ||
                !vt_utf8_from_codepoint(vt_image_diacritics[ic], &col_mark)) {
                break;
            }
            static const uint8_t placeholder[4] = {0xf4, 0x8e, 0xbb, 0xae};
            gc.data = (struct vt_utf8_data){.width = 1};
            memcpy(gc.data.data, placeholder, sizeof placeholder);
            memcpy(&gc.data.data[4], row_mark.data, row_mark.size);
            memcpy(&gc.data.data[4 + row_mark.size], col_mark.data, col_mark.size);
            gc.data.size = gc.data.have = (uint8_t)(4 + row_mark.size + col_mark.size);
            vt_screen_write_cell(w, h, &gc);
        }
        vt_screen_write_collect_end(w, h);
    }
}

// What a native pane's program sent, onto its pane.
static void native_take(struct sessions_core *core, uint32_t pane, const struct lang_from_pane *from) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    const struct lang_draw *draw = lang_from_pane_get_draw(from);
    const struct lang_title *title = lang_from_pane_get_title(from);
    const struct lang_working_directory *folder = lang_from_pane_get_folder(from);
    const struct lang_mode *mode = lang_from_pane_get_mode(from);
    const struct lang_clipboard_set *clip = lang_from_pane_get_clipboard_set(from);
    const struct lang_notification *note = lang_from_pane_get_notification(from);
    const struct lang_image_store *store = lang_from_pane_get_image_store(from);
    const struct lang_image_drop *drop = lang_from_pane_get_image_drop(from);
    if (draw != nullptr && p->floating) {
        // A popup's app: its popup draws it (ORD-856).
        sessions_job_floating_draw(core, p->floating_job, draw);
    } else if (draw != nullptr) {
        sessions_input_pane_draw(core, pane, draw);
    } else if (p->floating && (title != nullptr || lang_from_pane_get_bell(from) != nullptr || note != nullptr)) {
        // A floating pane is in no tab to name or ring.
        sessions_log_debug("native: floating %%%u's title or bell passed over", pane);
    } else if (title != nullptr) {
        native_title(core, pane, title->text);
    } else if (folder != nullptr) {
        sessions_input_pane_folder(core, pane, folder->path);
    } else if (mode != nullptr) {
        native_mode(core, pane, mode);
    } else if (clip != nullptr && sessions_opts_server_number(core, STR("set-clipboard")) == 0) {
        sessions_log_debug("native: %%%u's copy passed over: set-clipboard is off", pane);
    } else if (clip != nullptr) {
        sessions_input_pane_set_clipboard(core, pane, clip->targets, clip->text);
        sessions_notify_pane(core, "pane-set-clipboard", pane);
    } else if (lang_from_pane_get_bell(from) != nullptr) {
        sessions_alerts_queue(core, p->tab, SESSIONS_TAB_BELL);
    } else if (note != nullptr) {
        // No window here shows a notification yet (ORD-157 item 17): it rings the pane's bell.
        sessions_log_debug("native: %%%u notifies", pane);
        sessions_alerts_queue(core, p->tab, SESSIONS_TAB_BELL);
    } else if (lang_from_pane_get_clipboard_get(from) != nullptr) {
        // The clipboard is read with ORD-490's next part: the answer is empty.
        struct lang_clipboard *answer = lang_new(core->a, &lang_clipboard_desc);
        answer->request = lang_from_pane_get_clipboard_get(from)->request;
        struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
        lang_to_pane_set_clipboard(to, answer);
        native_send(core, pane, to);
    } else if (lang_from_pane_get_lines(from) != nullptr) {
        sessions_copy_take_lines(core, pane, lang_from_pane_get_lines(from));
    } else if (store != nullptr) {
        native_store(core, pane, store);
    } else if (drop != nullptr) {
        sessions_native_image_drop(&sessions_core_pane(core, pane)->native_images, drop->id);
        (void)vt_images_virtual_delete(&sessions_core_pane(core, pane)->base.images, false, drop->id);
        sessions_input_pane_drop_image(core, pane, drop->id);
    } else {
        // A word this build doesn't know is passed over.
        sessions_log_debug("native: %%%u sent a word not taken (%d)", pane, (int)from->message_case);
    }
}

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

// Why the app whose channel it is may not draw in p, its pane; empty when it may. A run older than the one
// the pane runs now is of before its respawn: the world's shell, its pane given to the app typed in it, asks
// for the pane back as that command ends, and would take it from the app.
static str native_refusal(const struct sessions_pane *p, const struct lang_app_caller *caller) {
    if (p == nullptr || !p->native) {
        return caller->has_pane ? STR("the app's pane isn't a native pane") : STR("the app is in no pane");
    }
    // Claude's window ended when a shell or a picker that its tool ran took the pane.
    if (caller->pane_named) {
        return STR("the pane is another app's, which only had this one run");
    }
    bool before = p->native_app && caller->instance != 0 && caller->instance < p->native_instance;
    return before ? STR("the pane runs another app now") : STR("");
}

// An app opened a pane channel: its pane takes it if it is a native pane (a channel it had before
// is let go) and tells it its pane and size; else it is refused and ended.
static void native_opened(struct sessions_core *core, struct lang_envelope *e) {
    struct lang_outlet *o = lang_envelope_outlet(e);
    const struct lang_app_caller *caller = lang_envelope_caller(e);
    struct sessions_pane *p = caller->has_pane ? sessions_core_pane(core, caller->pane) : nullptr;
    str why = native_refusal(p, caller);
    if (p == nullptr || why.len > 0) {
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
    native_end_channel(p);
    p->base.mode &= ~VT_ALL_MOUSE_MODES; // which mouse events it takes is its own to say, not the app's before it
    p->native_left_only = false;
    // Another app's now, which nobody has asked. What ends next ends the pane as he wanted, until he types.
    p->close_asked = p->close_late = false;
    p->native_outlet = o;
    p->native_world = lang_envelope_world(e);
    p->native_channel = lang_envelope_id(e);
    struct buf own;
    buf_init(&own, core->a);
    sessions_pane_app(core, p, &own);
    str app = caller->app != nullptr ? str_from(platform_app_name(caller->app)) : STR("");
    buf_clear(&p->front);
    if (!str_eq(app, buf_str(&own))) {
        buf_put(&p->front, app);
    }
    buf_drop(&own);
    p->front_at = platform_timer_ms();
    p->flags |= SESSIONS_PANE_CHANGED;
    sessions_log_debug("native: %%%u's program is channel %u of world %llu", p->id, p->native_channel,
                       (unsigned long long)p->native_world);
    struct lang_pane_started *started = lang_new(core->a, &lang_pane_started_desc);
    started->pane = p->id;
    started->size = native_size(core, p);
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_started(to, started);
    native_send_out(core, o, to);
    // What was typed before it could listen; a new build's app acts on nothing before that build is ix (held.h).
    if (!sessions_held_on(core)) {
        native_give(core, p, nullptr);
    }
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
        // The pane stays as it was drawn.
        struct sessions_pane *p = native_of_channel(core, e);
        if (p != nullptr) {
            sessions_log_debug("native: %%%u's channel %u closed", p->id, p->native_channel);
            lang_outlet_free(p->native_outlet);
            p->native_outlet = nullptr;
            const struct lang_from_pane *last = lang_envelope_record(e);
            native_give(core, p, last != nullptr ? lang_from_pane_get_unread(last) : nullptr);
        }
        break;
    }
    }
    lang_envelope_free(e);
}

void sessions_native_register(struct sessions_core *core) {
    sessions_registry_channel(core->registry, (struct sessions_registry_channel){
                                                  .kind = lang_channel_pane,
                                                  .envelope = native_channel,
                                              });
}

// --- Its program ---------------------------------------------------------------------------------

// The pane runs its app now, with no terminal and no channel yet.
static void native_running(struct sessions_pane *p) {
    p->native_running = true;
    buf_clear(&p->tty);
    // A native pane shows no cursor until its program draws one.
    p->base.mode &= ~VT_MODE_CURSOR;
}

enum status sessions_native_start_app(struct sessions_core *core, const struct sessions_app_starting *how, bool *known,
                                      struct error *err) {
    *known = true;
    const struct sessions_app_starter *starter = &core->registry->app_starter;
    enum sessions_app_start r = sessions_app_not_one;
    uint64_t instance = 0;
    if (starter->start_in != nullptr && (how->run != nullptr || how->app.len != 0)) {
        r = starter->start_in(core, starter->ctx, how, &instance, err);
    }
    if (r == sessions_app_started) {
        struct sessions_pane *p = sessions_core_pane(core, how->pane);
        p->has_pid = false;
        p->pid = 0;
        p->native_app = true;
        p->native_instance = instance;
        p->native_starts++;
        native_running(p);
        sessions_log_debug("native: %%%u runs app instance %llu", how->pane, (unsigned long long)instance);
        return status_ok;
    }
    if (r == sessions_app_failed) {
        return status_failed;
    }
    // A pane runs a world app, Claude Code or the world's shell, nothing else (kb
    // c-world-strangers-enforced (1), ORD-827): words that aren't an app get no native pane.
    *known = false;
    struct buf words;
    buf_init(&words, core->a);
    if (how->run != nullptr) {
        // A typed run no app of the world's takes (or a world with no apps, as a test's core).
        lang_case_name(&lang_app_run_desc, how->run->run_case, &words);
        error_set(err, "no app of the world's takes a run of %.*s", (int)words.len, words.ptr);
        buf_drop(&words);
        return status_failed;
    }
    buf_put(&words, how->app);
    for (size_t i = 0; i < how->count; i++) {
        buf_put(&words, STR(" "));
        buf_put(&words, how->args[i]);
    }
    error_set(err, "%.*s isn't a world app; run it from the shell", (int)words.len, words.ptr);
    buf_drop(&words);
    return status_failed;
}

void sessions_native_hold(struct sessions_core *core, uint32_t pane, uint64_t instance) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->native) {
        return;
    }
    p->has_pid = false;
    p->pid = 0;
    p->native_app = true;
    p->native_instance = instance;
    p->native_starts++;
    native_running(p);
    sessions_log_debug("native: %%%u is held by app instance %llu", pane, (unsigned long long)instance);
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
        // A program an older build started for the pane, carried by the move.
        platform_job_kill(platform_job_of(p->pid));
    }
    p->native_running = false;
    p->native_app = false;
    // Its ids meant nothing past it: what it placed stays until the screen is cleared.
    sessions_native_images_drop(core->a, &p->native_images);
    sessions_native_typed_ahead_drop(core->a, p);
    native_end_channel(p);
}

void sessions_native_app_ended(struct sessions_core *core, uint32_t pane, uint64_t instance,
                               struct platform_exit_status status) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->native_running || !p->native_app || p->native_instance != instance) {
        return;
    }
    sessions_log_debug("native: %%%u's app instance %llu ended", pane, (unsigned long long)instance);
    if (p->floating) {
        // A popup's app: its job completes, and its popup is told.
        sessions_job_floating_ended(core, p->floating_job, status);
        return;
    }
    // Closed by the person, it goes whatever its status and remain-on-exit; once he has typed to it since, only when
    // it ends well.
    if (p->close_wanted && (!p->close_used || (status.kind == platform_exit_code && status.code == 0))) {
        sessions_core_pane(core, pane)->flags |= SESSIONS_PANE_CLOSING;
    }
    sessions_server_pane_ended(core, pane, status);
}

// --- Closing it ----------------------------------------------------------------------------------

#define NATIVE_CLOSE_LATE_MS 1000U

// Whether the app has got round to what it was asked since it was asked.
static bool native_rested(const struct sessions_pane *p) {
    return p->native_outlet != nullptr && lang_outlet_rests(p->native_outlet) != p->close_rests;
}

bool sessions_native_close(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->native || !p->native_running || p->native_outlet == nullptr) {
        return false;
    }
    if (p->close_late && !native_rested(p)) {
        const struct sessions_tab *t = sessions_core_tab(core, p->tab);
        str name = t == nullptr ? STR("") : buf_str(&t->name);
        struct buf n;
        buf_init(&n, core->a);
        buf_format(&n, "%%%u", pane);
        struct sessions_log_field fields[] = {{STR("pane"), buf_str(&n), false}, {STR("tab"), name, false}};
        sessions_log_message(STR("pane closed without its app, which didn't answer: the app's thread stays until it "
                                 "ends or ix does"),
                             fields, 2);
        buf_drop(&n);
        return false;
    }
    // Pressed again before the app has got round to the first, the second it is given is still the first's.
    bool still = p->close_asked && !native_rested(p);
    p->close_asked = p->close_wanted = true;
    p->close_late = p->close_used = false;
    if (!still) {
        p->close_rests = lang_outlet_rests(p->native_outlet);
        sessions_objects_arm(core, SESSIONS_TIMER_PANE_CLOSE, pane, NATIVE_CLOSE_LATE_MS);
    }
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_close_asked(to, lang_new(core->a, &lang_close_asked_desc));
    native_send(core, pane, to);
    return true;
}

void sessions_native_close_late(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->close_asked || p->native_outlet == nullptr) {
        return;
    }
    p->close_asked = false;
    if (native_rested(p)) {
        return;
    }
    p->close_late = true;
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    struct buf text;
    buf_init(&text, core->a);
    buf_format(&text, "%.*s isn't answering. Ctrl+W again closes its tab without it.", t == nullptr ? 0 : (int)t->name.len,
               t == nullptr ? "" : t->name.ptr);
    sessions_server_tell_window(core, p->tab, buf_str(&text));
    buf_drop(&text);
}

// --- What the person does ------------------------------------------------------------------------

void sessions_native_key(struct sessions_core *core, uint32_t pane, platform_key_code key) {
    struct lang_key *k = nullptr;
    if (!sessions_typed_key(core->a, key, &k)) {
        return;
    }
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->close_used = p->close_wanted;
        p->typed = true;
    }
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_key(to, k);
    native_send(core, pane, to);
}

bool sessions_native_ask_lines(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->native || p->native_outlet == nullptr) {
        return false;
    }
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_lines_get(to, lang_new(core->a, &lang_lines_get_desc));
    native_send(core, pane, to);
    return true;
}

void sessions_native_mouse(struct sessions_core *core, uint32_t pane, const struct sessions_mouse *m, uint32_t x,
                           uint32_t y) {
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_mouse(to, sessions_typed_mouse(core->a, m, x, y));
    native_send(core, pane, to);
}

void sessions_native_mouse_left(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || !p->native || !p->native_left_only || p->native_outlet == nullptr ||
        (p->base.mode & VT_MODE_MOUSE_ALL) == 0) {
        return;
    }
    struct lang_mouse *m = lang_new(core->a, &lang_mouse_desc);
    m->button = lang_mouse_button_none;
    m->action = lang_mouse_leave;
    struct lang_to_pane *to = lang_new(core->a, &lang_to_pane_desc);
    lang_to_pane_set_mouse(to, m);
    native_send(core, pane, to);
}

void sessions_native_paste(struct sessions_core *core, uint32_t pane, str text) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->typed = true;
    }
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
