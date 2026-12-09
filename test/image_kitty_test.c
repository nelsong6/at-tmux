// The kitty graphics protocol (image/kitty.rs's tests).
#include <ammon_test.h>

#include "sessions/image_kitty.h"

// Base64 of n bytes, appended to out.
static void b64(const uint8_t *data, size_t n, struct buf *out) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t at = 0; at < n; at += 3) {
        size_t len = n - at < 3 ? n - at : 3;
        uint32_t v = (uint32_t)data[at] << 16U;
        if (len > 1) {
            v |= (uint32_t)data[at + 1] << 8U;
        }
        if (len > 2) {
            v |= (uint32_t)data[at + 2];
        }
        for (size_t i = 0; i < 4; i++) {
            if (i <= len) {
                buf_put_byte(out, t[(v >> (18U - 6U * (uint32_t)i)) & 63U]);
            } else {
                buf_put_byte(out, '=');
            }
        }
    }
}

// Whether src decodes, and to want if so.
static void check_b64(const char *file, int line, str src, bool ok, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    bool got = sessions_kitty_b64_pton(src, &out);
    if (got != ok) {
        ammon_test_fail(file, line, "\"%.*s\" %s", (int)src.len, src.ptr, ok ? "doesn't decode" : "decodes");
    } else if (ok && !str_eq(buf_str(&out), want)) {
        ammon_test_fail(file, line, "\"%.*s\" is \"%.*s\", want \"%.*s\"", (int)src.len, src.ptr, (int)out.len, out.ptr,
                        (int)want.len, want.ptr);
    }
    buf_drop(&out);
}

#define CHECK_B64(src, ok, want) check_b64(__FILE__, __LINE__, STR(src), (ok), STR(want))

// Sends one command to s; the reply, if any, is left in reply.
static bool send(struct sessions_screen *s, struct sessions_kitty_state *st, str cmd, struct buf *reply) {
    buf_clear(reply);
    struct sessions_write_target h = {.screen = s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    bool answered = sessions_image_kitty(st, &w, &h, 0, 0, cmd, reply);
    sessions_screen_write_stop(&w, &h);
    return answered;
}

TEST(base64) {
    CHECK_B64("aGVsbG8=", true, "hello");
    CHECK_B64("aGVs bG8h", true, "hello!");
    CHECK_B64("aGVsbG8", false, "");
    CHECK_B64("aGVsbG9=", false, "");
    CHECK_B64("a===", false, "");
    CHECK_B64("", true, "");
}

TEST(keys) {
    struct sessions_kitty_keys k;
    CHECK(sessions_kitty_parse_keys(STR("a=T,f=24,s=2,v=1,i=7,C=1"), &k));
    CHECK_EQ(k.a, 'T');
    CHECK_EQ(k.f, 24);
    CHECK_EQ(k.s, 2);
    CHECK_EQ(k.v, 1);
    CHECK_EQ(k.i, 7);
    CHECK_EQ(k.cc, 1);
    // A trailing comma ends the loop as tmux's does, so it is read.
    CHECK(sessions_kitty_parse_keys(STR("a=T,"), &k));
    CHECK(!sessions_kitty_parse_keys(STR("a=T,f"), &k));
    CHECK(!sessions_kitty_parse_keys(STR("aT"), &k));
    CHECK(!sessions_kitty_parse_keys(STR("i=99999999999"), &k));
}

TEST(place_query_delete) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 5, 0);
    struct sessions_kitty_state st;
    sessions_kitty_state_init(&st, alloc_heap());
    struct buf reply;
    buf_init(&reply, alloc_heap());
    struct buf cmd;
    buf_init(&cmd, alloc_heap());
    static const uint8_t px[] = {255, 0, 0, 0, 255, 0};
    buf_put(&cmd, STR("a=T,f=24,s=2,v=1,i=3;"));
    b64(px, sizeof px, &cmd);
    CHECK(send(&s, &st, buf_str(&cmd), &reply));
    CHECK_STR_EQ(buf_str(&reply), STR("\x1b_Gi=3;OK\x1b\\"));
    CHECK_EQ(s.images.images.len, 1);
    CHECK(s.images.images.items[0].placed);
    CHECK(s.images.images.items[0].has_pixels);
    CHECK_EQ(s.images.images.items[0].npixels, 6);
    // The cursor moves past the image.
    CHECK_EQ(s.cx, 1);
    CHECK_EQ(s.cy, 0);
    CHECK(send(&s, &st, STR("a=q,t=f,i=4"), &reply));
    CHECK_STR_EQ(buf_str(&reply), STR("\x1b_Gi=4;ENOTSUP:only direct transmission (t=d)\x1b\\"));
    CHECK(!send(&s, &st, STR("a=d,d=i,i=3"), &reply));
    CHECK_EQ(s.images.images.len, 0);
    CHECK(send(&s, &st, STR("a=T,f=24,s=2,v=1,i=5,q=1;AAAA"), &reply));
    CHECK_STR_EQ(buf_str(&reply), STR("\x1b_Gi=5;EINVAL:the data is not s*v pixels\x1b\\"));
    buf_drop(&cmd);
    buf_drop(&reply);
    sessions_kitty_state_drop(&st);
    sessions_screen_drop(&s);
}

TEST(chunks_and_virtual) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 5, 0);
    struct sessions_kitty_state st;
    sessions_kitty_state_init(&st, alloc_heap());
    struct buf reply;
    buf_init(&reply, alloc_heap());
    struct buf px;
    buf_init(&px, alloc_heap());
    static const uint8_t data[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    b64(data, sizeof data, &px);
    str a = str_slice(buf_str(&px), 0, 8);
    str b = str_slice(buf_str(&px), 8, SIZE_MAX);
    struct buf cmd;
    buf_init(&cmd, alloc_heap());
    buf_put(&cmd, STR("a=T,f=24,s=2,v=2,i=9,U=1,c=1,r=1,m=1;"));
    buf_put(&cmd, a);
    CHECK(!send(&s, &st, buf_str(&cmd), &reply));
    buf_clear(&cmd);
    buf_put(&cmd, STR("m=0;"));
    buf_put(&cmd, b);
    CHECK(send(&s, &st, buf_str(&cmd), &reply));
    CHECK_STR_EQ(buf_str(&reply), STR("\x1b_Gi=9;OK\x1b\\"));
    CHECK_EQ(s.images.virtual_images.len, 1);
    CHECK_EQ(s.images.images.len, 0);
    CHECK(send(&s, &st, STR("a=T,f=24,s=1,v=1,i=9,U=1"), &reply));
    CHECK_STR_EQ(buf_str(&reply), STR("\x1b_Gi=9;EINVAL:U=1 needs i, c and r\x1b\\"));
    (void)send(&s, &st, STR("a=d"), &reply);
    CHECK_EQ(s.images.virtual_images.len, 0);
    buf_drop(&cmd);
    buf_drop(&px);
    buf_drop(&reply);
    sessions_kitty_state_drop(&st);
    sessions_screen_drop(&s);
}
