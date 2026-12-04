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

/*
 * What runs under each role and pane, and what each is using (kb
 * ordos-records-processes-per-role): list-processes answers which role or pane
 * a process is and what each started, from the record the world keeps of its
 * jobs (osdep-windows.c); role-usage answers each one's CPU and memory from its
 * job's accounting. Every process in the world shows as ordos.exe, so this is
 * how a person (or an agent) finds which role started the console that flashed.
 * The jobs are Windows': elsewhere both say so and fail (a role there is a
 * process group, and its real container, a cgroup, is not built).
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tmux.h"
#include "at-glue.h"

static enum cmd_retval	cmd_list_processes_exec(struct cmd *,
			    struct cmdq_item *);
static enum cmd_retval	cmd_role_usage_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_list_processes_entry = {
	.name = "list-processes",
	.alias = NULL,

	.args = { "p:Rr:t:", 0, 0, NULL },
	.usage = "[-R] [-p pid] [-r role] [-t pane]",

	.flags = 0,
	.exec = cmd_list_processes_exec
};

const struct cmd_entry cmd_role_usage_entry = {
	.name = "role-usage",
	.alias = NULL,

	.args = { "", 0, 0, NULL },
	.usage = "",

	.flags = 0,
	.exec = cmd_role_usage_exec
};

#ifdef _WIN32
/* What holds a process: the role, its pane + 1, its start instance. */
struct processes_owner {
	char		*role;
	u_int		 pane;
	uint64_t	 instance;
};

struct processes_resident {
	pid_t		 pid;
	char		*role;
};

static void
processes_resident_cb(void *arg, char *role, pid_t pid, char *folder,
    int argc, char **argv)
{
	struct processes_resident	*pr = arg;

	if (pid == pr->pid && pr->role == NULL)
		pr->role = role;
	else
		free(role);
	free(folder);
	cmd_free_argv(argc, argv);
}

/* Who owner is: a role the world started, a pane's program, a menu resident. */
static void
processes_owner(pid_t owner, struct processes_owner *po)
{
	struct window_pane		*wp;
	struct processes_resident	 pr;
	u_int				 pane;
	uint64_t			 id;
	char				*role;

	memset(po, 0, sizeof *po);
	if (owner <= 0)
		return;
	if (started_role_of(owner, &role, &id, &pane)) {
		po->role = role;
		po->instance = id;
		po->pane = pane;
	}
	RB_FOREACH(wp, window_pane_tree, &all_window_panes) {
		if (wp->pid != owner)
			continue;
		po->pane = wp->id + 1;
		if (po->role == NULL)
			po->role = server_move_pane_role(wp);
		break;
	}
	if (po->role == NULL) {
		pr.pid = owner;
		pr.role = NULL;
		resident_roles(processes_resident_cb, &pr);
		po->role = pr.role;
	}
	if (po->role == NULL)
		po->role = xstrdup("");
}

/* Milliseconds since 1970 as a person reads a time. */
static const char *
processes_time(long long ms, char *buf, size_t size)
{
	time_t		 t = (time_t)(ms / 1000);
	struct tm	*tm;

	if (ms == 0 || (tm = localtime(&t)) == NULL ||
	    strftime(buf, size, "%H:%M:%S", tm) == 0)
		strlcpy(buf, "?", size);
	return (buf);
}
#endif

static enum cmd_retval
cmd_list_processes_exec(struct cmd *self, struct cmdq_item *item)
{
#ifdef _WIN32
	struct args		*args = cmd_get_args(self);
	const char		*want_role = args_get(args, 'r');
	const char		*want_pane = args_get(args, 't');
	struct world_process	*wp;
	struct processes_owner	 po;
	At__Processes		*m;
	At__ProcessRecord	*r;
	u_int			 n, i, pane = 0;
	pid_t			 pid = 0;
	char			*cause = NULL, from[16], to[16], how[32];
	char			 panetext[16];

	if (args_has(args, 'p')) {
		pid = (pid_t)args_strtonum(args, 'p', 1, UINT32_MAX, &cause);
		if (cause != NULL) {
			cmdq_error(item, "pid %s", cause);
			free(cause);
			return (CMD_RETURN_ERROR);
		}
	}
	if (want_pane != NULL) {
		pane = (u_int)strtonum(want_pane + (*want_pane == '%'), 0,
		    UINT_MAX - 1, NULL) + 1;
	}

	m = xcalloc(1, sizeof *m);
	at__processes__init(m);
	n = win32_processes(&wp);
	m->processes = xcalloc(n + 1, sizeof *m->processes);
	for (i = 0; i < n; i++) {
		if ((pid != 0 && wp[i].pid != pid) ||
		    (args_has(args, 'R') && wp[i].ended))
			continue;
		processes_owner(wp[i].owner, &po);
		if ((want_role != NULL && strcmp(po.role, want_role) != 0) ||
		    (pane != 0 && po.pane != pane)) {
			free(po.role);
			continue;
		}
		r = xcalloc(1, sizeof *r);
		at__process_record__init(r);
		r->pid = (uint32_t)wp[i].pid;
		r->parent = (uint32_t)wp[i].parent;
		r->image = xstrdup(wp[i].image);
		r->command_line = xstrdup(wp[i].line);
		r->started = wp[i].started;
		r->ended = wp[i].ended_at;
		if (wp[i].ended) {
			r->_exit_case = AT__PROCESS_RECORD___EXIT_EXIT;
			r->exit = wp[i].exit;
		}
		r->role = po.role;
		if (po.pane != 0) {
			r->_pane_case = AT__PROCESS_RECORD___PANE_PANE;
			r->pane = po.pane - 1;
		}
		r->instance = po.instance;
		r->owner = (uint32_t)wp[i].owner;
		m->processes[m->n_processes++] = r;

		if (wp[i].ended)
			xsnprintf(how, sizeof how, "exit %lld", wp[i].exit);
		else
			strlcpy(how, "running", sizeof how);
		*panetext = '\0';
		if (po.pane != 0)
			xsnprintf(panetext, sizeof panetext, " %%%u", po.pane - 1);
		cmdq_print(item, "%s%s pid %ld parent %ld %s-%s %s: %s",
		    *r->role != '\0' ? r->role : "-", panetext,
		    (long)wp[i].pid, (long)wp[i].parent,
		    processes_time(wp[i].started, from, sizeof from),
		    wp[i].ended ? processes_time(wp[i].ended_at, to, sizeof to) :
		    "", how, *wp[i].line != '\0' ? wp[i].line : wp[i].image);
	}
	for (i = 0; i < n; i++) {
		free(wp[i].image);
		free(wp[i].line);
	}
	free(wp);
	at_glue_answer_processes(item, m);
	return (CMD_RETURN_NORMAL);
#else
	(void)self;
	cmdq_error(item, "the world reads its processes from its jobs, which are "
	    "only on Windows so far");
	return (CMD_RETURN_ERROR);
#endif
}

static enum cmd_retval
cmd_role_usage_exec(__unused struct cmd *self, struct cmdq_item *item)
{
#ifdef _WIN32
	struct world_usage	*wu;
	struct processes_owner	 po;
	At__Usages		*m;
	At__Usage		*u;
	u_int			 n, i;

	m = xcalloc(1, sizeof *m);
	at__usages__init(m);
	n = win32_usages(&wu);
	m->usages = xcalloc(n + 1, sizeof *m->usages);
	for (i = 0; i < n; i++) {
		processes_owner(wu[i].owner, &po);
		u = xcalloc(1, sizeof *u);
		at__usage__init(u);
		u->role = po.role;
		if (po.pane != 0) {
			u->_pane_case = AT__USAGE___PANE_PANE;
			u->pane = po.pane - 1;
		}
		u->instance = po.instance;
		u->pid = (uint32_t)wu[i].owner;
		u->cpu_ms = wu[i].cpu_ms;
		u->memory = wu[i].memory;
		u->peak_memory = wu[i].peak;
		u->running = wu[i].running;
		u->started = wu[i].started;
		m->usages[m->n_usages++] = u;
		cmdq_print(item, "%s pid %ld: cpu %lld ms, memory %llu KB (peak "
		    "%llu KB), %u running of %u started",
		    *u->role != '\0' ? u->role : "-", (long)wu[i].owner,
		    wu[i].cpu_ms, wu[i].memory / 1024, wu[i].peak / 1024,
		    wu[i].running, wu[i].started);
	}
	free(wu);
	at_glue_answer_usages(item, m);
	return (CMD_RETURN_NORMAL);
#else
	cmdq_error(item, "the world reads what its roles use from their jobs, "
	    "which are only on Windows so far");
	return (CMD_RETURN_ERROR);
#endif
}
