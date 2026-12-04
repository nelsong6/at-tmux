/* $OpenBSD$ */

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

#include <sys/types.h>

#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "roles.h"

/*
 * Programs that stay running and draw menus for the server (FZTA-25). Starting
 * a program in a popup for each menu cost 60 to 200 ms before it drew; one
 * already running draws in a few. A popup whose program is resident (popup
 * -S, display-palette -S) runs `program --serve` once, with no console, and
 * asks it for each menu over its standard input and output; what the menu
 * draws goes into the popup as a program's output would, and the popup's keys
 * go to it. fzt-automate's serve.go describes the frames.
 *
 * A resident that exits after running a while is started again at once, so
 * the next menu doesn't wait for it; one that exits soon after starting is
 * left until a menu asks for it, so a program that fails at once isn't
 * restarted in a loop.
 *
 * In a world (ordos.md 2.1) a resident is a role of the world's one file:
 * `<build>/ordos[.exe] <role> --serve`, the role its program's own name
 * (fzt-automate), the build the folder it was last started from (this sessions
 * role's own until a move says otherwise), so a restart after a crash runs the
 * same build. list-roles names it, so the move sees it as any role: when its
 * record changed, the move starts its replacement from the new build, which is
 * up once it says it serves: a 'U' frame (id 0, no data) as it starts serving.
 * Then the old copy is retired (no more menus; ended once the menus it has end);
 * a replacement that ends first is answered failed and the old copy serves on
 * (resident_move). In this repo's own tmux, with no world file, the program
 * runs as given.
 */

#define RESIDENT_HEADER 9

/*
 * The longest frame a resident sends: a menu's draw is a screen of output, far
 * less. A longer length is a resident gone wrong, not a frame to wait for.
 */
#define RESIDENT_FRAME_MAX (16U << 20)

/* The end of a synchronised update, which a menu's frame may hold alone. */
#define RESIDENT_SYNC_END "\033[?2026l"
#define RESIDENT_SYNC_END_LEN (sizeof RESIDENT_SYNC_END - 1)

/* A resident that ran this long before exiting is started again at once. */
#define RESIDENT_RESTART_AFTER 5

struct resident {
	char			*program;
	char			*folder;	/* its build's; NULL: this role's */
	struct job		*job;	/* the running program, or NULL */
	time_t			 started;
	int			 quit;	/* retired by a move */
	u_int			 menus;	/* menus open on it */
	u_int			 over;	/* its last menu's pane id + 1, or 0 */
	int			 busy;	/* in its own callback: not freed yet */
	int			 up;	/* it said it serves ('U') */
	char			*rejected; /* sent what can't be read: ended */
	struct resident		*replaces; /* a move's: the copy it replaces once up */
	resident_moved_cb	 moved;	/* the move waiting for it to be up */
	void			*moved_arg;

	TAILQ_ENTRY(resident)	 entry;
};
static TAILQ_HEAD(, resident) residents = TAILQ_HEAD_INITIALIZER(residents);

struct resident_menu {
	u_int			 id;
	struct resident		*r;
	struct popup_program	*job;	/* the popup's job */
	struct evbuffer		*out;	/* where its standard output goes */
	u_int			 sx;	/* the size the resident was last sent */
	u_int			 sy;

	TAILQ_ENTRY(resident_menu) entry;
};
static TAILQ_HEAD(, resident_menu) resident_menus =
    TAILQ_HEAD_INITIALIZER(resident_menus);
static u_int resident_next_id;

static void	resident_update_cb(struct job *);
static void	resident_complete_cb(struct job *);
static int	resident_start(struct resident *);

static void
resident_put32(u_char *p, uint32_t v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
	p[2] = (v >> 16) & 0xff;
	p[3] = (v >> 24) & 0xff;
}

static uint32_t
resident_get32(const u_char *p)
{
	return ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

/* Send a frame to a resident. */
static void
resident_send(struct resident *r, u_char kind, u_int id, const void *data,
    size_t len)
{
	struct bufferevent	*bev;
	u_char			 h[RESIDENT_HEADER];

	if (r->job == NULL)
		return;
	bev = job_get_event(r->job);
	h[0] = kind;
	resident_put32(h + 1, id);
	resident_put32(h + 5, len);
	bufferevent_write(bev, h, sizeof h);
	if (len != 0)
		bufferevent_write(bev, data, len);
}

static struct resident_menu *
resident_find_menu(u_int id)
{
	struct resident_menu	*rm;

	TAILQ_FOREACH(rm, &resident_menus, entry) {
		if (rm->id == id)
			return (rm);
	}
	return (NULL);
}

/* End a resident with no menus that has been replaced, and forget it. */
static void
resident_retire(struct resident *r)
{
	if (!r->quit || r->menus != 0 || r->busy)
		return;
	log_debug("%s: %s", __func__, r->program);
	TAILQ_REMOVE(&residents, r, entry);
	if (r->job != NULL)
		job_free(r->job);
	free(r->program);
	free(r->folder);
	free(r->rejected);
	free(r);
}

/* Where the file name starts in path, after its last separator. */
static const char *
resident_base(const char *path)
{
	const char	*slash = strrchr(path, '/'), *back = strrchr(path, '\\');

	if (back != NULL && (slash == NULL || back > slash))
		slash = back;
	return (slash == NULL ? path : slash + 1);
}

/* The role a resident is: its program's own name, without .exe. */
static char *
resident_role(const char *program)
{
	char	*role = xstrdup(resident_base(program));
	size_t	 len = strlen(role);

	if (len > 4 && strcasecmp(role + len - 4, ".exe") == 0)
		role[len - 4] = '\0';
	return (role);
}

/*
 * The folder r runs from: its build's; else, in a world, this sessions role's
 * own; else its program's.
 */
static char *
resident_folder(struct resident *r)
{
	char		 self[4096];
	const char	*path = r->program, *base;

	if (r->folder != NULL)
		return (xstrdup(r->folder));
	if (platform_world_file() != NULL) {
		if (platform_self_path(self, sizeof self) != 0)
			return (NULL);
		path = self;
	}
	base = resident_base(path);
	if (base == path)
		return (NULL);
	return (xstrndup(path, base - path - 1));
}

#ifdef _WIN32
#define RESIDENT_SEP '\\'
#else
#define RESIDENT_SEP '/'
#endif

/*
 * The words r runs with: in a world, its build's file with the role first; in
 * this repo's own tmux, its program (from its build's folder once a move gave
 * it one).
 */
static char **
resident_argv(struct resident *r, int *argc)
{
	const char	*world = platform_world_file();
	char		**argv, *folder;

	char		  cwd[PATH_MAX];

	argv = xcalloc(6, sizeof *argv);
	*argc = 0;
	if (world == NULL && r->folder == NULL)
		argv[(*argc)++] = xstrdup(r->program);
	else if ((folder = resident_folder(r)) == NULL)
		argv[(*argc)++] = xstrdup(r->program);
	else {
		xasprintf(&argv[(*argc)++], "%s%c%s", folder, RESIDENT_SEP,
		    world != NULL ? world : resident_base(r->program));
		if (world != NULL)
			argv[(*argc)++] = resident_role(r->program);
		free(folder);
	}
	argv[(*argc)++] = xstrdup("--serve");
	/*
	 * With -v, the resident writes one line per frame it reads and writes
	 * beside this role's own ordos-server-<pid>.log, in its working
	 * directory (fzt-automate 975c67c on; an older build ignores it).
	 */
	if (log_get_level() != 0 && getcwd(cwd, sizeof cwd) != NULL) {
		argv[(*argc)++] = xstrdup("--debug-log");
		argv[(*argc)++] = xstrdup(cwd);
	}
	return (argv);
}

/* The resident for program that takes new menus, started if need be. */
static struct resident *
resident_get(const char *program)
{
	struct resident	*r;

	/* A move's replacement takes menus only once it is up. */
	TAILQ_FOREACH(r, &residents, entry) {
		if (!r->quit && r->replaces == NULL &&
		    strcmp(r->program, program) == 0)
			break;
	}
	if (r == NULL) {
		r = xcalloc(1, sizeof *r);
		r->program = xstrdup(program);
		TAILQ_INSERT_TAIL(&residents, r, entry);
	}
	if (r->job == NULL && resident_start(r) != 0)
		return (NULL);
	return (r);
}

static int
resident_start(struct resident *r)
{
	char	**argv;
	int	  argc;

	argv = resident_argv(r, &argc);
	r->job = job_start(argc, argv, NULL, resident_update_cb,
	    resident_complete_cb, NULL, r, JOB_NOWAIT|JOB_KEEPWRITE, 0, 0);
	words_free(argc, argv);
	if (r->job == NULL) {
		log_message("a resident menu program didn't start", "program",
		    r->program, NULL);
		return (-1);
	}
	r->started = time(NULL);
	log_debug("%s: %s", __func__, r->program);
	return (0);
}

/*
 * The pane a menu is over (its popup's, id + 1): the resident remembers its last,
 * so a program it starts for a pick, once the menu has closed, answers with the
 * pane the menu was over (which-world, gap f).
 */
void
resident_menu_set_pane(struct resident_menu *rm, u_int id_plus_one)
{
	rm->r->over = id_plus_one;
}

/* The pane a resident's process answers with, id + 1; 0 for none or no resident. */
u_int
resident_over(struct popup_program *job)
{
	struct resident	*r;

	/*
	 * job.c asks with the job running a process (popup.h names it opaquely,
	 * popup_program), so it is compared by its address with the job running
	 * a resident's program, as before the split, when both were struct job.
	 */
	TAILQ_FOREACH(r, &residents, entry) {
		if ((void *)r->job == (void *)job)
			return (r->over);
	}
	return (0);
}

/* Start program as a resident if it isn't running, ahead of its first menu. */
int
resident_prepare(const char *program)
{
	return (resident_get(program) == NULL ? -1 : 0);
}

/* A menu's program has ended: tell its popup, with its exit code. */
static void
resident_menu_exit(struct resident_menu *rm, int code, const void *out,
    size_t outlen)
{
	struct popup_program	*job = rm->job;

	if (rm->out != NULL && outlen != 0)
		evbuffer_add(rm->out, out, outlen);
	rm->job = NULL;	/* the job is ending: no close frame */
	popup_program_exited(job, (code & 0xff) << 8);
}

/*
 * Each running resident as a role (list-roles, the move): its role, its pid, the
 * folder of the build it runs from, and its words.
 */
void
resident_roles(void (*cb)(void *, char *, pid_t, char *, int, char **),
    void *arg)
{
	struct resident	*r;
	char		**argv, *folder, *role;
	int		  argc;

	TAILQ_FOREACH(r, &residents, entry) {
		if (r->quit || r->job == NULL)
			continue;
		if ((folder = resident_folder(r)) == NULL)
			continue;
		argv = resident_argv(r, &argc);
		role = resident_role(r->program);
		cb(arg, role, job_get_pid(r->job), folder, argc, argv);
	}
}

/*
 * The move: a replacement for the resident whose process is pid starts from
 * folder's build. The old copy takes every menu until the new one says it is up
 * (its 'U' frame): then the old copy is retired (no more menus; ended once the
 * menus it has end), the new one takes every menu, and cb is told it is up. A
 * new copy that ends first is forgotten, the old copy never having stopped,
 * and cb is told it ended, with its exit (kb ordos-move-moved-means-running).
 * 0 with the new copy's pid, or -1 with why, the old copy untouched.
 */
int
resident_move(pid_t pid, const char *folder, resident_moved_cb cb, void *arg,
    pid_t *new_pid, char **cause)
{
	struct resident	*r, *nr;

	TAILQ_FOREACH(r, &residents, entry) {
		if (!r->quit && r->replaces == NULL && r->job != NULL &&
		    job_get_pid(r->job) == pid)
			break;
	}
	if (r == NULL) {
		*cause = xstrdup("the menu program is no longer running");
		return (-1);
	}
	nr = xcalloc(1, sizeof *nr);
	nr->program = xstrdup(r->program);
	nr->folder = xstrdup(folder);
	nr->replaces = r;
	nr->moved = cb;
	nr->moved_arg = arg;
	if (resident_start(nr) != 0) {
		xasprintf(cause, "its new copy didn't start from %s; the old "
		    "copy carries on", folder);
		free(nr->program);
		free(nr->folder);
		free(nr);
		return (-1);
	}
	TAILQ_INSERT_TAIL(&residents, nr, entry);
	*new_pid = job_get_pid(nr->job);
	log_debug("%s: %s from %s, pid %ld, up once it says so", __func__,
	    nr->program, folder, (long)*new_pid);
	return (0);
}

/* r says it serves: a move's replacement takes over from the copy it replaces. */
static void
resident_up(struct resident *r)
{
	struct resident		*old = r->replaces;
	resident_moved_cb	 cb = r->moved;

	if (r->up)
		return;
	r->up = 1;
	log_debug("%s: %s", __func__, r->program);
	if (old == NULL)
		return;
	r->replaces = NULL;
	r->moved = NULL;
	old->quit = 1;
	resident_retire(old);
	if (cb != NULL)
		cb(r->moved_arg, 1, 0);
}

/*
 * r sent what the sessions role can't read (a kind it doesn't send, a length
 * past any frame's): said once, and its process ended. What it sends from now
 * on is dropped unread; its end comes as any resident's (resident_complete_cb):
 * its menus end, a move waiting for it is answered failed with the old copy
 * serving, and it is not started again until a menu asks for it.
 */
static void
resident_reject(struct resident *r, struct job *job, const char *fmt, ...)
{
	va_list	 ap;
	pid_t	 pid = job_get_pid(job);

	va_start(ap, fmt);
	xvasprintf(&r->rejected, fmt, ap);
	va_end(ap);
	log_message("a resident menu program sent what can't be read; it is ended",
	    "program", r->program, "frame", r->rejected, NULL);
	if (pid > 0)
		kill(pid, SIGTERM);
}

/* Frames from a resident: what its menus draw, and their exits. */
static void
resident_update_cb(struct job *job)
{
	struct resident		*r = job_get_data(job);
	struct evbuffer		*evb = job_get_event(job)->input;
	struct resident_menu	*rm;
	const u_char		*p;
	u_char			 kind;
	u_int			 id;
	size_t			 len;
	int			 code;

	r->busy = 1;
	while (r->rejected == NULL && EVBUFFER_LENGTH(evb) >= RESIDENT_HEADER) {
		p = EVBUFFER_DATA(evb);
		kind = p[0];
		id = resident_get32(p + 1);
		len = resident_get32(p + 5);
		if (kind != 'D' && kind != 'U' && kind != 'X') {
			resident_reject(r, job, "kind 0x%02x, which no resident "
			    "sends (menu %u, %zu bytes)", kind, id, len);
			break;
		}
		if (len > RESIDENT_FRAME_MAX) {
			resident_reject(r, job, "%c for menu %u saying %zu bytes, "
			    "more than any frame's %u", kind, id, len,
			    RESIDENT_FRAME_MAX);
			break;
		}
		/* The rest of a frame still to come: read once it has. */
		if (EVBUFFER_LENGTH(evb) < RESIDENT_HEADER + len)
			break;
		p += RESIDENT_HEADER;

		rm = resident_find_menu(id);
		log_debug("%s: %s frame %c for menu %u (%zu bytes)%s", __func__,
		    r->program, kind, id, len, rm == NULL ? ", not open" : "");
		switch (kind) {
		case 'D':
			/*
			 * tcell writes the end of each synchronised update on
			 * its own, so every change came as a second frame
			 * holding only that, and the overlay was drawn again
			 * for it; it draws nothing, so once per change (a
			 * popup keeps no synchronised state to end).
			 */
			if (len == RESIDENT_SYNC_END_LEN &&
			    memcmp(p, RESIDENT_SYNC_END, len) == 0)
				break;
			if (rm != NULL)
				popup_program_output(rm->job, p, len);
			break;
		case 'U':
			resident_up(r);
			break;
		case 'X':
			if (rm != NULL) {
				code = len >= 4 ? (int)resident_get32(p) : 1;
				resident_menu_exit(rm, code, p + 4,
				    len >= 4 ? len - 4 : 0);
			}
			break;
		}
		evbuffer_drain(evb, RESIDENT_HEADER + len);
	}
	if (r->rejected != NULL)
		evbuffer_drain(evb, EVBUFFER_LENGTH(evb));
	r->busy = 0;
	resident_retire(r);
}

/* A resident has exited: its menus end with it. */
static void
resident_complete_cb(struct job *job)
{
	struct resident		*r = job_get_data(job);
	struct resident_menu	*rm, *rm1;
	const char		*why;
	char			*text, code[16];
	int			 status = job_get_status(job);
	resident_moved_cb	 cb;
	void			*arg;

	r->job = NULL;
	r->busy = 1;

	if (WIFEXITED(status))
		xsnprintf(code, sizeof code, "%d", WEXITSTATUS(status));
	else
		xsnprintf(code, sizeof code, "signal %d", WTERMSIG(status));
	if (!r->quit) {
		log_message("a resident menu program exited", "program",
		    r->program, "status", code, NULL);
	}

	TAILQ_FOREACH_SAFE(rm, &resident_menus, entry, rm1) {
		if (rm->r != r || rm->job == NULL)
			continue;
		why = "\r\nThe menu's program ended (";
		xasprintf(&text, "%s%s).\r\n", why, code);
		popup_program_output(rm->job, text, strlen(text));
		free(text);
		resident_menu_exit(rm, 1, NULL, 0);
	}

	r->busy = 0;
	/* A move's replacement that ended before it was up: the old copy serves on. */
	if (r->replaces != NULL) {
		cb = r->moved;
		arg = r->moved_arg;
		TAILQ_REMOVE(&residents, r, entry);
		free(r->program);
		free(r->folder);
		free(r->rejected);
		free(r);
		if (cb != NULL)
			cb(arg, 0, WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		return;
	}
	if (r->quit) {
		resident_retire(r);
		return;
	}
	/* One that sent what can't be read waits for a menu to ask for it. */
	if (r->rejected != NULL) {
		free(r->rejected);
		r->rejected = NULL;
		return;
	}
	if (time(NULL) - r->started >= RESIDENT_RESTART_AFTER)
		resident_start(r);
}

/*
 * Open a menu in program's resident for a popup's job, sx by sy, with argv as
 * its arguments, cwd as the folder it runs for (the caller's, for relative
 * paths) and in as its standard input; what it writes to its standard output
 * is added to out. Returns NULL if the program can't be started.
 */
struct resident_menu *
resident_open(const char *program, int argc, char **argv, const char *cwd,
    u_int sx, u_int sy, const void *in, size_t inlen, struct evbuffer *out,
    struct popup_program *job)
{
	struct resident		*r;
	struct resident_menu	*rm;
	struct evbuffer		*evb;
	u_char			 v[4];
	int			 i;
	size_t			 len;

	if ((r = resident_get(program)) == NULL)
		return (NULL);

	rm = xcalloc(1, sizeof *rm);
	if (++resident_next_id == 0)
		resident_next_id++;
	rm->id = resident_next_id;
	rm->r = r;
	rm->job = job;
	rm->out = out;
	rm->sx = sx;
	rm->sy = sy;
	TAILQ_INSERT_TAIL(&resident_menus, rm, entry);
	r->menus++;

	if ((evb = evbuffer_new()) == NULL)
		fatalx("out of memory");
	resident_put32(v, sx);
	evbuffer_add(evb, v, 4);
	resident_put32(v, sy);
	evbuffer_add(evb, v, 4);
	resident_put32(v, argc);
	evbuffer_add(evb, v, 4);
	for (i = 0; i < argc; i++) {
		len = strlen(argv[i]);
		resident_put32(v, len);
		evbuffer_add(evb, v, 4);
		evbuffer_add(evb, argv[i], len);
	}
	resident_put32(v, inlen);
	evbuffer_add(evb, v, 4);
	if (inlen != 0)
		evbuffer_add(evb, in, inlen);
	if (cwd == NULL)
		cwd = "";
	len = strlen(cwd);
	resident_put32(v, len);
	evbuffer_add(evb, v, 4);
	evbuffer_add(evb, cwd, len);
	resident_send(r, 'O', rm->id, EVBUFFER_DATA(evb), EVBUFFER_LENGTH(evb));
	evbuffer_free(evb);

	log_debug("%s: menu %u in %s", __func__, rm->id, program);
	return (rm);
}

/*
 * Bytes made visible for the log: printable ASCII as it is, a backslash
 * doubled, anything else as \ooo (as the core's utf8_stravisx with
 * VIS_OCTAL shows them), allocated.
 */
static char *
resident_shown(const u_char *data, size_t len)
{
	char	*shown, *p;
	size_t	 i;

	p = shown = xmalloc(4 * len + 1);
	for (i = 0; i < len; i++) {
		if (data[i] == '\\') {
			*p++ = '\\';
			*p++ = '\\';
		} else if (data[i] >= 0x20 && data[i] < 0x7f)
			*p++ = data[i];
		else {
			*p++ = '\\';
			*p++ = '0' + ((data[i] >> 6) & 7);
			*p++ = '0' + ((data[i] >> 3) & 7);
			*p++ = '0' + (data[i] & 7);
		}
	}
	*p = '\0';
	return (shown);
}

/* Send a menu what its popup was given: keys, clicks, pastes, replies. */
void
resident_input(struct resident_menu *rm, const void *data, size_t len)
{
	char	*shown;

	if (rm->job == NULL || len == 0)
		return;
	if (log_get_level() != 0) {
		shown = resident_shown(data, len);
		log_debug("%s: %s menu %u, %zu bytes: %s", __func__,
		    rm->r->program, rm->id, len, shown);
		free(shown);
	}
	resident_send(rm->r, 'I', rm->id, data, len);
}

/*
 * The menu's popup has a new size: told only when it differs from the size
 * last sent (a client's every resize reached here, changed or not).
 */
void
resident_resize(struct resident_menu *rm, u_int sx, u_int sy)
{
	u_char	v[8];

	if (rm->job == NULL || (sx == rm->sx && sy == rm->sy))
		return;
	rm->sx = sx;
	rm->sy = sy;
	log_debug("%s: %s menu %u, %ux%u", __func__, rm->r->program, rm->id,
	    sx, sy);
	resident_put32(v, sx);
	resident_put32(v + 4, sy);
	resident_send(rm->r, 'R', rm->id, v, sizeof v);
}

/* The popup's job is going: tell the resident if its menu is still open. */
void
resident_close(struct resident_menu *rm)
{
	struct resident	*r = rm->r;

	if (rm->job != NULL)
		resident_send(r, 'C', rm->id, NULL, 0);
	TAILQ_REMOVE(&resident_menus, rm, entry);
	free(rm);
	if (r->menus != 0)
		r->menus--;
	resident_retire(r);
}

/* Residents are the core's popup programs (popup.h). */
static void *
resident_provider_open(const char *program, int argc, char **argv,
    const char *cwd, u_int sx, u_int sy, const void *in, size_t inlen,
    struct evbuffer *out, struct popup_program *pp)
{
	return (resident_open(program, argc, argv, cwd, sx, sy, in, inlen, out,
	    pp));
}

static void
resident_provider_input(void *rm, const void *data, size_t len)
{
	resident_input(rm, data, len);
}

static void
resident_provider_resize(void *rm, u_int sx, u_int sy)
{
	resident_resize(rm, sx, sy);
}

static void
resident_provider_set_pane(void *rm, u_int id_plus_one)
{
	resident_menu_set_pane(rm, id_plus_one);
}

static void
resident_provider_close(void *rm)
{
	resident_close(rm);
}

const struct popup_provider resident_provider = {
	.start = resident_provider_open,
	.input = resident_provider_input,
	.resize = resident_provider_resize,
	.set_pane = resident_provider_set_pane,
	.stop = resident_provider_close,
	.over = resident_over
};
