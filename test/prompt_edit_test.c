// The prompt's line editor (ui/prompt/edit.rs's tests): typing, moving, words, history, paste,
// completion, single-key, numeric, key and incremental prompts, and vi keys.
#include <ammon_test.h>

#include "sessions/prompt.h"

struct t_host {
    bool has_paste;
    str paste;
    bool has_with;
    str with;
    // The words and offsets complete was asked for.
    struct buf words[4];
    size_t offsets[4];
    size_t ncompletions;
};

static bool t_paste_top(void *self, struct buf *out) {
    struct t_host *h = self;
    if (h->has_paste) {
        buf_put(out, h->paste);
    }
    return h->has_paste;
}

static void t_key_name(void *self, platform_key_code key, struct buf *out) {
    (void)self;
    buf_format(out, "key%llu", (unsigned long long)key);
}

static bool t_complete(void *self, const struct sessions_prompt_editor *e, str word, size_t offset,
                       struct buf *out) {
    (void)e;
    struct t_host *h = self;
    buf_init(&h->words[h->ncompletions], alloc_heap());
    buf_put(&h->words[h->ncompletions], word);
    h->offsets[h->ncompletions] = offset;
    h->ncompletions++;
    if (h->has_with) {
        buf_put(out, h->with);
    }
    return h->has_with;
}

struct t {
    struct sessions_prompt_history history;
    struct t_host host;
    struct sessions_prompt_host ops;
    bool vi;
};

static void t_init(struct t *t) {
    *t = (struct t){0};
    sessions_prompt_history_init(&t->history, alloc_heap());
    t->ops = (struct sessions_prompt_host){&t->host, t_paste_top, t_key_name, t_complete};
}

static void t_drop(struct t *t) {
    sessions_prompt_history_drop(&t->history);
    for (size_t i = 0; i < t->host.ncompletions; i++) {
        buf_drop(&t->host.words[i]);
    }
}

// A key, its outcome into out (dropped by the caller).
static void t_key_out(struct t *t, struct sessions_prompt_editor *e, platform_key_code key,
                      struct sessions_prompt_outcome *out) {
    struct sessions_prompt_env env = {
        .vi = t->vi,
        .separators = STR("!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~"),
        .history_limit = 100,
        .history = &t->history,
        .host = &t->ops,
    };
    sessions_prompt_editor_key(e, key, &env, out);
}

static void t_key(struct t *t, struct sessions_prompt_editor *e, platform_key_code key) {
    struct sessions_prompt_outcome out;
    t_key_out(t, e, key, &out);
    sessions_prompt_outcome_drop(&out);
}

static void t_type(struct t *t, struct sessions_prompt_editor *e, const char *s) {
    for (size_t i = 0; s[i] != 0; i++) {
        t_key(t, e, (uint8_t)s[i]);
    }
}

// The editor's text, in b (cleared first).
static str text(struct buf *b, const struct sessions_prompt_editor *e) {
    buf_clear(b);
    sessions_prompt_editor_text(e, b);
    return buf_str(b);
}

static platform_key_code ctrl(char c) {
    return (platform_key_code)c | PLATFORM_KEYC_CTRL;
}

// Whether a step is an answer with text (nullptr for none), done and close.
static bool is_answer(const struct sessions_prompt_step *s, const char *text, bool done,
                      enum sessions_prompt_close close) {
    if (s->kind != SESSIONS_PROMPT_STEP_ANSWER || s->done != done || s->close != close) {
        return false;
    }
    if (text == nullptr) {
        return !s->has_text;
    }
    return s->has_text && str_eq(buf_str(&s->text), str_from(text));
}

static struct sessions_prompt_editor editor(const char *s, uint32_t flags, enum sessions_prompt_kind kind) {
    struct sessions_prompt_editor e;
    sessions_prompt_editor_init(&e, alloc_heap(), str_from(s), flags, kind);
    return e;
}

TEST(typing_and_moving) {
    struct t t;
    t_init(&t);
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_editor e = editor("", 0, SESSIONS_PROMPT_COMMAND);
    t_type(&t, &e, "hello");
    CHECK_STR_EQ(text(&b, &e), STR("hello"));
    CHECK(e.index == 5);
    t_key(&t, &e, PLATFORM_KEYC_LEFT);
    t_key(&t, &e, PLATFORM_KEYC_LEFT);
    t_key(&t, &e, 'X');
    CHECK_STR_EQ(text(&b, &e), STR("helXlo"));
    CHECK(e.index == 4);
    t_key(&t, &e, PLATFORM_KEYC_BSPACE);
    CHECK_STR_EQ(text(&b, &e), STR("hello"));
    t_key(&t, &e, ctrl('a'));
    t_key(&t, &e, PLATFORM_KEYC_DC);
    CHECK_STR_EQ(text(&b, &e), STR("ello"));
    CHECK(e.index == 0);
    t_key(&t, &e, ctrl('e'));
    t_key(&t, &e, ctrl('t'));
    CHECK_STR_EQ(text(&b, &e), STR("elol"));
    t_key(&t, &e, PLATFORM_KEYC_HOME);
    t_key(&t, &e, PLATFORM_KEYC_RIGHT);
    t_key(&t, &e, ctrl('k'));
    CHECK_STR_EQ(text(&b, &e), STR("e"));
    t_key(&t, &e, ctrl('u'));
    CHECK_STR_EQ(text(&b, &e), STR(""));
    CHECK(e.index == 0);
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

TEST(a_control_character_typed_is_two_columns) {
    struct t t;
    t_init(&t);
    struct sessions_prompt_editor e = editor("", 0, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, ctrl('v'));
    CHECK((e.flags & SESSIONS_PROMPT_QUOTENEXT) != 0);
    t_key(&t, &e, ctrl('x'));
    CHECK(e.buffer.len == 1);
    CHECK(e.buffer.items[0].data[0] == 0x18 && e.buffer.items[0].width == 2);
    CHECK((e.flags & SESSIONS_PROMPT_QUOTENEXT) == 0);
    sessions_prompt_editor_drop(&e);
    t_drop(&t);
}

TEST(enter_answers_and_keeps_history) {
    struct t t;
    t_init(&t);
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_outcome out;
    struct sessions_prompt_editor e = editor("tab new", 0, SESSIONS_PROMPT_COMMAND);
    t_key_out(&t, &e, '\r', &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "tab new", true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT));
    sessions_prompt_outcome_drop(&out);
    CHECK(t.history.lists[0].len == 1);
    CHECK_STR_EQ(buf_str(&t.history.lists[0].items[0]), STR("tab new"));
    // Escape cancels.
    t_key_out(&t, &e, 0x1b, &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], nullptr, true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    // Up brings the history back, down the empty line.
    e = editor("", 0, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, PLATFORM_KEYC_UP);
    CHECK_STR_EQ(text(&b, &e), STR("tab new"));
    t_key(&t, &e, PLATFORM_KEYC_UP);
    CHECK_STR_EQ(text(&b, &e), STR("tab new"));
    t_key(&t, &e, PLATFORM_KEYC_DOWN);
    CHECK_STR_EQ(text(&b, &e), STR(""));
    sessions_prompt_editor_drop(&e);
    // Another kind has a history of its own.
    e = editor("", 0, SESSIONS_PROMPT_SEARCH);
    t_key(&t, &e, PLATFORM_KEYC_UP);
    CHECK_STR_EQ(text(&b, &e), STR(""));
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

// Whether list holds exactly the lines given.
static bool lines_are(const struct sessions_prompt_lines *l, const char *const *lines, size_t n) {
    if (l->len != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!str_eq(buf_str(&l->items[i]), str_from(lines[i]))) {
            return false;
        }
    }
    return true;
}

TEST(history_limit_and_repeats) {
    struct sessions_prompt_history h;
    sessions_prompt_history_init(&h, alloc_heap());
    sessions_prompt_history_add(&h, STR("a"), SESSIONS_PROMPT_COMMAND, 2);
    sessions_prompt_history_add(&h, STR("a"), SESSIONS_PROMPT_COMMAND, 2);
    sessions_prompt_history_add(&h, STR("b"), SESSIONS_PROMPT_COMMAND, 2);
    sessions_prompt_history_add(&h, STR("c"), SESSIONS_PROMPT_COMMAND, 2);
    CHECK(lines_are(&h.lists[0], (const char *const[]){"b", "c"}, 2));
    sessions_prompt_history_add(&h, STR("c"), SESSIONS_PROMPT_COMMAND, 2);
    CHECK(lines_are(&h.lists[0], (const char *const[]){"b", "c"}, 2));
    sessions_prompt_history_add(&h, STR("d"), SESSIONS_PROMPT_COMMAND, 1);
    CHECK(lines_are(&h.lists[0], (const char *const[]){"d"}, 1));
    sessions_prompt_history_add(&h, STR("e"), SESSIONS_PROMPT_COMMAND, 0);
    CHECK(h.lists[0].len == 0);
    sessions_prompt_history_drop(&h);
}

TEST(history_file_round_trips) {
    struct sessions_prompt_history h;
    sessions_prompt_history_init(&h, alloc_heap());
    sessions_prompt_history_load_text(&h, STR("command:tab new\nsearch:foo\nold line\nbogus:x\nwindow-target:2"),
                                      10);
    CHECK(lines_are(&h.lists[0], (const char *const[]){"tab new", "old line", "bogus:x"}, 3));
    CHECK(lines_are(&h.lists[1], (const char *const[]){"foo"}, 1));
    CHECK(lines_are(&h.lists[3], (const char *const[]){"2"}, 1));
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_prompt_history_file_text(&h, &b);
    CHECK_STR_EQ(buf_str(&b),
                 STR("command:tab new\ncommand:old line\ncommand:bogus:x\nsearch:foo\nwindow-target:2\n"));
    str home = STR("/h");
    buf_clear(&b);
    CHECK(!sessions_prompt_history_path(STR(""), &home, &b));
    CHECK(sessions_prompt_history_path(STR("/x/y"), nullptr, &b));
    CHECK_STR_EQ(buf_str(&b), STR("/x/y"));
    buf_clear(&b);
    str nhome = STR("/home/n");
    CHECK(sessions_prompt_history_path(STR("~/.h"), &nhome, &b));
    CHECK_STR_EQ(buf_str(&b), STR("/home/n/.h"));
    buf_clear(&b);
    CHECK(!sessions_prompt_history_path(STR("rel"), &home, &b));
    buf_drop(&b);
    sessions_prompt_history_drop(&h);
}

TEST(words) {
    str sep = STR("-");
    struct sessions_prompt_editor e = editor("ab-cd  ef", 0, SESSIONS_PROMPT_COMMAND);
    e.index = 0;
    sessions_prompt_editor_forward_word(&e, false, sep);
    CHECK(e.index == 2);
    sessions_prompt_editor_forward_word(&e, false, sep);
    CHECK(e.index == 3);
    sessions_prompt_editor_forward_word(&e, false, sep);
    CHECK(e.index == 5);
    sessions_prompt_editor_forward_word(&e, false, sep);
    CHECK(e.index == 9);
    e.index = 0;
    sessions_prompt_editor_forward_word(&e, true, sep);
    CHECK(e.index == 2);
    e.index = 3;
    sessions_prompt_editor_forward_word(&e, true, sep);
    CHECK(e.index == 7);
    e.index = 0;
    sessions_prompt_editor_end_word(&e, sep);
    CHECK(e.index == 1);
    sessions_prompt_editor_end_word(&e, sep);
    CHECK(e.index == 2);
    sessions_prompt_editor_end_word(&e, STR(""));
    CHECK(e.index == 4);
    e.index = 9;
    sessions_prompt_editor_backward_word(&e, sep);
    CHECK(e.index == 7);
    sessions_prompt_editor_backward_word(&e, sep);
    CHECK(e.index == 3);
    sessions_prompt_editor_backward_word(&e, STR(""));
    CHECK(e.index == 0);
    sessions_prompt_editor_drop(&e);
}

TEST(cut_word_and_paste_it_back) {
    struct t t;
    t_init(&t);
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_editor e = editor("pane split  ", 0, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, ctrl('w'));
    CHECK_STR_EQ(text(&b, &e), STR("pane "));
    CHECK(e.index == 5);
    t_key(&t, &e, ctrl('a'));
    t_key(&t, &e, ctrl('y'));
    CHECK_STR_EQ(text(&b, &e), STR("split  pane "));
    sessions_prompt_editor_drop(&e);
    // With nothing cut, the paste buffer goes in up to a control character.
    e = editor("", 0, SESSIONS_PROMPT_COMMAND);
    t.host.has_paste = true;
    t.host.paste = STR("\xc3\xa9 x\ny");
    t_key(&t, &e, ctrl('y'));
    CHECK_STR_EQ(text(&b, &e), STR("\xc3\xa9 x"));
    CHECK(e.index == 3);
    sessions_prompt_editor_drop(&e);
    // No paste buffer: nothing.
    t.host.has_paste = false;
    e = editor("q", 0, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, ctrl('y'));
    CHECK_STR_EQ(text(&b, &e), STR("q"));
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

TEST(completion_replaces_the_word) {
    struct t t;
    t_init(&t);
    struct buf b;
    buf_init(&b, alloc_heap());
    t.host.has_with = true;
    t.host.with = STR("split ");
    struct sessions_prompt_editor e = editor("pane sp", 0, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, 0x09);
    CHECK(t.host.ncompletions == 1);
    CHECK_STR_EQ(buf_str(&t.host.words[0]), STR("sp"));
    CHECK(t.host.offsets[0] == 5);
    CHECK_STR_EQ(text(&b, &e), STR("pane split "));
    CHECK(e.index == 11);
    sessions_prompt_editor_drop(&e);
    // None leaves it.
    t.host.has_with = false;
    e = editor("pa", 0, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, 0x09);
    CHECK_STR_EQ(text(&b, &e), STR("pa"));
    sessions_prompt_editor_drop(&e);
    // A menu's pick replaces the word directly.
    e = editor("-tmy", 0, SESSIONS_PROMPT_COMMAND);
    str pick = STR("-tmysession:");
    CHECK(sessions_prompt_editor_replace_word(&e, &pick, &t.ops));
    CHECK_STR_EQ(text(&b, &e), STR("-tmysession:"));
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

static bool is_pane(void *arg, str word) {
    (void)arg;
    return str_eq(word, STR("pane"));
}

TEST(noun_before) {
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_editor e = editor("pane sp", 0, SESSIONS_PROMPT_COMMAND);
    CHECK(sessions_prompt_editor_noun_before(&e, 5, is_pane, nullptr, &b));
    CHECK_STR_EQ(buf_str(&b), STR("pane"));
    CHECK(!sessions_prompt_editor_noun_before(&e, 4, is_pane, nullptr, &b));
    sessions_prompt_editor_drop(&e);
    e = editor("tab sp", 0, SESSIONS_PROMPT_COMMAND);
    CHECK(!sessions_prompt_editor_noun_before(&e, 4, is_pane, nullptr, &b));
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
}

TEST(single_key_prompts) {
    struct t t;
    t_init(&t);
    struct sessions_prompt_outcome out;
    struct sessions_prompt_editor e = editor("", SESSIONS_PROMPT_SINGLE, SESSIONS_PROMPT_COMMAND);
    t_key_out(&t, &e, 'y', &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "y", true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    // Enter is a carriage return, a control key its control character.
    e = editor("", SESSIONS_PROMPT_SINGLE, SESSIONS_PROMPT_COMMAND);
    t_key_out(&t, &e, '\r', &out);
    CHECK(out.nsteps >= 1 && is_answer(&out.steps[0], "\r", true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    e = editor("", SESSIONS_PROMPT_SINGLE, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, ctrl('c'));
    CHECK(e.buffer.items[0].data[0] == 3);
    sessions_prompt_editor_drop(&e);
    // A key that types nothing does nothing.
    e = editor("", SESSIONS_PROMPT_SINGLE, SESSIONS_PROMPT_COMMAND);
    t_key_out(&t, &e, PLATFORM_KEYC_UP, &out);
    CHECK(out.nsteps == 0 && e.buffer.len == 0);
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    t_drop(&t);
}

TEST(numeric_and_key_prompts) {
    struct t t;
    t_init(&t);
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_outcome out;
    struct sessions_prompt_editor e = editor("3", SESSIONS_PROMPT_NUMERIC, SESSIONS_PROMPT_COMMAND);
    t_key(&t, &e, '4');
    CHECK_STR_EQ(text(&b, &e), STR("34"));
    t_key_out(&t, &e, 'j', &out);
    CHECK(out.pass_on);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "34", true, SESSIONS_PROMPT_CLOSE_ALWAYS));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    e = editor("", SESSIONS_PROMPT_KEY, SESSIONS_PROMPT_COMMAND);
    t_key_out(&t, &e, 7, &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "key7", true, SESSIONS_PROMPT_CLOSE_ALWAYS));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

TEST(incremental_prompts_answer_each_change) {
    struct t t;
    t_init(&t);
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_outcome out;
    struct sessions_prompt_editor e = editor("last", SESSIONS_PROMPT_INCREMENTAL, SESSIONS_PROMPT_SEARCH);
    CHECK_STR_EQ(text(&b, &e), STR(""));
    t_key_out(&t, &e, 'a', &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "=a", false, SESSIONS_PROMPT_CLOSE_NEVER));
    sessions_prompt_outcome_drop(&out);
    t_key_out(&t, &e, ctrl('r'), &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "-a", false, SESSIONS_PROMPT_CLOSE_NEVER));
    sessions_prompt_outcome_drop(&out);
    t_key_out(&t, &e, ctrl('s'), &out);
    CHECK(out.nsteps >= 1 && is_answer(&out.steps[0], "+a", false, SESSIONS_PROMPT_CLOSE_NEVER));
    sessions_prompt_outcome_drop(&out);
    // On an empty line C-r brings back the starting text.
    t_key(&t, &e, ctrl('u'));
    t_key_out(&t, &e, ctrl('r'), &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], "=last", false, SESSIONS_PROMPT_CLOSE_NEVER));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

TEST(backspace_exit) {
    struct t t;
    t_init(&t);
    struct sessions_prompt_outcome out;
    struct sessions_prompt_editor e = editor("", SESSIONS_PROMPT_BSPACE_EXIT, SESSIONS_PROMPT_COMMAND);
    t_key_out(&t, &e, PLATFORM_KEYC_BSPACE, &out);
    CHECK(out.nsteps == 1 && is_answer(&out.steps[0], nullptr, true, SESSIONS_PROMPT_CLOSE_UNLESS_KEPT));
    sessions_prompt_outcome_drop(&out);
    sessions_prompt_editor_drop(&e);
    t_drop(&t);
}

TEST(vi_keys) {
    struct t t;
    t_init(&t);
    t.vi = true;
    struct buf b;
    buf_init(&b, alloc_heap());
    struct sessions_prompt_editor e = editor("", 0, SESSIONS_PROMPT_COMMAND);
    t_type(&t, &e, "one two");
    t_key(&t, &e, 0x1b);
    CHECK(e.mode == SESSIONS_PROMPT_MODE_COMMAND && e.index == 6);
    t_key(&t, &e, '0');
    CHECK(e.index == 0);
    t_key(&t, &e, 'w');
    CHECK(e.index == 4);
    t_key(&t, &e, 'x');
    CHECK_STR_EQ(text(&b, &e), STR("one wo"));
    t_key(&t, &e, '$');
    CHECK(e.index == 6);
    t_key(&t, &e, 'b');
    CHECK(e.index == 4);
    t_key(&t, &e, 'D');
    CHECK_STR_EQ(text(&b, &e), STR("one "));
    // An unbound key in command mode is dropped.
    t_key(&t, &e, 'z');
    CHECK_STR_EQ(text(&b, &e), STR("one "));
    t_key(&t, &e, 'i');
    CHECK(e.mode == SESSIONS_PROMPT_MODE_ENTRY);
    t_key(&t, &e, 'z');
    CHECK_STR_EQ(text(&b, &e), STR("one z"));
    t_key(&t, &e, 0x1b);
    t_key(&t, &e, 'S');
    CHECK(e.mode == SESSIONS_PROMPT_MODE_ENTRY);
    CHECK_STR_EQ(text(&b, &e), STR(""));
    sessions_prompt_editor_drop(&e);
    buf_drop(&b);
    t_drop(&t);
}

// The paste characters of data, as text in b.
static str pasted(struct buf *b, str data) {
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_prompt_paste_characters(data, &l);
    buf_clear(b);
    sessions_utf8_tocstr(b, l.items, l.len);
    sessions_utf8_list_drop(&l);
    return buf_str(b);
}

TEST(paste_stops_at_bad_bytes) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(pasted(&b, STR("ab\x01" "c")), STR("ab"));
    CHECK_STR_EQ(pasted(&b, STR("ab\xff" "c")), STR("ab"));
    CHECK_STR_EQ(pasted(&b, STR("a\xc3")), STR("a"));
    CHECK_STR_EQ(pasted(&b, STR("a\xc3\xb1" "b")), STR("a\xc3\xb1" "b"));
    buf_drop(&b);
}
