// A mouse event to its key (server_client_check_mouse, chunk 10): the button byte's parts, where an
// event is, and the key that names both. tmux spells each key out in a switch of some 1,500 lines;
// keys.h lays the keys out by name, then button, then place, so here they are worked out from that
// layout.
#ifndef SESSIONS_MOUSE_H
#define SESSIONS_MOUSE_H

#include "base.h"

#include "platform/keys.h"

// The button byte (MOUSE_MASK_*, MOUSE_WHEEL_*, MOUSE_BUTTON_*).
#define SESSIONS_MOUSE_MASK_BUTTONS 195u
#define SESSIONS_MOUSE_MASK_SHIFT 4u
#define SESSIONS_MOUSE_MASK_META 8u
#define SESSIONS_MOUSE_MASK_CTRL 16u
#define SESSIONS_MOUSE_MASK_DRAG 32u
#define SESSIONS_MOUSE_MASK_MODIFIERS (SESSIONS_MOUSE_MASK_SHIFT | SESSIONS_MOUSE_MASK_META | SESSIONS_MOUSE_MASK_CTRL)
#define SESSIONS_MOUSE_WHEEL_UP 64u
#define SESSIONS_MOUSE_WHEEL_DOWN 65u
#define SESSIONS_MOUSE_BUTTON_1 0u
#define SESSIONS_MOUSE_BUTTON_2 1u
#define SESSIONS_MOUSE_BUTTON_3 2u
#define SESSIONS_MOUSE_BUTTON_6 66u
#define SESSIONS_MOUSE_BUTTON_7 67u
#define SESSIONS_MOUSE_BUTTON_8 128u
#define SESSIONS_MOUSE_BUTTON_9 129u
#define SESSIONS_MOUSE_BUTTON_10 130u
#define SESSIONS_MOUSE_BUTTON_11 131u

// The multiple click timeout in milliseconds (KEYC_CLICK_TIMEOUT).
#define SESSIONS_MOUSE_CLICK_TIMEOUT 300u

// The button a byte names, without its modifiers and drag (MOUSE_BUTTONS); whether it is a wheel
// (MOUSE_WHEEL), a drag (MOUSE_DRAG) or a release (MOUSE_RELEASE).
uint32_t sessions_mouse_buttons(uint32_t b);
bool sessions_mouse_wheel(uint32_t b);
bool sessions_mouse_drag(uint32_t b);
bool sessions_mouse_release(uint32_t b);

// Where a mouse event is (enum mouse_where), in tmux's order: the click sequence compares it as a
// number.
enum sessions_mouse_where : uint8_t {
    SESSIONS_MOUSE_NOWHERE,
    SESSIONS_MOUSE_PANE,
    SESSIONS_MOUSE_STATUS,
    SESSIONS_MOUSE_STATUS_LEFT,
    SESSIONS_MOUSE_STATUS_RIGHT,
    SESSIONS_MOUSE_STATUS_DEFAULT,
    SESSIONS_MOUSE_BORDER,
    SESSIONS_MOUSE_SCROLLBAR_UP,
    SESSIONS_MOUSE_SCROLLBAR_SLIDER,
    SESSIONS_MOUSE_SCROLLBAR_DOWN,
};

// The key names in keys.h's order after KEYC_DOUBLECLICK: each a group of nine places, the button
// ones a group per button.
enum sessions_mouse_name : uint8_t {
    SESSIONS_MOUSE_NAME_MOVE,
    SESSIONS_MOUSE_NAME_DOWN,
    SESSIONS_MOUSE_NAME_UP,
    SESSIONS_MOUSE_NAME_DRAG,
    SESSIONS_MOUSE_NAME_DRAG_END,
    SESSIONS_MOUSE_NAME_WHEEL_UP,
    SESSIONS_MOUSE_NAME_WHEEL_DOWN,
    SESSIONS_MOUSE_NAME_SECOND,
    SESSIONS_MOUSE_NAME_DOUBLE,
    SESSIONS_MOUSE_NAME_TRIPLE,
};

// The key for a name, button and place, as keys.h lays them out; false where it has none.
bool sessions_mouse_key(enum sessions_mouse_name name, uint32_t button, enum sessions_mouse_where where,
                        platform_key_code *key);
// A key with the modifiers the button byte carries.
platform_key_code sessions_mouse_with_modifiers(platform_key_code key, uint32_t b);

#endif
