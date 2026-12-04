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
 * The roles the world runs now (interfaces.md 4.1, the conductor asks roles),
 * and list-roles, which shows them. A role is a process of the world's one
 * executable: the sessions role itself, a pane whose program is
 * <folder>/ordos[.exe] <role> ... (or a name linked to it,
 * <folder>/<role>[.exe]), a role start-program -R started outside any pane
 * (started.c's record), a menu resident (resident.c), and a window by the
 * connection its process holds.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "roles.h"
#include "at/wire.pb-c.h"

/* Where the file name starts in path, after its last separator. */
static const char *
running_base(const char *path)
{
	const char	*slash = strrchr(path, '/'), *back = strrchr(path, '\\');

	if (back != NULL && (slash == NULL || back > slash))
		slash = back;
	return (slash == NULL ? path : slash + 1);
}

static struct roles_running *
running_add(struct roles_running_list *rl, char *role, long pid, char *folder,
    int argc, char **argv, u_int pane)
{
	struct roles_running	*r;

	rl->list = xreallocarray(rl->list, rl->n + 1, sizeof *rl->list);
	r = &rl->list[rl->n++];
	memset(r, 0, sizeof *r);
	r->role = role;
	r->pid = pid;
	r->folder = folder;
	r->argc = argc;
	r->argv = argv;
	r->pane = pane;
	r->client = ORDOS_NONE;
	if (argc > 0)
		r->file = xstrdup(running_base(argv[0]));
	return (r);
}

void
roles_running_free(struct roles_running_list *rl)
{
	u_int	i;

	for (i = 0; i < rl->n; i++) {
		free(rl->list[i].role);
		free(rl->list[i].folder);
		free(rl->list[i].file);
		words_free(rl->list[i].argc, rl->list[i].argv);
	}
	free(rl->list);
	rl->list = NULL;
	rl->n = 0;
}

/*
 * The roles start-program -R started that still run, as the record has them; a
 * pane's successor (started.c) is in the record and is its pane's.
 */
static void
running_started_one(void *arg, pid_t pid, int argc, char **argv)
{
	struct roles_running_list	*rl = arg;
	char				*role, *folder, **copy;

	if (!platform_process_alive(pid) || pane_of_pid(pid, 1) != ORDOS_NONE)
		return;
	copy = words_copy(argc, argv);
	if (roles_role_of(argc, copy, &role, &folder) != 0) {
		words_free(argc, copy);
		return;
	}
	running_add(rl, role, pid, folder, argc, copy, ORDOS_NONE);
}

/* A menu resident as a role (resident_roles). */
static void
running_resident(void *arg, char *role, pid_t pid, char *folder, int argc,
    char **argv)
{
	struct roles_running_list	*rl = arg;

	running_add(rl, role, pid, folder, argc, argv, ORDOS_NONE)->resident = 1;
}

/*
 * Every role the world runs now: this one, its panes', the ones it started, its
 * menu residents, and its windows.
 */
void
roles_running(struct roles_running_list *rl)
{
	struct roles_running	*r;
	char			 self[4096], *role, *folder;
	char			**argv;
	u_int			*tabs, *panes, *clients, ntabs, npanes, nclients;
	u_int			 t, p, c, i;
	int			 argc;
	long			 pid;

	memset(rl, 0, sizeof *rl);
	if (platform_self_path(self, sizeof self) == 0 &&
	    (folder = roles_file_folder(self)) != NULL) {
		argv = xcalloc(2, sizeof *argv);
		argv[0] = xstrdup(self);
		running_add(rl, xstrdup("sessions"), getpid(), folder, 1, argv,
		    ORDOS_NONE);
	}
	ntabs = tab_list(&tabs);
	for (t = 0; t < ntabs; t++) {
		npanes = tab_panes(tabs[t], &panes);
		for (p = 0; p < npanes; p++) {
			if (!pane_running(panes[p]))
				continue;
			roles_pane_words(panes[p], &argc, &argv);
			if (roles_role_of(argc, argv, &role, &folder) != 0) {
				words_free(argc, argv);
				continue;
			}
			running_add(rl, role, pane_pid(panes[p]), folder, argc,
			    argv, panes[p]);
		}
		free(panes);
	}
	free(tabs);
	roles_started_each(running_started_one, rl);
	resident_roles(running_resident, rl);
	/*
	 * A window is the connection its process holds: a role found above by
	 * its process, or else a window by its connection alone, its folder the
	 * one its process's file is in.
	 */
	nclients = client_list(&clients);
	for (c = 0; c < nclients; c++) {
		if (!client_is_window(clients[c]) || client_is_dead(clients[c]))
			continue;
		if ((pid = client_pid(clients[c])) <= 0)
			continue;
		for (i = 0; i < rl->n; i++) {
			if (rl->list[i].pid == pid)
				break;
		}
		if (i == rl->n) {
			if (platform_process_file(pid, self, sizeof self) != 0 ||
			    (folder = roles_file_folder(self)) == NULL)
				continue;
			argv = xcalloc(5, sizeof *argv);
			argv[0] = xstrdup(self);
			argv[1] = xstrdup("window");
			argv[2] = xstrdup("--world");
			argv[3] = xstrdup(socket_label(world_socket_path()));
			running_add(rl, xstrdup("window"), pid, folder, 4, argv,
			    ORDOS_NONE);
			i = rl->n - 1;
		}
		r = &rl->list[i];
		r->client = clients[c];
	}
	free(clients);
}

/* ----------------------------------------------------------- list-roles */

static enum command_result	cmd_list_roles_exec(struct command *,
				    struct command_item *);

const struct command_entry cmd_list_roles_entry = {
	.piece = "roles",
	.noun = "role",
	.verb = "list",
	.name = "list-roles",
	.alias = NULL,

	.args = "",
	.lower = 0,
	.upper = 0,
	.usage = "",

	.flags = 0,
	.exec = cmd_list_roles_exec
};

static enum command_result
cmd_list_roles_exec(__unused struct command *self, struct command_item *item)
{
	struct roles_running_list	 rl;
	At__RunningRoles		*m;
	At__RunningRole			*r;
	u_int				 i;

	roles_running(&rl);
	m = xcalloc(1, sizeof *m);
	at__running_roles__init(m);
	m->roles = xcalloc(rl.n + 1, sizeof *m->roles);
	for (i = 0; i < rl.n; i++) {
		r = xcalloc(1, sizeof *r);
		at__running_role__init(r);
		r->role = xstrdup(rl.list[i].role);
		r->pid = (uint32_t)rl.list[i].pid;
		r->folder = xstrdup(rl.list[i].folder);
		if (rl.list[i].pane != ORDOS_NONE) {
			r->_pane_case = AT__RUNNING_ROLE___PANE_PANE;
			r->pane = rl.list[i].pane;
		}
		m->roles[m->n_roles++] = r;
		command_print(item, "%s %ld %s%s", rl.list[i].role,
		    rl.list[i].pid, rl.list[i].folder,
		    rl.list[i].pane != ORDOS_NONE ? " (pane)" : "");
	}
	roles_running_free(&rl);
	answer_message(item, AT__ANSWER__ANSWER_ROLES, m, roles_message_free);
	return (COMMAND_NORMAL);
}
