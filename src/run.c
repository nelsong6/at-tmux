// Runs (cmd-queue.c cut to what waits): a function is called now, with its typed arguments and its run's sink; the
// calls after it go on in order, and one that waits (a channel, a menu's pick, a restore) holds the rest in its run,
// the one small record the core's loop keeps for it, until it is woken. Hooks, and where what a function prints or
// fails with goes.
//
// From tmux's cmd-queue.c:
// Copyright (c) 2013 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/command.h"

#include <inttypes.h>
#include <string.h>

#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/notify.h"
#include "sessions/options.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"

// A step of a run: an action (a function or a call: a sequence's members are steps in their place), or one of the
// core's own (fn).
struct run_step {
    struct sessions_action action;
    sessions_run_fn *fn;
    void *data;
    sessions_run_data_drop *drop;
};

enum run_state {
    RUN_READY,
    RUN_RUNNING,
    RUN_WAITING,
};

// A run: its sink (what its calls answer through), where it came from, its steps and the next to call.
struct run {
    struct sessions_core *core;
    struct sessions_sink sink;
    struct sessions_origin origin;
    struct run_step *steps;
    size_t len;
    size_t cap;
    size_t at;
    enum run_state state;
    // The function its step calls now, while it runs (its noun and verb for the log).
    const struct sessions_command_entry *entry;
};

struct sessions_runs {
    struct allocator *a;
    // Every run not done, in the order they came: running, waiting, or ready for the loop's next pass.
    struct run **items;
    size_t len;
    size_t cap;
    uint64_t next_id;
    // The run whose step runs now (the innermost, when a call runs another).
    struct run *running;
    bool has_outlet;
    struct sessions_run_outlet outlet;
};

// --- Hook facts and origins -----------------------------------------------------------------------

struct sessions_hook_facts *sessions_hook_facts_new(struct allocator *a, str hook) {
    struct sessions_hook_facts *f = ALLOC_ZEROED(a, struct sessions_hook_facts, 1);
    buf_init(&f->hook, a);
    buf_init(&f->tab_name, a);
    buf_init(&f->session_name, a);
    buf_init(&f->client, a);
    buf_put(&f->hook, hook);
    return f;
}

struct sessions_hook_facts *sessions_hook_facts_clone(struct allocator *a, const struct sessions_hook_facts *from) {
    if (from == nullptr) {
        return nullptr;
    }
    struct sessions_hook_facts *f = sessions_hook_facts_new(a, buf_str(&from->hook));
    f->has_pane = from->has_pane;
    f->pane = from->pane;
    f->has_tab = from->has_tab;
    f->tab = from->tab;
    f->has_tab_name = from->has_tab_name;
    buf_put(&f->tab_name, buf_str(&from->tab_name));
    f->has_session = from->has_session;
    f->session = from->session;
    f->has_session_name = from->has_session_name;
    buf_put(&f->session_name, buf_str(&from->session_name));
    f->has_client = from->has_client;
    buf_put(&f->client, buf_str(&from->client));
    return f;
}

void sessions_hook_facts_free(struct allocator *a, struct sessions_hook_facts *f) {
    if (f == nullptr) {
        return;
    }
    buf_drop(&f->hook);
    buf_drop(&f->tab_name);
    buf_drop(&f->session_name);
    buf_drop(&f->client);
    ALLOC_DROP(a, f, 1);
}

void sessions_origin_drop(struct allocator *a, struct sessions_origin *origin) {
    if (origin->has_teller && origin->teller.done != nullptr) {
        origin->teller.done(origin->teller.ctx, true);
    }
    sessions_hook_facts_free(a, origin->hook);
    if (origin->has_file) {
        buf_drop(&origin->file);
    }
    *origin = (struct sessions_origin){0};
}

// --- Saying what a call said ------------------------------------------------------------------------

static void run_put(void *to, enum sessions_out_kind kind, str text);

// The run a sink is, or nullptr for a sink of none (a test's).
static struct run *run_of(const struct sessions_sink *sink) {
    return sink != nullptr && sink->put == run_put ? sink->to : nullptr;
}

static void runs_message(struct sessions_core *core, str line) {
    struct sessions_runs *runs = core->runs;
    if (runs->has_outlet && runs->outlet.message != nullptr) {
        runs->outlet.message(core, line);
    }
}

// The log's "command failed" line.
static void run_log_failed(struct sessions_core *core, const struct run *run, str msg) {
    struct sessions_runs *runs = core->runs;
    if (!runs->has_outlet || runs->outlet.failed == nullptr) {
        return;
    }
    struct buf command;
    buf_init(&command, core->a);
    if (run->entry != nullptr) {
        buf_format(&command, "%s %s", run->entry->noun, run->entry->verb);
    }
    str cmd = buf_str(&command);
    runs->outlet.failed(core, run->entry != nullptr ? &cmd : nullptr, msg);
    buf_drop(&command);
}

void sessions_run_say_error(struct sessions_core *core, uint32_t client, str msg) {
    struct sessions_runs *runs = core->runs;
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    struct buf line;
    buf_init(&line, core->a);
    uint32_t s;
    if (!sessions_client_session(c, &s)) {
        buf_put(&line, sessions_client_sort_key(c).name);
        buf_format(&line, " message: %.*s", (int)msg.len, msg.ptr);
        runs_message(core, buf_str(&line));
        if (runs->has_outlet && runs->outlet.error != nullptr) {
            runs->outlet.error(core, client, msg);
        }
    } else {
        buf_put(&line, msg);
        if (line.len != 0 && line.ptr[0] >= 'a' && line.ptr[0] <= 'z') {
            line.ptr[0] = (char)(line.ptr[0] - 'a' + 'A');
        }
        if (runs->has_outlet && runs->outlet.status != nullptr) {
            runs->outlet.status(core, client, buf_str(&line));
        }
    }
    buf_drop(&line);
}

// A person's command's error with no one to answer: the config's errors with no client, else said to the client.
static void run_error_to(struct sessions_core *core, const struct run *run, str msg) {
    if (run->origin.has_client && sessions_core_client(core, run->origin.client) != nullptr) {
        sessions_run_say_error(core, run->origin.client, msg);
        return;
    }
    struct sessions_runs *runs = core->runs;
    struct buf line;
    buf_init(&line, core->a);
    buf_format(&line, "command error: %.*s", (int)msg.len, msg.ptr);
    runs_message(core, buf_str(&line));
    buf_clear(&line);
    str file = run->origin.has_file ? buf_str(&run->origin.file) : (str){0};
    uint32_t n = run->origin.has_file ? run->origin.line : 0;
    buf_format(&line, "%.*s:%" PRIu32 ": %.*s", (int)file.len, file.ptr, n, (int)msg.len, msg.ptr);
    if (runs->has_outlet && runs->outlet.config_cause != nullptr) {
        runs->outlet.config_cause(core, buf_str(&line));
    }
    buf_drop(&line);
}

// What a run's call says, said as it says it: to its teller; a person's command's to its client and the message log; a
// key's, a hook's or a menu's failure as a key's is, what it prints having no reader.
static void run_put(void *to, enum sessions_out_kind kind, str text) {
    struct run *run = to;
    struct sessions_core *c = run->core;
    if (run->origin.has_teller) {
        if (kind == SESSIONS_OUT_PRINT) {
            run->origin.teller.print(run->origin.teller.ctx, text);
        } else {
            run->origin.teller.fail(run->origin.teller.ctx, text);
            run_log_failed(c, run, text);
        }
        return;
    }
    if (run->origin.command) {
        struct sessions_runs *runs = c->runs;
        if (kind == SESSIONS_OUT_PRINT) {
            if (runs->has_outlet && runs->outlet.print != nullptr && run->origin.has_client) {
                runs->outlet.print(c, run->origin.client, text);
            }
        } else {
            run_log_failed(c, run, text);
            run_error_to(c, run, text);
        }
        return;
    }
    if (kind == SESSIONS_OUT_ERROR) {
        struct sessions_key_press press = {.has_client = run->origin.has_client,
                                           .client = run->origin.client,
                                           .has_event = run->sink.has_event,
                                           .event = run->sink.event,
                                           .current = run->sink.current};
        sessions_key_failed(c, &press, text);
    }
}

// --- Runs ----------------------------------------------------------------------------------------------

struct sessions_runs *sessions_runs_new(struct allocator *a) {
    struct sessions_runs *runs = ALLOC_ZEROED(a, struct sessions_runs, 1);
    runs->a = a;
    return runs;
}

void sessions_runs_set_outlet(struct sessions_core *core, const struct sessions_run_outlet *outlet) {
    core->runs->has_outlet = true;
    core->runs->outlet = *outlet;
}

static void step_drop(struct allocator *a, struct run_step *step) {
    sessions_action_drop(a, &step->action);
    if (step->drop != nullptr) {
        step->drop(a, step->data);
    }
    *step = (struct run_step){.action = sessions_action_sequence()};
}

static struct run_step *run_insert_step(struct allocator *a, struct run *run, size_t at) {
    if (run->len == run->cap) {
        size_t cap = run->cap == 0 ? 4 : run->cap * 2;
        run->steps = SESSIONS_ARRAY_GROW(a, run->steps, run->cap, cap);
        run->cap = cap;
    }
    memmove(&run->steps[at + 1], &run->steps[at], (run->len - at) * sizeof run->steps[0]);
    run->len++;
    run->steps[at] = (struct run_step){.action = sessions_action_sequence()};
    return &run->steps[at];
}

// An action (taken) as the run's steps from *at on: one, or a sequence's each in order.
static void run_add_action(struct allocator *a, struct run *run, size_t *at, struct sessions_action *action) {
    if (action->kind == SESSIONS_ACTION_SEQUENCE) {
        for (size_t i = 0; i < action->sequence.len; i++) {
            run_add_action(a, run, at, &action->sequence.items[i]);
        }
        sessions_action_drop(a, action);
        return;
    }
    run_insert_step(a, run, (*at)++)->action = *action;
    *action = sessions_action_sequence();
}

static void run_add_actions(struct allocator *a, struct run *run, size_t at, struct sessions_actions *actions) {
    for (size_t i = 0; i < actions->len; i++) {
        run_add_action(a, run, &at, &actions->items[i]);
    }
    sessions_actions_drop(a, actions);
}

// A run of origin (taken), on the core's list, ready.
static struct run *run_new(struct sessions_core *core, struct sessions_origin *origin) {
    struct sessions_runs *runs = core->runs;
    struct run *run = ALLOC_ZEROED(core->a, struct run, 1);
    run->core = core;
    run->origin = *origin;
    *origin = (struct sessions_origin){0};
    run->sink = (struct sessions_sink){.a = core->a,
                                       .has_client = run->origin.has_client,
                                       .client = run->origin.client,
                                       .has_event = run->origin.has_event,
                                       .event = run->origin.event,
                                       .current = run->origin.current,
                                       .repeat = (run->origin.flags & SESSIONS_RUN_REPEAT) != 0,
                                       .typed = run->origin.has_teller,
                                       .run = ++runs->next_id,
                                       .put = run_put,
                                       .to = run};
    if (runs->len == runs->cap) {
        size_t cap = runs->cap == 0 ? 8 : runs->cap * 2;
        runs->items = SESSIONS_ARRAY_GROW(runs->a, runs->items, runs->cap, cap);
        runs->cap = cap;
    }
    runs->items[runs->len++] = run;
    return run;
}

// A run goes from the list, freed; its teller (if it has one) told it is done, or gone.
static void run_free(struct sessions_core *core, struct run *run) {
    struct sessions_runs *runs = core->runs;
    for (size_t i = 0; i < runs->len; i++) {
        if (runs->items[i] == run) {
            memmove(&runs->items[i], &runs->items[i + 1], (runs->len - i - 1) * sizeof runs->items[0]);
            runs->len--;
            break;
        }
    }
    for (size_t i = run->at; i < run->len; i++) {
        step_drop(core->a, &run->steps[i]);
    }
    if (run->cap != 0) {
        ALLOC_DROP(core->a, run->steps, run->cap);
    }
    sessions_origin_drop(core->a, &run->origin);
    ALLOC_DROP(core->a, run, 1);
}

void sessions_runs_free(struct sessions_core *core, struct sessions_runs *runs) {
    // The core is going: what waits goes with it, its tellers told so.
    while (runs->len != 0) {
        run_free(core, runs->items[runs->len - 1]);
    }
    if (runs->cap != 0) {
        ALLOC_DROP(runs->a, runs->items, runs->cap);
    }
    ALLOC_DROP(runs->a, runs, 1);
}

static struct run *runs_find(const struct sessions_core *core, uint64_t id) {
    const struct sessions_runs *runs = core->runs;
    for (size_t i = 0; i < runs->len; i++) {
        if (runs->items[i]->sink.run == id) {
            return runs->items[i];
        }
    }
    return nullptr;
}

struct sessions_sink *sessions_run_sink(struct sessions_core *core, uint64_t id) {
    struct run *run = runs_find(core, id);
    return run == nullptr ? nullptr : &run->sink;
}

void sessions_run_continue(struct sessions_core *core, uint64_t id) {
    struct run *run = runs_find(core, id);
    if (run != nullptr && run->state == RUN_WAITING) {
        run->state = RUN_READY;
    }
}

bool sessions_runs_waiting(const struct sessions_core *core) {
    return core->runs->len != 0;
}

bool sessions_runs_without_hooks(const struct sessions_core *core) {
    const struct run *r = core->runs->running;
    return r != nullptr && (r->origin.flags & SESSIONS_RUN_NO_HOOKS) != 0;
}

void sessions_sink_origin(const struct sessions_sink *sink, struct sessions_origin *out) {
    const struct run *run = run_of(sink);
    *out = (struct sessions_origin){
        .has_client = run != nullptr ? run->origin.has_client : sink->has_client,
        .client = run != nullptr ? run->origin.client : sink->client,
        .current = sink->current,
        .has_event = sink->has_event,
        .event = sink->event,
    };
    if (run == nullptr) {
        return;
    }
    out->flags = run->origin.flags;
    out->hook = sessions_hook_facts_clone(sink->a, run->origin.hook);
    out->command = run->origin.command;
    out->has_file = run->origin.has_file;
    out->line = run->origin.line;
    if (run->origin.has_file) {
        buf_init(&out->file, sink->a);
        buf_put(&out->file, buf_str(&run->origin.file));
    }
}

// --- A function's call ----------------------------------------------------------------------------------

// A client's name, into out.
static void run_client_name(const struct sessions_client *c, struct buf *out) {
    buf_put(out, sessions_client_sort_key(c).name);
}

// The message log's line for a person's command (cmdq_add_message).
static void run_add_message(struct sessions_core *core, const struct run *run, const struct lang_request *request) {
    struct buf text;
    buf_init(&text, core->a);
    sessions_parse_request_line(core->a, request, &text);
    struct buf line;
    buf_init(&line, core->a);
    const struct sessions_client *c =
        run->origin.has_client ? sessions_core_client(core, run->origin.client) : nullptr;
    if (c != nullptr) {
        uint32_t s;
        run_client_name(c, &line);
        if (run->sink.has_event && sessions_client_session(c, &s) && run->sink.event.key != PLATFORM_KEYC_NONE) {
            buf_put(&line, STR(" key "));
            sessions_key_name(&line, run->sink.event.key);
            buf_put(&line, STR(": "));
        } else {
            buf_put(&line, STR(" command: "));
        }
    } else {
        buf_put(&line, STR("command: "));
    }
    buf_put(&line, buf_str(&text));
    runs_message(core, buf_str(&line));
    buf_drop(&line);
    buf_drop(&text);
}

struct lang_program *sessions_request_program(const struct lang_request *r) {
    if (r == nullptr) {
        return nullptr;
    }
    if (lang_request_get_tab_new(r) != nullptr) {
        return lang_request_get_tab_new(r)->program;
    }
    if (lang_request_get_pane_split(r) != nullptr) {
        return lang_request_get_pane_split(r)->program;
    }
    if (lang_request_get_session_new(r) != nullptr) {
        return lang_request_get_session_new(r)->program;
    }
    if (lang_request_get_pane_respawn(r) != nullptr) {
        return lang_request_get_pane_respawn(r)->program;
    }
    if (lang_request_get_outside_open(r) != nullptr) {
        return lang_request_get_outside_open(r)->program;
    }
    if (lang_request_get_popup_open(r) != nullptr) {
        return lang_request_get_popup_open(r)->program;
    }
    if (lang_request_get_tab_respawn(r) != nullptr) {
        return lang_request_get_tab_respawn(r)->program;
    }
    return nullptr;
}

// What a hook's event is about (cmd_event_formats): the pane it names while it exists, else the
// current target when the event named nothing, else its tab and session.
static struct sessions_found run_event_context(const struct sessions_core *core,
                                               const struct sessions_hook_facts *facts,
                                               const struct sessions_found *current) {
    struct sessions_found found = {0};
    bool hooked = facts->has_pane || facts->has_tab || facts->has_session;
    bool session = facts->has_session && sessions_core_session(core, facts->session) != nullptr;
    if (facts->has_pane && sessions_core_pane(core, facts->pane) != nullptr) {
        sessions_find_from_pane(core, facts->pane, &found);
    } else if (!hooked && sessions_find_valid(core, current)) {
        found = *current;
    } else if (facts->has_tab && sessions_core_tab(core, facts->tab) != nullptr) {
        if (session) {
            sessions_find_from_session_tab(core, facts->session, facts->tab, &found);
        } else {
            sessions_find_from_tab(core, facts->tab, &found);
        }
    } else if (session) {
        sessions_find_from_session(core, facts->session, &found);
    }
    return found;
}

// A field's value for a hook's action: the subject's ids and names as the event captured them,
// else the field as the subject has it now (cmd_event_value); into out.
static void run_event_value(struct sessions_core *core, const struct sessions_found *ctx, const uint32_t *client,
                            const struct sessions_hook_facts *facts, str field, struct buf *out) {
    if (str_eq(field, STR("pane_id"))) {
        if (facts->has_pane) {
            buf_format(out, "%%%" PRIu32, facts->pane);
            return;
        }
    } else if (str_eq(field, STR("window_id")) || str_eq(field, STR("tab_id"))) {
        if (facts->has_tab) {
            buf_format(out, "@%" PRIu32, facts->tab);
            return;
        }
    } else if (str_eq(field, STR("window_name")) || str_eq(field, STR("tab_name"))) {
        if (facts->has_tab_name) {
            buf_put(out, buf_str(&facts->tab_name));
            return;
        }
    } else if (str_eq(field, STR("session_id"))) {
        if (facts->has_session) {
            buf_format(out, "$%" PRIu32, facts->session);
            return;
        }
    } else if (str_eq(field, STR("session_name"))) {
        if (facts->has_session_name) {
            buf_put(out, buf_str(&facts->session_name));
            return;
        }
    } else if (str_eq(field, STR("client_name"))) {
        if (facts->has_client) {
            buf_put(out, buf_str(&facts->client));
            return;
        }
    }
    if (field.len == 0) {
        return;
    }
    struct buf fmt;
    buf_init(&fmt, core->a);
    buf_format(&fmt, "#{%.*s}", (int)field.len, field.ptr);
    sessions_format_expand_context(core, client, ctx->has_session ? &ctx->session : nullptr,
                                   ctx->has_tab ? &ctx->tab : nullptr, ctx->has_pane ? &ctx->pane : nullptr,
                                   buf_str(&fmt), out);
    buf_drop(&fmt);
}

// Fills a hook's request from its event: each from_event argument takes its field's value from
// the event's subject (cmd_fill_event_args); one with no value is empty.
static void run_fill_event_args(struct sessions_core *core, const struct run *run, struct lang_request *request) {
    const struct sessions_hook_facts *hook = run->origin.hook;
    if (hook == nullptr) {
        return;
    }
    struct lang_program *program = sessions_request_program(request);
    if (program == nullptr || program->from_event.len == 0) {
        return;
    }
    struct sessions_found ctx = run_event_context(core, hook, &run->sink.current);
    struct buf value;
    buf_init(&value, core->a);
    for (size_t i = 0; i < program->from_event.len; i++) {
        const struct lang_arg_from_event *arg = &program->from_event.items[i];
        const char *name = nullptr;
        enum lang_value_type type;
        buf_clear(&value);
        if (lang_format_field_of(arg->field, &name, &type)) {
            run_event_value(core, &ctx, run->sink.has_client ? &run->sink.client : nullptr, hook, str_from(name),
                            &value);
        }
        if (arg->index < program->argv.len) {
            lang_str_drop(core->a, &program->argv.items[arg->index]);
            program->argv.items[arg->index] = lang_str_copy(core->a, buf_str(&value));
        }
    }
    buf_drop(&value);
}

// What an after- or command-error hook targets: the command's target, else the run's current
// target, else the client's.
static bool run_hook_target(const struct sessions_core *core, const struct sessions_sink *sink,
                            struct sessions_found *out) {
    if (sessions_find_valid(core, &sink->target)) {
        *out = sink->target;
        return true;
    }
    if (sessions_find_valid(core, &sink->current)) {
        *out = sink->current;
        return true;
    }
    if (sink->has_client) {
        sessions_find_from_client(core, sink->client, out);
        return out->has_session;
    }
    return false;
}

// A command's after- hook: after- and its noun and verb joined by a hyphen (after-pane-split) once
// the options table has that hook, else after- and its old name (cmdq_after_hook_name).
static void run_after_hook_name(const struct sessions_core *core, const struct sessions_command_entry *entry,
                                struct buf *out) {
    buf_format(out, "after-%s-%s", entry->noun, entry->verb);
    if (sessions_options_table_find(core, buf_str(out)) != nullptr || entry->old_name == nullptr) {
        return;
    }
    buf_clear(out);
    buf_format(out, "after-%s", entry->old_name);
}

// A hook of the call's, for its target.
static void run_call_hook(struct sessions_core *core, struct sessions_sink *sink, bool has,
                          const struct sessions_found *fs, struct sessions_hook_facts *facts) {
    struct sessions_found none = {0};
    const struct sessions_found *current = has ? fs : &none;
    sessions_sink_hook(core, sink, current->has_session ? &current->session : nullptr, current, facts);
}

// Calls a function (cmdq_fire_command) with its arguments (taken): their values from the event of the hook it runs
// for, its client, then its work; a person's command also says what ran in the message log and runs its after- or
// command-error hook.
static enum sessions_cmd_result run_function(struct sessions_core *core, struct run *run,
                                             struct sessions_action *action) {
    struct sessions_sink *sink = &run->sink;
    const struct sessions_command_entry *entry = sessions_registry_function(core->registry, action->function);
    run->entry = entry;
    if (entry == nullptr) {
        sessions_sink_failf(sink, "no function %s in this build", lang_commands[action->function].name);
        return SESSIONS_CMD_ERROR;
    }
    struct lang_request *request = action->request;
    sink->target = (struct sessions_found){0};
    sink->has_client = run->origin.has_client;
    sink->client = run->origin.client;
    run_fill_event_args(core, run, request);
    if (run->origin.command && core->config_finished) {
        struct buf noun_verb;
        buf_init(&noun_verb, core->a);
        buf_format(&noun_verb, "%s %s", entry->noun, entry->verb);
        run_add_message(core, run, request);
        struct sessions_event ev = {.kind = SESSIONS_EVENT_COMMAND_RUN};
        ev.command_run.noun_verb = buf_str(&noun_verb);
        sessions_core_raise(core, &ev);
        buf_drop(&noun_verb);
    }

    uint32_t client;
    if (!sink->has_client) {
        sink->has_client = sessions_find_current_client(core, sink, &client);
        sink->client = client;
    }
    // A function that names a client (-c or -t) finds it itself (sessions_find_client).
    sink->has_target_client = sessions_find_current_client(core, sink, &client);
    sink->target_client = client;

    enum sessions_cmd_result retval = entry->call(core, sink, request);
    struct sessions_runs *runs = core->runs;
    if (runs->has_outlet && runs->outlet.changed != nullptr) {
        runs->outlet.changed(core);
    }
    if (!run->origin.command) {
        return retval;
    }
    if (retval != SESSIONS_CMD_ERROR && (entry->flags & SESSIONS_COMMAND_AFTER_HOOK) != 0) {
        struct sessions_found fs;
        if (run_hook_target(core, sink, &fs)) {
            struct buf hook;
            buf_init(&hook, core->a);
            run_after_hook_name(core, entry, &hook);
            run_call_hook(core, sink, true, &fs, sessions_hook_facts_new(core->a, buf_str(&hook)));
            buf_drop(&hook);
        }
    }
    sink->has_client = run->origin.has_client;
    sink->client = run->origin.client;
    if (retval == SESSIONS_CMD_ERROR) {
        struct sessions_found fs;
        bool has = run_hook_target(core, sink, &fs);
        run_call_hook(core, sink, has, &fs, sessions_hook_facts_new(core->a, STR("command-error")));
    }
    return retval;
}

// A compiled function's call in its turn: for the run's client or else the current one.
static void run_call(struct sessions_core *core, struct run *run, const struct sessions_action *call) {
    struct sessions_sink *sink = &run->sink;
    sink->has_client = run->origin.has_client;
    sink->client = run->origin.client;
    if (!sink->has_client) {
        uint32_t client;
        sink->has_client = sessions_find_current_client(core, sink, &client);
        sink->client = client;
    }
    struct sessions_key_press press = {.has_client = sink->has_client,
                                       .client = sink->client,
                                       .has_event = sink->has_event,
                                       .event = sink->event,
                                       .current = sink->current};
    call->call(core, &press, call->call_data);
}

// Whether a person's command waits for a restore running in its session (the outlet's restore_hold): the run waits
// then, its step not taken. A hold that can't be is the call's failure, *failed.
static bool run_held(struct sessions_core *core, struct run *run, const struct run_step *step, struct error *why,
                     bool *failed) {
    *failed = false;
    struct sessions_runs *runs = core->runs;
    if (step->fn != nullptr || step->action.kind != SESSIONS_ACTION_FUNCTION || !run->origin.command ||
        !run->origin.has_client || !runs->has_outlet || runs->outlet.restore_hold == nullptr) {
        return false;
    }
    const struct sessions_command_entry *entry = sessions_registry_function(core->registry, step->action.function);
    if (entry == nullptr || (entry->flags & SESSIONS_COMMAND_WAITS_RESTORE) == 0) {
        return false;
    }
    bool wait = false;
    if (runs->outlet.restore_hold(core, step->action.request, run->sink.run, run->origin.client, &wait, why) !=
        status_ok) {
        *failed = true;
        return false;
    }
    return wait;
}

// Goes on with a run: each step in its turn until one waits or none is left, then it is done.
static uint32_t run_go(struct sessions_core *core, struct run *run) {
    struct sessions_runs *runs = core->runs;
    struct run *outer = runs->running;
    runs->running = run;
    run->state = RUN_RUNNING;
    uint32_t steps = 0;
    while (run->at < run->len) {
        struct error why;
        bool failed;
        if (run_held(core, run, &run->steps[run->at], &why, &failed)) {
            run->state = RUN_WAITING;
            runs->running = outer;
            return steps;
        }
        // Taken out of its place: a call may add steps after it.
        struct run_step step = run->steps[run->at];
        run->steps[run->at] = (struct run_step){.action = sessions_action_sequence()};
        run->at++;
        steps++;
        enum sessions_cmd_result r = SESSIONS_CMD_NORMAL;
        if (failed) {
            run->entry = sessions_registry_function(core->registry, step.action.function);
            sessions_sink_fail(&run->sink, error_text(&why));
            r = SESSIONS_CMD_ERROR;
        } else if (step.fn != nullptr) {
            // The core's own step is for the run's own client.
            run->sink.has_client = run->origin.has_client;
            run->sink.client = run->origin.client;
            r = step.fn(core, &run->sink, step.data);
            if (r == SESSIONS_CMD_WAIT) {
                // Called again once woken: back in its place.
                run->at--;
                run->steps[run->at] = step;
                run->state = RUN_WAITING;
                run->entry = nullptr;
                runs->running = outer;
                return steps;
            }
        } else if (step.action.kind == SESSIONS_ACTION_FUNCTION) {
            r = run_function(core, run, &step.action);
        } else if (step.action.kind == SESSIONS_ACTION_CALL) {
            run_call(core, run, &step.action);
        }
        run->entry = nullptr;
        step_drop(core->a, &step);
        if (r == SESSIONS_CMD_WAIT) {
            // It waits for something to come (a menu's pick, a channel's signal), and the rest after it.
            run->state = RUN_WAITING;
            runs->running = outer;
            return steps;
        }
    }
    runs->running = outer;
    if (run->origin.has_teller && run->origin.teller.done != nullptr) {
        run->origin.teller.done(run->origin.teller.ctx, false);
        run->origin.has_teller = false;
    }
    run_free(core, run);
    return steps;
}

void sessions_run_then(struct sessions_core *core, struct sessions_origin *origin, struct sessions_actions *actions,
                       sessions_run_fn *fn, void *data, sessions_run_data_drop *drop, bool later) {
    struct run *run = run_new(core, origin);
    if (actions != nullptr) {
        run_add_actions(core->a, run, 0, actions);
    }
    if (fn != nullptr) {
        struct run_step *step = run_insert_step(core->a, run, run->len);
        step->fn = fn;
        step->data = data;
        step->drop = drop;
    }
    if (!later) {
        (void)run_go(core, run);
    }
}

void sessions_run(struct sessions_core *core, struct sessions_origin *origin, struct sessions_actions *actions) {
    sessions_run_then(core, origin, actions, nullptr, nullptr, nullptr, false);
}

void sessions_run_later(struct sessions_core *core, struct sessions_origin *origin, struct sessions_actions *actions) {
    sessions_run_then(core, origin, actions, nullptr, nullptr, nullptr, true);
}

void sessions_sink_then(struct sessions_core *core, struct sessions_sink *sink, struct sessions_actions *actions,
                        sessions_run_fn *fn, void *data, sessions_run_data_drop *drop) {
    struct run *run = run_of(sink);
    if (run == nullptr) {
        // A sink of no run (a test's): a run of its own, now.
        struct sessions_origin origin;
        sessions_sink_origin(sink, &origin);
        sessions_run_then(core, &origin, actions, fn, data, drop, false);
        return;
    }
    size_t at = run->at;
    size_t before = run->len;
    run_add_actions(core->a, run, at, actions);
    if (fn != nullptr) {
        struct run_step *step = run_insert_step(core->a, run, at + (run->len - before));
        step->fn = fn;
        step->data = data;
        step->drop = drop;
    }
}

uint32_t sessions_runs_pass(struct sessions_core *core) {
    struct sessions_runs *runs = core->runs;
    uint32_t steps = 0;
    for (;;) {
        struct run *ready = nullptr;
        for (size_t i = 0; i < runs->len && ready == nullptr; i++) {
            if (runs->items[i]->state == RUN_READY) {
                ready = runs->items[i];
            }
        }
        if (ready == nullptr) {
            return steps;
        }
        steps += run_go(core, ready);
    }
}

void sessions_function_call(struct sessions_core *core, const struct sessions_key_press *press,
                            const struct sessions_action *action, uint32_t flags, struct sessions_hook_facts *hook) {
    struct sessions_origin origin = {.has_client = press->has_client,
                                     .client = press->client,
                                     .current = press->current,
                                     .has_event = press->has_event,
                                     .event = press->event,
                                     .flags = flags,
                                     .hook = hook};
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    struct sessions_action copy;
    sessions_action_clone(core->a, &copy, action);
    sessions_actions_push(core->a, &actions, copy);
    sessions_run(core, &origin, &actions);
}

// --- Hooks -------------------------------------------------------------------------------------------

// A hook's actions (cmdq_insert_hook's options_get): the session's hook option, or the global
// session options' when it has none, each array item's actions in order; into out.
static void run_hook_actions(const struct sessions_core *core, const uint32_t *session, str name,
                             struct sessions_actions *out) {
    struct sessions_place place = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    if (session != nullptr && sessions_core_session(core, *session) != nullptr) {
        place = (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = *session};
    }
    const struct sessions_option_item *o = sessions_options_get_item(core, place, name, nullptr);
    if (o == nullptr) {
        return;
    }
    switch (o->value.kind) {
    case SESSIONS_VALUE_ARRAY:
        for (size_t i = 0; i < vt_map_count(&o->value.array); i++) {
            const struct sessions_option_array_item *ai = vt_map_at(&o->value.array, i);
            if (ai->value.kind != SESSIONS_VALUE_COMMANDS) {
                continue;
            }
            for (size_t j = 0; j < ai->value.commands.len; j++) {
                struct sessions_action copy;
                sessions_action_clone(core->a, &copy, &ai->value.commands.items[j]);
                sessions_actions_push(core->a, out, copy);
            }
        }
        break;
    case SESSIONS_VALUE_COMMANDS:
        for (size_t j = 0; j < o->value.commands.len; j++) {
            struct sessions_action copy;
            sessions_action_clone(core->a, &copy, &o->value.commands.items[j]);
            sessions_actions_push(core->a, out, copy);
        }
        break;
    case SESSIONS_VALUE_STRING:
    case SESSIONS_VALUE_NUMBER:
        break;
    }
}

void sessions_sink_hook(struct sessions_core *core, const struct sessions_sink *sink, const uint32_t *session,
                        const struct sessions_found *current, struct sessions_hook_facts *facts) {
    const struct run *run = run_of(sink);
    if (run != nullptr && (run->origin.flags & SESSIONS_RUN_NO_HOOKS) != 0) {
        sessions_hook_facts_free(core->a, facts);
        return;
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    run_hook_actions(core, session, buf_str(&facts->hook), &actions);
    if (actions.len == 0) {
        sessions_actions_drop(core->a, &actions);
        sessions_hook_facts_free(core->a, facts);
        return;
    }
    // The subject is the target when the event named none.
    if (!facts->has_pane && !facts->has_tab && !facts->has_session) {
        facts->has_pane = current->has_pane;
        facts->pane = current->pane;
        facts->has_tab = current->has_tab;
        facts->tab = current->tab;
        facts->has_session = current->has_session;
        facts->session = current->session;
    }
    // A hook calls its functions now, each in turn (kb ix-is-functions-commands-only-in-the-shell); a compiled
    // function's call runs on the loop's next pass, after them.
    struct sessions_key_press press = {.current = *current};
    if (sink != nullptr && sink->has_event) {
        press.has_event = true;
        press.event = sink->event;
    }
    struct sessions_actions later;
    sessions_actions_init(&later);
    for (size_t i = 0; i < actions.len; i++) {
        struct sessions_action *a = &actions.items[i];
        if (a->kind == SESSIONS_ACTION_FUNCTION) {
            sessions_function_call(core, &press, a, SESSIONS_RUN_NO_HOOKS, sessions_hook_facts_clone(core->a, facts));
        } else {
            sessions_actions_push(core->a, &later, *a);
            *a = sessions_action_sequence();
        }
    }
    sessions_actions_drop(core->a, &actions);
    if (later.len == 0) {
        sessions_actions_drop(core->a, &later);
        sessions_hook_facts_free(core->a, facts);
        return;
    }
    struct sessions_origin origin = {.current = *current,
                                     .has_event = press.has_event,
                                     .event = press.event,
                                     .flags = SESSIONS_RUN_NO_HOOKS,
                                     .hook = facts};
    sessions_run_later(core, &origin, &later);
}

// What notify left for the loop's next pass: the hook's name and its target.
struct run_notify {
    struct buf name;
    struct sessions_found target;
};

static void run_notify_drop(struct allocator *a, void *data) {
    struct run_notify *n = data;
    buf_drop(&n->name);
    ALLOC_DROP(a, n, 1);
}

static enum sessions_cmd_result run_notify(struct sessions_core *core, struct sessions_sink *sink, void *data) {
    (void)sink;
    struct run_notify *n = data;
    sessions_notify_run_hook(core, buf_str(&n->name), &n->target);
    return SESSIONS_CMD_NORMAL;
}

void sessions_run_hook_later(struct sessions_core *core, str name, const struct sessions_found *target) {
    struct run_notify *n = ALLOC(core->a, struct run_notify, 1);
    buf_init(&n->name, core->a);
    buf_put(&n->name, name);
    n->target = *target;
    struct sessions_origin origin = {.current = *target, .flags = SESSIONS_RUN_NO_HOOKS};
    sessions_run_then(core, &origin, nullptr, run_notify, n, run_notify_drop, true);
}
