// Typed answers (the fork's answer.c and server-tool.c's builders): what a command gives a tool that
// asked, and the picker program's rows and pick.
#include "sessions/answer.h"

#include <inttypes.h>

#include "sessions/core.h"
#include "sessions/session.h"
#include "sessions/tab.h"

struct lang_answer *sessions_answer_done(struct allocator *a) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    lang_answer_set_done(answer, lang_new(a, &lang_done_desc));
    return answer;
}

static struct lang_pane_id *answer_pane_id(struct allocator *a, uint32_t id) {
    struct lang_pane_id *p = lang_new(a, &lang_pane_id_desc);
    p->id = id;
    return p;
}

static struct lang_tab_id *answer_tab_id(struct allocator *a, uint32_t id) {
    struct lang_tab_id *t = lang_new(a, &lang_tab_id_desc);
    t->id = id;
    return t;
}

static struct lang_session_id *answer_session_id(struct allocator *a, uint32_t id) {
    struct lang_session_id *s = lang_new(a, &lang_session_id_desc);
    s->id = id;
    return s;
}

struct lang_answer *sessions_answer_new_pane(struct allocator *a, uint32_t pane) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_new_pane_answer *n = lang_new(a, &lang_new_pane_answer_desc);
    n->pane = answer_pane_id(a, pane);
    lang_answer_set_new_pane(answer, n);
    return answer;
}

struct lang_answer *sessions_answer_tab_new(struct allocator *a, const struct sessions_core *core, uint32_t tab,
                                            uint32_t index, const uint32_t *pane) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_tab_new_answer *n = lang_new(a, &lang_tab_new_answer_desc);
    n->tab = answer_tab_id(a, tab);
    n->index = index;
    if (pane != nullptr) {
        n->pane = answer_pane_id(a, *pane);
    } else {
        const struct sessions_tab *t = sessions_core_tab(core, tab);
        if (t != nullptr && t->has_active) {
            n->pane = answer_pane_id(a, t->active);
        }
    }
    lang_answer_set_tab_new(answer, n);
    return answer;
}

struct lang_answer *sessions_answer_session_new(struct allocator *a, const struct sessions_core *core,
                                                uint32_t session) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_session_new_answer *n = lang_new(a, &lang_session_new_answer_desc);
    n->session = answer_session_id(a, session);
    const struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl =
        s != nullptr && s->has_current ? sessions_session_winlink(s, s->current) : nullptr;
    if (wl != nullptr) {
        n->tab = answer_tab_id(a, wl->tab);
        const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        if (t != nullptr && t->has_active) {
            n->pane = answer_pane_id(a, t->active);
        }
    }
    lang_answer_set_session_new(answer, n);
    return answer;
}

struct lang_answer *sessions_answer_captured(struct allocator *a, str text) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_captured *c = lang_new(a, &lang_captured_desc);
    if (str_ends_with(text, STR("\n"))) {
        text.len--;
    }
    if (text.len != 0) {
        size_t start = 0;
        for (size_t i = 0; i <= text.len; i++) {
            if (i == text.len || text.ptr[i] == '\n') {
                struct lang_captured_line *line = lang_list_push(a, &lang_captured_line_desc, &c->lines);
                line->text = lang_str_copy(a, str_slice(text, start, i - start));
                start = i + 1;
            }
        }
    }
    lang_answer_set_captured(answer, c);
    return answer;
}

struct lang_answer *sessions_answer_popup(struct allocator *a, int32_t exit, str output) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_popup_answer *p = lang_new(a, &lang_popup_answer_desc);
    p->exit = exit;
    p->output = lang_str_copy(a, output);
    lang_answer_set_popup(answer, p);
    return answer;
}

struct lang_answer *sessions_answer_picked(struct allocator *a, const uint32_t *row, str text, bool withdrawn) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_picker_answer *p = lang_new(a, &lang_picker_answer_desc);
    p->text = lang_str_copy(a, text);
    p->withdrawn = withdrawn;
    if (row != nullptr) {
        p->result_case = lang_picker_answer_is_row;
        p->result.row = *row;
    } else {
        p->result_case = lang_picker_answer_is_cancelled;
        p->result.cancelled = lang_new(a, &lang_done_desc);
    }
    lang_answer_set_picker(answer, p);
    return answer;
}

struct lang_answer *sessions_answer_options(struct allocator *a) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    lang_answer_set_options(answer, lang_new(a, &lang_options_desc));
    return answer;
}

static struct lang_value *answer_option_add(struct allocator *a, struct lang_answer *answer, str name, bool inherited) {
    struct lang_option_value *o = lang_list_push(a, &lang_option_value_desc, &lang_answer_get_options(answer)->options);
    o->name = lang_str_copy(a, name);
    o->inherited = inherited;
    o->value = lang_new(a, &lang_value_desc);
    return o->value;
}

void sessions_answer_add_option_number(struct allocator *a, struct lang_answer *answer, str name, int64_t number,
                                       bool inherited) {
    lang_value_set_number(answer_option_add(a, answer, name, inherited), number);
}

void sessions_answer_add_option_flag(struct allocator *a, struct lang_answer *answer, str name, bool flag,
                                     bool inherited) {
    lang_value_set_flag(answer_option_add(a, answer, name, inherited), flag);
}

void sessions_answer_add_option_text(struct allocator *a, struct lang_answer *answer, str name, str text,
                                     bool inherited) {
    lang_value_set_text(answer_option_add(a, answer, name, inherited), lang_str_copy(a, text));
}

struct lang_answer *sessions_answer_environment(struct allocator *a) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    lang_answer_set_environment(answer, lang_new(a, &lang_environment_desc));
    return answer;
}

void sessions_answer_add_variable(struct allocator *a, struct lang_answer *answer, str name, const str *value,
                                  bool hidden) {
    struct lang_environment_variable *v =
        lang_list_push(a, &lang_environment_variable_desc, &lang_answer_get_environment(answer)->variables);
    v->name = lang_str_copy(a, name);
    v->has_value = value != nullptr;
    if (value != nullptr) {
        v->value = lang_str_copy(a, *value);
    }
    v->hidden = hidden;
}

struct lang_answer *sessions_answer_records(struct allocator *a) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    lang_answer_set_records(answer, lang_new(a, &lang_records_desc));
    return answer;
}

void sessions_answer_add_record(struct allocator *a, struct lang_answer *answer, struct lang_record *record) {
    struct lang_record *r = lang_list_push(a, &lang_record_desc, &lang_answer_get_records(answer)->records);
    *r = *record;
    *record = (struct lang_record){0};
    lang_free(a, &lang_record_desc, record);
}

struct lang_answer *sessions_answer_record(struct allocator *a, struct lang_record *record) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    lang_answer_set_record(answer, record);
    return answer;
}

struct lang_value *sessions_answer_value(struct allocator *a, const struct sessions_format_value *v) {
    struct lang_value *value = lang_new(a, &lang_value_desc);
    if (!v->has) {
        lang_value_set_unset(value, lang_new(a, &lang_unset_desc));
        return value;
    }
    switch (v->kind) {
    case SESSIONS_FORMAT_TEXT:
        lang_value_set_text(value, lang_str_copy(a, buf_str(&v->text)));
        break;
    case SESSIONS_FORMAT_NUMBER:
        lang_value_set_number(value, v->number);
        break;
    case SESSIONS_FORMAT_FLAG:
        lang_value_set_flag(value, v->flag);
        break;
    case SESSIONS_FORMAT_TIME:
        lang_value_set_time(value, v->number);
        break;
    case SESSIONS_FORMAT_PANE:
        lang_value_set_pane(value, answer_pane_id(a, v->id));
        break;
    case SESSIONS_FORMAT_TAB:
        lang_value_set_tab(value, answer_tab_id(a, v->id));
        break;
    case SESSIONS_FORMAT_SESSION:
        lang_value_set_session(value, answer_session_id(a, v->id));
        break;
    }
    return value;
}

const char *sessions_answer_field_name(enum lang_field field) {
    const char *name = nullptr;
    enum lang_value_type type;
    return lang_format_field_of(field, &name, &type) ? name : nullptr;
}

// One field's value for a record (server_tool_record's): nullptr when there is no variable for it,
// or when not asked and it has no value.
static struct lang_value *answer_field_value(struct allocator *a, const struct sessions_answer_fields *fields,
                                             const struct lang_field_ref *ref, bool asked) {
    struct lang_value *value = nullptr;
    switch (ref->field_case) {
    case lang_field_ref_field_none:
        return nullptr;
    case lang_field_ref_is_known: {
        const char *name = sessions_answer_field_name(*lang_field_ref_get_known(ref));
        if (name == nullptr || fields->field == nullptr) {
            return nullptr;
        }
        struct sessions_format_value v = {0};
        buf_init(&v.text, a);
        bool found = fields->field(fields->context, str_from(name), a, &v);
        if (found) {
            value = sessions_answer_value(a, &v);
        }
        buf_drop(&v.text);
        if (!found) {
            return nullptr;
        }
        break;
    }
    case lang_field_ref_is_user_option: {
        struct buf name;
        buf_init(&name, a);
        str option = *lang_field_ref_get_user_option(ref);
        buf_format(&name, "@%.*s", (int)option.len, option.ptr);
        struct buf text;
        buf_init(&text, a);
        value = lang_new(a, &lang_value_desc);
        if (fields->user_option != nullptr && fields->user_option(fields->context, buf_str(&name), &text)) {
            lang_value_set_text(value, lang_str_copy(a, buf_str(&text)));
        } else {
            lang_value_set_unset(value, lang_new(a, &lang_unset_desc));
        }
        buf_drop(&text);
        buf_drop(&name);
        break;
    }
    }
    if (!asked && value->value_case == lang_value_is_unset) {
        lang_free(a, &lang_value_desc, value);
        return nullptr;
    }
    return value;
}

static void answer_record_put(struct allocator *a, struct lang_record *record, const struct lang_field_ref *ref,
                              struct lang_value *value) {
    struct lang_field_value *fv = lang_list_push(a, &lang_field_value_desc, &record->values);
    fv->field = lang_new(a, &lang_field_ref_desc);
    switch (ref->field_case) {
    case lang_field_ref_field_none:
        break;
    case lang_field_ref_is_known:
        lang_field_ref_set_known(fv->field, *lang_field_ref_get_known(ref));
        break;
    case lang_field_ref_is_user_option:
        lang_field_ref_set_user_option(fv->field, lang_str_copy(a, *lang_field_ref_get_user_option(ref)));
        break;
    }
    fv->value = value;
}

struct lang_record *sessions_answer_record_of(struct allocator *a, const struct sessions_answer_fields *fields,
                                              const struct lang_field_ref *asked, size_t count) {
    struct lang_record *record = lang_new(a, &lang_record_desc);
    if (count == 0) {
        // Every field of the language's table, in its order (the glue's at_glue_fields).
        for (int32_t n = 1; sessions_answer_field_name((enum lang_field)n) != nullptr; n++) {
            struct lang_field_ref ref = {.field_case = lang_field_ref_is_known};
            ref.field.known = (enum lang_field)n;
            struct lang_value *value = answer_field_value(a, fields, &ref, false);
            if (value != nullptr) {
                answer_record_put(a, record, &ref, value);
            }
        }
        return record;
    }
    for (size_t i = 0; i < count; i++) {
        struct lang_value *value = answer_field_value(a, fields, &asked[i], true);
        if (value != nullptr) {
            answer_record_put(a, record, &asked[i], value);
        }
    }
    return record;
}

void sessions_answer_picker_rows(const struct lang_row *rows, size_t count, struct buf *out) {
    for (size_t i = 0; i < count; i++) {
        const struct lang_row *r = &rows[i];
        buf_format(out, "%" PRIu32 "\t%.*s\t%.*s\t%.*s\t%" PRIu32 "\t", r->depth, (int)r->name.len, r->name.ptr,
                   (int)r->description.len, r->description.ptr, (int)r->hint.len, r->hint.ptr, r->id);
        for (size_t t = 0; t < r->tags.len; t++) {
            if (t != 0) {
                buf_put_byte(out, ' ');
            }
            buf_put(out, r->tags.items[t]);
        }
        buf_put_byte(out, '\n');
    }
}

// The next field of line, up to a tab, taken from it.
static str answer_field(str *line) {
    size_t tab = str_find(*line, STR("\t"));
    str field = str_slice(*line, 0, tab);
    *line = tab < line->len ? str_slice(*line, tab + 1, line->len - tab - 1) : STR("");
    return field;
}

// A field's number, 0 for one that isn't (or is past a uint32).
static uint32_t answer_field_number(str field) {
    if (field.len == 0) {
        return 0;
    }
    uint64_t n = 0;
    for (size_t i = 0; i < field.len; i++) {
        if (field.ptr[i] < '0' || field.ptr[i] > '9') {
            return 0;
        }
        n = n * 10 + (uint64_t)(field.ptr[i] - '0');
        if (n > UINT32_MAX) {
            return 0;
        }
    }
    return (uint32_t)n;
}

void sessions_answer_picker_parse_rows(struct allocator *a, str text, struct lang_picker_open *into) {
    while (text.len > 0) {
        size_t nl = str_find(text, STR("\n"));
        str line = str_slice(text, 0, nl);
        text = nl < text.len ? str_slice(text, nl + 1, text.len - nl - 1) : STR("");
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') {
            line.len--;
        }
        if (line.len == 0) {
            continue;
        }
        struct lang_row *r = lang_list_push(a, &lang_row_desc, &into->rows);
        r->depth = answer_field_number(answer_field(&line));
        r->name = lang_str_copy(a, answer_field(&line));
        r->description = lang_str_copy(a, answer_field(&line));
        r->hint = lang_str_copy(a, answer_field(&line));
        r->id = answer_field_number(answer_field(&line));
        str tags = answer_field(&line);
        while (tags.len > 0) {
            size_t sp = str_find(tags, STR(" "));
            if (sp != 0) {
                lang_strs_push(a, &r->tags, str_slice(tags, 0, sp));
            }
            tags = sp < tags.len ? str_slice(tags, sp + 1, tags.len - sp - 1) : STR("");
        }
    }
}

bool sessions_answer_picker_output(int status, str out, uint32_t *row, struct buf *text) {
    size_t end = 0;
    while (end < out.len && out.ptr[end] != '\r' && out.ptr[end] != '\n') {
        end++;
    }
    str line = str_slice(out, 0, end);
    size_t tab = str_find(line, STR("\t"));
    str id = str_slice(line, 0, tab);
    str rest = tab == line.len ? (str){0} : str_slice(line, tab + 1, line.len - tab - 1);
    size_t at = 0;
    while (at < id.len && (id.ptr[at] == ' ' || id.ptr[at] == '\t' || id.ptr[at] == '\n' || id.ptr[at] == '\r' ||
                           id.ptr[at] == '\f' || id.ptr[at] == '\v')) {
        at++;
    }
    if (at < id.len && id.ptr[at] == '+') {
        at++;
    }
    id = str_slice(id, at, id.len - at);
    if (status != 0 || id.len == 0) {
        return false;
    }
    uint64_t n = 0;
    bool over = false;
    for (size_t i = 0; i < id.len; i++) {
        if (id.ptr[i] < '0' || id.ptr[i] > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(id.ptr[i] - '0');
        if (n > (UINT64_MAX - d) / 10) {
            over = true;
        } else {
            n = n * 10 + d;
        }
    }
    *row = over ? (uint32_t)UINT64_MAX : (uint32_t)n;
    buf_put(text, rest);
    return true;
}
