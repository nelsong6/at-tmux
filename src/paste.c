// Paste buffers: named or automatic, newest first.
//
// From tmux's paste.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/paste.h"

#include "sessions/core.h"
#include "sessions/notify.h"
#include "sessions/objects.h"

#include "platform.h"

static int paste_compare(const void *key, const void *entry) {
    const str *k = key;
    const struct sessions_paste_buffer *pb = entry;
    return str_compare(*k, buf_str(&pb->name));
}

struct sessions_paste_buffers *sessions_paste_buffers_new(struct allocator *a) {
    struct sessions_paste_buffers *pbs = ALLOC_ZEROED(a, struct sessions_paste_buffers, 1);
    pbs->a = a;
    SESSIONS_MAP_INIT(&pbs->buffers, a, struct sessions_paste_buffer, paste_compare);
    return pbs;
}

static void paste_buffer_drop(struct sessions_paste_buffer *pb) {
    buf_drop(&pb->name);
    buf_drop(&pb->data);
}

void sessions_paste_buffers_free(struct sessions_paste_buffers *pbs) {
    for (size_t i = 0; i < sessions_map_count(&pbs->buffers); i++) {
        paste_buffer_drop(sessions_map_at(&pbs->buffers, i));
    }
    sessions_map_drop(&pbs->buffers);
    ALLOC_DROP(pbs->a, pbs, 1);
}

size_t sessions_paste_count(const struct sessions_paste_buffers *pbs) {
    return sessions_map_count(&pbs->buffers);
}

static uint64_t paste_now(void) {
    int64_t ns = platform_unix_ns();
    return ns < 0 ? 0 : (uint64_t)(ns / 1000000000);
}

const struct sessions_paste_buffer **sessions_paste_walk(const struct sessions_paste_buffers *pbs, size_t *count) {
    size_t n = sessions_map_count(&pbs->buffers);
    *count = n;
    if (n == 0) {
        return nullptr;
    }
    const struct sessions_paste_buffer **v = ALLOC(pbs->a, const struct sessions_paste_buffer *, n);
    // Insertion by order, newest first: orders are unique, so the sort is total.
    for (size_t i = 0; i < n; i++) {
        const struct sessions_paste_buffer *pb = sessions_map_at(&pbs->buffers, i);
        size_t j = i;
        while (j > 0 && v[j - 1]->order < pb->order) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = pb;
    }
    return v;
}

const struct sessions_paste_buffer *sessions_paste_top(const struct sessions_paste_buffers *pbs) {
    const struct sessions_paste_buffer *top = nullptr;
    for (size_t i = 0; i < sessions_map_count(&pbs->buffers); i++) {
        const struct sessions_paste_buffer *pb = sessions_map_at(&pbs->buffers, i);
        if (pb->automatic && (top == nullptr || pb->order > top->order)) {
            top = pb;
        }
    }
    return top;
}

const struct sessions_paste_buffer *sessions_paste_get(const struct sessions_paste_buffers *pbs, str name) {
    if (name.len == 0) {
        return nullptr;
    }
    return sessions_map_find(&pbs->buffers, &name);
}

void sessions_paste_sample(const struct sessions_paste_buffer *pb, struct buf *out) {
    enum { paste_sample_width = 200 };
    size_t len = pb->data.len < paste_sample_width ? pb->data.len : paste_sample_width;
    struct buf vis;
    buf_init(&vis, out->a);
    sessions_utf8_strvis(&vis, str_slice(buf_str(&pb->data), 0, len), SESSIONS_OBJECTS_VIS);
    str text = buf_str(&vis);
    if (pb->data.len > paste_sample_width || text.len > paste_sample_width) {
        // strlcpy at buf + width: the visible text is cut there, on a character's start.
        size_t cut = text.len < paste_sample_width ? text.len : paste_sample_width;
        while (cut > 0 && cut < text.len && ((unsigned char)text.ptr[cut] & 0xC0) == 0x80) {
            cut--;
        }
        buf_put(out, str_slice(text, 0, cut));
        buf_put(out, STR("..."));
    } else {
        buf_put(out, text);
    }
    buf_drop(&vis);
}

// Takes a buffer out of the map, counting it off if automatic; false if none.
static bool paste_remove(struct sessions_paste_buffers *pbs, str name, struct sessions_paste_buffer *out) {
    if (!sessions_map_remove(&pbs->buffers, &name, out)) {
        return false;
    }
    if (out->automatic) {
        pbs->num_automatic--;
    }
    return true;
}

void sessions_paste_free(struct sessions_core *core, str name) {
    struct sessions_paste_buffer pb;
    // name may be the buffer's own.
    struct buf copy;
    buf_init(&copy, core->a);
    buf_put(&copy, name);
    if (paste_remove(core->buffers, buf_str(&copy), &pb)) {
        paste_buffer_drop(&pb);
        sessions_notify_paste_buffer(core, buf_str(&copy), true);
    }
    buf_drop(&copy);
}

// Puts a buffer in under its name, taking its bufs.
static void paste_insert(struct sessions_paste_buffers *pbs, struct sessions_paste_buffer *pb) {
    str name = buf_str(&pb->name);
    bool added;
    struct sessions_paste_buffer *slot = sessions_map_put(&pbs->buffers, &name, &added);
    if (!added) {
        fault("paste_insert: %.*s is taken", (int)name.len, name.ptr);
    }
    *slot = *pb;
}

static void paste_new(struct sessions_paste_buffer *pb, struct allocator *a, str name, str data, uint64_t created,
                      bool automatic, uint32_t order) {
    *pb = (struct sessions_paste_buffer){.created = created, .automatic = automatic, .order = order};
    buf_init(&pb->name, a);
    buf_put(&pb->name, name);
    buf_init(&pb->data, a);
    buf_put(&pb->data, data);
}

void sessions_paste_add(struct sessions_core *core, const str *prefix, str data) {
    struct sessions_paste_buffers *pbs = core->buffers;
    str pre = prefix == nullptr ? STR("buffer") : *prefix;
    if (data.len == 0) {
        return;
    }

    int64_t limit_n = sessions_opts_server_number(core, STR("buffer-limit"));
    uint32_t limit = limit_n < 0 ? 0 : limit_n > UINT32_MAX ? UINT32_MAX : (uint32_t)limit_n;
    // Oldest first, as RB_FOREACH_REVERSE walks the time tree.
    size_t n;
    const struct sessions_paste_buffer **all = sessions_paste_walk(pbs, &n);
    struct buf names;
    buf_init(&names, core->a);
    size_t *ends = n == 0 ? nullptr : ALLOC(core->a, size_t, n);
    size_t nauto = 0;
    for (size_t i = n; i > 0; i--) {
        if (all[i - 1]->automatic) {
            buf_put(&names, buf_str(&all[i - 1]->name));
            ends[nauto] = names.len;
            nauto++;
        }
    }
    if (all != nullptr) {
        ALLOC_DROP(pbs->a, all, n);
    }
    size_t start = 0;
    for (size_t i = 0; i < nauto; i++) {
        if (pbs->num_automatic < limit) {
            break;
        }
        sessions_paste_free(core, str_slice(buf_str(&names), start, ends[i] - start));
        start = ends[i];
    }
    if (ends != nullptr) {
        ALLOC_DROP(core->a, ends, n);
    }
    buf_drop(&names);

    struct buf name;
    buf_init(&name, core->a);
    for (;;) {
        buf_clear(&name);
        buf_format(&name, "%.*s%u", (int)pre.len, pre.ptr, pbs->next_index);
        pbs->next_index++;
        if (sessions_map_find(&pbs->buffers, &(str){name.ptr, name.len}) == nullptr) {
            break;
        }
    }
    uint32_t order = pbs->next_order;
    pbs->next_order++;
    pbs->num_automatic++;
    struct sessions_paste_buffer pb;
    paste_new(&pb, pbs->a, buf_str(&name), data, paste_now(), true, order);
    paste_insert(pbs, &pb);
    sessions_notify_paste_buffer(core, buf_str(&name), false);
    buf_drop(&name);
}

enum status sessions_paste_rename(struct sessions_core *core, const str *old, const str *new_name,
                                  struct error *err) {
    struct sessions_paste_buffers *pbs = core->buffers;
    if (old == nullptr || old->len == 0) {
        error_set(err, "no buffer");
        return status_failed;
    }
    if (new_name == nullptr || new_name->len == 0) {
        error_set(err, "new name is empty");
        return status_failed;
    }
    if (sessions_paste_get(pbs, *old) == nullptr) {
        error_set(err, "no buffer %.*s", (int)old->len, old->ptr);
        return status_failed;
    }
    if (str_eq(*old, *new_name)) {
        return status_ok;
    }
    struct buf names;
    buf_init(&names, core->a);
    buf_put(&names, *old);
    buf_put(&names, *new_name);
    str o = str_slice(buf_str(&names), 0, old->len);
    str nn = str_slice(buf_str(&names), old->len, new_name->len);
    if (sessions_paste_get(pbs, nn) != nullptr) {
        sessions_paste_free(core, nn);
    }

    struct sessions_paste_buffer pb;
    if (!paste_remove(pbs, o, &pb)) {
        fault("sessions_paste_rename: %.*s went", (int)o.len, o.ptr);
    }
    buf_clear(&pb.name);
    buf_put(&pb.name, nn);
    pb.automatic = false;
    paste_insert(pbs, &pb);

    sessions_notify_paste_buffer(core, o, true);
    sessions_notify_paste_buffer(core, nn, false);
    buf_drop(&names);
    return status_ok;
}

enum status sessions_paste_set(struct sessions_core *core, str data, const str *name, struct error *err) {
    struct sessions_paste_buffers *pbs = core->buffers;
    if (data.len == 0) {
        return status_ok;
    }
    if (name == nullptr) {
        sessions_paste_add(core, nullptr, data);
        return status_ok;
    }
    if (name->len == 0) {
        error_set(err, "empty buffer name");
        return status_failed;
    }

    uint32_t order = pbs->next_order;
    pbs->next_order++;
    struct sessions_paste_buffer pb;
    paste_new(&pb, pbs->a, *name, data, paste_now(), false, order);
    str n = buf_str(&pb.name);
    if (sessions_paste_get(pbs, n) != nullptr) {
        sessions_paste_free(core, n);
    }
    paste_insert(pbs, &pb);
    sessions_notify_paste_buffer(core, buf_str(&pb.name), false);
    return status_ok;
}

void sessions_paste_replace(struct sessions_core *core, str name, str data) {
    struct sessions_paste_buffer *pb = sessions_map_find(&core->buffers->buffers, &name);
    if (pb == nullptr) {
        return;
    }
    struct buf copy;
    buf_init(&copy, core->a);
    buf_put(&copy, data);
    buf_clear(&pb->data);
    buf_put(&pb->data, buf_str(&copy));
    buf_drop(&copy);
    sessions_notify_paste_buffer(core, buf_str(&pb->name), false);
}

void sessions_paste_upgrade_save(const struct sessions_core *core, struct buf *w) {
    const struct sessions_paste_buffers *pbs = core->buffers;
    struct buf o;
    buf_init(&o, core->a);
    size_t n;
    const struct sessions_paste_buffer **all = sessions_paste_walk(pbs, &n);
    sessions_wire_put_u32(&o, pbs->next_index);
    sessions_wire_put_u32(&o, pbs->next_order);
    sessions_wire_put_u32(&o, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_paste_buffer *pb = all[i];
        str name = buf_str(&pb->name);
        sessions_wire_put_str(&o, &name);
        sessions_wire_put_data(&o, buf_str(&pb->data));
        sessions_wire_put_u64(&o, pb->created);
        sessions_wire_put_u32(&o, pb->automatic ? 1 : 0);
        sessions_wire_put_u32(&o, pb->order);
    }
    if (all != nullptr) {
        ALLOC_DROP(pbs->a, all, n);
    }
    sessions_wire_put_obj(w, &o);
    buf_drop(&o);
}

enum status sessions_paste_upgrade_restore(struct sessions_core *core, struct sessions_wire_reader *r,
                                           struct error *err) {
    struct sessions_paste_buffers *pbs = core->buffers;
    struct sessions_wire_reader o = sessions_wire_get_obj(r);
    uint32_t next_index = sessions_wire_get_u32(&o);
    uint32_t next_order = sessions_wire_get_u32(&o);
    uint32_t n = sessions_wire_get_u32(&o);
    if (o.error) {
        error_set(err, "paste buffers: short read");
        return status_failed;
    }
    pbs->next_index = next_index;
    pbs->next_order = next_order;
    for (uint32_t i = 0; i < n; i++) {
        str name;
        bool has_name = sessions_wire_get_str(&o, &name);
        str data = sessions_wire_get_data(&o);
        uint64_t created = sessions_wire_get_u64(&o);
        bool automatic = sessions_wire_get_u32(&o) != 0;
        uint32_t order = sessions_wire_get_u32(&o);
        if (o.error) {
            error_set(err, "paste buffers: short read");
            return status_failed;
        }
        if (!has_name || sessions_map_find(&pbs->buffers, &name) != nullptr) {
            continue;
        }
        if (automatic) {
            pbs->num_automatic++;
        }
        struct sessions_paste_buffer pb;
        paste_new(&pb, pbs->a, name, data, created, automatic, order);
        paste_insert(pbs, &pb);
    }
    return status_ok;
}
