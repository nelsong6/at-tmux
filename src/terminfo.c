// The built-in terminfo (terminfo.h): ix/platform's terminfo.rs, which moved here.
//
// Not from a tmux file: the table is the Windows build's own (win32-terminfo.c), which carries no
// copyright line of its own.
// ISC licence: see COPYING.
#include "sessions/terminfo.h"

#define TERMINFO_S(n, v) {STR(n), {STR(v), 0, SESSIONS_TERMINFO_STRING}}
#define TERMINFO_N(n, v) {STR(n), {{"", 0}, v, SESSIONS_TERMINFO_NUMBER}}
#define TERMINFO_F(n, v) {STR(n), {{"", 0}, v, SESSIONS_TERMINFO_FLAG}}

const struct sessions_terminfo_entry sessions_terminfo_table[] = {
    // Boolean capabilities.
    TERMINFO_F("am", 1),
    TERMINFO_F("bce", 1),
    TERMINFO_F("AX", 1),
    TERMINFO_F("hs", 0),
    TERMINFO_F("mir", 1),
    TERMINFO_F("xenl", 1),
    // Numeric capabilities.
    TERMINFO_N("colors", 256),
    TERMINFO_N("cols", 80),
    TERMINFO_N("lines", 24),
    TERMINFO_N("pairs", 32767),
    // Cursor movement.
    TERMINFO_S("cup", "\x1b[%i%p1%d;%p2%dH"),
    TERMINFO_S("cub1", "\x08"),
    TERMINFO_S("cub", "\x1b[%p1%dD"),
    TERMINFO_S("cud1", "\x0a"),
    TERMINFO_S("cud", "\x1b[%p1%dB"),
    TERMINFO_S("cuf1", "\x1b[C"),
    TERMINFO_S("cuf", "\x1b[%p1%dC"),
    TERMINFO_S("cuu1", "\x1b[A"),
    TERMINFO_S("cuu", "\x1b[%p1%dA"),
    TERMINFO_S("home", "\x1b[H"),
    TERMINFO_S("hpa", "\x1b[%i%p1%dG"),
    // Scrolling.
    TERMINFO_S("csr", "\x1b[%i%p1%d;%p2%dr"),
    TERMINFO_S("indn", "\x1b[%p1%dS"),
    TERMINFO_S("ind", "\x0a"),
    TERMINFO_S("ri", "\x1bM"),
    TERMINFO_S("rin", "\x1b[%p1%dT"),
    // Editing.
    TERMINFO_S("clear", "\x1b[H\x1b[2J"),
    TERMINFO_S("ed", "\x1b[J"),
    TERMINFO_S("el", "\x1b[K"),
    TERMINFO_S("el1", "\x1b[1K"),
    TERMINFO_S("ech", "\x1b[%p1%dX"),
    TERMINFO_S("dch1", "\x1b[P"),
    TERMINFO_S("dch", "\x1b[%p1%dP"),
    TERMINFO_S("dl1", "\x1b[M"),
    TERMINFO_S("dl", "\x1b[%p1%dM"),
    TERMINFO_S("ich", "\x1b[%p1%d@"),
    TERMINFO_S("il1", "\x1b[L"),
    TERMINFO_S("il", "\x1b[%p1%dL"),
    // Attributes.
    TERMINFO_S("bold", "\x1b[1m"),
    TERMINFO_S("dim", "\x1b[2m"),
    TERMINFO_S("sitm", "\x1b[3m"),
    TERMINFO_S("smul", "\x1b[4m"),
    TERMINFO_S("blink", "\x1b[5m"),
    TERMINFO_S("rev", "\x1b[7m"),
    TERMINFO_S("invis", "\x1b[8m"),
    TERMINFO_S("smxx", "\x1b[9m"),
    TERMINFO_S("sgr0", "\x1b(B\x1b[m"),
    TERMINFO_S("ritm", "\x1b[23m"),
    TERMINFO_S("rmul", "\x1b[24m"),
    TERMINFO_S("rmxx", "\x1b[29m"),
    // Colours.
    TERMINFO_S("setaf", "\x1b[%?%p1%{8}%<%t3%p1%d%e%p1%{16}%<%t9%p1%{8}%-%d%e38;5;%p1%d%;m"),
    TERMINFO_S("setab", "\x1b[%?%p1%{8}%<%t4%p1%d%e%p1%{16}%<%t10%p1%{8}%-%d%e48;5;%p1%d%;m"),
    TERMINFO_S("op", "\x1b[39;49m"),
    // Cursor visibility.
    TERMINFO_S("civis", "\x1b[?25l"),
    TERMINFO_S("cnorm", "\x1b[?12l\x1b[?25h"),
    TERMINFO_S("cvvis", "\x1b[?12;25h"),
    // Alternate screen.
    TERMINFO_S("smcup", "\x1b[?1049h\x1b[22;0;0t"),
    TERMINFO_S("rmcup", "\x1b[?1049l\x1b[23;0;0t"),
    // Keypad.
    TERMINFO_S("smkx", "\x1b[?1h\x1b="),
    TERMINFO_S("rmkx", "\x1b[?1l\x1b>"),
    // Tabs.
    TERMINFO_S("ht", "\x09"),
    TERMINFO_S("tbc", "\x1b[3g"),
    TERMINFO_S("hts", "\x1bH"),
    // Bell.
    TERMINFO_S("bel", "\x07"),
    // Misc.
    TERMINFO_S("cr", "\x0d"),
    TERMINFO_S("E3", "\x1b[3J"),
    TERMINFO_S("enacs", ""),
    TERMINFO_S("smacs", "\x1b(0"),
    TERMINFO_S("rmacs", "\x1b(B"),
    // ACS characters (box drawing).
    TERMINFO_S("acsc", "``aaffggiijjkkllmmnnooppqqrrssttuuvvwwxxyyzz{{||}}~~"),
    // Status line.
    TERMINFO_S("tsl", "\x1b]0;"),
    TERMINFO_S("fsl", "\x07"),
    // Key codes.
    TERMINFO_S("kcub1", "\x1bOD"),
    TERMINFO_S("kcuf1", "\x1bOC"),
    TERMINFO_S("kcuu1", "\x1bOA"),
    TERMINFO_S("kcud1", "\x1bOB"),
    TERMINFO_S("kbs", "\x7f"),
    TERMINFO_S("kdch1", "\x1b[3~"),
    TERMINFO_S("khome", "\x1bOH"),
    TERMINFO_S("kend", "\x1bOF"),
    TERMINFO_S("kpp", "\x1b[5~"),
    TERMINFO_S("knp", "\x1b[6~"),
    TERMINFO_S("kich1", "\x1b[2~"),
    TERMINFO_S("kcbt", "\x1b[Z"),
    TERMINFO_S("kf1", "\x1bOP"),
    TERMINFO_S("kf2", "\x1bOQ"),
    TERMINFO_S("kf3", "\x1bOR"),
    TERMINFO_S("kf4", "\x1bOS"),
    TERMINFO_S("kf5", "\x1b[15~"),
    TERMINFO_S("kf6", "\x1b[17~"),
    TERMINFO_S("kf7", "\x1b[18~"),
    TERMINFO_S("kf8", "\x1b[19~"),
    TERMINFO_S("kf9", "\x1b[20~"),
    TERMINFO_S("kf10", "\x1b[21~"),
    TERMINFO_S("kf11", "\x1b[23~"),
    TERMINFO_S("kf12", "\x1b[24~"),
    // Mouse; tty_update_mode() enables mouse reporting only if this is set.
    TERMINFO_S("kmous", "\x1b[<"),
    // Bracketed paste.
    TERMINFO_S("Enbp", "\x1b[?2004h"),
    TERMINFO_S("Dsbp", "\x1b[?2004l"),
    // Extended key sequences (modifiers).
    TERMINFO_S("Eneks", "\x1b[>4;1m"),
    TERMINFO_S("Dseks", "\x1b[>4;0m"),
    // Focus events.
    TERMINFO_S("Enfcs", "\x1b[?1004h"),
    TERMINFO_S("Dsfcs", "\x1b[?1004l"),
    // Cursor style (DECSCUSR).
    TERMINFO_S("Cs", "\x1b[%p1%d q"),
    TERMINFO_S("Cr", "\x1b[2 q"),
    // Hyperlinks.
    TERMINFO_S("Hls", "\x1b]8;%p1%s;%p2%s\x1b\\"),
};

const size_t sessions_terminfo_count = sizeof sessions_terminfo_table / sizeof sessions_terminfo_table[0];

#undef TERMINFO_S
#undef TERMINFO_N
#undef TERMINFO_F

bool sessions_terminfo_find(str name, struct sessions_terminfo_value *out) {
    for (size_t i = 0; i < sessions_terminfo_count; i++) {
        if (str_eq(sessions_terminfo_table[i].name, name)) {
            *out = sessions_terminfo_table[i].value;
            return true;
        }
    }
    return false;
}

void sessions_terminfo_value_text(size_t i, struct buf *out) {
    const struct sessions_terminfo_value *v = &sessions_terminfo_table[i].value;
    switch (v->kind) {
    case SESSIONS_TERMINFO_STRING:
        buf_put(out, v->string);
        break;
    case SESSIONS_TERMINFO_NUMBER:
    case SESSIONS_TERMINFO_FLAG:
        buf_format(out, "%d", (int)v->number);
        break;
    }
}

enum : size_t {
    TERMINFO_STACK_SIZE = 32,
    TERMINFO_BUF_SIZE = 4096,
};

struct terminfo_slot {
    bool is_string;
    int64_t number;
    str string;
};

static int64_t terminfo_slot_int(struct terminfo_slot s) {
    return s.is_string ? 0 : s.number;
}

// The number on top of the stack, taken off; 0 when it is empty.
static int64_t terminfo_pop(const struct terminfo_slot *stack, size_t *depth) {
    if (*depth == 0) {
        return 0;
    }
    *depth -= 1;
    return terminfo_slot_int(stack[*depth]);
}

// From the 't' or 'e' at i, the index of the matching %e (when to_else) or %; at this depth, on
// its letter; at the end of the string, the last byte (the C's p--).
static size_t terminfo_skip(str s, size_t i, bool to_else) {
    int depth = 0;
    for (;;) {
        i++;
        if (i >= s.len) {
            return s.len - 1;
        }
        if (s.ptr[i] != '%') {
            continue;
        }
        i++;
        if (i >= s.len) {
            return s.len - 1;
        }
        switch (s.ptr[i]) {
        case '?':
            depth++;
            break;
        case ';':
            if (depth == 0) {
                return i;
            }
            depth--;
            break;
        case 'e':
            if (to_else && depth == 0) {
                return i;
            }
            break;
        default:
            break;
        }
    }
}

void sessions_tparm(str cap, const struct sessions_tparm_arg *args, size_t count, struct buf *out) {
    struct terminfo_slot p[9];
    for (size_t i = 0; i < 9; i++) {
        p[i] = (struct terminfo_slot){false, 0, {"", 0}};
        if (i < count) {
            p[i] = (struct terminfo_slot){args[i].is_string, args[i].number, args[i].string};
        }
    }
    struct terminfo_slot stack[TERMINFO_STACK_SIZE];
    size_t depth = 0;
    size_t start = out->len, i = 0;
#define TERMINFO_LEN (out->len - start)
    while (i < cap.len && TERMINFO_LEN < TERMINFO_BUF_SIZE - 16) {
        char c = cap.ptr[i];
        if (c != '%') {
            buf_put_byte(out, c);
            i++;
            continue;
        }
        i++;
        if (i >= cap.len) {
            break;
        }
        char op = cap.ptr[i];
        switch (op) {
        case '%':
            buf_put_byte(out, '%');
            break;
        case 'p':
            i++;
            if (i < cap.len && cap.ptr[i] >= '1' && cap.ptr[i] <= '9' && depth < TERMINFO_STACK_SIZE) {
                stack[depth++] = p[cap.ptr[i] - '1'];
            }
            break;
        case 'd':
            buf_format(out, "%d", (int32_t)terminfo_pop(stack, &depth));
            break;
        case 'c':
            buf_put_byte(out, (char)(uint8_t)terminfo_pop(stack, &depth));
            break;
        case 's':
            if (depth > 0) {
                struct terminfo_slot v = stack[--depth];
                if (v.is_string) {
                    for (size_t k = 0; k < v.string.len && TERMINFO_LEN < TERMINFO_BUF_SIZE - 1; k++) {
                        buf_put_byte(out, v.string.ptr[k]);
                    }
                }
            }
            break;
        case '{': {
            size_t j = i + 1;
            int64_t n = 0;
            while (j < cap.len && cap.ptr[j] >= '0' && cap.ptr[j] <= '9') {
                n = n * 10 + (cap.ptr[j] - '0');
                j++;
            }
            if (j < cap.len && cap.ptr[j] == '}') {
                if (depth < TERMINFO_STACK_SIZE) {
                    stack[depth++] = (struct terminfo_slot){false, n, {"", 0}};
                }
                i = j;
            } else {
                // Malformed: what follows the { is read as text.
                i = j - 1;
            }
            break;
        }
        case 'i':
            p[0] = (struct terminfo_slot){false, terminfo_slot_int(p[0]) + 1, {"", 0}};
            p[1] = (struct terminfo_slot){false, terminfo_slot_int(p[1]) + 1, {"", 0}};
            break;
        case '+':
        case '-':
        case '*':
        case '/':
        case '<':
        case '>':
        case '=':
            if (depth >= 2) {
                int64_t b = terminfo_slot_int(stack[--depth]);
                int64_t a = terminfo_slot_int(stack[--depth]);
                int64_t r = 0;
                switch (op) {
                case '+':
                    r = (int64_t)((uint64_t)a + (uint64_t)b);
                    break;
                case '-':
                    r = (int64_t)((uint64_t)a - (uint64_t)b);
                    break;
                case '*':
                    r = (int64_t)((uint64_t)a * (uint64_t)b);
                    break;
                case '/':
                    r = b != 0 && !(a == INT64_MIN && b == -1) ? a / b : a;
                    break;
                case '<':
                    r = a < b;
                    break;
                case '>':
                    r = a > b;
                    break;
                default:
                    r = a == b;
                    break;
                }
                stack[depth++] = (struct terminfo_slot){false, r, {"", 0}};
            }
            break;
        case '!':
            if (depth > 0) {
                int64_t top = terminfo_slot_int(stack[depth - 1]);
                stack[depth - 1] = (struct terminfo_slot){false, top == 0, {"", 0}};
            }
            break;
        case '?':
        case ';':
            break;
        case 't':
            if ((int32_t)terminfo_pop(stack, &depth) == 0) {
                i = terminfo_skip(cap, i, true);
            }
            break;
        case 'e':
            i = terminfo_skip(cap, i, false);
            break;
        default:
            buf_put_byte(out, '%');
            if (TERMINFO_LEN < TERMINFO_BUF_SIZE - 1) {
                buf_put_byte(out, op);
            }
            break;
        }
        i++;
    }
#undef TERMINFO_LEN
}
