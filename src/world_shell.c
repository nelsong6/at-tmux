// The world's shell: the role call that starts it, and its link beside the world's file.
#include "sessions/world_shell.h"

#include "platform.h"

void sessions_words_drop(struct sessions_words *w) {
    for (size_t i = 0; i < w->count; i++) {
        buf_drop(&w->words[i]);
    }
    if (w->words != nullptr) {
        ALLOC_DROP(w->words[0].a, w->words, w->count);
    }
    *w = (struct sessions_words){0};
}

str sessions_words_build(const struct sessions_words *w) {
    return w->count == 0 ? STR("") : platform_role_build(buf_str(&w->words[0]));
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
