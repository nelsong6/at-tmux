// OSC 8 hyperlinks (hyperlinks.c), described at
// https://gist.github.com/egmontkob/eb114294efbcd5adb1944c9f3cb5feda.
//
// Each hyperlink and ID combination is given a number ("inner") which an extended grid cell stores
// and which maps into its screen's set. Each URI has one inner number, one external ID (which the
// core sends the terminal) and one internal ID (which the program in the pane sent). Anonymous
// hyperlinks are each unique and not reused even for the same URI.
//
// A set may be shared (copy mode shares its pane's), and at most 5000 hyperlinks are kept across
// every set, the oldest going first, so every set's links are counted in one process-wide list,
// under one lock.
#ifndef SESSIONS_HYPERLINKS_H
#define SESSIONS_HYPERLINKS_H

#include "base.h"

// A screen's set of hyperlinks (struct hyperlinks). The last sessions_hyperlinks_drop frees it.
struct sessions_hyperlinks;

// A hyperlink as sessions_hyperlinks_get copies it out; the caller inits and drops its bufs.
struct sessions_hyperlink {
    struct buf uri;
    struct buf internal_id;
    struct buf external_id;
};

void sessions_hyperlink_init(struct sessions_hyperlink *h, struct allocator *a);
void sessions_hyperlink_drop(struct sessions_hyperlink *h);

// A new, empty set (hyperlinks_init).
struct sessions_hyperlinks *sessions_hyperlinks_new(struct allocator *a);
// Another reference to the same set (hyperlinks_copy).
struct sessions_hyperlinks *sessions_hyperlinks_share(struct sessions_hyperlinks *hl);
// Gives up a reference, freeing the set with the last (hyperlinks_free). nullptr does nothing.
void sessions_hyperlinks_drop(struct sessions_hyperlinks *hl);
// Stores a hyperlink, or finds the one a named link already has; its inner number (hyperlinks_put).
// An empty internal_id is an anonymous link.
uint32_t sessions_hyperlinks_put(struct sessions_hyperlinks *hl, str uri, str internal_id);
// Copies the hyperlink an inner number names into out, replacing what it held; false if none
// (hyperlinks_get).
bool sessions_hyperlinks_get(const struct sessions_hyperlinks *hl, uint32_t inner, struct sessions_hyperlink *out);
// Frees every hyperlink in the set, keeping the set (hyperlinks_reset).
void sessions_hyperlinks_reset(struct sessions_hyperlinks *hl);

#endif
