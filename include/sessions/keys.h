// Keys: names (key-string.c), a character's key code (utf8.c's packing), the event a binding
// runs with, and a compiled handler. The key codes themselves are ix/platform's.
#ifndef SESSIONS_KEYS_H
#define SESSIONS_KEYS_H

#include "base.h"
#include "platform/keys.h"

struct sessions_core;
struct sessions_sink;

// A mouse event as the client read it (struct mouse_event), every field the C keeps: the position
// now (x, y, b), the last (lx, ly, lb) and the offset (ox, oy) it was read at, what it is over by
// number, and the SGR report (sgr_type, sgr_b) input-keys.c re-encodes.
struct sessions_mouse {
    bool valid;
    bool ignore;
    uint32_t x;
    uint32_t y;
    uint32_t b;
    uint32_t lx;
    uint32_t ly;
    uint32_t lb;
    uint32_t ox;
    uint32_t oy;
    // The status line row it is on (statusat), when has_status_at, and how many there are.
    bool has_status_at;
    uint32_t status_at;
    uint32_t status_lines;
    bool has_session;
    uint32_t session;
    bool has_tab;
    uint32_t tab;
    bool has_pane;
    uint32_t pane;
    uint32_t sgr_type;
    uint32_t sgr_b;
};

// A key or mouse event as the client delivered it (struct key_event).
struct sessions_key_event {
    platform_key_code key;
    bool has_mouse;
    struct sessions_mouse mouse;
};

// A key with no mouse event.
struct sessions_key_event sessions_key_event_of_key(platform_key_code key);

// What a command or handler ends with (enum cmd_retval).
enum sessions_cmd_result {
    SESSIONS_CMD_NORMAL,
    SESSIONS_CMD_ERROR,
    // Waits for something (a job, a prompt, a client); the queue's continue resumes it.
    SESSIONS_CMD_WAIT,
    SESSIONS_CMD_STOP,
};

// A compiled function the registry has by a name (kb ordos-builtins-compiled-not-scripted): the world's own
// behaviour, which a key, mouse event, menu pick or hook calls. A binding holds the function and its data
// (SESSIONS_ACTION_CALL), never the name: the name is only where a person types or reads one (`key bind ... handler
// <name>`, `key list`, the palette) and what the move carries, each resolved to the function once, as it is bound.
// Its note says what it does.
struct sessions_key_press;
struct sessions_handler {
    const char *name;
    const char *note;
    // Search words the at menu's palette adds to its row.
    const char *tags;
    // Listed in the at menu's palette as a command a person picks (the aliases were).
    bool listed;
    // The function, called as its key is pressed, with nothing queued or printed (kb
    // ix-is-functions-commands-only-in-the-shell). data is its own, given to it each time, and lives as long as the
    // process.
    void (*call)(struct sessions_core *core, const struct sessions_key_press *press, const void *data);
    const void *data;
};

// The key a name is (key_string_lookup_string): "None" is PLATFORM_KEYC_NONE, an unknown name is
// PLATFORM_KEYC_UNKNOWN.
platform_key_code sessions_key_lookup_string(str name);
// The same, false for an unknown name.
bool sessions_key_from_name(str name, platform_key_code *out);
// A key's name appended to out, with its flags in brackets after it when with_flags ([LKCIBS]).
void sessions_key_lookup_key(struct buf *out, platform_key_code key, bool with_flags);
// A key's name without flags, appended to out.
void sessions_key_name(struct buf *out, platform_key_code key);
// A key as a person reads it, appended to out: "Ctrl+Shift+T", "Alt+Tab", "PgUp", where its name is "C-S-t", "M-Tab"
// and "PPage".
void sessions_key_words(struct buf *out, platform_key_code key);

// A character's key: its UTF-8 size in bits 24-28 and width plus one in bits 29-31. Up to three
// bytes the low bits are the bytes themselves, exactly as tmux packs them; a four-byte character
// carries its code point there, where tmux kept an index into a table of the process's own.
platform_key_code sessions_key_unicode(uint32_t ch);
// The character a Unicode key is (sessions_key_unicode's inverse); false for a key with no size.
bool sessions_key_unicode_char(platform_key_code key, uint32_t *ch);

#endif
