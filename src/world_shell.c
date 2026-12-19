// The world's shell: its app's words, a pane's app read from an older build's command line, its link beside
// the world's file, and a line run by it in this process.
#include "sessions/world_shell.h"

#include "sessions/restore.h"

#include "platform.h"
#include "shell/run.h"

void sessions_words_drop(struct sessions_words *w) {
    for (size_t i = 0; i < w->count; i++) {
        buf_drop(&w->words[i]);
    }
    if (w->words != nullptr) {
        ALLOC_DROP(w->words[0].a, w->words, w->count);
    }
    *w = (struct sessions_words){0};
}

void sessions_shell_file(struct buf *out) {
    platform_world_file(out);
}

static void shell_words_with(struct allocator *a, size_t count, struct sessions_words *out) {
    out->words = ALLOC(a, struct buf, count);
    out->count = count;
    for (size_t i = 0; i < count; i++) {
        buf_init(&out->words[i], a);
    }
    buf_put(&out->words[0], STR(SESSIONS_SHELL_ROLE));
}

void sessions_shell_words(struct allocator *a, struct sessions_words *out) {
    shell_words_with(a, 1, out);
}

void sessions_shell_line_words(struct allocator *a, str line, struct sessions_words *out) {
    shell_words_with(a, 3, out);
    buf_put(&out->words[1], STR("-c"));
    buf_put(&out->words[2], line);
}

size_t sessions_words_app_at(const str *words, size_t count) {
    if (count < 2 || words[0].len == 0) {
        return 0;
    }
    // ix.exe's path, any build's (its file's name is the world's), or the set's token for it.
    bool world = str_eq(words[0], STR(SESSIONS_SET_WORLD)) ||
                 platform_is_world_name(platform_path_file_name(words[0]));
    return world ? 1 : 0;
}

void sessions_shell_link(struct buf *out) {
#ifdef _WIN32
    str link = STR(SESSIONS_SHELL_ROLE ".exe");
#else
    str link = STR(SESSIONS_SHELL_ROLE);
#endif
    struct buf file;
    buf_init(&file, out->a);
    platform_world_file(&file);
    str folder = platform_path_parent(buf_str(&file));
    if (folder.len == 0) {
        buf_put(out, link);
    } else {
        platform_path_join(out, folder, link);
    }
    buf_drop(&file);
}

int32_t sessions_shell_run_line(str line) {
    struct allocator *a = alloc_heap();
    // This process's environment with SHELL the world's shell's link.
    struct platform_env_snapshot env;
    platform_env_snapshot(a, &env);
    struct buf link;
    buf_init(&link, a);
    sessions_shell_link(&link);
    struct platform_env_var *vars = ALLOC(a, struct platform_env_var, env.len + 1);
    size_t nvars = 0;
    for (size_t i = 0; i < env.len; i++) {
        if (!str_eq(env.vars[i].name, STR("SHELL"))) {
            vars[nvars++] = env.vars[i];
        }
    }
    vars[nvars++] = (struct platform_env_var){STR("SHELL"), buf_str(&link)};
    struct buf file;
    buf_init(&file, a);
    platform_world_file(&file);
    struct buf cwd;
    buf_init(&cwd, a);
    struct error err;
    if (platform_current_dir(&cwd, &err) != status_ok) {
        buf_clear(&cwd);
    }
    struct shell_world world = {
        .working_dir = buf_str(&cwd),
        .env = vars,
        .env_len = nvars,
        .folder = platform_path_parent(buf_str(&file)),
    };
    str args[] = {STR("-c"), line};
    int32_t code = shell_run(sizeof args / sizeof args[0], args, &world);
    buf_drop(&cwd);
    buf_drop(&file);
    ALLOC_DROP(a, vars, env.len + 1);
    buf_drop(&link);
    platform_env_snapshot_drop(&env);
    return code;
}
