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
 * answer.h: typed answers (docs/split/interfaces.md 3.6).
 *
 * A command that prints also fills a typed answer when whoever queued it asked
 * for one. The commands call the answer_* functions; each does nothing (and
 * returns 0) unless the command's queue state has a sink, which the piece that
 * queued it set (command_state_set_sink; requests, turning what arrives into
 * the language's Answer). So the core depends on no language, and no piece's
 * command depends on requests.
 *
 * A record is a format tree the core made; the sink reads its fields with
 * format.h, and the core frees it.
 */

#ifndef ORDOS_ANSWER_H
#define ORDOS_ANSWER_H

#include "ordos/base.h"
#include "ordos/format.h"

struct command_item;

/*
 * A held answer (answer_hold): the data the sink gave, then one of the
 * language's messages by its Answer case (the sink owns it), or NULL and why
 * there is none.
 */
typedef void (*held_answer_cb)(void *, int, void *, const char *);

struct answer_sink {
	void	(*print)(struct command_item *, const char *, size_t);
	void	(*error)(struct command_item *, const char *);
	void	(*not_found)(struct command_item *);
	int	(*new_pane)(struct command_item *, unsigned int pane);
	/* A tab: its number, its index in its session, a pane or ORDOS_NONE. */
	int	(*new_tab)(struct command_item *, unsigned int, unsigned int,
		    unsigned int);
	/* A session, and its current tab and pane, or ORDOS_NONE. */
	int	(*new_session)(struct command_item *, unsigned int, unsigned int,
		    unsigned int);
	int	(*query)(struct command_item *, struct format_record *);
	void	(*list)(struct command_item *);
	void	(*add_record)(struct command_item *, struct format_record *);
	int	(*options)(struct command_item *);
	/* An option: name, value as typed, inherited from a parent. */
	int	(*add_option)(struct command_item *, const char *,
		    struct format_typed *, int);
	int	(*environment)(struct command_item *);
	int	(*add_variable)(struct command_item *, const char *,
		    const char *, int);
	int	(*captured)(struct command_item *, const char *, size_t);
	void	(*popup_closed)(struct command_item *, int);
	/* A picker's rows as the picker program reads them, or NULL. */
	char	*(*picker_rows)(struct command_item *, size_t *);
	void	(*picked)(struct command_item *, int, const char *, size_t);
	/*
	 * One of the language's own answers a piece's command builds (a
	 * protobuf-c message, by its Answer case): the sink owns it from here.
	 */
	void	(*message)(struct command_item *, int, void *);
	/*
	 * A command whose answer only waits for an event asks to give it later,
	 * off its asker's queue (answer_hold): 1 with the callback and data that
	 * answer it, 0 if the asker can't take it so.
	 */
	int	(*hold)(struct command_item *, unsigned int, int,
		    held_answer_cb *, void **);
};

/* The core's side: called by commands; 0 when nobody asked for an answer. */
int	 answer_wanted(struct command_item *);
/* What the piece that set the sink keeps on the item's queue state. */
void	*answer_data(struct command_item *);

/*
 * Answer with a message of the language's (answer.h's sink, message): the core
 * passes it on without reading it, or frees it with free_fn when no sink takes
 * it. 1 if a sink took it.
 */
int	 answer_message(struct command_item *, int, void *,
	    void (*)(void *));

/*
 * A wait for what a window shows (wait-shown, window-picture) answers later,
 * off its asker's queue, so a move never waits for it (a request that only
 * waits for an event is not work in progress): 1 with the callback and data
 * the command answers through instead of its item, which it then finishes at
 * once; 0 if its asker can't take an answer so (a tmux client, a Batch), and
 * the command waits as before. The window it waits on is named, and whether
 * the wait is carried by a move (wait-shown) or answered at the hand-over
 * with an error (window-picture, whose half-taken picture is never given).
 */
int	 answer_hold(struct command_item *, unsigned int, int,
	    held_answer_cb *, void **);

/*
 * The held waits, which the window piece answers: carried resumes, on the new
 * build, one the old build held (its window, whether it is a wait-shown, and
 * the held answer's callback and data); cancel forgets one whose asker has
 * gone.
 */
struct shown_waits {
	void	(*carried)(unsigned int, int, held_answer_cb, void *);
	void	(*cancel)(void *);
};
void	 shown_waits_register(const struct shown_waits *);
void	 shown_wait_carried(unsigned int, int, held_answer_cb, void *);
void	 shown_wait_cancel(void *);

#endif /* ORDOS_ANSWER_H */
