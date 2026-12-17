// Typed answers (answer.c, interfaces.md 3.6): what a command gives a tool that asked. A command
// builds its answer here and hands it to sessions_item_answer, only when sessions_item_answer_wanted;
// the queue keeps the request's answer (an error stays) and gives it to the requests piece's sink
// (the registry's answer_sink) once the request's commands are done. Every answer is new, from a,
// for lang_free.
#ifndef SESSIONS_ANSWER_H
#define SESSIONS_ANSWER_H

#include "base.h"
#include "language.h"

#include "sessions/format.h"

struct sessions_core;

// Done, with nothing to give back.
struct lang_answer *sessions_answer_done(struct allocator *a);
// The pane a command made (answer_new_pane).
struct lang_answer *sessions_answer_new_pane(struct allocator *a, uint32_t pane);
// The tab `tab new` or `pane break` made or found, its index and pane (answer_new_window): the
// tab's active pane when pane is nullptr.
struct lang_answer *sessions_answer_tab_new(struct allocator *a, const struct sessions_core *core, uint32_t tab,
                                            uint32_t index, const uint32_t *pane);
// The session `session new` made, or found with -A, its current tab and that tab's active pane
// (answer_new_session).
struct lang_answer *sessions_answer_session_new(struct allocator *a, const struct sessions_core *core,
                                                uint32_t session);
// `pane capture`'s text as its lines, a last line end dropped (server_tool_captured).
struct lang_answer *sessions_answer_captured(struct allocator *a, str text);
// A popup closed: its program's exit and what it wrote (answer_popup_closed).
struct lang_answer *sessions_answer_popup(struct allocator *a, int32_t exit, str output);
// A picker's answer (answer_picked): the row picked (row nullptr: cancelled, 130), and its text.
struct lang_answer *sessions_answer_picked(struct allocator *a, const uint32_t *row, str text, bool withdrawn);

// `option show`'s options (answer_options), each added with answer_add_option's: name, its value
// typed (a number or flag option as such, else its text), and whether it came from a parent.
struct lang_answer *sessions_answer_options(struct allocator *a);
void sessions_answer_add_option_number(struct allocator *a, struct lang_answer *answer, str name, int64_t number,
                                       bool inherited);
void sessions_answer_add_option_flag(struct allocator *a, struct lang_answer *answer, str name, bool flag,
                                     bool inherited);
void sessions_answer_add_option_text(struct allocator *a, struct lang_answer *answer, str name, str text,
                                     bool inherited);
// `environment show`'s variables (answer_environment, answer_add_variable): a removed one has no
// value (value nullptr).
struct lang_answer *sessions_answer_environment(struct allocator *a);
void sessions_answer_add_variable(struct allocator *a, struct lang_answer *answer, str name, const str *value,
                                  bool hidden);
// Records for a Query or List (answer_query, answer_list, answer_add_record), each record taken.
struct lang_answer *sessions_answer_records(struct allocator *a);
void sessions_answer_add_record(struct allocator *a, struct lang_answer *answer, struct lang_record *record);
// One record (taken): a Query's answer.
struct lang_answer *sessions_answer_record(struct allocator *a, struct lang_record *record);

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
