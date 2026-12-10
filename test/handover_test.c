// The hand-over's encoding and process state (handover.rs's tests; rest_and_skip and the old client
// records were the bridge's, which isn't ported).
#include <ammon_test.h>

#include "sessions/restore.h"
#include "sessions/wire.h"

static const unsigned char handover_written[] = {4, 3, 2, 1, 5,    0,    0,    0,    0,    0, 0, 0, 2, 0, 0, 0, 'a',
                                                 'b', 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 4, 0, 0, 0, 7, 0, 0, 0};

// What the C writes for a u32, a u64, a string, none, data and an object (upw_*).
TEST(writes_as_the_c) {
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_wire_put_u32(&w, 0x01020304);
    sessions_wire_put_u64(&w, 5);
    str ab = STR("ab");
    sessions_wire_put_str(&w, &ab);
    sessions_wire_put_str(&w, nullptr);
    sessions_wire_put_data(&w, STR(""));
    struct buf o;
    buf_init(&o, alloc_heap());
    sessions_wire_put_u32(&o, 7);
    sessions_wire_put_obj(&w, &o);
    CHECK_STR_EQ(buf_str(&w), ((str){(const char *)handover_written, sizeof handover_written}));
    buf_drop(&o);
    buf_drop(&w);
}

TEST(reads_back) {
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_wire_put_u32(&w, 9);
    sessions_wire_put_u64(&w, UINT64_MAX - 1);
    str hello = STR("h\xc3\xa9llo");
    str empty = STR("");
    sessions_wire_put_str(&w, &hello);
    sessions_wire_put_str(&w, nullptr);
    sessions_wire_put_str(&w, &empty);
    sessions_wire_put_data(&w, STR("xyz"));
    struct buf o;
    buf_init(&o, alloc_heap());
    str in = STR("in");
    sessions_wire_put_str(&o, &in);
    sessions_wire_put_obj(&w, &o);
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    CHECK_EQ(sessions_wire_get_u32(&r), 9);
    CHECK_EQ(sessions_wire_get_u64(&r), UINT64_MAX - 1);
    str s;
    CHECK(sessions_wire_get_str(&r, &s));
    CHECK_STR_EQ(s, hello);
    CHECK(!sessions_wire_get_str(&r, &s));
    CHECK(sessions_wire_get_str(&r, &s));
    CHECK_EQ(s.len, 0);
    CHECK_STR_EQ(sessions_wire_get_data(&r), STR("xyz"));
    struct sessions_wire_reader ob = sessions_wire_get_obj(&r);
    CHECK(sessions_wire_get_str(&ob, &s));
    CHECK_STR_EQ(s, STR("in"));
    CHECK_EQ(sessions_wire_left(&r), 0);
    CHECK(!r.error);
    buf_drop(&o);
    buf_drop(&w);
}

// A field an older writer didn't have reads as zero, with no error.
TEST(ended_object_reads_zeroes) {
    struct buf o;
    buf_init(&o, alloc_heap());
    sessions_wire_put_u32(&o, 1);
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&o));
    CHECK_EQ(sessions_wire_get_u32(&r), 1);
    CHECK_EQ(sessions_wire_get_u32(&r), 0);
    CHECK_EQ(sessions_wire_get_u64(&r), 0);
    str s;
    CHECK(!sessions_wire_get_str(&r, &s));
    CHECK_EQ(sessions_wire_get_data(&r).len, 0);
    struct sessions_wire_reader ob = sessions_wire_get_obj(&r);
    CHECK_EQ(sessions_wire_left(&ob), 0);
    int64_t t;
    CHECK(!sessions_wire_get_time(&r, &t));
    CHECK(!r.error);
    buf_drop(&o);
}

// Part of a field is an error, and every read after it is too.
TEST(short_read_fails_and_sticks) {
    struct sessions_wire_reader r = sessions_wire_reader_init((str){"\x01\x02", 2});
    CHECK_EQ(sessions_wire_get_u32(&r), 0);
    // wire.c keeps the bytes it couldn't read (the Rust dropped them); its error is what sticks.
    CHECK(r.error);
    CHECK_EQ(sessions_wire_get_u32(&r), 0);
    str s;
    CHECK(!sessions_wire_get_str(&r, &s));
    CHECK(r.error);
    // A string whose length runs past the end.
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_wire_put_u32(&w, 10);
    buf_put(&w, STR("abc"));
    struct sessions_wire_reader r2 = sessions_wire_reader_init(buf_str(&w));
    CHECK(!sessions_wire_get_str(&r2, &s));
    CHECK(r2.error);
    buf_drop(&w);
}

TEST(time_round_trips) {
    int64_t t = 1700000000LL * 1000000000LL + 123456000LL;
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_wire_put_time(&w, true, t);
    sessions_wire_put_time(&w, false, 0);
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    int64_t got = 0;
    CHECK(sessions_wire_get_time(&r, &got));
    CHECK_EQ(got, t);
    CHECK(!sessions_wire_get_time(&r, &got));
    CHECK(!r.error);
    buf_drop(&w);
}

TEST(state_records) {
    struct allocator *a = alloc_heap();
    struct sessions_handover_state h;
    sessions_handover_state_init(&h, a);
    str v;
    sessions_handover_platform_set(&h, STR("a"), STR("1"));
    sessions_handover_platform_set(&h, STR("a"), STR("2"));
    sessions_handover_platform_set(&h, STR("b"), STR("3"));
    CHECK(sessions_handover_platform_get(&h, STR("a"), &v));
    CHECK_STR_EQ(v, STR("2"));
    sessions_handover_platform_remove(&h, STR("a"));
    CHECK(!sessions_handover_platform_get(&h, STR("a"), &v));
    CHECK(sessions_handover_platform_get(&h, STR("b"), &v));
    CHECK_STR_EQ(v, STR("3"));
    sessions_handover_keep_fd(a, &h, 5);
    CHECK_EQ(h.kept_len, 1);
    CHECK_EQ(h.kept_fds[0], 5);
    sessions_handover_kept_reset(&h);
    CHECK_EQ(h.kept_len, 0);
    sessions_handover_state_drop(a, &h);
}
