// The config (cfg.rs's test).
#include <test_harness.h>

#include "sessions/cfg.h"
#include "sessions/core.h"
#include "sessions/server.h"

#include "platform/core.h"
#include "platform/file.h"

TEST(a_missing_file_is_quiet_unless_named) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct buf none;
    buf_init(&none, alloc_heap());
    platform_temp_dir(&none);
    buf_put(&none, STR("/s6-cfg-none.conf"));
    CHECK(sessions_cfg_load(core, buf_str(&none), nullptr, nullptr, true, false));
    CHECK_EQ(core->server->cfg_causes.len, 0);
    CHECK(!sessions_cfg_load(core, buf_str(&none), nullptr, nullptr, false, false));
    CHECK_EQ(core->server->cfg_causes.len, 1);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, "%.*s: No such file or directory", (int)none.len, none.ptr);
    CHECK(str_eq(buf_str(&core->server->cfg_causes.items[0]), buf_str(&want)));
    buf_drop(&want);
    buf_drop(&none);
    sessions_core_drop(core);
}
