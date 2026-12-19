// A function typed in ix's own shell (calls.h's sessions_call_function; ix.md 4.2; kb ix-names-concepts-not-words):
// the shell names the function by its first words and hands it the rest, and the core calls it, on its own thread, as
// a person's command: no line is parsed, nothing is queued, and nothing is looked up by name as it runs. What it
// printed is the answer, given to the shell to show in its pane; a function that waits for something (`channel
// wait`) waits on the core's queue, and is answered when it goes on, or "gone" as the core ends first.
#include "sessions/calls.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/key_bindings.h"
#include "sessions/registry.h"

#include "platform.h"

// What the asker is told: from the C runtime's heap, as the call may outlive the asker.
struct function_told {
    bool gone;
    bool failed;
    struct buf text;
};

struct function_call {
    const struct sessions_call_function *how;
    struct platform_queue *told;
    bool refused;
    struct error why;
};

enum status sessions_function_find(const str *words, size_t count, size_t *function, struct error *err) {
    const struct lang_command *c = nullptr;
    size_t used = 0;
    char flag = 0;
    if (lang_words_find(words, count, &c, &used, &flag, err) != status_ok) {
        return status_failed;
    }
    if (!sessions_function_named(str_from(c->name), function)) {
        fault("sessions: the language's command %s is not in its own table", c->name);
    }
    return status_ok;
}

// On the core's thread, once the function has done (or never will): the answer as text, sent once.
static void function_answered(struct allocator *a, void *ctx, struct lang_answer *answer) {
    struct platform_queue *q = ctx;
    struct function_told told = {.gone = answer == nullptr};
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

static void function_work(struct sessions_core *core, void *data) {
    struct function_call *c = data;
    const struct sessions_call_function *how = c->how;
    // Its arguments, read by the language from the words after its name: the typed request they are.
    struct lang_request *args = lang_new(core->a, &lang_request_desc);
    if (lang_words_parse(core->a, how->words, how->count, args, &c->why) != status_ok) {
        lang_free(core->a, &lang_request_desc, args);
        c->refused = true;
        return;
    }
    struct sessions_action action;
    if (sessions_action_command(core->a, args, &action, &c->why) != status_ok) {
        c->refused = true;
        return;
    }
    if (action.kind != SESSIONS_ACTION_FUNCTION || action.function != how->function) {
        sessions_action_drop(core->a, &action);
        error_set(&c->why, "%s: these words are no call of it", lang_commands[how->function].name);
        c->refused = true;
        return;
    }
    struct sessions_key_press press = {0};
    if (how->has_caller) {
        sessions_find_from_pane(core, how->caller, &press.current);
    }
    // The answer's own reference to the queue, let go once told.
    struct sessions_function_how call = {.press = &press,
                                         .command = true,
                                         .answered = function_answered,
                                         .answered_ctx = platform_queue_ref(c->told)};
    (void)sessions_function_run(core, &action, &call);
    sessions_action_drop(core->a, &action);
}

enum status sessions_call_function(struct sessions_door_line *line, const struct sessions_call_function *how,
                                   struct buf *out, struct sessions_call_error *err) {
    struct function_call c = {.how = how, .told = platform_queue_new(alloc_heap_runtime(), sizeof(struct function_told))};
    enum status st = status_failed;
    struct function_told told = {0};
    bool got = false;
    if (how->function >= lang_command_count) {
        err->kind = sessions_call_failed;
        error_set(&err->error, "no such function");
    } else if (line == nullptr || !sessions_door_line_run(line, function_work, &c)) {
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
            error_set(&err->error, "ix's core ended before the function was done");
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
