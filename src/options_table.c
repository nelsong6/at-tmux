// The options table (options-table.c): every option the core has, its type, scope, limits and
// default. The pieces add theirs through the registry before any option is made
// (sessions_registry_options), and the table is this list followed by theirs, in that order.
//
// From tmux's options-table.c:
// Copyright (c) 2011 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/options.h"

#include "platform.h"

// The editor a new server defaults to (compat.h, win32-platform.h). The shell is the world's
// (world_shell.c): no option names one.
#ifdef _WIN32
#define OPTIONS_TABLE_PATH_VI "notepad.exe"
#else
#define OPTIONS_TABLE_PATH_VI "/usr/bin/vi"
#endif

const char sessions_options_claude_style[] =
    "#{?@claude-style,#{E:@claude-style},"
    "#{?#{==:#{@claude},working},#[fg=#39bae6],"
    "#{?#{||:#{==:#{@claude},waiting},#{==:#{@claude},attention}},"
    "#[fg=#ffb454],}}}";

bool sessions_option_entry_is_array(const struct sessions_option_entry *e) {
    return (e->flags & SESSIONS_OPTION_IS_ARRAY) != 0;
}

static const char *const options_table_mode_keys[] = {
    "emacs",
    "vi",
};
static const char *const options_table_clock_mode_style[] = {
    "12",
    "24",
    "12-with-seconds",
    "24-with-seconds",
};
static const char *const options_table_status[] = {
    "off",
    "on",
    "2",
    "3",
    "4",
    "5",
};
static const char *const options_table_message_line[] = {
    "0",
    "1",
    "2",
    "3",
    "4",
};
static const char *const options_table_status_keys[] = {
    "emacs",
    "vi",
};
static const char *const options_table_status_justify[] = {
    "left",
    "centre",
    "right",
    "absolute-centre",
};
static const char *const options_table_status_position[] = {
    "top",
    "bottom",
};
static const char *const options_table_bell_action[] = {
    "none",
    "any",
    "current",
    "other",
};
static const char *const options_table_visual_bell[] = {
    "off",
    "on",
    "both",
};
static const char *const options_table_cursor_style[] = {
    "default",
    "blinking-block",
    "block",
    "blinking-underline",
    "underline",
    "blinking-bar",
    "bar",
};
static const char *const options_table_pane_scrollbars[] = {
    "off",
    "modal",
    "on",
};
static const char *const options_table_pane_scrollbars_position[] = {
    "right",
    "left",
};
static const char *const options_table_pane_status[] = {
    "off",
    "top",
    "bottom",
};
static const char *const options_table_pane_border_indicators[] = {
    "off",
    "colour",
    "arrows",
    "both",
};
static const char *const options_table_pane_border_lines[] = {
    "single",
    "double",
    "heavy",
    "simple",
    "number",
    "spaces",
};
static const char *const options_table_popup_border_lines[] = {
    "single",
    "double",
    "heavy",
    "simple",
    "rounded",
    "padded",
    "none",
};
static const char *const options_table_set_clipboard[] = {
    "off",
    "external",
    "on",
};
static const char *const options_table_get_clipboard[] = {
    "off",
    "buffer",
    "request",
    "both",
};
static const char *const options_table_window_size[] = {
    "largest",
    "smallest",
    "manual",
    "latest",
};
static const char *const options_table_remain_on_exit[] = {
    "off",
    "on",
    "failed",
    "relaunch",
};
static const char *const options_table_destroy_unattached[] = {
    "off",
    "on",
    "keep-last",
    "keep-group",
};
static const char *const options_table_detach_on_destroy[] = {
    "off",
    "on",
    "no-detached",
    "previous",
    "next",
};
static const char *const options_table_extended_keys[] = {
    "off",
    "on",
    "always",
};
static const char *const options_table_extended_keys_format[] = {
    "csi-u",
    "xterm",
};
static const char *const options_table_allow_passthrough[] = {
    "off",
    "on",
    "all",
};
static const char *const options_table_status_format_default[] = {
    "#[align=left range=left #{E:status-left-style}]#[push-default]#{T;=/#{status-left-length}:status-left}#[pop-default]#[norange default]#[list=#{?status-single-tab,focus-only,collapse} align=#{status-justify}]#[list=left-marker]\342\227\200 #[list=right-marker] \342\226\266#[list=on]#{W:#[range=window|#{tab_index} #{E:tab-status-style}#{?#{&&:#{tab_last_flag},#{!=:#{E:tab-status-last-style},default}}, #{E:tab-status-last-style},}#{?#{&&:#{tab_bell_flag},#{!=:#{E:tab-status-bell-style},default}}, #{E:tab-status-bell-style},#{?#{&&:#{||:#{tab_activity_flag},#{tab_silence_flag}},#{!=:#{E:tab-status-activity-style},default}}, #{E:tab-status-activity-style},}}]#[push-default]#{T:tab-status-format}#[pop-default]#[norange default]#{?loop_last_flag,,#{tab-status-separator}},#[range=window|#{tab_index} list=focus #{?#{!=:#{E:tab-status-current-style},default},#{E:tab-status-current-style},#{E:tab-status-style}}#{?#{&&:#{tab_last_flag},#{!=:#{E:tab-status-last-style},default}}, #{E:tab-status-last-style},}#{?#{&&:#{tab_bell_flag},#{!=:#{E:tab-status-bell-style},default}}, #{E:tab-status-bell-style},#{?#{&&:#{||:#{tab_activity_flag},#{tab_silence_flag}},#{!=:#{E:tab-status-activity-style},default}}, #{E:tab-status-activity-style},}}]#[push-default]#{T:tab-status-current-format}#[pop-default]#[norange list=on default]#{?loop_last_flag,,#{tab-status-separator}}}#[nolist align=right range=right #{E:status-right-style}]#[push-default]#{T;=/#{status-right-length}:status-right}#[pop-default]#[norange default]",
    "#[align=left]#{R: ,#{n:#{session_name}}}P: #[norange default]#[list=on align=#{status-justify}]#[list=left-marker]<#[list=right-marker]>#[list=on]#{P:#[range=pane|#{pane_id} #{E:pane-status-style}]#[push-default]#P[#{pane_width}x#{pane_height}]#[pop-default]#[norange list=on default]  ,#[range=pane|#{pane_id} list=focus #{?#{!=:#{E:pane-status-current-style},default},#{E:pane-status-current-style},#{E:pane-status-style}}]#[push-default]#P[#{pane_width}x#{pane_height}]*#[pop-default]#[norange list=on default] }",
    "#[align=left]#{R: ,#{n:#{session_name}}}S: #[norange default]#[list=on align=#{status-justify}]#[list=left-marker]<#[list=right-marker]>#[list=on]#{S:#[range=session|#{session_id} #{E:session-status-style}]#[push-default]#S#{session_alert}#[pop-default]#[norange list=on default]  ,#[range=session|#{session_id} list=focus #{?#{!=:#{E:session-status-current-style},default},#{E:session-status-current-style},#{E:session-status-style}}]#[push-default]#S*#{session_alert}#[pop-default]#[norange list=on default] }",
};

const struct sessions_option_entry sessions_options_builtin[] = {
    {.name = "backspace", .kind = SESSIONS_OPTION_KEY, .scope = SESSIONS_SCOPE_SERVER, .default_num = 0177, .text = "The key to send for backspace."},
    {.name = "buffer-limit", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SERVER, .minimum = 1, .maximum = INT32_MAX, .default_num = 50, .text = "The maximum number of automatic buffers. When this is reached, the oldest buffer is deleted."},
    {.name = "command-alias", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "split-pane=pane split,splitp=pane split,server-info=message list -JT,info=message list -JT,choose-window=session choose -w,choose-session=session choose -s", .separator = ",", .text = "Array of command aliases. Each entry is an alias and a command separated by '='."},
    {.name = "command-alias-note", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "", .separator = ",", .text = "Array of descriptions for command aliases. Each entry is an alias and its description separated by '='."},
    {.name = "command-alias-tags", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "", .separator = ",", .text = "Array of tags for command aliases. Each entry is an alias and its space-separated tags separated by '='."},
    {.name = "codepoint-widths", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "", .separator = ",", .text = "Array of override widths for Unicode codepoints."},
    {.name = "copy-command", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .default_str = "", .text = "Shell command run when text is copied. If empty, no command is run."},
    {.name = "cursor-colour", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_TAB_PANE, .default_num = -1, .text = "Colour of the cursor."},
    {.name = "cursor-style", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB_PANE, .choices = options_table_cursor_style, .choice_count = 7, .default_num = 0, .text = "Style of the cursor."},
    {.name = "default-client-command", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SERVER, .default_str = "session new", .text = "Default command to run when tmux is run without a command."},
    {.name = "default-terminal", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .default_str = "ix-256color", .text = "Default for the 'TERM' environment variable."},
    {.name = "editor", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .default_str = OPTIONS_TABLE_PATH_VI, .text = "Editor run to edit files."},
    {.name = "escape-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SERVER, .minimum = 0, .maximum = INT32_MAX, .default_num = 10, .text = "Time to wait before assuming a key is Escape.", .unit = "milliseconds"},
    {.name = "exit-empty", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SERVER, .default_num = 1, .text = "Whether the server should exit if there are no sessions."},
    {.name = "exit-unattached", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SERVER, .default_num = 0, .text = "Whether the server should exit if there are no attached clients."},
    {.name = "extended-keys", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SERVER, .choices = options_table_extended_keys, .choice_count = 3, .default_num = 0, .text = "Whether to request extended key sequences from terminals that support it."},
    {.name = "extended-keys-format", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SERVER, .choices = options_table_extended_keys_format, .choice_count = 2, .default_num = 1, .text = "The format of emitted extended key sequences."},
    {.name = "focus-events", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SERVER, .default_num = 1, .text = "Whether to send focus events to applications."},
    {.name = "get-clipboard", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SERVER, .choices = options_table_get_clipboard, .choice_count = 4, .default_num = 1, .text = "When an application requests the clipboard, whether to ignore the request ('off'); respond with the newest buffer ('buffer'); request the clipboard from the most recently used terminal ('request'); or to request the clipboard, create a buffer, and send it to the application ('both')."},
    {.name = "history-file", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .default_str = "", .text = "Location of the command prompt history file. Empty does not write a history file."},
    {.name = "input-buffer-size", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SERVER, .minimum = SESSIONS_INPUT_BUF_DEFAULT_SIZE, .maximum = UINT32_MAX, .default_num = SESSIONS_INPUT_BUF_DEFAULT_SIZE, .text = "Number of bytes accepted in a single input before dropping."},
    {.name = "menu-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Default style of menu."},
    {.name = "menu-selected-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=yellow,fg=black", .separator = ",", .text = "Default style of selected menu item."},
    {.name = "menu-border-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Default style of menu borders."},
    {.name = "menu-border-lines", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_popup_border_lines, .choice_count = 7, .default_num = 0, .text = "Type of characters used to draw menu border lines. Some of these are only supported on terminals with UTF-8 support."},
    {.name = "message-limit", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SERVER, .minimum = 0, .maximum = INT32_MAX, .default_num = 1000, .text = "Maximum number of server messages to keep."},
    {.name = "prefix-timeout", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SERVER, .minimum = 0, .maximum = INT32_MAX, .default_num = 0, .text = "The timeout for the prefix key if no subsequent key is pressed. Zero means disabled.", .unit = "milliseconds"},
    {.name = "prompt-history-limit", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SERVER, .minimum = 0, .maximum = INT32_MAX, .default_num = 100, .text = "Maximum number of commands to keep in history."},
    {.name = "set-clipboard", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SERVER, .choices = options_table_set_clipboard, .choice_count = 3, .default_num = 1, .text = "Whether to attempt to set the system clipboard ('on' or 'external') and whether to allow applications to create paste buffers with an escape sequence ('on' only)."},
    {.name = "terminal-overrides", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "linux*:AX@", .separator = ",", .text = "List of terminal capabilities overrides."},
    {.name = "terminal-features", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "xterm*:clipboard:ccolour:cstyle:focus:title,screen*:title,rxvt*:ignorefkeys", .separator = ",", .text = "List of terminal features, used if they cannot be automatically detected."},
    {.name = "user-keys", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SERVER, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "", .separator = ",", .text = "User key assignments. Each sequence in the list is translated into a key: 'User0', 'User1' and so on."},
    {.name = "variation-selector-always-wide", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SERVER, .default_num = 1, .text = "If the Unicode VS16 codepoint should always be treated as a wide character."},
    {.name = "activity-action", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_bell_action, .choice_count = 4, .default_num = 3, .text = "Action to take on an activity alert."},
    {.name = "assume-paste-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT32_MAX, .default_num = 1, .text = "Maximum time between input to assume it is pasting rather than typing.", .unit = "milliseconds"},
    {.name = "base-index", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT32_MAX, .default_num = 0, .text = "Default index of the first window in each session."},
    {.name = "bell-action", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_bell_action, .choice_count = 4, .default_num = 1, .text = "Action to take on a bell alert."},
    {.name = "default-command", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "", .text = "Default command to run in new panes, in the world's shell. If empty, the world's shell is started."},
    {.name = "default-size", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "80x24", .pattern = "[0-9]*x[0-9]*", .text = "Initial size of new sessions."},
    {.name = "destroy-unattached", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_destroy_unattached, .choice_count = 4, .default_num = 0, .text = "Whether to destroy sessions when they have no attached clients, or keep the last session whether in the group."},
    {.name = "detach-on-destroy", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_detach_on_destroy, .choice_count = 5, .default_num = 1, .text = "Whether to detach when a session is destroyed, or switch the client to another session if any exist."},
    {.name = "display-panes-active-colour", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_SESSION, .default_num = 1, .text = "Colour of the active pane for 'pane display'."},
    {.name = "display-panes-colour", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_SESSION, .default_num = 4, .text = "Colour of not active panes for 'pane display'."},
    {.name = "display-panes-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 1, .maximum = INT32_MAX, .default_num = 1000, .text = "Time for which 'pane display' should show pane numbers.", .unit = "milliseconds"},
    {.name = "display-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT32_MAX, .default_num = 750, .text = "Time for which status line messages should appear.", .unit = "milliseconds"},
    {.name = "focus-follows-mouse", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 0, .text = "Whether moving the mouse into a pane selects it."},
    {.name = "history-limit", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT32_MAX, .default_num = 2000, .text = "Maximum number of lines to keep in the history for each pane. If changed, the new value applies only to new panes.", .unit = "lines"},
    {.name = "initial-repeat-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = 2000000, .default_num = 0, .text = "Time to wait for a key binding to repeat the first time the key is pressed, if it is bound with the '-r' flag. Subsequent presses use the 'repeat-time' option.", .unit = "milliseconds"},
    {.name = "key-table", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "root", .text = "Default key table. Key presses are first looked up in this table."},
    {.name = "keep-alive-tab", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "", .text = "Name of a window with the default command to open when the session's last window closes, so the session stays; empty to let the session end."},
    {.name = "lock-after-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT32_MAX, .default_num = 0, .text = "Time after which a client is locked if not used.", .unit = "seconds"},
    {.name = "lock-command", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "lock -np", .text = "Shell command to run to lock a client."},
    {.name = "message-command-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=black,fg=yellow", .separator = ",", .text = "Style of the command prompt when in command mode, if 'mode-keys' is set to 'vi'."},
    {.name = "message-line", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_message_line, .choice_count = 5, .default_num = 0, .text = "Position (line) of messages and the command prompt."},
    {.name = "message-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=yellow,fg=black", .separator = ",", .text = "Style of messages and the command prompt."},
    {.name = "mouse", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 0, .text = "Whether the mouse is recognised and mouse key bindings are executed. Applications inside panes can use the mouse even when 'off'."},
    {.name = "prefix", .kind = SESSIONS_OPTION_KEY, .scope = SESSIONS_SCOPE_SESSION, .default_num = ('b' | (int64_t)PLATFORM_KEYC_CTRL), .text = "The prefix key."},
    {.name = "prefix2", .kind = SESSIONS_OPTION_KEY, .scope = SESSIONS_SCOPE_SESSION, .default_num = (int64_t)PLATFORM_KEYC_NONE, .text = "A second prefix key."},
    {.name = "renumber-tabs", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 0, .text = "Whether windows are automatically renumbered rather than leaving gaps."},
    {.name = "repeat-time", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = 2000000, .default_num = 500, .text = "Time to wait for a key binding to repeat, if it is bound with the '-r' flag.", .unit = "milliseconds"},
    {.name = "set-titles", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 0, .text = "Whether to set the terminal title, if supported."},
    {.name = "set-titles-string", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "#S:#I:#W - \"#T\" #{session_alerts}", .text = "Format of the terminal title to set."},
    {.name = "silence-action", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_bell_action, .choice_count = 4, .default_num = 3, .text = "Action to take on a silence alert."},
    {.name = "status", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_status, .choice_count = 6, .default_num = 1, .text = "Number of lines in the status line."},
    {.name = "status-bg", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_SESSION, .default_num = 8, .text = "Background colour of the status line. This option is deprecated, use 'status-style' instead."},
    {.name = "status-fg", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_SESSION, .default_num = 8, .text = "Foreground colour of the status line. This option is deprecated, use 'status-style' instead."},
    {.name = "status-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY, .default_arr = options_table_status_format_default, .default_arr_count = 3, .text = "Formats for the status lines. Each array member is the format for one status line. The default status line is made up of several components which may be configured individually with other options such as 'status-left'."},
    {.name = "status-session-bar", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 1, .text = "Show the session bar when 'status' is on and there is more than one session."},
    {.name = "status-sessions-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "#[align=centre list=on]#[list=left-marker]\342\227\200 #[list=right-marker] \342\226\266#[list=on]#{S:#[range=session|#{session_id} fg=#8a8f98] #{W:#{?#{||:#{==:#{@claude},attention},#{==:#{@claude},waiting}},#{?@claude-style,#{E:@claude-style},#{?#{==:#{@claude},working},#[fg=#39bae6],#{?#{||:#{==:#{@claude},waiting},#{==:#{@claude},attention}},#[fg=#ffb454],}}},}}#{?session_alerts,#[fg=#e05252 bold],}#S#[none bg=default fg=#8a8f98] #[norange default]#{?loop_last_flag,,#[fg=#8a8f98]\342\200\242},#[range=session|#{session_id} list=focus]#[fg=#8a8f98][#S]#[norange none]#{?loop_last_flag,,#[fg=#8a8f98]\342\200\242}}", .text = "Format of the sessions row, drawn above the first status line when 'status' is on and the server has more than one session."},
    {.name = "status-interval", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT32_MAX, .default_num = 15, .text = "Number of seconds between status line updates.", .unit = "seconds"},
    {.name = "status-justify", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_status_justify, .choice_count = 4, .default_num = 3, .text = "Position of the window list in the status line."},
    {.name = "status-keys", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_status_keys, .choice_count = 2, .default_num = 0, .text = "Key set to use at the command prompt."},
    {.name = "status-left", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "", .text = "Contents of the left side of the status line."},
    {.name = "status-left-length", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT16_MAX, .default_num = 10, .text = "Maximum width of the left side of the status line."},
    {.name = "status-left-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the left side of the status line."},
    {.name = "status-position", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_status_position, .choice_count = 2, .default_num = 0, .text = "Position of the status line."},
    {.name = "status-right", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "", .text = "Contents of the right side of the status line."},
    {.name = "status-right-length", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_SESSION, .minimum = 0, .maximum = INT16_MAX, .default_num = 40, .text = "Maximum width of the right side of the status line."},
    {.name = "status-right-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the right side of the status line."},
    {.name = "status-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=default,fg=#8a8f98", .separator = ",", .text = "Style of the status line."},
    {.name = "status-tab-bar", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 1, .text = "Show the window bar when 'status' is on."},
    {.name = "status-single-tab", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_SESSION, .default_num = 0, .text = "Show only the current window in the window bar, even when every window would fit."},
    {.name = "pane-status-current-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the current pane in the status line."},
    {.name = "pane-status-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of panes in the status line, except the current pane."},
    {.name = "prompt-cursor-colour", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_SESSION, .default_num = -1, .text = "Colour of the cursor when in the command prompt."},
    {.name = "prompt-cursor-style", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_cursor_style, .choice_count = 7, .default_num = 0, .text = "Style of the cursor when in the command prompt."},
    {.name = "prompt-command-cursor-style", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_cursor_style, .choice_count = 7, .default_num = 0, .text = "Style of the cursor in the command prompt when in command mode, if 'status-keys' is set to 'vi'."},
    {.name = "session-status-current-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the current session in the status line."},
    {.name = "session-status-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of sessions in the status line, except the current session."},
    {.name = "update-environment", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "DISPLAY KRB5CCNAME MSYSTEM SSH_ASKPASS SSH_AUTH_SOCK SSH_AGENT_PID SSH_CONNECTION WINDOWID XAUTHORITY", .text = "List of environment variables to update in the session environment when a client is attached."},
    {.name = "visual-activity", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_visual_bell, .choice_count = 3, .default_num = 0, .text = "How activity alerts should be shown: a message ('on'), a message and a bell ('both') or nothing ('off')."},
    {.name = "visual-bell", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_visual_bell, .choice_count = 3, .default_num = 0, .text = "How bell alerts should be shown: a message ('on'), a message and a bell ('both') or nothing ('off')."},
    {.name = "visual-silence", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_SESSION, .choices = options_table_visual_bell, .choice_count = 3, .default_num = 0, .text = "How silence alerts should be shown: a message ('on'), a message and a bell ('both') or nothing ('off')."},
    {.name = "word-separators", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_SESSION, .default_str = "!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~", .text = "Characters considered to separate words."},
    {.name = "aggressive-resize", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB, .default_num = 0, .text = "When 'tab-size' is 'smallest', whether the maximum size of a window is the smallest attached session where it is the current window ('on') or the smallest session it is linked to ('off')."},
    {.name = "allow-passthrough", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB_PANE, .choices = options_table_allow_passthrough, .choice_count = 3, .default_num = 0, .text = "Whether applications are allowed to use the escape sequence to bypass tmux. Can be 'off' (disallowed), 'on' (allowed if the pane is visible), or 'all' (allowed even if the pane is invisible)."},
    {.name = "allow-rename", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB_PANE, .default_num = 0, .text = "Whether applications are allowed to use the escape sequence to rename windows."},
    {.name = "allow-set-title", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB_PANE, .default_num = 1, .text = "Whether applications are allowed to use the escape sequence to set the pane title."},
    {.name = "alternate-screen", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB_PANE, .default_num = 1, .text = "Whether applications are allowed to use the alternate screen."},
    {.name = "automatic-rename", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB, .default_num = 1, .text = "Whether windows are automatically renamed."},
    {.name = "automatic-rename-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "#{?pane_in_mode,[tmux],#{pane_current_command}}#{?pane_dead,[dead],}", .text = "Format used to automatically rename windows."},
    {.name = "clock-mode-colour", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_TAB, .default_num = 4, .text = "Colour of the clock in clock mode."},
    {.name = "clock-mode-style", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_clock_mode_style, .choice_count = 4, .default_num = 1, .text = "Time format of the clock in clock mode."},
    {.name = "copy-mode-match-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=cyan,fg=black", .separator = ",", .text = "Style of search matches in copy mode."},
    {.name = "copy-mode-current-match-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=magenta,fg=black", .separator = ",", .text = "Style of the current search match in copy mode."},
    {.name = "copy-mode-mark-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=red,fg=black", .separator = ",", .text = "Style of the marked line in copy mode."},
    {.name = "copy-mode-position-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .default_str = "#[align=right]#{t/p:top_line_time}#{?#{e|>:#{top_line_time},0}, ,}[#{scroll_position}/#{history_size}]#{?search_timed_out, (timed out),#{?search_count, (#{search_count}#{?search_count_partial,+,} results),}}", .text = "Format of the position indicator in copy mode."},
    {.name = "copy-mode-position-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "#{E:mode-style}", .separator = ",", .text = "Style of position indicator in copy mode."},
    {.name = "copy-mode-selection-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "#{E:mode-style}", .separator = ",", .text = "Style of selection in copy mode."},
    {.name = "fill-character", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "", .text = "Character used to fill unused parts of window."},
    {.name = "main-pane-height", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "24", .text = "Height of the main pane in the 'main-horizontal' layout. This may be a percentage, for example '10%'."},
    {.name = "main-pane-width", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "80", .text = "Width of the main pane in the 'main-vertical' layout. This may be a percentage, for example '10%'."},
    {.name = "mode-keys", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_mode_keys, .choice_count = 2, .default_num = 0, .text = "Key set used in copy mode."},
    {.name = "mode-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "noattr,bg=yellow,fg=black", .separator = ",", .text = "Style of indicators and highlighting in modes."},
    {.name = "monitor-activity", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB, .default_num = 0, .text = "Whether an alert is triggered by activity."},
    {.name = "monitor-bell", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB, .default_num = 1, .text = "Whether an alert is triggered by a bell."},
    {.name = "monitor-silence", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_TAB, .minimum = 0, .maximum = INT32_MAX, .default_num = 0, .text = "Time after which an alert is triggered by silence. Zero means no alert."},
    {.name = "other-pane-height", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "0", .text = "Height of the other panes in the 'main-horizontal' layout. This may be a percentage, for example '10%'."},
    {.name = "other-pane-width", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "0", .text = "Height of the other panes in the 'main-vertical' layout. This may be a percentage, for example '10%'."},
    {.name = "pane-active-border-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "#{?pane_in_mode,fg=yellow,#{?synchronize-panes,fg=red,fg=green}}", .separator = ",", .text = "Style of the active pane border."},
    {.name = "pane-base-index", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_TAB, .minimum = 0, .maximum = UINT16_MAX, .default_num = 0, .text = "Index of the first pane in each window."},
    {.name = "pane-hidden-text", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "", .separator = "", .text = "Text drawn as blanks where a pane's row starts with it, after any spaces. The first that matches is hidden."},
    {.name = "pane-border-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .default_str = "#{?pane_active,#[reverse],}#{pane_index}#[default] \"#{pane_title}\"", .text = "Format of text in the pane status lines."},
    {.name = "pane-border-indicators", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_pane_border_indicators, .choice_count = 4, .default_num = 1, .text = "Whether to indicate the active pane by colouring border or displaying arrow markers."},
    {.name = "pane-border-lines", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_pane_border_lines, .choice_count = 6, .default_num = 0, .text = "Type of characters used to draw pane border lines. Some of these are only supported on terminals with UTF-8 support."},
    {.name = "pane-border-status", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_pane_status, .choice_count = 3, .default_num = 0, .text = "Position of the pane status lines."},
    {.name = "pane-border-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the pane status lines."},
    {.name = "pane-colours", .kind = SESSIONS_OPTION_COLOUR, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY, .default_str = "", .text = "The default colour palette for colours zero to 255."},
    {.name = "pane-scrollbars", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_pane_scrollbars, .choice_count = 3, .default_num = 0, .text = "Pane scrollbar state."},
    {.name = "pane-scrollbars-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=black,fg=white,width=1,pad=0", .separator = ",", .text = "Style of the pane scrollbar."},
    {.name = "pane-scrollbars-position", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_pane_scrollbars_position, .choice_count = 2, .default_num = 0, .text = "Pane scrollbar position."},
    {.name = "popup-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Default style of popups."},
    {.name = "popup-border-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Default style of popup borders."},
    {.name = "popup-border-lines", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_popup_border_lines, .choice_count = 7, .default_num = 0, .text = "Type of characters used to draw popup border lines. Some of these are only supported on terminals with UTF-8 support."},
    {.name = "remain-on-exit", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB_PANE, .choices = options_table_remain_on_exit, .choice_count = 4, .default_num = 0, .text = "Whether panes should remain ('on', until Enter) or be automatically killed ('off' or 'failed') when the program inside exits; 'relaunch' keeps it and Enter starts its program again, and a program that exits with code 75 (EX_TEMPFAIL) is started again at once, unless it drew nothing."},
    {.name = "remain-on-exit-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .default_str = "#{?#{==:#{remain-on-exit},relaunch},#{tab_name} stopped (#{?#{!=:#{pane_dead_status},},exit #{pane_dead_status},signal #{pane_dead_signal}}). Press Enter to relaunch.,Pane is dead (#{?#{!=:#{pane_dead_status},},status #{pane_dead_status},}#{?#{!=:#{pane_dead_signal},},signal #{pane_dead_signal},}#, #{t:pane_dead_time})#{?#{==:#{remain-on-exit},on},. Press Enter to close.,}}", .text = "Message shown after the program in a pane has exited, if remain-on-exit is enabled."},
    {.name = "scroll-on-clear", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB_PANE, .default_num = 1, .text = "Whether the contents of the screen should be scrolled intohistory when clearing the whole screen."},
    {.name = "synchronize-panes", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB_PANE, .default_num = 0, .text = "Whether typing should be sent to all panes simultaneously."},
    {.name = "tiled-layout-max-columns", .kind = SESSIONS_OPTION_NUMBER, .scope = SESSIONS_SCOPE_TAB, .minimum = 0, .maximum = UINT16_MAX, .default_num = 0, .text = "Maximum number of columns in the 'tiled' layout. A value of 0 means no limit."},
    {.name = "tab-active-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Default style of the active pane."},
    {.name = "tab-size", .kind = SESSIONS_OPTION_CHOICE, .scope = SESSIONS_SCOPE_TAB, .choices = options_table_window_size, .choice_count = 4, .default_num = 3, .text = "How window size is calculated. 'latest' uses the size of the most recently used client, 'largest' the largest client, 'smallest' the smallest client and 'manual' a size set by the 'tab resize' command."},
    {.name = "tab-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Default style of panes that are not the active pane."},
    {.name = "tab-status-activity-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=#bfbdb6,fg=default", .separator = ",", .text = "Style of windows in the status line with an activity alert."},
    {.name = "tab-status-bell-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of windows in the status line with a bell alert."},
    {.name = "tab-status-current-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "#{?@claude-style,#{E:@claude-style},#{?#{==:#{@claude},working},#[fg=#39bae6],#{?#{||:#{==:#{@claude},waiting},#{==:#{@claude},attention}},#[fg=#ffb454],}}}[#W]#[none]#{?tab_zoomed_flag,#[fg=#39bae6] \357\201\245,}", .text = "Format of the current window in the status line."},
    {.name = "tab-status-current-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the current window in the status line."},
    {.name = "tab-status-format", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "#{?@claude-style,#{E:@claude-style},#{?#{==:#{@claude},working},#[fg=#39bae6],#{?#{||:#{==:#{@claude},waiting},#{==:#{@claude},attention}},#[fg=#ffb454],}}} #{?tab_bell_flag,#[fg=#e05252 bold],}#W#[none bg=default] ", .text = "Format of windows in the status line, except the current window."},
    {.name = "tab-status-last-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "default", .separator = ",", .text = "Style of the last window in the status line."},
    {.name = "tab-status-separator", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .default_str = "\342\200\242", .text = "Separator between windows in the status line."},
    {.name = "tab-status-style", .kind = SESSIONS_OPTION_STRING, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_STYLE, .default_str = "bg=default,fg=#8a8f98", .separator = ",", .text = "Style of windows in the status line, except the current and last windows."},
    {.name = "wrap-search", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB, .default_num = 1, .text = "Whether searching in copy mode should wrap at the top or bottom."},
    {.name = "xterm-keys", .kind = SESSIONS_OPTION_FLAG, .scope = SESSIONS_SCOPE_TAB, .default_num = 1, .text = "Whether xterm-style function key sequences should be sent. This option is no longer used."},
    {.name = "after-key-bind", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-capture", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-copy-mode", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-message-show", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-display", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-kill", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-buffer-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-client-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-key-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-session-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-tab-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-buffer-load", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-ix-lock", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-session-new", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-tab-new", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-buffer-paste", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-pipe", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-queue", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-client-refresh", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-session-rename", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-tab-rename", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-resize", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-tab-resize", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-buffer-save", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-layout-select", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-select", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-tab-select", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-send-keys", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-buffer-set", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-environment-set", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-hook-set", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-option-set", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-environment-show", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-message-list", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-option-show", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-pane-split", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "after-key-unbind", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "alert-activity", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "alert-bell", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "alert-silence", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-active", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-attached", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-detached", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-focus-in", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-focus-out", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-resized", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-session-changed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-light-theme", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "client-dark-theme", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "command-error", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-died", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-exited", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-focus-in", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-focus-out", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-mode-changed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-set-clipboard", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "pane-title-changed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB_PANE, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "session-closed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "session-created", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "session-renamed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "session-tab-changed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "window-layout-changed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "tab-linked", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "window-pane-changed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "window-renamed", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "window-resized", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_TAB, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
    {.name = "tab-unlinked", .kind = SESSIONS_OPTION_COMMAND, .scope = SESSIONS_SCOPE_SESSION, .flags = SESSIONS_OPTION_IS_ARRAY | SESSIONS_OPTION_IS_HOOK, .default_str = "", .separator = ""},
};
const size_t sessions_options_builtin_count = 220;

const struct sessions_option_name_pair sessions_options_other_names[] = {
    {"display-panes-color", "display-panes-colour"},
    {"display-panes-active-color", "display-panes-active-colour"},
    {"clock-mode-color", "clock-mode-colour"},
    {"cursor-color", "cursor-colour"},
    {"prompt-cursor-color", "prompt-cursor-colour"},
    {"pane-colors", "pane-colours"},
};
const size_t sessions_options_other_name_count = 6;
