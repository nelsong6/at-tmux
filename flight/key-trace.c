/*
 * Copyright (c) 2026 Nelson Romaine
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

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "flight.h"

/*
 * Follow each key from the keyboard to the pane, by time only: which key it
 * was is never kept. A press comes from the desktop keyboard hook, so a key the
 * terminal never handed over is seen as well as one tmux lost.
 *
 * The timer runs only while a key is unaccounted for, and is one second from
 * the news that started it.
 */

#define KEY_TRACE_ENTRIES 128
#define KEY_TRACE_WAIT 1000
#define KEY_TRACE_TOLD 2

/*
 * A key its pane hasn't answered this long after it went down has left the
 * typing budget (at-home-tools docs/typing-latency.md): 0-3 ms from the keyboard
 * hook to tmux and up to 18 ms through the pane and back, measured when nothing
 * was in the way (TMUX-252).
 */
#define KEY_TRACE_SLOW 25

struct key_trace_entry {
	uint64_t	 pressed;
	uint64_t	 arrived;
	uint64_t	 read;
	uint64_t	 answered;	/* when its pane next wrote, or 0 */
	const char	*where;
	int		 pane;
};

/* Keys sent to panes and not yet answered, oldest first, and whether a slow one
 * has been told since the last key that came back in time. */
static u_int			 key_trace_unanswered;
static int			 key_trace_slow;

static struct key_trace_entry	 key_trace_entries[KEY_TRACE_ENTRIES];
static u_int			 key_trace_next;
static u_int			 key_trace_unread;
static struct key_trace_entry	*key_trace_current;
static struct event		 key_trace_timer;

static u_int			 key_trace_missed;
static uint64_t			 key_trace_missed_since;
static int			 key_trace_late;

static int			 key_trace_watching;
static u_int			 key_trace_watch;
static size_t			 key_trace_queued;
static uint64_t			 key_trace_stuck;

static struct key_trace_entry *
key_trace_entry(u_int n)
{
	return (&key_trace_entries[n % KEY_TRACE_ENTRIES]);
}

static void printflike(1, 2)
key_trace_report(const char *fmt, ...)
{
	va_list	 ap;
	char	*s;

	va_start(ap, fmt);
	xvasprintf(&s, fmt, ap);
	va_end(ap);

	message_add("key trace: %s", s);
	flight_note("key trace: %s", s);
	log_message("key trace", "trace", s, (char *)NULL);
	free(s);
}

static void	key_trace_callback(int, short, void *);

static void
key_trace_arm(void)
{
	struct timeval	tv = { .tv_sec = KEY_TRACE_WAIT / 1000 };

	if (!evtimer_initialized(&key_trace_timer))
		evtimer_set(&key_trace_timer, key_trace_callback, NULL);
	if (!evtimer_pending(&key_trace_timer, NULL))
		evtimer_add(&key_trace_timer, &tv);
}

/* The name of the tab a pane is in, for the trace's lines. */
static const char *
key_trace_tab(u_int pane)
{
	const char	*name;

	name = tab_name(pane_tab(pane));
	return (name == NULL ? "" : name);
}

/* Was the terminal of the client keys go to in front when the key went down? */
static int
key_trace_for_client(pid_t foreground)
{
#ifdef _WIN32
	static pid_t	 last_foreground, last_client;
	static int	 last;
	u_int		 c;
	pid_t		 pid;

	if (foreground == -1)
		return (1);
	if ((c = client_best()) == ORDOS_NONE)
		return (0);
	pid = (pid_t)client_pid(c);
	if (foreground != last_foreground || pid != last_client) {
		last_foreground = foreground;
		last_client = pid;
		last = win32_pid_same_job(pid, foreground);
	}
	return (last);
#else
	return (foreground == -1);
#endif
}

/* A key went down at a time from get_timer. A foreground of -1 is always ours. */
void
key_trace_pressed(uint64_t at, pid_t foreground)
{
	struct key_trace_entry	*e;
	uint64_t		 now = get_timer();

	if (!key_trace_for_client(foreground))
		return;

	if (now - at < KEY_TRACE_WAIT)
		key_trace_late = 0;
	else if (!key_trace_late) {
		key_trace_late = 1;
		key_trace_report("the server took %llu ms to see a key",
		    (unsigned long long)(now - at));
	}

	e = key_trace_entry(key_trace_next++);
	memset(e, 0, sizeof *e);
	e->pressed = at;
	e->arrived = now;
	e->pane = -1;
	if (key_trace_next - key_trace_unread > KEY_TRACE_ENTRIES)
		key_trace_unread = key_trace_next - KEY_TRACE_ENTRIES;
	key_trace_arm();
}

/* A key arrived from a client. The oldest press still waiting is this one. */
void
key_trace_read(key_code key)
{
	struct key_trace_entry	*e;
	uint64_t		 now = get_timer();
	key_code		 base = key & KEYC_MASK_KEY;

	key_trace_current = NULL;
	if (KEYC_IS_MOUSE(key) || base == KEYC_FOCUS_IN ||
	    base == KEYC_FOCUS_OUT || base == KEYC_PASTE_START ||
	    base == KEYC_PASTE_END || base == KEYC_REPORT_LIGHT_THEME ||
	    base == KEYC_REPORT_DARK_THEME)
		return;

	if (key_trace_missed >= KEY_TRACE_TOLD) {
		key_trace_report("keys reach tmux again after %llu ms, "
		    "%u unanswered",
		    (unsigned long long)(now - key_trace_missed_since),
		    key_trace_missed);
	}
	key_trace_missed = 0;

	if (key_trace_unread != key_trace_next) {
		e = key_trace_entry(key_trace_unread++);
		e->read = now;
		key_trace_current = e;
	}
}

/* The key just read stopped short of a pane, at where. */
void
key_trace_took(const char *where)
{
	if (key_trace_current != NULL) {
		key_trace_current->where = where;
		key_trace_current = NULL;
	}
}

/* The key just read was queued for a pane. */
void
key_trace_sent(u_int pane)
{
	if (key_trace_current != NULL) {
		key_trace_current->where = "pane";
		key_trace_current->pane = pane;
		key_trace_current = NULL;
	}
	if (key_trace_stuck == 0) {
		key_trace_watching = 1;
		key_trace_watch = pane;
		key_trace_queued = 0;
	}
	key_trace_arm();
}

/*
 * Pane wp wrote: every key sent to it and not yet answered is answered now. A
 * key slower than KEY_TRACE_SLOW from going down to this is told, with where its
 * time went, once until a key comes back in time.
 */
void
key_trace_answered(u_int pane)
{
	struct key_trace_entry	*e;
	uint64_t		 now, total;
	u_int			 n;

	if (key_trace_unanswered == key_trace_unread)
		return;
	if (key_trace_unread - key_trace_unanswered > KEY_TRACE_ENTRIES)
		key_trace_unanswered = key_trace_unread - KEY_TRACE_ENTRIES;
	now = get_timer();
	for (n = key_trace_unanswered; n != key_trace_unread; n++) {
		e = key_trace_entry(n);
		if (e->pane != (int)pane || e->answered != 0)
			continue;
		e->answered = now;
		total = now - e->pressed;
		if (total < KEY_TRACE_SLOW)
			key_trace_slow = 0;
		else if (!key_trace_slow) {
			key_trace_slow = 1;
			key_trace_report("a key took %llu ms to be answered by "
			    "pane %%%u (%s): seen +%llu ms, read +%llu ms, "
			    "pane +%llu ms",
			    (unsigned long long)total, pane, key_trace_tab(pane),
			    (unsigned long long)(e->arrived - e->pressed),
			    (unsigned long long)(e->read - e->pressed),
			    (unsigned long long)(now - e->read));
		}
	}
	/* Move past the keys that need nothing more. */
	while (key_trace_unanswered != key_trace_unread) {
		e = key_trace_entry(key_trace_unanswered);
		if (e->pane != -1 && e->answered == 0)
			break;
		key_trace_unanswered++;
	}
}

static void
key_trace_check_pane(uint64_t now)
{
	size_t			 queued = 0;
	uint64_t		 blocked = 0;

	if (pane_input_state(key_trace_watch, &queued, &blocked) != 0) {
		key_trace_watching = 0;
		key_trace_stuck = 0;
		return;
	}

	if (blocked >= KEY_TRACE_WAIT || (queued != 0 && key_trace_queued != 0)) {
		if (key_trace_stuck == 0) {
			key_trace_stuck = now - blocked;
			key_trace_report("keys are stuck going into pane %%%u "
			    "(%s): %zu bytes queued, console write blocked "
			    "%llu ms", key_trace_watch,
			    key_trace_tab(key_trace_watch), queued,
			    (unsigned long long)blocked);
		}
	} else {
		if (key_trace_stuck != 0) {
			key_trace_report("keys reach pane %%%u again after "
			    "%llu ms", key_trace_watch,
			    (unsigned long long)(now - key_trace_stuck));
			key_trace_stuck = 0;
		}
		if (queued == 0)
			key_trace_watching = 0;
	}
	key_trace_queued = queued;
}

static void
key_trace_callback(__unused int fd, __unused short events, __unused void *arg)
{
	struct key_trace_entry	*e;
	uint64_t		 now = get_timer();

	while (key_trace_unread != key_trace_next) {
		e = key_trace_entry(key_trace_unread);
		if (now - e->pressed < KEY_TRACE_WAIT)
			break;
		if (key_trace_missed++ == 0)
			key_trace_missed_since = e->pressed;
		key_trace_unread++;
		if (key_trace_missed == KEY_TRACE_TOLD) {
			key_trace_report("keys pressed in the terminal are not "
			    "reaching tmux: nothing for %llu ms",
			    (unsigned long long)(now - key_trace_missed_since));
		}
	}

	if (key_trace_watching)
		key_trace_check_pane(now);

	if (key_trace_watching || key_trace_unread != key_trace_next)
		key_trace_arm();
}

/* Print the keys kept, oldest first, and anything still unaccounted for. */
void
key_trace_print(struct command_item *item)
{
	struct key_trace_entry	*e;
	uint64_t		 now = get_timer();
	u_int			 n, first = 0;
	char			 taken[32];

	if (key_trace_next > KEY_TRACE_ENTRIES)
		first = key_trace_next - KEY_TRACE_ENTRIES;
	for (n = first; n != key_trace_next; n++) {
		e = key_trace_entry(n);
		if (e->pane != -1)
			xsnprintf(taken, sizeof taken, "pane %%%d", e->pane);
		else if (e->where != NULL)
			xsnprintf(taken, sizeof taken, "%s", e->where);
		else
			xsnprintf(taken, sizeof taken, "-");
		if (e->read != 0 && e->answered != 0) {
			command_print(item, "%llu.%llus ago: seen +%llums, read "
			    "+%llums, went to %s, answered +%llums",
			    (unsigned long long)((now - e->pressed) / 1000),
			    (unsigned long long)((now - e->pressed) % 1000 / 100),
			    (unsigned long long)(e->arrived - e->pressed),
			    (unsigned long long)(e->read - e->pressed), taken,
			    (unsigned long long)(e->answered - e->pressed));
		} else if (e->read != 0) {
			command_print(item, "%llu.%llus ago: seen +%llums, read "
			    "+%llums, went to %s",
			    (unsigned long long)((now - e->pressed) / 1000),
			    (unsigned long long)((now - e->pressed) % 1000 / 100),
			    (unsigned long long)(e->arrived - e->pressed),
			    (unsigned long long)(e->read - e->pressed), taken);
		} else {
			command_print(item, "%llu.%llus ago: seen +%llums, never "
			    "read",
			    (unsigned long long)((now - e->pressed) / 1000),
			    (unsigned long long)((now - e->pressed) % 1000 / 100),
			    (unsigned long long)(e->arrived - e->pressed));
		}
	}
	if (key_trace_missed != 0)
		command_print(item, "unanswered: %u", key_trace_missed);
	if (key_trace_stuck != 0)
		command_print(item, "stuck: pane %%%u", key_trace_watch);
}
