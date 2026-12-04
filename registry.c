/*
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

/*
 * The core's extension points (ORD-23, docs/split/interfaces.md section 3):
 * what a piece registers at start, kept here, and called through by the core,
 * which never names a piece.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "ordos/command.h"
#include "ordos/connection.h"
#include "ordos/draw.h"
#include "ordos/events.h"
#include "ordos/format.h"
#include "ordos/handover.h"
#include "ordos/options.h"
#include "ordos/popup.h"

/*
 * Commands (3.1). A public entry becomes one of the core's, whose exec calls
 * the piece's with the core's command and item under the public names.
 */
struct registry_command {
	struct cmd_entry		 entry;	/* first: the core sees this */
	const struct command_entry	*public;
};

struct registry_noun {
	char	*noun;
	char	*piece;
	char	*also;		/* one more piece adding verbs, or NULL */
	int	 shared;
};
static struct registry_noun	*registry_nouns;
static u_int			 registry_nnouns;

static struct registry_noun *registry_noun_add(const char *, const char *);

/*
 * The nouns of the core's own commands, which are the sessions piece's (kb
 * ordos-command-names), and ordos, whose verbs ordos itself, the move,
 * sessions and the entry each add.
 */
static const char *registry_sessions_nouns[] = {
	"bar", "buffer", "channel", "client", "command", "config",
	"environment", "hook", "key", "layout", "menu", "message", "option",
	"palette", "pane", "picker", "popup", "session", "shell", "sound", "tab"
};
static const char *registry_shared_nouns[] = { "ordos" };

/*
 * The sessions piece's nouns another piece adds a verb under: session
 * system (make-system-session, the at menu's system session) is the roles
 * piece's (ORD-23).
 */
static const struct {
	const char	*noun;
	const char	*piece;
} registry_noun_also[] = {
	{ "session", "roles" }
};

static struct registry_noun *
registry_noun_find(const char *noun)
{
	static int		 known;
	struct registry_noun	*rn;
	u_int			 i;

	if (!known) {
		known = 1;
		for (i = 0; i < nitems(registry_sessions_nouns); i++)
			registry_noun_add(registry_sessions_nouns[i], "sessions");
		for (i = 0; i < nitems(registry_shared_nouns); i++)
			registry_noun_add(registry_shared_nouns[i], NULL)->shared = 1;
		for (i = 0; i < nitems(registry_noun_also); i++) {
			rn = registry_noun_find(registry_noun_also[i].noun);
			rn->also = xstrdup(registry_noun_also[i].piece);
		}
	}
	for (i = 0; i < registry_nnouns; i++) {
		if (strcmp(registry_nouns[i].noun, noun) == 0)
			return (&registry_nouns[i]);
	}
	return (NULL);
}

static struct registry_noun *
registry_noun_add(const char *noun, const char *piece)
{
	struct registry_noun	*rn;

	registry_nouns = xreallocarray(registry_nouns, registry_nnouns + 1,
	    sizeof *registry_nouns);
	rn = &registry_nouns[registry_nnouns++];
	rn->noun = xstrdup(noun);
	rn->piece = (piece == NULL ? NULL : xstrdup(piece));
	rn->also = NULL;
	rn->shared = 0;
	return (rn);
}

void
command_noun_share(const char *noun)
{
	struct registry_noun	*rn;

	rn = registry_noun_find(noun);
	if (rn == NULL)
		rn = registry_noun_add(noun, NULL);
	rn->shared = 1;
}

const char *
command_noun_owner(const char *noun)
{
	struct registry_noun	*rn;

	rn = registry_noun_find(noun);
	return (rn == NULL ? NULL : rn->piece);
}

static enum cmd_retval
registry_command_exec(struct cmd *self, struct cmdq_item *item)
{
	const struct registry_command	*rc;

	rc = (const struct registry_command *)cmd_get_entry(self);
	return ((enum cmd_retval)rc->public->exec((struct command *)self,
	    (struct command_item *)item));
}

/* Whether a command is typed by this name or alias already. */
static int
registry_command_taken(const char *name)
{
	const struct cmd_entry	**loop;

	for (loop = cmd_table; *loop != NULL; loop++) {
		if (strcmp((*loop)->name, name) == 0)
			return (1);
		if ((*loop)->alias != NULL && strcmp((*loop)->alias, name) == 0)
			return (1);
	}
	return (0);
}

/* Whether a command is named by this noun and verb already. */
static int
registry_command_spoken(const char *noun, const char *verb)
{
	const char	*words[2] = { noun, verb };
	u_int		 used;

	return (cmd_find_exact_words(2, words, &used) != NULL && used == 2);
}

void
command_register(const struct command_entry *ce)
{
	struct registry_command	*rc;
	struct registry_noun	*rn;
	const char		*piece = ce->piece;

	if (piece == NULL || ce->name == NULL || ce->exec == NULL)
		fatalx("command entry without piece, name or exec");
	if (registry_command_taken(ce->name))
		fatalx("%s: command %s is taken", piece, ce->name);
	if (ce->alias != NULL && registry_command_taken(ce->alias))
		fatalx("%s: command alias %s is taken", piece, ce->alias);
	if ((ce->noun == NULL) != (ce->verb == NULL))
		fatalx("%s: command %s has a noun or a verb alone", piece, ce->name);
	if (ce->noun != NULL && registry_command_spoken(ce->noun, ce->verb))
		fatalx("%s: command %s %s is taken", piece, ce->noun, ce->verb);
	if (ce->noun != NULL) {
		rn = registry_noun_find(ce->noun);
		if (rn == NULL)
			rn = registry_noun_add(ce->noun, piece);
		else if (rn->piece == NULL)
			rn->piece = xstrdup(piece);
		else if (!rn->shared && strcmp(rn->piece, piece) != 0 &&
		    (rn->also == NULL || strcmp(rn->also, piece) != 0)) {
			fatalx("%s: noun %s belongs to %s", piece, ce->noun,
			    rn->piece);
		}
	}

	rc = xcalloc(1, sizeof *rc);
	rc->public = ce;
	rc->entry.name = ce->name;
	rc->entry.alias = ce->alias;
	rc->entry.noun = ce->noun;
	rc->entry.verb = ce->verb;
	rc->entry.args.template = ce->args == NULL ? "" : ce->args;
	rc->entry.args.lower = ce->lower;
	rc->entry.args.upper = ce->upper;
	rc->entry.args.cb = NULL;
	rc->entry.usage = ce->usage == NULL ? "" : ce->usage;
	rc->entry.source.flag = ce->source.flag;
	rc->entry.source.type = (enum cmd_find_type)ce->source.type;
	rc->entry.source.flags = ce->source.flags;
	rc->entry.target.flag = ce->target.flag;
	rc->entry.target.type = (enum cmd_find_type)ce->target.type;
	rc->entry.target.flags = ce->target.flags;
	rc->entry.flags = ce->flags;
	rc->entry.exec = registry_command_exec;
	cmd_table_add(&rc->entry);
	log_debug("%s registers command %s (%s %s)", piece, ce->name,
	    ce->noun == NULL ? "-" : ce->noun, ce->verb == NULL ? "-" : ce->verb);
}

/* The gate (3.7). */
static const struct command_gate	*registry_gate;

void
command_gate_set(const struct command_gate *gate)
{
	registry_gate = gate;
}

int
command_gate_command(struct cmd *cmd, char **cause)
{
	if (registry_gate == NULL || registry_gate->command == NULL)
		return (0);
	return (registry_gate->command((struct command *)cmd, cause));
}

int
command_gate_option(const char *name, int idx, const char *value,
    char **cause)
{
	if (registry_gate == NULL || registry_gate->option == NULL)
		return (0);
	return (registry_gate->option(name, idx, value, cause));
}

/* Events (3.2). */
struct registry_listener {
	event_listener	 fn;
	void		*data;
};
static struct registry_listener	*registry_listeners[EVENT_COUNT];
static u_int			 registry_nlisteners[EVENT_COUNT];

void
event_listen(enum event_kind kind, event_listener fn, void *data)
{
	struct registry_listener	*rl;

	if ((u_int)kind >= EVENT_COUNT)
		fatalx("event kind %d", kind);
	registry_listeners[kind] = xreallocarray(registry_listeners[kind],
	    registry_nlisteners[kind] + 1, sizeof *registry_listeners[kind]);
	rl = &registry_listeners[kind][registry_nlisteners[kind]++];
	rl->fn = fn;
	rl->data = data;
}

void
event_listen_first(enum event_kind kind, event_listener fn, void *data)
{
	struct registry_listener	*rl;

	event_listen(kind, fn, data);
	rl = registry_listeners[kind];
	memmove(rl + 1, rl, (registry_nlisteners[kind] - 1) * sizeof *rl);
	rl[0].fn = fn;
	rl[0].data = data;
}

void
event_facts_init(struct event_facts *ef, enum event_kind kind)
{
	memset(ef, 0, sizeof *ef);
	ef->kind = kind;
	ef->session = ef->tab = ef->pane = ef->client = ORDOS_NONE;
	ef->pid = -1;
}

int
event_raise(struct event_facts *ef)
{
	u_int	i;

	if ((u_int)ef->kind >= EVENT_COUNT)
		return (0);
	for (i = 0; i < registry_nlisteners[ef->kind]; i++) {
		registry_listeners[ef->kind][i].fn(ef,
		    registry_listeners[ef->kind][i].data);
	}
	return (ef->answer);
}

int
event_heard(enum event_kind kind)
{
	if ((u_int)kind >= EVENT_COUNT)
		return (0);
	return (registry_nlisteners[kind] != 0);
}

/* Options (3.3): a piece's entries join the core's table. */
void
option_table_register(const struct option_entry *entries, u_int n)
{
	struct options_table_entry	*copy;
	u_int				 i;

	copy = xcalloc(n, sizeof *copy);
	for (i = 0; i < n; i++) {
		if (options_table_find(entries[i].name) != NULL)
			fatalx("option %s is taken", entries[i].name);
		copy[i].name = entries[i].name;
		copy[i].alternative_name = entries[i].alternative_name;
		copy[i].type = (enum options_table_type)entries[i].type;
		copy[i].scope = entries[i].scope;
		copy[i].flags = entries[i].flags;
		copy[i].minimum = entries[i].minimum;
		copy[i].maximum = entries[i].maximum;
		copy[i].choices = entries[i].choices;
		copy[i].default_str = entries[i].default_str;
		copy[i].default_num = entries[i].default_num;
		copy[i].default_arr = entries[i].default_arr;
		copy[i].separator = entries[i].separator;
		copy[i].pattern = entries[i].pattern;
		copy[i].text = entries[i].text;
		copy[i].unit = entries[i].unit;
	}
	options_table_add(copy, n);
}

/* Formats (3.3). */
struct registry_format {
	const char	*name;
	format_field_cb	 cb;
};
static struct registry_format	*registry_formats;
static u_int			 registry_nformats;

void
format_register(const char *name, format_field_cb cb)
{
	struct registry_format	*rf;

	if (format_registered(name) != NULL)
		fatalx("format field %s is taken", name);
	registry_formats = xreallocarray(registry_formats,
	    registry_nformats + 1, sizeof *registry_formats);
	rf = &registry_formats[registry_nformats++];
	rf->name = name;
	rf->cb = cb;
}

format_field_cb
format_registered(const char *name)
{
	u_int	i;

	for (i = 0; i < registry_nformats; i++) {
		if (strcmp(registry_formats[i].name, name) == 0)
			return (registry_formats[i].cb);
	}
	return (NULL);
}

/* Connections (3.4). */
struct registry_connection {
	u_int			 first;
	u_int			 last;
	connection_handler	 fn;
};
static struct registry_connection	*registry_connections;
static u_int				 registry_nconnections;

void
connection_handle(u_int first, u_int last, connection_handler fn)
{
	struct registry_connection	*rc;
	u_int				 i;

	for (i = 0; i < registry_nconnections; i++) {
		rc = &registry_connections[i];
		if (first <= rc->last && last >= rc->first)
			fatalx("message types %u-%u are taken", first, last);
	}
	registry_connections = xreallocarray(registry_connections,
	    registry_nconnections + 1, sizeof *registry_connections);
	rc = &registry_connections[registry_nconnections++];
	rc->first = first;
	rc->last = last;
	rc->fn = fn;
}

/* Give a message to the piece that takes its type; 0 if none does. */
int
connection_dispatch(struct client *c, struct imsg *imsg)
{
	struct registry_connection	*rc;
	struct connection_message	 cm;
	u_int				 i, type = imsg->hdr.type;

	for (i = 0; i < registry_nconnections; i++) {
		rc = &registry_connections[i];
		if (type < rc->first || type > rc->last)
			continue;
		cm.type = type;
		cm.data = imsg->data;
		cm.size = imsg->hdr.len - IMSG_HEADER_SIZE;
		cm.fd = imsg_get_fd(imsg);
		rc->fn(c->id, &cm);
		return (1);
	}
	return (0);
}

int
connection_send(u_int client, u_int type, int fd, const void *data,
    size_t size)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL || c->peer == NULL)
		return (-1);
	return (proc_send(c->peer, type, fd, data, size));
}

int
connection_queued(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL || c->peer == NULL)
		return (0);
	return (proc_peer_queued(c->peer));
}

void
connection_end(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	if (c != NULL && c->peer != NULL)
		proc_kill_peer(c->peer);
}

unsigned int
connection_protocol_version(void)
{
	return (PROTOCOL_VERSION);
}

/* Drawing (3.5): backends are set on a client; taps and dialects listed. */
static const struct draw_tap		**registry_taps;
static u_int				  registry_ntaps;
static const struct terminal_dialect	**registry_dialects;
static u_int				  registry_ndialects;

void
draw_backend_set(u_int client, const struct draw_backend *backend)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL)
		return;
	c->tty.backend = backend;
	if (backend != NULL)
		c->tty.flags |= TTY_CELLS;
	else
		c->tty.flags &= ~TTY_CELLS;
}

void
draw_tap_register(const struct draw_tap *tap)
{
	registry_taps = xreallocarray(registry_taps, registry_ntaps + 1,
	    sizeof *registry_taps);
	registry_taps[registry_ntaps++] = tap;
}

void
terminal_dialect_register(const struct terminal_dialect *dialect)
{
	registry_dialects = xreallocarray(registry_dialects,
	    registry_ndialects + 1, sizeof *registry_dialects);
	registry_dialects[registry_ndialects++] = dialect;
}

int
draw_dialect_speaks(u_int client)
{
	u_int	i;

	for (i = 0; i < registry_ndialects; i++) {
		if (registry_dialects[i]->speaks != NULL &&
		    registry_dialects[i]->speaks(client))
			return (1);
	}
	return (0);
}

/* The terminal is set up: each dialect says hello. */
void
draw_dialect_hello(u_int client)
{
	u_int	i;

	for (i = 0; i < registry_ndialects; i++) {
		if (registry_dialects[i]->hello != NULL)
			registry_dialects[i]->hello(client);
	}
}

/*
 * Is the terminal's input a dialect's reply? 0 for a whole one (its length in
 * size), 1 for the start of one, -1 for none.
 */
int
draw_dialect_reply(u_int client, const char *buf, size_t len, size_t *size)
{
	u_int	i;
	int	n;

	*size = 0;
	for (i = 0; i < registry_ndialects; i++) {
		if (registry_dialects[i]->reply == NULL)
			continue;
		n = registry_dialects[i]->reply(client, buf, len, size);
		if (n != -1)
			return (n);
	}
	return (-1);
}

/* The terminal was closed. */
void
draw_dialect_reset(u_int client)
{
	u_int	i;

	for (i = 0; i < registry_ndialects; i++) {
		if (registry_dialects[i]->reset != NULL)
			registry_dialects[i]->reset(client);
	}
}

#ifdef ENABLE_SIXEL
/* Place cells of a virtual image through the first dialect that places. */
void
draw_dialect_place(u_int client, struct image *im, u_int x, u_int y, u_int sc,
    u_int sr, u_int nx, u_int ny)
{
	struct draw_picture	pic;
	u_int			i;

	pic.id = im->id;
	pic.at_id = im->at_id;
	pic.width = im->pwidth;
	pic.height = im->pheight;
	pic.cols = im->pcols;
	pic.rows = im->prows;
	pic.bpp = im->pbpp;
	pic.pixels = im->pixels;
	for (i = 0; i < registry_ndialects; i++) {
		if (registry_dialects[i]->place != NULL) {
			registry_dialects[i]->place(client, &pic, x, y, sc, sr,
			    nx, ny);
			return;
		}
	}
}
#endif

/* A virtual image is going. */
void
draw_dialect_drop(u_int at_id)
{
	u_int	i;

	for (i = 0; i < registry_ndialects; i++) {
		if (registry_dialects[i]->drop != NULL)
			registry_dialects[i]->drop(at_id);
	}
}

int
draw_terminal_open(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	return (c != NULL && (c->tty.flags & TTY_OPENED));
}

int
draw_terminal_blocked(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	return (c != NULL && (c->tty.flags & TTY_BLOCK));
}

/*
 * The model for a backend call that isn't handed one: a copy of its own, so
 * asking never overwrites the model a backend is moving the cursor in.
 */
const struct draw_terminal *
draw_terminal_of(u_int client)
{
	static struct draw_terminal	 dt;
	struct client			*c;

	c = client_by_id(client);
	if (c == NULL) {
		memset(&dt, 0, sizeof dt);
		return (&dt);
	}
	tty_draw_terminal_fill(&c->tty, &dt);
	return (&dt);
}

int
draw_terminal_started(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	return (c != NULL && (c->tty.flags & TTY_STARTED));
}

void
draw_terminal_begin(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL)
		return;
	c->tty.flags |= TTY_STARTED;
	tty_invalidate(&c->tty);
}

int
draw_terminal_take_inherited(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL || (~c->tty.flags & TTY_INHERITED))
		return (0);
	c->tty.flags &= ~TTY_INHERITED;
	return (1);
}

void
draw_terminal_discarding(u_int client)
{
	struct client	*c;

	c = client_by_id(client);
	if (c != NULL)
		c->tty.discarded++;
}

void
draw_terminal_block(u_int client, size_t discarded, u_int usec)
{
	struct client	*c;
	struct timeval	 tv = { .tv_usec = usec };

	c = client_by_id(client);
	if (c == NULL)
		return;
	c->discarded += discarded;
	c->tty.flags |= TTY_BLOCK;
	c->tty.discarded = 0;
	evtimer_add(&c->tty.timer, &tv);
}

void
draw_terminal_set_colours(u_int client, int fg, int bg)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL)
		return;
	c->tty.fg = fg;
	c->tty.bg = bg;
}

void
draw_terminal_write_whole(u_int client, const char *s)
{
	struct client	*c;

	c = client_by_id(client);
	if (c == NULL)
		return;
	tty_puts(&c->tty, s);
	c->tty.flags |= TTY_NOBLOCK;
}

/* Popup programs (3.8). */
static const struct popup_provider	*registry_popup;

void
popup_provider_register(const struct popup_provider *provider)
{
	registry_popup = provider;
}

const struct popup_provider *
popup_provider(void)
{
	return (registry_popup);
}

/* The move's parts (4.2), in the order registered. */
static const struct handover_part	**registry_parts;
static u_int				  registry_nparts;

void
handover_part_register(const struct handover_part *part)
{
	if (handover_part_find(part->name) != NULL)
		fatalx("hand-over part %s is taken", part->name);
	registry_parts = xreallocarray(registry_parts, registry_nparts + 1,
	    sizeof *registry_parts);
	registry_parts[registry_nparts++] = part;
}

const struct handover_part *
handover_part_at(u_int i)
{
	return (i < registry_nparts ? registry_parts[i] : NULL);
}

const struct handover_part *
handover_part_find(const char *name)
{
	u_int	i;

	for (i = 0; i < registry_nparts; i++) {
		if (strcmp(registry_parts[i]->name, name) == 0)
			return (registry_parts[i]);
	}
	return (NULL);
}

/* What the output taps hear (3.5), called where the core sends or drops. */
int
draw_tap_wanted(void)
{
	u_int	i;

	for (i = 0; i < registry_ntaps; i++) {
		if (registry_taps[i]->wanted != NULL &&
		    registry_taps[i]->wanted())
			return (1);
	}
	return (0);
}

void
draw_tap_sent(u_int client, const char *data, size_t size)
{
	u_int	i;

	for (i = 0; i < registry_ntaps; i++) {
		if (registry_taps[i]->sent != NULL)
			registry_taps[i]->sent(client, data, size);
	}
}

void
draw_tap_sent_cells(u_int client, const void *data, size_t size)
{
	u_int	i;

	for (i = 0; i < registry_ntaps; i++) {
		if (registry_taps[i]->sent_cells != NULL)
			registry_taps[i]->sent_cells(client, data, size);
	}
}

void
draw_tap_discarded(u_int client, size_t size)
{
	u_int	i;

	for (i = 0; i < registry_ntaps; i++) {
		if (registry_taps[i]->discarded != NULL)
			registry_taps[i]->discarded(client, size);
	}
}

/* How the last server ended (events.h), answered by whoever keeps it. */
static const struct ending_questions	*registry_ending;

void
ending_questions_register(const struct ending_questions *eq)
{
	registry_ending = eq;
}

enum ending_how
ending_ended(long long pid, long long seen, char **report, char **crash)
{
	*report = *crash = NULL;
	if (registry_ending == NULL || registry_ending->ended == NULL)
		return (ENDING_UNKNOWN);
	return (registry_ending->ended(pid, seen, report, crash));
}

int64_t
ending_signed_in(void)
{
	if (registry_ending == NULL || registry_ending->signed_in == NULL)
		return (0);
	return (registry_ending->signed_in());
}

/* Raise an event with only a text, or only a name. */
void
event_raise_text(enum event_kind kind, const char *text)
{
	struct event_facts	ef;

	event_facts_init(&ef, kind);
	ef.text = text;
	event_raise(&ef);
}

void
event_raise_name(enum event_kind kind, const char *name)
{
	struct event_facts	ef;

	event_facts_init(&ef, kind);
	ef.name = name;
	event_raise(&ef);
}

/* The process is crashing (fatal, or the platform's crash handler). */
void
server_crashing(const char *why)
{
	event_raise_text(EVENT_CRASHING, why);
}
