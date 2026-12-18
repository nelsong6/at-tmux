// Layouts (layout.c, layout-set.c, layout-custom.c): the tree of cells a tab divides into.
//
// The tree is an arena per tab: cells by number, each knowing its parent and its children in
// order, so the C's walks up parents and across siblings translate one for one. A tab has its
// root and, while zoomed, the saved root of the unzoomed tree; a pane knows its cell (and its
// saved one while zoomed). SESSIONS_NO_CELL is none.
#ifndef SESSIONS_LAYOUT_H
#define SESSIONS_LAYOUT_H

#include "base.h"

#include "sessions/ids.h"

struct sessions_core;

typedef size_t sessions_cell_id;
#define SESSIONS_NO_CELL SIZE_MAX

enum sessions_layout_type : uint8_t {
    SESSIONS_LAYOUT_LEFTRIGHT,
    SESSIONS_LAYOUT_TOPBOTTOM,
    // A leaf holding a pane.
    SESSIONS_LAYOUT_PANE,
};

struct sessions_layout_cell {
    // False once freed, until made again.
    bool used;
    enum sessions_layout_type kind;
    sessions_cell_id parent;
    uint32_t sx;
    uint32_t sy;
    uint32_t xoff;
    uint32_t yoff;
    bool has_pane;
    uint32_t pane;
    sessions_cell_id *cells;
    size_t ncells;
    size_t cells_cap;
};

// A tab's cells.
struct sessions_layout {
    struct allocator *a;
    struct sessions_layout_cell *cells;
    size_t len;
    size_t cap;
    sessions_cell_id *free;
    size_t nfree;
    size_t free_cap;
    sessions_cell_id root;
    // The unzoomed tree while zoomed (saved_layout_root).
    sessions_cell_id saved_root;
};

void sessions_layout_init(struct sessions_layout *l, struct allocator *a);
void sessions_layout_drop(struct sessions_layout *l);

// layout_create_cell: a leaf with no pane, every size and offset UINT_MAX.
sessions_cell_id sessions_layout_create(struct sessions_layout *l, sessions_cell_id parent);
struct sessions_layout_cell *sessions_layout_get(const struct sessions_layout *l, sessions_cell_id id);
bool sessions_layout_exists(const struct sessions_layout *l, sessions_cell_id id);
// Frees a cell and its children; the panes in them are pushed on panes (when not nullptr, from
// the layout's allocator) so their cell can be cleared (layout_free_cell set wp->layout_cell to NULL).
void sessions_layout_free_cell_of(struct sessions_layout *l, sessions_cell_id id, struct sessions_id_list *panes);
// A node's first and last child, and a cell's next and previous sibling, or SESSIONS_NO_CELL.
sessions_cell_id sessions_layout_first(const struct sessions_layout *l, sessions_cell_id id);
sessions_cell_id sessions_layout_last(const struct sessions_layout *l, sessions_cell_id id);
sessions_cell_id sessions_layout_next(const struct sessions_layout *l, sessions_cell_id id);
sessions_cell_id sessions_layout_prev(const struct sessions_layout *l, sessions_cell_id id);
// Appends a child to a node, or puts it at index at.
void sessions_layout_append(struct sessions_layout *l, sessions_cell_id parent, sessions_cell_id child);
void sessions_layout_insert(struct sessions_layout *l, sessions_cell_id parent, size_t at, sessions_cell_id child);

// --- layout.c ----------------------------------------------------------------------------------

// The cell and its children go; their panes have no cell.
void sessions_layout_free_cell(struct sessions_core *core, uint32_t tab, sessions_cell_id lc);
// The tree to the log.
void sessions_layout_print_cell(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc, str hdr, size_t n);
// The cell whose border is at a cell, if any.
sessions_cell_id sessions_layout_search_by_border(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                                  uint32_t x, uint32_t y);
void sessions_layout_set_size(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t sx, uint32_t sy,
                              uint32_t xoff, uint32_t yoff);
// The cell holds the pane.
void sessions_layout_make_leaf(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t pane);
// The cell holds cells; a pane it held has none.
void sessions_layout_make_node(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                               enum sessions_layout_type kind);
// Offsets from sizes, from the root at 0,0.
void sessions_layout_fix_offsets(struct sessions_core *core, uint32_t tab);
// Each pane's place and size from its cell (less a pane status line and a scrollbar), resized to
// it. skip, when not nullptr, keeps its size.
void sessions_layout_fix_panes(struct sessions_core *core, uint32_t tab, const uint32_t *skip);
// The leaves under a cell.
uint32_t sessions_layout_count_cells(const struct sessions_layout *l, sessions_cell_id lc);
// A cell's size changed by change, its children evenly.
void sessions_layout_resize_adjust(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                   enum sessions_layout_type kind, int32_t change);
// A cell goes and its space joins its neighbour; a parent left with one cell is replaced by it.
// root is the tree's root (the tab's, or a tree being parsed).
void sessions_layout_destroy_cell(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                  sessions_cell_id *root);
// One cell the tab's size holding the pane.
void sessions_layout_init_pane(struct sessions_core *core, uint32_t tab, uint32_t pane);
// The tab's tree goes.
void sessions_layout_free(struct sessions_core *core, uint32_t tab);
// The whole layout to a new tab size, never below what its panes need.
void sessions_layout_resize(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy);
// A pane to an absolute size in a direction.
void sessions_layout_resize_pane_to(struct sessions_core *core, uint32_t pane, enum sessions_layout_type kind,
                                    uint32_t new_size);
// Grow or shrink a cell as far as its neighbours allow, then offsets, panes and
// window-layout-changed.
void sessions_layout_resize_layout(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                   enum sessions_layout_type kind, int32_t change, bool opposite);
// A pane by change in a direction.
void sessions_layout_resize_pane(struct sessions_core *core, uint32_t pane, enum sessions_layout_type kind,
                                 int32_t change, bool opposite);
// The pane into a newly split cell, the others fixed (and it, unless do_not_resize).
void sessions_layout_assign_pane(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t pane,
                                 bool do_not_resize);
// Splits a pane's cell (or with SPAWN_FULLSIZE the whole tab) in two; size is the new part's size
// when has_size, else half. The new cell, to be given its pane by assign_pane; SESSIONS_NO_CELL
// when there is no room.
sessions_cell_id sessions_layout_split_pane(struct sessions_core *core, uint32_t pane, enum sessions_layout_type kind,
                                            bool has_size, int32_t size, uint32_t flags);
// Its cell goes, the space to its neighbour, window-layout-changed.
void sessions_layout_close_pane(struct sessions_core *core, uint32_t pane);
// A parent's children made equal; whether anything changed.
bool sessions_layout_spread_cell(struct sessions_core *core, uint32_t tab, sessions_cell_id parent);
// The first ancestor of the pane's cell whose children can be made equal.
void sessions_layout_spread_out(struct sessions_core *core, uint32_t pane);

// --- layout-custom.c ---------------------------------------------------------------------------

// tmux's 16-bit rotate-and-add.
uint16_t sessions_layout_checksum(str layout);
// One cell and its children appended to buf as text; false when it would pass 8191 bytes (the C's
// buffer).
bool sessions_layout_append_text(const struct sessions_layout *l, sessions_cell_id lc, struct buf *buf);
// The tree from root as text into out; false (out as it was) if too long.
bool sessions_layout_dump(const struct sessions_core *core, uint32_t tab, sessions_cell_id root, struct buf *out);
// A cell (and its children) from the text at *at; SESSIONS_NO_CELL when it isn't one.
sessions_cell_id sessions_layout_construct(struct sessions_layout *l, sessions_cell_id parent, str s, size_t *at);
// Each child spans its parent and their sizes add up.
bool sessions_layout_check(const struct sessions_layout *l, sessions_cell_id lc);
// Arranges the tab as the text says, or says why not ("invalid layout", "have N panes but need M",
// "size mismatch after applying layout").
STATUS enum status sessions_layout_parse(struct sessions_core *core, uint32_t tab, str text, struct error *err);

// --- layout-set.c ------------------------------------------------------------------------------

// A preset by an exact name, else an unambiguous prefix; false for none.
bool sessions_layout_set_lookup(str name, uint32_t *out);
// The tab arranged as layout name says, a preset's name or a layout's own text (layout select's work); failed with
// why when it didn't parse, the tab as it was.
STATUS enum status sessions_layout_select_named(struct sessions_core *core, uint32_t tab, str name, struct error *err);
// A preset by number (past the last is the last), the next and the previous: the one arranged.
uint32_t sessions_layout_set_select(struct sessions_core *core, uint32_t tab, uint32_t layout);
uint32_t sessions_layout_set_next(struct sessions_core *core, uint32_t tab);
uint32_t sessions_layout_set_previous(struct sessions_core *core, uint32_t tab);
// Rows and columns as square as tiled-layout-max-columns allows.
void sessions_layout_set_tiled(struct sessions_core *core, uint32_t tab);

#endif
