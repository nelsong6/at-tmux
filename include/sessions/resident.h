// Residents' menus (resident.c): a program that stays running (fzt-automate --serve, a role's
// resident) draws menus in popups the sessions role opens. The two speak ix/language's
// resident.proto: ToResident to the program (a menu's start, its input, a new size, its close),
// FromResident back (the cells a menu drew, its end). No terminal bytes cross either way.
//
// The popup provider is the piece that runs residents' menus and carries their messages; it
// registers here. The core's own (menu_channel.c), registered as the core is made, sends a popup's
// menu to the app in the one process that opened a menu channel (lang_channel_menu) for that
// program: the app named for it. roles' resident.c, a resident program for any program, replaces
// it where it registers. This side numbers each menu by its
// popup's job (MenuStart.menu), sends the popup's keys, clicks and pastes typed, draws a menu's
// cells into its popup, and gives its end, pick and output to whoever opened the popup. The keys,
// clicks and cells cross as any typed program's do (typed.h).
#ifndef SESSIONS_RESIDENT_H
#define SESSIONS_RESIDENT_H

#include "base.h"
#include "language.h"
#include "platform.h"


struct sessions_core;

// What runs residents' menus (popup.h's struct popup_provider). Every call gets the provider's
// self.
struct sessions_popup_provider {
    void *self;
    // Opens a menu in program's resident (started if it isn't running). start (taken) holds the
    // menu's number, its size, its arguments, its rows and the caller's folder; or its run typed
    // (start->run) in place of the arguments, program "": the app taking the run's case draws it.
    // False if no resident can take it.
    bool (*start)(struct sessions_core *core, void *self, str program, struct lang_menu_start *start);
    // A message for a menu start opened (taken): its input, a new size, or its close. Nothing more
    // is sent for a menu after its close, nor after its end was answered.
    void (*send)(struct sessions_core *core, void *self, struct lang_to_resident *message);
    // The pane the menu's popup is over, plus one (0 for none): what the programs its resident starts
    // for it answer as.
    void (*set_pane)(struct sessions_core *core, void *self, uint32_t menu, uint32_t pane_plus_one);
    // The pane a resident's own process answers as, plus one (0 for none), by the job running it.
    uint32_t (*over)(const struct sessions_core *core, void *self, uint32_t job);
};

// Registers the provider (popup_provider_register); a second replaces the first. The registry
// borrows it.
void sessions_popup_provider_register(struct sessions_core *core, struct sessions_popup_provider *provider);

// What a resident sent (from, taken): a menu's cells, drawn into its popup, or its end, after which
// its popup's program has ended with the code and whoever opened the popup is given the pick and
// the output. A menu no longer open is passed over, as is ResidentQuit (the provider's own).
void sessions_resident_answer(struct sessions_core *core, struct lang_from_resident *from);
// A menu whose resident ended or was lost: text is drawn in its popup, a line a row from the top,
// and the menu ends with code 1.
void sessions_resident_lost(struct sessions_core *core, uint32_t menu, str text);

// The core's own provider and the handler of menu channels (menu_channel.c), as the core is made.
void sessions_menu_channels_register(struct sessions_core *core);
// The pane the last menu of a menu channel on World world (lang_envelope_world's number) was over,
// into *pane: what a program the menu's app starts for a pick answers as, once the menu has
// closed. False for none.
bool sessions_menu_over(const struct sessions_core *core, uint64_t world, uint32_t *pane);

#endif
