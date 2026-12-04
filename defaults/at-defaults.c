/*
 * The at system's own settings, part of every build on every platform: tmux as
 * at-terminal, the at menu and the home tools expect it, so every server starts
 * the same (TMUX-210). Only where a program is installed differs by platform.
 * The Windows server reads no configuration file.
 *
 * Options take these values as their defaults, so set -u returns to them. User
 * options and key bindings are commands run with tmux's own default bindings,
 * before any client and before the snapshot from which upgrade-server tells
 * this build's defaults from what was set later (TMUX-207).
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "defaults.h"

/*
 * The world's tools are roles of its one file (ordos.md 2.1), so a binding
 * starts one as that file with the role first: #{world_file}, the file the
 * sessions role runs from, never an install path or a name on the PATH (a
 * path the cutover retires, a link that runs whatever build is current).
 * AT_ROLE is a role in a tmux command's words (new-window under run-shell -C,
 * which expands it); AT_ROLE_RUN the same as a shell runs it (run-shell). On
 * Windows commands run through cmd; elsewhere through sh. Programs past the
 * fence (codex, the shell) are found on the PATH as before.
 */
#define AT_ROLE(role) "\"#{world_file}\" " role
#ifdef _WIN32
#define AT_ROLE_RUN(role) "call " AT_ROLE(role)
#define AT_PROGRAM(name) name ".exe"
#define AT_LOCAL "$LOCALAPPDATA"
#define AT_USER "$USERPROFILE"
#define AT_REPOS "D:/repos"
#define AT_SHELL "pwsh"
#define AT_SERVER "#{m:*-at,#{socket_path}}"
#else
#define AT_ROLE_RUN(role) AT_ROLE(role)
#define AT_PROGRAM(name) name
#define AT_LOCAL "$HOME/.local/share"
#define AT_USER "$HOME"
#define AT_REPOS "/d/repos"
#define AT_SHELL "zsh"
/* -L at, as at-terminal starts it on Windows, is <dir>/at here. */
#define AT_SERVER "#{||:#{m:*-at,#{socket_path}},#{m:*/at,#{socket_path}}}"
#endif

static const struct {
	const char	*name;
	const char	*value;
} at_options[] = {
	/*
	 * Windows numbered from 1 and closing up, the mouse, a long history, no
	 * prefix (Ctrl+B is the at menu), and no timer redrawing the status line
	 * (TMUX-112). at-terminal, built on Rio, names itself in its XTVERSION
	 * reply and gets Rio's features from that (tty-keys.c); a terminal that
	 * is only xterm-256color, as the Windows Terminal-based at-terminal
	 * before it was, is asked for the kitty keyboard protocol, synchronized
	 * output and OSC 8 hyperlinks here. With hyperlinks passed on, a
	 * program's links reach the terminal, which opens one on Ctrl+click, so a
	 * plain click (one that only focuses a pane) opens nothing (ATC-154).
	 */
	{ "base-index",
	  "1" },
	{ "renumber-tabs",
	  "on" },
	{ "default-terminal",
	  "ordos-256color" },
	{ "mouse",
	  "on" },
	{ "history-limit",
	  "50000" },
	{ "pane-border-lines",
	  "simple" },
	{ "pane-active-border-style",
	  "default" },
	{ "detach-on-destroy",
	  "off" },
	{ "status-interval",
	  "0" },
	{ "extended-keys",
	  "on" },
	{ "terminal-features[90]",
	  "xterm-256color:extkeys" },
	{ "terminal-overrides[90]",
	  "xterm-256color:Eneks=\\E[>1u:Dseks=\\E[<u" },
	{ "terminal-features[91]",
	  "xterm-256color:sync" },
	{ "terminal-features[92]",
	  "xterm-256color:hyperlinks" },
	{ "prefix",
	  "None" },

	/*
	 * A program's copy (OSC 52, as at-claude writes it) is passed on to every
	 * client showing its pane, so it reaches at-terminal's clipboard, through
	 * a nested server too: nelsonlaptop's at-claude windows are clients of its
	 * server inside a pane of nelsonpc's, and each server passes it on
	 * (TMUX-256, ATC-216). tmux's default, external, drops a program's OSC 52.
	 * Each copy also leaves a paste buffer on every server it passes; a client
	 * with a popup or menu open gets none, nor one whose terminal has no
	 * clipboard feature.
	 */
	{ "set-clipboard",
	  "on" },

	/*
	 * A window is named by the title its program sets, else by the program;
	 * the shell (pwsh, zsh elsewhere), its folder-name title and the hostname count as no title. A Codex
	 * window takes the short name its hooks set (HOMECFG-129). at-claude names
	 * its window itself with rename-window, so this format never names it once
	 * it has (TMUX-232).
	 */
	{ "automatic-rename-format",
	  "#{?#{@codex-title},#{@codex-title},#{?#{||:#{==:#{pane_current_command}," AT_SHELL "},#{||:#{==:#{pane_title},#{b:pane_current_path}},#{==:#{pane_title},#{host_short}}}},#{pane_current_command},#{pane_title}}}" },

	/*
	 * Claude Code's bypass permissions label is hidden (TMUX-183).
	 */
	{ "pane-hidden-text[0]",
	  "\xe2\x8f\xb5\xe2\x8f\xb5 bypass permissions on (shift+tab to cycle) \xc2\xb7 " },
	{ "pane-hidden-text[1]",
	  "\xe2\x8f\xb5\xe2\x8f\xb5 bypass permissions on (shift+tab to cycle)" },
	{ "pane-hidden-text[2]",
	  "\xe2\x8f\xb5\xe2\x8f\xb5 bypass permissions on" },

	/*
	 * The primary session opens a shell window when its last one closes.
	 */
	{ "session-created[1]",
	  "shell if -F \"#{==:#{session_name},primary}\" { option set keep-alive-tab autolaunched }" },
	{ "session-renamed[0]",
	  "shell if -F \"#{==:#{session_name},primary}\" { option set keep-alive-tab autolaunched } { option set -u keep-alive-tab }" },

	/*
	 * Commands in the at menu, each with its description and search words.
	 * move-window alone is the menu's; given arguments it is tmux's own
	 * (TMUX-268).
	 */
	{ "command-alias[100]",
	  "move-window=shell run -C \"#{E:@move-window}\"" },
	{ "command-alias-note[100]",
	  "move-window=Send this window to another session" },
	{ "command-alias[101]",
	  "bring-to-session=shell run -C \"#{E:@bring-to-session}\"" },
	{ "command-alias-note[101]",
	  "bring-to-session=Send this window to another session and go there with it" },
	{ "command-alias[102]",
	  "reorder-window=menu open -T \" reorder window \" -x C -y C Front f { tab move -b -t :^ ; tab move -r } Forward w { shell if -F \"#{tab_start_flag}\" {} { tab swap -t :-1 ; tab select -t :-1 } } Backward s { shell if -F \"#{tab_end_flag}\" {} { tab swap -t :+1 ; tab select -t :+1 } } Back b { tab move -a -t :$ ; tab move -r }" },
	{ "command-alias-note[102]",
	  "reorder-window=Move this window to the front, the back, or one place either way" },
	{ "command-alias[130]",
	  "window-nav=command prompt -T window-target { tab select -t '%%' }" },
	{ "command-alias-note[130]",
	  "window-nav=Go to a window by searching for it" },
	{ "command-alias-tags[130]",
	  "window-nav=go switch window tab find nav" },
	{ "command-alias[113]",
	  "claude-for-this-app=shell run -C \"#{E:@work-on-app} claude\"" },
	{ "command-alias-note[113]",
	  "claude-for-this-app=Start Claude in the repo of the app in this tab" },
	{ "command-alias-tags[113]",
	  "claude-for-this-app=claude agent start app repo" },
	{ "command-alias[114]",
	  "codex-for-this-app=shell run -C \"#{E:@work-on-app} codex\"" },
	{ "command-alias-note[114]",
	  "codex-for-this-app=Start Codex in the repo of the app in this tab" },
	{ "command-alias-tags[114]",
	  "codex-for-this-app=codex agent start app repo" },
	{ "command-alias[111]",
	  "claude-relaunch-with-chrome=shell if -F '#{@claude-session}' { shell run -C 'pane respawn -k -c \"#{@claude-cwd}\" \"#{@fzt-automate}\" resume-claude #{@claude-session} --chrome' } { message show 'No Claude session in this window' }" },
	{ "command-alias-note[111]",
	  "claude-relaunch-with-chrome=Restart this window's Claude session with Claude in Chrome connected" },
	{ "command-alias-tags[111]",
	  "claude-relaunch-with-chrome=claude agent chrome browser restart relaunch" },
	{ "command-alias[115]",
	  "reload-app=shell if -F '#{@codex-session}' { shell run -C 'pane respawn -k -c \"#{@codex-cwd}\" #{s/[^a-z]id[^a-z]/#{@codex-session}/:@session-set-resume-codex}' } { shell if -F '#{@claude-session}' { shell run -C 'pane respawn -k -c \"#{@claude-cwd}\" #{E;s/[^a-z]id[^a-z]/#{@claude-session}/:@session-set-resume}' } { pane respawn -k } }" },
	{ "command-alias-note[115]",
	  "reload-app=Restart the app in this pane, resuming a Claude or Codex conversation" },
	{ "command-alias-tags[115]",
	  "reload-app=reload restart relaunch app claude codex" },
	{ "command-alias[116]",
	  "toggle-bypass-label=shell if -F '#{pane-hidden-text}' { option set -gu pane-hidden-text[0] ; option set -gu pane-hidden-text[1] ; option set -gu pane-hidden-text[2] } { option set -gu pane-hidden-text }" },
	{ "command-alias-note[116]",
	  "toggle-bypass-label=Show or hide Claude Code's bypass permissions label" },
	{ "command-alias-tags[116]",
	  "toggle-bypass-label=claude bypass permissions label show hide" },
	{ "command-alias[117]",
	  "toggle-agent-sounds=shell if -F '#{command-alias[90]}' { option set -su command-alias[90] ; option set -gu bell-action ; message show 'Agent sounds on' } { option set -s command-alias[90] 'play-sound=sound play -s muted' ; option set -g bell-action none ; message show 'Agent sounds muted' }" },
	{ "command-alias-note[117]",
	  "toggle-agent-sounds=Mute or unmute Claude and Codex sounds and terminal bells until toggled again" },
	{ "command-alias-tags[117]",
	  "toggle-agent-sounds=sound sounds mute unmute audio quiet notification claude codex agent bell beep looper" },
	/*
	 * command-alias[112], system-session, is composed from the program
	 * table the world's build compiled in from each app's ordos.toml
	 * (at-programs.c, AHT-231) over home-sync's programs.conf (AHT-193),
	 * read as the server starts (at_defaults_late).
	 */
	/*
	 * The conversation's side panel is at-claude's own split (AGT-49):
	 * strip works out its view and at-claude shows it.
	 */
	{ "command-alias[120]",
	  "links=shell run -b '" AT_ROLE_RUN("strip") " menu --session \"#{@claude-session}\" --pane \"#{pane_id}\" --part links'" },
	{ "command-alias-note[120]",
	  "links=Show this conversation\xe2\x80\x99s PRs, work packages and history" },
	{ "command-alias-tags[120]",
	  "links=links pr prs ticket followup history strip conversation" },
};

static const char *const at_commands[] = {
	/*
	 * Prefix keys: t a new window, 9 the last one, b hides the window bar. The
	 * status-left menu has nothing to click on the window bar.
	 */
	"key unbind C-b",
	"key bind t tab new",
	"key bind 9 tab last",
	"key bind b shell if -F '#{==:#{status},off}' 'option set -g status on' 'option set -g status off'",
	"key unbind -n MouseDown3StatusLeft",
	"key unbind -n M-MouseDown3StatusLeft",

	/*
	 * A full-screen program that leaves the mouse to tmux gets the wheel as
	 * arrow keys (AHT-11).
	 */
	"key bind -n WheelUpPane shell if -F -t = '#{||:#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { shell if -F -t = '#{alternate_on}' { pane send-keys -t = -N 3 Up } { pane copy-mode -e -t = } }",
	"key bind -n WheelDownPane shell if -F -t = '#{||:#{pane_in_mode},#{mouse_any_flag}}' { pane send-keys -M } { shell if -F -t = '#{alternate_on}' { pane send-keys -t = -N 3 Down } }",

	/*
	 * A drag selects text unless the program asked for drags (1002 or 1003): one
	 * that asked only for clicks (1000) keeps them, and the drag selects as it
	 * does over a program that took no mouse (TMUX-227).
	 */
	"key bind -n MouseDrag1Pane shell if -F '#{||:#{pane_in_mode},#{||:#{mouse_button_flag},#{mouse_all_flag}}}' { pane send-keys -M } { pane copy-mode -M }",

	/*
	 * Windows-style keys: Ctrl+Tab, Ctrl+1..9, Ctrl+W, Ctrl+Shift+PgUp/PgDn,
	 * Ctrl+N, Ctrl+` between sessions, Ctrl+Shift+T reopening the last window.
	 */
	"key bind -n C-Tab tab next",
	"key bind -n C-BTab tab previous",
	"key bind -n C-1 tab select -t 1",
	"key bind -n C-2 tab select -t 2",
	"key bind -n C-3 tab select -t 3",
	"key bind -n C-4 tab select -t 4",
	"key bind -n C-5 tab select -t 5",
	"key bind -n C-6 tab select -t 6",
	"key bind -n C-7 tab select -t 7",
	"key bind -n C-8 tab select -t 8",
	"key bind -n C-9 tab last",
	"key bind -n -N 'Close the active pane, or the window when it has only one' C-w shell if -F '#{>:#{tab_panes},1}' { shell run -C 'command confirm -p \"close pane #{?@claude-session,claude,#{?@codex-session,codex,#{pane_current_command}}}? (y/n)\" \"pane kill -t #{pane_id}\"' } { command confirm -p \"close window #W? (y/n)\" \"tab kill\" }",
	"key bind -n C-S-PPage tab swap -t -1 \\; tab select -t -1",
	"key bind -n C-S-NPage tab swap -t +1 \\; tab select -t +1",
	"key bind -n C-n command prompt -p \"new session name:\" \"session new -s '%%'\"",
	"key bind -n 'C-`' client switch -n -O index",
	"key bind -n 'C-~' client switch -p -O index",
	"key bind -n 'C-S-`' client switch -p -O index",
	"key bind -n -N 'Reopen the window closed last' C-S-t tab reopen",
	"key bind -n -N 'Give the side panel the keyboard' C-S-o shell run -b '" AT_ROLE_RUN("at-claude") " panel -session \"#{@claude-session}\" -focus'",

	/*
	 * What move-window and bring-to-session run.
	 */
	"option set -g @move-window '#{?#{==:#{server_sessions},2},tab move -t \"=#{S:#{?#{==:#{session_name},#{client_session}},,#{session_name}}}:\",menu open -T \" move window to \" -x C -y C #{S:#{?#{==:#{session_name},#{client_session}},,\"#{session_name}\" \"#{s/^(.).*/\\1/:session_name}\" \"tab move -t \\\"=#{session_name}:\\\"\" }}}'",
	"option set -g @bring-to-session '#{?#{==:#{server_sessions},2},#{S:#{?#{==:#{session_name},#{client_session}},,tab move -t \"=#{session_name}:\" ; client switch -t \"=#{session_name}\"}},menu open -T \" bring window to \" -x C -y C #{S:#{?#{==:#{session_name},#{client_session}},,\"#{session_name}\" \"#{s/^(.).*/\\1/:session_name}\" \"tab move -t \\\"=#{session_name}:\\\" ; client switch -t \\\"=#{session_name}\\\"\" }}}'",

	/*
	 * The at menu (SHELL-247): Ctrl+B opens it at its tmux folder, Alt+Tab and
	 * Alt+Shift+Tab at its open windows (TMUX-209), which at-terminal hands to
	 * tmux while it is in front. fzt-automate draws it from a copy that stays
	 * running (-S, resident.c, FZTA-25), which the at server starts with
	 * itself, so a menu opens without a program starting for it. @fzt-automate
	 * is its role: the resident runs it from the world's file, and a window
	 * starts it as AT_ROLE("#{@fzt-automate}").
	 */
	"option set -g @fzt-automate fzt-automate",
	"shell if -F '" AT_SERVER "' { role start -S fzt-automate }",
	"option set -g @at-menu 'palette open -S -R -b none -w 90% -h 80% \"#{@fzt-automate}\" --popup --tab \"#{tab_id}\" --client \"#{client_name}\"'",
	"key bind -n C-b shell run -C '#{E:@at-menu} --open tmux'",
	"key bind -n M-Tab shell run -C '#{E:@at-menu} --open windows'",
	"key bind -n M-BTab shell run -C '#{E:@at-menu} --open windows'",

	/*
	 * Ctrl+T chords (keys pressed while Ctrl stays held): a plain window on
	 * release, or a window on the at menu (+a), Claude (+c), Codex (+o), or an
	 * agent in the repo of the app in this tab (+r, +e). @claude-app is the app
	 * a Claude window runs, which fzt-automate reads (ATC-7). With at-claude,
	 * +c starts it on its own repo list straight away: through fzt-automate's
	 * launch-claude it waited on another program, two tmux calls and a respawn,
	 * about a second on a busy PC (SES-317). Claude Code still goes through
	 * launch-claude, which picks the folder before starting it.
	 */
	"option set -g @claude-app at-claude",
	"key bind -n C-t client switch -T ctrl-t -H -R 'tab new'",
	"key bind -T ctrl-t C-a shell run -C 'tab new -o remain-on-exit=failed " AT_ROLE("#{@fzt-automate}") " --run'",
	"key bind -T ctrl-t C-c shell if -F '#{==:#{@claude-app},at-claude}' "
	    "{ shell run -C 'tab new -c \"" AT_REPOS "\" -o remain-on-exit=failed " AT_ROLE("at-claude") " -pick-repo' } "
	    "{ shell run -C 'tab new -o remain-on-exit=failed " AT_ROLE("#{@fzt-automate}") " launch-claude' }",
	"key bind -T ctrl-t C-o shell run -C 'tab new -o remain-on-exit=failed " AT_ROLE("#{@fzt-automate}") " launch-codex'",
	"option set -g @work-on-app 'tab new -a -o @at-origin-window=#{tab_id} -o remain-on-exit=failed " AT_ROLE("#{@fzt-automate}") " work-on-app'",
	"key bind -T ctrl-t C-r shell run -C '#{E:@work-on-app} claude'",
	"key bind -T ctrl-t C-e shell run -C '#{E:@work-on-app} codex'",

	/*
	 * What a restore, reopen-window and reload-app run for an agent's pane:
	 * a format, expanded where it is run.
	 */
	"option set -g @session-set-resume '" AT_ROLE("fzt-automate") " resume-claude {id}'",
	"option set -g @session-set-resume-codex '" AT_PROGRAM("codex") " --no-daemon resume {id}'",

	/*
	 * A follow-up's session starts from the @followup folder and guide
	 * (strip spawn, AGT-3). The guide is home-sync's local copy
	 * of the home profile, not the NAS (SES-227).
	 */
	"option set -g @followup-repos '" AT_REPOS "'",
	"option set -g @followup-guide \"" AT_LOCAL "/shell-config-profile-home/claude/topics/spawned-session.md\"",

	/*
	 * Only the at server, the one at-terminal shows: its session set, Win
	 * (its summon closes an at menu resting on a success, which fzt-automate
	 * records in @at-menu-done, ATT-45; the binding clears the mark itself
	 * before display-popup -C, since a popup ended that way is killed and
	 * fzt-automate never clears it), Ctrl+Win (a summon that leaves any menu
	 * open, TMUX-261) and desktop Alt+Tab, each a summon by raise-window: the
	 * sessions role tells the world's one window to come forward, or starts
	 * it. A throwaway server has none. The programs it
	 * starts are at_late_commands'.
	 */
	"shell if -F '" AT_SERVER "' { option set -g @session-set-dir \"" AT_USER "/.tmux-session-set\" ; key bind -T global Win shell if -F '#{global_key_terminal_foreground}' { shell run -C '#{E:@at-menu}' ; shell run -C 'system-session' } { shell if -F '#{==:#{@at-menu-done},#{client_name}}' { option set -su @at-menu-done ; popup open -C } ; window raise } ; key bind -T global-no-client Win window raise ; key bind -T global C-Win window raise ; key bind -T global-no-client C-Win window raise ; key bind -T global M-Tab { window raise ; shell run -C '#{E:@at-menu} --open windows' } ; key bind -T global M-BTab { window raise ; shell run -C '#{E:@at-menu} --open windows' } ; key bind -T global-no-client M-Tab window raise -K M-Tab ; key bind -T global-no-client M-BTab window raise -K M-BTab }",
};

/*
 * How the programs at keeps running start is home-sync's, declared once there
 * (AHT-193): spt's NAS flag lived both here and in home-sync, and the running
 * copy kept it after both changed. Every run writes them into programs.conf,
 * the system-session alias and @at-programs-start, and sources it into the at
 * server; a server starting before any run reads the last one's. Only the at
 * server runs the starts, once as it starts (at_programs_start), so a run
 * sourcing the file again starts nothing. The session set runs them
 * (session_set_started), holding them with its restore while programs.conf's
 * @session-set-ready-file can't be read (AHT-206). These run after this
 * build's default key bindings are recorded: source-file waits for its file,
 * and queued before that record it left an upgraded server with no defaults
 * to compare against.
 *
 * Each app now declares its own programs, in its ordos.toml, compiled into the
 * world's program table, and whenever a programs.conf has been sourced, there
 * or not, the alias and the starts are composed from that table over what
 * programs.conf set
 * (at-programs.c, AHT-231). Once the starts have run, @at-programs-started
 * says so, and a keep program found not running at a later composition is
 * started then.
 */
static const char *const at_late_commands[] = {
	"config load -q \"" AT_LOCAL "/at-home/programs.conf\"",
};
/*
 * Once a world: a build that took over a running one (upgrade-server) has the
 * mark carried with the options and starts nothing the table already started.
 */
static const char at_programs_start[] =
	"shell if -F '#{&&:" AT_SERVER ",#{!:#{@at-programs-started}}}' { shell if -F '#{@at-programs-start}' { shell run -C '#{E:@at-programs-start}' } ; option set -g @at-programs-started 1 }";

/* Give a new option the at system's default, where it has one. */
void
at_defaults_option(const void *o)
{
	const char	*name = option_entry_name(o), *at;
	size_t		 len = strlen(name);
	char		*cause = NULL;
	u_int		 i;

	for (i = 0; i < nitems(at_options); i++) {
		at = at_options[i].name;
		if (strncmp(at, name, len) != 0)
			continue;
		if (at[len] == '\0') {
			if (option_entry_set(o, at_options[i].value,
			    &cause) != 0)
				fatalx("bad at default %s: %s", at, cause);
		} else if (at[len] == '[') {
			if (option_entry_array_set(o,
			    strtoul(at + len + 1, NULL, 10), at_options[i].value,
			    &cause) != 0)
				fatalx("bad at default %s: %s", at, cause);
		}
	}
}

static void
at_defaults_queue(const char *const *commands, u_int n)
{
	struct command_list	*list;
	char			*cause = NULL;
	u_int			 i;

	for (i = 0; i < n; i++) {
		if ((list = command_parse(commands[i], &cause)) == NULL) {
			log_debug("%s", cause);
			fatalx("bad at default: %s", commands[i]);
		}
		command_queue_list(ORDOS_NONE, list, NULL);
		command_list_free(list);
	}
}

/* Queue the user options and key bindings, after tmux's own bindings. */
void
at_defaults_init(void)
{
	at_defaults_queue(at_commands, nitems(at_commands));
}

/*
 * Queue what comes after the defaults are recorded: programs.conf, or the file
 * ORDOS_PROGRAMS_CONF names instead. The tests name one of their own, so a test
 * server never reads the PC's (TMUX-254: on upstairspc's runner, with no S: in
 * session 0, its @session-set-ready-file held every test server). The
 * program table is composed over it once it has been sourced
 * (cmd-source-file.c).
 */
void
at_defaults_late(void)
{
	const char	*conf = getenv("ORDOS_PROGRAMS_CONF");
	char		*command, *path, *cp;

	/*
	 * A Windows path's backslashes are separators, written as / so the
	 * command line below reads them as they are; a quote or $ can't be
	 * written there, so a file named with one is refused, and said so.
	 */
	path = (conf == NULL) ? NULL : xstrdup(conf);
	for (cp = path; cp != NULL && *cp != '\0'; cp++) {
		if (*cp == '\\')
			*cp = '/';
	}
	if (path != NULL && *path != '\0' && strpbrk(path, "\"$") == NULL) {
		xasprintf(&command, "config load -q \"%s\"", path);
		at_defaults_queue((const char *const *)&command, 1);
		free(command);
	} else {
		if (path != NULL && *path != '\0') {
			log_message("ORDOS_PROGRAMS_CONF refused", "path", conf,
			    "why", "a quote or $ in its name", NULL);
		}
		at_defaults_queue(at_late_commands, nitems(at_late_commands));
	}
	free(path);
	session_set_queue_started(at_programs_start);
}


/*
 * The at system's default text, for the check that every default reads with
 * the old names gone (ORD-23, the at-tmux test defaults_all_read): the idx'th
 * of the commands queued at start, the late ones and the starts ('c'), then
 * each option's value ('o', named by *name). NULL past the last.
 */
const char *
at_defaults_text(u_int idx, const char **name, int *kind)
{
	*kind = 'c';
	*name = NULL;
	if (idx < nitems(at_commands))
		return (at_commands[idx]);
	idx -= nitems(at_commands);
	if (idx < nitems(at_late_commands))
		return (at_late_commands[idx]);
	idx -= nitems(at_late_commands);
	if (idx == 0)
		return (at_programs_start);
	idx--;
	if (idx < nitems(at_options)) {
		*kind = 'o';
		*name = at_options[idx].name;
		return (at_options[idx].value);
	}
	return (NULL);
}
