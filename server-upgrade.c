#include <sys/types.h>
#ifndef _WIN32
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#endif

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

#ifdef HAVE_SERVER_UPGRADE

/*
 * Upgrading a running server to another build without restarting anything in
 * it. The server waits until nothing is in flight, stops reading its panes'
 * consoles (parsing what was already read), starts the new build and hands it
 * every console, pipe, process and socket together with its sessions, windows,
 * screens, options, key bindings and buffers. The new build rebuilds all of it
 * without touching any of them and says so; only then does this server exit,
 * and only then does the new one start reading. If anything fails before that,
 * this server carries on as it was.
 */

#define UPGRADE_MAGIC "tmux-upgrade"
#define UPGRADE_VERSION 5
#define UPGRADE_ACK_TIMEOUT 30000
#define UPGRADE_FLUSH_TIMEOUT 5000

int			 server_upgrading;
static char		*upgrade_exe;
static char		*upgrade_status;
static struct event	 upgrade_timer;
/* Asked for, but the server was busy: tried again as its state changes. */
static int		 upgrade_waiting;
static uint32_t		 upgrade_version;
static int		 upgrade_old_keys;

#define UPGRADE_KEY(key) key,
#define UPGRADE_V1_MOUSE(name) \
	KEYC_ ## name ## _PANE, KEYC_ ## name ## _STATUS, \
	KEYC_ ## name ## _STATUS_LEFT, KEYC_ ## name ## _STATUS_RIGHT, \
	KEYC_ ## name ## _STATUS_DEFAULT, KEYC_ ## name ## _SCROLLBAR_UP, \
	KEYC_ ## name ## _SCROLLBAR_SLIDER, KEYC_ ## name ## _SCROLLBAR_DOWN, \
	KEYC_ ## name ## _BORDER,
#define UPGRADE_MOUSE(name) UPGRADE_V1_MOUSE(name)
static const key_code upgrade_v1_keys[] = {
#include "upgrade-v1-keys.h"
};
#undef UPGRADE_MOUSE
/*
 * The footer layout gave each mouse event a Footer key too. Footer keys are
 * gone (AGT-49): their places stay, as keys no binding is read for.
 */
#define UPGRADE_MOUSE(name) UPGRADE_V1_MOUSE(name) KEYC_UNKNOWN,
static const key_code upgrade_v1_footer_keys[] = {
#include "upgrade-v1-keys.h"
};
#undef UPGRADE_MOUSE
#undef UPGRADE_V1_MOUSE
#undef UPGRADE_KEY

static void	upgrade_timer_callback(int, short, void *);

#ifdef _WIN32
typedef HANDLE upgrade_child;
#else
/*
 * On Linux and macOS the new build is started from this process and inherits every
 * descriptor handed over at the same number; these are the ones to keep open
 * across its exec.
 */
typedef int upgrade_child;
static int	*upgrade_fds;
static u_int	 upgrade_nfds;

static void
upgrade_keep_fd(int fd)
{
	upgrade_fds = xreallocarray(upgrade_fds, upgrade_nfds + 1,
	    sizeof *upgrade_fds);
	upgrade_fds[upgrade_nfds++] = fd;
}
#endif

static void printflike(1, 2)
upgrade_set_status(const char *fmt, ...)
{
	va_list	ap;

	free(upgrade_status);
	va_start(ap, fmt);
	xvasprintf(&upgrade_status, fmt, ap);
	va_end(ap);
	log_debug("upgrade: %s", upgrade_status);
}

/*
 * A step of the hand-over, in the world's log as it starts: a hand-over that
 * doesn't finish says which step it is on and what it waits for, the old build
 * ("hands over", with the new build's pid) and the new one ("takes over")
 * alike, so a stall is never silent (TMUX-292).
 */
static void
upgrade_step(const char *side, const char *step, long pid)
{
	char	text[32];

	if (pid > 0) {
		xsnprintf(text, sizeof text, "%ld", pid);
		log_event(side, "step", step, "new_pid", text, (char *)NULL);
	} else
		log_event(side, "step", step, (char *)NULL);
}

/* Writing and reading the stream. */

void
upw_u32(struct evbuffer *evb, uint32_t v)
{
	evbuffer_add(evb, &v, sizeof v);
}

void
upw_u64(struct evbuffer *evb, uint64_t v)
{
	evbuffer_add(evb, &v, sizeof v);
}

void
upw_data(struct evbuffer *evb, const void *data, size_t size)
{
	upw_u32(evb, (uint32_t)size);
	if (size != 0)
		evbuffer_add(evb, data, size);
}

void
upw_str(struct evbuffer *evb, const char *s)
{
	if (s == NULL)
		upw_u32(evb, UINT32_MAX);
	else
		upw_data(evb, s, strlen(s));
}

void
upw_obj(struct evbuffer *evb, struct evbuffer *obj)
{
	upw_u32(evb, (uint32_t)EVBUFFER_LENGTH(obj));
	evbuffer_add_buffer(evb, obj);
}

static const void *
upr_take(struct upgrade_reader *r, size_t size)
{
	const void	*p;

	if (r->error || size > r->left) {
		/* An object that ends early is read as zeroes. */
		if (!r->error && r->left == 0)
			return (NULL);
		r->error = 1;
		return (NULL);
	}
	p = r->p;
	r->p += size;
	r->left -= size;
	return (p);
}

uint32_t
upr_u32(struct upgrade_reader *r)
{
	const void	*p = upr_take(r, sizeof (uint32_t));
	uint32_t	 v = 0;

	if (p != NULL)
		memcpy(&v, p, sizeof v);
	return (v);
}

uint64_t
upr_u64(struct upgrade_reader *r)
{
	const void	*p = upr_take(r, sizeof (uint64_t));
	uint64_t	 v = 0;

	if (p != NULL)
		memcpy(&v, p, sizeof v);
	return (v);
}

const void *
upr_data(struct upgrade_reader *r, size_t *size)
{
	const void	*p;
	uint32_t	 n = upr_u32(r);

	if (n == UINT32_MAX)
		n = 0;
	p = upr_take(r, n);
	*size = (p == NULL) ? 0 : n;
	return (p == NULL ? "" : p);
}

char *
upr_str(struct upgrade_reader *r)
{
	const void	*p;
	uint32_t	 n;
	char		*s;

	if (r->left == 0)
		return (NULL);
	n = upr_u32(r);
	if (n == UINT32_MAX || r->error)
		return (NULL);
	if ((p = upr_take(r, n)) == NULL && n != 0)
		return (NULL);
	s = xmalloc((size_t)n + 1);
	if (n != 0)
		memcpy(s, p, n);
	s[n] = '\0';
	return (s);
}

void
upw_key(struct evbuffer *evb, key_code key)
{
	upw_str(evb, key_string_lookup_key(key, 0));
	upw_u64(evb, key & ~(KEYC_MASK_KEY|KEYC_MASK_MODIFIERS));
}

key_code
upgrade_legacy_key(key_code key)
{
	key_code value = key & KEYC_MASK_KEY;
	const key_code *keys;
	size_t count;

	if (upgrade_version != 1 || value < KEYC_BASE)
		return (key);
	if (upgrade_old_keys) {
		keys = upgrade_v1_keys;
		count = nitems(upgrade_v1_keys);
	} else {
		keys = upgrade_v1_footer_keys;
		count = nitems(upgrade_v1_footer_keys);
	}
	value -= KEYC_BASE;
	if (value >= count)
		return (key);
	return ((key & ~KEYC_MASK_KEY)|keys[value]);
}

/*
 * A key by its name. One this build has no key for, such as a Footer mouse
 * key the old build had (AGT-49), is KEYC_UNKNOWN, which the caller drops: a
 * key gone from this build is no reason to fail the upgrade.
 */
key_code
upr_key(struct upgrade_reader *r)
{
	key_code key, flags;
	char *name;

	if (upgrade_version == 1)
		return (upgrade_legacy_key(upr_u64(r)));
	name = upr_str(r);
	flags = upr_u64(r);
	if (name == NULL) {
		r->error = 1;
		return (KEYC_UNKNOWN);
	}
	key = key_string_lookup_string(name);
	if (key == KEYC_UNKNOWN) {
		log_debug("%s: no key %s in this build", __func__, name);
		free(name);
		return (KEYC_UNKNOWN);
	}
	free(name);
	return (key|flags);
}

void
upr_obj(struct upgrade_reader *r, struct upgrade_reader *obj)
{
	uint32_t	 n = upr_u32(r);
	const void	*p = upr_take(r, n);

	obj->p = p;
	obj->left = (p == NULL) ? 0 : n;
	obj->error = r->error;
}

void
upw_utf8(struct evbuffer *evb, const struct utf8_data *ud)
{
	upw_data(evb, ud->data, ud->size);
	upw_u32(evb, ud->width);
}

void
upr_utf8(struct upgrade_reader *r, struct utf8_data *ud)
{
	const void	*p;
	size_t		 size;

	memset(ud, 0, sizeof *ud);
	p = upr_data(r, &size);
	if (size > sizeof ud->data) {
		r->error = 1;
		size = 0;
	}
	memcpy(ud->data, p, size);
	ud->size = ud->have = (u_char)size;
	ud->width = (u_char)upr_u32(r);
}

/* A hyperlink is a table index here, so it goes by its URI and ID. */
void
upw_link(struct evbuffer *evb, struct hyperlinks *hl, u_int link)
{
	const char	*uri, *internal_id, *external_id;

	if (link == 0 || hl == NULL ||
	    !hyperlinks_get(hl, link, &uri, &internal_id, &external_id)) {
		upw_str(evb, NULL);
		upw_str(evb, NULL);
		return;
	}
	upw_str(evb, uri);
	upw_str(evb, internal_id);
}

u_int
upr_link(struct upgrade_reader *r, struct hyperlinks *hl)
{
	char	*uri = upr_str(r), *internal_id = upr_str(r);
	u_int	 link = 0;

	if (uri != NULL && hl != NULL)
		link = hyperlinks_put(hl, uri, internal_id);
	free(uri);
	free(internal_id);
	return (link);
}

void
upw_cell(struct evbuffer *evb, struct hyperlinks *hl,
    const struct grid_cell *gc)
{
	upw_utf8(evb, &gc->data);
	upw_u32(evb, gc->attr);
	upw_u32(evb, gc->flags);
	upw_u32(evb, gc->fg);
	upw_u32(evb, gc->bg);
	upw_u32(evb, gc->us);
	upw_link(evb, hl, gc->link);
}

void
upr_cell(struct upgrade_reader *r, struct hyperlinks *hl,
    struct grid_cell *gc)
{
	memset(gc, 0, sizeof *gc);
	upr_utf8(r, &gc->data);
	gc->attr = upr_u32(r);
	gc->flags = upr_u32(r);
	gc->fg = upr_u32(r);
	gc->bg = upr_u32(r);
	gc->us = upr_u32(r);
	gc->link = upr_link(r, hl);
}

static void
upw_time(struct evbuffer *evb, const struct timeval *tv)
{
	upw_u64(evb, (uint64_t)tv->tv_sec);
	upw_u64(evb, (uint64_t)tv->tv_usec);
}

static void
upr_time(struct upgrade_reader *r, struct timeval *tv)
{
	tv->tv_sec = (long)upr_u64(r);
	tv->tv_usec = (long)upr_u64(r);
}

/* Environments and key bindings. */

static void
upgrade_save_environ(struct evbuffer *evb, struct environ *env)
{
	struct evbuffer		*o = evbuffer_new();
	struct environ_entry	*envent;
	u_int			 n = 0;

	for (envent = environ_first(env); envent != NULL;
	    envent = environ_next(envent))
		n++;
	upw_u32(o, n);
	for (envent = environ_first(env); envent != NULL;
	    envent = environ_next(envent)) {
		upw_str(o, envent->name);
		upw_str(o, envent->value);
		upw_u32(o, envent->flags);
	}
	upw_obj(evb, o);
	evbuffer_free(o);
}

static void
upgrade_restore_environ(struct upgrade_reader *r, struct environ *env)
{
	struct upgrade_reader	 o;
	char			*name, *value;
	u_int			 n, i, flags;

	upr_obj(r, &o);
	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++) {
		name = upr_str(&o);
		value = upr_str(&o);
		flags = upr_u32(&o);
		if (name != NULL) {
			if (value == NULL)
				environ_clear(env, name);
			else
				environ_set(env, name, flags, "%s", value);
		}
		free(name);
		free(value);
	}
	if (o.error)
		r->error = 1;
}

/* Every table's bindings, or with defaults set this build's own defaults. */
static void
upgrade_save_key_tables(struct evbuffer *o, int defaults)
{
	struct key_table	*table;
	struct key_binding	*bd, *first;
	char			*s;
	u_int			 n;

	n = 0;
	for (table = key_bindings_first_table(); table != NULL;
	    table = key_bindings_next_table(table))
		n++;
	upw_u32(o, n);
	for (table = key_bindings_first_table(); table != NULL;
	    table = key_bindings_next_table(table)) {
		upw_str(o, table->name);
		first = defaults ? key_bindings_first_default(table) :
		    key_bindings_first(table);
		n = 0;
		for (bd = first; bd != NULL; bd = key_bindings_next(table, bd))
			n++;
		upw_u32(o, n);
		for (bd = first; bd != NULL; bd = key_bindings_next(table, bd)) {
			upw_key(o, bd->key);
			upw_str(o, bd->note);
			upw_u32(o, bd->flags);
			s = cmd_list_print(bd->cmdlist, 0);
			upw_str(o, s);
			free(s);
		}
	}
}

/*
 * The bindings, then this build's defaults, from which the next build tells
 * which bindings were never changed. Builds before TMUX-207 stop reading
 * before the defaults.
 */
static void
upgrade_save_keys(struct evbuffer *evb)
{
	struct evbuffer	*o = evbuffer_new();

	upgrade_save_key_tables(o, 0);
	upgrade_save_key_tables(o, 1);
	upw_obj(evb, o);
	evbuffer_free(o);
}

/* Version 1 predates named keys. The footer distinguishes its two layouts. */
static int
upgrade_legacy_has_footer(struct upgrade_reader *r)
{
	struct upgrade_reader copy = *r, o;
	char *name, *value;
	u_int n, i, kind, items, j;
	int found = 0;

	upr_obj(&copy, &o);
	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++) {
		name = upr_str(&o);
		if (name != NULL && strcmp(name, "status-footer") == 0)
			found = 1;
		free(name);
		kind = upr_u32(&o);
		if (kind == 1)
			upr_u64(&o);
		else if (kind == 3) {
			items = upr_u32(&o);
			for (j = 0; j < items && !o.error; j++) {
				upr_u32(&o);
				value = upr_str(&o);
				free(value);
			}
		} else {
			value = upr_str(&o);
			free(value);
		}
	}
	if (copy.error || o.error)
		r->error = 1;
	return (found);
}

/* A key binding as an upgrade carries it. */
struct upgrade_key {
	char		*table;
	key_code	 key;
	char		*note;
	u_int		 flags;
	char		*cmd;
};

static struct upgrade_key *
upgrade_read_key_tables(struct upgrade_reader *o, u_int *count)
{
	struct upgrade_key	*list = NULL, *k;
	char			*name;
	u_int			 ntables, n, i, j;

	*count = 0;
	ntables = upr_u32(o);
	for (i = 0; i < ntables && !o->error; i++) {
		name = upr_str(o);
		n = upr_u32(o);
		for (j = 0; j < n && !o->error; j++) {
			list = xreallocarray(list, *count + 1, sizeof *list);
			k = &list[(*count)++];
			k->table = (name == NULL) ? NULL : xstrdup(name);
			k->key = upr_key(o);
			k->note = upr_str(o);
			k->flags = upr_u32(o);
			k->cmd = upr_str(o);
			if ((k->key & KEYC_MASK_KEY) == KEYC_UNKNOWN) {
				/* A key this build no longer has. */
				free(k->table);
				k->table = NULL;
			}
		}
		free(name);
	}
	return (list);
}

static void
upgrade_free_key_tables(struct upgrade_key *list, u_int count)
{
	u_int	i;

	for (i = 0; i < count; i++) {
		free(list[i].table);
		free(list[i].note);
		free(list[i].cmd);
	}
	free(list);
}

static struct upgrade_key *
upgrade_find_key(struct upgrade_key *list, u_int count, const char *table,
    key_code key)
{
	u_int	i;

	for (i = 0; i < count; i++) {
		if (list[i].table != NULL && list[i].key == key &&
		    strcmp(list[i].table, table) == 0)
			return (&list[i]);
	}
	return (NULL);
}

static int
upgrade_same_string(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return (a == b);
	return (strcmp(a, b) == 0);
}

/* Is a saved binding the same as this build's default for its key? */
static int
upgrade_is_default(struct upgrade_key *k)
{
	struct key_table	*table;
	struct key_binding	*bd;
	char			*s;
	int			 same;

	if ((table = key_bindings_get_table(k->table, 0)) == NULL ||
	    (bd = key_bindings_get_default(table, k->key)) == NULL)
		return (0);
	s = cmd_list_print(bd->cmdlist, 0);
	same = (upgrade_same_string(s, k->cmd) &&
	    upgrade_same_string(bd->note, k->note) &&
	    (bd->flags & KEY_BINDING_REPEAT) ==
	    (k->flags & KEY_BINDING_REPEAT));
	free(s);
	return (same);
}

/*
 * Bind key to this build's default for it, if it has one.
 */
static void
upgrade_take_default(const char *name, key_code key)
{
	struct key_table	*table;
	struct key_binding	*dd;

	table = key_bindings_get_table(name, 0);
	if (table == NULL ||
	    (dd = key_bindings_get_default(table, key)) == NULL)
		return;
	dd->cmdlist->references++;
	key_bindings_add(name, dd->key, dd->note,
	    dd->flags & KEY_BINDING_REPEAT, dd->cmdlist);
}

/*
 * Take out every binding of this build's own, then put the old server's in.
 * One still as the old build's default becomes this build's default, or goes
 * if this build has none; so does one the same as this build's default, as a
 * setting built in after a configuration file had set it (TMUX-210). A default
 * new in this build is added unless the old server had it and it was unbound.
 */
static void
upgrade_restore_keys(struct upgrade_reader *r)
{
	struct upgrade_reader	 o;
	struct upgrade_key	*keys, *old = NULL, *k, *d;
	struct key_table	*table;
	struct key_binding	*bd;
	struct cmd_parse_result	*pr;
	struct cmd_parse_input	 pi;
	key_code		*own = NULL;
	u_int			 nkeys, nold = 0, n, i;
	int			 defaults, untouched;

	for (table = key_bindings_first_table(); table != NULL;
	    table = key_bindings_next_table(table)) {
		n = 0;
		for (bd = key_bindings_first(table); bd != NULL;
		    bd = key_bindings_next(table, bd)) {
			own = xreallocarray(own, n + 1, sizeof *own);
			own[n++] = bd->key;
		}
		for (i = 0; i < n; i++)
			key_bindings_remove(table->name, own[i]);
	}
	free(own);

	upr_obj(r, &o);
	keys = upgrade_read_key_tables(&o, &nkeys);
	defaults = (!o.error && o.left != 0);
	if (defaults)
		old = upgrade_read_key_tables(&o, &nold);

	for (i = 0; i < nkeys && !o.error; i++) {
		k = &keys[i];
		if (k->table == NULL || k->cmd == NULL)
			continue;
		if (defaults) {
			d = upgrade_find_key(old, nold, k->table, k->key);
			untouched = (d != NULL &&
			    upgrade_same_string(d->cmd, k->cmd) &&
			    upgrade_same_string(d->note, k->note) &&
			    (d->flags & KEY_BINDING_REPEAT) ==
			    (k->flags & KEY_BINDING_REPEAT));
		} else {
			untouched = key_bindings_legacy_default(k->table,
			    k->key, k->cmd);
		}
		/*
		 * A saved binding is commands the old server had already
		 * resolved: an alias that has since taken one of their names is
		 * not what it ran.
		 */
		memset(&pi, 0, sizeof pi);
		pi.flags = CMD_PARSE_NOALIAS;
		pr = cmd_parse_from_string(k->cmd, &pi);
		if (pr->status != CMD_PARSE_SUCCESS) {
			/*
			 * A command this build no longer has (display-panel,
			 * AGT-49): the old build's default for the key
			 * becomes this build's, as it would had it parsed.
			 */
			log_debug("%s: %s: %s", __func__, k->table, pr->error);
			free(pr->error);
			if (untouched)
				upgrade_take_default(k->table, k->key);
			continue;
		}
		key_bindings_add(k->table, k->key, k->note,
		    k->flags & KEY_BINDING_REPEAT, pr->cmdlist);
		if (!untouched)
			untouched = upgrade_is_default(k);
		if (untouched)
			key_bindings_reset(k->table, k->key);
	}

	for (table = key_bindings_first_table(); defaults && table != NULL;
	    table = key_bindings_next_table(table)) {
		for (bd = key_bindings_first_default(table); bd != NULL;
		    bd = key_bindings_next(table, bd)) {
			if (upgrade_find_key(keys, nkeys, table->name,
			    bd->key) != NULL ||
			    upgrade_find_key(old, nold, table->name,
			    bd->key) != NULL)
				continue;
			bd->cmdlist->references++;
			key_bindings_add(table->name, bd->key, bd->note,
			    bd->flags & KEY_BINDING_REPEAT, bd->cmdlist);
		}
	}

	upgrade_free_key_tables(keys, nkeys);
	upgrade_free_key_tables(old, nold);
	if (o.error)
		r->error = 1;
}

/* Windows, panes and screens. */

static void
upgrade_save_screen(struct evbuffer *evb, struct screen *s)
{
	struct evbuffer	*o = evbuffer_new();
#ifdef ENABLE_SIXEL
	struct evbuffer	*ids = evbuffer_new();
#endif

	upw_str(o, s->title);
	upw_str(o, s->path);
	grid_upgrade_save(o, s->grid, s->hyperlinks);
	upw_u32(o, s->saved_grid != NULL);
	if (s->saved_grid != NULL)
		grid_upgrade_save(o, s->saved_grid, s->hyperlinks);
	upw_u32(o, s->cx);
	upw_u32(o, s->cy);
	upw_u32(o, s->cstyle);
	upw_u32(o, s->default_cstyle);
	upw_u32(o, s->ccolour);
	upw_u32(o, s->default_ccolour);
	upw_u32(o, s->rupper);
	upw_u32(o, s->rlower);
	upw_u32(o, s->mode);
	upw_u32(o, s->default_mode);
	upw_u32(o, s->saved_cx);
	upw_u32(o, s->saved_cy);
	upw_cell(o, s->hyperlinks, &s->saved_cell);
	upw_u32(o, s->saved_flags);
	upw_data(o, s->tabs, bitstr_size(s->grid->sx));
#ifdef ENABLE_SIXEL
	image_upgrade_save(o, s, ids);
	image_upgrade_save_pixels(o, s);
	upw_obj(o, ids);
	evbuffer_free(ids);
#endif
	upw_obj(evb, o);
	evbuffer_free(o);
}

static void
upgrade_restore_screen(struct upgrade_reader *r, struct screen *s)
{
	struct upgrade_reader	 o;
	struct grid		*gd;
	char			*title, *path;
	const void		*tabs;
	size_t			 size;
#ifdef ENABLE_SIXEL
	struct image		**list = NULL;
	u_int			 n = 0;
#endif

	upr_obj(r, &o);
	title = upr_str(&o);
	path = upr_str(&o);
	if ((gd = grid_upgrade_restore(&o, s->hyperlinks)) == NULL) {
		free(title);
		free(path);
		r->error = 1;
		return;
	}
	grid_destroy(s->grid);
	s->grid = gd;
	if (upr_u32(&o)) {
		if ((gd = grid_upgrade_restore(&o, s->hyperlinks)) == NULL) {
			free(title);
			free(path);
			r->error = 1;
			return;
		}
		s->saved_grid = gd;
	}
	if (title != NULL)
		screen_set_title(s, title);
	if (path != NULL)
		screen_set_path(s, path);
	free(title);
	free(path);

	s->cx = upr_u32(&o);
	s->cy = upr_u32(&o);
	s->cstyle = upr_u32(&o);
	s->default_cstyle = upr_u32(&o);
	s->ccolour = upr_u32(&o);
	s->default_ccolour = upr_u32(&o);
	s->rupper = upr_u32(&o);
	s->rlower = upr_u32(&o);
	s->mode = upr_u32(&o);
	s->default_mode = upr_u32(&o);
	s->saved_cx = upr_u32(&o);
	s->saved_cy = upr_u32(&o);
	upr_cell(&o, s->hyperlinks, &s->saved_cell);
	s->saved_flags = upr_u32(&o);

	free(s->tabs);
	s->tabs = bit_alloc(s->grid->sx);
	tabs = upr_data(&o, &size);
	if (size > (size_t)bitstr_size(s->grid->sx))
		size = bitstr_size(s->grid->sx);
	memcpy(s->tabs, tabs, size);
#ifdef ENABLE_SIXEL
	/* A build before images were carried sent none, and one before the
	 * virtual images' pixels no pixels. */
	if (o.left != 0)
		image_upgrade_restore(&o, s, &list, &n);
	if (o.left != 0)
		image_upgrade_restore_pixels(&o, s);
	if (o.left != 0)
		image_upgrade_restore_ids(&o, list, n);
	free(list);
#endif

	if (o.error || s->cx > s->grid->sx || s->cy >= s->grid->sy ||
	    s->rlower >= s->grid->sy || s->rupper > s->rlower)
		r->error = 1;
}

static void
upgrade_save_layout(struct evbuffer *evb, struct layout_cell *lc)
{
	struct layout_cell	*lcchild;
	u_int			 n = 0;

	upw_u32(evb, lc->type);
	upw_u32(evb, lc->sx);
	upw_u32(evb, lc->sy);
	upw_u32(evb, lc->xoff);
	upw_u32(evb, lc->yoff);
	upw_u32(evb, lc->wp == NULL ? UINT32_MAX : lc->wp->id);
	TAILQ_FOREACH(lcchild, &lc->cells, entry)
		n++;
	upw_u32(evb, n);
	TAILQ_FOREACH(lcchild, &lc->cells, entry)
		upgrade_save_layout(evb, lcchild);
}

static struct layout_cell *
upgrade_restore_layout(struct upgrade_reader *r, struct window *w,
    struct layout_cell *parent, u_int depth)
{
	struct layout_cell	*lc, *lcchild;
	struct window_pane	*wp;
	u_int			 type, sx, sy, xoff, yoff, id, n, i;

	type = upr_u32(r);
	sx = upr_u32(r);
	sy = upr_u32(r);
	xoff = upr_u32(r);
	yoff = upr_u32(r);
	id = upr_u32(r);
	n = upr_u32(r);
	if (r->error || depth > 100 || type > LAYOUT_WINDOWPANE) {
		r->error = 1;
		return (NULL);
	}

	lc = layout_create_cell(parent);
	layout_set_size(lc, sx, sy, xoff, yoff);
	if (type == LAYOUT_WINDOWPANE) {
		wp = window_pane_find_by_id(id);
		if (n != 0 || wp == NULL || wp->window != w ||
		    wp->layout_cell != NULL) {
			r->error = 1;
			return (lc);
		}
		layout_make_leaf(lc, wp);
		return (lc);
	}
	layout_make_node(lc, type);
	for (i = 0; i < n && !r->error; i++) {
		lcchild = upgrade_restore_layout(r, w, lc, depth + 1);
		if (lcchild != NULL)
			TAILQ_INSERT_TAIL(&lc->cells, lcchild, entry);
	}
	if (n == 0)
		r->error = 1;
	return (lc);
}

static void
upgrade_save_palette(struct evbuffer *evb, struct colour_palette *p)
{
	upw_u32(evb, p->fg);
	upw_u32(evb, p->bg);
	if (p->palette == NULL)
		upw_data(evb, NULL, 0);
	else
		upw_data(evb, p->palette, 256 * sizeof *p->palette);
}

static void
upgrade_restore_palette(struct upgrade_reader *r, struct colour_palette *p)
{
	const void	*data;
	size_t		 size;

	p->fg = upr_u32(r);
	p->bg = upr_u32(r);
	data = upr_data(r, &size);
	if (size == 256 * sizeof *p->palette) {
		if (p->palette == NULL)
			p->palette = xcalloc(256, sizeof *p->palette);
		memcpy(p->palette, data, size);
	}
}

/*
 * Input the old build kept for a pane's program (upgrade_stop_pane), held from
 * reading the state until this build reads the console and gives it first.
 */
struct upgrade_input {
	u_int		 pane;
	struct evbuffer	*evb;
};
static struct upgrade_input	*upgrade_inputs;
static u_int			 upgrade_ninputs;

static void
upgrade_keep_input(struct window_pane *wp, const void *data, size_t size)
{
	struct upgrade_input	*ui;

	upgrade_inputs = xreallocarray(upgrade_inputs, upgrade_ninputs + 1,
	    sizeof *upgrade_inputs);
	ui = &upgrade_inputs[upgrade_ninputs++];
	ui->pane = wp->id;
	ui->evb = evbuffer_new();
	evbuffer_add(ui->evb, data, size);
}

/* Input kept for a pane whose console isn't read again: nobody to give it. */
static void
upgrade_forget_input(void)
{
	u_int	i;

	for (i = 0; i < upgrade_ninputs; i++)
		evbuffer_free(upgrade_inputs[i].evb);
	free(upgrade_inputs);
	upgrade_inputs = NULL;
	upgrade_ninputs = 0;
}

/* The console is read now: give the program what was kept for it, first. */
static void
upgrade_give_input(struct window_pane *wp)
{
	u_int	i;

	for (i = 0; i < upgrade_ninputs; i++) {
		if (upgrade_inputs[i].pane != wp->id)
			continue;
		log_debug("upgrade: %%%u given %zu bytes kept for it", wp->id,
		    EVBUFFER_LENGTH(upgrade_inputs[i].evb));
		if (wp->event != NULL)
			bufferevent_write_buffer(wp->event, upgrade_inputs[i].evb);
		evbuffer_free(upgrade_inputs[i].evb);
		upgrade_inputs[i] = upgrade_inputs[--upgrade_ninputs];
		break;
	}
	if (upgrade_ninputs == 0) {
		free(upgrade_inputs);
		upgrade_inputs = NULL;
	}
}

static int
upgrade_save_pane(struct evbuffer *evb, struct window_pane *wp,
    upgrade_child child)
{
	struct evbuffer			*o = evbuffer_new();
#ifdef _WIN32
	struct win32_pty_handoff	 h;
#endif
	struct environ_entry		*ee;
	u_int				 n;
	int				 i;

	upw_u32(o, wp->id);
	upw_u32(o, wp->sx);
	upw_u32(o, wp->sy);
	upw_u32(o, wp->xoff);
	upw_u32(o, wp->yoff);
	upw_u32(o, wp->flags);
	upw_u32(o, wp->argc);
	for (i = 0; i < wp->argc; i++)
		upw_str(o, wp->argv[i]);
	upw_str(o, wp->shell);
	upw_str(o, wp->cwd);
	upw_u32(o, (uint32_t)wp->pid);
	upw_str(o, wp->tty);
	upw_u32(o, wp->status);
	upw_time(o, &wp->dead_time);
	options_upgrade_save(o, wp->options);
	upgrade_save_palette(o, &wp->palette);
	/* A held picture is not carried: the pane's own screen is. */
	window_pane_release(wp);
	upgrade_save_screen(o, &wp->base);

#ifdef _WIN32
	upw_u32(o, wp->win32_pty != NULL);
	if (wp->win32_pty != NULL) {
		if (win32_pty_export(wp->win32_pty, child, &h) != 0) {
			evbuffer_free(o);
			return (-1);
		}
		upw_u64(o, h.signal);
		upw_u64(o, h.reference);
		upw_u64(o, h.conhost);
		upw_u64(o, h.in);
		upw_u64(o, h.out);
		upw_u64(o, h.process);
		upw_u32(o, h.pid);
	}
#else
	(void)child;
	upw_u32(o, wp->fd != -1);
	if (wp->fd != -1) {
		upw_u32(o, wp->fd);
		upgrade_keep_fd(wp->fd);
	}
#endif
	upw_u32(o, wp->ictx != NULL);
	if (wp->ictx != NULL)
		input_upgrade_save(o, wp->ictx, wp->base.hyperlinks);
	window_copy_upgrade_save(o, wp);
	/* Last, so a build that doesn't know it ignores it (ATT-37). */
	upw_u32(o, wp->at_spare_row);
	/*
	 * What the program hasn't been given yet (upgrade_stop_pane), for the
	 * build that reads the console next to give it first; after the
	 * spare-space row, so a build before TMUX-292 ignores it.
	 */
	if (wp->event != NULL) {
		upw_data(o, EVBUFFER_DATA(bufferevent_get_output(wp->event)),
		    EVBUFFER_LENGTH(bufferevent_get_output(wp->event)));
	} else
		upw_data(o, NULL, 0);
	/*
	 * Its program's start environment (what -e gave it), for the move's
	 * respawn; after the input, so a build before it ignores it.
	 */
	n = 0;
	if (wp->start_environ != NULL) {
		for (ee = environ_first(wp->start_environ); ee != NULL;
		    ee = environ_next(ee))
			n++;
	}
	upw_u32(o, n);
	if (n != 0) {
		for (ee = environ_first(wp->start_environ); ee != NULL;
		    ee = environ_next(ee)) {
			upw_str(o, ee->name);
			upw_str(o, ee->value);
			upw_u32(o, ee->flags);
		}
	}
	upw_obj(evb, o);
	evbuffer_free(o);
	return (0);
}

/*
 * Read what upgrade_save_pane wrote after the pane's id into wp. A pane moved
 * from another server keeps the place it was given here and none of that
 * server's options or pane flags; its screen and size are the old server's
 * until it is resized.
 */
static void
upgrade_read_pane(struct upgrade_reader *o, struct window_pane *wp, int moved)
{
	struct upgrade_reader		 skip;
#ifdef _WIN32
	struct win32_pty_handoff	 h;
#endif
	struct grid			*gd;
	u_int				 xoff, yoff, flags, n;
	int				 i, envflags;
	char				*s, *name, *value;
	const void			*data;
	size_t				 size;

	wp->sx = upr_u32(o);
	wp->sy = upr_u32(o);
	xoff = upr_u32(o);
	yoff = upr_u32(o);
	flags = upr_u32(o);
	if (moved)
		flags = wp->flags & ~PANE_EMPTY;
	else {
		wp->xoff = xoff;
		wp->yoff = yoff;
		flags &= ~PANE_VISITED;
	}
	/* Its cached default style is this process's to work out again. */
	wp->flags = flags|PANE_REDRAW|PANE_STYLECHANGED;
	cmd_free_argv(wp->argc, wp->argv);
	free(wp->shell);
	free(wp->cwd);
	wp->argc = upr_u32(o);
	if (wp->argc < 0 || (size_t)wp->argc > o->left) {
		wp->argc = 0;
		o->error = 1;
	}
	if (wp->argc != 0) {
		wp->argv = xcalloc(wp->argc, sizeof *wp->argv);
		for (i = 0; i < wp->argc; i++) {
			s = upr_str(o);
			wp->argv[i] = (s == NULL) ? xstrdup("") : s;
		}
	} else
		wp->argv = NULL;
	wp->shell = upr_str(o);
	wp->cwd = upr_str(o);
	wp->pid = (pid_t)upr_u32(o);
	if ((s = upr_str(o)) != NULL) {
		strlcpy(wp->tty, s, sizeof wp->tty);
		free(s);
	}
	wp->status = upr_u32(o);
	upr_time(o, &wp->dead_time);
	if (moved)
		upr_obj(o, &skip);
	else
		options_upgrade_restore(o, wp->options);
	upgrade_restore_palette(o, &wp->palette);

	/*
	 * The screen was made at the window's size; make it the pane's. The
	 * grid restored into it brings its own history limit.
	 */
	screen_free(&wp->base);
	screen_init(&wp->base, wp->sx, wp->sy, 0);
	wp->base.hidden_text = wp->options;
	upgrade_restore_screen(o, &wp->base);
	/* A build before exit 75's relaunch didn't keep whether it drew. */
	if (!screen_is_blank(&wp->base))
		wp->flags |= PANE_DREW;
	gd = wp->base.grid;
	if (gd->sx != wp->sx || gd->sy != wp->sy)
		o->error = 1;

#ifdef _WIN32
	if (upr_u32(o)) {
		h.signal = upr_u64(o);
		h.reference = upr_u64(o);
		h.conhost = upr_u64(o);
		h.in = upr_u64(o);
		h.out = upr_u64(o);
		h.process = upr_u64(o);
		h.pid = upr_u32(o);
		if (!o->error) {
			wp->win32_pty = win32_pty_import(&h);
			if (wp->win32_pty == NULL)
				o->error = 1;
		}
	}
#else
	/* Inherited at the same number; not read until the old server goes. */
	if (upr_u32(o))
		wp->fd = (int)upr_u32(o);
#endif
	if (upr_u32(o)) {
		if (wp->ictx != NULL)
			input_free(wp->ictx);
		wp->ictx = input_init(wp, NULL, &wp->palette, NULL);
		input_upgrade_restore(o, wp->ictx, wp->base.hyperlinks);
	}
	if (upgrade_version >= 3)
		window_copy_upgrade_read(o, wp);
	/* A spare-space request, which a build before ATT-37 didn't write. */
	if (upgrade_version >= 3 && o->left >= sizeof (uint32_t))
		wp->at_spare_row = upr_u32(o);
	else
		wp->at_spare_row = UINT_MAX;
	/* What the program hasn't been given yet; none before TMUX-292. */
	if (upgrade_version >= 3 && o->left >= sizeof (uint32_t)) {
		data = upr_data(o, &size);
		if (size != 0 && !o->error)
			upgrade_keep_input(wp, data, size);
	}
	/* Its program's start environment; none before TMUX-299. */
	if (wp->start_environ != NULL)
		environ_free(wp->start_environ);
	wp->start_environ = environ_create();
	if (o->left >= sizeof (uint32_t)) {
		n = upr_u32(o);
		if (n > o->left)
			o->error = 1;
		for (i = 0; i < (int)n && !o->error; i++) {
			name = upr_str(o);
			value = upr_str(o);
			envflags = (int)upr_u32(o);
			if (name != NULL && !o->error) {
				if (value == NULL)
					environ_clear(wp->start_environ, name);
				else {
					environ_set(wp->start_environ, name,
					    envflags, "%s", value);
				}
			}
			free(name);
			free(value);
		}
	}
}

static struct window_pane *
upgrade_restore_pane(struct upgrade_reader *r, struct window *w)
{
	struct upgrade_reader	 o;
	struct window_pane	*wp;
	u_int			 id, next_window, next_pane;

	upr_obj(r, &o);
	id = upr_u32(&o);
	if (o.error || window_pane_find_by_id(id) != NULL) {
		r->error = 1;
		return (NULL);
	}
	window_get_next_ids(&next_window, &next_pane);
	window_set_next_ids(next_window, id);
	wp = window_add_pane(w, NULL, 0, SPAWN_FULLSIZE);
	window_set_next_ids(next_window, next_pane);

	upgrade_read_pane(&o, wp, 0);
	if (o.error)
		r->error = 1;
	return (wp);
}

static int
upgrade_save_window(struct evbuffer *evb, struct window *w,
    upgrade_child child)
{
	struct evbuffer		*o = evbuffer_new();
	struct window_pane	*wp;
	struct layout_cell	*root;
	u_int			 n;

	upw_u32(o, w->id);
	upw_str(o, w->name);
	upw_u32(o, w->flags & ~(WINDOW_ZOOMED|WINDOW_WASZOOMED|WINDOW_RESIZE));
	upw_u32(o, (w->flags & WINDOW_ZOOMED) != 0);
	upw_u32(o, w->sx);
	upw_u32(o, w->sy);
	upw_u32(o, w->manual_sx);
	upw_u32(o, w->manual_sy);
	upw_u32(o, w->xpixel);
	upw_u32(o, w->ypixel);
	upw_time(o, &w->activity_time);
	upw_time(o, &w->creation_time);
	upw_time(o, &w->name_time);
	options_upgrade_save(o, w->options);

	n = 0;
	TAILQ_FOREACH(wp, &w->panes, entry)
		n++;
	upw_u32(o, n);
	TAILQ_FOREACH(wp, &w->panes, entry) {
		if (upgrade_save_pane(o, wp, child) != 0) {
			evbuffer_free(o);
			return (-1);
		}
	}
	root = (w->flags & WINDOW_ZOOMED) ? w->saved_layout_root :
	    w->layout_root;
	upgrade_save_layout(o, root);
	upw_u32(o, w->active == NULL ? UINT32_MAX : w->active->id);
	n = 0;
	TAILQ_FOREACH(wp, &w->last_panes, sentry)
		n++;
	upw_u32(o, n);
	TAILQ_FOREACH(wp, &w->last_panes, sentry)
		upw_u32(o, wp->id);
	upw_obj(evb, o);
	evbuffer_free(o);
	return (0);
}

static void
upgrade_restore_window(struct upgrade_reader *r)
{
	struct upgrade_reader	 o;
	struct window		*w;
	struct window_pane	*wp;
	u_int			 id, next_window, next_pane, flags, zoomed;
	u_int			 sx, sy, n, i;
	char			*name;

	upr_obj(r, &o);
	id = upr_u32(&o);
	name = upr_str(&o);
	flags = upr_u32(&o);
	zoomed = upr_u32(&o);
	sx = upr_u32(&o);
	sy = upr_u32(&o);
	if (o.error || sx == 0 || sy == 0 || window_find_by_id(id) != NULL) {
		free(name);
		r->error = 1;
		return;
	}

	window_get_next_ids(&next_window, &next_pane);
	window_set_next_ids(id, next_pane);
	w = window_create(sx, sy, 0, 0);
	window_set_next_ids(next_window, next_pane);
	free(w->name);
	w->name = (name == NULL) ? xstrdup("") : name;
	w->flags = flags;
	w->manual_sx = upr_u32(&o);
	w->manual_sy = upr_u32(&o);
	w->xpixel = upr_u32(&o);
	w->ypixel = upr_u32(&o);
	upr_time(&o, &w->activity_time);
	upr_time(&o, &w->creation_time);
	upr_time(&o, &w->name_time);
	options_upgrade_restore(&o, w->options);
	window_set_fill_character(w);

	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++)
		upgrade_restore_pane(&o, w);
	if (o.error) {
		r->error = 1;
		return;
	}
	w->layout_root = upgrade_restore_layout(&o, w, NULL, 0);
	TAILQ_FOREACH(wp, &w->panes, entry) {
		if (wp->layout_cell == NULL)
			o.error = 1;
	}

	id = upr_u32(&o);
	w->active = window_pane_find_by_id(id);
	if (w->active == NULL || w->active->window != w)
		w->active = TAILQ_FIRST(&w->panes);
	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++) {
		wp = window_pane_find_by_id(upr_u32(&o));
		if (wp != NULL && wp->window == w && wp != w->active &&
		    (~wp->flags & PANE_VISITED)) {
			TAILQ_INSERT_TAIL(&w->last_panes, wp, sentry);
			wp->flags |= PANE_VISITED;
		}
	}
	if (o.error) {
		r->error = 1;
		return;
	}
	if (zoomed)
		window_zoom(w->active);
}

/* Sessions. */

static void
upgrade_save_session(struct evbuffer *evb, struct session *s)
{
	struct evbuffer		*o = evbuffer_new();
	struct winlink		*wl;
	struct session_group	*sg;
	u_int			 n;

	upw_u32(o, s->id);
	upw_str(o, s->name);
	upw_str(o, s->cwd);
	upw_time(o, &s->creation_time);
	upw_time(o, &s->last_attached_time);
	upw_time(o, &s->activity_time);
	upw_time(o, &s->last_activity_time);
	upw_u32(o, s->flags);
	options_upgrade_save(o, s->options);
	upgrade_save_environ(o, s->environ);
	sg = session_group_contains(s);
	upw_str(o, sg == NULL ? NULL : sg->name);

	n = 0;
	RB_FOREACH(wl, winlinks, &s->windows)
		n++;
	upw_u32(o, n);
	RB_FOREACH(wl, winlinks, &s->windows) {
		upw_u32(o, wl->idx);
		upw_u32(o, wl->window->id);
		upw_u32(o, wl->flags);
	}
	upw_u32(o, s->curw == NULL ? UINT32_MAX : (uint32_t)s->curw->idx);
	n = 0;
	TAILQ_FOREACH(wl, &s->lastw, sentry)
		n++;
	upw_u32(o, n);
	TAILQ_FOREACH(wl, &s->lastw, sentry)
		upw_u32(o, wl->idx);
	upw_u32(o, s->order);
	upw_obj(evb, o);
	evbuffer_free(o);
}

static void
upgrade_restore_session(struct upgrade_reader *r)
{
	struct upgrade_reader	 o;
	struct session		*s;
	struct session_group	*sg;
	struct options		*oo;
	struct environ		*env;
	struct winlink		*wl;
	struct window		*w;
	struct timeval		 tv[4];
	char			*name, *cwd, *group;
	u_int			 id, flags, n, i, idx, wid, wlflags;

	upr_obj(r, &o);
	id = upr_u32(&o);
	name = upr_str(&o);
	cwd = upr_str(&o);
	for (i = 0; i < nitems(tv); i++)
		upr_time(&o, &tv[i]);
	flags = upr_u32(&o);
	oo = options_create(global_s_options);
	options_upgrade_restore(&o, oo);
	env = environ_create();
	upgrade_restore_environ(&o, env);
	group = upr_str(&o);
	if (o.error || name == NULL || session_find(name) != NULL ||
	    session_find_by_id(id) != NULL) {
		free(name);
		free(cwd);
		free(group);
		options_free(oo);
		environ_free(env);
		r->error = 1;
		return;
	}

	next_session_id = id;
	s = session_create(NULL, name, cwd == NULL ? "" : cwd, env, oo, NULL);
	free(name);
	free(cwd);
	memcpy(&s->creation_time, &tv[0], sizeof s->creation_time);
	memcpy(&s->last_attached_time, &tv[1], sizeof s->last_attached_time);
	memcpy(&s->activity_time, &tv[2], sizeof s->activity_time);
	memcpy(&s->last_activity_time, &tv[3], sizeof s->last_activity_time);
	s->flags = flags;
	if (~s->flags & SESSION_HIDDEN)
		status_sessions_changed();
	if (group != NULL) {
		if ((sg = session_group_find(group)) == NULL)
			sg = session_group_new(group);
		session_group_add(sg, s);
		free(group);
	}

	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++) {
		idx = upr_u32(&o);
		wid = upr_u32(&o);
		wlflags = upr_u32(&o);
		w = window_find_by_id(wid);
		if (w == NULL || (wl = winlink_add(&s->windows, idx)) == NULL) {
			o.error = 1;
			break;
		}
		wl->session = s;
		winlink_set_window(wl, w);
		wl->flags = wlflags & ~WINLINK_VISITED;
	}
	idx = upr_u32(&o);
	s->curw = winlink_find_by_index(&s->windows, idx);
	if (s->curw == NULL)
		s->curw = RB_MIN(winlinks, &s->windows);
	n = upr_u32(&o);
	for (i = 0; i < n && !o.error; i++) {
		wl = winlink_find_by_index(&s->windows, upr_u32(&o));
		if (wl != NULL && wl != s->curw &&
		    (~wl->flags & WINLINK_VISITED)) {
			TAILQ_INSERT_TAIL(&s->lastw, wl, sentry);
			wl->flags |= WINLINK_VISITED;
		}
	}

	/*
	 * The session's place in the sessions row comes last. A build without it
	 * kept sessions in id order, so its sessions keep that.
	 */
	if (o.left >= sizeof (uint32_t))
		s->order = upr_u32(&o);
	else
		s->order = id;
	if (s->order >= next_session_order)
		next_session_order = s->order + 1;
	if (o.error || s->curw == NULL)
		r->error = 1;
}

/* Clients. */

#define UPGRADE_CLIENT_FLAGS (CLIENT_UTF8|CLIENT_CONTROL|		\
	CLIENT_CONTROLCONTROL|CLIENT_READONLY|CLIENT_IGNORESIZE|	\
	CLIENT_FOCUSED|CLIENT_STATUSOFF|CLIENT_CONTROL_NOOUTPUT|	\
	CLIENT_DEFAULTSOCKET|CLIENT_STARTSERVER|CLIENT_NOSTARTSERVER|	\
	CLIENT_NOFORK|CLIENT_ACTIVEPANE|CLIENT_CONTROL_PAUSEAFTER|	\
	CLIENT_CONTROL_WAITEXIT|CLIENT_NO_DETACH_ON_DESTROY|CLIENT_LOGIN|	\
	CLIENT_LOWTRUST|CLIENT_CELLS|CLIENT_TOOL)

static int
#ifdef _WIN32
upgrade_save_client(struct evbuffer *evb, struct client *c, DWORD child_pid)
#else
upgrade_save_client(struct evbuffer *evb, struct client *c,
    __unused int child_pid)
#endif
{
	struct evbuffer		*o = evbuffer_new();
	u_int			 i;
#ifdef _WIN32
	WSAPROTOCOL_INFOW	 info;

	if (win32_socket_export(proc_peer_fd(c->peer), child_pid, &info) != 0) {
		evbuffer_free(o);
		return (-1);
	}
	upw_data(o, &info, sizeof info);
	upw_u32(o, c->fd != -1);
	if (c->fd != -1) {
		if (win32_socket_export(c->fd, child_pid, &info) != 0) {
			evbuffer_free(o);
			return (-1);
		}
		upw_data(o, &info, sizeof info);
	}
#else
	upw_u32(o, proc_peer_fd(c->peer));
	upgrade_keep_fd(proc_peer_fd(c->peer));
	upw_u32(o, c->fd != -1);
	if (c->fd != -1) {
		upw_u32(o, c->fd);
		upgrade_keep_fd(c->fd);
	}
	upw_u32(o, c->out_fd != -1);
	if (c->out_fd != -1) {
		upw_u32(o, c->out_fd);
		upgrade_keep_fd(c->out_fd);
	}
#endif
	upw_u64(o, c->flags & UPGRADE_CLIENT_FLAGS);
	upw_u32(o, (uint32_t)c->pid);
	upw_str(o, c->term_name);
	upw_u32(o, c->term_features);
	upw_str(o, c->term_type);
	upw_u32(o, c->term_ncaps);
	for (i = 0; i < c->term_ncaps; i++)
		upw_str(o, c->term_caps[i]);
	upw_str(o, c->ttyname);
	upw_str(o, c->cwd);
	upgrade_save_environ(o, c->environ);
	upw_time(o, &c->creation_time);
	upw_time(o, &c->activity_time);
	upw_u32(o, c->tty.sx);
	upw_u32(o, c->tty.sy);
	upw_u32(o, c->tty.xpixel);
	upw_u32(o, c->tty.ypixel);
	upw_u32(o, c->theme);
	upw_u32(o, c->session == NULL ? UINT32_MAX : c->session->id);
	upw_u32(o, c->last_session == NULL ? UINT32_MAX :
	    c->last_session->id);
	upw_u32(o, c->pause_age);
	upw_u32(o, (c->flags & CLIENT_CONTROL) != 0);
	if (c->flags & CLIENT_CONTROL)
		control_upgrade_save(o, c);
	/*
	 * The colours the terminal reported, which a pane asking for its own
	 * (OSC 10 and 11) is told; written one up so an older writer's zero
	 * reads as unknown.
	 */
	upw_u32(o, (uint32_t)(c->tty.fg + 1));
	upw_u32(o, (uint32_t)(c->tty.bg + 1));
	/* A tool's subscriptions, which only a build with tools writes. */
	if (c->flags & CLIENT_TOOL)
		server_tool_upgrade_save(o, c);
	if (c->flags & CLIENT_CELLS) {
		upw_u32(o, 0);	/* no side panel (upgrade_skip_panel) */
		tty_cells_upgrade_save(o, &c->tty);
	}
	upw_obj(evb, o);
	evbuffer_free(o);
	return (0);
}

/*
 * The side panel an older build kept for a client, after the client's own
 * state: at-tmux has no side panel any more (AGT-49), so it is read past and
 * dropped. A build from before the panel wrote nothing here.
 */
static void
upgrade_skip_panel(struct upgrade_reader *o, u_int version)
{
	u_int	 i, count;

	if (o->left == 0 || !upr_u32(o))
		return;
	upr_u32(o);			/* source pane */
	upr_u32(o);			/* tabs */
	upr_u32(o);			/* top */
	upr_u32(o);			/* choice */
	upr_u32(o);			/* focused */
	free(upr_str(o));		/* generation */
	free(upr_str(o));		/* title */
	count = upr_u32(o);
	if (count > o->left) {
		o->error = 1;
		return;
	}
	for (i = 0; i < count && !o->error; i++) {
		free(upr_str(o));	/* name */
		if (upr_u32(o))
			upr_key(o);
		free(upr_str(o));	/* command */
		if (version >= 4)
			free(upr_str(o));	/* command name */
	}
}

/*
 * The command clients the old build carried waiting on a channel, each waiting
 * there again, and the channels signalled with nobody waiting (upgrade_save).
 * A build before them wrote neither. Called once the clients are restored.
 */
static int
upgrade_restore_waits(struct upgrade_reader *r)
{
	struct client	*c;
	char		*name, *client;
	u_int		 n, i;

	if (r->left == 0)
		return (r->error ? -1 : 0);
	n = upr_u32(r);
	if (r->error || n > r->left)
		return (-1);
	for (i = 0; i < n && !r->error; i++) {
		client = upr_str(r);
		if ((name = upr_str(r)) == NULL) {
			free(client);
			return (-1);
		}
		TAILQ_FOREACH(c, &clients, entry) {
			if (client != NULL && strcmp(c->name, client) == 0)
				break;
		}
		if (c != NULL)
			cmd_wait_for_carry(name, c);
		free(client);
		free(name);
	}
	n = upr_u32(r);
	if (r->error || n > r->left)
		return (-1);
	for (i = 0; i < n && !r->error; i++) {
		if ((name = upr_str(r)) == NULL)
			return (-1);
		cmd_wait_for_carry_woken(name);
		free(name);
	}
	return (r->error ? -1 : 0);
}

/*
 * A client keeps its connection, so it only sees its screen drawn again. Its
 * session is set without a hook running: nothing has attached.
 */
static void
upgrade_restore_client(struct upgrade_reader *r)
{
	struct upgrade_reader	 o;
	struct client		*c;
	struct session		*s;
#ifdef _WIN32
	const void		*info;
	size_t			 size;
#endif
	int			 fd;
	u_int			 i, sx, sy, xpixel, ypixel, sid, lsid;
	uint64_t		 flags;
	char			*cause;

	upr_obj(r, &o);
#ifdef _WIN32
	info = upr_data(&o, &size);
	if (o.error || size != sizeof (WSAPROTOCOL_INFOW) ||
	    (fd = win32_socket_import(info)) == -1) {
		r->error = 1;
		return;
	}
	c = server_client_create(fd);
	if (upr_u32(&o)) {
		info = upr_data(&o, &size);
		if (size != sizeof (WSAPROTOCOL_INFOW) ||
		    (c->fd = win32_socket_import(info)) == -1) {
			r->error = 1;
			return;
		}
	}
#else
	fd = (int)upr_u32(&o);
	if (o.error) {
		r->error = 1;
		return;
	}
	c = server_client_create(fd);
	if (upr_u32(&o))
		c->fd = (int)upr_u32(&o);
	if (upr_u32(&o))
		c->out_fd = (int)upr_u32(&o);
#endif
	flags = upr_u64(&o);
	c->flags |= flags;
	if (~flags & CLIENT_TOOL)
		c->flags |= CLIENT_IDENTIFIED;
	c->pid = (pid_t)upr_u32(&o);
	c->term_name = upr_str(&o);
	c->term_features = upr_u32(&o);
	c->term_type = upr_str(&o);
	c->term_ncaps = upr_u32(&o);
	if (c->term_ncaps > o.left) {
		r->error = 1;
		c->term_ncaps = 0;
		return;
	}
	if (c->term_ncaps != 0)
		c->term_caps = xcalloc(c->term_ncaps, sizeof *c->term_caps);
	for (i = 0; i < c->term_ncaps; i++) {
		c->term_caps[i] = upr_str(&o);
		if (c->term_caps[i] == NULL)
			c->term_caps[i] = xstrdup("");
	}
	c->ttyname = upr_str(&o);
	c->cwd = upr_str(&o);
	upgrade_restore_environ(&o, c->environ);
	upr_time(&o, &c->creation_time);
	upr_time(&o, &c->activity_time);
	sx = upr_u32(&o);
	sy = upr_u32(&o);
	xpixel = upr_u32(&o);
	ypixel = upr_u32(&o);
	c->theme = upr_u32(&o);
	sid = upr_u32(&o);
	lsid = upr_u32(&o);
	c->pause_age = upr_u32(&o);
	if (c->term_name == NULL)
		c->term_name = xstrdup("unknown");
	server_client_set_name(c);
	if (c->cwd == NULL)
		c->cwd = xstrdup(find_home() == NULL ? "/" : find_home());

	if (upr_u32(&o)) {
		control_start(c);
		control_upgrade_restore(&o, c);
	} else if (flags & CLIENT_CELLS) {
		/*
		 * A window: cells at the size it had, showing what the old
		 * build drew (tty_cells_start).
		 */
		server_window_tty(c);
		tty_set_size(&c->tty, sx, sy, xpixel, ypixel);
		c->tty.flags |= TTY_INHERITED;
	} else if (c->fd != -1) {
		if (tty_init(&c->tty, c) != 0) {
			r->error = 1;
			return;
		}
		tty_set_size(&c->tty, sx, sy, xpixel, ypixel);
		c->tty.flags |= TTY_INHERITED;
		c->flags |= CLIENT_TERMINAL;
	}
	c->tty.fg = (int)upr_u32(&o) - 1;
	c->tty.bg = (int)upr_u32(&o) - 1;
	if ((flags & CLIENT_TOOL) &&
	    server_tool_upgrade_restore(&o, c) != 0) {
		r->error = 1;
		return;
	}
	upgrade_skip_panel(&o, upgrade_version);
	if ((flags & CLIENT_CELLS) && o.left != 0)
		tty_cells_upgrade_restore(&o, &c->tty);
	if (o.error) {
		r->error = 1;
		return;
	}

	s = session_find_by_id(sid);
	if (s == NULL)
		return;
	if (server_client_open(c, &cause) != 0) {
		log_debug("%s: %s", __func__, cause);
		free(cause);
		r->error = 1;
		return;
	}
	server_client_set_session(c, s);
	if (~flags & CLIENT_FOCUSED)
		c->flags &= ~CLIENT_FOCUSED;	/* set_session assumes focus */
	c->last_session = session_find_by_id(lsid);
	server_client_set_key_table(c, NULL);
	c->flags |= CLIENT_ATTACHED;
	if (c->flags & CLIENT_CONTROL)
		control_ready(c);
}

/* Waiting for a quiet moment. */

/*
 * What would be lost or cut off if the server changed hands now. Each is
 * short-lived or ends when the person at the screen finishes with it.
 */
static char *
upgrade_busy(void)
{
	struct client		*c;
	struct window_pane	*wp;
	char			*reason = NULL;

	if (session_set_restoring())
		return (xstrdup("a restore is running"));
#ifdef _WIN32
	if (!win32_pty_can_export())
		return (xstrdup("panes use Windows' own console, not conpty.dll"));
#endif
	if (job_still_running())
		return (xstrdup("a command started by tmux is still running"));
	if (server_pending_ttys() != 0)
		return (xstrdup("a client is connecting"));
	if ((reason = server_tool_busy(NULL)) != NULL)
		return (reason);
	/*
	 * Panes first: a client running a command is often the one asking for
	 * the status (display -p), and would hide what holds the move.
	 */
	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (!window_copy_upgrade_carries(wp)) {
			xasprintf(&reason, "pane %%%u is in %s", wp->id,
			    TAILQ_FIRST(&wp->modes)->mode->name);
		} else if (wp->pipe_fd != -1)
			xasprintf(&reason, "pane %%%u is piped", wp->id);
		else if (wp->draw_wait != NULL)
			xasprintf(&reason, "pane %%%u is waiting to draw",
			    wp->id);
		else if (wp->flags & PANE_CLOSING)
			xasprintf(&reason, "pane %%%u is closing", wp->id);
#ifdef _WIN32
		else if (wp->fd != -1 && wp->win32_pty == NULL)
			xasprintf(&reason, "pane %%%u has no console", wp->id);
#endif
		if (reason != NULL)
			return (reason);
	}
	TAILQ_FOREACH(c, &clients, entry) {
		if (c->flags & (CLIENT_DEAD|CLIENT_EXIT|CLIENT_SUSPENDED))
			xasprintf(&reason, "client %s is closing", c->name);
		else if (c->flags & CLIENT_TOOL) {
			/* An idle tool is carried; a request runs first. */
			reason = server_tool_busy(c);
		} else if ((c->flags & CLIENT_CELLS) &&
		    ((c->tty.flags & TTY_OSC52QUERY) ||
		    !TAILQ_EMPTY(&c->input_requests)))
			xasprintf(&reason, "window %s is asked for its clipboard",
			    c->name);
		else if (~c->flags & CLIENT_ATTACHED) {
			/* One waiting on a channel, and only that, is carried. */
			if (cmd_wait_for_client_channel(c) == NULL)
				xasprintf(&reason, "a tmux command is running");
		}
		else if (c->tty_token != NULL)
			xasprintf(&reason, "client %s is connecting", c->name);
		else if (c->overlay_draw != NULL)
			xasprintf(&reason, "client %s has a %s open", c->name,
			    popup_present(c) ? "popup" : "menu");
		else if (c->prompt_string != NULL)
			xasprintf(&reason, "client %s has a prompt open",
			    c->name);
		else if (c->keytable != NULL &&
		    strcmp(c->keytable->name, "root") != 0)
			xasprintf(&reason, "client %s is in key table %s",
			    c->name, c->keytable->name);
		else if (!RB_EMPTY(&c->files))
			xasprintf(&reason, "client %s is reading a file",
			    c->name);
		else if (proc_peer_read_pending(c->peer) ||
		    ((c->flags & CLIENT_TERMINAL) && c->tty.in != NULL &&
		    EVBUFFER_LENGTH(c->tty.in) != 0))
			xasprintf(&reason, "client %s is sending keys",
			    c->name);
		else if ((c->flags & CLIENT_CONTROL) && !control_all_done(c))
			xasprintf(&reason, "client %s has output waiting",
			    c->name);
		if (reason != NULL)
			return (reason);
	}
	return (NULL);
}

/* Write all of an evbuffer to a non-blocking socket. */
static int
upgrade_send_all(int fd, struct evbuffer *evb)
{
	uint64_t	start = get_timer();
	int		n;

	while (EVBUFFER_LENGTH(evb) != 0) {
#ifdef _WIN32
		n = send((SOCKET)fd, (const char *)EVBUFFER_DATA(evb),
		    (int)EVBUFFER_LENGTH(evb), 0);
#else
		n = write(fd, EVBUFFER_DATA(evb), EVBUFFER_LENGTH(evb));
#endif
		if (n > 0) {
			evbuffer_drain(evb, n);
			continue;
		}
#ifdef _WIN32
		if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK ||
		    get_timer() - start > UPGRADE_FLUSH_TIMEOUT)
			return (-1);
		Sleep(1);
#else
		if (n == 0 || (errno != EAGAIN && errno != EINTR) ||
		    get_timer() - start > UPGRADE_FLUSH_TIMEOUT)
			return (-1);
		usleep(1000);
#endif
	}
	return (0);
}

/* Send each client everything queued for it. */
static int
upgrade_flush_clients(void)
{
	struct client		*c;
	struct evbuffer		*out;

	TAILQ_FOREACH(c, &clients, entry) {
		proc_flush_peer(c->peer);
		if (c->flags & CLIENT_CONTROL)
			out = control_upgrade_output(c);
		else if (c->flags & CLIENT_TERMINAL)
			out = c->tty.out;
		else
			continue;
		if (out != NULL && upgrade_send_all(c->fd, out) != 0)
			return (-1);
	}
	return (0);
}

#ifdef _WIN32
/*
 * Stop reading every console and read what is left in its bridge, so the new
 * server starts at the next byte. Nothing is written to the console here:
 * input it hasn't taken yet, what was still to send it and the replies the
 * parser makes stay in the pane's output buffer, in that order, and go in the
 * state for the build that reads the console next (upgrade_save_pane), or
 * back to it if the hand-over fails. Writing them here waited forever on a
 * console blocked on output nobody read any more, the old and new builds each
 * waiting on the other (TMUX-292).
 */
static void
upgrade_stop_pane(struct window_pane *wp)
{
	struct evbuffer		*evb, *left, *out;
	char			 id[16];

	evb = evbuffer_new();
	left = evbuffer_new();
	bufferevent_disable(wp->event, EV_READ|EV_WRITE);
	out = bufferevent_get_output(wp->event);
	if (win32_pty_stop(wp->win32_pty, evb, left) != 0) {
		xsnprintf(id, sizeof id, "%%%u", wp->id);
		log_event("upgrade-server hands over", "step",
		    "a pane's console didn't take its input in 5 s; what it hasn't "
		    "taken goes to the new build", "pane", id, (char *)NULL);
	}
	evbuffer_prepend_buffer(out, left);
	evbuffer_free(left);
	log_debug("upgrade: %%%u stopped with %zu bytes left, %zu to send",
	    wp->id, EVBUFFER_LENGTH(evb), EVBUFFER_LENGTH(out));
	window_pane_upgrade_feed(wp, evb);
	evbuffer_free(evb);
	wp->fd = -1;
}

static void
upgrade_stop_panes(void)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->win32_pty != NULL)
			upgrade_stop_pane(wp);
	}
}

/*
 * Read a console again after a handover that did not happen, giving it first
 * what upgrade_stop_pane kept for it.
 */
static void
upgrade_resume_pane(struct window_pane *wp)
{
	struct evbuffer	*kept;

	kept = evbuffer_new();
	evbuffer_add_buffer(kept, bufferevent_get_output(wp->event));
	bufferevent_free(wp->event);
	wp->event = NULL;
	wp->fd = win32_pty_resume(wp->win32_pty);
	if (wp->fd == -1) {
		wp->flags |= PANE_EXITED;
		evbuffer_free(kept);
		return;
	}
	window_pane_upgrade_event(wp);
	bufferevent_write_buffer(wp->event, kept);
	evbuffer_free(kept);
}

static void
upgrade_resume_panes(void)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->win32_pty != NULL && wp->fd == -1)
			upgrade_resume_pane(wp);
	}
}
#else
/*
 * Stop reading every pane and parse what was read, so the new server starts
 * at the next byte in the pty; what was waiting to go to a pane goes first.
 */
static void
upgrade_stop_panes(void)
{
	struct window_pane	*wp;
	struct evbuffer		*evb;

	evb = evbuffer_new();
	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->fd == -1 || wp->event == NULL)
			continue;
		bufferevent_disable(wp->event, EV_READ|EV_WRITE);
		upgrade_send_all(wp->fd, bufferevent_get_output(wp->event));
		evbuffer_add_buffer(evb, bufferevent_get_input(wp->event));
		window_pane_upgrade_feed(wp, evb);
		evbuffer_drain(evb, EVBUFFER_LENGTH(evb));
		upgrade_send_all(wp->fd, bufferevent_get_output(wp->event));
	}
	evbuffer_free(evb);
}

/* Read the panes again after a handover that did not happen. */
static void
upgrade_resume_panes(void)
{
	struct window_pane	*wp;

	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->fd != -1 && wp->event != NULL)
			bufferevent_enable(wp->event, EV_READ|EV_WRITE);
	}
}
#endif

/* Build the state for the new server, with handles that are its own. */
static int
#ifdef _WIN32
upgrade_save(struct evbuffer *evb, HANDLE child, DWORD child_pid,
    char **cause)
#else
upgrade_save(struct evbuffer *evb, int child, int child_pid, char **cause)
#endif
{
	struct evbuffer		*o;
	struct window		*w;
	struct session		*s;
	struct client		*c;
#ifdef _WIN32
	WSAPROTOCOL_INFOW	 info;
	uint64_t		 pipe, low;
	uint16_t		 port;
	char			*nonces;
	struct options_entry	*oe;
#endif
	u_int			 n, i, next_window, next_pane;
	char			**woken;
	const char		*name;

	upw_str(evb, UPGRADE_MAGIC);
	upw_u32(evb, UPGRADE_VERSION);
	upw_u32(evb, PROTOCOL_VERSION);

	o = evbuffer_new();
#ifdef _WIN32
	if (win32_ipc_export(child, &pipe, &port, &nonces, &low) != 0 ||
	    win32_socket_export(server_listen_fd(), child_pid, &info) != 0) {
		evbuffer_free(o);
		*cause = xstrdup("can't hand over the server's socket");
		return (-1);
	}
	/* The low pipe as an option: the state's format is unchanged. */
	if (low != 0) {
		options_set_string(global_options, "@ordos-low-pipe", 0, "%llu",
		    (unsigned long long)low);
	}
	log_debug("upgrade: socket and pipes handed over");
	upw_u64(o, pipe);
	upw_u32(o, port);
	upw_str(o, nonces);
	free(nonces);
	upw_data(o, &info, sizeof info);
#else
	upw_u32(o, server_listen_fd());
	upgrade_keep_fd(server_listen_fd());
#endif
	upw_obj(evb, o);

	window_get_next_ids(&next_window, &next_pane);
	upw_time(o, &start_time);
	upw_u32(o, next_session_id);
	upw_u32(o, next_window);
	upw_u32(o, next_pane);
	upw_obj(evb, o);
	evbuffer_free(o);

#ifdef _WIN32
	/* The jobs' completion port, which they tell and no other (osdep-windows.c). */
	win32_pane_names_export(child);
#endif
	/*
	 * The errors and environment changes kept for later subscribers, and
	 * their next numbers.
	 */
	server_tool_kept_export();
	options_upgrade_save(evb, global_options);
	server_tool_kept_exported();
#ifdef _WIN32
	/* Saved for the new build; this one carries on with its own handle. */
	if ((oe = options_get_only(global_options, "@ordos-low-pipe")) != NULL)
		options_remove_or_default(oe, -1, NULL);
#endif
	options_upgrade_save(evb, global_s_options);
	options_upgrade_save(evb, global_w_options);
	upgrade_save_environ(evb, global_environ);
	upgrade_save_keys(evb);
	paste_upgrade_save(evb);

	n = 0;
	RB_FOREACH(w, windows, &windows)
		n++;
	upw_u32(evb, n);
	RB_FOREACH(w, windows, &windows) {
		if (upgrade_save_window(evb, w, child) != 0) {
			*cause = xstrdup("can't hand over a pane's console");
			return (-1);
		}
	}

	n = 0;
	RB_FOREACH(s, sessions, &sessions)
		n++;
	upw_u32(evb, n);
	RB_FOREACH(s, sessions, &sessions)
		upgrade_save_session(evb, s);

	n = 0;
	TAILQ_FOREACH(c, &clients, entry)
		n++;
	upw_u32(evb, n);
	TAILQ_FOREACH(c, &clients, entry) {
		if (upgrade_save_client(evb, c, child_pid) != 0) {
			*cause = xstrdup("can't hand over a client");
			return (-1);
		}
	}

	/*
	 * Then the command clients waiting on a channel, by name, with it, and
	 * the channels signalled with nobody waiting (cmd-wait-for.c), which a
	 * build before them neither wrote nor reads.
	 */
	n = 0;
	TAILQ_FOREACH(c, &clients, entry)
		n += (cmd_wait_for_client_channel(c) != NULL);
	upw_u32(evb, n);
	TAILQ_FOREACH(c, &clients, entry) {
		if ((name = cmd_wait_for_client_channel(c)) == NULL)
			continue;
		upw_str(evb, c->name);
		upw_str(evb, name);
	}
	n = cmd_wait_for_woken(&woken);
	upw_u32(evb, n);
	for (i = 0; i < n; i++) {
		upw_str(evb, woken[i]);
		free(woken[i]);
	}
	free(woken);
	return (0);
}

#ifdef _WIN32
/* Start the new build, with the two pipes it talks to us on. */
static int
upgrade_spawn(HANDLE state, HANDLE ack, PROCESS_INFORMATION *pi,
    char **cause)
{
	STARTUPINFOEXA	 si;
	SIZE_T		 size = 0;
	HANDLE		 inherit[2] = { state, ack };
	DWORD		 flags;
	char		 env[64], *cmdline;
	int		 ok;

	snprintf(env, sizeof env, "%llu,%llu",
	    (unsigned long long)(uintptr_t)state,
	    (unsigned long long)(uintptr_t)ack);
	xasprintf(&cmdline, "\"%s\" %s%s-D -S \"%s\"", upgrade_exe,
	    log_get_level() > 0 ? "-v " : "", log_get_level() > 1 ? "-v " : "",
	    socket_path);

	memset(&si, 0, sizeof si);
	si.StartupInfo.cb = sizeof si;
	InitializeProcThreadAttributeList(NULL, 2, 0, &size);
	si.lpAttributeList = xmalloc(size);
	InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &size);
	UpdateProcThreadAttribute(si.lpAttributeList, 0,
	    PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, NULL,
	    NULL);
	win32_leave_package(si.lpAttributeList);

	SetEnvironmentVariableA("TMUX_UPGRADE", env);
	flags = DETACHED_PROCESS|CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT;
	ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE,
	    flags|CREATE_BREAKAWAY_FROM_JOB, NULL, NULL, &si.StartupInfo, pi);
	if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
		ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, flags,
		    NULL, NULL, &si.StartupInfo, pi);
	}
	if (!ok)
		xasprintf(cause, "can't start %s (error %lu)", upgrade_exe,
		    GetLastError());
	SetEnvironmentVariableA("TMUX_UPGRADE", NULL);

	DeleteProcThreadAttributeList(si.lpAttributeList);
	free(si.lpAttributeList);
	free(cmdline);
	return (ok ? 0 : -1);
}

static int
upgrade_write_all(HANDLE h, const void *data, size_t size)
{
	const char	*p = data;
	DWORD		 n;

	while (size != 0) {
		if (!WriteFile(h, p, size > 65536 ? 65536 : (DWORD)size, &n,
		    NULL))
			return (-1);
		p += n;
		size -= n;
	}
	return (0);
}

/*
 * The state goes from a thread so a new server that stops reading can't hold
 * this one up: the wait for its answer times out and ends it.
 */
struct upgrade_write {
	HANDLE		 h;
	const void	*data;
	uint64_t	 size;
};

static DWORD WINAPI
upgrade_writer(LPVOID arg)
{
	struct upgrade_write	*uw = arg;

	if (upgrade_write_all(uw->h, &uw->size, sizeof uw->size) == 0)
		upgrade_write_all(uw->h, uw->data, (size_t)uw->size);
	return (0);
}

/* Wait for the new server's line: "ok" once it holds everything. */
static int
upgrade_wait_ack(HANDLE ack, HANDLE child, char **cause)
{
	uint64_t	 start = get_timer();
	char		 line[512];
	size_t		 len = 0;
	DWORD		 avail, n;

	for (;;) {
		if (PeekNamedPipe(ack, NULL, 0, NULL, &avail, NULL) &&
		    avail != 0) {
			if (!ReadFile(ack, line + len, 1, &n, NULL) || n == 0)
				break;
			if (line[len] == '\n') {
				line[len] = '\0';
				if (strcmp(line, "ok") == 0)
					return (0);
				*cause = xstrdup(line);
				return (-1);
			}
			if (++len == sizeof line - 1)
				break;
			continue;
		}
		if (WaitForSingleObject(child, 10) == WAIT_OBJECT_0) {
			*cause = xstrdup("the new server exited");
			return (-1);
		}
		if (get_timer() - start > UPGRADE_ACK_TIMEOUT) {
			*cause = xstrdup("the new server did not answer");
			return (-1);
		}
	}
	*cause = xstrdup("lost the new server");
	return (-1);
}

static int
upgrade_run(char **cause)
{
	SECURITY_ATTRIBUTES	 sa = { sizeof sa, NULL, TRUE };
	PROCESS_INFORMATION	 pi;
	HANDLE			 state_r, state_w, ack_r, ack_w, writer;
	struct evbuffer		*evb;
	struct client		*c;
	struct upgrade_write	 uw;

	if (upgrade_flush_clients() != 0) {
		*cause = xstrdup("a client is not reading");
		return (-1);
	}
	status_prompt_save_history();

	if (!CreatePipe(&state_r, &state_w, &sa, 0)) {
		*cause = xstrdup("can't create a pipe");
		return (-1);
	}
	if (!CreatePipe(&ack_r, &ack_w, &sa, 0)) {
		CloseHandle(state_r);
		CloseHandle(state_w);
		*cause = xstrdup("can't create a pipe");
		return (-1);
	}
	SetHandleInformation(state_w, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(ack_r, HANDLE_FLAG_INHERIT, 0);

	if (upgrade_spawn(state_r, ack_w, &pi, cause) != 0) {
		CloseHandle(state_r);
		CloseHandle(state_w);
		CloseHandle(ack_r);
		CloseHandle(ack_w);
		return (-1);
	}
	CloseHandle(state_r);
	CloseHandle(ack_w);

	log_debug("upgrade: started %s (pid %lu)", upgrade_exe, pi.dwProcessId);
	upgrade_step("upgrade-server hands over", "started the new build; "
	    "stopping the panes' consoles", (long)pi.dwProcessId);
	upgrade_stop_panes();
	upgrade_step("upgrade-server hands over", "saving the state and "
	    "handing over the pipes", (long)pi.dwProcessId);
	evb = evbuffer_new();
	writer = NULL;
	if (upgrade_save(evb, pi.hProcess, pi.dwProcessId, cause) == 0) {
		uw.h = state_w;
		uw.size = EVBUFFER_LENGTH(evb);
		uw.data = EVBUFFER_DATA(evb);
		writer = CreateThread(NULL, 0, upgrade_writer, &uw, 0, NULL);
		if (writer == NULL)
			*cause = xstrdup("can't send the new server its state");
	}
	log_debug("upgrade: state is %zu bytes", EVBUFFER_LENGTH(evb));

	if (*cause == NULL) {
		upgrade_step("upgrade-server hands over", "sent the state; "
		    "waiting for the new build to take everything over",
		    (long)pi.dwProcessId);
	}
	if (*cause == NULL && upgrade_wait_ack(ack_r, pi.hProcess, cause) == 0) {
		/*
		 * The new server holds every console and socket now. Nothing
		 * here may close one on the way out, so no exit handlers run.
		 */
		log_debug("upgrade: handed over to %s (pid %lu)", upgrade_exe,
		    pi.dwProcessId);
		flight_end("handed over to %lu", pi.dwProcessId);
		TerminateProcess(GetCurrentProcess(), 0);
	}

	TerminateProcess(pi.hProcess, 1);
	WaitForSingleObject(pi.hProcess, 5000);
	if (writer != NULL) {
		WaitForSingleObject(writer, INFINITE);
		CloseHandle(writer);
	}
	CloseHandle(state_w);
	evbuffer_free(evb);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	CloseHandle(ack_r);
	upgrade_resume_panes();
	win32_ipc_resume();
	TAILQ_FOREACH(c, &clients, entry)
		server_redraw_client(c);
	return (-1);
}
#else
/*
 * Start the new build as a child of this server, which it outlives. It keeps
 * every descriptor handed over at the same number, and the state pipe and
 * the answer pipe besides.
 */
static pid_t
upgrade_spawn(int state, int ack, char **cause)
{
	char	 env[64], *argv[7];	/* exe, -v, -v, -D, -S, path, NULL */
	pid_t	 pid;
	u_int	 i;
	int	 argc = 0;

	argv[argc++] = upgrade_exe;
	if (log_get_level() > 0)
		argv[argc++] = (char *)"-v";
	if (log_get_level() > 1)
		argv[argc++] = (char *)"-v";
	argv[argc++] = (char *)"-D";
	argv[argc++] = (char *)"-S";
	argv[argc++] = (char *)socket_path;
	argv[argc] = NULL;

	switch (pid = fork()) {
	case -1:
		xasprintf(cause, "can't fork: %s", strerror(errno));
		return (-1);
	case 0:
		for (i = 0; i < upgrade_nfds; i++)
			fcntl(upgrade_fds[i], F_SETFD, 0);
		fcntl(state, F_SETFD, 0);
		fcntl(ack, F_SETFD, 0);
		snprintf(env, sizeof env, "%d,%d", state, ack);
		setenv("TMUX_UPGRADE", env, 1);
		setsid();
		execv(upgrade_exe, argv);
		/* Said on the answer pipe, so the old build can say why. */
		dprintf(ack, "can't run %s: %s\n", upgrade_exe, strerror(errno));
		_exit(127);
	}
	return (pid);
}

static int
upgrade_write_all(int fd, const void *data, size_t size)
{
	const char	*p = data;
	ssize_t		 n;

	while (size != 0) {
		n = write(fd, p, size);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			return (-1);
		p += n;
		size -= n;
	}
	return (0);
}

/*
 * The new build closed its end of the state pipe before taking all of it
 * (write's error): why. It has ended or is ending, since it closes that end
 * only by exiting (a state it can't read it says on the answer pipe first), so
 * the read of the answer pipe and the wait for it are for its end: what it
 * said (an exec that failed, a state it couldn't read), else how it ended.
 * Reaped here, so nothing later kills its pid.
 */
static void
upgrade_lost_child(pid_t pid, int ack, int error, char **cause)
{
	char	 line[512], how[64];
	ssize_t	 n;
	size_t	 len = 0;
	int	 status = 0;
	pid_t	 waited;

	while (len < sizeof line - 1) {
		n = read(ack, line + len, sizeof line - 1 - len);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		len += n;
	}
	line[len] = '\0';
	line[strcspn(line, "\r\n")] = '\0';
	while ((waited = waitpid(pid, &status, 0)) == -1 && errno == EINTR)
		;
	if (waited != pid)
		strlcpy(how, "ended", sizeof how);
	else if (WIFEXITED(status))
		xsnprintf(how, sizeof how, "exited with status %d",
		    WEXITSTATUS(status));
	else if (WIFSIGNALED(status))
		xsnprintf(how, sizeof how, "ended by signal %d",
		    WTERMSIG(status));
	else
		strlcpy(how, "ended", sizeof how);
	xasprintf(cause, "can't send the new server its state (%s): it %s%s%s",
	    strerror(error), how, *line != '\0' ? ": " : "", line);
	log_debug("upgrade: new build (pid %ld) %s%s%s", (long)pid, how,
	    *line != '\0' ? ": " : "", line);
}

/* Wait for the new server's line: "ok" once it holds everything. */
static int
upgrade_wait_ack(int ack, char **cause)
{
	uint64_t	 start = get_timer();
	struct pollfd	 pfd = { .fd = ack, .events = POLLIN };
	char		 line[512];
	size_t		 len = 0;
	ssize_t		 n;

	for (;;) {
		if (get_timer() - start > UPGRADE_ACK_TIMEOUT) {
			*cause = xstrdup("the new server did not answer");
			return (-1);
		}
		if (poll(&pfd, 1, 100) <= 0)
			continue;
		n = read(ack, line + len, 1);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0) {
			*cause = xstrdup("the new server exited");
			return (-1);
		}
		if (line[len] == '\n') {
			line[len] = '\0';
			if (strcmp(line, "ok") == 0)
				return (0);
			*cause = xstrdup(line);
			return (-1);
		}
		if (++len == sizeof line - 1) {
			*cause = xstrdup("lost the new server");
			return (-1);
		}
	}
}

static int
upgrade_run(char **cause)
{
	struct evbuffer	*evb;
	struct client	*c;
	int		 state[2], ack[2];
	pid_t		 pid;
	uint64_t	 size;

	if (upgrade_flush_clients() != 0) {
		*cause = xstrdup("a client is not reading");
		return (-1);
	}
	status_prompt_save_history();

	free(upgrade_fds);
	upgrade_fds = NULL;
	upgrade_nfds = 0;
	upgrade_step("upgrade-server hands over", "stopping the panes", 0);
	upgrade_stop_panes();
	evb = evbuffer_new();
	if (upgrade_save(evb, -1, -1, cause) != 0)
		goto resume;
	log_debug("upgrade: state is %zu bytes", EVBUFFER_LENGTH(evb));

	if (pipe(state) != 0) {
		*cause = xstrdup("can't create a pipe");
		goto resume;
	}
	if (pipe(ack) != 0) {
		close(state[0]);
		close(state[1]);
		*cause = xstrdup("can't create a pipe");
		goto resume;
	}
	fcntl(state[1], F_SETFD, FD_CLOEXEC);
	fcntl(ack[0], F_SETFD, FD_CLOEXEC);
	pid = upgrade_spawn(state[0], ack[1], cause);
	close(state[0]);
	close(ack[1]);
	if (pid == -1) {
		close(state[1]);
		close(ack[0]);
		goto resume;
	}
	log_debug("upgrade: started %s (pid %ld)", upgrade_exe, (long)pid);
	upgrade_step("upgrade-server hands over", "started the new build; "
	    "sending the state", (long)pid);

	size = EVBUFFER_LENGTH(evb);
	if (upgrade_write_all(state[1], &size, sizeof size) != 0 ||
	    upgrade_write_all(state[1], EVBUFFER_DATA(evb), size) != 0) {
		upgrade_lost_child(pid, ack[0], errno, cause);
		close(state[1]);
		close(ack[0]);
		goto resume;
	}
	close(state[1]);

	if (*cause == NULL) {
		upgrade_step("upgrade-server hands over", "sent the state; "
		    "waiting for the new build to take everything over",
		    (long)pid);
	}
	if (*cause == NULL && upgrade_wait_ack(ack[0], cause) == 0) {
		/*
		 * The new server holds every pty and socket now. Nothing here
		 * may close one on the way out, so no exit handlers run.
		 */
		log_debug("upgrade: handed over to %s (pid %ld)", upgrade_exe,
		    (long)pid);
		flight_end("handed over to %ld", (long)pid);
		_exit(0);
	}
	kill(pid, SIGKILL);
	close(ack[0]);

resume:
	evbuffer_free(evb);
	upgrade_resume_panes();
	TAILQ_FOREACH(c, &clients, entry)
		server_redraw_client(c);
	return (-1);
}
#endif

/*
 * Waiting for reason, said once each time it changes: in the status, and in the
 * world's log with since when, so the log says what holds the hand-over (a
 * client's open menu, a running command) rather than only the debug log.
 */
static char	**upgrade_logged;	/* reasons this wait has logged */
static u_int	  upgrade_nlogged;

/* A wait is over (or starts): its reasons may be logged again. */
static void
upgrade_forget_logged(void)
{
	u_int	i;

	for (i = 0; i < upgrade_nlogged; i++)
		free(upgrade_logged[i]);
	free(upgrade_logged);
	upgrade_logged = NULL;
	upgrade_nlogged = 0;
}

static void
upgrade_set_waiting(char *reason)
{
	char		*status, when[32];
	time_t		 now;
	struct tm	*tm;
	u_int		 i;

	xasprintf(&status, "waiting: %s", reason);
	if (upgrade_status == NULL || strcmp(upgrade_status, status) != 0)
		upgrade_set_status("%s", status);
	free(status);

	/*
	 * Each reason once per wait: a wait that goes back and forth between
	 * a tool's request and an open menu logs each the first time, not every
	 * turn.
	 */
	for (i = 0; i < upgrade_nlogged; i++) {
		if (strcmp(upgrade_logged[i], reason) == 0)
			break;
	}
	if (i == upgrade_nlogged) {
		upgrade_logged = xreallocarray(upgrade_logged,
		    upgrade_nlogged + 1, sizeof *upgrade_logged);
		upgrade_logged[upgrade_nlogged++] = xstrdup(reason);
		now = time(NULL);
		if ((tm = localtime(&now)) == NULL ||
		    strftime(when, sizeof when, "%H:%M:%S", tm) == 0)
			strlcpy(when, "?", sizeof when);
		log_event("upgrade-server waits", "for", reason, "since", when,
		    (char *)NULL);
	}
	free(reason);
}

/*
 * The move itself, run from the event loop. A busy server waits for no timer:
 * what it waits on is the server's own state (a request running, a popup
 * open, a job), which changes only in a pass of its loop, and
 * server_upgrade_loop looks again after each.
 */
static void
upgrade_timer_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	char	*reason, *cause = NULL;

	if (upgrade_exe == NULL)
		return;
	if ((reason = upgrade_busy()) != NULL) {
		upgrade_set_waiting(reason);
		upgrade_waiting = 1;
		return;
	}
	upgrade_waiting = 0;
	if (upgrade_run(&cause) != 0) {
		log_event("upgrade-server failed", "why", cause, "after",
		    "this build carries on", (char *)NULL);
		upgrade_set_status("failed: %s", cause);
		server_add_message("upgrade to %s failed: %s", upgrade_exe,
		    cause);
		server_tool_move_failed(cause);
		/* A move that waited on this: its pending roles fail here. */
		server_move_upgrade_failed(cause);
		free(cause);
	}
	free(upgrade_exe);
	upgrade_exe = NULL;
}

/*
 * After each pass of the server's loop: if a move waits for a quiet moment and
 * this is one, it runs.
 */
void
server_upgrade_loop(void)
{
	char	*reason;

	if (!upgrade_waiting || upgrade_exe == NULL)
		return;
	if ((reason = upgrade_busy()) != NULL) {
		upgrade_set_waiting(reason);
		return;
	}
	upgrade_waiting = 0;
	if (upgrade_status != NULL &&
	    strncmp(upgrade_status, "waiting: ", 9) == 0) {
		log_event("upgrade-server goes on", "after", upgrade_status + 9,
		    (char *)NULL);
	}
	upgrade_forget_logged();
	event_active(&upgrade_timer, EV_TIMEOUT, 1);
}

/*
 * Ask for the server to move to another build once it is quiet: tried once
 * the command asking has finished, then after each pass of the loop while
 * the server is busy.
 */
int
server_upgrade_request(const char *exe, char **cause)
{
	struct timeval	tv = { 0 };
#ifdef _WIN32
	DWORD		attr;

	attr = GetFileAttributesA(exe);
	if (attr == INVALID_FILE_ATTRIBUTES ||
	    (attr & FILE_ATTRIBUTE_DIRECTORY)) {
		xasprintf(cause, "no such file: %s", exe);
		return (-1);
	}
#else
	if (*exe != '/' || access(exe, X_OK) != 0) {
		xasprintf(cause, "no such file: %s", exe);
		return (-1);
	}
#endif
	free(upgrade_exe);
	upgrade_exe = xstrdup(exe);
	upgrade_forget_logged();
	upgrade_set_status("waiting");
	if (!event_initialized(&upgrade_timer))
		evtimer_set(&upgrade_timer, upgrade_timer_callback, NULL);
	evtimer_add(&upgrade_timer, &tv);
	return (0);
}

/* "", "waiting[: reason]" or "failed: reason". */
const char *
server_upgrade_status(void)
{
	return (upgrade_status == NULL ? "" : upgrade_status);
}

/* The new server's side. */

#ifdef _WIN32
typedef HANDLE upgrade_pipe;
#else
typedef int upgrade_pipe;
#endif

static void
upgrade_answer(upgrade_pipe ack, const char *line)
{
	upgrade_write_all(ack, line, strlen(line));
	upgrade_write_all(ack, "\n", 1);
}

#ifdef _WIN32
static int
upgrade_read_state(HANDLE state, u_char **data, size_t *size)
{
	uint64_t	 n;
	size_t		 done = 0;
	DWORD		 got;

	if (!ReadFile(state, &n, sizeof n, &got, NULL) || got != sizeof n ||
	    n > (uint64_t)SIZE_MAX)
		return (-1);
	*data = xmalloc(n == 0 ? 1 : (size_t)n);
	while (done < n) {
		if (!ReadFile(state, *data + done, (DWORD)(n - done > 65536 ?
		    65536 : n - done), &got, NULL) || got == 0) {
			free(*data);
			return (-1);
		}
		done += got;
	}
	*size = (size_t)n;
	return (0);
}

#else
static int
upgrade_read_all(int fd, void *data, size_t size)
{
	char	*p = data;
	ssize_t	 n;

	while (size != 0) {
		n = read(fd, p, size);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			return (-1);
		p += n;
		size -= n;
	}
	return (0);
}

static int
upgrade_read_state(int state, u_char **data, size_t *size)
{
	uint64_t	n;

	if (upgrade_read_all(state, &n, sizeof n) != 0 ||
	    n > (uint64_t)SIZE_MAX)
		return (-1);
	*data = xmalloc(n == 0 ? 1 : (size_t)n);
	if (upgrade_read_all(state, *data, (size_t)n) != 0) {
		free(*data);
		return (-1);
	}
	*size = (size_t)n;
	return (0);
}
#endif

/*
 * Rebuild the server handed over in TMUX_UPGRADE and answer. Returns the
 * listening socket, or exits if this build can't take it over, leaving the
 * old server to carry on. Nothing handed over is read or written until the
 * old server is told: it may still need them.
 */
int
server_upgrade_restore(void)
{
	struct upgrade_reader	 r, o;
	struct window		*w;
	struct window_pane	*wp;
	struct client		*c;
	upgrade_pipe		 state, ack;
	u_char			*data;
	size_t			 size;
	char			*magic, *cause = NULL;
	uint32_t		 version;
#ifdef _WIN32
	unsigned long long	 hstate, hack;
	const void		*info;
	char			*nonces = NULL;
	const char		*text;
	uint64_t		 pipe, low = 0;
	uint32_t		 port;
	struct options_entry	*oe;
#else
	int			 istate, iack;
#endif
	u_int			 n, i, next_session, next_window, next_pane;
	int			 fd = -1;

#ifdef _WIN32
	if (sscanf(getenv("TMUX_UPGRADE"), "%llu,%llu", &hstate, &hack) != 2)
		exit(1);
	state = (HANDLE)(uintptr_t)hstate;
	ack = (HANDLE)(uintptr_t)hack;
	_putenv("TMUX_UPGRADE=");
#else
	if (sscanf(getenv("TMUX_UPGRADE"), "%d,%d", &istate, &iack) != 2)
		exit(1);
	state = istate;
	ack = iack;
	unsetenv("TMUX_UPGRADE");
#endif

	upgrade_step("upgrade-server takes over", "reading the old build's "
	    "state", 0);
	if (upgrade_read_state(state, &data, &size) != 0) {
		log_event("upgrade-server takes over", "step", "can't read the "
		    "state; the old build carries on", (char *)NULL);
		upgrade_answer(ack, "can't read the state");
		exit(1);
	}
	upgrade_step("upgrade-server takes over", "read the state; rebuilding "
	    "the sessions", 0);
#ifdef _WIN32
	CloseHandle(state);
#else
	close(state);
#endif
	r.p = data;
	r.left = size;
	r.error = 0;

	magic = upr_str(&r);
	version = upr_u32(&r);
	if (magic == NULL || strcmp(magic, UPGRADE_MAGIC) != 0 ||
	    version < 1 || version > UPGRADE_VERSION) {
		xasprintf(&cause, "state version %u is not %u", version,
		    UPGRADE_VERSION);
		goto fail;
	}
	free(magic);
	upgrade_version = version;

	/* Clients keep talking as they did, so they must be understood. */
	version = upr_u32(&r);
	if (version != PROTOCOL_VERSION) {
		xasprintf(&cause, "clients use protocol %u, not %u", version,
		    PROTOCOL_VERSION);
		goto fail;
	}

	server_upgrading = 1;

	/* This build's default key bindings are queued; set them first. */
	while (cmdq_next(NULL) != 0)
		/* nothing */;

	upr_obj(&r, &o);
#ifdef _WIN32
	pipe = upr_u64(&o);
	port = upr_u32(&o);
	nonces = upr_str(&o);
	info = upr_data(&o, &size);
	if (o.error || size != sizeof (WSAPROTOCOL_INFOW) ||
	    (fd = win32_socket_import(info)) == -1) {
		cause = xstrdup("can't take over the server's socket");
		goto fail;
	}
#else
	fd = (int)upr_u32(&o);
	if (o.error) {
		cause = xstrdup("can't take over the server's socket");
		goto fail;
	}
	fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif

	upr_obj(&r, &o);
	upr_time(&o, &start_time);
	next_session = upr_u32(&o);
	next_window = upr_u32(&o);
	next_pane = upr_u32(&o);

	options_upgrade_restore(&r, global_options);
	server_tool_kept_import();
#ifdef _WIN32
	win32_pane_names_import();
	/* The low pipe, if the old build handed it over (win32_ipc_export). */
	if ((oe = options_get_only(global_options, "@ordos-low-pipe")) != NULL) {
		text = options_get_string(global_options, "@ordos-low-pipe");
		if (text != NULL)
			low = strtoull(text, NULL, 10);
		options_remove_or_default(oe, -1, NULL);
	}
#endif
	upgrade_old_keys = upgrade_version == 1 &&
	    !upgrade_legacy_has_footer(&r);
	options_upgrade_restore(&r, global_s_options);
	options_upgrade_restore(&r, global_w_options);
	/*
	 * The old server's global environment replaces the one built from this
	 * process's environment at startup, which holds what was removed since.
	 * TMUX_UPGRADE is in the state of a server an older build took over:
	 * panes must not inherit it.
	 */
	environ_free(global_environ);
	global_environ = environ_create();
	upgrade_restore_environ(&r, global_environ);
	environ_unset(global_environ, "TMUX_UPGRADE");
	upgrade_restore_keys(&r);
	paste_upgrade_restore(&r);
	if (r.error) {
		cause = xstrdup("can't read the options");
		goto fail;
	}

	n = upr_u32(&r);
	for (i = 0; i < n && !r.error; i++)
		upgrade_restore_window(&r);
	if (r.error) {
		cause = xstrdup("can't rebuild the windows");
		goto fail;
	}
	n = upr_u32(&r);
	for (i = 0; i < n && !r.error; i++)
		upgrade_restore_session(&r);
	if (r.error) {
		cause = xstrdup("can't rebuild the sessions");
		goto fail;
	}
	window_set_next_ids(next_window, next_pane);
	next_session_id = next_session;
	RB_FOREACH(wp, window_pane_tree, &all_window_panes)
		window_copy_upgrade_apply(wp);

	n = upr_u32(&r);
	for (i = 0; i < n && !r.error; i++)
		upgrade_restore_client(&r);
	if (r.error) {
		cause = xstrdup("can't take over the clients");
		goto fail;
	}
	if (upgrade_restore_waits(&r) != 0) {
		cause = xstrdup("can't take over the waits on channels");
		goto fail;
	}
	free(data);
	cfg_finished = 1;
	status_prompt_load_history();

#ifdef _WIN32
	if (win32_ipc_import(socket_path, pipe, port, nonces, low) != 0) {
		cause = xstrdup("can't take over the discovery pipe");
		goto fail;
	}
	free(nonces);
#endif

	/*
	 * Hold every job the old build holds before it exits: a job whose last
	 * handle closes ends everything in it. The record's first: a pane whose
	 * program is a successor holds its first program's job, by that one's name
	 * (started.c), which no pid now running gives.
	 */
	started_adopt();
#ifdef _WIN32
	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->pid > 0 && wp->win32_pty != NULL)
			win32_pane_job_keep(wp->pid);
	}
#endif

	upgrade_answer(ack, "ok");
	upgrade_step("upgrade-server takes over", "holds everything; told the "
	    "old build, reading the panes", 0);
#ifdef _WIN32
	CloseHandle(ack);
#else
	close(ack);
#endif

	/* The old server has gone; start reading. */
#ifndef _WIN32
	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->fd == -1)
			continue;
		fcntl(wp->fd, F_SETFD, FD_CLOEXEC);
		window_pane_upgrade_event(wp);
		upgrade_give_input(wp);
	}
	TAILQ_FOREACH(c, &clients, entry) {
		fcntl(proc_peer_fd(c->peer), F_SETFD, FD_CLOEXEC);
		if (c->fd != -1)
			fcntl(c->fd, F_SETFD, FD_CLOEXEC);
		if (c->out_fd != -1)
			fcntl(c->out_fd, F_SETFD, FD_CLOEXEC);
	}
#else
	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->win32_pty == NULL)
			continue;
		wp->fd = win32_pty_resume(wp->win32_pty);
		if (wp->fd == -1) {
			wp->flags |= PANE_EXITED;
			continue;
		}
		window_pane_upgrade_event(wp);
		upgrade_give_input(wp);
		win32_process_watch(win32_pty_get_process(wp->win32_pty),
		    wp->pid);
	}
#endif
	upgrade_forget_input();
	recalculate_sizes();
	TAILQ_FOREACH(c, &clients, entry) {
		server_redraw_client(c);
		/* Ask each terminal again for what it reports, its colours too. */
		if (c->flags & CLIENT_TERMINAL)
			tty_send_requests(&c->tty);
	}
	server_upgrading = 0;
	/*
	 * programs.conf and the starts, queued only now: with the options the
	 * old build carried, @at-programs-started among them, so nothing the
	 * table already started is started again (key_bindings_init).
	 */
	at_defaults_late();
	session_set_changed();
	server_tool_moved();
	server_move_restored();
	RB_FOREACH(w, windows, &windows)
		window_update_focus(w);
	log_debug("upgrade: took over from the old server");
	return (fd);

fail:
	log_debug("upgrade: %s", cause);
	log_event("upgrade-server takes over", "step", "failed; the old build "
	    "carries on", "why", cause, (char *)NULL);
	upgrade_answer(ack, cause);
#ifdef _WIN32
	TerminateProcess(GetCurrentProcess(), 1);
#else
	_exit(1);
#endif
	return (-1);
}

/*
 * Moving one pane to another server. export-pane writes the pane as
 * upgrade-server hands it on, its console's handles already copied into the
 * other server, to a file split-window -M reads there. The program, its
 * console and its screen move; the pane left here says where they went.
 */
#define UPGRADE_PANE_MAGIC "tmux-pane"

int
server_upgrade_export_pane(struct window_pane *wp, pid_t pid, const char *path,
    char **cause)
{
#ifdef _WIN32
	struct evbuffer	*evb;
	HANDLE		 child;
	FILE		*f;
	size_t		 size;
	int		 saved, written = 0, handed;
	char		 job[192];
	uint64_t	 job_handle = 0;

	if (!win32_pty_can_export()) {
		*cause = xstrdup("this build's consoles can't be handed on");
		return (-1);
	}
	if (wp->win32_pty == NULL || wp->fd == -1 ||
	    (wp->flags & PANE_EXITED)) {
		*cause = xstrdup("the pane's program isn't running");
		return (-1);
	}
	child = OpenProcess(PROCESS_DUP_HANDLE, FALSE, (DWORD)pid);
	if (child == NULL) {
		xasprintf(cause, "can't open process %ld: error %lu", (long)pid,
		    GetLastError());
		return (-1);
	}

	window_pane_reset_mode_all(wp);
	upgrade_stop_pane(wp);
	evb = evbuffer_new();
	upw_str(evb, UPGRADE_PANE_MAGIC);
	upw_u32(evb, UPGRADE_VERSION);
	saved = (upgrade_save_pane(evb, wp, child) == 0);
	/*
	 * The pane's job goes with it (kb ordos-container-is-lifetime): the
	 * other server holds a copy from now, and this one lets go of its own,
	 * so the program lives as long as its pane, whichever world has it.
	 */
	handed = saved && win32_pane_job_hand(wp->pid, child, job, sizeof job,
	    &job_handle) == 0;
	if (saved) {
		upw_str(evb, handed ? job : "");
		upw_u64(evb, handed ? job_handle : 0);
	}
	if (saved && (f = fopen(path, "wb")) != NULL) {
		size = EVBUFFER_LENGTH(evb);
		written = (fwrite(EVBUFFER_DATA(evb), 1, size, f) == size);
		if (fclose(f) != 0)
			written = 0;
		if (!written)
			remove(path);
	}
	evbuffer_free(evb);
	if (handed && !written) {
		/* Not moved after all: take the job back, close the copy given. */
		win32_pane_job_keep_named(wp->pid, job);
		DuplicateHandle(child, (HANDLE)(uintptr_t)job_handle, NULL, NULL,
		    0, FALSE, DUPLICATE_CLOSE_SOURCE);
	}
	CloseHandle(child);
	if (!saved || !written) {
		if (!saved)
			xasprintf(cause, "can't hand the console to process %ld",
			    (long)pid);
		else
			xasprintf(cause, "can't write %s", path);
		upgrade_resume_pane(wp);
		return (-1);
	}

	/* The program is the other server's: let it go without ending it. */
	bufferevent_free(wp->event);
	wp->event = NULL;
	win32_pty_forget(wp->win32_pty);
	wp->win32_pty = NULL;
	wp->pid = 0;
	wp->status = 0;
	wp->flags |= PANE_EXITED|PANE_STATUSREADY;
	options_set_number(wp->options, "remain-on-exit", 1);
	options_set_string(wp->options, "remain-on-exit-format", 0,
	    "Moved to the tmux server with process %ld", (long)pid);
	server_destroy_pane(wp, 0);
	return (0);
#else
	(void)wp;
	(void)pid;
	(void)path;
	*cause = xstrdup("moving a pane is only on Windows");
	return (-1);
#endif
}

/*
 * Make wp, a pane split-window has just made with nothing in it, the pane
 * export-pane wrote to path, at wp's size.
 */
int
server_upgrade_import_pane(struct window_pane *wp, const char *path,
    char **cause)
{
#ifdef _WIN32
	struct upgrade_reader	 r, o;
	FILE			*f;
	u_char			*data;
	char			*magic, *job;
	long			 size;
	uint32_t		 version;
	uint64_t		 job_handle;
	u_int			 sx = wp->sx, sy = wp->sy;

	if ((f = fopen(path, "rb")) == NULL) {
		xasprintf(cause, "%s: %s", path, strerror(errno));
		return (-1);
	}
	if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0) {
		fclose(f);
		xasprintf(cause, "%s is empty", path);
		return (-1);
	}
	rewind(f);
	data = xmalloc(size);
	if (fread(data, 1, size, f) != (size_t)size) {
		fclose(f);
		free(data);
		xasprintf(cause, "%s: short read", path);
		return (-1);
	}
	fclose(f);

	r.p = data;
	r.left = size;
	r.error = 0;
	magic = upr_str(&r);
	version = upr_u32(&r);
	if (magic == NULL || strcmp(magic, UPGRADE_PANE_MAGIC) != 0 ||
	    version < 1 || version > UPGRADE_VERSION) {
		free(magic);
		free(data);
		xasprintf(cause, "%s is not a pane this build can take", path);
		return (-1);
	}
	free(magic);
	upgrade_version = version;

	upr_obj(&r, &o);
	upr_u32(&o);
	upgrade_read_pane(&o, wp, 1);
	/* The pane's job, handed with it: hold it before anything else. */
	job = upr_str(&r);
	job_handle = upr_u64(&r);
	if (!o.error && !r.error && wp->pid > 0)
		win32_pane_job_take(wp->pid, job == NULL ? "" : job, job_handle);
	free(job);
	free(data);

	/* The empty pane read nothing. */
	bufferevent_free(wp->event);
	wp->event = NULL;
	if (!o.error && wp->win32_pty != NULL)
		wp->fd = win32_pty_resume(wp->win32_pty);
	if (wp->fd == -1) {
		if (wp->win32_pty != NULL) {
			win32_pty_close(wp->win32_pty);
			wp->win32_pty = NULL;
		}
		upgrade_forget_input();
		*cause = xstrdup("can't take over the pane's console");
		return (-1);
	}
	window_pane_upgrade_event(wp);
	upgrade_give_input(wp);
	win32_process_watch(win32_pty_get_process(wp->win32_pty), wp->pid);
	window_copy_upgrade_apply(wp);
	window_pane_resize(wp, sx, sy);
	return (0);
#else
	(void)wp;
	(void)path;
	*cause = xstrdup("moving a pane is only on Windows");
	return (-1);
#endif
}

#endif /* HAVE_SERVER_UPGRADE */
