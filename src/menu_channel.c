// Menu channels: the built-in popup provider (resident.h). In the one process the app that draws a
// program's menus (fzt-automate's menu) opens a menu channel (lang_channel_menu) on its World, and
// a popup whose program that app serves has its menu sent there: the menu's start, input, size
// and close go to the app as ToResident, and its cells and end come back as FromResident, as a
// resident's frames did over the wire (ORD-817). Nothing is started: an app that serves menus runs
// with the world, and a popup whose program no channel serves opens no menu.
#include "sessions/resident.h"

#include "sessions/core.h"
#include "sessions/pieces.h"
#include "sessions/registry.h"
#include "sessions/server.h"

// A menu channel an app opened: its World's number and its id there, the core's outlet to it, the
// program it serves (menu_app_program), and the pane its last menu was over, plus one.
struct menu_channel {
    uint64_t world;
    uint32_t id;
    struct lang_outlet *outlet;
    struct buf program;
    uint32_t over;
};

// A menu open on a channel, by the popup's job (MenuStart.menu).
struct menu_open {
    uint32_t menu;
    uint64_t world;
    uint32_t channel;
};

struct menu_channels {
    struct menu_channel *channels;
    size_t nchannels;
    size_t channels_cap;
    struct menu_open *menus;
    size_t nmenus;
    size_t menus_cap;
};

static void menu_channels_drop(struct allocator *a, void *state) {
    struct menu_channels *s = state;
    for (size_t i = 0; i < s->nchannels; i++) {
        lang_outlet_free(s->channels[i].outlet);
        buf_drop(&s->channels[i].program);
    }
    if (s->channels != nullptr) {
        ALLOC_DROP(a, s->channels, s->channels_cap);
    }
    if (s->menus != nullptr) {
        ALLOC_DROP(a, s->menus, s->menus_cap);
    }
}

static const struct sessions_piece_type menu_channels_type =
    SESSIONS_PIECE_TYPE(struct menu_channels, nullptr, menu_channels_drop);

static struct menu_channels *menu_channels(struct sessions_core *core) {
    return sessions_core_piece_or_default(core, &menu_channels_type);
}

// The program a popup names, as the app serving it is named: its file's name without its folder
// or .exe (roles' resident_role).
static str menu_program_name(str program) {
    for (size_t i = program.len; i > 0; i--) {
        if (program.ptr[i - 1] == '/' || program.ptr[i - 1] == '\\') {
            program = str_slice(program, i, program.len - i);
            break;
        }
    }
    static const char exe[] = ".exe";
    size_t n = sizeof exe - 1;
    if (program.len > n) {
        bool is_exe = true;
        for (size_t i = 0; i < n; i++) {
            char c = program.ptr[program.len - n + i];
            if (c >= 'A' && c <= 'Z') {
                c = (char)(c - 'A' + 'a');
            }
            is_exe = is_exe && c == exe[i];
        }
        if (is_exe) {
            program.len -= n;
        }
    }
    return program;
}

static bool menu_same_name(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i];
        char y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

// The channel (world, id), or nullptr.
static struct menu_channel *menu_channel_find(struct menu_channels *s, uint64_t world, uint32_t id) {
    for (size_t i = 0; i < s->nchannels; i++) {
        if (s->channels[i].world == world && s->channels[i].id == id) {
            return &s->channels[i];
        }
    }
    return nullptr;
}

// The channel serving program: the last one opened for it, or nullptr.
static struct menu_channel *menu_channel_serving(struct menu_channels *s, str program) {
    str name = menu_program_name(program);
    for (size_t i = s->nchannels; i > 0; i--) {
        if (menu_same_name(buf_str(&s->channels[i - 1].program), name)) {
            return &s->channels[i - 1];
        }
    }
    return nullptr;
}

// The open menu numbered menu, or nullptr.
static struct menu_open *menu_find(struct menu_channels *s, uint32_t menu) {
    for (size_t i = 0; i < s->nmenus; i++) {
        if (s->menus[i].menu == menu) {
            return &s->menus[i];
        }
    }
    return nullptr;
}

static void menu_forget(struct menu_channels *s, uint32_t menu) {
    struct menu_open *m = menu_find(s, menu);
    if (m != nullptr) {
        *m = s->menus[--s->nmenus];
    }
}

// Sends the channel a ToResident (taken, from the core's heap): a copy goes into the app's. False
// once the channel has gone.
static bool menu_send_out(struct sessions_core *core, const struct menu_channel *c, struct lang_to_resident *to) {
    bool sent = lang_outlet_send(c->outlet, lang_copy(lang_outlet_allocator(c->outlet), &lang_to_resident_desc, to));
    lang_free(core->a, &lang_to_resident_desc, to);
    return sent;
}

// --- The provider --------------------------------------------------------------------------------

static bool menu_provider_start(struct sessions_core *core, void *self, str program, struct lang_menu_start *start) {
    (void)self;
    struct menu_channels *s = menu_channels(core);
    struct menu_channel *c = menu_channel_serving(s, program);
    if (c == nullptr) {
        lang_free(core->a, &lang_menu_start_desc, start);
        return false;
    }
    uint32_t menu = start->menu;
    struct lang_to_resident *to = lang_new(core->a, &lang_to_resident_desc);
    lang_to_resident_set_start(to, start);
    if (!menu_send_out(core, c, to)) {
        return false;
    }
    if (s->nmenus == s->menus_cap) {
        size_t cap = s->menus_cap == 0 ? 4 : s->menus_cap * 2;
        s->menus = s->menus == nullptr ? ALLOC(core->a, struct menu_open, cap)
                                       : ALLOC_RESIZE(core->a, s->menus, s->menus_cap, cap);
        s->menus_cap = cap;
    }
    s->menus[s->nmenus++] = (struct menu_open){.menu = menu, .world = c->world, .channel = c->id};
    return true;
}

// The menu a message is for.
static uint32_t menu_of(const struct lang_to_resident *to) {
    const struct lang_menu_input *in = lang_to_resident_get_input(to);
    const struct lang_menu_resize *rs = lang_to_resident_get_resize(to);
    const struct lang_menu_close *cl = lang_to_resident_get_close(to);
    const struct lang_menu_start *st = lang_to_resident_get_start(to);
    return in != nullptr ? in->menu : rs != nullptr ? rs->menu : cl != nullptr ? cl->menu : st != nullptr ? st->menu : 0;
}

static void menu_provider_send(struct sessions_core *core, void *self, struct lang_to_resident *message) {
    (void)self;
    struct menu_channels *s = menu_channels(core);
    uint32_t menu = menu_of(message);
    const struct menu_open *m = menu_find(s, menu);
    const struct menu_channel *c = m == nullptr ? nullptr : menu_channel_find(s, m->world, m->channel);
    bool close = lang_to_resident_get_close(message) != nullptr;
    if (c == nullptr) {
        lang_free(core->a, &lang_to_resident_desc, message);
    } else {
        (void)menu_send_out(core, c, message);
    }
    // Nothing more is sent for a menu once closed, and its end is passed over.
    if (close) {
        menu_forget(s, menu);
    }
}

// The pane a menu is over, plus one: its channel remembers its last, which the app's World answers
// as (sessions_menu_over), so a program a pick starts once the menu has closed is over that pane.
static void menu_provider_set_pane(struct sessions_core *core, void *self, uint32_t menu, uint32_t pane_plus_one) {
    (void)self;
    struct menu_channels *s = menu_channels(core);
    const struct menu_open *m = menu_find(s, menu);
    struct menu_channel *c = m == nullptr ? nullptr : menu_channel_find(s, m->world, m->channel);
    if (c != nullptr) {
        c->over = pane_plus_one;
    }
}

// No process runs a menu channel's menus: no job answers as a pane by them.
static uint32_t menu_provider_over(const struct sessions_core *core, void *self, uint32_t job) {
    (void)core;
    (void)self;
    (void)job;
    return 0;
}

static struct sessions_popup_provider menu_provider = {
    .start = menu_provider_start,
    .send = menu_provider_send,
    .set_pane = menu_provider_set_pane,
    .over = menu_provider_over,
};

// --- The channel ---------------------------------------------------------------------------------

// The program an app serves the menus of: the one it is named for, or <program>-menu's (fzt-automate's
// are served by the app fzt-automate-menu, which starts with the world).
static str menu_app_program(str app) {
    str tail = STR("-menu");
    return app.len > tail.len && str_ends_with(app, tail) ? str_slice(app, 0, app.len - tail.len) : app;
}

// An app opened a menu channel. One with no app is ended at once.
static void menu_opened(struct sessions_core *core, struct lang_envelope *e) {
    struct lang_outlet *o = lang_envelope_outlet(e);
    const struct lang_app_caller *caller = lang_envelope_caller(e);
    if (caller->app == nullptr) {
        sessions_log_debug("menu: channel %u of world %llu refused: it is no app's", lang_envelope_id(e),
                           (unsigned long long)lang_envelope_world(e));
        lang_outlet_end(o);
        lang_outlet_free(o);
        return;
    }
    struct menu_channels *s = menu_channels(core);
    if (s->nchannels == s->channels_cap) {
        size_t cap = s->channels_cap == 0 ? 2 : s->channels_cap * 2;
        s->channels = s->channels == nullptr ? ALLOC(core->a, struct menu_channel, cap)
                                             : ALLOC_RESIZE(core->a, s->channels, s->channels_cap, cap);
        s->channels_cap = cap;
    }
    struct menu_channel *c = &s->channels[s->nchannels++];
    *c = (struct menu_channel){.world = lang_envelope_world(e), .id = lang_envelope_id(e), .outlet = o};
    buf_init(&c->program, core->a);
    buf_put(&c->program, menu_app_program(str_from(platform_app_name(caller->app))));
    sessions_log_debug("menu: %.*s's menus go to channel %u of world %llu", (int)c->program.len, c->program.ptr, c->id,
                       (unsigned long long)c->world);
}

// A record from the app: a menu's cells or its end, for a menu open on this channel only; anything
// else is passed over.
static void menu_record(struct sessions_core *core, struct lang_envelope *e) {
    struct menu_channels *s = menu_channels(core);
    const struct lang_from_resident *from = lang_envelope_record(e);
    if (from == nullptr || menu_channel_find(s, lang_envelope_world(e), lang_envelope_id(e)) == nullptr) {
        return;
    }
    const struct lang_menu_draw *draw = lang_from_resident_get_draw(from);
    const struct lang_menu_exit *exit = lang_from_resident_get_exit(from);
    uint32_t menu = draw != nullptr ? draw->menu : exit != nullptr ? exit->menu : 0;
    const struct menu_open *m = (draw != nullptr || exit != nullptr) ? menu_find(s, menu) : nullptr;
    if (m == nullptr || m->world != lang_envelope_world(e) || m->channel != lang_envelope_id(e)) {
        return;
    }
    if (exit != nullptr) {
        menu_forget(s, menu);
    }
    sessions_resident_answer(core, lang_copy(core->a, &lang_from_resident_desc, from));
}

// The app closed its channel: each menu still open on it is lost.
static void menu_closed(struct sessions_core *core, struct lang_envelope *e) {
    struct menu_channels *s = menu_channels(core);
    struct menu_channel *c = menu_channel_find(s, lang_envelope_world(e), lang_envelope_id(e));
    if (c == nullptr) {
        return;
    }
    uint64_t world = c->world;
    uint32_t id = c->id;
    sessions_log_debug("menu: %.*s's channel %u of world %llu closed", (int)c->program.len, c->program.ptr, id,
                       (unsigned long long)world);
    lang_outlet_free(c->outlet);
    buf_drop(&c->program);
    *c = s->channels[--s->nchannels];
    for (size_t i = 0; i < s->nmenus;) {
        if (s->menus[i].world != world || s->menus[i].channel != id) {
            i++;
            continue;
        }
        uint32_t menu = s->menus[i].menu;
        s->menus[i] = s->menus[--s->nmenus];
        sessions_resident_lost(core, menu, STR("\r\nThe menu's app ended.\r\n"));
    }
}

// A menu channel's envelope (the registry's channel handler, on the loop).
static void menu_channel(struct sessions_core *core, struct lang_envelope *e) {
    switch (lang_envelope_step(e)) {
    case lang_channel_opened:
        menu_opened(core, e);
        break;
    case lang_channel_record:
        menu_record(core, e);
        break;
    case lang_channel_frame:
        // A menu draws by records, never frames: one published is freed.
        lang_free(lang_envelope_allocator(e), &lang_from_resident_desc, lang_envelope_take_frame(e));
        break;
    case lang_channel_closed:
        menu_closed(core, e);
        break;
    }
    lang_envelope_free(e);
}

bool sessions_menu_over(const struct sessions_core *core, uint64_t world, uint32_t *pane) {
    const struct menu_channels *s = sessions_core_piece(core, &menu_channels_type);
    if (s == nullptr) {
        return false;
    }
    for (size_t i = s->nchannels; i > 0; i--) {
        if (s->channels[i - 1].world == world && s->channels[i - 1].over != 0) {
            *pane = s->channels[i - 1].over - 1;
            return true;
        }
    }
    return false;
}

void sessions_menu_channels_register(struct sessions_core *core) {
    sessions_registry_channel(core->registry, (struct sessions_registry_channel){
                                                  .kind = lang_channel_menu,
                                                  .envelope = menu_channel,
                                              });
    sessions_popup_provider_register(core, &menu_provider);
}
