// house: counter
// The move's encoding: the writer appends, the reader takes from bytes the replaced server wrote,
// so this file is counter code (kb c-world-zones-and-rules).
//
// From tmux's server-upgrade.c (this fork's own file, which names no copyright holder).
// ISC licence: see COPYING.
#include "sessions/wire.h"

#include "sessions/hyperlinks.h"

#include <stdckdint.h>
#include <string.h>

static size_t wire_minus(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("wire: %zu - %zu is below zero", a, b);
    }
    return r;
}

void sessions_wire_put_u32(struct buf *w, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) {
        buf_put_byte(w, (char)(uint8_t)(v >> (8 * i)));
    }
}

void sessions_wire_put_u64(struct buf *w, uint64_t v) {
    for (unsigned i = 0; i < 8; i++) {
        buf_put_byte(w, (char)(uint8_t)(v >> (8 * i)));
    }
}

void sessions_wire_put_data(struct buf *w, str d) {
    sessions_wire_put_u32(w, (uint32_t)d.len);
    buf_put(w, d);
}

void sessions_wire_put_str(struct buf *w, const str *s) {
    if (s == nullptr) {
        sessions_wire_put_u32(w, UINT32_MAX);
    } else {
        sessions_wire_put_data(w, *s);
    }
}

void sessions_wire_put_obj(struct buf *w, const struct buf *o) {
    sessions_wire_put_data(w, buf_str(o));
}

void sessions_wire_put_utf8(struct buf *w, const struct sessions_utf8_data *ud) {
    sessions_wire_put_data(w, sessions_utf8_bytes(ud));
    sessions_wire_put_u32(w, ud->width);
}

void sessions_wire_put_link(struct buf *w, const struct sessions_hyperlinks *hl, uint32_t link) {
    if (link != 0 && hl != nullptr) {
        struct sessions_hyperlink h;
        sessions_hyperlink_init(&h, alloc_heap());
        if (sessions_hyperlinks_get(hl, link, &h)) {
            str uri = buf_str(&h.uri);
            str internal_id = buf_str(&h.internal_id);
            sessions_wire_put_str(w, &uri);
            sessions_wire_put_str(w, &internal_id);
            sessions_hyperlink_drop(&h);
            return;
        }
        sessions_hyperlink_drop(&h);
    }
    sessions_wire_put_str(w, nullptr);
    sessions_wire_put_str(w, nullptr);
}

void sessions_wire_put_cell(struct buf *w, const struct sessions_hyperlinks *hl, const struct sessions_grid_cell *gc) {
    sessions_wire_put_utf8(w, &gc->data);
    sessions_wire_put_u32(w, gc->attr);
    sessions_wire_put_u32(w, gc->flags);
    sessions_wire_put_u32(w, (uint32_t)gc->fg);
    sessions_wire_put_u32(w, (uint32_t)gc->bg);
    sessions_wire_put_u32(w, (uint32_t)gc->us);
    sessions_wire_put_link(w, hl, gc->link);
}

struct sessions_wire_reader sessions_wire_reader_init(str p) {
    return (struct sessions_wire_reader){p, false};
}

size_t sessions_wire_left(const struct sessions_wire_reader *r) {
    return r->p.len;
}

// size bytes, or false: past the end sets the error, except at an object's end (upr_take).
static bool wire_take(struct sessions_wire_reader *r, size_t size, str *out) {
    if (r->error || size > r->p.len) {
        if (!r->error && r->p.len == 0) {
            return false;
        }
        r->error = true;
        return false;
    }
    *out = str_slice(r->p, 0, size);
    r->p = str_slice(r->p, size, wire_minus(r->p.len, size));
    return true;
}

uint32_t sessions_wire_get_u32(struct sessions_wire_reader *r) {
    str b;
    if (!wire_take(r, 4, &b)) {
        return 0;
    }
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; i++) {
        v |= (uint32_t)(uint8_t)b.ptr[i] << (8 * i);
    }
    return v;
}

uint64_t sessions_wire_get_u64(struct sessions_wire_reader *r) {
    str b;
    if (!wire_take(r, 8, &b)) {
        return 0;
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; i++) {
        v |= (uint64_t)(uint8_t)b.ptr[i] << (8 * i);
    }
    return v;
}

str sessions_wire_get_data(struct sessions_wire_reader *r) {
    uint32_t n = sessions_wire_get_u32(r);
    if (n == UINT32_MAX) {
        n = 0;
    }
    str d;
    if (!wire_take(r, n, &d)) {
        return (str){"", 0};
    }
    return d;
}

bool sessions_wire_get_str(struct sessions_wire_reader *r, str *out) {
    if (r->p.len == 0) {
        return false;
    }
    uint32_t n = sessions_wire_get_u32(r);
    if (n == UINT32_MAX || r->error) {
        return false;
    }
    str d;
    if (!wire_take(r, n, &d)) {
        if (n != 0) {
            return false;
        }
        d = (str){"", 0};
    }
    *out = d;
    return true;
}

struct sessions_wire_reader sessions_wire_get_obj(struct sessions_wire_reader *r) {
    uint32_t n = sessions_wire_get_u32(r);
    str d;
    if (!wire_take(r, n, &d)) {
        d = (str){"", 0};
    }
    return (struct sessions_wire_reader){d, r->error};
}

struct sessions_utf8_data sessions_wire_get_utf8(struct sessions_wire_reader *r) {
    struct sessions_utf8_data ud = {0};
    str p = sessions_wire_get_data(r);
    if (p.len > SESSIONS_UTF8_SIZE) {
        r->error = true;
        p = (str){"", 0};
    }
    if (p.len != 0) {
        memcpy(ud.data, p.ptr, p.len);
    }
    ud.size = (uint8_t)p.len;
    ud.have = ud.size;
    ud.width = (uint8_t)sessions_wire_get_u32(r);
    return ud;
}

uint32_t sessions_wire_get_link(struct sessions_wire_reader *r, struct sessions_hyperlinks *hl) {
    str uri;
    str internal_id;
    bool has_uri = sessions_wire_get_str(r, &uri);
    bool has_id = sessions_wire_get_str(r, &internal_id);
    if (!has_uri || hl == nullptr) {
        return 0;
    }
    return sessions_hyperlinks_put(hl, uri, has_id ? internal_id : (str){"", 0});
}

void sessions_wire_get_cell(struct sessions_wire_reader *r, struct sessions_hyperlinks *hl,
                            struct sessions_grid_cell *gc) {
    gc->data = sessions_wire_get_utf8(r);
    gc->attr = (uint16_t)sessions_wire_get_u32(r);
    gc->flags = (uint8_t)sessions_wire_get_u32(r);
    gc->fg = (int32_t)sessions_wire_get_u32(r);
    gc->bg = (int32_t)sessions_wire_get_u32(r);
    gc->us = (int32_t)sessions_wire_get_u32(r);
    gc->link = sessions_wire_get_link(r, hl);
}
