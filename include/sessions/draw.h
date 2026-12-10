// How a client's screen is drawn (draw.rs, interfaces.md 3.5).
//
// The core composes every client's screen through its terminal model (tty.h): cursor,
// scroll region, margins, pen and modes are worked out there for every client, the window's
// included. Where the model would write escape codes, a client given a draw backend (the window
// link's cells) is handed the same operation instead, with the model (struct
// sessions_draw_terminal) it may read and, where draw.h lets it, move. A client with no backend is
// the escape-code terminal (the mirror), written by tty.c itself.
//
// A screen's modes and cursor styles are screen.h's (SESSIONS_MODE_*, SESSIONS_SCREEN_CURSOR_*).
#ifndef SESSIONS_DRAW_H
#define SESSIONS_DRAW_H

#include "base.h"
#include "language.h"

#include "platform/text.h"

struct sessions_core;

// The core's terminal model of one client, as a backend may read it (struct draw_terminal).
struct sessions_draw_terminal {
    // Bytes still unsent on the connection (0 for a window in process: its backend asks its outlet).
    size_t queued;
    // A block asked for (has_block): cells, microseconds.
    size_t block_cells;
    uint32_t block_us;
    // Size, and cell size in pixels (0 if unknown).
    uint32_t sx;
    uint32_t sy;
    uint32_t xpixel;
    uint32_t ypixel;
    // Cursor.
    uint32_t cx;
    uint32_t cy;
    // Scroll region, and margins.
    uint32_t rupper;
    uint32_t rlower;
    uint32_t rleft;
    uint32_t rright;
    // The screen's mode bits (SESSIONS_MODE_*).
    uint32_t mode;
    // Cursor style (SESSIONS_SCREEN_CURSOR_*), and colour (-1 default).
    int32_t cstyle;
    int32_t ccolour;
    // Cells discarded (the core adds them to the terminal's count).
    uint32_t discarding;
    // Left and right margins kept.
    bool margins;
    // Facts the core fills before each call and reads back after (draw.h's draw_terminal_*
    // calls): started (TTY_STARTED), blocked (TTY_BLOCK, a backend may set it), inherited
    // (TTY_INHERITED; a backend clearing it has taken it).
    bool started;
    bool blocked;
    bool inherited;
    bool has_block;
};

// A cell's look: attributes and colours as the core keeps them (struct draw_pen). The link's URI
// and ID are views for the call.
struct sessions_draw_pen {
    str link_uri;
    str link_id;
    int32_t fg;
    int32_t bg;
    int32_t us;
    uint16_t attr;
    bool has_link;
};

// Why a backend's client leaves (the window's exit message): its session ended (text the exit
// message, if any), the server ended, the move replaced it, or it was detached (text the
// session's name, if known).
enum sessions_draw_leaving_kind : uint8_t {
    SESSIONS_DRAW_LEAVING_SESSION_ENDED,
    SESSIONS_DRAW_LEAVING_SERVER_ENDED,
    SESSIONS_DRAW_LEAVING_REPLACED,
    SESSIONS_DRAW_LEAVING_DETACHED,
};

struct sessions_draw_leaving {
    // A view of the client's.
    str text;
    enum sessions_draw_leaving_kind kind;
    bool has_text;
};

// Termcap codes (enum tty_code_code), in the C's order: a backend is handed one, and the terminal
// keeps each one's name and type.
enum sessions_term_code : uint16_t {
    SESSIONS_TTYC_ACSC,
    SESSIONS_TTYC_AM,
    SESSIONS_TTYC_AX,
    SESSIONS_TTYC_BCE,
    SESSIONS_TTYC_BEL,
    SESSIONS_TTYC_BIDI,
    SESSIONS_TTYC_BLINK,
    SESSIONS_TTYC_BOLD,
    SESSIONS_TTYC_CIVIS,
    SESSIONS_TTYC_CLEAR,
    SESSIONS_TTYC_CLMG,
    SESSIONS_TTYC_CMG,
    SESSIONS_TTYC_CNORM,
    SESSIONS_TTYC_COLORS,
    SESSIONS_TTYC_CR,
    SESSIONS_TTYC_CS,
    SESSIONS_TTYC_CSR,
    SESSIONS_TTYC_CUB,
    SESSIONS_TTYC_CUB1,
    SESSIONS_TTYC_CUD,
    SESSIONS_TTYC_CUD1,
    SESSIONS_TTYC_CUF,
    SESSIONS_TTYC_CUF1,
    SESSIONS_TTYC_CUP,
    SESSIONS_TTYC_CUU,
    SESSIONS_TTYC_CUU1,
    SESSIONS_TTYC_CVVIS,
    SESSIONS_TTYC_DCH,
    SESSIONS_TTYC_DCH1,
    SESSIONS_TTYC_DIM,
    SESSIONS_TTYC_DL,
    SESSIONS_TTYC_DL1,
    SESSIONS_TTYC_DSBP,
    SESSIONS_TTYC_DSEKS,
    SESSIONS_TTYC_DSFCS,
    SESSIONS_TTYC_DSMG,
    SESSIONS_TTYC_E3,
    SESSIONS_TTYC_ECH,
    SESSIONS_TTYC_ED,
    SESSIONS_TTYC_EL,
    SESSIONS_TTYC_EL1,
    SESSIONS_TTYC_ENACS,
    SESSIONS_TTYC_ENBP,
    SESSIONS_TTYC_ENEKS,
    SESSIONS_TTYC_ENFCS,
    SESSIONS_TTYC_ENMG,
    SESSIONS_TTYC_FSL,
    SESSIONS_TTYC_HLS,
    SESSIONS_TTYC_HOME,
    SESSIONS_TTYC_HPA,
    SESSIONS_TTYC_ICH,
    SESSIONS_TTYC_ICH1,
    SESSIONS_TTYC_IL,
    SESSIONS_TTYC_IL1,
    SESSIONS_TTYC_INDN,
    SESSIONS_TTYC_INVIS,
    SESSIONS_TTYC_KCBT,
    SESSIONS_TTYC_KCUB1,
    SESSIONS_TTYC_KCUD1,
    SESSIONS_TTYC_KCUF1,
    SESSIONS_TTYC_KCUU1,
    SESSIONS_TTYC_KDC2,
    SESSIONS_TTYC_KDC3,
    SESSIONS_TTYC_KDC4,
    SESSIONS_TTYC_KDC5,
    SESSIONS_TTYC_KDC6,
    SESSIONS_TTYC_KDC7,
    SESSIONS_TTYC_KDCH1,
    SESSIONS_TTYC_KDN2,
    SESSIONS_TTYC_KDN3,
    SESSIONS_TTYC_KDN4,
    SESSIONS_TTYC_KDN5,
    SESSIONS_TTYC_KDN6,
    SESSIONS_TTYC_KDN7,
    SESSIONS_TTYC_KEND,
    SESSIONS_TTYC_KEND2,
    SESSIONS_TTYC_KEND3,
    SESSIONS_TTYC_KEND4,
    SESSIONS_TTYC_KEND5,
    SESSIONS_TTYC_KEND6,
    SESSIONS_TTYC_KEND7,
    SESSIONS_TTYC_KF1,
    SESSIONS_TTYC_KF10,
    SESSIONS_TTYC_KF11,
    SESSIONS_TTYC_KF12,
    SESSIONS_TTYC_KF13,
    SESSIONS_TTYC_KF14,
    SESSIONS_TTYC_KF15,
    SESSIONS_TTYC_KF16,
    SESSIONS_TTYC_KF17,
    SESSIONS_TTYC_KF18,
    SESSIONS_TTYC_KF19,
    SESSIONS_TTYC_KF2,
    SESSIONS_TTYC_KF20,
    SESSIONS_TTYC_KF21,
    SESSIONS_TTYC_KF22,
    SESSIONS_TTYC_KF23,
    SESSIONS_TTYC_KF24,
    SESSIONS_TTYC_KF25,
    SESSIONS_TTYC_KF26,
    SESSIONS_TTYC_KF27,
    SESSIONS_TTYC_KF28,
    SESSIONS_TTYC_KF29,
    SESSIONS_TTYC_KF3,
    SESSIONS_TTYC_KF30,
    SESSIONS_TTYC_KF31,
    SESSIONS_TTYC_KF32,
    SESSIONS_TTYC_KF33,
    SESSIONS_TTYC_KF34,
    SESSIONS_TTYC_KF35,
    SESSIONS_TTYC_KF36,
    SESSIONS_TTYC_KF37,
    SESSIONS_TTYC_KF38,
    SESSIONS_TTYC_KF39,
    SESSIONS_TTYC_KF4,
    SESSIONS_TTYC_KF40,
    SESSIONS_TTYC_KF41,
    SESSIONS_TTYC_KF42,
    SESSIONS_TTYC_KF43,
    SESSIONS_TTYC_KF44,
    SESSIONS_TTYC_KF45,
    SESSIONS_TTYC_KF46,
    SESSIONS_TTYC_KF47,
    SESSIONS_TTYC_KF48,
    SESSIONS_TTYC_KF49,
    SESSIONS_TTYC_KF5,
    SESSIONS_TTYC_KF50,
    SESSIONS_TTYC_KF51,
    SESSIONS_TTYC_KF52,
    SESSIONS_TTYC_KF53,
    SESSIONS_TTYC_KF54,
    SESSIONS_TTYC_KF55,
    SESSIONS_TTYC_KF56,
    SESSIONS_TTYC_KF57,
    SESSIONS_TTYC_KF58,
    SESSIONS_TTYC_KF59,
    SESSIONS_TTYC_KF6,
    SESSIONS_TTYC_KF60,
    SESSIONS_TTYC_KF61,
    SESSIONS_TTYC_KF62,
    SESSIONS_TTYC_KF63,
    SESSIONS_TTYC_KF7,
    SESSIONS_TTYC_KF8,
    SESSIONS_TTYC_KF9,
    SESSIONS_TTYC_KHOM2,
    SESSIONS_TTYC_KHOM3,
    SESSIONS_TTYC_KHOM4,
    SESSIONS_TTYC_KHOM5,
    SESSIONS_TTYC_KHOM6,
    SESSIONS_TTYC_KHOM7,
    SESSIONS_TTYC_KHOME,
    SESSIONS_TTYC_KIC2,
    SESSIONS_TTYC_KIC3,
    SESSIONS_TTYC_KIC4,
    SESSIONS_TTYC_KIC5,
    SESSIONS_TTYC_KIC6,
    SESSIONS_TTYC_KIC7,
    SESSIONS_TTYC_KICH1,
    SESSIONS_TTYC_KIND,
    SESSIONS_TTYC_KLFT2,
    SESSIONS_TTYC_KLFT3,
    SESSIONS_TTYC_KLFT4,
    SESSIONS_TTYC_KLFT5,
    SESSIONS_TTYC_KLFT6,
    SESSIONS_TTYC_KLFT7,
    SESSIONS_TTYC_KMOUS,
    SESSIONS_TTYC_KNP,
    SESSIONS_TTYC_KNXT2,
    SESSIONS_TTYC_KNXT3,
    SESSIONS_TTYC_KNXT4,
    SESSIONS_TTYC_KNXT5,
    SESSIONS_TTYC_KNXT6,
    SESSIONS_TTYC_KNXT7,
    SESSIONS_TTYC_KPP,
    SESSIONS_TTYC_KPRV2,
    SESSIONS_TTYC_KPRV3,
    SESSIONS_TTYC_KPRV4,
    SESSIONS_TTYC_KPRV5,
    SESSIONS_TTYC_KPRV6,
    SESSIONS_TTYC_KPRV7,
    SESSIONS_TTYC_KRI,
    SESSIONS_TTYC_KRIT2,
    SESSIONS_TTYC_KRIT3,
    SESSIONS_TTYC_KRIT4,
    SESSIONS_TTYC_KRIT5,
    SESSIONS_TTYC_KRIT6,
    SESSIONS_TTYC_KRIT7,
    SESSIONS_TTYC_KUP2,
    SESSIONS_TTYC_KUP3,
    SESSIONS_TTYC_KUP4,
    SESSIONS_TTYC_KUP5,
    SESSIONS_TTYC_KUP6,
    SESSIONS_TTYC_KUP7,
    SESSIONS_TTYC_MS,
    SESSIONS_TTYC_NOBR,
    SESSIONS_TTYC_OL,
    SESSIONS_TTYC_OP,
    SESSIONS_TTYC_RECT,
    SESSIONS_TTYC_REV,
    SESSIONS_TTYC_RGB,
    SESSIONS_TTYC_RI,
    SESSIONS_TTYC_RIN,
    SESSIONS_TTYC_RMACS,
    SESSIONS_TTYC_RMCUP,
    SESSIONS_TTYC_RMKX,
    SESSIONS_TTYC_SE,
    SESSIONS_TTYC_SETAB,
    SESSIONS_TTYC_SETAF,
    SESSIONS_TTYC_SETAL,
    SESSIONS_TTYC_SETRGBB,
    SESSIONS_TTYC_SETRGBF,
    SESSIONS_TTYC_SETULC,
    SESSIONS_TTYC_SETULC1,
    SESSIONS_TTYC_SGR0,
    SESSIONS_TTYC_SITM,
    SESSIONS_TTYC_SMACS,
    SESSIONS_TTYC_SMCUP,
    SESSIONS_TTYC_SMKX,
    SESSIONS_TTYC_SMOL,
    SESSIONS_TTYC_SMSO,
    SESSIONS_TTYC_SMUL,
    SESSIONS_TTYC_SMULX,
    SESSIONS_TTYC_SMXX,
    SESSIONS_TTYC_SXL,
    SESSIONS_TTYC_SS,
    SESSIONS_TTYC_SWD,
    SESSIONS_TTYC_SYNC,
    SESSIONS_TTYC_TC,
    SESSIONS_TTYC_TSL,
    SESSIONS_TTYC_U8,
    SESSIONS_TTYC_VPA,
    SESSIONS_TTYC_XT,
};

// How many there are (tty_term_ncodes).
#define SESSIONS_TTYC_COUNT 232u

// A client's drawing other than escape codes (struct draw_backend): each call is draw.h's, given
// the backend's own data. The text a call is given is a view for the call. The backend sends what
// it makes itself, as records to its window in process (ORD-565), and tells the taps
// (sessions_draw_sent_window).
struct sessions_draw_backend_ops {
    const char *name;
    void (*start)(void *data, struct sessions_draw_terminal *dt);
    void (*stop)(void *data, struct sessions_draw_terminal *dt);
    // A terminal code the core would send, with s1 and s2 when not nullptr. This, put, putn and
    // control may move the cursor in the model they are handed (cx, cy): the core keeps where
    // they leave it.
    void (*code)(void *data, struct sessions_draw_terminal *dt, enum sessions_term_code code, int32_t a, int32_t b,
                 int32_t c, const str *s1, const str *s2);
    // One character of width cells, and bytes making width cells.
    void (*put)(void *data, struct sessions_draw_terminal *dt, str bytes, uint32_t width);
    void (*putn)(void *data, struct sessions_draw_terminal *dt, str bytes, uint32_t width);
    void (*control)(void *data, struct sessions_draw_terminal *dt, uint8_t ch);
    void (*clear)(void *data, struct sessions_draw_terminal *dt, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny);
    // A row's size (grid line flags' SIZE bits).
    void (*line_size)(void *data, struct sessions_draw_terminal *dt, uint32_t py, int32_t size);
    void (*attributes)(void *data, struct sessions_draw_terminal *dt, const struct sessions_draw_pen *pen);
    void (*discard)(void *data, struct sessions_draw_terminal *dt);
    void (*flush)(void *data, struct sessions_draw_terminal *dt);
    void (*title)(void *data, struct sessions_draw_terminal *dt, str title);
    void (*path)(void *data, struct sessions_draw_terminal *dt, str path);
    void (*mouse_mode)(void *data, struct sessions_draw_terminal *dt, uint32_t mode);
    void (*bell)(void *data, struct sessions_draw_terminal *dt);
    void (*raise)(void *data, struct sessions_draw_terminal *dt);
    void (*selection)(void *data, struct sessions_draw_terminal *dt, str flags, str bytes);
    void (*set_colours)(void *data, struct sessions_draw_terminal *dt, int32_t fg, int32_t bg, const uint32_t *palette,
                        size_t count);
    // A palette entry as the client knows it, -1 if it doesn't.
    int32_t (*palette)(void *data, struct sessions_draw_terminal *dt, uint32_t idx);
    void (*exit)(void *data, struct sessions_draw_terminal *dt, const struct sessions_draw_leaving *leaving);
    // Frees the backend's data (the Rust's Drop).
    void (*free)(void *data);
};

struct sessions_draw_backend {
    const struct sessions_draw_backend_ops *ops;
    void *data;
};

// A picture a pane placed, as the in-band dialect delivers it (draw.h's struct draw_picture): its
// pixels are a view for the call.
struct sessions_draw_picture {
    str pixels;
    uint32_t id;
    uint32_t at_id;
    uint32_t width;
    uint32_t height;
    uint32_t cols;
    uint32_t rows;
    uint32_t bpp;
};

// How a terminal reply is taken by the in-band dialect: its first *read bytes were the
// dialect's, it isn't the dialect's, or it is only part of one of its replies.
enum sessions_dialect_reply : uint8_t {
    SESSIONS_DIALECT_READ,
    SESSIONS_DIALECT_NOT_MINE,
    SESSIONS_DIALECT_PARTIAL,
};

// The in-band dialect a piece adds to the escape-code terminal (terminal_dialect_register: the
// window link's at-protocol for terminal clients), which tty.c calls.
struct sessions_terminal_dialect {
    void (*hello)(struct sessions_core *core, uint32_t client);
    enum sessions_dialect_reply (*reply)(struct sessions_core *core, uint32_t client, str bytes, size_t *read);
    void (*reset)(struct sessions_core *core, uint32_t client);
    bool (*speaks)(const struct sessions_core *core, uint32_t client);
    // Cells of a picture placed for a client (draw_dialect_place): at x, y on the terminal, from
    // the picture's cell sc, sr, nx by ny of them.
    void (*place)(struct sessions_core *core, uint32_t client, const struct sessions_draw_picture *picture, uint32_t x,
                  uint32_t y, uint32_t sc, uint32_t sr, uint32_t nx, uint32_t ny);
    // A picture gone.
    void (*drop)(struct sessions_core *core, uint32_t picture);
};

// A picture gone, told to each terminal that may hold it by the registry's dialect
// (draw_dialect_drop); nothing with no dialect.
void sessions_draw_dialect_drop(struct sessions_core *core, uint32_t picture);

// What a backend sent its window, told to the registry's taps (m borrowed).
void sessions_draw_sent_window(struct sessions_core *core, uint32_t client, const struct lang_to_window *m);

#endif
