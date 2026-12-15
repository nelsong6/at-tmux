// role processes, role usage and outside open (commands_outside.c, from roles' commands.c and its
// tests): how a holder is named, what is a link, the role noun shared with its owner, and the
// commands run on a test world.
#include <test_harness.h>

#include "command_world.h"
#include "platform.h"
#include "sessions/commands.h"
#include "sessions/registry.h"

TEST(a_program_is_named_by_its_file_with_no_folder_or_exe) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_outside_program_name(STR("C:\\Program Files\\Claude\\claude.exe"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR("claude"));
    buf_clear(&out);
    sessions_outside_program_name(STR("/usr/bin/NOTES.EXE"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR("NOTES"));
    buf_clear(&out);
    sessions_outside_program_name(STR("tool.exec"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR("tool.exec"));
    buf_clear(&out);
    sessions_outside_program_name(STR(".exe"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR(".exe"));
    buf_drop(&out);
}

TEST(the_world_file_runs_the_role_its_first_argument_names) {
    platform_set_world_file(STR("outside-world.exe"));
    struct buf role;
    buf_init(&role, alloc_heap());
    const str world[] = {STR("C:\\ix\\outside-world.exe"), STR("tuimail"), STR("--x")};
    EXPECT(sessions_outside_role_of_words(world, 3, &role));
    EXPECT_STR_EQ(buf_str(&role), STR("tuimail"));
    buf_clear(&role);
    const str flag[] = {STR("C:\\ix\\OUTSIDE-WORLD"), STR("-R")};
    EXPECT(!sessions_outside_role_of_words(flag, 2, &role));
    EXPECT(!sessions_outside_role_of_words(world, 1, &role));
    EXPECT_STR_EQ(buf_str(&role), STR(""));
    const str other[] = {STR("C:\\tools\\pwsh.exe"), STR("-NoLogo")};
    EXPECT(sessions_outside_role_of_words(other, 2, &role));
    EXPECT_STR_EQ(buf_str(&role), STR("pwsh"));
    EXPECT(!sessions_outside_role_of_words(nullptr, 0, &role));
    buf_drop(&role);
    platform_set_world_file(STR(""));
}

TEST(a_link_has_a_scheme_and_a_drive_is_a_file) {
    EXPECT(sessions_outside_is_link(STR("https://x")));
    EXPECT(sessions_outside_is_link(STR("vscode-insiders+x.y:open")));
    EXPECT(!sessions_outside_is_link(STR("C:\\x")));
    EXPECT(!sessions_outside_is_link(STR("a b:c")));
    EXPECT(!sessions_outside_is_link(STR("file")));
}

// A role verb of entry's, registered as entry registers its own.
static const struct sessions_command_entry outside_entry_role = {
    .piece = "entry",
    .noun = "role",
    .verb = "list",
    .usage = "",
};

TEST(the_role_verbs_go_under_entrys_noun_once_it_lets_them) {
    struct allocator *a = alloc_heap();
    struct sessions_registry r;
    sessions_registry_init(&r, a);
    struct error err;
    CHECK(sessions_registry_command(&r, STR("entry"), &outside_entry_role, &err) == status_ok);
    // Without entry's leave, the role noun is refused.
    EXPECT(sessions_commands_register_outside(&r, &err) != status_ok);
    sessions_registry_drop(&r);

    sessions_registry_init(&r, a);
    CHECK(sessions_registry_command(&r, STR("entry"), &outside_entry_role, &err) == status_ok);
    sessions_registry_allow_noun(&r, STR("role"), STR("sessions"));
    CHECK(sessions_commands_register_outside(&r, &err) == status_ok);
    const struct sessions_command_entry *processes = sessions_registry_find(&r, STR("role"), STR("processes"));
    EXPECT(processes == &sessions_cmd_role_processes);
    EXPECT(sessions_registry_find(&r, STR("role"), STR("usage")) == &sessions_cmd_role_usage);
    EXPECT(sessions_registry_find(&r, STR("outside"), STR("open")) == &sessions_cmd_outside_open);
    sessions_registry_drop(&r);
}

// Whether the item gave exactly one error, want.
static bool outside_one_error(const struct sessions_item *item, str want) {
    size_t n = 0;
    bool same = false;
    for (size_t i = 0; i < item->nout; i++) {
        if (item->out[i].kind == SESSIONS_OUT_ERROR) {
            n++;
            same = str_eq(buf_str(&item->out[i].text), want);
        }
    }
    return n == 1 && same;
}

// outside open's request for argv.
static struct lang_request *outside_open_request(const str *argv, size_t count) {
    struct allocator *a = alloc_heap();
    struct lang_outside_open *open = lang_new(a, &lang_outside_open_desc);
    open->program = lang_new(a, &lang_program_desc);
    for (size_t i = 0; i < count; i++) {
        lang_strs_push(a, &open->program->argv, argv[i]);
    }
    struct lang_request *r = lang_new(a, &lang_request_desc);
    lang_request_set_outside_open(r, open);
    return r;
}

TEST(outside_open_needs_a_target_and_never_takes_the_worlds_own_file) {
    struct sessions_core *core = world_core();
    struct sessions_item *item = sessions_item_with_entry(core, &sessions_cmd_outside_open, outside_open_request(nullptr, 0));
    EXPECT(sessions_cmd_outside_open.exec(core, item) == SESSIONS_CMD_ERROR);
    EXPECT(outside_one_error(item, STR("nothing to open")));
    sessions_item_free(item);

    // This test's own file is the world's while no world file is named.
    struct buf me;
    buf_init(&me, alloc_heap());
    CHECK(platform_self_path(&me));
    str self = buf_str(&me);
    item = sessions_item_with_entry(core, &sessions_cmd_outside_open, outside_open_request(&self, 1));
    EXPECT(sessions_cmd_outside_open.exec(core, item) == SESSIONS_CMD_ERROR);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, "%.*s is the world's own file: a role is started with role start -R, never handed outside",
               (int)self.len, self.ptr);
    EXPECT(outside_one_error(item, buf_str(&want)));
    buf_drop(&want);
    buf_drop(&me);
    sessions_item_free(item);
    sessions_core_drop(core);
}

// The typed answer a tool gets for one request run by its entry through the queue.
static const struct lang_answer *outside_answer(struct sessions_core *core, const struct sessions_command_entry *entry,
                                                struct lang_request *request) {
    struct sessions_item *items[1] = {sessions_item_with_entry(core, entry, request)};
    struct sessions_origin o = {.has_answer = true, .answer = 1};
    sessions_queue_append_with(core, nullptr, nullptr, &o, items, 1);
    sessions_queue_run(core);
    if (core->queue->nanswered != 1) {
        return nullptr;
    }
    return core->queue->answered[0].answer;
}

#ifdef _WIN32
TEST(the_records_answer_what_the_lines_say) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = world_core();
    // No process of pid 1 is the world's.
    struct lang_role_processes *req = lang_new(a, &lang_role_processes_desc);
    req->pid = 1;
    req->has_pid = true;
    struct lang_request *r = lang_new(a, &lang_request_desc);
    lang_request_set_role_processes(r, req);
    const struct lang_answer *answer = outside_answer(core, &sessions_cmd_role_processes, r);
    CHECK(answer != nullptr);
    const struct lang_processes *processes = lang_answer_get_processes(answer);
    CHECK(processes != nullptr);
    EXPECT(processes->processes.len == 0);
    sessions_core_drop(core);

    core = world_core();
    r = lang_new(a, &lang_request_desc);
    lang_request_set_role_usage(r, lang_new(a, &lang_role_usage_desc));
    answer = outside_answer(core, &sessions_cmd_role_usage, r);
    CHECK(answer != nullptr);
    EXPECT(lang_answer_get_usages(answer) != nullptr);
    sessions_core_drop(core);
}
#else
TEST(the_records_are_windows_only_so_far) {
    struct allocator *a = alloc_heap();
    struct sessions_core *core = world_core();
    struct lang_request *r = lang_new(a, &lang_request_desc);
    lang_request_set_role_usage(r, lang_new(a, &lang_role_usage_desc));
    struct sessions_item *item = sessions_item_with_entry(core, &sessions_cmd_role_usage, r);
    EXPECT(sessions_cmd_role_usage.exec(core, item) == SESSIONS_CMD_ERROR);
    EXPECT(outside_one_error(
        item, STR("the world reads what its roles use from their jobs, which are only on Windows so far")));
    sessions_item_free(item);
    sessions_core_drop(core);
    (void)outside_answer;
}
#endif
