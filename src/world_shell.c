// The world's shell: the role call that starts it, its link beside the world's file, and a line run
// by it in this process.
#include "sessions/world_shell.h"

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
    sessions_shell_file(&out->words[0]);
    buf_put(&out->words[1], STR(SESSIONS_SHELL_ROLE));
}

void sessions_shell_words(struct allocator *a, struct sessions_words *out) {
    shell_words_with(a, 2, out);
}

void sessions_shell_line_words(struct allocator *a, str line, struct sessions_words *out) {
    shell_words_with(a, 4, out);
    buf_put(&out->words[2], STR("-c"));
    buf_put(&out->words[3], line);
}

bool sessions_words_are_shell(const struct sessions_words *w) {
    if (w->count < 2 || !str_eq(buf_str(&w->words[1]), STR(SESSIONS_SHELL_ROLE))) {
        return false;
    }
    struct buf file;
    buf_init(&file, w->words[0].a);
    sessions_shell_file(&file);
    bool is = str_eq(buf_str(&w->words[0]), buf_str(&file));
    buf_drop(&file);
    return is;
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
