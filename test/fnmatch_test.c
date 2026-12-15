#include "sessions/fnmatch.h"

#include <test_harness.h>

TEST(fnmatch_matches_as_libc) {
    CHECK(sessions_fnmatch(STR("*"), STR(""), false));
    CHECK(sessions_fnmatch(STR("DISPLAY"), STR("DISPLAY"), false));
    CHECK(sessions_fnmatch(STR("SSH_*"), STR("SSH_AUTH_SOCK"), false));
    CHECK(!sessions_fnmatch(STR("SSH_*"), STR("XSSH_A"), false));
    CHECK(sessions_fnmatch(STR("a?c"), STR("abc"), false));
    CHECK(sessions_fnmatch(STR("[a-c]x"), STR("bx"), false));
    CHECK(!sessions_fnmatch(STR("[!a-c]x"), STR("bx"), false));
    CHECK(sessions_fnmatch(STR("*ABC*"), STR("xxabcxx"), true));
    CHECK(!sessions_fnmatch(STR("*ABC*"), STR("xxabcxx"), false));
    CHECK(sessions_fnmatch(STR("a\\*"), STR("a*"), false));
    // A code point is one character to ?.
    CHECK(sessions_fnmatch(STR("a?c"), STR("a\xe2\x80\xa2" "c"), false));
}
