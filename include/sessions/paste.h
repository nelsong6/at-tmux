// Paste buffers (paste.c): named or automatic, newest first. A buffer's data is bytes, not
// necessarily text. Automatic buffers (`buffer0`, ...) are kept to `buffer-limit`, the oldest freed
// first; a named one is never freed for room.
#ifndef SESSIONS_PASTE_H
#define SESSIONS_PASTE_H

#include "base.h"

#include "vt/map.h"
#include "vt/wire.h"

struct sessions_core;

struct sessions_paste_buffer {
    struct buf name;
    struct buf data;
    // Seconds since the epoch.
    uint64_t created;
    bool automatic;
    // Higher is newer.
    uint32_t order;
};

// The buffers by name (struct sessions_paste_buffer), and paste.c's counters.
struct sessions_paste_buffers {
    struct allocator *a;
    struct vt_map buffers;
    uint32_t next_index;
    uint32_t next_order;
    uint32_t num_automatic;
};

struct sessions_paste_buffers *sessions_paste_buffers_new(struct allocator *a);
void sessions_paste_buffers_free(struct sessions_paste_buffers *pbs);

size_t sessions_paste_count(const struct sessions_paste_buffers *pbs);
// The buffers newest first (paste_walk's order): *count of them, an array from pbs->a (nullptr for
// none) of pointers that hold until the buffers next change.
const struct sessions_paste_buffer **sessions_paste_walk(const struct sessions_paste_buffers *pbs, size_t *count);
// The newest automatic buffer (paste_get_top), or nullptr.
const struct sessions_paste_buffer *sessions_paste_top(const struct sessions_paste_buffers *pbs);
// paste_get_name: nullptr for none or an empty name.
const struct sessions_paste_buffer *sessions_paste_get(const struct sessions_paste_buffers *pbs, str name);
// paste_make_sample: the start of a buffer as printable text, `...` when cut, appended to out.
void sessions_paste_sample(const struct sessions_paste_buffer *pb, struct buf *out);

// paste_free: a buffer goes, told as paste-buffer-deleted.
void sessions_paste_free(struct sessions_core *core, str name);
// paste_add: a new automatic buffer named `<prefix>N` ("buffer" for nullptr), freeing the oldest
// automatic ones past `buffer-limit`. Empty data adds nothing.
void sessions_paste_add(struct sessions_core *core, const str *prefix, str data);
// paste_rename: a buffer renamed is no longer automatic; one already named new is freed. Failed
// with why for no old name, an empty new one or no such buffer. nullptr is no name.
STATUS enum status sessions_paste_rename(struct sessions_core *core, const str *old, const str *new_name,
                                         struct error *err);
// paste_set: adds or replaces a named buffer, or with no name (nullptr) an automatic one. Empty
// data changes nothing; an empty name fails.
STATUS enum status sessions_paste_set(struct sessions_core *core, str data, const str *name, struct error *err);
// A paste buffer's text written into a pane (buffer paste's work): buffer nullptr is the newest; bracketed when the
// pane's screen takes it and bracketed asks. Failed with why when the pane has exited or there is no such buffer.
STATUS enum status sessions_paste_into(struct sessions_core *core, uint32_t pane, const str *buffer, bool bracketed,
                                       struct error *err);
// paste_replace: new data, the rest kept.
void sessions_paste_replace(struct sessions_core *core, str name, str data);

// paste_upgrade_save: every buffer as it is, for the next build (one object: the counters and the
// buffers newest first).
void sessions_paste_upgrade_save(const struct sessions_core *core, struct buf *w);
// paste_upgrade_restore: the buffers sessions_paste_upgrade_save wrote. A buffer whose name is none
// or taken is skipped; failed if the object didn't read whole.
STATUS enum status sessions_paste_upgrade_restore(struct sessions_core *core, struct vt_wire_reader *r,
                                                  struct error *err);

#endif
