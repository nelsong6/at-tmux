// The frames on a client's connection (proto.rs's tests).
#include <test_harness.h>

#include "sessions/proto.h"

TEST(a_frame_is_imsg_byte_for_byte) {
    struct buf f;
    buf_init(&f, alloc_heap());
    sessions_proto_encode(SESSIONS_MSG_LANGUAGE_REQUEST, 1234, STR("abc"), &f);
    static const char want[] = {(char)0xf4, 1, 0, 0, 19, 0, 0, 0, 0, 0, 0, 0, (char)0xd2, 4, 0, 0, 'a', 'b', 'c'};
    CHECK_STR_EQ(buf_str(&f), ((str){want, sizeof want}));
    buf_drop(&f);
}

TEST(frames_come_whole_from_any_pieces) {
    struct buf bytes;
    buf_init(&bytes, alloc_heap());
    sessions_proto_encode(SESSIONS_MSG_READY, 1, STR(""), &bytes);
    struct buf exit;
    buf_init(&exit, alloc_heap());
    str why = STR("why");
    sessions_proto_exit_data(2, &why, &exit);
    sessions_proto_encode(SESSIONS_MSG_EXIT, 1, buf_str(&exit), &bytes);
    struct sessions_proto_decoder d;
    sessions_proto_decoder_init(&d, alloc_heap());
    for (size_t i = 0; i < 20; i++) {
        sessions_proto_decoder_push(&d, str_slice(buf_str(&bytes), i, 1));
    }
    uint32_t kind = 0;
    str payload;
    struct error err;
    CHECK_EQ(sessions_proto_decoder_next(&d, &kind, &payload, &err), sessions_proto_frame);
    CHECK_EQ(kind, SESSIONS_MSG_READY);
    CHECK_EQ(sessions_proto_decoder_next(&d, &kind, &payload, &err), sessions_proto_partial);
    CHECK(sessions_proto_decoder_pending(&d));
    sessions_proto_decoder_push(&d, str_slice(buf_str(&bytes), 20, bytes.len - 20));
    CHECK_EQ(sessions_proto_decoder_next(&d, &kind, &payload, &err), sessions_proto_frame);
    CHECK_EQ(kind, SESSIONS_MSG_EXIT);
    int32_t retval = 0;
    CHECK(sessions_proto_get_i32(payload, &retval));
    CHECK_EQ(retval, 2);
    str text;
    CHECK(sessions_proto_c_string(str_slice(payload, 4, payload.len - 4), &text));
    CHECK_STR_EQ(text, STR("why"));
    CHECK(!sessions_proto_decoder_pending(&d));
    sessions_proto_decoder_drop(&d);
    buf_drop(&exit);
    buf_drop(&bytes);
}

TEST(a_descriptor_mark_is_masked_and_a_bad_length_refused) {
    struct buf f;
    buf_init(&f, alloc_heap());
    sessions_proto_encode(SESSIONS_MSG_IDENTIFY_STDIN, 1, STR(""), &f);
    f.ptr[7] = (char)((uint8_t)f.ptr[7] | 0x80);
    struct sessions_proto_decoder d;
    sessions_proto_decoder_init(&d, alloc_heap());
    sessions_proto_decoder_push(&d, buf_str(&f));
    uint32_t kind = 0;
    str payload;
    struct error err;
    CHECK_EQ(sessions_proto_decoder_next(&d, &kind, &payload, &err), sessions_proto_frame);
    CHECK_EQ(kind, SESSIONS_MSG_IDENTIFY_STDIN);
    sessions_proto_decoder_drop(&d);
    sessions_proto_decoder_init(&d, alloc_heap());
    static const char three[16] = {1, 0, 0, 0, 3};
    sessions_proto_decoder_push(&d, (str){three, sizeof three});
    CHECK_EQ(sessions_proto_decoder_next(&d, &kind, &payload, &err), sessions_proto_bad);
    sessions_proto_decoder_drop(&d);
    buf_drop(&f);
}

TEST(file_opens_round_trip_and_an_empty_path_is_stdin) {
    struct sessions_proto_file_open w = {.stream = 4, .fd = -1, .has_flags = true, .flags = SESSIONS_PROTO_O_APPEND};
    buf_init(&w.path, alloc_heap());
    buf_put(&w.path, STR("C:/x y.txt"));
    struct buf bytes;
    buf_init(&bytes, alloc_heap());
    sessions_proto_file_open_encode(&w, &bytes);
    struct sessions_proto_file_open back;
    buf_init(&back.path, alloc_heap());
    CHECK(sessions_proto_file_open_decode(buf_str(&bytes), true, &back));
    CHECK(back.stream == 4 && back.fd == -1 && back.has_flags && back.flags == SESSIONS_PROTO_O_APPEND);
    CHECK_STR_EQ(buf_str(&back.path), STR("C:/x y.txt"));
    static const char read[8] = {3};
    CHECK(sessions_proto_file_open_decode((str){read, sizeof read}, false, &back));
    CHECK(back.stream == 3 && back.fd == 0 && !back.has_flags);
    CHECK_STR_EQ(buf_str(&back.path), STR("-"));
    str s;
    CHECK(!sessions_proto_c_string(STR("abc"), &s));
    CHECK(!sessions_proto_c_string(STR(""), &s));
    buf_drop(&back.path);
    buf_drop(&bytes);
    buf_drop(&w.path);
}
