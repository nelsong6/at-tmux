// Sorting the lists commands print and pickers show (sort.c): clients, sessions, panes and
// winlinks by activity, creation, index, name, order or size, reversed or not. Order keeps the
// list's own order (reversed if asked).
#ifndef SESSIONS_SORT_H
#define SESSIONS_SORT_H

#include "base.h"

#include "sessions/ids.h"
#include "sessions/tab.h"

struct sessions_core;
struct sessions_paste_buffer;

enum sessions_sort_order : uint8_t {
    SESSIONS_SORT_ACTIVITY,
    SESSIONS_SORT_CREATION,
    SESSIONS_SORT_INDEX,
    SESSIONS_SORT_NAME,
    SESSIONS_SORT_ORDER,
    SESSIONS_SORT_SIZE,
    // No sort at all.
    SESSIONS_SORT_END,
};

struct sessions_sort_criteria {
    enum sessions_sort_order order;
    bool reversed;
    // The orders a picker steps through (sort_next_order), if any.
    const enum sessions_sort_order *order_seq;
    size_t norder_seq;
};

struct sessions_sort_criteria sessions_sort_criteria(enum sessions_sort_order order, bool reversed);
// The next of the picker's orders, wrapping.
void sessions_sort_next_order(struct sessions_sort_criteria *crit);
// Case ignored; `title` is name. End for anything else, or for none (nullptr).
enum sessions_sort_order sessions_sort_order_from_string(const str *order);
// Its name, or false for End.
bool sessions_sort_order_to_string(enum sessions_sort_order order, str *out);

// sort_qsort over any list: End leaves it, Order reverses it if asked, the rest sort by cmp
// (with its context) and reverse if asked.
void sessions_sort_by(void *items, size_t count, size_t size, const struct sessions_sort_criteria *crit,
                      int (*cmp)(const void *a, const void *b, void *context), void *context);

// The sessions in the sort's order (in name order before sorting; index is the sessions row's
// order). Each list is new (free with sessions_id_list_drop and core->a).
struct sessions_id_list sessions_sort_sessions(const struct sessions_core *core,
                                               const struct sessions_sort_criteria *crit);
// Every session's tabs' panes; a session's; a tab's.
struct sessions_id_list sessions_sort_panes(const struct sessions_core *core, const struct sessions_sort_criteria *crit);
struct sessions_id_list sessions_sort_panes_session(const struct sessions_core *core, uint32_t session,
                                                    const struct sessions_sort_criteria *crit);
struct sessions_id_list sessions_sort_panes_tab(const struct sessions_core *core, uint32_t tab,
                                                const struct sessions_sort_criteria *crit);
// Whether two winlinks sort apart (never by index).
bool sessions_sort_would_tree_swap(const struct sessions_core *core, const struct sessions_sort_criteria *crit,
                                   struct sessions_winlink_ref a, struct sessions_winlink_ref b);
// Every session's winlinks (name then index order before sorting), or a session's: *count of them,
// new from core->a.
struct sessions_winlink_ref *sessions_sort_winlinks(const struct sessions_core *core,
                                                    const struct sessions_sort_criteria *crit, size_t *count);
struct sessions_winlink_ref *sessions_sort_winlinks_session(const struct sessions_core *core, uint32_t session,
                                                            const struct sessions_sort_criteria *crit,
                                                            size_t *count);
// Clients that have identified themselves (one not yet named is left out: comparing its name ended
// the server, TMUX-233).
struct sessions_id_list sessions_sort_clients(const struct sessions_core *core, const struct sessions_sort_criteria *crit);
// The paste buffers (newest first before sorting; size is their length, creation their order):
// *count of them, an array from core->a (nullptr for none) of pointers that hold until the buffers
// next change.
const struct sessions_paste_buffer **sessions_sort_buffers(const struct sessions_core *core,
                                                           const struct sessions_sort_criteria *crit, size_t *count);

#endif
