// The command queue (cmd-queue.c): the global queue and one per client, items that run, wait and
// continue, the state a run of commands shares, hooks, and where what a command prints or fails
// with goes.
//
// From tmux's cmd-queue.c:
// Copyright (c) 2013 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/command.h"

#include <inttypes.h>
#include <string.h>

#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/ids.h"
#include "sessions/key_bindings.h"
#include "sessions/notify.h"
#include "sessions/options.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"

#include "platform.h"

// The state a run of items shares (struct cmdq_state), kept while any of them is queued.
struct sessions_queue_state {
    uint32_t refs;
    uint32_t flags;
    bool has_event;
    struct sessions_key_event event;
    struct sessions_found current;
    struct sessions_hook_facts *hook;
    bool has_file;
    struct buf file;
    uint32_t line;
    // The answer its calls build for whoever is told it: what they print, or the failure.
    struct lang_answer *answer;
    struct lang_strs output;
    // Told the answer (sessions_origin's), until it has been; nullptr: no one is.
    void (*answered)(struct allocator *a, void *ctx, struct lang_answer *answer);
    void *answered_ctx;
};

// One queue: the global one (no client) or a client's, and the item it runs while it runs it (out
// of the queue meanwhile; queue->item).
struct sessions_queue_list {
    bool has_client;
    uint32_t client;
    struct sessions_item **items;
    size_t len;
    size_t cap;
    struct sessions_item *running;
};

// A delayed insert, until its timer fires.
struct sessions_queue_delayed {
    uint32_t n;
    bool has_queue;
    uint32_t queue;
    bool has_client;
    uint32_t client;
    struct sessions_origin origin;
    struct sessions_actions actions;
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
    if (origin->answered != nullptr) {
        origin->answered(a, origin->answered_ctx, nullptr);
    }
    sessions_hook_facts_free(a, origin->hook);
    if (origin->has_file) {
        buf_drop(&origin->file);
    }
    *origin = (struct sessions_origin){0};
}

// --- Items ------------------------------------------------------------------------------------------

static struct sessions_item *item_new(struct sessions_core *core, enum sessions_work_kind kind, str name) {
    struct allocator *a = core->a;
    struct sessions_item *item = ALLOC_ZEROED(a, struct sessions_item, 1);
    item->a = a;
    item->kind = kind;
    buf_init(&item->name, a);
    buf_put(&item->name, name);
    buf_init(&item->file, a);
    return item;
}

struct sessions_item *sessions_item_with_entry(struct sessions_core *core, const struct sessions_command_entry *entry,
                                               struct lang_request *request) {
    struct sessions_item *item = item_new(core, SESSIONS_WORK_FUNCTION, (str){0});
    item->request = request;
    item->entry = entry;
    buf_format(&item->name, "[%s %s]", entry->noun, entry->verb);
    return item;
}

struct sessions_item *sessions_item_handler(struct sessions_core *core, const char *name) {
    struct sessions_item *item = item_new(core, SESSIONS_WORK_HANDLER, (str){0});
    item->handler = name;
    buf_format(&item->name, "[%s]", name);
    return item;
}

struct sessions_item *sessions_item_callback_new(struct sessions_core *core, const char *name,
                                                 sessions_item_callback *callback, void *data,
                                                 sessions_item_data_drop *drop) {
    struct sessions_item *item = item_new(core, SESSIONS_WORK_CALLBACK, (str){0});
    item->handler = name;
    item->callback = callback;
    item->data = data;
    item->data_drop = drop;
    buf_format(&item->name, "[%s]", name);
    return item;
}

static void error_item_drop(struct allocator *a, void *data) {
    struct buf *b = data;
    buf_drop(b);
    ALLOC_DROP(a, b, 1);
}

static enum sessions_cmd_result error_item_run(struct sessions_core *core, struct sessions_item *item, void *data) {
    (void)core;
    sessions_item_error(item, buf_str((const struct buf *)data));
    return SESSIONS_CMD_NORMAL;
}

struct sessions_item *sessions_item_error_item(struct sessions_core *core, str error) {
    struct buf *b = ALLOC(core->a, struct buf, 1);
    buf_init(b, core->a);
    buf_put(b, error);
    return sessions_item_callback_new(core, "error", error_item_run, b, error_item_drop);
}

static void out_drop(struct allocator *a, struct sessions_out *o) {
    (void)a;
    buf_drop(&o->text);
}

static void item_clear_out(struct sessions_item *item) {
    for (size_t i = 0; i < item->nout; i++) {
        out_drop(item->a, &item->out[i]);
    }
    item->nout = 0;
}

static void state_free(struct allocator *a, struct sessions_queue_state *s);

void sessions_item_free(struct sessions_item *item) {
    struct allocator *a = item->a;
    // An item taken off its queue (a test's) lets its state go; none answers.
    struct sessions_queue_state *s = item->state;
    if (s != nullptr && --s->refs == 0) {
        state_free(a, s);
    }
    lang_free(a, &lang_request_desc, item->request);
    if (item->data_drop != nullptr) {
        item->data_drop(a, item->data);
    }
    buf_drop(&item->name);
    buf_drop(&item->file);
    sessions_hook_facts_free(a, item->hook);
    item_clear_out(item);
    if (item->out_cap != 0) {
        ALLOC_DROP(a, item->out, item->out_cap);
    }
    ALLOC_DROP(a, item, 1);
}

static struct sessions_out *item_push_out(struct sessions_item *item, enum sessions_out_kind kind) {
    if (item->nout == item->out_cap) {
        size_t cap = item->out_cap == 0 ? 4 : item->out_cap * 2;
        item->out = SESSIONS_ARRAY_GROW(item->a, item->out, item->out_cap, cap);
        item->out_cap = cap;
    }
    struct sessions_out *o = &item->out[item->nout++];
    *o = (struct sessions_out){.kind = kind};
    buf_init(&o->text, item->a);
    return o;
}

void sessions_item_print(struct sessions_item *item, str text) {
    buf_put(&item_push_out(item, SESSIONS_OUT_PRINT)->text, text);
}

void sessions_item_error(struct sessions_item *item, str text) {
    buf_put(&item_push_out(item, SESSIONS_OUT_ERROR)->text, text);
}

void sessions_item_errorf(struct sessions_item *item, const char *format, ...) {
    va_list args;
    va_start(args, format);
    buf_vformat(&item_push_out(item, SESSIONS_OUT_ERROR)->text, format, args);
    va_end(args);
}

bool sessions_item_printed_wanted(const struct sessions_item *item) {
    return item->state != nullptr && item->state->answered != nullptr;
}

void sessions_item_origin(const struct sessions_item *item, struct sessions_origin *out) {
    *out = (struct sessions_origin){
        .current = item->current,
        .has_event = item->has_event,
        .event = item->event,
        .flags = item->state == nullptr ? 0 : item->state->flags,
        .hook = sessions_hook_facts_clone(item->a, item->hook),
        .has_file = item->has_file,
        .line = item->line,
    };
    if (item->has_file) {
        buf_init(&out->file, item->a);
        buf_put(&out->file, buf_str(&item->file));
    }
}

void sessions_item_target(const struct sessions_item *item, struct sessions_found *out) {
    *out = item->target;
}

bool sessions_item_client(const struct sessions_item *item, uint32_t *client) {
    if (item->has_client) {
        *client = item->client;
    }
    return item->has_client;
}

// A call in a list of actions run in order (a sequence a person's binding holds): called in its turn,
// with the item's state.
static enum sessions_cmd_result queue_call_run(struct sessions_core *core, struct sessions_item *item, void *data) {
    const struct sessions_action *call = data;
    struct sessions_key_press press = {.has_client = item->has_client, .client = item->client, .current = item->current};
    if (item->has_event) {
        press.has_event = true;
        press.event = item->event;
    }
    call->call(core, &press, call->call_data);
    return SESSIONS_CMD_NORMAL;
}

// A function's call in its turn (taken: its arguments), or, when this build has no such function, an item that fails
// saying so.
static struct sessions_item *queue_function_item(struct sessions_core *core, struct sessions_action *action) {
    const struct sessions_command_entry *entry = sessions_registry_function(core->registry, action->function);
    if (entry == nullptr) {
        struct buf why;
        buf_init(&why, core->a);
        buf_format(&why, "no function %s in this build", lang_commands[action->function].name);
        struct sessions_item *item = sessions_item_error_item(core, buf_str(&why));
        buf_drop(&why);
        return item;
    }
    struct sessions_item *item = sessions_item_with_entry(core, entry, action->request);
    item->command = action->command;
    action->request = nullptr;
    return item;
}

static void queue_call_drop(struct allocator *a, void *data) {
    struct sessions_action *call = data;
    sessions_action_drop(a, call);
    ALLOC_DROP(a, call, 1);
}

// The call (taken) as an item.
static struct sessions_item *queue_call_item(struct sessions_core *core, struct sessions_action *action) {
    struct sessions_action *call = ALLOC(core->a, struct sessions_action, 1);
    *call = *action;
    *action = sessions_action_handler("");
    return sessions_item_callback_new(core, "call", queue_call_run, call, queue_call_drop);
}

// The items an action runs (taken): one, or a sequence's each in order, appended to items.
static void items_of_action(struct sessions_core *core, struct sessions_action *action, struct sessions_item ***items,
                            size_t *count, size_t *cap) {
    switch (action->kind) {
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            items_of_action(core, &action->sequence.items[i], items, count, cap);
        }
        return;
    case SESSIONS_ACTION_HANDLER:
    case SESSIONS_ACTION_CALL:
    case SESSIONS_ACTION_FUNCTION:
        break;
    }
    if (*count == *cap) {
        size_t n = *cap == 0 ? 4 : *cap * 2;
        *items = SESSIONS_ARRAY_GROW(core->a, *items, *cap, n);
        *cap = n;
    }
    if (action->kind == SESSIONS_ACTION_FUNCTION) {
        // A function in its turn among others (a sequence with a handler that queues, or after a call that waits).
        (*items)[(*count)++] = queue_function_item(core, action);
    } else if (action->kind == SESSIONS_ACTION_CALL) {
        (*items)[(*count)++] = queue_call_item(core, action);
    } else {
        (*items)[(*count)++] = sessions_item_handler(core, action->handler);
    }
}

// The items actions (taken) run, in order; the array is the caller's (ALLOC_DROP(a, items, cap)).
static struct sessions_item **items_of_actions(struct sessions_core *core, struct sessions_actions *actions,
                                               size_t *count, size_t *cap) {
    struct sessions_item **items = nullptr;
    *count = 0;
    *cap = 0;
    for (size_t i = 0; i < actions->len; i++) {
        items_of_action(core, &actions->items[i], &items, count, cap);
    }
    sessions_actions_drop(core->a, actions);
    return items;
}

// --- States -----------------------------------------------------------------------------------------

static struct sessions_queue_state *state_new(struct sessions_core *core, struct sessions_origin *origin) {
    struct sessions_queue_state *s = ALLOC_ZEROED(core->a, struct sessions_queue_state, 1);
    s->flags = origin->flags;
    s->has_event = origin->has_event;
    s->event = origin->event;
    s->current = origin->current;
    s->hook = origin->hook;
    s->has_file = origin->has_file;
    if (origin->has_file) {
        s->file = origin->file;
    } else {
        buf_init(&s->file, core->a);
    }
    s->line = origin->line;
    s->answered = origin->answered;
    s->answered_ctx = origin->answered_ctx;
    // Taken.
    *origin = (struct sessions_origin){0};
    return s;
}

static void state_free(struct allocator *a, struct sessions_queue_state *s) {
    // Its commands went unanswered (the core is ending): whoever waits for them is told so.
    if (s->answered != nullptr) {
        s->answered(a, s->answered_ctx, nullptr);
    }
    sessions_hook_facts_free(a, s->hook);
    buf_drop(&s->file);
    lang_free(a, &lang_answer_desc, s->answer);
    lang_strs_drop(a, &s->output);
    ALLOC_DROP(a, s, 1);
}

static void state_drop_unused(struct allocator *a, struct sessions_queue_state *s) {
    if (s != nullptr && s->refs == 0) {
        state_free(a, s);
    }
}

static bool answer_is_error(const struct lang_answer *a) {
    return a != nullptr && a->answer_case == lang_answer_is_error;
}

struct lang_answer *sessions_answer_error(struct allocator *a, enum lang_error_kind kind, str message) {
    struct lang_answer *answer = lang_new(a, &lang_answer_desc);
    struct lang_error *e = lang_new(a, &lang_error_desc);
    e->kind = kind;
    e->message = lang_str_copy(a, message);
    lang_answer_set_error(answer, e);
    return answer;
}

// An error stays: a request one of whose commands failed is answered with that failure
// (server_tool_put). The answer is taken.
static void state_put(struct allocator *a, struct sessions_queue_state *s, struct lang_answer *answer) {
    if (answer_is_error(s->answer) && !answer_is_error(answer)) {
        lang_free(a, &lang_answer_desc, answer);
        return;
    }
    lang_free(a, &lang_answer_desc, s->answer);
    s->answer = answer;
}

// The request's answer once its commands are done: their failure, else what they printed.
static struct lang_answer *state_finish(struct allocator *a, struct sessions_queue_state *s) {
    struct lang_answer *answer = s->answer;
    s->answer = nullptr;
    if (answer != nullptr) {
        return answer;
    }
    answer = lang_new(a, &lang_answer_desc);
    struct lang_output *o = lang_new(a, &lang_output_desc);
    o->lines = s->output;
    s->output = (struct lang_strs){0};
    lang_answer_set_output(answer, o);
    return answer;
}

// --- The queue's lists ------------------------------------------------------------------------------

struct sessions_queue *sessions_queue_new(struct allocator *a) {
    struct sessions_queue *q = ALLOC_ZEROED(a, struct sessions_queue, 1);
    q->a = a;
    return q;
}

static int list_compare(bool ha, uint32_t a, bool hb, uint32_t b) {
    if (ha != hb) {
        return ha ? 1 : -1;
    }
    return a < b ? -1 : a > b ? 1 : 0;
}

// The list of a queue (client nullptr: the global one), or nullptr.
static struct sessions_queue_list *list_find(const struct sessions_queue *q, const uint32_t *client) {
    for (size_t i = 0; i < q->nqueues; i++) {
        struct sessions_queue_list *l = &q->queues[i];
        if (list_compare(l->has_client, l->client, client != nullptr, client == nullptr ? 0 : *client) == 0) {
            return l;
        }
    }
    return nullptr;
}

// The list of a queue, made if it has none. The pointer holds until the next list is made.
static struct sessions_queue_list *list_get(struct sessions_queue *q, const uint32_t *client) {
    struct sessions_queue_list *l = list_find(q, client);
    if (l != nullptr) {
        return l;
    }
    if (q->nqueues == q->queues_cap) {
        size_t cap = q->queues_cap == 0 ? 4 : q->queues_cap * 2;
        q->queues = SESSIONS_ARRAY_GROW(q->a, q->queues, q->queues_cap, cap);
        q->queues_cap = cap;
    }
    bool has = client != nullptr;
    uint32_t c = has ? *client : 0;
    size_t at = 0;
    while (at < q->nqueues && list_compare(q->queues[at].has_client, q->queues[at].client, has, c) < 0) {
        at++;
    }
    memmove(&q->queues[at + 1], &q->queues[at], (q->nqueues - at) * sizeof q->queues[0]);
    q->nqueues++;
    q->queues[at] = (struct sessions_queue_list){.has_client = has, .client = c};
    return &q->queues[at];
}

static void list_insert(struct allocator *a, struct sessions_queue_list *l, size_t at, struct sessions_item *item) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 8 : l->cap * 2;
        l->items = SESSIONS_ARRAY_GROW(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    if (at > l->len) {
        at = l->len;
    }
    memmove((void *)&l->items[at + 1], (const void *)&l->items[at], (l->len - at) * sizeof l->items[0]);
    l->items[at] = item;
    l->len++;
}

static struct sessions_item *list_take(struct sessions_queue_list *l, size_t at) {
    struct sessions_item *item = l->items[at];
    memmove((void *)&l->items[at], (const void *)&l->items[at + 1], (l->len - at - 1) * sizeof l->items[0]);
    l->len--;
    return item;
}

static bool list_position(const struct sessions_queue_list *l, uint64_t id, size_t *at) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i]->id == id) {
            *at = i;
            return true;
        }
    }
    return false;
}

// An item's queue key.
static const uint32_t *item_queue(const struct sessions_item *item) {
    return item->has_queue ? &item->queue : nullptr;
}

static void item_set_queue(struct sessions_item *item, const uint32_t *queue, const uint32_t *client) {
    item->has_queue = queue != nullptr;
    item->queue = queue == nullptr ? 0 : *queue;
    item->has_client = client != nullptr;
    item->client = client == nullptr ? 0 : *client;
}

// An item joins a state: it takes the state's current target, event, hook and file, and its number
// and name (cmdq_link_state and the item's name).
static void queue_link(struct sessions_core *core, struct sessions_item *item, struct sessions_queue_state *s) {
    struct sessions_queue *q = core->queue;
    item->state = s;
    if (s != nullptr) {
        s->refs++;
        item->current = s->current;
        item->has_event = s->has_event;
        item->event = s->event;
        sessions_hook_facts_free(item->a, item->hook);
        item->hook = sessions_hook_facts_clone(item->a, s->hook);
        item->has_file = s->has_file;
        buf_clear(&item->file);
        buf_put(&item->file, buf_str(&s->file));
        item->line = s->line;
    }
    item->id = ++q->next_id;
    str name = buf_str(&item->name);
    if (name.len == 0 || (str_starts_with(name, STR("[")) && str_find(name, STR("/")) == name.len)) {
        struct buf base;
        buf_init(&base, item->a);
        buf_put(&base, name.len == 0 ? STR("[command]") : name);
        while (base.len != 0 && base.ptr[base.len - 1] == ']') {
            base.len--;
        }
        buf_clear(&item->name);
        buf_format(&item->name, "%.*s/%" PRIu64 "]", (int)base.len, base.ptr, item->id);
        buf_drop(&base);
    }
}

// An item is done: its state loses it, and whoever is told what its calls printed is told once the last item of the
// state is done (cmdq_remove).
static void queue_remove(struct sessions_core *core, struct sessions_item *item) {
    struct sessions_queue_state *s = item->state;
    item->state = nullptr;
    sessions_item_free(item);
    if (s == nullptr || --s->refs != 0) {
        return;
    }
    if (s->answered != nullptr) {
        struct lang_answer *answer = state_finish(core->a, s);
        s->answered(core->a, s->answered_ctx, answer);
        s->answered = nullptr;
    }
    state_free(core->a, s);
}

static void undelivered_push(struct sessions_queue *q, enum sessions_undelivered_kind kind, const uint32_t *client,
                             str text) {
    if (q->nundelivered == q->undelivered_cap) {
        size_t cap = q->undelivered_cap == 0 ? 4 : q->undelivered_cap * 2;
        q->undelivered = SESSIONS_ARRAY_GROW(q->a, q->undelivered, q->undelivered_cap, cap);
        q->undelivered_cap = cap;
    }
    struct sessions_undelivered *u = &q->undelivered[q->nundelivered++];
    *u = (struct sessions_undelivered){
        .kind = kind, .has_client = client != nullptr, .client = client == nullptr ? 0 : *client};
    buf_init(&u->text, q->a);
    buf_put(&u->text, text);
}

void sessions_queue_clear_undelivered(struct sessions_queue *q) {
    for (size_t i = 0; i < q->nundelivered; i++) {
        buf_drop(&q->undelivered[i].text);
    }
    q->nundelivered = 0;
}

void sessions_queue_free(struct sessions_core *core, struct sessions_queue *q) {
    struct allocator *a = q->a;
    // The core is going: its items and states go with it, answering nobody.
    for (size_t i = 0; i < q->nqueues; i++) {
        struct sessions_queue_list *l = &q->queues[i];
        for (size_t j = 0; j < l->len; j++) {
            sessions_item_free(l->items[j]);
        }
        if (l->cap != 0) {
            ALLOC_DROP(a, l->items, l->cap);
        }
    }
    if (q->queues_cap != 0) {
        ALLOC_DROP(a, q->queues, q->queues_cap);
    }
    for (size_t i = 0; i < q->ndelayed; i++) {
        sessions_origin_drop(a, &q->delayed[i].origin);
        sessions_actions_drop(a, &q->delayed[i].actions);
    }
    if (q->delayed_cap != 0) {
        ALLOC_DROP(a, q->delayed, q->delayed_cap);
    }
    sessions_queue_clear_undelivered(q);
    if (q->undelivered_cap != 0) {
        ALLOC_DROP(a, q->undelivered, q->undelivered_cap);
    }
    (void)core;
    ALLOC_DROP(a, q, 1);
}

// --- Appending and inserting ----------------------------------------------------------------------

void sessions_queue_append(struct sessions_core *core, const uint32_t *client, struct sessions_item *item) {
    struct sessions_origin origin = {0};
    sessions_queue_append_with(core, client, client, &origin, &item, 1);
}

void sessions_queue_append_with(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                struct sessions_origin *origin, struct sessions_item **items, size_t count) {
    struct sessions_queue *q = core->queue;
    struct sessions_queue_state *s = state_new(core, origin);
    uint32_t group = ++q->next_group;
    for (size_t i = 0; i < count; i++) {
        struct sessions_item *item = items[i];
        queue_link(core, item, s);
        if (item->kind == SESSIONS_WORK_FUNCTION) {
            item->group = group;
        }
        item_set_queue(item, queue, client);
        struct sessions_queue_list *l = list_get(q, queue);
        list_insert(q->a, l, l->len, item);
    }
    state_drop_unused(core->a, s);
}

void sessions_queue_run_actions_on(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                                   struct sessions_origin *origin, struct sessions_actions *actions) {
    size_t count;
    size_t cap;
    struct sessions_item **items = items_of_actions(core, actions, &count, &cap);
    sessions_queue_append_with(core, queue, client, origin, items, count);
    if (cap != 0) {
        ALLOC_DROP(core->a, items, cap);
    }
}

void sessions_queue_run_actions(struct sessions_core *core, const uint32_t *client, struct sessions_origin *origin,
                                struct sessions_actions *actions) {
    sessions_queue_run_actions_on(core, client, client, origin, actions);
}

// Inserts items after item after (or at the front of its queue while it runs), each after the one
// before, run for its client (cmdq_insert_after). s nullptr shares after's state.
static void queue_insert_items(struct sessions_core *core, const struct sessions_item *after,
                               struct sessions_queue_state *s, struct sessions_item **items, size_t count) {
    struct sessions_queue *q = core->queue;
    if (s == nullptr) {
        s = after->state;
    }
    const uint32_t *queue = item_queue(after);
    const uint32_t *client = after->has_client ? &after->client : nullptr;
    struct sessions_queue_list *l = list_get(q, queue);
    size_t at;
    at = list_position(l, after->id, &at) ? at + 1 : 0;
    for (size_t i = 0; i < count; i++) {
        struct sessions_item *item = items[i];
        item_set_queue(item, queue, client);
        queue_link(core, item, s);
        if (item->kind == SESSIONS_WORK_FUNCTION) {
            item->group = after->group;
        }
        list_insert(q->a, l, at++, item);
    }
    state_drop_unused(core->a, s);
}

void sessions_queue_insert_actions_after(struct sessions_core *core, const struct sessions_item *item,
                                         struct sessions_actions *actions) {
    size_t count;
    size_t cap;
    struct sessions_item **items = items_of_actions(core, actions, &count, &cap);
    queue_insert_items(core, item, nullptr, items, count);
    if (cap != 0) {
        ALLOC_DROP(core->a, items, cap);
    }
}

void sessions_queue_insert_after_with(struct sessions_core *core, const struct sessions_item *after,
                                      struct sessions_origin *origin, struct sessions_actions *actions) {
    size_t count;
    size_t cap;
    struct sessions_item **items = items_of_actions(core, actions, &count, &cap);
    struct sessions_queue_state *s = state_new(core, origin);
    queue_insert_items(core, after, s, items, count);
    if (cap != 0) {
        ALLOC_DROP(core->a, items, cap);
    }
}

void sessions_queue_insert_items_after(struct sessions_core *core, const struct sessions_item *after,
                                       struct sessions_item **items, size_t count) {
    queue_insert_items(core, after, nullptr, items, count);
}

struct sessions_item *sessions_queue_find(struct sessions_core *core, uint64_t id) {
    struct sessions_queue *q = core->queue;
    for (size_t i = 0; i < q->nqueues; i++) {
        size_t at;
        if (list_position(&q->queues[i], id, &at)) {
            return q->queues[i].items[at];
        }
    }
    return nullptr;
}

bool sessions_queue_insert_items_after_id(struct sessions_core *core, uint64_t after, struct sessions_item **items,
                                          size_t count, uint64_t *last) {
    const struct sessions_item *a = sessions_queue_find(core, after);
    if (a == nullptr) {
        for (size_t i = 0; i < count; i++) {
            sessions_item_free(items[i]);
        }
        return false;
    }
    queue_insert_items(core, a, nullptr, items, count);
    if (count != 0 && last != nullptr) {
        *last = items[count - 1]->id;
    }
    return count != 0;
}

bool sessions_queue_insert_after_id(struct sessions_core *core, uint64_t after, struct sessions_actions *actions,
                                    uint64_t *last) {
    size_t count;
    size_t cap;
    struct sessions_item **items = items_of_actions(core, actions, &count, &cap);
    bool done = sessions_queue_insert_items_after_id(core, after, items, count, last);
    if (cap != 0) {
        ALLOC_DROP(core->a, items, cap);
    }
    return done;
}

static uint64_t queue_timer_id(uint32_t n) {
    return sessions_source_encode(
        (struct sessions_source){.kind = SESSIONS_SOURCE_TIMER, .timer_kind = SESSIONS_TIMER_QUEUE_DELAY, .n = n});
}

void sessions_queue_insert_after_delay(struct sessions_core *core, const struct sessions_item *after, uint64_t delay_ms,
                                       struct sessions_actions *actions) {
    struct sessions_queue *q = core->queue;
    if (q->ndelayed == q->delayed_cap) {
        size_t cap = q->delayed_cap == 0 ? 4 : q->delayed_cap * 2;
        q->delayed = SESSIONS_ARRAY_GROW(q->a, q->delayed, q->delayed_cap, cap);
        q->delayed_cap = cap;
    }
    struct sessions_queue_delayed *d = &q->delayed[q->ndelayed++];
    *d = (struct sessions_queue_delayed){
        .n = (uint32_t)++q->next_id,
        .has_queue = after->has_queue,
        .queue = after->queue,
        .has_client = after->has_client,
        .client = after->client,
        .actions = *actions,
    };
    sessions_item_origin(after, &d->origin);
    sessions_actions_init(actions);
    platform_reactor_timer(core->reactor, queue_timer_id(d->n), delay_ms);
}

bool sessions_queue_timer(struct sessions_core *core, uint32_t n) {
    struct sessions_queue *q = core->queue;
    for (size_t i = 0; i < q->ndelayed; i++) {
        if (q->delayed[i].n != n) {
            continue;
        }
        struct sessions_queue_delayed d = q->delayed[i];
        memmove(&q->delayed[i], &q->delayed[i + 1], (q->ndelayed - i - 1) * sizeof q->delayed[0]);
        q->ndelayed--;
        sessions_queue_run_actions_on(core, d.has_queue ? &d.queue : nullptr, d.has_client ? &d.client : nullptr,
                                      &d.origin, &d.actions);
        return true;
    }
    return false;
}

// A hook's actions (cmdq_insert_hook's options_get): the session's hook option, or the global
// session options' when it has none, each array item's actions in order; into out.
static void queue_hook_actions(const struct sessions_core *core, const uint32_t *session, str name,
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

void sessions_queue_insert_hook(struct sessions_core *core, const struct sessions_item *item, const uint32_t *session,
                                const struct sessions_found *current, struct sessions_hook_facts *facts) {
    if (item != nullptr && item->state != nullptr && (item->state->flags & SESSIONS_STATE_NO_HOOKS) != 0) {
        sessions_hook_facts_free(core->a, facts);
        return;
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    queue_hook_actions(core, session, buf_str(&facts->hook), &actions);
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
    // A hook calls its functions now, each in turn (kb ix-is-functions-commands-only-in-the-shell); only a handler
    // that is no function is queued, after them.
    struct sessions_key_press press = {.current = *current};
    if (item != nullptr && item->has_event) {
        press.has_event = true;
        press.event = item->event;
    }
    struct sessions_actions queued;
    sessions_actions_init(&queued);
    for (size_t i = 0; i < actions.len; i++) {
        struct sessions_action *a = &actions.items[i];
        if (a->kind == SESSIONS_ACTION_FUNCTION) {
            sessions_function_call(core, &press, a, SESSIONS_STATE_NO_HOOKS, sessions_hook_facts_clone(core->a, facts));
        } else {
            sessions_actions_push(core->a, &queued, *a);
            *a = sessions_action_handler("");
        }
    }
    sessions_actions_drop(core->a, &actions);
    actions = queued;
    if (actions.len == 0) {
        sessions_actions_drop(core->a, &actions);
        sessions_hook_facts_free(core->a, facts);
        return;
    }
    struct sessions_origin origin = {
        .current = *current,
        .has_event = item != nullptr && item->has_event,
        .flags = SESSIONS_STATE_NO_HOOKS,
        .hook = facts,
    };
    if (origin.has_event) {
        origin.event = item->event;
    }
    if (item != nullptr) {
        sessions_queue_insert_after_with(core, item, &origin, &actions);
    } else {
        sessions_queue_run_actions_on(core, nullptr, nullptr, &origin, &actions);
    }
}

// What notify queued: the hook's name and its target.
struct queue_notify {
    struct buf name;
    struct sessions_found target;
};

static void queue_notify_drop(struct allocator *a, void *data) {
    struct queue_notify *n = data;
    buf_drop(&n->name);
    ALLOC_DROP(a, n, 1);
}

static enum sessions_cmd_result queue_notify_run(struct sessions_core *core, struct sessions_item *item, void *data) {
    struct queue_notify *n = data;
    sessions_notify_run_hook(core, item, buf_str(&n->name), &n->target);
    return SESSIONS_CMD_NORMAL;
}

void sessions_queue_hook(struct sessions_core *core, str name, const struct sessions_found *target) {
    struct queue_notify *n = ALLOC(core->a, struct queue_notify, 1);
    buf_init(&n->name, core->a);
    buf_put(&n->name, name);
    n->target = *target;
    struct sessions_item *item = sessions_item_callback_new(core, "notify", queue_notify_run, n, queue_notify_drop);
    struct sessions_origin origin = {.current = *target, .flags = SESSIONS_STATE_NO_HOOKS};
    sessions_queue_append_with(core, nullptr, nullptr, &origin, &item, 1);
}

// --- Waiting and the queues' state ------------------------------------------------------------------

void sessions_queue_continue(struct sessions_core *core, uint64_t id) {
    struct sessions_item *item = sessions_queue_find(core, id);
    if (item != nullptr) {
        item->waiting = false;
    }
}

bool sessions_queue_waits_last(const struct sessions_core *core, uint64_t id, const char *callback) {
    const struct sessions_queue *q = core->queue;
    for (size_t i = 0; i < q->nqueues; i++) {
        const struct sessions_queue_list *l = &q->queues[i];
        size_t p;
        if (!list_position(l, id, &p)) {
            continue;
        }
        if (!l->items[p]->waiting) {
            return false;
        }
        if (p + 1 == l->len) {
            return true;
        }
        const struct sessions_item *next = l->items[p + 1];
        return next->kind == SESSIONS_WORK_CALLBACK && strcmp(next->handler, callback) == 0 && l->len == p + 2;
    }
    return false;
}

bool sessions_queue_drop_commands(struct sessions_core *core, uint32_t client) {
    struct sessions_queue *q = core->queue;
    struct sessions_queue_list *l = list_find(q, &client);
    if (l != nullptr) {
        size_t i = 0;
        while (i < l->len) {
            struct sessions_item *item = l->items[i];
            if (!item->fired && item->kind != SESSIONS_WORK_CALLBACK) {
                list_take(l, i);
                queue_remove(core, item);
                l = list_find(q, &client);
                continue;
            }
            i++;
        }
    }
    uint64_t id;
    return sessions_queue_running(core, &client, &id) || !sessions_queue_is_empty(core, &client);
}

void sessions_queue_free_client(struct sessions_core *core, uint32_t client) {
    struct sessions_queue *q = core->queue;
    struct sessions_queue_list *l = list_find(q, &client);
    if (l == nullptr) {
        return;
    }
    size_t at = 0;
    while (&q->queues[at] != l) {
        at++;
    }
    struct sessions_queue_list gone = *l;
    memmove(&q->queues[at], &q->queues[at + 1], (q->nqueues - at - 1) * sizeof q->queues[0]);
    q->nqueues--;
    for (size_t i = 0; i < gone.len; i++) {
        queue_remove(core, gone.items[i]);
    }
    if (gone.cap != 0) {
        ALLOC_DROP(q->a, gone.items, gone.cap);
    }
}

bool sessions_queue_is_empty(const struct sessions_core *core, const uint32_t *client) {
    const struct sessions_queue_list *l = list_find(core->queue, client);
    return l == nullptr || (l->len == 0 && l->running == nullptr);
}

bool sessions_queue_running_without_hooks(const struct sessions_core *core) {
    const struct sessions_queue *q = core->queue;
    for (size_t i = 0; i < q->nqueues; i++) {
        const struct sessions_item *r = q->queues[i].running;
        if (r != nullptr && r->state != nullptr && (r->state->flags & SESSIONS_STATE_NO_HOOKS) != 0) {
            return true;
        }
    }
    return false;
}

bool sessions_queue_running(const struct sessions_core *core, const uint32_t *client, uint64_t *id) {
    const struct sessions_queue_list *l = list_find(core->queue, client);
    if (l == nullptr || l->running == nullptr) {
        return false;
    }
    *id = l->running->id;
    return true;
}

size_t sessions_queue_count(const struct sessions_core *core, const uint32_t *client) {
    const struct sessions_queue_list *l = list_find(core->queue, client);
    return l == nullptr ? 0 : l->len;
}

uint64_t sessions_queue_id_at(const struct sessions_core *core, const uint32_t *client, size_t at) {
    const struct sessions_queue_list *l = list_find(core->queue, client);
    return l == nullptr || at >= l->len ? 0 : l->items[at]->id;
}

struct sessions_item *sessions_queue_pop_front(struct sessions_core *core, const uint32_t *client) {
    struct sessions_queue_list *l = list_find(core->queue, client);
    return l == nullptr || l->len == 0 ? nullptr : list_take(l, 0);
}

// --- Running --------------------------------------------------------------------------------------

// The function an item calls; nullptr for an item that calls none.
static const struct sessions_command_entry *queue_entry_of(const struct sessions_core *core,
                                                           const struct sessions_item *item) {
    (void)core;
    return item->kind == SESSIONS_WORK_FUNCTION ? item->entry : nullptr;
}

static void queue_message(struct sessions_core *core, str line) {
    struct sessions_queue *q = core->queue;
    if (q->has_outlet && q->outlet.message != nullptr) {
        q->outlet.message(core, line);
    } else {
        undelivered_push(q, SESSIONS_UNDELIVERED_MESSAGE, nullptr, line);
    }
}

// A client's name, into out.
static void queue_client_name(const struct sessions_client *c, struct buf *out) {
    buf_put(out, sessions_client_sort_key(c).name);
}

// The message log's line for a command run (cmdq_add_message).
static void queue_add_message(struct sessions_core *core, const struct sessions_item *item) {
    struct buf text;
    buf_init(&text, core->a);
    if (item->request != nullptr) {
        sessions_parse_request_line(core->a, item->request, &text);
    } else {
        buf_put(&text, buf_str(&item->name));
    }
    struct buf line;
    buf_init(&line, core->a);
    const struct sessions_client *c = item->has_client ? sessions_core_client(core, item->client) : nullptr;
    if (c != nullptr) {
        uint32_t s;
        queue_client_name(c, &line);
        if (item->has_event && sessions_client_session(c, &s) && item->event.key != PLATFORM_KEYC_NONE) {
            buf_put(&line, STR(" key "));
            sessions_key_name(&line, item->event.key);
            buf_put(&line, STR(": "));
        } else {
            buf_put(&line, STR(" command: "));
        }
    } else {
        buf_put(&line, STR("command: "));
    }
    buf_put(&line, buf_str(&text));
    queue_message(core, buf_str(&line));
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
static struct sessions_found queue_event_context(const struct sessions_core *core,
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
static void queue_event_value(struct sessions_core *core, const struct sessions_found *ctx, const uint32_t *client,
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
static void queue_fill_event_args(struct sessions_core *core, struct sessions_item *item) {
    if (item->hook == nullptr) {
        return;
    }
    struct lang_program *program = sessions_request_program(item->request);
    if (program == nullptr || program->from_event.len == 0) {
        return;
    }
    struct sessions_found ctx = queue_event_context(core, item->hook, &item->current);
    struct buf value;
    buf_init(&value, core->a);
    for (size_t i = 0; i < program->from_event.len; i++) {
        const struct lang_arg_from_event *arg = &program->from_event.items[i];
        const char *name = nullptr;
        enum lang_value_type type;
        buf_clear(&value);
        if (lang_format_field_of(arg->field, &name, &type)) {
            queue_event_value(core, &ctx, item->has_client ? &item->client : nullptr, item->hook, str_from(name),
                              &value);
        }
        if (arg->index < program->argv.len) {
            lang_str_drop(core->a, &program->argv.items[arg->index]);
            program->argv.items[arg->index] = lang_str_copy(core->a, buf_str(&value));
        }
    }
    buf_drop(&value);
}

// What an after- or command-error hook targets: the command's target, else the state's current
// target, else the client's.
static bool queue_hook_target(const struct sessions_core *core, const struct sessions_item *item,
                              struct sessions_found *out) {
    if (sessions_find_valid(core, &item->target)) {
        *out = item->target;
        return true;
    }
    if (sessions_find_valid(core, &item->current)) {
        *out = item->current;
        return true;
    }
    if (item->has_client) {
        sessions_find_from_client(core, item->client, out);
        return out->has_session;
    }
    return false;
}

// A command's after- hook: after- and its noun and verb joined by a hyphen (after-pane-split) once
// the options table has that hook, else after- and its old name (cmdq_after_hook_name).
static void queue_after_hook_name(const struct sessions_core *core, const struct sessions_command_entry *entry,
                                  struct buf *out) {
    buf_format(out, "after-%s-%s", entry->noun, entry->verb);
    if (sessions_options_table_find(core, buf_str(out)) != nullptr || entry->old_name == nullptr) {
        return;
    }
    buf_clear(out);
    buf_format(out, "after-%s", entry->old_name);
}

// Queues a hook of the item's, after it, for its target.
static void queue_item_hook(struct sessions_core *core, struct sessions_item *item, bool has,
                            const struct sessions_found *fs, struct sessions_hook_facts *facts) {
    struct sessions_found none = {0};
    const struct sessions_found *current = has ? fs : &none;
    sessions_queue_insert_hook(core, item, current->has_session ? &current->session : nullptr, current, facts);
}

// Calls an item's function (cmdq_fire_command): its arguments' values from the event of the hook it runs for, its
// client, then its work; a person's command also says what ran in the message log and runs its after- or
// command-error hook.
static enum sessions_cmd_result queue_fire_function(struct sessions_core *core, struct sessions_item *item) {
    const struct sessions_command_entry *entry = item->entry;
    bool saved_has = item->has_client;
    uint32_t saved = item->client;
    queue_fill_event_args(core, item);
    if (item->command && core->config_finished) {
        struct buf noun_verb;
        buf_init(&noun_verb, core->a);
        buf_format(&noun_verb, "%s %s", entry->noun, entry->verb);
        queue_add_message(core, item);
        struct sessions_event ev = {.kind = SESSIONS_EVENT_COMMAND_RUN};
        ev.command_run.noun_verb = buf_str(&noun_verb);
        sessions_core_raise(core, &ev);
        buf_drop(&noun_verb);
    }

    uint32_t client;
    if (!item->has_client) {
        item->has_client = sessions_find_current_client(core, item, &client);
        item->client = client;
    }
    // A function that names a client (-c or -t) finds it itself (sessions_find_client).
    item->has_target_client = sessions_find_current_client(core, item, &client);
    item->target_client = client;

    enum sessions_cmd_result retval = entry->exec(core, item);
    struct sessions_queue *q = core->queue;
    if (q->has_outlet && q->outlet.changed != nullptr) {
        q->outlet.changed(core);
    }
    if (!item->command) {
        return retval;
    }
    if (retval != SESSIONS_CMD_ERROR && (entry->flags & SESSIONS_COMMAND_AFTER_HOOK) != 0) {
        struct sessions_found fs;
        if (queue_hook_target(core, item, &fs)) {
            struct buf hook;
            buf_init(&hook, core->a);
            queue_after_hook_name(core, entry, &hook);
            queue_item_hook(core, item, true, &fs, sessions_hook_facts_new(core->a, buf_str(&hook)));
            buf_drop(&hook);
        }
    }

    item->has_client = saved_has;
    item->client = saved;
    if (retval == SESSIONS_CMD_ERROR) {
        struct sessions_found fs;
        bool has = queue_hook_target(core, item, &fs);
        queue_item_hook(core, item, has, &fs, sessions_hook_facts_new(core->a, STR("command-error")));
    }
    return retval;
}

// Runs a handler item: the registry's handler by name.
static enum sessions_cmd_result queue_fire_handler(struct sessions_core *core, struct sessions_item *item) {
    if (!item->has_client) {
        uint32_t client;
        item->has_client = sessions_find_current_client(core, item, &client);
        item->client = client;
    }
    item->has_target_client = item->has_client;
    item->target_client = item->client;
    const struct sessions_handler *h = sessions_registry_find_handler(core->registry, str_from(item->handler));
    if (h == nullptr) {
        sessions_item_errorf(item, "no handler: %s", item->handler);
        return SESSIONS_CMD_ERROR;
    }
    if (h->call != nullptr) {
        // A function picked from a menu or the palette, or run in a sequence: called with the
        // item's state, as a key press calls it.
        struct sessions_key_press press = {
            .has_client = item->has_client, .client = item->client, .current = item->current};
        if (item->has_event) {
            press.has_event = true;
            press.event = item->event;
        }
        h->call(core, &press, h->data);
        return SESSIONS_CMD_NORMAL;
    }
    return h->run(core, item);
}

// Removes the rest of a group from a queue (cmdq_remove_group).
static void queue_remove_group(struct sessions_core *core, const uint32_t *queue, uint32_t group) {
    if (group == 0) {
        return;
    }
    struct sessions_queue_list *l = list_find(core->queue, queue);
    size_t i = 0;
    while (l != nullptr && i < l->len) {
        struct sessions_item *item = l->items[i];
        if (item->group == group && !item->fired) {
            list_take(l, i);
            queue_remove(core, item);
            l = list_find(core->queue, queue);
            continue;
        }
        i++;
    }
}

// The log's "command failed" line.
static void queue_log_failed(struct sessions_core *core, struct sessions_item *item, str msg) {
    struct sessions_queue *q = core->queue;
    if (!q->has_outlet || q->outlet.failed == nullptr) {
        return;
    }
    const struct sessions_command_entry *entry = queue_entry_of(core, item);
    struct buf command;
    buf_init(&command, core->a);
    if (entry != nullptr) {
        buf_format(&command, "%s %s", entry->noun, entry->verb);
    }
    str cmd = buf_str(&command);
    q->outlet.failed(core, entry != nullptr ? &cmd : nullptr, msg);
    buf_drop(&command);
}

// An error with no tool to answer: the config's errors with no client, a command-line client's
// stderr, an attached client's status line with its first letter upper case.
static void queue_error_to(struct sessions_core *core, const struct sessions_item *item, str msg) {
    struct sessions_queue *q = core->queue;
    const struct sessions_client *c = item->has_client ? sessions_core_client(core, item->client) : nullptr;
    struct buf line;
    buf_init(&line, core->a);
    if (c == nullptr) {
        buf_format(&line, "command error: %.*s", (int)msg.len, msg.ptr);
        queue_message(core, buf_str(&line));
        buf_clear(&line);
        str file = item->has_file ? buf_str(&item->file) : (str){0};
        uint32_t n = item->has_file ? item->line : 0;
        buf_format(&line, "%.*s:%" PRIu32 ": %.*s", (int)file.len, file.ptr, n, (int)msg.len, msg.ptr);
        if (q->has_outlet && q->outlet.config_cause != nullptr) {
            q->outlet.config_cause(core, buf_str(&line));
        } else {
            undelivered_push(q, SESSIONS_UNDELIVERED_CONFIG_CAUSE, nullptr, buf_str(&line));
        }
        buf_drop(&line);
        return;
    }
    uint32_t id = item->client;
    uint32_t s;
    if (!sessions_client_session(c, &s)) {
        queue_client_name(c, &line);
        buf_format(&line, " message: %.*s", (int)msg.len, msg.ptr);
        queue_message(core, buf_str(&line));
        if (q->has_outlet && q->outlet.error != nullptr) {
            q->outlet.error(core, id, msg);
        } else {
            undelivered_push(q, SESSIONS_UNDELIVERED_ERROR, &id, msg);
        }
    } else {
        buf_put(&line, msg);
        if (line.len != 0 && line.ptr[0] >= 'a' && line.ptr[0] <= 'z') {
            line.ptr[0] = (char)(line.ptr[0] - 'a' + 'A');
        }
        if (q->has_outlet && q->outlet.status != nullptr) {
            q->outlet.status(core, id, buf_str(&line));
        } else {
            undelivered_push(q, SESSIONS_UNDELIVERED_STATUS, &id, buf_str(&line));
        }
    }
    buf_drop(&line);
}

// A key's, a hook's or a menu's function's failure, said as a key's is; what it printed has no reader.
static void queue_deliver_key(struct sessions_core *core, struct sessions_item *item) {
    struct sessions_key_press press = {.has_client = item->has_client, .client = item->client, .current = item->current};
    if (item->has_event) {
        press.has_event = true;
        press.event = item->event;
    }
    for (size_t i = 0; i < item->nout; i++) {
        if (item->out[i].kind == SESSIONS_OUT_ERROR) {
            sessions_key_failed(core, &press, buf_str(&item->out[i].text));
        }
    }
    item_clear_out(item);
}

void sessions_queue_deliver(struct sessions_core *core, struct sessions_item *item) {
    struct sessions_queue *q = core->queue;
    struct allocator *a = core->a;
    struct sessions_queue_state *s = item->state;
    if (item->kind == SESSIONS_WORK_FUNCTION && !item->command && (s == nullptr || s->answered == nullptr)) {
        queue_deliver_key(core, item);
        return;
    }
    for (size_t i = 0; i < item->nout; i++) {
        struct sessions_out *o = &item->out[i];
        str text = buf_str(&o->text);
        if (s != nullptr && s->answered != nullptr) {
            switch (o->kind) {
            case SESSIONS_OUT_PRINT:
                lang_strs_push(a, &s->output, text);
                break;
            case SESSIONS_OUT_ERROR:
                state_put(a, s, sessions_answer_error(a, lang_error_failed, text));
                queue_log_failed(core, item, text);
                break;
            }
            continue;
        }
        switch (o->kind) {
        case SESSIONS_OUT_PRINT:
            if (q->has_outlet && q->outlet.print != nullptr && item->has_client) {
                q->outlet.print(core, item->client, text);
            } else {
                undelivered_push(q, SESSIONS_UNDELIVERED_PRINT, item->has_client ? &item->client : nullptr, text);
            }
            break;
        case SESSIONS_OUT_ERROR:
            queue_log_failed(core, item, text);
            queue_error_to(core, item, text);
            break;
        }
    }
    item_clear_out(item);
}

uint32_t sessions_queue_next(struct sessions_core *core, const uint32_t *client) {
    struct sessions_queue *q = core->queue;
    uint32_t items = 0;
    for (;;) {
        struct sessions_queue_list *l = list_find(q, client);
        if (l == nullptr || l->len == 0) {
            break;
        }
        // An item waits until something outside clears the flag.
        if (l->items[0]->waiting) {
            break;
        }
        struct sessions_item *item = list_take(l, 0);

        // Items fire once; once fired, a wait is ended only from outside.
        if (!item->fired) {
            l->running = item;
            bool hold_failed = false;
            struct error hold_err;
            if (client != nullptr && item->kind == SESSIONS_WORK_FUNCTION && item->command) {
                const struct sessions_command_entry *entry = queue_entry_of(core, item);
                if (entry != nullptr && (entry->flags & SESSIONS_COMMAND_WAITS_RESTORE) != 0 && q->has_outlet &&
                    q->outlet.restore_hold != nullptr) {
                    bool wait = false;
                    if (q->outlet.restore_hold(core, item, *client, &wait, &hold_err) != status_ok) {
                        hold_failed = true;
                    } else if (wait) {
                        item->waiting = true;
                        l = list_get(q, client);
                        l->running = nullptr;
                        list_insert(q->a, l, 0, item);
                        break;
                    }
                }
            }
            // The state's current target as it is now: an item before may have moved it.
            if (item->state != nullptr) {
                item->current = item->state->current;
            }
            item->time = platform_unix_ns();
            item->number = ++q->number;

            enum sessions_cmd_result retval = SESSIONS_CMD_NORMAL;
            switch (item->kind) {
            case SESSIONS_WORK_FUNCTION:
                if (hold_failed) {
                    sessions_item_error(item, error_text(&hold_err));
                    retval = SESSIONS_CMD_ERROR;
                } else {
                    retval = queue_fire_function(core, item);
                }
                // An error drops the rest of the command's group.
                if (retval == SESSIONS_CMD_ERROR) {
                    queue_remove_group(core, client, item->group);
                }
                break;
            case SESSIONS_WORK_HANDLER:
                retval = queue_fire_handler(core, item);
                break;
            case SESSIONS_WORK_CALLBACK:
                retval = item->callback(core, item, item->data);
                break;
            }
            item->fired = true;
            sessions_queue_deliver(core, item);
            // The item's state takes what its command changed: the current target, for the items
            // after it.
            if (item->state != nullptr) {
                item->state->current = item->current;
            }
            l = list_get(q, client);
            l->running = nullptr;

            if (retval == SESSIONS_CMD_WAIT) {
                item->waiting = true;
                list_insert(q->a, l, 0, item);
                break;
            }
            items++;
        } else {
            // What it was told while it waited (an answer, its lines), as tmux's cmdq_print reaches
            // the client when it is printed.
            sessions_queue_deliver(core, item);
        }
        queue_remove(core, item);
    }
    return items;
}

uint32_t sessions_queue_run(struct sessions_core *core) {
    uint32_t n = sessions_queue_next(core, nullptr);
    // The clients' queues by number; one made meanwhile is run too.
    size_t i = 0;
    for (;;) {
        struct sessions_queue *q = core->queue;
        while (i < q->nqueues && !q->queues[i].has_client) {
            i++;
        }
        if (i >= q->nqueues) {
            break;
        }
        uint32_t c = q->queues[i].client;
        n += sessions_queue_next(core, &c);
        // Past this client, wherever it now is.
        i = 0;
        while (i < q->nqueues && (!q->queues[i].has_client || q->queues[i].client <= c)) {
            i++;
        }
    }
    return n;
}

// --- A function called directly -------------------------------------------------------------------------

enum sessions_cmd_result sessions_function_run(struct sessions_core *core, const struct sessions_action *action,
                                               struct sessions_function_how *how) {
    struct sessions_queue *q = core->queue;
    const struct sessions_command_entry *entry = sessions_registry_function(core->registry, action->function);
    struct sessions_item *item;
    if (entry != nullptr) {
        item = sessions_item_with_entry(core, entry, sessions_request_clone(core->a, action->request));
        item->command = how->command;
    } else {
        struct buf why;
        buf_init(&why, core->a);
        buf_format(&why, "no function %s in this build", lang_commands[action->function].name);
        item = sessions_item_error_item(core, buf_str(&why));
        buf_drop(&why);
    }
    const struct sessions_key_press *press = how->press;
    const uint32_t *client = press->has_client ? &press->client : nullptr;
    item_set_queue(item, how->has_queue ? &how->queue : nullptr, client);
    // The item is only what the function reads its arguments, its place and its printing from: it is on no queue
    // unless it waits.
    struct sessions_origin origin = {.current = press->current,
                                     .has_event = press->has_event,
                                     .event = press->event,
                                     .flags = how->flags,
                                     .answered = how->answered,
                                     .answered_ctx = how->answered_ctx,
                                     .hook = how->hook,
                                     .has_file = how->has_file,
                                     .line = how->line};
    if (how->has_file) {
        buf_init(&origin.file, core->a);
        buf_put(&origin.file, how->file);
    }
    how->hook = nullptr;
    how->answered = nullptr;
    queue_link(core, item, state_new(core, &origin));
    item->time = platform_unix_ns();
    item->number = ++q->number;
    enum sessions_cmd_result retval =
        entry != nullptr ? queue_fire_function(core, item) : item->callback(core, item, item->data);
    item->fired = true;
    if (entry == nullptr && !how->command && item->state->answered == nullptr) {
        // A key's: said as a key's failure is.
        item->kind = SESSIONS_WORK_FUNCTION;
    }
    sessions_queue_deliver(core, item);
    if (retval == SESSIONS_CMD_WAIT) {
        // It waits for something to come (a prompt's answer, a menu's pick, a channel's signal), and goes on, and is
        // answered, as that comes: it waits at the end of its queue.
        item->waiting = true;
        struct sessions_queue_list *l = list_get(q, item_queue(item));
        list_insert(q->a, l, l->len, item);
        return retval;
    }
    queue_remove(core, item);
    return retval;
}

void sessions_function_call(struct sessions_core *core, const struct sessions_key_press *press,
                            const struct sessions_action *action, uint32_t flags, struct sessions_hook_facts *hook) {
    struct sessions_function_how how = {.press = press,
                                        .flags = flags,
                                        .hook = hook,
                                        .has_queue = press->has_client,
                                        .queue = press->client};
    (void)sessions_function_run(core, action, &how);
}

// Whether a person's command called from a client's queue may wait for a restore (the outlet's restore_hold): it is
// then queued, where the queue asks the restore and lets it go in its turn.
static bool functions_held(struct sessions_core *core, const uint32_t *queue, const struct sessions_action *action) {
    struct sessions_queue *q = core->queue;
    const struct sessions_command_entry *entry = sessions_registry_function(core->registry, action->function);
    return queue != nullptr && entry != nullptr && (entry->flags & SESSIONS_COMMAND_WAITS_RESTORE) != 0 &&
           q->has_outlet && q->outlet.restore_hold != nullptr;
}

void sessions_functions_run(struct sessions_core *core, const uint32_t *queue, const uint32_t *client,
                            struct sessions_origin *origin, struct sessions_actions *actions, bool stop_on_error) {
    // A sequence's members in their place.
    struct sessions_actions flat;
    sessions_actions_init(&flat);
    for (size_t i = 0; i < actions->len; i++) {
        struct sessions_action *a = &actions->items[i];
        if (a->kind == SESSIONS_ACTION_SEQUENCE) {
            for (size_t j = 0; j < a->sequence.len; j++) {
                sessions_actions_push(core->a, &flat, a->sequence.items[j]);
                a->sequence.items[j] = sessions_action_handler("");
            }
        } else {
            sessions_actions_push(core->a, &flat, *a);
            *a = sessions_action_handler("");
        }
    }
    sessions_actions_drop(core->a, actions);
    // Nobody is told what these print: they print to their client.
    if (origin->answered != nullptr) {
        origin->answered(core->a, origin->answered_ctx, nullptr);
        origin->answered = nullptr;
    }
    struct sessions_key_press press = {.has_client = client != nullptr,
                                       .client = client != nullptr ? *client : 0,
                                       .has_event = origin->has_event,
                                       .event = origin->event,
                                       .current = origin->current};
    size_t at = 0;
    while (at < flat.len) {
        struct sessions_action *a = &flat.items[at];
        if (a->kind != SESSIONS_ACTION_FUNCTION || functions_held(core, queue, a)) {
            break;
        }
        struct sessions_function_how how = {.press = &press,
                                            .flags = origin->flags,
                                            .hook = sessions_hook_facts_clone(core->a, origin->hook),
                                            .command = true,
                                            .has_file = origin->has_file,
                                            .file = origin->has_file ? buf_str(&origin->file) : (str){0},
                                            .line = origin->line,
                                            .has_queue = queue != nullptr,
                                            .queue = queue != nullptr ? *queue : 0};
        enum sessions_cmd_result r = sessions_function_run(core, a, &how);
        at++;
        if (r == SESSIONS_CMD_ERROR && stop_on_error) {
            // A failure ends the rest (cmdq_remove_group).
            at = flat.len;
        } else if (r == SESSIONS_CMD_WAIT) {
            break;
        }
    }
    // The rest in their turn, behind a call that waits.
    struct sessions_actions rest;
    sessions_actions_init(&rest);
    for (size_t i = at; i < flat.len; i++) {
        sessions_actions_push(core->a, &rest, flat.items[i]);
        flat.items[i] = sessions_action_handler("");
    }
    sessions_actions_drop(core->a, &flat);
    if (rest.len == 0) {
        sessions_actions_drop(core->a, &rest);
        sessions_origin_drop(core->a, origin);
        return;
    }
    sessions_queue_run_actions_on(core, queue, client, origin, &rest);
}
