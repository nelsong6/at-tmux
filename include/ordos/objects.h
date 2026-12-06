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
 * objects.h: sessions, tabs, panes and clients by number (docs/split/
 * interfaces.md 2.1 and 2.2). A piece holds numbers, never the core's
 * structs, and asks the core what it needs; its own state about an object it
 * keys by the number and drops when the core says the object is gone
 * (events.h). Numbers: session $N, tab @N, pane %N, and a client's, which the
 * core gives it when it connects.
 */

#ifndef ORDOS_OBJECTS_H
#define ORDOS_OBJECTS_H

#include "ordos/base.h"
#include "ordos/keys.h"

/* Whether the object exists. */
int		 session_exists(unsigned int);
int		 tab_exists(unsigned int);
int		 pane_exists(unsigned int);
int		 client_exists(unsigned int);

/* A client's name (client-<pid>), or NULL. */
const char	*client_name(unsigned int);
/* A client by its name, or ORDOS_NONE. */
unsigned int	 client_find(const char *);
/* The client a command with no target would use, or ORDOS_NONE. */
unsigned int	 client_best(void);
/* A client's process, or -1. */
long		 client_pid(unsigned int);
/* A client's terminal size; -1 if it has none. */
int		 client_size(unsigned int, unsigned int *, unsigned int *);
/* Show a message on a client's status line until a key. */
void		 client_show_message(unsigned int, const char *, ...)
		     ORDOS_PRINTF(2, 3);
/*
 * Show a message on a client's status line: for delay milliseconds (0 until
 * a key, -1 for display-time), its styles shown or not, keys going on to the
 * pane or not, and whether the status line keeps redrawing under it.
 */
void		 client_status_message(unsigned int, int, int, int, int,
		     const char *, ...) ORDOS_PRINTF(6, 7);
/* Draw a client's whole screen again. */
void		 client_redraw(unsigned int);
/* Why a client is being let go. */
enum client_leaving {
	CLIENT_LEAVING_SESSION_ENDED,	/* its session ended, or other */
	CLIENT_LEAVING_SERVER_ENDED,
	CLIENT_LEAVING_REPLACED,
	CLIENT_LEAVING_DETACHED
};
/*
 * Why a client is being let go, and the message with it: the session it was
 * detached from, or why its session ended; NULL for none.
 */
enum client_leaving client_leaving(unsigned int, const char **);

/*
 * A window as a client (the window link): what it says of itself as it
 * attaches, then its input. Each is the core's own handling of a client.
 */
struct client_window_facts {
	int			 read_only;
	int			 ignore_size;
	const char		*cwd;		/* "" for none: home */
	long			 pid;
	const char *const	*names;		/* its environment */
	const char *const	*values;
	size_t			 nenvironment;
};
/* It is a window: its flags, folder, process, environment, terminal name. */
void		 client_become_window(unsigned int,
		     const struct client_window_facts *);
/* Its terminal is set up blank, 80 by 24, drawn by a backend. */
void		 client_window_tty(unsigned int);
/* Its size (0 for 80 or 24) and cell size in pixels. */
void		 client_window_size(unsigned int, unsigned int, unsigned int,
		     unsigned int, unsigned int);
/* It is identified and named. */
void		 client_identify_window(unsigned int);
/* The first client to come loads the configuration. */
void		 client_start_config(unsigned int);
enum terminal_theme {
	TERMINAL_THEME_UNKNOWN,
	TERMINAL_THEME_LIGHT,
	TERMINAL_THEME_DARK
};
/* Its terminal's theme; its session's panes are told of a change. */
void		 client_set_theme(unsigned int, enum terminal_theme);
int		 client_is_attached(unsigned int);
/* Whether it is on its way out, and send it out. */
int		 client_is_exiting(unsigned int);
void		 client_exit(unsigned int);
/* Whether it runs below the server's integrity level. */
int		 client_is_low_trust(unsigned int);
/* A key it pressed, with the text it typed if any. */
void		 client_key(unsigned int, key_code, const char *, size_t);
/* The key a piece of text is (KEYC_NONE empty, KEYC_UNKNOWN none). */
key_code	 key_of_text(const char *);
enum client_mouse_button {
	CLIENT_MOUSE_NONE,
	CLIENT_MOUSE_LEFT,
	CLIENT_MOUSE_MIDDLE,
	CLIENT_MOUSE_RIGHT,
	CLIENT_MOUSE_WHEEL_UP,
	CLIENT_MOUSE_WHEEL_DOWN,
	CLIENT_MOUSE_WHEEL_LEFT,
	CLIENT_MOUSE_WHEEL_RIGHT,
	CLIENT_MOUSE_8,
	CLIENT_MOUSE_9,
	CLIENT_MOUSE_10,
	CLIENT_MOUSE_11
};
enum client_mouse_action {
	CLIENT_MOUSE_PRESS,
	CLIENT_MOUSE_RELEASE,
	CLIENT_MOUSE_MOTION
};
struct client_mouse_event {
	enum client_mouse_button button;
	enum client_mouse_action action;
	int			 shift;
	int			 meta;
	int			 ctrl;
	unsigned int		 col;
	unsigned int		 row;
};
/* A mouse event on its screen. */
void		 client_mouse(unsigned int, const struct client_mouse_event *);
/* Text it pasted, to its active pane as a bracketed paste. */
void		 client_paste(unsigned int, const char *, size_t);
/* It gained or lost the focus. */
void		 client_focus(unsigned int, int);
/* It was resized: sizes, overlays and its screen follow. */
void		 client_resized(unsigned int, unsigned int, unsigned int,
		     unsigned int, unsigned int);
/* Its answer to a clipboard request. */
void		 client_clipboard_answer(unsigned int, const char *, size_t);
/* It asks to be detached. */
void		 client_detach_asked(unsigned int);

/* A session's name, or NULL. */
const char	*session_name(unsigned int);

/* A client's kind and state. */
int		 client_is_dead(unsigned int);
int		 client_is_tool(unsigned int);
/* A tmux client that identified itself, or a window: not a tool. */
int		 client_is_identified(unsigned int);
/* The session a client is on, or ORDOS_NONE. */
unsigned int	 client_session(unsigned int);
/* A connection that sent a request is a tool's: no terminal, tool-<pid>. */
void		 client_become_tool(unsigned int, long);
/* A tool's carried across a move: named again, with no terminal. */
void		 client_rename_tool(unsigned int);
/* The folder programs a client starts start in. */
int		 client_has_cwd(unsigned int);
void		 client_set_cwd(unsigned int, const char *);
/* Keep a client's state while a piece holds its number past its end. */
void		 client_hold(unsigned int);
void		 client_release(unsigned int);

/*
 * The live pane holding a process: its program is the process or one of its
 * parents (in that order, pane by pane), or its terminal is tty (Unix);
 * ORDOS_NONE if none.
 */
unsigned int	 pane_of_process(long, const long *, size_t, const char *);
/*
 * Whether one of these processes is a job of the world's or one another piece
 * owns (process_owner_register): 1 with *over the pane it shows over plus 1
 * (0 for none).
 */
int		 process_owner(const unsigned int *, size_t, unsigned int *);
void		 process_owner_register(int (*)(const unsigned int *, size_t,
		     unsigned int *));
/* A pane's program's end: 1 with its exit status or signal name if known. */
int		 pane_exit(unsigned int, int *, const char **);

/* Whether the world is handing itself to another build right now. */
int		 world_handing_over(void);

/* The tab a pane is in, or ORDOS_NONE. */
unsigned int	 pane_tab(unsigned int);
/* A tab's name, or NULL. */
const char	*tab_name(unsigned int);
/*
 * The input on its way into a pane's program: bytes queued, and for how long
 * (ms) writing to its console has been blocked. -1 if the pane has none.
 */
int		 pane_input_state(unsigned int, size_t *, uint64_t *);

/* A client that is a window (its drawing goes as cells). */
int		 client_is_window(unsigned int);
/*
 * The first client still connected whose process is pid (only a window's with
 * window set), or ORDOS_NONE.
 */
unsigned int	 client_of_process(long, int);
/* A client's current pane (its session's current tab's), or ORDOS_NONE. */
unsigned int	 client_active_pane(unsigned int);
/*
 * The pane a tool client's caller is in: 0 with it, 1 for a caller in this
 * world in no pane, -1 for none or not a tool. The piece that knows a tool's
 * caller (requests) answers it (client_caller_register).
 */
int		 client_caller_pane(unsigned int, unsigned int *);
void		 client_caller_register(int (*)(unsigned int, unsigned int *));

/* A pane's program's process, or -1. */
long		 pane_pid(unsigned int);
/* The first pane whose program is pid (only one not yet exited with live). */
unsigned int	 pane_of_pid(long, int);
/* A copy of the words a pane runs (words_free): 0, or -1 for no pane. */
int		 pane_words(unsigned int, int *, char ***);
/*
 * The words a pane's shell runs its one command line with ("<shell>" /c or -c
 * "<line>"), as words_free frees: 0, or -1 for no pane, no shell or a pane of
 * other than one word.
 */
int		 pane_shell_words(unsigned int, int *, char ***);
/*
 * Whether a pane's one command line is started as its own process from its
 * words rather than handed to the pane's shell: 0 with the words (words_free),
 * or -1 for a shell line. The piece that knows the world's roles (roles)
 * answers it (pane_line_register); with none registered, every line is the
 * shell's.
 */
int		 pane_line_words(const char *, int *, char ***);
void		 pane_line_register(int (*)(const char *, int *, char ***));
/* The folder a pane's program started in, or NULL. */
const char	*pane_folder(unsigned int);
/* Read what a pane's program has written and the pane has not yet read. */
void		 pane_read_output(unsigned int);
/*
 * The text a pane's screen shows now, each row's trailing spaces left off, up
 * to its last row with anything on it, its last tail bytes at most.
 */
char		*pane_text(unsigned int, size_t);

struct environment;
/*
 * Start a program on a pane's own console as the pane's program from then on,
 * in the pane's job (Windows): 0 with its process (pid and handle), or -1 with
 * *cause set. cwd NULL or empty is the pane's folder.
 */
int		 pane_succeed(unsigned int, int, char **, const char *,
		     struct environment *, long *, void **, char **);
/* The pane's program is this process again (a successor that died, Windows). */
void		 pane_take_back(unsigned int, void *, long);

/* A key's name is one tmux knows (bind-key's). */
int		 key_known(const char *);

/*
 * Queue, after what the server queues as it starts, the session set's start:
 * the restore of the last set, then these commands (held while the set's
 * folder can't be read).
 */
void		 session_set_queue_started(const char *);
/* The session set changed: it is saved again. */
void		 session_set_changed(void);

/*
 * Every client the core has connected, in its order: their number, and the
 * numbers in *list (freed by the caller).
 */
unsigned int	 client_list(unsigned int **);
/* A control client (-C). */
int		 client_is_control(unsigned int);
/* A client's current tab (its session's), or ORDOS_NONE. */
unsigned int	 client_tab(unsigned int);
/*
 * The part of its current tab a client shows: offset and size; 1 if only a
 * part of the tab fits.
 */
int		 client_tab_view(unsigned int, unsigned int *, unsigned int *,
		     unsigned int *, unsigned int *);
/*
 * The rows a client's screen draws above its tab: its status lines (or a
 * message or prompt) when they are at the top, else 0.
 */
unsigned int	 client_rows_above(unsigned int);

/*
 * Press a key, by its name, on a client as its root table binds it, as the
 * person would; nothing if it is unbound.
 */
void		 client_press(unsigned int, const char *);
/* When a client was last used, in microseconds; 0 for no client. */
uint64_t	 client_activity(unsigned int);

/* Every tab, by number in order: their number, the numbers in *list. */
unsigned int	 tab_list(unsigned int **);
/* A tab's size: 0, or -1 for no tab. */
int		 tab_size(unsigned int, unsigned int *, unsigned int *);
/* A tab's active pane, or ORDOS_NONE. */
unsigned int	 tab_active_pane(unsigned int);
/* A tab's panes in their order: their number, the numbers in *list. */
unsigned int	 tab_panes(unsigned int, unsigned int **);
/* A pane's place in its tab and its size: 0, or -1 for no pane. */
int		 pane_place(unsigned int, unsigned int *, unsigned int *,
		     unsigned int *, unsigned int *);
/* Whether a pane shows (its tab is not zoomed to another). */
int		 pane_visible(unsigned int);
/*
 * A pane's spare-space request (ATT-37), the pane row its program asked for
 * spare space above, UINT_MAX for none; set it. The window link's, kept in the
 * pane until the move carries each piece's own (step 4).
 */
unsigned int	 pane_spare_row(unsigned int);
void		 pane_set_spare_row(unsigned int, unsigned int);

/*
 * The move's calls (ORD-23 step 5): a pane's program and its respawn, a
 * window replaced by another build's, and a notice shown on a client.
 */
struct command_item;
/* Whether a pane's program runs: its console open, not exited, with a pid. */
int		 pane_running(unsigned int);
/* Whether a pane's program has exited (remain-on-exit keeping the pane). */
int		 pane_is_exited(unsigned int);
/*
 * Respawn a pane with these words, a program's argv as it reads them (on
 * Windows each is quoted for the pane's command line, as a tool's are), ending
 * what runs there (respawn-pane -k), for the command item asking (or NULL): 0,
 * or -1 with why.
 */
int		 pane_respawn(unsigned int, int, char **, struct command_item *,
		     char **);
/* Remove a pane whose program has gone, as its end would have. */
void		 pane_destroy(unsigned int);
/* Whether a client's terminal has the focus. */
int		 client_is_focused(unsigned int);
/* A live client exits as replaced: a window the move starts anew. */
void		 client_replace(unsigned int);
/* One line of a client's menu: a name, or NULL for a separator; its key. */
struct client_menu_line {
	const char	*name;	/* "-text" for a line that can't be chosen */
	key_code	 key;	/* KEYC_NONE for none */
};
/*
 * Show a menu centred on a client; choice is called once with the line chosen
 * (UINT_MAX for none) and the key, when it closes. 0, or -1 when the client is
 * too small for it (choice is not called).
 */
int		 client_menu(unsigned int, const char *,
		     const struct client_menu_line *, unsigned int,
		     void (*)(unsigned int, key_code, void *), void *);
/* Close what overlays a client (a menu: its choice is called with none). */
void		 client_clear_overlay(unsigned int);

#endif /* ORDOS_OBJECTS_H */
