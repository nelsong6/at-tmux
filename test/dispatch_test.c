// A client's frames (dispatch.rs's test; its old_client tests went with the cutover bridge).
#include <test_harness.h>

#include "sessions/dispatch.h"

#include <language.h>

TEST(a_command_is_a_batch_on_the_wire) {
    struct allocator *a = alloc_heap();
    struct buf bytes;
    buf_init(&bytes, a);
    sessions_dispatch_encode_command(nullptr, 0, &bytes);
    CHECK_EQ(bytes.len, 0);
    struct lang_batch *back = lang_new(a, &lang_batch_desc);
    struct error err;
    CHECK(lang_decode(a, &lang_batch_desc, buf_str(&bytes), back, &err) == status_ok);
    CHECK_EQ(back->requests.len, 0);
    lang_free(a, &lang_batch_desc, back);
    struct lang_request *r = lang_new(a, &lang_request_desc);
    lang_request_set_start_server(r, lang_new(a, &lang_start_server_desc));
    buf_clear(&bytes);
    sessions_dispatch_encode_command(&r, 1, &bytes);
    back = lang_new(a, &lang_batch_desc);
    CHECK(lang_decode(a, &lang_batch_desc, buf_str(&bytes), back, &err) == status_ok);
    CHECK_EQ(back->requests.len, 1);
    CHECK(lang_request_get_start_server(&back->requests.items[0]) != nullptr);
    lang_free(a, &lang_batch_desc, back);
    lang_free(a, &lang_request_desc, r);
    buf_drop(&bytes);
}
