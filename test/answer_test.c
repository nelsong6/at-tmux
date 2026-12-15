// Typed answers (command/answer.rs's tests): values typed, fields named as the variables, a
// record's fields, the picker's rows and output, and captured text as lines.
#include <test_harness.h>

#include "sessions/answer.h"

// pane_id is %2 and tab_name has no value; @claude is "working".
static bool map_field(const void *context, str name, struct allocator *a, struct sessions_format_value *out) {
    (void)context;
    (void)a;
    if (str_eq(name, STR("pane_id"))) {
        *out = (struct sessions_format_value){.kind = SESSIONS_FORMAT_PANE, .has = true, .text = out->text, .id = 2};
        return true;
    }
    if (str_eq(name, STR("tab_name"))) {
        out->kind = SESSIONS_FORMAT_TEXT;
        out->has = false;
        return true;
    }
    return false;
}

static bool map_user_option(const void *context, str name, struct buf *out) {
    (void)context;
    if (!str_eq(name, STR("@claude"))) {
        return false;
    }
    buf_put(out, STR("working"));
    return true;
}

static const struct sessions_answer_fields MAP = {.field = map_field, .user_option = map_user_option};

static struct lang_field_ref known(enum lang_field f) {
    struct lang_field_ref r = {.field_case = lang_field_ref_is_known};
    r.field.known = f;
    return r;
}

static struct lang_field_ref user_option(str name) {
    struct lang_field_ref r = {.field_case = lang_field_ref_is_user_option};
    r.field.user_option = name;
    return r;
}

TEST(values_are_typed_and_none_is_unset) {
    struct allocator *a = alloc_heap();
    struct sessions_format_value number = {.kind = SESSIONS_FORMAT_NUMBER, .has = true, .number = 3};
    struct lang_value *v = sessions_answer_value(a, &number);
    CHECK(v->value_case == lang_value_is_number);
    CHECK(lang_value_get_number(v) != nullptr && *lang_value_get_number(v) == 3);
    lang_free(a, &lang_value_desc, v);

    struct sessions_format_value pane = {.kind = SESSIONS_FORMAT_PANE, .has = true, .id = 4};
    v = sessions_answer_value(a, &pane);
    CHECK(v->value_case == lang_value_is_pane);
    CHECK(lang_value_get_pane(v) != nullptr && lang_value_get_pane(v)->id == 4);
    lang_free(a, &lang_value_desc, v);

    struct sessions_format_value text = {.kind = SESSIONS_FORMAT_TEXT, .has = false};
    v = sessions_answer_value(a, &text);
    CHECK(v->value_case == lang_value_is_unset);
    lang_free(a, &lang_value_desc, v);
}

TEST(field_names_are_the_variables) {
    CHECK_STR_EQ(str_from(sessions_answer_field_name(lang_field_pane_id)), STR("pane_id"));
    CHECK(sessions_answer_field_name(lang_field_unspecified) == nullptr);
    // Every field after unspecified has a name, up to the table's end.
    CHECK(sessions_answer_field_name(lang_field_tab_name) != nullptr);
}

TEST(an_asked_record_has_each_asked_field_a_whole_one_only_set_ones) {
    struct allocator *a = alloc_heap();
    const struct lang_field_ref asked[] = {
        known(lang_field_pane_id),
        known(lang_field_tab_name),
        // No variable for it: left out.
        known(lang_field_session_name),
        user_option(STR("claude")),
        user_option(STR("none")),
    };
    struct lang_record *r = sessions_answer_record_of(a, &MAP, asked, 5);
    CHECK_EQ(r->values.len, 4);
    CHECK(r->values.items[0].value->value_case == lang_value_is_pane);
    CHECK(lang_value_get_pane(r->values.items[0].value)->id == 2);
    CHECK(r->values.items[1].value->value_case == lang_value_is_unset);
    CHECK(r->values.items[2].value->value_case == lang_value_is_text);
    CHECK_STR_EQ(*lang_value_get_text(r->values.items[2].value), STR("working"));
    CHECK(r->values.items[3].value->value_case == lang_value_is_unset);
    lang_free(a, &lang_record_desc, r);

    struct lang_record *whole = sessions_answer_record_of(a, &MAP, nullptr, 0);
    CHECK_EQ(whole->values.len, 1);
    CHECK(whole->values.items[0].field->field_case == lang_field_ref_is_known);
    CHECK(*lang_field_ref_get_known(whole->values.items[0].field) == lang_field_pane_id);
    lang_free(a, &lang_record_desc, whole);
}

TEST(picker_rows_are_tab_separated_lines) {
    str tags[] = {STR("a"), STR("b")};
    const struct lang_row rows[] = {
        {.depth = 1,
         .name = STR("n"),
         .description = STR("d"),
         .hint = STR("h"),
         .id = 7,
         .tags = {.items = tags, .len = 2}},
        {0},
    };
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_answer_picker_rows(rows, 2, &b);
    CHECK_STR_EQ(buf_str(&b), STR("1\tn\td\th\t7\ta b\n0\t\t\t\t0\t\n"));
    buf_drop(&b);
}

// Whether the picker's output reads as want_row (nullptr: a cancel) and want_text.
static bool picked(int status, str out, const uint32_t *want_row, const char *want_text) {
    struct buf text;
    buf_init(&text, alloc_heap());
    uint32_t row = 0;
    bool got = sessions_answer_picker_output(status, out, &row, &text);
    bool same = got == (want_row != nullptr) && (want_row == nullptr || row == *want_row) &&
                str_eq(buf_str(&text), str_from(want_text));
    buf_drop(&text);
    return same;
}

TEST(the_pickers_output_is_a_row_and_its_text_or_a_cancel) {
    const uint32_t twelve = 12;
    const uint32_t three = 3;
    CHECK(picked(0, STR("12\r\n"), &twelve, ""));
    CHECK(picked(0, STR("3\tsome text\nmore"), &three, "some text"));
    CHECK(picked(0, STR(""), nullptr, ""));
    CHECK(picked(1, STR("3"), nullptr, ""));
    CHECK(picked(130, STR("3"), nullptr, ""));
    CHECK(picked(0, STR("3x"), nullptr, ""));
    CHECK(picked(0, STR("\t"), nullptr, ""));
}

// Whether text captured is count lines, want joined by `|`.
static bool lines_are(str text, size_t count, const char *want) {
    struct allocator *a = alloc_heap();
    struct lang_answer *answer = sessions_answer_captured(a, text);
    struct buf b;
    buf_init(&b, a);
    bool ok = answer->answer_case == lang_answer_is_captured && lang_answer_get_captured(answer)->lines.len == count;
    for (size_t i = 0; ok && i < lang_answer_get_captured(answer)->lines.len; i++) {
        if (i != 0) {
            buf_put_byte(&b, '|');
        }
        buf_put(&b, lang_answer_get_captured(answer)->lines.items[i].text);
    }
    ok = ok && str_eq(buf_str(&b), str_from(want));
    buf_drop(&b);
    lang_free(a, &lang_answer_desc, answer);
    return ok;
}

TEST(captured_lines_as_the_sink_split_them) {
    CHECK(lines_are(STR("a\nb\n"), 2, "a|b"));
    CHECK(lines_are(STR("a\n\nb"), 3, "a||b"));
    CHECK(lines_are(STR("\n"), 0, ""));
    CHECK(lines_are(STR(""), 0, ""));
    CHECK(lines_are(STR("\n\n"), 2, "|"));
}
