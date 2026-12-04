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
 * roles.h: the roles piece's own header (roles/). A roles file includes this and
 * nothing of the core's but its public headers (include/ordos/), the platform's
 * and roles' public interface (roles/include/ordos/roles.h).
 */

#ifndef ROLES_H
#define ROLES_H

#include "compat.h"
#include "xmalloc.h"
#include "ordos/platform.h"
#include "ordos/base.h"
#include "ordos/answer.h"
#include "ordos/command.h"
#include "ordos/events.h"
#include "ordos/handover.h"
#include "ordos/jobs.h"
#include "ordos/objects.h"
#include "ordos/options.h"
#include "ordos/popup.h"
#include "ordos/roles.h"

/* started.c */
int		 started_role_of(pid_t, char **, uint64_t *, u_int *);
int		 started_revert(pid_t, int);
void		 started_pane_spawned(u_int);
void		 started_pane_exited(u_int, int);
void		 started_pane_gone(u_int);
void		 started_answer_start(struct command_item *, uint64_t);
int		 started_told(pid_t);
int		 started_wait(uint64_t, struct command_item *, int);
void		 started_client_lost(u_int);
void		 started_died(pid_t, int);
int		 started_has_pid(const u_int *, size_t, u_int *);
int		 started_running(char **, u_int, const char *);
char		*started_log_path(const char *);

/* listening.c */
void		 listening_take(void);
void		 listening_tell(void);

/* at-defaults.c */
void		 at_defaults_option(const void *);
void		 at_defaults_init(void);
void		 at_defaults_late(void);

/* at-programs.c */
int		 at_programs_conf(const char *);
void		 at_programs_clear(void);
void		 at_tmux_set_programs(const char *);
void		 at_programs_compose(void);

/* register.c: free one of the language's messages a sink didn't take. */
void		 roles_message_free(void *);

/* resident.c */
struct resident_menu;
struct popup_program;
struct evbuffer;
int		 resident_prepare(const char *);
struct resident_menu *resident_open(const char *, int, char **, const char *,
		     u_int, u_int, const void *, size_t, struct evbuffer *,
		     struct popup_program *);
void		 resident_input(struct resident_menu *, const void *, size_t);
void		 resident_resize(struct resident_menu *, u_int, u_int);
void		 resident_close(struct resident_menu *);
u_int		 resident_over(struct popup_program *);
void		 resident_menu_set_pane(struct resident_menu *, u_int);
extern const struct popup_provider resident_provider;

/* The commands roles registers (register.c). */
extern const struct command_entry cmd_start_program_entry;
extern const struct command_entry cmd_open_outside_entry;
extern const struct command_entry cmd_role_ready_entry;
extern const struct command_entry cmd_wait_role_entry;
extern const struct command_entry cmd_list_processes_entry;
extern const struct command_entry cmd_list_roles_entry;
extern const struct command_entry cmd_role_usage_entry;
extern const struct command_entry cmd_make_system_session_entry;

void		 started_part_register(void);

#endif /* ROLES_H */
