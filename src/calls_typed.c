// A line typed in ix's own shell (calls.h's sessions_call_typed; ix.md 4.2): the shell hands the words of an ix
// command to the one typed way in, as text typed from outside comes in (cli.c): parse.c reads them to requests, and
// the queue runs them as typed commands, from the pane the shell is in. What they print is the answer, given to the
// shell to show in its pane; nothing goes to a client. The core's side only queues them and returns: the asker waits
// on a queue of its own, which the commands' answer is sent to, or "gone" as the core ends first.
#include "sessions/calls.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/parse.h"

#include "platform.h"

// What the asker is told: from the C runtime's heap, as the queue may outlive the asker.
struct typed_told {
    bool gone;
    bool failed;
    struct buf text;
};

struct typed_call {
    const str *words;
    size_t count;
    bool has_caller;
    uint32_t caller;
    struct platform_queue *told;
    bool refused;
    struct error why;
};

// On the core's thread, as the commands have run (or never will): the answer as text, sent once.
static void typed_answered(struct allocator *a, void *ctx, struct lang_answer *answer) {
    struct platform_queue *q = ctx;
    struct typed_told told = {.gone = answer == nullptr};
    buf_init(&told.text, alloc_heap_runtime());
    if (answer != nullptr && answer->answer_case == lang_answer_is_error) {
        told.failed = true;
        buf_put(&told.text, lang_answer_get_error(answer)->message);
    } else if (answer != nullptr && answer->answer_case == lang_answer_is_output) {
        const struct lang_strs *lines = &lang_answer_get_output(answer)->lines;
        for (size_t i = 0; i < lines->len; i++) {
            buf_put(&told.text, lines->items[i]);
            buf_put_byte(&told.text, '\n');
        }
    }
    if (answer != nullptr) {
        lang_free(a, &lang_answer_desc, answer);
    }
    if (!platform_queue_send(q, &told)) {
        buf_drop(&told.text);
    }
    platform_queue_unref(q);
}

static void typed_work(struct sessions_core *core, void *data) {
    struct typed_call *c = data;
    struct sessions_parsed_requests parsed = {0};
    if (sessions_parse_words_to_requests(core->a, c->words, c->count, &parsed, &c->why) != status_ok) {
        c->refused = true;
        return;
    }
    // A line of only `;` runs nothing, and is answered so.
    if (parsed.len == 0) {
        struct typed_told told = {0};
        buf_init(&told.text, alloc_heap_runtime());
        if (!platform_queue_send(c->told, &told)) {
            buf_drop(&told.text);
        }
        sessions_parsed_requests_drop(core->a, &parsed);
        return;
    }
    struct sessions_item **items = ALLOC(core->a, struct sessions_item *, parsed.len + 1);
    for (size_t i = 0; i < parsed.len; i++) {
        items[i] = sessions_item_command(core, parsed.items[i].request);
        parsed.items[i].request = nullptr;
    }
    // The answer's own reference to the queue, let go once told.
    struct sessions_origin origin = {.has_answer = true,
                                     .printed = true,
                                     .answered = typed_answered,
                                     .answered_ctx = platform_queue_ref(c->told)};
    if (c->has_caller) {
        sessions_find_from_pane(core, c->caller, &origin.current);
    }
    sessions_queue_append_with(core, nullptr, nullptr, &origin, items, parsed.len);
    ALLOC_DROP(core->a, items, parsed.len + 1);
    sessions_parsed_requests_drop(core->a, &parsed);
}

enum status sessions_call_typed(struct sessions_door_line *line, const str *words, size_t count, bool has_caller,
                                uint32_t caller, struct buf *out, struct sessions_call_error *err) {
    struct typed_call c = {.words = words,
                           .count = count,
                           .has_caller = has_caller,
                           .caller = caller,
                           .told = platform_queue_new(alloc_heap_runtime(), sizeof(struct typed_told))};
    enum status st = status_failed;
    struct typed_told told = {0};
    bool got = false;
    if (line == nullptr || !sessions_door_line_run(line, typed_work, &c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
    } else if (c.refused) {
        err->kind = sessions_call_failed;
        err->error = c.why;
    } else {
        got = platform_queue_recv(c.told, &told);
        if (!got || told.gone) {
            err->kind = sessions_call_no_core;
            error_set(&err->error, "ix's core ended before the command ran");
        } else if (told.failed) {
            err->kind = sessions_call_failed;
            error_set(&err->error, "%.*s", (int)told.text.len, (const char *)told.text.ptr);
        } else {
            buf_put(out, buf_str(&told.text));
            st = status_ok;
        }
    }
    if (got) {
        buf_drop(&told.text);
    }
    platform_queue_unref(c.told);
    return st;
}
