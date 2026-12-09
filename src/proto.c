// house: counter
// The frames on a client's connection and its peer (proto.h). The decoder reads bytes a client
// sent, so this file is counter code (kb c-world-zones-and-rules).
//
// From tmux's proc.c:
// Copyright (c) 2015 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/proto.h"

#include "platform/core.h"

#include "sessions/server.h"

#include "platform/ipc.h"
#include "platform/process.h"

#include <stdckdint.h>
#include <string.h>

// imsg's mark for a frame carrying a descriptor is the length's top bit; the rest is the length.
#define PROTO_LEN_MASK 0x7fffffffu

static uint32_t proto_le32(str s, size_t at) {
    // Callers check the four bytes are there.
    uint32_t v = 0;
    for (size_t i = 0; i < 4; i++) {
        size_t idx = 0;
        if (ckd_add(&idx, at, 3) || ckd_sub(&idx, idx, i)) {
            return 0;
        }
        v = (v << 8u) | (uint32_t)(uint8_t)s.ptr[idx];
    }
    return v;
}

void sessions_proto_put_u32(struct buf *out, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) {
        buf_put_byte(out, (char)(uint8_t)(v >> (8 * i)));
    }
}

void sessions_proto_put_i32(struct buf *out, int32_t v) {
    sessions_proto_put_u32(out, (uint32_t)v);
}

void sessions_proto_encode(uint32_t kind, uint32_t pid, str payload, struct buf *out) {
    size_t len;
    if (ckd_add(&len, payload.len, (size_t)SESSIONS_PROTO_HEADER) || len > UINT32_MAX) {
        fault("proto: a payload of %zu bytes", payload.len);
    }
    buf_reserve(out, len);
    sessions_proto_put_u32(out, kind);
    sessions_proto_put_u32(out, (uint32_t)len);
    sessions_proto_put_u32(out, 0);
    sessions_proto_put_u32(out, pid);
    buf_put(out, payload);
}

void sessions_proto_decoder_init(struct sessions_proto_decoder *d, struct allocator *a) {
    buf_init(&d->held, a);
    d->taken = 0;
}

void sessions_proto_decoder_drop(struct sessions_proto_decoder *d) {
    buf_drop(&d->held);
    d->taken = 0;
}

void sessions_proto_decoder_push(struct sessions_proto_decoder *d, str bytes) {
    // What earlier frames took goes first.
    if (d->taken > 0) {
        size_t left = 0;
        if (ckd_sub(&left, d->held.len, d->taken)) {
            left = 0;
        }
        if (left > 0) {
            memmove(d->held.ptr, &d->held.ptr[d->taken], left);
        }
        d->held.len = left;
        d->taken = 0;
    }
    buf_put(&d->held, bytes);
}

bool sessions_proto_decoder_pending(const struct sessions_proto_decoder *d) {
    return d->held.len > d->taken;
}

enum sessions_proto_next sessions_proto_decoder_next(struct sessions_proto_decoder *d, uint32_t *kind, str *payload,
                                                     struct error *err) {
    size_t held = 0;
    if (ckd_sub(&held, d->held.len, d->taken)) {
        return sessions_proto_partial;
    }
    str rest = str_slice(buf_str(&d->held), d->taken, held);
    if (rest.len < SESSIONS_PROTO_HEADER) {
        return sessions_proto_partial;
    }
    uint32_t k = proto_le32(rest, 0);
    size_t len = proto_le32(rest, 4) & PROTO_LEN_MASK;
    if (len < SESSIONS_PROTO_HEADER || len > SESSIONS_PROTO_MAX_FRAME) {
        error_set(err, "a frame of %zu bytes", len);
        return sessions_proto_bad;
    }
    if (rest.len < len) {
        return sessions_proto_partial;
    }
    size_t body = 0;
    size_t taken = 0;
    if (ckd_sub(&body, len, SESSIONS_PROTO_HEADER) || ckd_add(&taken, d->taken, len)) {
        error_set(err, "a frame of %zu bytes", len);
        return sessions_proto_bad;
    }
    *kind = k;
    *payload = str_slice(rest, SESSIONS_PROTO_HEADER, body);
    d->taken = taken;
    return sessions_proto_frame;
}

bool sessions_proto_c_string(str data, str *out) {
    size_t last = 0;
    if (ckd_sub(&last, data.len, 1) || data.ptr[last] != '\0') {
        return false;
    }
    *out = str_slice(data, 0, last);
    return true;
}

void sessions_proto_put_c_string(struct buf *out, str s) {
    buf_put(out, s);
    buf_put_byte(out, '\0');
}

bool sessions_proto_get_i32(str data, int32_t *out) {
    if (data.len < 4) {
        return false;
    }
    *out = (int32_t)proto_le32(data, 0);
    return true;
}

bool sessions_proto_get_u64(str data, uint64_t *out) {
    if (data.len < 8) {
        return false;
    }
    *out = (uint64_t)proto_le32(data, 0) | (uint64_t)proto_le32(data, 4) << 32u;
    return true;
}

void sessions_proto_resize_data(uint32_t sx, uint32_t sy, struct buf *out) {
    sessions_proto_put_u32(out, sx);
    sessions_proto_put_u32(out, sy);
}

bool sessions_proto_get_resize(str data, uint32_t *sx, uint32_t *sy) {
    if (data.len != 8) {
        return false;
    }
    *sx = proto_le32(data, 0);
    *sy = proto_le32(data, 4);
    return true;
}

void sessions_proto_exit_data(int32_t retval, const str *message, struct buf *out) {
    sessions_proto_put_i32(out, retval);
    if (message != nullptr) {
        sessions_proto_put_c_string(out, *message);
    }
}

void sessions_proto_file_open_encode(const struct sessions_proto_file_open *f, struct buf *out) {
    sessions_proto_put_i32(out, f->stream);
    sessions_proto_put_i32(out, f->fd);
    if (f->has_flags) {
        sessions_proto_put_i32(out, f->flags);
    }
    sessions_proto_put_c_string(out, buf_str(&f->path));
}

bool sessions_proto_file_open_decode(str data, bool write, struct sessions_proto_file_open *f) {
    size_t head = write ? 12 : 8;
    if (data.len < head) {
        return false;
    }
    buf_clear(&f->path);
    if (data.len == head) {
        buf_put(&f->path, STR("-"));
    } else {
        size_t after = 0;
        if (ckd_sub(&after, data.len, head)) {
            return false;
        }
        str rest = str_slice(data, head, after);
        size_t end = 0;
        while (end < rest.len && rest.ptr[end] != '\0') {
            end++;
        }
        buf_put(&f->path, str_slice(rest, 0, end));
    }
    f->stream = (int32_t)proto_le32(data, 0);
    f->fd = (int32_t)proto_le32(data, 4);
    f->has_flags = write;
    f->flags = write ? (int32_t)proto_le32(data, 8) : 0;
    return true;
}

void sessions_proto_stream_data(int32_t stream, str bytes, struct buf *out) {
    sessions_proto_put_i32(out, stream);
    buf_put(out, bytes);
}

void sessions_proto_stream_error(int32_t stream, int32_t error, struct buf *out) {
    sessions_proto_put_i32(out, stream);
    sessions_proto_put_i32(out, error);
}

bool sessions_proto_get_stream_error(str data, int32_t *stream, int32_t *error) {
    if (data.len != 8) {
        return false;
    }
    *stream = (int32_t)proto_le32(data, 0);
    *error = (int32_t)proto_le32(data, 4);
    return true;
}

// ---- the peer (proc.c)

void sessions_peer_init(struct sessions_peer *p, struct platform_connection *conn, struct allocator *a) {
    sessions_log_debug("add peer %llu", (unsigned long long)platform_connection_id(conn));
    p->conn = conn;
    sessions_proto_decoder_init(&p->decoder, a);
    p->bad = false;
}

bool sessions_peer_send(struct sessions_peer *p, uint32_t kind, str payload) {
    if (p->bad || p->conn == nullptr) {
        return false;
    }
    sessions_log_debug("sending message %u to peer %llu (%zu bytes)", kind,
                       (unsigned long long)platform_connection_id(p->conn), payload.len);
    struct buf frame;
    buf_init(&frame, p->decoder.held.a);
    sessions_proto_encode(kind, platform_process_id(), payload, &frame);
    struct error err;
    bool sent = platform_connection_send(p->conn, buf_str(&frame), &err) == status_ok;
    buf_drop(&frame);
    return sent;
}

void sessions_peer_kill(struct sessions_peer *p) {
    p->bad = true;
}

void sessions_peer_close(struct sessions_peer *p) {
    if (p->conn != nullptr) {
        sessions_log_debug("remove peer %llu", (unsigned long long)platform_connection_id(p->conn));
        platform_connection_close(p->conn);
    }
}

void sessions_peer_drop(struct sessions_peer *p) {
    if (p->conn != nullptr) {
        platform_connection_free(p->conn);
        p->conn = nullptr;
    }
    sessions_proto_decoder_drop(&p->decoder);
}
