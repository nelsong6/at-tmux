// A piece's own state on the core (pieces.rs's test).
#include <test_harness.h>

#include "sessions/core.h"
#include "sessions/pieces.h"

struct roles {
    uint32_t n;
};

static const struct sessions_piece_type ROLES = SESSIONS_PIECE_TYPE(struct roles, nullptr, nullptr);

TEST(a_piece_reaches_its_own_state) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    CHECK(sessions_core_piece(core, &ROLES) == nullptr);
    struct roles *r = sessions_core_piece_or_default(core, &ROLES);
    r->n += 2;
    r = sessions_core_piece(core, &ROLES);
    CHECK(r != nullptr);
    r->n += 1;
    r = sessions_core_piece(core, &ROLES);
    CHECK_EQ(r->n, 3u);
    sessions_core_set_piece(core, &ROLES, &(struct roles){.n = 9});
    r = sessions_core_piece(core, &ROLES);
    CHECK_EQ(r->n, 9u);
    sessions_core_drop(core);
}
