// Formats (format/tests.rs): the regress scripts' cases that need no server (format-strings.sh,
// style-trim.sh's expansions, win32-strftime.sh's texts), and the engine's own behaviour; and that
// every field the language names is a variable here.
#include <test_harness.h>

#include <string.h>

#include "sessions/answer.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/format_draw.h"
#include "sessions/format_time.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/session.h"

static const struct sessions_place G = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};

static uint32_t add_session(struct sessions_core *c, const char *name) {
    str n = str_from(name);
    return sessions_session_create(c, nullptr, &n, STR(""), nullptr, nullptr, nullptr);
}

static void rename_session(struct sessions_core *c, uint32_t id, const char *name) {
    struct sessions_session *s = sessions_core_session(c, id);
    buf_clear(&s->name);
    buf_put(&s->name, str_from(name));
}

static void set_global(struct sessions_core *c, const char *name, const char *value) {
    sessions_options_set_string(c, G, str_from(name), false, str_from(value));
}

// A core with format-strings.sh's setup: a session named Summer and @true, @false, @warm, @cold;
// @inmode stands in for pane_in_mode, which needs a pane in copy mode.
static struct sessions_core *summer(uint32_t *s) {
    struct sessions_core *c = sessions_core_new(alloc_heap());
    // A new session works out its status lines from these (status_update_cache).
    static const char *const status_options[] = {"status", "status-position", "status-tab-bar", "status-session-bar"};
    for (size_t i = 0; i < sizeof status_options / sizeof status_options[0]; i++) {
        sessions_options_default(c, G, sessions_options_table_find(c, str_from(status_options[i])));
    }
    *s = add_session(c, "Summer");
    set_global(c, "@true", "1");
    set_global(c, "@false", "0");
    set_global(c, "@warm", "Summer");
    set_global(c, "@cold", "Winter");
    return c;
}

// fmt expanded for session s with pane_in_mode as a variable the tree holds, into out.
static str expand_in(struct buf *out, const struct sessions_core *c, uint32_t s, bool in_mode, const char *fmt) {
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, c, nullptr, nullptr, SESSIONS_FORMAT_TAG_NONE, 0);
    sessions_format_defaults(&ft, nullptr, &s, nullptr, nullptr);
    sessions_format_add(&ft, STR("pane_in_mode_"), in_mode ? STR("1") : STR("0"));
    // The scripts' pane_in_mode, as that variable.
    struct buf f;
    buf_init(&f, alloc_heap());
    str in = str_from(fmt);
    str word = STR("pane_in_mode");
    size_t i = 0;
    while (i < in.len) {
        if (i + word.len <= in.len && str_eq(str_slice(in, i, word.len), word)) {
            buf_put(&f, STR("pane_in_mode_"));
            i += word.len;
        } else {
            buf_put_byte(&f, in.ptr[i]);
            i++;
        }
    }
    buf_clear(out);
    sessions_format_tree_expand(&ft, buf_str(&f), out);
    buf_drop(&f);
    sessions_format_tree_drop(&ft);
    return buf_str(out);
}

static void check(const char *fmt, const char *exp) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(expand_in(&b, c, s, false, fmt), str_from(exp));
    buf_drop(&b);
    sessions_core_drop(c);
}

static void check_mode(const char *fmt, const char *in_mode, const char *out_of_mode) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(expand_in(&b, c, s, true, fmt), str_from(in_mode));
    CHECK_STR_EQ(expand_in(&b, c, s, false, fmt), str_from(out_of_mode));
    buf_drop(&b);
    sessions_core_drop(c);
}

static void check_session(const char *fmt, const char *for_summer, const char *for_winter) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(expand_in(&b, c, s, false, fmt), str_from(for_summer));
    rename_session(c, s, "Winter");
    CHECK_STR_EQ(expand_in(&b, c, s, false, fmt), str_from(for_winter));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(plain_and_escapes) {
    check("abc xyz", "abc xyz");
    check("##", "#");
    check("#,", ",");
    check("{", "{");
    check("##{", "#{");
    check("#}", "}");
    check("###}", "#}");
    check("#{pane_in_mode}", "0");
}

TEST(conditionals) {
    check("#{?}", "");
    check("#{?abc}", "abc");
    check_mode("#{?pane_in_mode,abc}", "abc", "");
    check_mode("#{?pane_in_mode,abc,xyz}", "abc", "xyz");
    check_mode("#{?pane_in_mode,abc,@true,xyz}", "abc", "xyz");
    check("#{?@false,abc,@false,xyz}", "");
    check("#{?@false,abc,@false,xyz,default}", "default");
    check("#{?#{@warm}}", "Summer");
    check_mode("#{?#{pane_in_mode},#{@warm}}", "Summer", "");
    check_mode("#{?#{pane_in_mode},#{@warm},#{@cold}}", "Summer", "Winter");
}

TEST(escapes_in_conditionals) {
    check_mode("#{?pane_in_mode,##,xyz}", "#", "xyz");
    check_mode("#{?pane_in_mode,#,,xyz}", ",", "xyz");
    check_mode("#{?pane_in_mode,{,xyz}", "{", "xyz");
    check_mode("#{?pane_in_mode,##{,xyz}", "#{", "xyz");
    check_mode("#{?pane_in_mode,#},xyz}", "}", "xyz");
    check_mode("#{?pane_in_mode,###},xyz}", "#}", "xyz");
    check_mode("#{?pane_in_mode,abc,##}", "abc", "#");
    check_mode("#{?pane_in_mode,abc,#,}", "abc", ",");
    check_mode("#{?pane_in_mode,abc,{}", "abc", "{");
    check_mode("#{?pane_in_mode,abc,##{}", "abc", "#{");
    check_mode("#{?pane_in_mode,abc,#}}", "abc", "}");
    check_mode("#{?pane_in_mode,abc,###}}", "abc", "#}");
    check_mode("#{?pane_in_mode,{,#}}", "{", "}");
    check_mode("#{?pane_in_mode,#},{}", "}", "{");
    check_mode("#{?pane_in_mode,##{,###}}", "#{", "#}");
    check_mode("#{?pane_in_mode,###},##{}", "#}", "#{");
    check_mode("#{?pane_in_mode,{abc,xyz},bonus}", "{abc,bonus}", "xyz,bonus}");
    check_mode("#{?pane_in_mode,(abc,xyz),bonus}", "(abc", "");
    check_mode("#{?pane_in_mode,(abc#,xyz),bonus}", "(abc,xyz)", "bonus");
    check_mode("#{?pane_in_mode,[abc,xyz],bonus}", "[abc", "");
    check_mode("#{?pane_in_mode,[abc#,xyz],bonus}", "[abc,xyz]", "bonus");
}

// What the registry's expanding hook was shown, and how many times.
static char expanding_seen[64];
static int expanding_calls;

static void expanding_hook(str format) {
    expanding_calls++;
    size_t n = format.len < sizeof expanding_seen - 1 ? format.len : sizeof expanding_seen - 1;
    if (n != 0) {
        memcpy(expanding_seen, format.ptr, n);
    }
    expanding_seen[n] = '\0';
}

TEST(the_expanding_hook_sees_each_format_once_before_it_expands) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf out;
    buf_init(&out, alloc_heap());
    // None registered: nothing is called.
    CHECK_STR_EQ(expand_in(&out, c, s, false, "#{session_name}"), STR("Summer"));
    c->registry->format_expanding = expanding_hook;
    expanding_calls = 0;
    // The outer format only, not the inner ones it expands on the way.
    CHECK_STR_EQ(expand_in(&out, c, s, false, "#{?#{==:#{session_name},Summer},a,b}"), STR("a"));
    CHECK_EQ(expanding_calls, 1);
    CHECK_STR_EQ(str_from(expanding_seen), STR("#{?#{==:#{session_name},Summer},a,b}"));
    // An empty format is shown too, as the Rust's hook was.
    CHECK_STR_EQ(expand_in(&out, c, s, false, ""), STR(""));
    CHECK_EQ(expanding_calls, 2);
    buf_drop(&out);
    sessions_core_drop(c);
}

TEST(jobs_run_nothing) {
    // A job's first result was empty, so these are what tmux printed too.
    check("#{?pane_in_mode,#(echo #,),xyz}", "xyz");
    check_mode("#{?pane_in_mode,#(echo #,),xyz}", "", "xyz");
    check_mode("#{?pane_in_mode,#(echo ,)xyz}", "", ")xyz");
    check_mode("#{?#{==:#{?pane_in_mode,#{session_name},#(echo Spring)},Summer},abc,xyz}", "abc", "xyz");
}

TEST(styles_in_conditionals) {
    check_mode("#{?pane_in_mode,#[fg=default#,bg=default]abc,xyz}", "#[fg=default,bg=default]abc", "xyz");
    check_mode("#{?pane_in_mode,#[fg=default,bg=default]abc}", "#[fg=default", "bg=default]abc");
}

TEST(comparisons) {
    check_session("#{?#{==:#{session_name},Summer},abc,xyz}", "abc", "xyz");
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    rename_session(c, s, ",");
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{?#{==:#,,#{session_name}},abc,xyz}"), STR("abc"));
    buf_drop(&b);
    sessions_core_drop(c);
    check_mode("#{?pane_in_mode,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}", "ABC", "xyz");
    check_session("#{?pane_in_mode,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}", "xyz", "xyz");
    check_mode("#{?pane_in_mode,abc,#{?#{==:#{session_name},Summer},ABC,XYZ}}", "abc", "ABC");
    check_session("#{?pane_in_mode,abc,#{?#{==:#{session_name},Summer},ABC,XYZ}}", "ABC", "XYZ");
    check("#{<:a,b}", "1");
    check("#{>:a,b}", "0");
    check("#{<=:b,b}", "1");
    check("#{>=:a,b}", "0");
    check("#{!=:a,b}", "1");
    check("#{m:*mm*,Summer}", "1");
    check("#{m:S*,summer}", "0");
    check("#{m/i:S*,summer}", "1");
    check("#{m/r:^Sum+er$,Summer}", "1");
    check("#{N/s:Summer}", "1");
    check("#{N/s:Winter}", "0");
}

TEST(booleans) {
    static const char *const cases[][2] = {
        {"#{!!:0}", "0"},       {"#{!!:}", "0"},        {"#{!!:1}", "1"},       {"#{!!:2}", "1"},
        {"#{!!:non-empty string}", "1"},                {"#{!!:-0}", "1"},      {"#{!!:0.0}", "1"},
        {"#{!:0}", "1"},        {"#{!:1}", "0"},        {"#{&&:0}", "0"},       {"#{&&:1}", "1"},
        {"#{&&:0,0}", "0"},     {"#{&&:0,1}", "0"},     {"#{&&:1,0}", "0"},     {"#{&&:1,1}", "1"},
        {"#{&&:0,0,0}", "0"},   {"#{&&:0,1,1}", "0"},   {"#{&&:1,0,1}", "0"},   {"#{&&:1,1,0}", "0"},
        {"#{&&:1,1,1}", "1"},   {"#{||:0}", "0"},       {"#{||:1}", "1"},       {"#{||:0,0}", "0"},
        {"#{||:0,1}", "1"},     {"#{||:1,0}", "1"},     {"#{||:1,1}", "1"},     {"#{||:0,0,0}", "0"},
        {"#{||:1,0,0}", "1"},   {"#{||:0,1,0}", "1"},   {"#{||:0,0,1}", "1"},   {"#{||:1,1,1}", "1"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        check(cases[i][0], cases[i][1]);
    }
}

TEST(literals) {
    check("#{l:#{}}", "#{}");
    check("#{l:#{pane_in_mode}}", "#{pane_in_mode_}");
    check("#{l:#{?pane_in_mode,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}}",
          "#{?pane_in_mode_,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}");
    check("#{l:##{}", "#{");
    check("#{l:#{#}}}", "#{#}}");
}

TEST(expressions) {
    check("#{e|+:1,2}", "3");
    check("#{e|-:1,5}", "-4");
    check("#{e|*:3,4}", "12");
    check("#{e|/:7,2}", "3");
    check("#{e|/|f:7,2}", "3.50");
    check("#{e|/|f|4:7,2}", "3.5000");
    check("#{e|%:7,3}", "1");
    check("#{e|m:7,3}", "1");
    check("#{e|==:3,3}", "1");
    check("#{e|>:3,4}", "0");
    check("#{e|<=:3,4}", "1");
    check("#{e|+:a,1}", "");
    check("#{e|^:1,1}", "");
    // The default copy-mode position format's test of a time.
    check("#{?#{e|>:0,0}, ,}", "");
}

TEST(modifiers) {
    check("#{a:65}", "A");
    check("#{a:200}", "");
    check("#{n:@warm}", "6");
    check("#{n:#{@warm}}", "6");
    check("#{w:@warm}", "6");
    check("#{=3:@warm}", "Sum");
    check("#{=-3:@warm}", "mer");
    check("#{=/3/...:@warm}", "Sum...");
    check("#{=/-3/...:@warm}", "...mer");
    check("#{=/10/...:@warm}", "Summer");
    check("#{p8:@warm}|", "Summer  |");
    check("#{p-8:@warm}|", "  Summer|");
    check("#{s/mm/MM/:@warm}", "SuMMer");
    check("#{s/M/x/i:@warm}", "Suxxer");
    check("#{s/(S)(u)/\\2\\1/:@warm}", "uSmmer");
    check("#{R:ab,3}", "ababab");
    check("#{R:ab,0}", "");
    check("#{q:@x}", "");
    check("#{E:@warm}", "Summer");
    check("#{T:@warm}", "Summer");
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    set_global(c, "@q", "a b#c;d");
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{q:@q}"), STR("a\\ b\\#c\\;d"));
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{q/e:@q}"), STR("a b##c;d"));
    set_global(c, "@p", "/usr/lib/x.so");
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{b:@p}"), STR("x.so"));
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{d:@p}"), STR("/usr/lib"));
    set_global(c, "@f", "#{@warm}!");
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{@f}"), STR("#{@warm}!"));
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{E:@f}"), STR("Summer!"));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(aliases_and_unknown) {
    check("#S", "Summer");
    check("#{session_name}", "Summer");
    check("#X", "#X");
    check("#{nothing_here}", "");
    // An unclosed #{ ends the expansion there.
    check("ab#{session_name", "ab");
    // Inside #[...] a letter is not an alias.
    check("#[fg=#Sred]#S", "#[fg=#Sred]Summer");
}

TEST(loop_limit) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    set_global(c, "@r", "x#{E:@r}");
    str out = expand_in(&b, c, s, false, "#{E:@r}");
    CHECK(str_starts_with(out, STR("xxxx")));
    CHECK(out.len < 200);
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(session_loop) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    add_session(c, "Winter");
    uint32_t autumn = add_session(c, "Autumn");
    sessions_core_session(c, autumn)->flags |= SESSIONS_SESSION_HIDDEN;
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{S:#S#{?loop_last_flag,,-}}"), STR("Summer-Winter"));
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{S/n:#S }"), STR("Summer Winter "));
    CHECK_STR_EQ(expand_in(&b, c, s, false, "#{S/nr:#S }"), STR("Winter Summer "));
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(style_trim) {
    // style-trim.sh's expansions (what message show prints): V, then each format and what it
    // gives.
    static const char *const cases[][7] = {
        {"#0", "#{V} #{w:V}", "#0 2", "#{=3:V}", "#0", "#{=-3:V}", "#0"},
        {"###[bg=yellow]0", "#{V} #{w:V}", "###[bg=yellow]0 2", "#{=3:V}", "###[bg=yellow]0", "#{=-3:V}",
         "###[bg=yellow]0"},
        {"#0123456", "#{V} #{w:V}", "#0123456 8", "#{=3:V}", "#01", "#{=-3:V}", "456"},
        {"##0123456", "#{V} #{w:V}", "##0123456 8", "#{=3:V}", "##01", "#{=-3:V}", "456"},
        {"###0123456", "#{V} #{w:V}", "###0123456 9", "#{=3:V}", "####0", "#{=-3:V}", "456"},
        {"#[bg=yellow]0123456", "#{V} #{w:V}", "#[bg=yellow]0123456 7", "#{=3:V}", "#[bg=yellow]012", "#{=-3:V}",
         "#[bg=yellow]456"},
        {"##[bg=yellow]0123456", "#{V} #{w:V}", "##[bg=yellow]0123456 19", "#{=3:V}", "##[b", "#{=-3:V}", "456"},
        {"###[bg=yellow]0123456", "#{V} #{w:V}", "###[bg=yellow]0123456 8", "#{=3:V}", "###[bg=yellow]01",
         "#{=-3:V}", "#[bg=yellow]456"},
        {"####[bg=yellow]0123456", "#{V} #{w:V}", "####[bg=yellow]0123456 20", "#{=3:V}", "####[", "#{=-3:V}",
         "456"},
    };
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct buf b;
    buf_init(&b, alloc_heap());
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (size_t k = 1; k < 7; k += 2) {
            struct sessions_format_tree ft;
            sessions_format_tree_init(&ft, c, nullptr, nullptr, SESSIONS_FORMAT_TAG_NONE, 0);
            sessions_format_add(&ft, STR("V"), str_from(cases[i][0]));
            buf_clear(&b);
            sessions_format_tree_expand(&ft, str_from(cases[i][k]), &b);
            CHECK_STR_EQ(buf_str(&b), str_from(cases[i][k + 1]));
            sessions_format_tree_drop(&ft);
        }
    }
    buf_drop(&b);
    sessions_core_drop(c);
}

TEST(widths_and_breaks) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_EQ(sessions_format_width(STR("abc")), 3u);
    CHECK_EQ(sessions_format_width(STR("a\xe4\xb8\xad" "b")), 4u);
    CHECK_EQ(sessions_format_width(STR("#[fg=red]ab")), 2u);
    sessions_format_trim_left(STR("a\xe4\xb8\xad" "b"), 2, &b);
    CHECK_STR_EQ(buf_str(&b), STR("a"));
    buf_clear(&b);
    sessions_format_trim_left(STR("a\xe4\xb8\xad" "b"), 3, &b);
    CHECK_STR_EQ(buf_str(&b), STR("a\xe4\xb8\xad"));
    buf_clear(&b);
    sessions_format_trim_right(STR("a\xe4\xb8\xad" "b"), 2, &b);
    CHECK_STR_EQ(buf_str(&b), STR("b"));
    CHECK_EQ(sessions_format_break(STR("hello world again"), 12, 0), 11u);
    CHECK_EQ(sessions_format_break(STR("hello world"), 4, 0), 0u);
    buf_clear(&b);
    sessions_format_pad(STR("ab"), 4, false, &b);
    CHECK_STR_EQ(buf_str(&b), STR("ab  "));
    buf_clear(&b);
    sessions_format_pad(STR("ab"), 4, true, &b);
    CHECK_STR_EQ(buf_str(&b), STR("  ab"));
    buf_drop(&b);
}

TEST(every_alias_names_a_field) {
    struct buf b;
    buf_init(&b, alloc_heap());
    for (uint32_t i = 0; i < 52; i++) {
        char letter;
        buf_clear(&b);
        CHECK(sessions_format_alias_text(i, &letter, &b));
        if (letter != 0) {
            str text = buf_str(&b);
            CHECK(str_starts_with(text, STR("#{")));
            str name = str_slice(text, 2, text.len - 3);
            size_t at;
            CHECK(sessions_format_field_find(name, &at));
        }
    }
    buf_clear(&b);
    char letter;
    CHECK(!sessions_format_alias_text(52, &letter, &b));
    buf_drop(&b);
}

TEST(the_field_table_is_sorted) {
    for (size_t i = 1; i < sessions_format_field_count(); i++) {
        CHECK(str_compare(str_from(sessions_format_field_name(i - 1)), str_from(sessions_format_field_name(i))) < 0);
    }
    CHECK_EQ(sessions_format_field_count(), (size_t)192);
}

TEST(every_language_field_is_a_variable) {
    for (int32_t n = 1; sessions_answer_field_name((enum lang_field)n) != nullptr; n++) {
        size_t at;
        CHECK(sessions_format_field_find(str_from(sessions_answer_field_name((enum lang_field)n)), &at));
    }
}

TEST(session_fields) {
    uint32_t s0;
    struct sessions_core *c = summer(&s0);
    uint32_t s = add_session(c, "Five");
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, c, nullptr, nullptr, SESSIONS_FORMAT_TAG_NONE, 0);
    sessions_format_defaults(&ft, nullptr, &s, nullptr, nullptr);
    struct buf b;
    buf_init(&b, alloc_heap());
    struct buf want;
    buf_init(&want, alloc_heap());
    sessions_format_tree_expand(&ft, STR("#{session_id} #{session_tabs} #{session_format} #{tab_format}"), &b);
    buf_format(&want, "$%u 0 1 0", s);
    CHECK_STR_EQ(buf_str(&b), buf_str(&want));
    buf_clear(&b);
    sessions_format_tree_expand(&ft, STR("#{session_alerts}|#{session_stack}|#{session_grouped}"), &b);
    CHECK_STR_EQ(buf_str(&b), STR("||0"));
    buf_clear(&b);
    buf_clear(&want);
    sessions_format_tree_expand(&ft, STR("#{server_sessions} #{next_session_id}"), &b);
    buf_format(&want, "2 $%u", s + 1);
    CHECK_STR_EQ(buf_str(&b), buf_str(&want));

    struct sessions_format_value v = {0};
    buf_init(&v.text, alloc_heap());
    CHECK(sessions_format_field(&ft, STR("session_hidden"), alloc_heap(), &v));
    CHECK_EQ(v.kind, SESSIONS_FORMAT_FLAG);
    CHECK(v.has);
    CHECK(!v.flag);
    CHECK(sessions_format_field(&ft, STR("pane_id"), alloc_heap(), &v));
    CHECK_EQ(v.kind, SESSIONS_FORMAT_PANE);
    CHECK(!v.has);
    CHECK(!sessions_format_field(&ft, STR("no_such_field"), alloc_heap(), &v));
    buf_drop(&v.text);
    buf_drop(&want);
    buf_drop(&b);
    sessions_format_tree_drop(&ft);
    sessions_core_drop(c);
}

static str strftime_of(struct buf *b, const char *fmt, const struct sessions_tm *tm) {
    buf_clear(b);
    sessions_strftime(str_from(fmt), tm, b);
    return buf_str(b);
}

#ifdef _WIN32
static void found_report(void *arg, str text) {
    if (str_ends_with(text, STR("left as text: sale 50%Q off"))) {
        *(bool *)arg = true;
    }
}
#endif

TEST(strftime_texts) {
    struct buf b;
    buf_init(&b, alloc_heap());
    // 2026-12-06 03:14:18 UTC, a Sunday.
    struct sessions_tm tm = sessions_tm_broken_down(1796526858, 0, false, STR("UTC"));
    CHECK_EQ(tm.year + 1900, 2026);
    CHECK_EQ(tm.mon + 1, 12);
    CHECK_EQ(tm.mday, 6);
    CHECK_EQ(tm.wday, 0);
    CHECK_STR_EQ(strftime_of(&b, "ok %H:%M", &tm), STR("ok 03:14"));
    CHECK_STR_EQ(strftime_of(&b, "%Y-%m-%d %j %a %b %e", &tm), STR("2026-12-06 340 Sun Dec  6"));
    CHECK_STR_EQ(strftime_of(&b, "100%%", &tm), STR("100%"));
    CHECK_STR_EQ(strftime_of(&b, "sale 50%Q off", &tm), STR("sale 50%Q off"));
    CHECK_STR_EQ(strftime_of(&b, "popup -w 90% -h 80%", &tm), STR("popup -w 90% -h 80%"));
    buf_clear(&b);
    sessions_ctime(&tm, &b);
    CHECK_STR_EQ(buf_str(&b), STR("Sun Dec  6 03:14:18 2026"));
    struct sessions_tm pst = sessions_tm_broken_down(0, INT64_C(-8) * 3600, false, STR("PST"));
    CHECK_STR_EQ(strftime_of(&b, "%z %Z", &pst), STR("-0800 PST"));
#ifdef _WIN32
    CHECK_STR_EQ(strftime_of(&b, "pad %-H trailing %", &tm), STR("pad %-H trailing %"));
    CHECK_STR_EQ(strftime_of(&b, "%#d %Ey %OH", &tm), STR("6 26 03"));
    bool found = false;
    sessions_format_take_reports(found_report, &found);
    CHECK(found);
#else
    CHECK_STR_EQ(strftime_of(&b, "pad %-H trailing %", &tm), STR("pad 3 trailing %"));
    CHECK_STR_EQ(strftime_of(&b, "%#d %Ey %OH", &tm), STR("06 26 03"));
#endif
    buf_drop(&b);
}

static str pretty_of(struct buf *b, int64_t ago) {
    struct sessions_tm now = sessions_tm_broken_down(1796526858, 0, false, STR("UTC"));
    struct sessions_tm then = sessions_tm_broken_down(1796526858 - ago, 0, false, STR("UTC"));
    buf_clear(b);
    sessions_pretty_time_at(&then, &now, ago, false, b);
    return buf_str(b);
}

TEST(pretty_times) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(pretty_of(&b, 3600), STR("02:14"));
    CHECK_STR_EQ(pretty_of(&b, INT64_C(7) * 86400), STR("Sun29"));
    CHECK_STR_EQ(pretty_of(&b, INT64_C(100) * 86400), STR("28Aug"));
    CHECK_STR_EQ(pretty_of(&b, INT64_C(800) * 86400), STR("Sep24"));
    buf_drop(&b);
}

TEST(skip_finds_the_end) {
    size_t at;
    CHECK(sessions_format_skip(STR("a,b"), STR(","), &at));
    CHECK_EQ(at, (size_t)1);
    CHECK(sessions_format_skip(STR("#{a,b},c"), STR(","), &at));
    CHECK_EQ(at, (size_t)6);
    CHECK(sessions_format_skip(STR("#,a,b"), STR(","), &at));
    CHECK_EQ(at, (size_t)3);
    CHECK(!sessions_format_skip(STR("abc"), STR(","), &at));
}

TEST(a_callers_own_variables) {
    uint32_t s;
    struct sessions_core *c = summer(&s);
    struct sessions_format_context ctx = {.has_session = true, .session = s};
    struct sessions_format_extra extra[] = {{.key = STR("command_list_name"), .value = STR("pane split")}};
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_format_expand_with(c, &ctx, extra, 1, STR("#S: #{command_list_name}"), &b);
    CHECK_STR_EQ(buf_str(&b), STR("Summer: pane split"));
    buf_clear(&b);
    sessions_format_expand(c, &ctx, STR("#S"), &b);
    CHECK_STR_EQ(buf_str(&b), STR("Summer"));
    buf_drop(&b);
    sessions_core_drop(c);
}
