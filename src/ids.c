// The numbers everything is named by, and the one numbering of the inputs the platform delivers.
#include "sessions/ids.h"

void sessions_session_id_put(struct buf *out, uint32_t id) {
    buf_format(out, "$%u", (unsigned)id);
}

void sessions_tab_id_put(struct buf *out, uint32_t id) {
    buf_format(out, "@%u", (unsigned)id);
}

void sessions_pane_id_put(struct buf *out, uint32_t id) {
    buf_format(out, "%%%u", (unsigned)id);
}

uint64_t sessions_source_encode(struct sessions_source s) {
    uint64_t sub = 0;
    switch (s.kind) {
    case SESSIONS_SOURCE_PANE:
    case SESSIONS_SOURCE_JOB:
    case SESSIONS_SOURCE_CLIENT:
        break;
    case SESSIONS_SOURCE_TIMER:
        sub = s.timer_kind;
        break;
    }
    return (uint64_t)s.kind << 56 | sub << 32 | s.n;
}

bool sessions_source_decode(uint64_t id, struct sessions_source *out) {
    uint64_t tag = id >> 56;
    if (tag < SESSIONS_SOURCE_PANE || tag > SESSIONS_SOURCE_TIMER) {
        return false;
    }
    *out = (struct sessions_source){.kind = (enum sessions_source_kind)tag, .n = (uint32_t)id};
    if (tag == SESSIONS_SOURCE_TIMER) {
        out->timer_kind = (uint8_t)(id >> 32);
    }
    return true;
}
