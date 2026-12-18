// What calls give back (answer.c): a pane's captured lines, the format's values and records, and the picker
// program's rows and pick. A typed command answers only with what it prints (the queue's Typed). Every answer is
// new, from a, for lang_free.
#ifndef SESSIONS_ANSWER_H
#define SESSIONS_ANSWER_H

#include "base.h"
#include "language.h"

#include "sessions/format.h"

struct sessions_core;

// `pane capture`'s text as its lines, a last line end dropped (server_tool_captured).
struct lang_answer *sessions_answer_captured(struct allocator *a, str text);

// A field's value as its format callback types it (server_tool_value): one with no value here is
// unset. New, from a.
struct lang_value *sessions_answer_value(struct allocator *a, const struct sessions_format_value *v);
// The variable a language field names: lang_field_pane_id is `pane_id`; nullptr for unspecified.
const char *sessions_answer_field_name(enum lang_field field);

// What a record reads its values from: a variable's typed value (format_record_field: false if
// there is no such variable; out is the caller's, zeroed, its text from out's allocator once
// set), and a user option's text, with its @ (format_record_lookup), appended to out.
struct sessions_answer_fields {
    const void *context;
    bool (*field)(const void *context, str name, struct allocator *a, struct sessions_format_value *out);
    bool (*user_option)(const void *context, str name, struct buf *out);
};

// The record of one object (server_tool_record): the fields asked for (a Query's or List's), each
// with its value or unset, a field there is no variable for left out; or with none asked, every
// field that has a value.
struct lang_record *sessions_answer_record_of(struct allocator *a, const struct sessions_answer_fields *fields,
                                              const struct lang_field_ref *asked, size_t count);
// A Picker's rows as the picker program reads them: depth, name, description, hint, id and tags
// (space separated), tab separated, a row a line (server_tool_picker_rows); appended to out.
void sessions_answer_picker_rows(const struct lang_row *rows, size_t count, struct buf *out);
// Rows in that text, appended to into's rows (a PickerOpen's, as a tool would have given them): a
// line a row, its fields as above. A field missing is empty, a depth or id that isn't a number is
// 0, and an empty line is no row.
void sessions_answer_picker_parse_rows(struct allocator *a, str text, struct lang_picker_open *into);
// What the picker program printed, as a pick (server_tool_picked): the picked row's id, then a tab
// and the text for a row that asks for text, on its first line; nothing, a failure, or a first word
// that isn't a number is a cancel (false). The text is appended to text.
bool sessions_answer_picker_output(int status, str out, uint32_t *row, struct buf *text);

#endif
