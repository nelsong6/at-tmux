// Who may connect (acl.rs's test).
#include <test_harness.h>

#include "sessions/acl.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/server.h"

#include "platform/core.h"

TEST(the_servers_own_user_joins_and_read_only_follows_the_user) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    sessions_acl_init(core);
    uint32_t c = sessions_client_create(core, nullptr);
    CHECK(sessions_acl_join(core, c));
    sessions_acl_deny_write(core, platform_uid());
    CHECK(sessions_client_has(sessions_core_client(core, c), SESSIONS_CLIENT_READONLY));
    sessions_acl_allow_write(core, platform_uid());
    CHECK(!sessions_client_has(sessions_core_client(core, c), SESSIONS_CLIENT_READONLY));
    sessions_acl_deny(core, platform_uid());
    CHECK(!sessions_acl_join(core, c));
    sessions_core_drop(core);
}
