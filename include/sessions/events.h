// The core's events (interfaces.md 3.2): listeners are called in registration order at the moment
// the core reaches that point, with the numbers of what changed. Nothing queues, nothing polls.
// An event's text is borrowed for the call.
#ifndef SESSIONS_EVENTS_H
#define SESSIONS_EVENTS_H

#include "base.h"
#include "platform.h"

#include "sessions/options.h"

struct sessions_core;

enum sessions_event_kind {
    // The server started; handed_over when a move started it (a fresh one deletes the output
    // recording, a moved one doesn't).
    SESSIONS_EVENT_SERVER_STARTED,
    SESSIONS_EVENT_LISTENING,
    // The server is ending; handed names the build it was handed to by a move.
    SESSIONS_EVENT_SERVER_ENDING,
    SESSIONS_EVENT_LOOP_PASS,
    // The pass's queues have run and its clients been drawn (EVENT_LOOP_DONE): what waits for a
    // quiet server (the move) looks now, when nothing a client sent this pass is still queued.
    SESSIONS_EVENT_LOOP_DONE,
    SESSIONS_EVENT_CHILD_EXITED,
    SESSIONS_EVENT_PANE_SPAWNED,
    // A pane's screen was reset (tty_at_pane_reset's event).
    SESSIONS_EVENT_PANE_RESET,
    SESSIONS_EVENT_PANE_EXITED,
    SESSIONS_EVENT_PANE_GONE,
    SESSIONS_EVENT_TAB_CLOSED,
    SESSIONS_EVENT_SESSION_CREATED,
    SESSIONS_EVENT_SESSION_RENAMED,
    SESSIONS_EVENT_SESSION_CLOSED,
    SESSIONS_EVENT_CLIENT_ATTACHED,
    SESSIONS_EVENT_CLIENT_LOST,
    SESSIONS_EVENT_OPTION_CHANGED,
    // options_push_changes: the core's areas react to their options (options_seams.c).
    SESSIONS_EVENT_OPTION_APPLIED,
    SESSIONS_EVENT_ENVIRONMENT_CHANGED,
    // config load is about to read a file (EVENT_CONFIG_SOURCING), and has read it.
    SESSIONS_EVENT_CONFIG_SOURCING,
    SESSIONS_EVENT_CONFIG_SOURCED,
    SESSIONS_EVENT_DEFAULTS,
    // What the server reads and runs once the defaults are set (EVENT_DEFAULTS_LATE): at start,
    // or for a build that took over a running one, once it has the old build's state.
    SESSIONS_EVENT_DEFAULTS_LATE,
    // tmux's control notifications (notify.c), with what they are about.
    SESSIONS_EVENT_NOTIFICATION,
    SESSIONS_EVENT_CHANNEL_SIGNALLED,
    SESSIONS_EVENT_ERROR_LOGGED,
    // Every client has been drawn (EVENT_DRAWN), and one client was (EVENT_CLIENT_REDRAWN).
    SESSIONS_EVENT_DRAWN,
    SESSIONS_EVENT_CLIENT_REDRAWN,
    // A fatal on the loop (a real fault has no core: the platform's upcall tells flight).
    SESSIONS_EVENT_CRASHING,
    // A format being expanded (flight's last expansions).
    SESSIONS_EVENT_FORMAT_EXPANDING,
    // A client was put on a session (EVENT_CLIENT_SESSION), the first time or again.
    SESSIONS_EVENT_CLIENT_SESSION,
    // A global key with no binding (KEYC_NONE: the key trace's press), when it went down and what
    // was in front.
    SESSIONS_EVENT_KEY_PRESSED,
    SESSIONS_EVENT_COMMAND_RUN,
    SESSIONS_EVENT_KEY_READ,
    SESSIONS_EVENT_KEY_TAKEN,
    // A key was written to a pane, and its program answered (key trace).
    SESSIONS_EVENT_KEY_SENT,
    SESSIONS_EVENT_KEY_ANSWERED,
    SESSIONS_EVENT_TOOL_CONNECTED,
};

struct sessions_event_field {
    str name;
    str value;
};

// One event: its kind and, in the member of that name, what it carries. An optional number or
// text has its has_ flag. The members are a struct's, not a union's: a listener reads its kind's
// member straight, with no accessor to check the tag (kb c-world-zones-and-rules), and an event is
// a value on the stack for as long as it is raised.
struct sessions_event {
    enum sessions_event_kind kind;
    struct {
        struct {
            bool handed_over;
        } server_started;
        struct {
            bool has_handed;
            str handed;
            str why;
        } server_ending;
        struct {
            uint32_t pid;
            struct platform_exit_status status;
        } child_exited;
        struct {
            uint32_t pane;
            uint32_t pid;
        } pane_spawned;
        // PANE_RESET, PANE_EXITED, PANE_GONE, KEY_SENT and KEY_ANSWERED.
        uint32_t pane;
        // TAB_CLOSED.
        uint32_t tab;
        // SESSION_CREATED, SESSION_RENAMED and SESSION_CLOSED.
        uint32_t session;
        // CLIENT_ATTACHED, CLIENT_LOST and CLIENT_REDRAWN.
        uint32_t client;
        struct {
            str name;
            struct sessions_place place;
        } option_changed;
        struct {
            str name;
        } option_applied;
        struct {
            bool has_session;
            uint32_t session;
            str name;
            bool has_value;
            str value;
        } environment_changed;
        // CONFIG_SOURCING and CONFIG_SOURCED.
        struct {
            str path;
        } config;
        struct {
            str name;
            bool has_client;
            uint32_t client;
            bool has_session;
            uint32_t session;
            bool has_tab;
            uint32_t tab;
            bool has_pane;
            uint32_t pane;
            bool has_text;
            str text;
        } notification;
        struct {
            str channel;
        } channel_signalled;
        struct {
            str text;
            const struct sessions_event_field *fields;
            size_t field_count;
        } error_logged;
        struct {
            str why;
        } crashing;
        struct {
            str format;
        } format_expanding;
        struct {
            uint32_t client;
            uint32_t session;
            bool first;
        } client_session;
        struct {
            uint64_t at;
            bool has_foreground;
            uint32_t foreground;
        } key_pressed;
        struct {
            str noun_verb;
        } command_run;
        struct {
            uint32_t client;
            platform_key_code key;
        } key_read;
        struct {
            uint32_t client;
            platform_key_code key;
            str reason;
        } key_taken;
        struct {
            uint32_t pid;
        } tool_connected;
    };
};

// What a listener is: a function of the core and the event, with the data it was registered with.
typedef void sessions_listener_fn(struct sessions_core *core, const struct sessions_event *event, void *data);

struct sessions_listener {
    sessions_listener_fn *fn;
    void *data;
};

#endif
