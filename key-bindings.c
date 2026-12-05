/* $OpenBSD$ */

/*
 * Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "tmux.h"

#define DEFAULT_SESSION_MENU \
	" 'Next' 'n' {client switch -n}" \
	" 'Previous' 'p' {client switch -p}" \
	" ''" \
	" 'Renumber' 'N' {tab move -r}" \
	" 'Rename' 'n' {command prompt -I \"#S\" {session rename -- '%%'}}" \
	" ''" \
	" 'New Session' 's' {session new}" \
	" 'New Window' 'w' {tab new}"
#define DEFAULT_WINDOW_MENU \
	" '#{?#{>:#{session_tabs},1},,-}Swap Left' 'l' {tab swap -t:-1}" \
	" '#{?#{>:#{session_tabs},1},,-}Swap Right' 'r' {tab swap -t:+1}" \
	" '#{?pane_marked_set,,-}Swap Marked' 's' {tab swap}" \
	" ''" \
	" 'Close' 'x' {tab close}" \
	" 'Kill' 'X' {tab kill}" \
	" 'Respawn' 'R' {tab respawn -k}" \
	" '#{?pane_marked,Unmark,Mark}' 'm' {pane select -m}" \
	" 'Rename' 'n' {command prompt -FI \"#W\" {tab rename -t '#{tab_id}' -- '%%'}}" \
	" ''" \
	" 'New After' 'w' {tab new -a}" \
	" 'New At End' 'W' {tab new}"
#define DEFAULT_PANE_MENU \
	" '#{?#{m/r:(copy|view)-mode,#{pane_mode}},Go To Top,}' '<' {pane send-keys -X history-top}" \
	" '#{?#{m/r:(copy|view)-mode,#{pane_mode}},Go To Bottom,}' '>' {pane send-keys -X history-bottom}" \
	" ''" \
	" '#{?#{&&:#{buffer_size},#{!:#{pane_in_mode}}},Paste #[underscore]#{=/9/...:buffer_sample},}' 'p' {buffer paste}" \
	" ''" \
	" '#{?mouse_word,Search For #[underscore]#{=/9/...:mouse_word},}' 'C-r' {shell if -F '#{?#{m/r:(copy|view)-mode,#{pane_mode}},0,1}' 'pane copy-mode -t='; pane send-keys -Xt= search-backward -- \"#{q:mouse_word}\"}" \
	" '#{?mouse_word,Type #[underscore]#{=/9/...:mouse_word},}' 'C-y' {pane copy-mode -q; pane send-keys -l -- \"#{q:mouse_word}\"}" \
	" '#{?mouse_word,Copy #[underscore]#{=/9/...:mouse_word},}' 'c' {pane copy-mode -q; buffer set -- \"#{q:mouse_word}\"}" \
	" '#{?mouse_line,Copy Line,}' 'l' {pane copy-mode -q; buffer set -- \"#{q:mouse_line}\"}" \
	" ''" \
	" '#{?mouse_hyperlink,Type #[underscore]#{=/9/...:mouse_hyperlink},}' 'C-h' {pane copy-mode -q; pane send-keys -l -- \"#{q:mouse_hyperlink}\"}" \
	" '#{?mouse_hyperlink,Copy #[underscore]#{=/9/...:mouse_hyperlink},}' 'h' {pane copy-mode -q; buffer set -- \"#{q:mouse_hyperlink}\"}" \
	" ''" \
	" 'Horizontal Split' 'h' {pane split -h}" \
	" 'Vertical Split' 'v' {pane split -v}" \
	" ''" \
	" '#{?#{>:#{tab_panes},1},,-}Swap Up' 'u' {pane swap -U}" \
	" '#{?#{>:#{tab_panes},1},,-}Swap Down' 'd' {pane swap -D}" \
	" '#{?pane_marked_set,,-}Swap Marked' 's' {pane swap}" \
	" ''" \
	" 'Close' 'x' {pane close}" \
	" 'Kill' 'X' {pane kill}" \
	" 'Respawn' 'R' {pane respawn -k}" \
	" '#{?pane_marked,Unmark,Mark}' 'm' {pane select -m}" \
	" '#{?#{>:#{tab_panes},1},,-}#{?tab_zoomed_flag,Unzoom,Zoom}' 'z' {pane resize -Z}"

static int key_bindings_cmp(struct key_binding *, struct key_binding *);
RB_GENERATE_STATIC(key_bindings, key_binding, entry, key_bindings_cmp);
static int key_table_cmp(struct key_table *, struct key_table *);
RB_GENERATE_STATIC(key_tables, key_table, entry, key_table_cmp);
static struct key_tables key_tables = RB_INITIALIZER(&key_tables);

static int
key_table_cmp(struct key_table *table1, struct key_table *table2)
{
	return (strcmp(table1->name, table2->name));
}

static int
key_bindings_cmp(struct key_binding *bd1, struct key_binding *bd2)
{
	if (bd1->key < bd2->key)
		return (-1);
	if (bd1->key > bd2->key)
		return (1);
	return (0);
}

static void
key_bindings_free(struct key_binding *bd)
{
	cmd_list_free(bd->cmdlist);
	free((void *)bd->note);
	free(bd);
}

struct key_table *
key_bindings_get_table(const char *name, int create)
{
	struct key_table	table_find, *table;

	table_find.name = name;
	table = RB_FIND(key_tables, &key_tables, &table_find);
	if (table != NULL || !create)
		return (table);

	table = xmalloc(sizeof *table);
	table->name = xstrdup(name);
	RB_INIT(&table->key_bindings);
	RB_INIT(&table->default_key_bindings);

	table->references = 1; /* one reference in key_tables */
	RB_INSERT(key_tables, &key_tables, table);

	return (table);
}

struct key_table *
key_bindings_first_table(void)
{
	return (RB_MIN(key_tables, &key_tables));
}

struct key_table *
key_bindings_next_table(struct key_table *table)
{
	return (RB_NEXT(key_tables, &key_tables, table));
}

void
key_bindings_unref_table(struct key_table *table)
{
	struct key_binding	*bd;
	struct key_binding	*bd1;

	if (--table->references != 0)
		return;

	RB_FOREACH_SAFE(bd, key_bindings, &table->key_bindings, bd1) {
		RB_REMOVE(key_bindings, &table->key_bindings, bd);
		key_bindings_free(bd);
	}
	RB_FOREACH_SAFE(bd, key_bindings, &table->default_key_bindings, bd1) {
		RB_REMOVE(key_bindings, &table->default_key_bindings, bd);
		key_bindings_free(bd);
	}

	free((void *)table->name);
	free(table);
}

struct key_binding *
key_bindings_get(struct key_table *table, key_code key)
{
	struct key_binding	bd;

	bd.key = key;
	return (RB_FIND(key_bindings, &table->key_bindings, &bd));
}

struct key_binding *
key_bindings_get_default(struct key_table *table, key_code key)
{
	struct key_binding	bd;

	bd.key = key;
	return (RB_FIND(key_bindings, &table->default_key_bindings, &bd));
}

struct key_binding *
key_bindings_first(struct key_table *table)
{
	return (RB_MIN(key_bindings, &table->key_bindings));
}

struct key_binding *
key_bindings_next(__unused struct key_table *table, struct key_binding *bd)
{
	return (RB_NEXT(key_bindings, &table->key_bindings, bd));
}

/* The table's defaults, walked on with key_bindings_next. */
struct key_binding *
key_bindings_first_default(struct key_table *table)
{
	return (RB_MIN(key_bindings, &table->default_key_bindings));
}

/*
 * Defaults since changed, as builds before TMUX-207 had them: those builds
 * send no defaults with an upgrade, so a binding still exactly one of these is
 * taken as never changed. Written as those builds had them, old command names
 * and all, and compared by what they parse to. Remove once no server runs such
 * a build.
 */
#define LEGACY_WINDOW_MENU \
	" '#{?#{>:#{session_windows},1},,-}Swap Left' 'l' {swap-window -t:-1}" \
	" '#{?#{>:#{session_windows},1},,-}Swap Right' 'r' {swap-window -t:+1}" \
	" '#{?pane_marked_set,,-}Swap Marked' 's' {swap-window}" \
	" ''" \
	" 'Kill' 'X' {kill-window}" \
	" 'Respawn' 'R' {respawn-window -k}" \
	" '#{?pane_marked,Unmark,Mark}' 'm' {select-pane -m}" \
	" 'Rename' 'n' {command-prompt -FI \"#W\" {rename-window -t '#{window_id}' -- '%%'}}" \
	" ''" \
	" 'New After' 'w' {new-window -a}" \
	" 'New At End' 'W' {new-window}"
#define LEGACY_PANE_MENU \
	" '#{?#{m/r:(copy|view)-mode,#{pane_mode}},Go To Top,}' '<' {send -X history-top}" \
	" '#{?#{m/r:(copy|view)-mode,#{pane_mode}},Go To Bottom,}' '>' {send -X history-bottom}" \
	" ''" \
	" '#{?#{&&:#{buffer_size},#{!:#{pane_in_mode}}},Paste #[underscore]#{=/9/...:buffer_sample},}' 'p' {paste-buffer}" \
	" ''" \
	" '#{?mouse_word,Search For #[underscore]#{=/9/...:mouse_word},}' 'C-r' {if -F '#{?#{m/r:(copy|view)-mode,#{pane_mode}},0,1}' 'copy-mode -t='; send -Xt= search-backward -- \"#{q:mouse_word}\"}" \
	" '#{?mouse_word,Type #[underscore]#{=/9/...:mouse_word},}' 'C-y' {copy-mode -q; send-keys -l -- \"#{q:mouse_word}\"}" \
	" '#{?mouse_word,Copy #[underscore]#{=/9/...:mouse_word},}' 'c' {copy-mode -q; set-buffer -- \"#{q:mouse_word}\"}" \
	" '#{?mouse_line,Copy Line,}' 'l' {copy-mode -q; set-buffer -- \"#{q:mouse_line}\"}" \
	" ''" \
	" '#{?mouse_hyperlink,Type #[underscore]#{=/9/...:mouse_hyperlink},}' 'C-h' {copy-mode -q; send-keys -l -- \"#{q:mouse_hyperlink}\"}" \
	" '#{?mouse_hyperlink,Copy #[underscore]#{=/9/...:mouse_hyperlink},}' 'h' {copy-mode -q; set-buffer -- \"#{q:mouse_hyperlink}\"}" \
	" ''" \
	" 'Horizontal Split' 'h' {split-window -h}" \
	" 'Vertical Split' 'v' {split-window -v}" \
	" ''" \
	" '#{?#{>:#{window_panes},1},,-}Swap Up' 'u' {swap-pane -U}" \
	" '#{?#{>:#{window_panes},1},,-}Swap Down' 'd' {swap-pane -D}" \
	" '#{?pane_marked_set,,-}Swap Marked' 's' {swap-pane}" \
	" ''" \
	" 'Kill' 'X' {kill-pane}" \
	" 'Respawn' 'R' {respawn-pane -k}" \
	" '#{?pane_marked,Unmark,Mark}' 'm' {select-pane -m}" \
	" '#{?#{>:#{window_panes},1},,-}#{?window_zoomed_flag,Unzoom,Zoom}' 'z' {resize-pane -Z}"
static const struct {
	const char	*table;
	const char	*key;
	const char	*cmd;
} key_bindings_legacy[] = {
	{ "prefix", "&",
	  "confirm-before -p\"kill-window #W? (y/n)\" kill-window" },
	{ "prefix", "x",
	  "confirm-before -p\"kill-pane #P? (y/n)\" kill-pane" },
	{ "prefix", "<",
	  "display-menu -xW -yW -T '#[align=centre]#{window_index}:#{window_name}' "
	  LEGACY_WINDOW_MENU },
	{ "prefix", ">",
	  "display-menu -xP -yP -T '#[align=centre]#{pane_index} (#{pane_id})' "
	  LEGACY_PANE_MENU },
	{ "root", "MouseDown3Status",
	  "display-menu -t= -xW -yW -T '#[align=centre]#{window_index}:#{window_name}' "
	  LEGACY_WINDOW_MENU },
	{ "root", "M-MouseDown3Status",
	  "display-menu -t= -xW -yW -T '#[align=centre]#{window_index}:#{window_name}' "
	  LEGACY_WINDOW_MENU },
	{ "root", "MouseDown3Pane",
	  "if -Ft= '#{||:#{mouse_any_flag},#{&&:#{pane_in_mode},#{?#{m/r:(copy|view)-mode,#{pane_mode}},0,1}}}' { select-pane -t=; send -M } { display-menu -t= -xM -yM -T '#[align=centre]#{pane_index} (#{pane_id})' "
	  LEGACY_PANE_MENU " }" },
	{ "root", "M-MouseDown3Pane",
	  "display-menu -t= -xM -yM -T '#[align=centre]#{pane_index} (#{pane_id})' "
	  LEGACY_PANE_MENU },
};

/*
 * Commands as this build prints them, or NULL if they don't parse. A binding
 * an older build sends is text in its own spelling (before ORD-23, the old
 * command names), so two bindings are compared by what they parse to; old is
 * set for text from before the old names went (CMD_PARSE_OLDNAMES).
 */
char *
key_bindings_print_parsed(const char *text, int old)
{
	struct cmd_parse_input	 pi;
	struct cmd_parse_result	*pr;
	char			*s;

	memset(&pi, 0, sizeof pi);
	pi.flags = CMD_PARSE_NOALIAS;
	if (old)
		pi.flags |= CMD_PARSE_OLDNAMES;
	pr = cmd_parse_from_string(text, &pi);
	if (pr->status != CMD_PARSE_SUCCESS) {
		free(pr->error);
		return (NULL);
	}
	s = cmd_list_print(pr->cmdlist, 0);
	cmd_list_free(pr->cmdlist);
	return (s);
}

/* Whether a binding is one of the changed defaults above, as it was. */
int
key_bindings_legacy_default(const char *table, key_code key, const char *cmd)
{
	char	*s, *given;
	u_int	 i;
	int	 found = 0;

	if ((given = key_bindings_print_parsed(cmd, 1)) == NULL)
		return (0);
	for (i = 0; i < nitems(key_bindings_legacy); i++) {
		if (strcmp(key_bindings_legacy[i].table, table) != 0)
			continue;
		if ((key_string_lookup_string(key_bindings_legacy[i].key) &
		    ~KEYC_MASK_FLAGS) != (key & ~KEYC_MASK_FLAGS))
			continue;
		if ((s = key_bindings_print_parsed(
		    key_bindings_legacy[i].cmd, 1)) == NULL)
			continue;
		found = (strcmp(s, given) == 0);
		free(s);
		if (found)
			break;
	}
	free(given);
	return (found);
}

void
key_bindings_add(const char *name, key_code key, const char *note, int repeat,
    struct cmd_list *cmdlist)
{
	struct key_table	*table;
	struct key_binding	*bd;
	char			*s;

	table = key_bindings_get_table(name, 1);
#ifdef HAVE_DESKTOP_KEYBOARD
	if (strcmp(name, "global") == 0)
		desktop_global_key_add(key & ~KEYC_MASK_FLAGS);
#endif

	bd = key_bindings_get(table, key & ~KEYC_MASK_FLAGS);
	if (cmdlist == NULL) {
		if (bd != NULL) {
			if (note != NULL) {
				free((void *)bd->note);
				bd->note = xstrdup(note);
			}
			if (repeat)
				bd->flags |= KEY_BINDING_REPEAT;
		}
		return;
	}
	if (bd != NULL) {
		RB_REMOVE(key_bindings, &table->key_bindings, bd);
		key_bindings_free(bd);
	}

	bd = xcalloc(1, sizeof *bd);
	bd->key = (key & ~KEYC_MASK_FLAGS);
	if (note != NULL)
		bd->note = xstrdup(note);
	RB_INSERT(key_bindings, &table->key_bindings, bd);

	if (repeat)
		bd->flags |= KEY_BINDING_REPEAT;
	bd->cmdlist = cmdlist;

	s = cmd_list_print(bd->cmdlist, 0);
	log_debug("%s: %#llx %s = %s", __func__, bd->key,
	    key_string_lookup_key(bd->key, 1), s);
	free(s);
}

void
key_bindings_remove(const char *name, key_code key)
{
	struct key_table	*table;
	struct key_binding	*bd;

	table = key_bindings_get_table(name, 0);
	if (table == NULL)
		return;

	bd = key_bindings_get(table, key & ~KEYC_MASK_FLAGS);
	if (bd == NULL)
		return;

	log_debug("%s: %#llx %s", __func__, bd->key,
	    key_string_lookup_key(bd->key, 1));

	RB_REMOVE(key_bindings, &table->key_bindings, bd);
	key_bindings_free(bd);
#ifdef HAVE_DESKTOP_KEYBOARD
	if (strcmp(name, "global") == 0)
		desktop_global_key_remove(key & ~KEYC_MASK_FLAGS);
#endif

	if (RB_EMPTY(&table->key_bindings) &&
	    RB_EMPTY(&table->default_key_bindings)) {
		RB_REMOVE(key_tables, &key_tables, table);
		key_bindings_unref_table(table);
	}
}

void
key_bindings_reset(const char *name, key_code key)
{
	struct key_table	*table;
	struct key_binding	*bd, *dd;

	table = key_bindings_get_table(name, 0);
	if (table == NULL)
		return;

	bd = key_bindings_get(table, key & ~KEYC_MASK_FLAGS);
	if (bd == NULL)
		return;

	dd = key_bindings_get_default(table, bd->key);
	if (dd == NULL) {
		key_bindings_remove(name, bd->key);
		return;
	}

	cmd_list_free(bd->cmdlist);
	bd->cmdlist = dd->cmdlist;
	bd->cmdlist->references++;

	free((void *)bd->note);
	if (dd->note != NULL)
		bd->note = xstrdup(dd->note);
	else
		bd->note = NULL;
	bd->flags = dd->flags;
}

void
key_bindings_remove_table(const char *name)
{
	struct key_table	*table;
	struct client		*c;

	table = key_bindings_get_table(name, 0);
	if (table != NULL) {
		RB_REMOVE(key_tables, &key_tables, table);
		TAILQ_FOREACH(c, &clients, entry) {
			if (c->keytable == table)
				server_client_set_key_table(c, NULL);
		}
		key_bindings_unref_table(table);
	}
}

void
key_bindings_reset_table(const char *name)
{
	struct key_table	*table;
	struct key_binding	*bd, *bd1;

	table = key_bindings_get_table(name, 0);
	if (table == NULL)
		return;
	if (RB_EMPTY(&table->default_key_bindings)) {
		key_bindings_remove_table(name);
		return;
	}
	RB_FOREACH_SAFE(bd, key_bindings, &table->key_bindings, bd1)
		key_bindings_reset(name, bd->key);
}

static enum cmd_retval
key_bindings_init_done(__unused struct cmdq_item *item, __unused void *data)
{
	struct key_table	*table;
	struct key_binding	*bd, *new_bd;

	RB_FOREACH(table, key_tables, &key_tables) {
		RB_FOREACH(bd, key_bindings, &table->key_bindings) {
			new_bd = xcalloc(1, sizeof *bd);
			new_bd->key = bd->key;
			if (bd->note != NULL)
				new_bd->note = xstrdup(bd->note);
			new_bd->flags = bd->flags;
			new_bd->cmdlist = bd->cmdlist;
			new_bd->cmdlist->references++;
			RB_INSERT(key_bindings, &table->default_key_bindings,
			    new_bd);
		}
	}
#ifdef HAVE_SERVER_UPGRADE
	options_upgrade_baseline();
#endif
	return (CMD_RETURN_NORMAL);
}

/* This build's default key bindings, as commands. */
static const char *const key_bindings_defaults[] = {
	/* Prefix keys. */
	"key bind -N 'Send the prefix key' C-b { pane send-prefix }",
	"key bind -N 'Rotate through the panes' C-o { tab rotate }",
	"key bind -N 'Suspend the current client' C-z { client suspend }",
	"key bind -N 'Select next layout' Space { layout next }",
	"key bind -N 'Break pane to a new window' ! { pane break }",
	"key bind -N 'Split window vertically' '\"' { pane split }",
	"key bind -N 'List all paste buffers' '#' { buffer list }",
	"key bind -N 'Rename current session' '$' { command prompt -I'#S' { session rename -- '%%' } }",
	"key bind -N 'Split window horizontally' % { pane split -h }",
	"key bind -N 'Close current window' & { command confirm -p\"tab close #W? (y/n)\" \"tab close\" }",
	"key bind -N 'Prompt for window index to select' \"'\" { command prompt -T window-target -pindex { tab select -t ':%%' } }",
	"key bind -N 'Switch to previous client' ( { client switch -p }",
	"key bind -N 'Switch to next client' ) { client switch -n }",
	"key bind -N 'Rename current window' , { command prompt -I'#W' { tab rename -- '%%' } }",
	"key bind -N 'Delete the most recent paste buffer' - { buffer delete }",
	"key bind -N 'Move the current window' . { command prompt -T target { tab move -t '%%' } }",
	"key bind -N 'Describe key binding' '/' { command prompt -kpkey  { key list -1N '%%' } }",
	"key bind -N 'Select window 0' 0 { tab select -t:=0 }",
	"key bind -N 'Select window 1' 1 { tab select -t:=1 }",
	"key bind -N 'Select window 2' 2 { tab select -t:=2 }",
	"key bind -N 'Select window 3' 3 { tab select -t:=3 }",
	"key bind -N 'Select window 4' 4 { tab select -t:=4 }",
	"key bind -N 'Select window 5' 5 { tab select -t:=5 }",
	"key bind -N 'Select window 6' 6 { tab select -t:=6 }",
	"key bind -N 'Select window 7' 7 { tab select -t:=7 }",
	"key bind -N 'Select window 8' 8 { tab select -t:=8 }",
	"key bind -N 'Select window 9' 9 { tab select -t:=9 }",
	"key bind -N 'Prompt for a command' : { command prompt }",
	"key bind -N 'Move to the previously active pane' \\; { pane last }",
	"key bind -N 'Choose a paste buffer from a list' = { buffer choose -Z }",
	"key bind -N 'List key bindings' ? { key list -N }",
	"key bind -N 'Choose and detach a client from a list' D { client choose -Z }",
	"key bind -N 'Spread panes out evenly' E { layout select -E }",
	"key bind -N 'Switch to the last client' L { client switch -l }",
	"key bind -N 'Clear the marked pane' M { pane select -M }",
	"key bind -N 'Enter copy mode' [ { pane copy-mode }",
	"key bind -N 'Paste the most recent paste buffer' ] { buffer paste -p }",
	"key bind -N 'Create a new window' c { tab new }",
	"key bind -N 'Detach the current client' d { client detach }",
	"key bind -N 'Search for a pane' f { command prompt { tab find -Z -- '%%' } }",
	"key bind -N 'Display window information' i { message show }",
	"key bind -N 'Select the previously current window' l { tab last }",
	"key bind -N 'Toggle the marked pane' m { pane select -m }",
	"key bind -N 'Select the next window' n { tab next }",
	"key bind -N 'Select the next pane' o { pane select -t:.+ }",
	"key bind -N 'Customize options' C { option customize -Z }",
	"key bind -N 'Select the previous window' p { tab previous }",
	"key bind -N 'Display pane numbers' q { pane display }",
	"key bind -N 'Redraw the current client' r { client refresh }",
	"key bind -N 'Choose a session from a list' s { session choose -Zs }",
	"key bind -N 'Show a clock' t { pane clock }",
	"key bind -N 'Choose a window from a list' w { session choose -Zw }",
	"key bind -N 'Close the active pane' x { command confirm -p\"pane close #P? (y/n)\" \"pane close\" }",
	"key bind -N 'Zoom the active pane' z { pane resize -Z }",
	"key bind -N 'Swap the active pane with the pane above' '{' { pane swap -U }",
	"key bind -N 'Swap the active pane with the pane below' '}' { pane swap -D }",
	"key bind -N 'Show messages' '~' { message list }",
	"key bind -N 'Enter copy mode and scroll up' PPage { pane copy-mode -u }",
	"key bind -N 'Select the pane above the active pane' -r Up { pane select -U }",
	"key bind -N 'Select the pane below the active pane' -r Down { pane select -D }",
	"key bind -N 'Select the pane to the left of the active pane' -r Left { pane select -L }",
	"key bind -N 'Select the pane to the right of the active pane' -r Right { pane select -R }",
	"key bind -N 'Set the even-horizontal layout' M-1 { layout select even-horizontal }",
	"key bind -N 'Set the even-vertical layout' M-2 { layout select even-vertical }",
	"key bind -N 'Set the main-horizontal layout' M-3 { layout select main-horizontal }",
	"key bind -N 'Set the main-vertical layout' M-4 { layout select main-vertical }",
	"key bind -N 'Select the tiled layout' M-5 { layout select tiled }",
	"key bind -N 'Set the main-horizontal-mirrored layout' M-6 { layout select main-horizontal-mirrored }",
	"key bind -N 'Set the main-vertical-mirrored layout' M-7 { layout select main-vertical-mirrored }",
	"key bind -N 'Select the next window with an alert' M-n { tab next -a }",
	"key bind -N 'Rotate through the panes in reverse' M-o { tab rotate -D }",
	"key bind -N 'Select the previous window with an alert' M-p { tab previous -a }",
	"key bind -N 'Move the visible part of the window up' -r S-Up { client refresh -U 10 }",
	"key bind -N 'Move the visible part of the window down' -r S-Down { client refresh -D 10 }",
	"key bind -N 'Move the visible part of the window left' -r S-Left { client refresh -L 10 }",
	"key bind -N 'Move the visible part of the window right' -r S-Right { client refresh -R 10 }",
	"key bind -N 'Reset so the visible part of the window follows the cursor' -r DC { client refresh -c }",
	"key bind -N 'Resize the pane up by 5' -r M-Up { pane resize -U 5 }",
	"key bind -N 'Resize the pane down by 5' -r M-Down { pane resize -D 5 }",
	"key bind -N 'Resize the pane left by 5' -r M-Left { pane resize -L 5 }",
	"key bind -N 'Resize the pane right by 5' -r M-Right { pane resize -R 5 }",
	"key bind -N 'Resize the pane up' -r C-Up { pane resize -U }",
	"key bind -N 'Resize the pane down' -r C-Down { pane resize -D }",
	"key bind -N 'Resize the pane left' -r C-Left { pane resize -L }",
	"key bind -N 'Resize the pane right' -r C-Right { pane resize -R }",

	/* Menu keys */
	"key bind -N 'Display window menu' < { menu open -xW -yW -T '#[align=centre]#{tab_index}:#{tab_name}' " DEFAULT_WINDOW_MENU " }",
	"key bind -N 'Display pane menu' > { menu open -xP -yP -T '#[align=centre]#{pane_index} (#{pane_id})' " DEFAULT_PANE_MENU " }",

	/* Mouse button 1 down on pane. */
	"key bind -n MouseDown1Pane { pane select -t=; pane send-keys -M }",
	/*
	 * Ctrl+click goes to a program that takes the mouse, which opens
	 * things on it as a link opens on Ctrl+click; elsewhere it still swaps
	 * panes (ATC-241).
	 */
	"key bind -n C-MouseDown1Pane { shell if -F '#{mouse_any_flag}' { pane select -t=; pane send-keys -M } { pane swap -s@ } }",

	/* Mouse button 1 drag on pane. */
	"key bind -n MouseDrag1Pane { shell if -F '#{||:#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { pane copy-mode -M } }",

	/* Mouse wheel up on pane. */
	"key bind -n WheelUpPane { shell if -F '#{||:#{alternate_on},#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { pane copy-mode -e } }",

	/* Mouse button 2 down on pane. */
	"key bind -n MouseDown2Pane { pane select -t=; shell if -F '#{||:#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { buffer paste -p } }",

	/* Mouse button 1 double click on pane. */
	"key bind -n DoubleClick1Pane { pane select -t=; shell if -F '#{||:#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { pane copy-mode -H; pane send-keys -X select-word; shell run -d0.3; pane send-keys -X copy-pipe-and-cancel } }",

	/* Mouse button 1 triple click on pane. */
	"key bind -n TripleClick1Pane { pane select -t=; shell if -F '#{||:#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { pane copy-mode -H; pane send-keys -X select-line; shell run -d0.3; pane send-keys -X copy-pipe-and-cancel } }",

	/* Mouse button 1 drag on border. */
	"key bind -n MouseDrag1Border { pane resize -M }",

	/* Mouse button 1 down on status line. */
	"key bind -n MouseDown1Status { client switch -t= }",
	"key bind -n C-MouseDown1Status { tab swap -t@ }",

	/* Mouse wheel down on status line. */
	"key bind -n WheelDownStatus { tab next }",

	/* Mouse wheel up on status line. */
	"key bind -n WheelUpStatus { tab previous }",

	/* Mouse button 3 down on status left. */
	"key bind -n MouseDown3StatusLeft { menu open -t= -xM -yW -T '#[align=centre]#{session_name}' " DEFAULT_SESSION_MENU " }",
	"key bind -n M-MouseDown3StatusLeft { menu open -t= -xM -yW -T '#[align=centre]#{session_name}' " DEFAULT_SESSION_MENU " }",

	/* Mouse button 3 down on status line. */
	"key bind -n MouseDown3Status { menu open -t= -xW -yW -T '#[align=centre]#{tab_index}:#{tab_name}' " DEFAULT_WINDOW_MENU "}",
	"key bind -n M-MouseDown3Status { menu open -t= -xW -yW -T '#[align=centre]#{tab_index}:#{tab_name}' " DEFAULT_WINDOW_MENU "}",

	/* Mouse button 3 down on pane. */
	"key bind -n MouseDown3Pane { shell if -Ft= '#{||:#{mouse_any_flag},#{&&:#{pane_in_mode},#{?#{m/r:(copy|view)-mode,#{pane_mode}},0,1}}}' { pane select -t=; pane send-keys -M } { menu open -t= -xM -yM -T '#[align=centre]#{pane_index} (#{pane_id})' " DEFAULT_PANE_MENU " } }",
	"key bind -n M-MouseDown3Pane { menu open -t= -xM -yM -T '#[align=centre]#{pane_index} (#{pane_id})' " DEFAULT_PANE_MENU " }",

	/* Mouse on scrollbar. */
	"key bind -n MouseDown1ScrollbarUp { shell if -Ft= '#{pane_in_mode}' { pane send-keys -X page-up } {pane copy-mode -u } }",
	"key bind -n MouseDown1ScrollbarDown { shell if -Ft= '#{pane_in_mode}' { pane send-keys -X page-down } {pane copy-mode -d } }",
	"key bind -n MouseDrag1ScrollbarSlider { shell if -Ft= '#{pane_in_mode}' { pane send-keys -X scroll-to-mouse } { pane copy-mode -S } }",

	/* Copy mode (emacs) keys. */
	"key bind -Tcopy-mode C-Space { pane send-keys -X begin-selection }",
	"key bind -Tcopy-mode C-a { pane send-keys -X start-of-line }",
	"key bind -Tcopy-mode C-c { pane send-keys -X cancel }",
	"key bind -Tcopy-mode C-e { pane send-keys -X end-of-line }",
	"key bind -Tcopy-mode C-f { pane send-keys -X cursor-right }",
	"key bind -Tcopy-mode C-b { pane send-keys -X cursor-left }",
	"key bind -Tcopy-mode C-g { pane send-keys -X clear-selection }",
	"key bind -Tcopy-mode C-k { pane send-keys -X copy-pipe-end-of-line-and-cancel }",
	"key bind -Tcopy-mode C-l { pane send-keys -X cursor-centre-vertical }",
	"key bind -Tcopy-mode M-l { pane send-keys -X cursor-centre-horizontal }",
	"key bind -Tcopy-mode C-n { pane send-keys -X cursor-down }",
	"key bind -Tcopy-mode C-p { pane send-keys -X cursor-up }",
	"key bind -Tcopy-mode C-r { command prompt -T search -ip'(search up)' -I'#{pane_search_string}' { pane send-keys -X search-backward-incremental -- '%%' } }",
	"key bind -Tcopy-mode C-s { command prompt -T search -ip'(search down)' -I'#{pane_search_string}' { pane send-keys -X search-forward-incremental -- '%%' } }",
	"key bind -Tcopy-mode C-v { pane send-keys -X page-down }",
	"key bind -Tcopy-mode C-w { pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode Escape { pane send-keys -X cancel }",
	"key bind -Tcopy-mode Space { pane send-keys -X page-down }",
	"key bind -Tcopy-mode , { pane send-keys -X jump-reverse }",
	"key bind -Tcopy-mode \\; { pane send-keys -X jump-again }",
	"key bind -Tcopy-mode F { command prompt -1p'(jump backward)' { pane send-keys -X jump-backward -- '%%' } }",
	"key bind -Tcopy-mode N { pane send-keys -X search-reverse }",
	"key bind -Tcopy-mode P { pane send-keys -X toggle-position }",
	"key bind -Tcopy-mode R { pane send-keys -X rectangle-toggle }",
	"key bind -Tcopy-mode T { command prompt -1p'(jump to backward)' { pane send-keys -X jump-to-backward -- '%%' } }",
	"key bind -Tcopy-mode X { pane send-keys -X set-mark }",
	"key bind -Tcopy-mode f { command prompt -1p'(jump forward)' { pane send-keys -X jump-forward -- '%%' } }",
	"key bind -Tcopy-mode g { command prompt -p'(goto line)' { pane send-keys -X goto-line -- '%%' } }",
	"key bind -Tcopy-mode n { pane send-keys -X search-again }",
	"key bind -Tcopy-mode q { pane send-keys -X cancel }",
	"key bind -Tcopy-mode r { pane send-keys -X refresh-from-pane }",
	"key bind -Tcopy-mode t { command prompt -1p'(jump to forward)' { pane send-keys -X jump-to-forward -- '%%' } }",
	"key bind -Tcopy-mode Home { pane send-keys -X start-of-line }",
	"key bind -Tcopy-mode End { pane send-keys -X end-of-line }",
	"key bind -Tcopy-mode MouseDown1Pane pane select",
	"key bind -Tcopy-mode MouseDrag1Pane { pane select; pane send-keys -X begin-selection }",
	"key bind -Tcopy-mode MouseDragEnd1Pane { pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode WheelUpPane { pane select; pane send-keys -N5 -X scroll-up }",
	"key bind -Tcopy-mode WheelDownPane { pane select; pane send-keys -N5 -X scroll-down }",
	"key bind -Tcopy-mode DoubleClick1Pane { pane select; pane send-keys -X select-word; shell run -d0.3; pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode TripleClick1Pane { pane select; pane send-keys -X select-line; shell run -d0.3; pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode NPage { pane send-keys -X page-down }",
	"key bind -Tcopy-mode PPage { pane send-keys -X page-up }",
	"key bind -Tcopy-mode Up { pane send-keys -X cursor-up }",
	"key bind -Tcopy-mode Down { pane send-keys -X cursor-down }",
	"key bind -Tcopy-mode Left { pane send-keys -X cursor-left }",
	"key bind -Tcopy-mode Right { pane send-keys -X cursor-right }",
	"key bind -Tcopy-mode M-1 { command prompt -Np'(repeat)' -I1 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-2 { command prompt -Np'(repeat)' -I2 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-3 { command prompt -Np'(repeat)' -I3 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-4 { command prompt -Np'(repeat)' -I4 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-5 { command prompt -Np'(repeat)' -I5 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-6 { command prompt -Np'(repeat)' -I6 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-7 { command prompt -Np'(repeat)' -I7 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-8 { command prompt -Np'(repeat)' -I8 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-9 { command prompt -Np'(repeat)' -I9 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode M-< { pane send-keys -X history-top }",
	"key bind -Tcopy-mode M-> { pane send-keys -X history-bottom }",
	"key bind -Tcopy-mode M-R { pane send-keys -X top-line }",
	"key bind -Tcopy-mode M-b { pane send-keys -X previous-word }",
	"key bind -Tcopy-mode C-M-b { pane send-keys -X previous-matching-bracket }",
	"key bind -Tcopy-mode M-f { pane send-keys -X next-word-end }",
	"key bind -Tcopy-mode C-M-f { pane send-keys -X next-matching-bracket }",
	"key bind -Tcopy-mode M-m { pane send-keys -X back-to-indentation }",
	"key bind -Tcopy-mode M-r { pane send-keys -X middle-line }",
	"key bind -Tcopy-mode M-v { pane send-keys -X page-up }",
	"key bind -Tcopy-mode M-w { pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode M-x { pane send-keys -X jump-to-mark }",
	"key bind -Tcopy-mode 'M-{' { pane send-keys -X previous-paragraph }",
	"key bind -Tcopy-mode 'M-}' { pane send-keys -X next-paragraph }",
	"key bind -Tcopy-mode M-Up { pane send-keys -X halfpage-up }",
	"key bind -Tcopy-mode M-Down { pane send-keys -X halfpage-down }",
	"key bind -Tcopy-mode C-Up { pane send-keys -X scroll-up }",
	"key bind -Tcopy-mode C-Down { pane send-keys -X scroll-down }",

	/* Copy mode (vi) keys. */
	"key bind -Tcopy-mode-vi '#' { pane send-keys -FX search-backward -- '#{copy_cursor_word}' }",
	"key bind -Tcopy-mode-vi * { pane send-keys -FX search-forward -- '#{copy_cursor_word}' }",
	"key bind -Tcopy-mode-vi C-c { pane send-keys -X cancel }",
	"key bind -Tcopy-mode-vi C-d { pane send-keys -X halfpage-down }",
	"key bind -Tcopy-mode-vi C-e { pane send-keys -X scroll-down }",
	"key bind -Tcopy-mode-vi C-b { pane send-keys -X page-up }",
	"key bind -Tcopy-mode-vi C-f { pane send-keys -X page-down }",
	"key bind -Tcopy-mode-vi C-h { pane send-keys -X cursor-left }",
	"key bind -Tcopy-mode-vi C-j { pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode-vi Enter { pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode-vi C-u { pane send-keys -X halfpage-up }",
	"key bind -Tcopy-mode-vi C-v { pane send-keys -X rectangle-toggle }",
	"key bind -Tcopy-mode-vi C-y { pane send-keys -X scroll-up }",
	"key bind -Tcopy-mode-vi Escape { pane send-keys -X clear-selection }",
	"key bind -Tcopy-mode-vi Space { pane send-keys -X begin-selection }",
	"key bind -Tcopy-mode-vi '$' { pane send-keys -X end-of-line }",
	"key bind -Tcopy-mode-vi , { pane send-keys -X jump-reverse }",
	"key bind -Tcopy-mode-vi / { command prompt -T search -p'(search down)' { pane send-keys -X search-forward -- '%%' } }",
	"key bind -Tcopy-mode-vi 0 { pane send-keys -X start-of-line }",
	"key bind -Tcopy-mode-vi 1 { command prompt -Np'(repeat)' -I1 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 2 { command prompt -Np'(repeat)' -I2 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 3 { command prompt -Np'(repeat)' -I3 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 4 { command prompt -Np'(repeat)' -I4 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 5 { command prompt -Np'(repeat)' -I5 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 6 { command prompt -Np'(repeat)' -I6 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 7 { command prompt -Np'(repeat)' -I7 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 8 { command prompt -Np'(repeat)' -I8 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi 9 { command prompt -Np'(repeat)' -I9 { pane send-keys -N '%%' } }",
	"key bind -Tcopy-mode-vi : { command prompt -p'(goto line)' { pane send-keys -X goto-line -- '%%' } }",
	"key bind -Tcopy-mode-vi \\; { pane send-keys -X jump-again }",
	"key bind -Tcopy-mode-vi ? { command prompt -T search -p'(search up)' { pane send-keys -X search-backward -- '%%' } }",
	"key bind -Tcopy-mode-vi A { pane send-keys -X append-selection-and-cancel }",
	"key bind -Tcopy-mode-vi B { pane send-keys -X previous-space }",
	"key bind -Tcopy-mode-vi D { pane send-keys -X copy-pipe-end-of-line-and-cancel }",
	"key bind -Tcopy-mode-vi E { pane send-keys -X next-space-end }",
	"key bind -Tcopy-mode-vi F { command prompt -1p'(jump backward)' { pane send-keys -X jump-backward -- '%%' } }",
	"key bind -Tcopy-mode-vi G { pane send-keys -X history-bottom }",
	"key bind -Tcopy-mode-vi H { pane send-keys -X top-line }",
	"key bind -Tcopy-mode-vi J { pane send-keys -X scroll-down }",
	"key bind -Tcopy-mode-vi K { pane send-keys -X scroll-up }",
	"key bind -Tcopy-mode-vi L { pane send-keys -X bottom-line }",
	"key bind -Tcopy-mode-vi M { pane send-keys -X middle-line }",
	"key bind -Tcopy-mode-vi N { pane send-keys -X search-reverse }",
	"key bind -Tcopy-mode-vi P { pane send-keys -X toggle-position }",
	"key bind -Tcopy-mode-vi T { command prompt -1p'(jump to backward)' { pane send-keys -X jump-to-backward -- '%%' } }",
	"key bind -Tcopy-mode-vi V { pane send-keys -X select-line }",
	"key bind -Tcopy-mode-vi W { pane send-keys -X next-space }",
	"key bind -Tcopy-mode-vi X { pane send-keys -X set-mark }",
	"key bind -Tcopy-mode-vi ^ { pane send-keys -X back-to-indentation }",
	"key bind -Tcopy-mode-vi b { pane send-keys -X previous-word }",
	"key bind -Tcopy-mode-vi e { pane send-keys -X next-word-end }",
	"key bind -Tcopy-mode-vi f { command prompt -1p'(jump forward)' { pane send-keys -X jump-forward -- '%%' } }",
	"key bind -Tcopy-mode-vi g { pane send-keys -X history-top }",
	"key bind -Tcopy-mode-vi h { pane send-keys -X cursor-left }",
	"key bind -Tcopy-mode-vi j { pane send-keys -X cursor-down }",
	"key bind -Tcopy-mode-vi k { pane send-keys -X cursor-up }",
	"key bind -Tcopy-mode-vi z { pane send-keys -X scroll-middle }",
	"key bind -Tcopy-mode-vi l { pane send-keys -X cursor-right }",
	"key bind -Tcopy-mode-vi n { pane send-keys -X search-again }",
	"key bind -Tcopy-mode-vi o { pane send-keys -X other-end }",
	"key bind -Tcopy-mode-vi q { pane send-keys -X cancel }",
	"key bind -Tcopy-mode-vi r { pane send-keys -X refresh-from-pane }",
	"key bind -Tcopy-mode-vi t { command prompt -1p'(jump to forward)' { pane send-keys -X jump-to-forward -- '%%' } }",
	"key bind -Tcopy-mode-vi v { pane send-keys -X rectangle-toggle }",
	"key bind -Tcopy-mode-vi w { pane send-keys -X next-word }",
	"key bind -Tcopy-mode-vi '{' { pane send-keys -X previous-paragraph }",
	"key bind -Tcopy-mode-vi '}' { pane send-keys -X next-paragraph }",
	"key bind -Tcopy-mode-vi % { pane send-keys -X next-matching-bracket }",
	"key bind -Tcopy-mode-vi Home { pane send-keys -X start-of-line }",
	"key bind -Tcopy-mode-vi End { pane send-keys -X end-of-line }",
	"key bind -Tcopy-mode-vi MouseDown1Pane { pane select }",
	"key bind -Tcopy-mode-vi MouseDrag1Pane { pane select; pane send-keys -X begin-selection }",
	"key bind -Tcopy-mode-vi MouseDragEnd1Pane { pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode-vi WheelUpPane { pane select; pane send-keys -N5 -X scroll-up }",
	"key bind -Tcopy-mode-vi WheelDownPane { pane select; pane send-keys -N5 -X scroll-down }",
	"key bind -Tcopy-mode-vi DoubleClick1Pane { pane select; pane send-keys -X select-word; shell run -d0.3; pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode-vi TripleClick1Pane { pane select; pane send-keys -X select-line; shell run -d0.3; pane send-keys -X copy-pipe-and-cancel }",
	"key bind -Tcopy-mode-vi BSpace { pane send-keys -X cursor-left }",
	"key bind -Tcopy-mode-vi NPage { pane send-keys -X page-down }",
	"key bind -Tcopy-mode-vi PPage { pane send-keys -X page-up }",
	"key bind -Tcopy-mode-vi Up { pane send-keys -X cursor-up }",
	"key bind -Tcopy-mode-vi Down { pane send-keys -X cursor-down }",
	"key bind -Tcopy-mode-vi Left { pane send-keys -X cursor-left }",
	"key bind -Tcopy-mode-vi Right { pane send-keys -X cursor-right }",
	"key bind -Tcopy-mode-vi M-x { pane send-keys -X jump-to-mark }",
	"key bind -Tcopy-mode-vi C-Up { pane send-keys -X scroll-up }",
	"key bind -Tcopy-mode-vi C-Down { pane send-keys -X scroll-down }",
};

/* The idx'th default binding's command text, or NULL past the last. */
const char *
key_bindings_default_text(u_int idx)
{
	if (idx >= nitems(key_bindings_defaults))
		return (NULL);
	return (key_bindings_defaults[idx]);
}

void
key_bindings_init(void)
{
	u_int			 i;
	struct cmd_parse_result	*pr;

	for (i = 0; i < nitems(key_bindings_defaults); i++) {
		pr = cmd_parse_from_string(key_bindings_defaults[i], NULL);
		if (pr->status != CMD_PARSE_SUCCESS) {
			log_debug("%s", pr->error);
			fatalx("bad default key: %s", key_bindings_defaults[i]);
		}
		cmdq_append(NULL, cmdq_get_command(pr->cmdlist, NULL));
		cmd_list_free(pr->cmdlist);
	}
	event_raise_text(EVENT_DEFAULTS, NULL);
	cmdq_append(NULL, cmdq_get_callback(key_bindings_init_done, NULL));
	/*
	 * A build upgrade-server starts runs these bindings before it reads the
	 * old build's state, and queues what comes after once it has
	 * (server_upgrade_restore): run before, the starts ran with none of the
	 * options that say they already ran.
	 */
	if (getenv("TMUX_UPGRADE") == NULL)
		event_raise_text(EVENT_DEFAULTS_LATE, NULL);
}

static enum cmd_retval
key_bindings_read_only(struct cmdq_item *item, __unused void *data)
{
	cmdq_error(item, "client is read-only");
	return (CMD_RETURN_ERROR);
}

static struct cmdq_item *
key_bindings_dispatch_formats(struct key_binding *bd, struct cmdq_item *item,
    struct client *c, struct key_event *event, struct cmd_find_state *fs,
    struct format_tree *formats, int server_queue)
{
	struct cmdq_item	*new_item;
	struct cmdq_state	*new_state;
	int			 readonly, flags = 0;

	if (c == NULL || (~c->flags & CLIENT_READONLY))
		readonly = 1;
	else
		readonly = cmd_list_all_have(bd->cmdlist, CMD_READONLY);
	if (!readonly)
		new_item = cmdq_get_callback(key_bindings_read_only, NULL);
	else {
		if (bd->flags & KEY_BINDING_REPEAT)
			flags |= CMDQ_STATE_REPEAT;
		new_state = cmdq_new_state(fs, event, flags);
		if (formats != NULL)
			cmdq_add_formats(new_state, formats);
		new_item = cmdq_get_command(bd->cmdlist, new_state);
		cmdq_free_state(new_state);
	}
	if (item != NULL)
		new_item = cmdq_insert_after(item, new_item);
	else if (server_queue)
		new_item = cmdq_append_server(c, new_item);
	else
		new_item = cmdq_append(c, new_item);
	return (new_item);
}

struct cmdq_item *
key_bindings_dispatch(struct key_binding *bd, struct cmdq_item *item,
    struct client *c, struct key_event *event, struct cmd_find_state *fs)
{
	return (key_bindings_dispatch_formats(bd, item, c, event, fs, NULL, 0));
}

/*
 * Run a key from the global table, pressed anywhere on the desktop, for the
 * most recently active client. With no client, the key runs from the
 * global-no-client table instead, if bound there.
 *
 * foreground is the process owning the window that was in the foreground when
 * the key was pressed (0 for none), or -1 where the platform doesn't say. On
 * Windows the binding gets global_key_terminal_foreground: 1 if the client
 * runs under that process, so its terminal had the focus. On Linux it is 1 if
 * the client's terminal last reported the focus (focus-events).
 *
 * The key isn't typed into the client, so while the client shows a menu or
 * popup, which may hold its queue until it closes, the binding runs from the
 * server's queue instead of waiting behind it (TMUX-223). A menu the binding
 * opens then finds one already open and does nothing.
 */
void
key_bindings_global(key_code key, pid_t foreground)
{
	struct key_table	*table;
	struct key_binding	*bd;
	struct client		*c;
	struct key_event	 event = { .key = key };
	struct format_tree	*ft = NULL;

	if ((table = key_bindings_get_table("global", 0)) == NULL)
		return;
	if ((bd = key_bindings_get(table, key)) == NULL)
		return;
	if ((c = cmd_find_best_client(NULL)) == NULL) {
		table = key_bindings_get_table("global-no-client", 0);
		if (table != NULL && (bd = key_bindings_get(table, key)) != NULL)
			key_bindings_dispatch(bd, NULL, NULL, &event, NULL);
		return;
	}
#ifdef _WIN32
	if (foreground != -1) {
		ft = format_create(NULL, NULL, FORMAT_NONE, 0);
		format_add(ft, "global_key_terminal_foreground", "%d",
		    win32_pid_same_job(c->pid, foreground));
	}
#elif defined(__linux__)
	(void)foreground;
	ft = format_create(NULL, NULL, FORMAT_NONE, 0);
	format_add(ft, "global_key_terminal_foreground", "%d",
	    (c->flags & CLIENT_FOCUSED) != 0);
#else
	(void)foreground;
#endif
	key_bindings_dispatch_formats(bd, NULL, c, &event, NULL, ft,
	    c->overlay_draw != NULL);
	if (ft != NULL)
		format_free(ft);
}

/* A launched terminal has attached: deliver its requested key once. */
void
key_bindings_client_attached(struct client *c)
{
	struct options_entry *o;
	struct key_table *table;
	struct key_binding *bd;
	struct key_event event = { 0 };

	if (c->flags & CLIENT_CONTROL)
		return;
	o = options_get_only(global_s_options, "@start-program-key");
	if (o == NULL)
		return;
	event.key = key_string_lookup_string(options_get_string(global_s_options,
	    "@start-program-key"));
	options_remove_or_default(o, -1, NULL);
	table = key_bindings_get_table("root", 0);
	if (table != NULL && (bd = key_bindings_get(table, event.key)) != NULL)
		key_bindings_dispatch(bd, NULL, c, &event, NULL);
}
