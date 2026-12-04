/*
 * The Win key pressed and released on its own is the global key Win (TMUX-248,
 * ATT-32): at-terminal's summon, and its start when none is running. With Ctrl
 * held at any point while Win is down, and no other key, it is the global key
 * C-Win instead (TMUX-261). Fed every key the hook sees except the keys a tap
 * sends (WIN32_WIN_TAP_TAG); for the release that ends a tap, returns
 * WIN32_WIN_TAP_PLAIN or WIN32_WIN_TAP_CTRL, else 0. was_down: the key was
 * already held (a held key's repeat). modifiers: WIN32_WIN_TAP_CTRL if Ctrl is
 * down, WIN32_WIN_TAP_OTHER if Alt or Shift is.
 */
#ifndef TMUX_WIN_TAP_H
#define TMUX_WIN_TAP_H

#define WIN32_WIN_TAP_TAG 0x41545754 /* "ATWT" */
#define WIN32_WIN_TAP_LWIN 0x5b
#define WIN32_WIN_TAP_RWIN 0x5c
#define WIN32_WIN_TAP_MASK 0xe8 /* unassigned: keeps Start shut, read by none */

/* What a tap is, and the modifiers fed in; the kinds are bits. */
#define WIN32_WIN_TAP_PLAIN 0x1
#define WIN32_WIN_TAP_CTRL 0x2
#define WIN32_WIN_TAP_OTHER 0x4

struct win32_win_tap {
	unsigned int	held;
	int		armed;
	int		ctrl;
};

static int
win32_win_tap_is_ctrl(unsigned int vk)
{
	return (vk == 0x11 || vk == 0xa2 || vk == 0xa3);
}

static int
win32_win_tap(struct win32_win_tap *gate, unsigned int vk, int down,
    int was_down, int modifiers)
{
	int	tap;

	if (vk != WIN32_WIN_TAP_LWIN && vk != WIN32_WIN_TAP_RWIN) {
		if (down && gate->held != 0 && win32_win_tap_is_ctrl(vk))
			gate->ctrl = 1; /* Ctrl after Win: still a tap. */
		else if (down)
			gate->armed = 0;
		return (0);
	}
	if (down) {
		if (vk == gate->held && was_down)
			return (0);
		if (gate->held != 0 && gate->held != vk) {
			/* The other Win key while one is held: a chord. */
			gate->armed = 0;
			return (0);
		}
		/* A fresh press, or one after a release the hook never saw. */
		gate->held = vk;
		gate->armed = !(modifiers & WIN32_WIN_TAP_OTHER);
		gate->ctrl = !!(modifiers & WIN32_WIN_TAP_CTRL);
		return (0);
	}
	tap = 0;
	if (gate->armed && vk == gate->held)
		tap = gate->ctrl ? WIN32_WIN_TAP_CTRL : WIN32_WIN_TAP_PLAIN;
	gate->armed = 0;
	gate->held = 0;
	gate->ctrl = 0;
	return (tap);
}

#endif
