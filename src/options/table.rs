//! The options table (options-table.c): every option the core has, its type, scope, limits
//! and default. The pieces add theirs through the registry before any option is made
//! (`Registry::options`), and the table is this list followed by theirs, in that order.

use super::{OptionEntry, OptionType, Scope, IS_ARRAY, IS_HOOK, IS_STYLE};

/// A key with Ctrl held, and no key (platform keys.h, kept exactly).
const KEYC_CTRL: i64 = 0x0020_0000_0000_00;
const KEYC_NONE: i64 = 0x000f_f000_0000_00;

/// The editor a new server defaults to (compat.h, win32-platform.h). The shell is the world's
/// (crate::world_shell): no option names one.
#[cfg(windows)]
const PATH_VI: &str = "notepad.exe";
#[cfg(not(windows))]
const PATH_VI: &str = "/usr/bin/vi";

/// The terminal a pane's TERM names, and the lock command (tmux.h).
pub const TMUX_TERM: &str = "ordos-256color";
const TMUX_LOCK_CMD: &str = "lock -np";
/// The smallest input buffer a pane takes (input.c).
pub const INPUT_BUF_DEFAULT_SIZE: i64 = 1_048_576;

const INT_MAX: i64 = i32::MAX as i64;
const UINT_MAX: i64 = u32::MAX as i64;
const SHRT_MAX: i64 = i16::MAX as i64;
const USHRT_MAX: i64 = u16::MAX as i64;

const MODE_KEYS: &[&str] = &["emacs", "vi"];
const CLOCK_MODE_STYLE: &[&str] = &["12", "24", "12-with-seconds", "24-with-seconds"];
const STATUS: &[&str] = &["off", "on", "2", "3", "4", "5"];
const MESSAGE_LINE: &[&str] = &["0", "1", "2", "3", "4"];
const STATUS_KEYS: &[&str] = &["emacs", "vi"];
const STATUS_JUSTIFY: &[&str] = &["left", "centre", "right", "absolute-centre"];
const STATUS_POSITION: &[&str] = &["top", "bottom"];
const BELL_ACTION: &[&str] = &["none", "any", "current", "other"];
const VISUAL_BELL: &[&str] = &["off", "on", "both"];
const CURSOR_STYLE: &[&str] = &[
    "default",
    "blinking-block",
    "block",
    "blinking-underline",
    "underline",
    "blinking-bar",
    "bar",
];
const PANE_SCROLLBARS: &[&str] = &["off", "modal", "on"];
const PANE_SCROLLBARS_POSITION: &[&str] = &["right", "left"];
const PANE_STATUS: &[&str] = &["off", "top", "bottom"];
const PANE_BORDER_INDICATORS: &[&str] = &["off", "colour", "arrows", "both"];
const PANE_BORDER_LINES: &[&str] = &["single", "double", "heavy", "simple", "number", "spaces"];
const POPUP_BORDER_LINES: &[&str] = &[
    "single", "double", "heavy", "simple", "rounded", "padded", "none",
];
const SET_CLIPBOARD: &[&str] = &["off", "external", "on"];
const GET_CLIPBOARD: &[&str] = &["off", "buffer", "request", "both"];
const WINDOW_SIZE: &[&str] = &["largest", "smallest", "manual", "latest"];
const REMAIN_ON_EXIT: &[&str] = &["off", "on", "failed", "relaunch"];
const DESTROY_UNATTACHED: &[&str] = &["off", "on", "keep-last", "keep-group"];
const DETACH_ON_DESTROY: &[&str] = &["off", "on", "no-detached", "previous", "next"];
const EXTENDED_KEYS: &[&str] = &["off", "on", "always"];
const EXTENDED_KEYS_FORMAT: &[&str] = &["csi-u", "xterm"];
const ALLOW_PASSTHROUGH: &[&str] = &["off", "on", "all"];

/// The status line's first row: left, the tab list, right.
const STATUS_FORMAT1: &str = concat!(
    "#[align=left range=left #{E:status-left-style}]",
    "#[push-default]",
    "#{T;=/#{status-left-length}:status-left}",
    "#[pop-default]",
    "#[norange default]",
    "#[list=#{?status-single-tab,focus-only,collapse} ",
    "align=#{status-justify}]",
    "#[list=left-marker]\u{25c0} #[list=right-marker] \u{25b6}",
    "#[list=on]",
    "#{W:",
    "#[range=window|#{tab_index} ",
    "#{E:tab-status-style}",
    "#{?#{&&:#{tab_last_flag},",
    "#{!=:#{E:tab-status-last-style},default}}, ",
    "#{E:tab-status-last-style},",
    "}",
    "#{?#{&&:#{tab_bell_flag},",
    "#{!=:#{E:tab-status-bell-style},default}}, ",
    "#{E:tab-status-bell-style},",
    "#{?#{&&:#{||:#{tab_activity_flag},",
    "#{tab_silence_flag}},",
    "#{!=:",
    "#{E:tab-status-activity-style},",
    "default}}, ",
    "#{E:tab-status-activity-style},",
    "}",
    "}",
    "]",
    "#[push-default]",
    "#{T:tab-status-format}",
    "#[pop-default]",
    "#[norange default]",
    "#{?loop_last_flag,,#{tab-status-separator}}",
    ",",
    "#[range=window|#{tab_index} list=focus ",
    "#{?#{!=:#{E:tab-status-current-style},default},",
    "#{E:tab-status-current-style},",
    "#{E:tab-status-style}",
    "}",
    "#{?#{&&:#{tab_last_flag},",
    "#{!=:#{E:tab-status-last-style},default}}, ",
    "#{E:tab-status-last-style},",
    "}",
    "#{?#{&&:#{tab_bell_flag},",
    "#{!=:#{E:tab-status-bell-style},default}}, ",
    "#{E:tab-status-bell-style},",
    "#{?#{&&:#{||:#{tab_activity_flag},",
    "#{tab_silence_flag}},",
    "#{!=:",
    "#{E:tab-status-activity-style},",
    "default}}, ",
    "#{E:tab-status-activity-style},",
    "}",
    "}",
    "]",
    "#[push-default]",
    "#{T:tab-status-current-format}",
    "#[pop-default]",
    "#[norange list=on default]",
    "#{?loop_last_flag,,#{tab-status-separator}}",
    "}",
    "#[nolist align=right range=right #{E:status-right-style}]",
    "#[push-default]",
    "#{T;=/#{status-right-length}:status-right}",
    "#[pop-default]",
    "#[norange default]",
);

/// The second row: the panes.
const STATUS_FORMAT2: &str = concat!(
    "#[align=left]#{R: ,#{n:#{session_name}}}P: ",
    "#[norange default]",
    "#[list=on align=#{status-justify}]",
    "#[list=left-marker]<#[list=right-marker]>#[list=on]",
    "#{P:",
    "#[range=pane|#{pane_id} ",
    "#{E:pane-status-style}",
    "]",
    "#[push-default]",
    "#P[#{pane_width}x#{pane_height}]",
    "#[pop-default]",
    "#[norange list=on default]  ",
    ",",
    "#[range=pane|#{pane_id} list=focus ",
    "#{?#{!=:#{E:pane-status-current-style},default},",
    "#{E:pane-status-current-style},",
    "#{E:pane-status-style}",
    "}",
    "]",
    "#[push-default]",
    "#P[#{pane_width}x#{pane_height}]*",
    "#[pop-default]",
    "#[norange list=on default] ",
    "}",
);

/// The third row: the sessions.
const STATUS_FORMAT3: &str = concat!(
    "#[align=left]#{R: ,#{n:#{session_name}}}S: ",
    "#[norange default]",
    "#[list=on align=#{status-justify}]",
    "#[list=left-marker]<#[list=right-marker]>#[list=on]",
    "#{S:",
    "#[range=session|#{session_id} ",
    "#{E:session-status-style}",
    "]",
    "#[push-default]",
    "#S#{session_alert}",
    "#[pop-default]",
    "#[norange list=on default]  ",
    ",",
    "#[range=session|#{session_id} list=focus ",
    "#{?#{!=:#{E:session-status-current-style},default},",
    "#{E:session-status-current-style},",
    "#{E:session-status-style}",
    "}",
    "]",
    "#[push-default]",
    "#S*#{session_alert}",
    "#[pop-default]",
    "#[norange list=on default] ",
    "}",
);

/// A Claude window's state as a colour, unless @claude-style says otherwise: blue while
/// working, amber while it needs the user (waiting or attention).
macro_rules! claude_style {
    () => {
        concat!(
            "#{?@claude-style,#{E:@claude-style},",
            "#{?#{==:#{@claude},working},#[fg=#39bae6],",
            "#{?#{||:#{==:#{@claude},waiting},#{==:#{@claude},attention}},",
            "#[fg=#ffb454],}}}"
        )
    };
}
pub const CLAUDE_STYLE: &str = claude_style!();

const STATUS_SESSIONS_FORMAT: &str = concat!(
    "#[align=centre list=on]",
    "#[list=left-marker]\u{25c0} #[list=right-marker] \u{25b6}",
    "#[list=on]",
    "#{S:",
    "#[range=session|#{session_id} fg=#8a8f98] ",
    "#{W:#{?#{||:#{==:#{@claude},attention},",
    "#{==:#{@claude},waiting}},",
    claude_style!(),
    ",}}",
    "#{?session_alerts,#[fg=#e05252 bold],}",
    "#S#[none bg=default fg=#8a8f98] ",
    "#[norange default]",
    "#{?loop_last_flag,,#[fg=#8a8f98]\u{2022}}",
    ",",
    "#[range=session|#{session_id} list=focus]",
    "#[fg=#8a8f98][#S]",
    "#[norange none]",
    "#{?loop_last_flag,,#[fg=#8a8f98]\u{2022}}",
    "}",
);

const STATUS_FORMAT_DEFAULT: &[&str] = &[STATUS_FORMAT1, STATUS_FORMAT2, STATUS_FORMAT3];

/// Another spelling of an option's name (options_other_names).
pub const OTHER_NAMES: &[(&str, &str)] = &[
    ("display-panes-color", "display-panes-colour"),
    ("display-panes-active-color", "display-panes-active-colour"),
    ("clock-mode-color", "clock-mode-colour"),
    ("cursor-color", "cursor-colour"),
    ("prompt-cursor-color", "prompt-cursor-colour"),
    ("pane-colors", "pane-colours"),
];

/// What tmux called a window is a tab, and a hook after a command is named by its noun and
/// verb (ORD-23): the old names, read only from an older build's hand-over stream (the
/// cutover's bridge), never typed.
pub const OLD_NAMES: &[(&str, &str)] = &[
    ("keep-alive-window", "keep-alive-tab"),
    ("renumber-windows", "renumber-tabs"),
    ("status-window-bar", "status-tab-bar"),
    ("status-single-window", "status-single-tab"),
    ("window-active-style", "tab-active-style"),
    ("window-size", "tab-size"),
    ("window-style", "tab-style"),
    ("window-status-activity-style", "tab-status-activity-style"),
    ("window-status-bell-style", "tab-status-bell-style"),
    ("window-status-current-format", "tab-status-current-format"),
    ("window-status-current-style", "tab-status-current-style"),
    ("window-status-format", "tab-status-format"),
    ("window-status-last-style", "tab-status-last-style"),
    ("window-status-separator", "tab-status-separator"),
    ("window-status-style", "tab-status-style"),
    ("session-window-changed", "session-tab-changed"),
    ("window-linked", "tab-linked"),
    ("window-unlinked", "tab-unlinked"),
    ("after-bind-key", "after-key-bind"),
    ("after-capture-pane", "after-pane-capture"),
    ("after-copy-mode", "after-pane-copy-mode"),
    ("after-display-message", "after-message-show"),
    ("after-display-panes", "after-pane-display"),
    ("after-kill-pane", "after-pane-kill"),
    ("after-list-buffers", "after-buffer-list"),
    ("after-list-clients", "after-client-list"),
    ("after-list-keys", "after-key-list"),
    ("after-list-panes", "after-pane-list"),
    ("after-list-sessions", "after-session-list"),
    ("after-list-windows", "after-tab-list"),
    ("after-load-buffer", "after-buffer-load"),
    ("after-lock-server", "after-ordos-lock"),
    ("after-new-session", "after-session-new"),
    ("after-new-window", "after-tab-new"),
    ("after-paste-buffer", "after-buffer-paste"),
    ("after-pipe-pane", "after-pane-pipe"),
    ("after-refresh-client", "after-client-refresh"),
    ("after-rename-session", "after-session-rename"),
    ("after-rename-window", "after-tab-rename"),
    ("after-resize-pane", "after-pane-resize"),
    ("after-resize-window", "after-tab-resize"),
    ("after-save-buffer", "after-buffer-save"),
    ("after-select-layout", "after-layout-select"),
    ("after-select-pane", "after-pane-select"),
    ("after-select-window", "after-tab-select"),
    ("after-send-keys", "after-pane-send-keys"),
    ("after-set-buffer", "after-buffer-set"),
    ("after-set-environment", "after-environment-set"),
    ("after-set-hook", "after-hook-set"),
    ("after-set-option", "after-option-set"),
    ("after-show-environment", "after-environment-show"),
    ("after-show-messages", "after-message-list"),
    ("after-show-options", "after-option-show"),
    ("after-split-window", "after-pane-split"),
    ("after-unbind-key", "after-key-unbind"),
];

/// An entry's fields left as an entry in options-table.c leaves them (zero, NULL).
const E: OptionEntry = OptionEntry {
    name: "",
    kind: OptionType::String,
    scope: Scope::NONE,
    flags: 0,
    minimum: 0,
    maximum: 0,
    choices: &[],
    default_str: None,
    default_num: 0,
    default_arr: None,
    separator: None,
    pattern: None,
    text: "",
    unit: None,
};

/// A style option: a string whose separator is a comma.
const fn style(
    name: &'static str,
    scope: Scope,
    default: &'static str,
    text: &'static str,
) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::String,
        scope,
        flags: IS_STYLE,
        default_str: Some(default),
        separator: Some(","),
        text,
        ..E
    }
}
const fn string(
    name: &'static str,
    scope: Scope,
    default: &'static str,
    text: &'static str,
) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::String,
        scope,
        default_str: Some(default),
        text,
        ..E
    }
}
const fn flag(name: &'static str, scope: Scope, default: bool, text: &'static str) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::Flag,
        scope,
        default_num: default as i64,
        text,
        ..E
    }
}
const fn choice(
    name: &'static str,
    scope: Scope,
    choices: &'static [&'static str],
    default: i64,
    text: &'static str,
) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::Choice,
        scope,
        choices,
        default_num: default,
        text,
        ..E
    }
}
const fn number(
    name: &'static str,
    scope: Scope,
    minimum: i64,
    maximum: i64,
    default: i64,
    unit: Option<&'static str>,
    text: &'static str,
) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::Number,
        scope,
        minimum,
        maximum,
        default_num: default,
        unit,
        text,
        ..E
    }
}
const fn colour(name: &'static str, scope: Scope, default: i64, text: &'static str) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::Colour,
        scope,
        default_num: default,
        text,
        ..E
    }
}
/// A hook (OPTIONS_TABLE_HOOK and its pane and tab forms): an array of commands.
const fn hook(name: &'static str, scope: Scope) -> OptionEntry {
    OptionEntry {
        name,
        kind: OptionType::Command,
        scope,
        flags: IS_ARRAY | IS_HOOK,
        default_str: Some(""),
        separator: Some(""),
        ..E
    }
}

const SERVER: Scope = Scope::SERVER;
const SESSION: Scope = Scope::SESSION;
const TAB: Scope = Scope::TAB;
const TAB_PANE: Scope = Scope::TAB_PANE;
const MS: Option<&str> = Some("milliseconds");

/// The core's own options, sorted as options-table.c lists them (an option's place is its
/// index, which the hand-over's record of the starting values uses).
pub static BUILTIN: &[OptionEntry] = &[
    // Server options.
    OptionEntry {
        name: "backspace",
        kind: OptionType::Key,
        scope: SERVER,
        default_num: 0o177,
        text: "The key to send for backspace.",
        ..E
    },
    number(
        "buffer-limit",
        SERVER,
        1,
        INT_MAX,
        50,
        None,
        "The maximum number of automatic buffers. When this is reached, the oldest buffer is deleted.",
    ),
    OptionEntry {
        name: "command-alias",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some(concat!(
            "split-pane=pane split,",
            "splitp=pane split,",
            "server-info=message list -JT,",
            "info=message list -JT,",
            "choose-window=session choose -w,",
            "choose-session=session choose -s"
        )),
        separator: Some(","),
        text: "Array of command aliases. Each entry is an alias and a command separated by '='.",
        ..E
    },
    OptionEntry {
        name: "command-alias-note",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some(""),
        separator: Some(","),
        text: "Array of descriptions for command aliases. Each entry is an alias and its description separated by '='.",
        ..E
    },
    OptionEntry {
        name: "command-alias-tags",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some(""),
        separator: Some(","),
        text: "Array of tags for command aliases. Each entry is an alias and its space-separated tags separated by '='.",
        ..E
    },
    OptionEntry {
        name: "codepoint-widths",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some(""),
        separator: Some(","),
        text: "Array of override widths for Unicode codepoints.",
        ..E
    },
    string(
        "copy-command",
        SERVER,
        "",
        "Shell command run when text is copied. If empty, no command is run.",
    ),
    colour("cursor-colour", TAB_PANE, -1, "Colour of the cursor."),
    choice("cursor-style", TAB_PANE, CURSOR_STYLE, 0, "Style of the cursor."),
    OptionEntry {
        name: "default-client-command",
        kind: OptionType::Command,
        scope: SERVER,
        default_str: Some("session new"),
        text: "Default command to run when tmux is run without a command.",
        ..E
    },
    string(
        "default-terminal",
        SERVER,
        TMUX_TERM,
        "Default for the 'TERM' environment variable.",
    ),
    string("editor", SERVER, PATH_VI, "Editor run to edit files."),
    number(
        "escape-time",
        SERVER,
        0,
        INT_MAX,
        10,
        MS,
        "Time to wait before assuming a key is Escape.",
    ),
    flag(
        "exit-empty",
        SERVER,
        true,
        "Whether the server should exit if there are no sessions.",
    ),
    flag(
        "exit-unattached",
        SERVER,
        false,
        "Whether the server should exit if there are no attached clients.",
    ),
    choice(
        "extended-keys",
        SERVER,
        EXTENDED_KEYS,
        0,
        "Whether to request extended key sequences from terminals that support it.",
    ),
    choice(
        "extended-keys-format",
        SERVER,
        EXTENDED_KEYS_FORMAT,
        1,
        "The format of emitted extended key sequences.",
    ),
    flag(
        "focus-events",
        SERVER,
        true,
        "Whether to send focus events to applications.",
    ),
    choice(
        "get-clipboard",
        SERVER,
        GET_CLIPBOARD,
        1,
        "When an application requests the clipboard, whether to ignore the request ('off'); respond with the newest buffer ('buffer'); request the clipboard from the most recently used terminal ('request'); or to request the clipboard, create a buffer, and send it to the application ('both').",
    ),
    string(
        "history-file",
        SERVER,
        "",
        "Location of the command prompt history file. Empty does not write a history file.",
    ),
    number(
        "input-buffer-size",
        SERVER,
        INPUT_BUF_DEFAULT_SIZE,
        UINT_MAX,
        INPUT_BUF_DEFAULT_SIZE,
        None,
        "Number of bytes accepted in a single input before dropping.",
    ),
    style("menu-style", TAB, "default", "Default style of menu."),
    style(
        "menu-selected-style",
        TAB,
        "bg=yellow,fg=black",
        "Default style of selected menu item.",
    ),
    style(
        "menu-border-style",
        TAB,
        "default",
        "Default style of menu borders.",
    ),
    choice(
        "menu-border-lines",
        TAB,
        POPUP_BORDER_LINES,
        0,
        "Type of characters used to draw menu border lines. Some of these are only supported on terminals with UTF-8 support.",
    ),
    number(
        "message-limit",
        SERVER,
        0,
        INT_MAX,
        1000,
        None,
        "Maximum number of server messages to keep.",
    ),
    number(
        "prefix-timeout",
        SERVER,
        0,
        INT_MAX,
        0,
        MS,
        "The timeout for the prefix key if no subsequent key is pressed. Zero means disabled.",
    ),
    number(
        "prompt-history-limit",
        SERVER,
        0,
        INT_MAX,
        100,
        None,
        "Maximum number of commands to keep in history.",
    ),
    choice(
        "set-clipboard",
        SERVER,
        SET_CLIPBOARD,
        1,
        "Whether to attempt to set the system clipboard ('on' or 'external') and whether to allow applications to create paste buffers with an escape sequence ('on' only).",
    ),
    OptionEntry {
        name: "terminal-overrides",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some("linux*:AX@"),
        separator: Some(","),
        text: "List of terminal capabilities overrides.",
        ..E
    },
    OptionEntry {
        name: "terminal-features",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some(concat!(
            "xterm*:clipboard:ccolour:cstyle:focus:title,",
            "screen*:title,",
            "rxvt*:ignorefkeys"
        )),
        separator: Some(","),
        text: "List of terminal features, used if they cannot be automatically detected.",
        ..E
    },
    OptionEntry {
        name: "user-keys",
        scope: SERVER,
        flags: IS_ARRAY,
        default_str: Some(""),
        separator: Some(","),
        text: "User key assignments. Each sequence in the list is translated into a key: 'User0', 'User1' and so on.",
        ..E
    },
    flag(
        "variation-selector-always-wide",
        SERVER,
        true,
        "If the Unicode VS16 codepoint should always be treated as a wide character.",
    ),
    // Session options.
    choice(
        "activity-action",
        SESSION,
        BELL_ACTION,
        3,
        "Action to take on an activity alert.",
    ),
    number(
        "assume-paste-time",
        SESSION,
        0,
        INT_MAX,
        1,
        MS,
        "Maximum time between input to assume it is pasting rather than typing.",
    ),
    number(
        "base-index",
        SESSION,
        0,
        INT_MAX,
        0,
        None,
        "Default index of the first window in each session.",
    ),
    choice(
        "bell-action",
        SESSION,
        BELL_ACTION,
        1,
        "Action to take on a bell alert.",
    ),
    string(
        "default-command",
        SESSION,
        "",
        "Default command to run in new panes, in the world's shell. If empty, the world's shell is started.",
    ),
    OptionEntry {
        name: "default-size",
        scope: SESSION,
        pattern: Some("[0-9]*x[0-9]*"),
        default_str: Some("80x24"),
        text: "Initial size of new sessions.",
        ..E
    },
    choice(
        "destroy-unattached",
        SESSION,
        DESTROY_UNATTACHED,
        0,
        "Whether to destroy sessions when they have no attached clients, or keep the last session whether in the group.",
    ),
    choice(
        "detach-on-destroy",
        SESSION,
        DETACH_ON_DESTROY,
        1,
        "Whether to detach when a session is destroyed, or switch the client to another session if any exist.",
    ),
    colour(
        "display-panes-active-colour",
        SESSION,
        1,
        "Colour of the active pane for 'pane display'.",
    ),
    colour(
        "display-panes-colour",
        SESSION,
        4,
        "Colour of not active panes for 'pane display'.",
    ),
    number(
        "display-panes-time",
        SESSION,
        1,
        INT_MAX,
        1000,
        MS,
        "Time for which 'pane display' should show pane numbers.",
    ),
    number(
        "display-time",
        SESSION,
        0,
        INT_MAX,
        750,
        MS,
        "Time for which status line messages should appear.",
    ),
    flag(
        "focus-follows-mouse",
        SESSION,
        false,
        "Whether moving the mouse into a pane selects it.",
    ),
    number(
        "history-limit",
        SESSION,
        0,
        INT_MAX,
        2000,
        Some("lines"),
        "Maximum number of lines to keep in the history for each pane. If changed, the new value applies only to new panes.",
    ),
    number(
        "initial-repeat-time",
        SESSION,
        0,
        2_000_000,
        0,
        MS,
        "Time to wait for a key binding to repeat the first time the key is pressed, if it is bound with the '-r' flag. Subsequent presses use the 'repeat-time' option.",
    ),
    string(
        "key-table",
        SESSION,
        "root",
        "Default key table. Key presses are first looked up in this table.",
    ),
    string(
        "keep-alive-tab",
        SESSION,
        "",
        "Name of a window with the default command to open when the session's last window closes, so the session stays; empty to let the session end.",
    ),
    number(
        "lock-after-time",
        SESSION,
        0,
        INT_MAX,
        0,
        Some("seconds"),
        "Time after which a client is locked if not used.",
    ),
    string(
        "lock-command",
        SESSION,
        TMUX_LOCK_CMD,
        "Shell command to run to lock a client.",
    ),
    style(
        "message-command-style",
        SESSION,
        "bg=black,fg=yellow",
        "Style of the command prompt when in command mode, if 'mode-keys' is set to 'vi'.",
    ),
    choice(
        "message-line",
        SESSION,
        MESSAGE_LINE,
        0,
        "Position (line) of messages and the command prompt.",
    ),
    style(
        "message-style",
        SESSION,
        "bg=yellow,fg=black",
        "Style of messages and the command prompt.",
    ),
    flag(
        "mouse",
        SESSION,
        false,
        "Whether the mouse is recognised and mouse key bindings are executed. Applications inside panes can use the mouse even when 'off'.",
    ),
    OptionEntry {
        name: "prefix",
        kind: OptionType::Key,
        scope: SESSION,
        default_num: b'b' as i64 | KEYC_CTRL,
        text: "The prefix key.",
        ..E
    },
    OptionEntry {
        name: "prefix2",
        kind: OptionType::Key,
        scope: SESSION,
        default_num: KEYC_NONE,
        text: "A second prefix key.",
        ..E
    },
    flag(
        "renumber-tabs",
        SESSION,
        false,
        "Whether windows are automatically renumbered rather than leaving gaps.",
    ),
    number(
        "repeat-time",
        SESSION,
        0,
        2_000_000,
        500,
        MS,
        "Time to wait for a key binding to repeat, if it is bound with the '-r' flag.",
    ),
    flag(
        "set-titles",
        SESSION,
        false,
        "Whether to set the terminal title, if supported.",
    ),
    string(
        "set-titles-string",
        SESSION,
        "#S:#I:#W - \"#T\" #{session_alerts}",
        "Format of the terminal title to set.",
    ),
    choice(
        "silence-action",
        SESSION,
        BELL_ACTION,
        3,
        "Action to take on a silence alert.",
    ),
    choice(
        "status",
        SESSION,
        STATUS,
        1,
        "Number of lines in the status line.",
    ),
    colour(
        "status-bg",
        SESSION,
        8,
        "Background colour of the status line. This option is deprecated, use 'status-style' instead.",
    ),
    colour(
        "status-fg",
        SESSION,
        8,
        "Foreground colour of the status line. This option is deprecated, use 'status-style' instead.",
    ),
    OptionEntry {
        name: "status-format",
        scope: SESSION,
        flags: IS_ARRAY,
        default_arr: Some(STATUS_FORMAT_DEFAULT),
        text: "Formats for the status lines. Each array member is the format for one status line. The default status line is made up of several components which may be configured individually with other options such as 'status-left'.",
        ..E
    },
    flag(
        "status-session-bar",
        SESSION,
        true,
        "Show the session bar when 'status' is on and there is more than one session.",
    ),
    string(
        "status-sessions-format",
        SESSION,
        STATUS_SESSIONS_FORMAT,
        "Format of the sessions row, drawn above the first status line when 'status' is on and the server has more than one session.",
    ),
    number(
        "status-interval",
        SESSION,
        0,
        INT_MAX,
        15,
        Some("seconds"),
        "Number of seconds between status line updates.",
    ),
    choice(
        "status-justify",
        SESSION,
        STATUS_JUSTIFY,
        3,
        "Position of the window list in the status line.",
    ),
    choice(
        "status-keys",
        SESSION,
        STATUS_KEYS,
        0,
        "Key set to use at the command prompt.",
    ),
    string(
        "status-left",
        SESSION,
        "",
        "Contents of the left side of the status line.",
    ),
    number(
        "status-left-length",
        SESSION,
        0,
        SHRT_MAX,
        10,
        None,
        "Maximum width of the left side of the status line.",
    ),
    style(
        "status-left-style",
        SESSION,
        "default",
        "Style of the left side of the status line.",
    ),
    choice(
        "status-position",
        SESSION,
        STATUS_POSITION,
        0,
        "Position of the status line.",
    ),
    string(
        "status-right",
        SESSION,
        "",
        "Contents of the right side of the status line.",
    ),
    number(
        "status-right-length",
        SESSION,
        0,
        SHRT_MAX,
        40,
        None,
        "Maximum width of the right side of the status line.",
    ),
    style(
        "status-right-style",
        SESSION,
        "default",
        "Style of the right side of the status line.",
    ),
    style(
        "status-style",
        SESSION,
        "bg=default,fg=#8a8f98",
        "Style of the status line.",
    ),
    flag(
        "status-tab-bar",
        SESSION,
        true,
        "Show the window bar when 'status' is on.",
    ),
    flag(
        "status-single-tab",
        SESSION,
        false,
        "Show only the current window in the window bar, even when every window would fit.",
    ),
    style(
        "pane-status-current-style",
        TAB,
        "default",
        "Style of the current pane in the status line.",
    ),
    style(
        "pane-status-style",
        TAB,
        "default",
        "Style of panes in the status line, except the current pane.",
    ),
    colour(
        "prompt-cursor-colour",
        SESSION,
        -1,
        "Colour of the cursor when in the command prompt.",
    ),
    choice(
        "prompt-cursor-style",
        SESSION,
        CURSOR_STYLE,
        0,
        "Style of the cursor when in the command prompt.",
    ),
    choice(
        "prompt-command-cursor-style",
        SESSION,
        CURSOR_STYLE,
        0,
        "Style of the cursor in the command prompt when in command mode, if 'status-keys' is set to 'vi'.",
    ),
    style(
        "session-status-current-style",
        TAB,
        "default",
        "Style of the current session in the status line.",
    ),
    style(
        "session-status-style",
        TAB,
        "default",
        "Style of sessions in the status line, except the current session.",
    ),
    OptionEntry {
        name: "update-environment",
        scope: SESSION,
        flags: IS_ARRAY,
        default_str: Some(concat!(
            "DISPLAY KRB5CCNAME MSYSTEM SSH_ASKPASS SSH_AUTH_SOCK ",
            "SSH_AGENT_PID SSH_CONNECTION WINDOWID XAUTHORITY"
        )),
        text: "List of environment variables to update in the session environment when a client is attached.",
        ..E
    },
    choice(
        "visual-activity",
        SESSION,
        VISUAL_BELL,
        0,
        "How activity alerts should be shown: a message ('on'), a message and a bell ('both') or nothing ('off').",
    ),
    choice(
        "visual-bell",
        SESSION,
        VISUAL_BELL,
        0,
        "How bell alerts should be shown: a message ('on'), a message and a bell ('both') or nothing ('off').",
    ),
    choice(
        "visual-silence",
        SESSION,
        VISUAL_BELL,
        0,
        "How silence alerts should be shown: a message ('on'), a message and a bell ('both') or nothing ('off').",
    ),
    // The set of non-alphanumeric printable ASCII characters minus the underscore.
    string(
        "word-separators",
        SESSION,
        "!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~",
        "Characters considered to separate words.",
    ),
    // Window options.
    flag(
        "aggressive-resize",
        TAB,
        false,
        "When 'tab-size' is 'smallest', whether the maximum size of a window is the smallest attached session where it is the current window ('on') or the smallest session it is linked to ('off').",
    ),
    choice(
        "allow-passthrough",
        TAB_PANE,
        ALLOW_PASSTHROUGH,
        0,
        "Whether applications are allowed to use the escape sequence to bypass tmux. Can be 'off' (disallowed), 'on' (allowed if the pane is visible), or 'all' (allowed even if the pane is invisible).",
    ),
    flag(
        "allow-rename",
        TAB_PANE,
        false,
        "Whether applications are allowed to use the escape sequence to rename windows.",
    ),
    flag(
        "allow-set-title",
        TAB_PANE,
        true,
        "Whether applications are allowed to use the escape sequence to set the pane title.",
    ),
    flag(
        "alternate-screen",
        TAB_PANE,
        true,
        "Whether applications are allowed to use the alternate screen.",
    ),
    flag(
        "automatic-rename",
        TAB,
        true,
        "Whether windows are automatically renamed.",
    ),
    string(
        "automatic-rename-format",
        TAB,
        "#{?pane_in_mode,[tmux],#{pane_current_command}}#{?pane_dead,[dead],}",
        "Format used to automatically rename windows.",
    ),
    colour(
        "clock-mode-colour",
        TAB,
        4,
        "Colour of the clock in clock mode.",
    ),
    choice(
        "clock-mode-style",
        TAB,
        CLOCK_MODE_STYLE,
        1,
        "Time format of the clock in clock mode.",
    ),
    style(
        "copy-mode-match-style",
        TAB,
        "bg=cyan,fg=black",
        "Style of search matches in copy mode.",
    ),
    style(
        "copy-mode-current-match-style",
        TAB,
        "bg=magenta,fg=black",
        "Style of the current search match in copy mode.",
    ),
    style(
        "copy-mode-mark-style",
        TAB,
        "bg=red,fg=black",
        "Style of the marked line in copy mode.",
    ),
    string(
        "copy-mode-position-format",
        TAB_PANE,
        concat!(
            "#[align=right]",
            "#{t/p:top_line_time}#{?#{e|>:#{top_line_time},0}, ,}",
            "[#{scroll_position}/#{history_size}]",
            "#{?search_timed_out, (timed out),",
            "#{?search_count, (#{search_count}",
            "#{?search_count_partial,+,} results),}}"
        ),
        "Format of the position indicator in copy mode.",
    ),
    style(
        "copy-mode-position-style",
        TAB,
        "#{E:mode-style}",
        "Style of position indicator in copy mode.",
    ),
    style(
        "copy-mode-selection-style",
        TAB,
        "#{E:mode-style}",
        "Style of selection in copy mode.",
    ),
    string(
        "fill-character",
        TAB,
        "",
        "Character used to fill unused parts of window.",
    ),
    string(
        "main-pane-height",
        TAB,
        "24",
        "Height of the main pane in the 'main-horizontal' layout. This may be a percentage, for example '10%'.",
    ),
    string(
        "main-pane-width",
        TAB,
        "80",
        "Width of the main pane in the 'main-vertical' layout. This may be a percentage, for example '10%'.",
    ),
    choice(
        "mode-keys",
        TAB,
        MODE_KEYS,
        0,
        "Key set used in copy mode.",
    ),
    style(
        "mode-style",
        TAB,
        "noattr,bg=yellow,fg=black",
        "Style of indicators and highlighting in modes.",
    ),
    flag(
        "monitor-activity",
        TAB,
        false,
        "Whether an alert is triggered by activity.",
    ),
    flag(
        "monitor-bell",
        TAB,
        true,
        "Whether an alert is triggered by a bell.",
    ),
    number(
        "monitor-silence",
        TAB,
        0,
        INT_MAX,
        0,
        None,
        "Time after which an alert is triggered by silence. Zero means no alert.",
    ),
    string(
        "other-pane-height",
        TAB,
        "0",
        "Height of the other panes in the 'main-horizontal' layout. This may be a percentage, for example '10%'.",
    ),
    string(
        "other-pane-width",
        TAB,
        "0",
        "Height of the other panes in the 'main-vertical' layout. This may be a percentage, for example '10%'.",
    ),
    style(
        "pane-active-border-style",
        TAB,
        "#{?pane_in_mode,fg=yellow,#{?synchronize-panes,fg=red,fg=green}}",
        "Style of the active pane border.",
    ),
    number(
        "pane-base-index",
        TAB,
        0,
        USHRT_MAX,
        0,
        None,
        "Index of the first pane in each window.",
    ),
    OptionEntry {
        name: "pane-hidden-text",
        scope: TAB_PANE,
        flags: IS_ARRAY,
        default_str: Some(""),
        separator: Some(""),
        text: "Text drawn as blanks where a pane's row starts with it, after any spaces. The first that matches is hidden.",
        ..E
    },
    string(
        "pane-border-format",
        TAB_PANE,
        "#{?pane_active,#[reverse],}#{pane_index}#[default] \"#{pane_title}\"",
        "Format of text in the pane status lines.",
    ),
    choice(
        "pane-border-indicators",
        TAB,
        PANE_BORDER_INDICATORS,
        1,
        "Whether to indicate the active pane by colouring border or displaying arrow markers.",
    ),
    choice(
        "pane-border-lines",
        TAB,
        PANE_BORDER_LINES,
        0,
        "Type of characters used to draw pane border lines. Some of these are only supported on terminals with UTF-8 support.",
    ),
    choice(
        "pane-border-status",
        TAB,
        PANE_STATUS,
        0,
        "Position of the pane status lines.",
    ),
    style(
        "pane-border-style",
        TAB,
        "default",
        "Style of the pane status lines.",
    ),
    OptionEntry {
        name: "pane-colours",
        kind: OptionType::Colour,
        scope: TAB_PANE,
        default_str: Some(""),
        flags: IS_ARRAY,
        text: "The default colour palette for colours zero to 255.",
        ..E
    },
    choice(
        "pane-scrollbars",
        TAB,
        PANE_SCROLLBARS,
        0,
        "Pane scrollbar state.",
    ),
    style(
        "pane-scrollbars-style",
        TAB_PANE,
        "bg=black,fg=white,width=1,pad=0",
        "Style of the pane scrollbar.",
    ),
    choice(
        "pane-scrollbars-position",
        TAB,
        PANE_SCROLLBARS_POSITION,
        0,
        "Pane scrollbar position.",
    ),
    style("popup-style", TAB, "default", "Default style of popups."),
    style(
        "popup-border-style",
        TAB,
        "default",
        "Default style of popup borders.",
    ),
    choice(
        "popup-border-lines",
        TAB,
        POPUP_BORDER_LINES,
        0,
        "Type of characters used to draw popup border lines. Some of these are only supported on terminals with UTF-8 support.",
    ),
    choice(
        "remain-on-exit",
        TAB_PANE,
        REMAIN_ON_EXIT,
        0,
        "Whether panes should remain ('on') or be automatically killed ('off' or 'failed') when the program inside exits; 'relaunch' keeps it and Enter starts its program again, and a program that exits with code 75 (EX_TEMPFAIL) is started again at once, unless it drew nothing.",
    ),
    string(
        "remain-on-exit-format",
        TAB_PANE,
        concat!(
            "#{?#{==:#{remain-on-exit},relaunch},",
            "#{tab_name} stopped (",
            "#{?#{!=:#{pane_dead_status},},",
            "exit #{pane_dead_status},",
            "signal #{pane_dead_signal}}). ",
            "Press Enter to relaunch.,",
            "Pane is dead (",
            "#{?#{!=:#{pane_dead_status},},",
            "status #{pane_dead_status},}",
            "#{?#{!=:#{pane_dead_signal},},",
            "signal #{pane_dead_signal},}#, ",
            "#{t:pane_dead_time})}"
        ),
        "Message shown after the program in a pane has exited, if remain-on-exit is enabled.",
    ),
    flag(
        "scroll-on-clear",
        TAB_PANE,
        true,
        "Whether the contents of the screen should be scrolled intohistory when clearing the whole screen.",
    ),
    flag(
        "synchronize-panes",
        TAB_PANE,
        false,
        "Whether typing should be sent to all panes simultaneously.",
    ),
    number(
        "tiled-layout-max-columns",
        TAB,
        0,
        USHRT_MAX,
        0,
        None,
        "Maximum number of columns in the 'tiled' layout. A value of 0 means no limit.",
    ),
    style(
        "tab-active-style",
        TAB_PANE,
        "default",
        "Default style of the active pane.",
    ),
    choice(
        "tab-size",
        TAB,
        WINDOW_SIZE,
        3,
        "How window size is calculated. 'latest' uses the size of the most recently used client, 'largest' the largest client, 'smallest' the smallest client and 'manual' a size set by the 'tab resize' command.",
    ),
    style(
        "tab-style",
        TAB_PANE,
        "default",
        "Default style of panes that are not the active pane.",
    ),
    style(
        "tab-status-activity-style",
        TAB,
        "bg=#bfbdb6,fg=default",
        "Style of windows in the status line with an activity alert.",
    ),
    style(
        "tab-status-bell-style",
        TAB,
        "default",
        "Style of windows in the status line with a bell alert.",
    ),
    string(
        "tab-status-current-format",
        TAB,
        concat!(
            claude_style!(),
            "[#W]#[none]",
            "#{?tab_zoomed_flag,#[fg=#39bae6] \u{f065},}"
        ),
        "Format of the current window in the status line.",
    ),
    style(
        "tab-status-current-style",
        TAB,
        "default",
        "Style of the current window in the status line.",
    ),
    string(
        "tab-status-format",
        TAB,
        concat!(
            claude_style!(),
            " ",
            "#{?tab_bell_flag,#[fg=#e05252 bold],}",
            "#W#[none bg=default] "
        ),
        "Format of windows in the status line, except the current window.",
    ),
    style(
        "tab-status-last-style",
        TAB,
        "default",
        "Style of the last window in the status line.",
    ),
    string(
        "tab-status-separator",
        TAB,
        "\u{2022}",
        "Separator between windows in the status line.",
    ),
    style(
        "tab-status-style",
        TAB,
        "bg=default,fg=#8a8f98",
        "Style of windows in the status line, except the current and last windows.",
    ),
    flag(
        "wrap-search",
        TAB,
        true,
        "Whether searching in copy mode should wrap at the top or bottom.",
    ),
    // No longer used.
    flag(
        "xterm-keys",
        TAB,
        true,
        "Whether xterm-style function key sequences should be sent. This option is no longer used.",
    ),
    // Hook options.
    hook("after-key-bind", SESSION),
    hook("after-pane-capture", SESSION),
    hook("after-pane-copy-mode", SESSION),
    hook("after-message-show", SESSION),
    hook("after-pane-display", SESSION),
    hook("after-pane-kill", SESSION),
    hook("after-buffer-list", SESSION),
    hook("after-client-list", SESSION),
    hook("after-key-list", SESSION),
    hook("after-pane-list", SESSION),
    hook("after-session-list", SESSION),
    hook("after-tab-list", SESSION),
    hook("after-buffer-load", SESSION),
    hook("after-ordos-lock", SESSION),
    hook("after-session-new", SESSION),
    hook("after-tab-new", SESSION),
    hook("after-buffer-paste", SESSION),
    hook("after-pane-pipe", SESSION),
    hook("after-queue", SESSION),
    hook("after-client-refresh", SESSION),
    hook("after-session-rename", SESSION),
    hook("after-tab-rename", SESSION),
    hook("after-pane-resize", SESSION),
    hook("after-tab-resize", SESSION),
    hook("after-buffer-save", SESSION),
    hook("after-layout-select", SESSION),
    hook("after-pane-select", SESSION),
    hook("after-tab-select", SESSION),
    hook("after-pane-send-keys", SESSION),
    hook("after-buffer-set", SESSION),
    hook("after-environment-set", SESSION),
    hook("after-hook-set", SESSION),
    hook("after-option-set", SESSION),
    hook("after-environment-show", SESSION),
    hook("after-message-list", SESSION),
    hook("after-option-show", SESSION),
    hook("after-pane-split", SESSION),
    hook("after-key-unbind", SESSION),
    hook("alert-activity", SESSION),
    hook("alert-bell", SESSION),
    hook("alert-silence", SESSION),
    hook("client-active", SESSION),
    hook("client-attached", SESSION),
    hook("client-detached", SESSION),
    hook("client-focus-in", SESSION),
    hook("client-focus-out", SESSION),
    hook("client-resized", SESSION),
    hook("client-session-changed", SESSION),
    hook("client-light-theme", SESSION),
    hook("client-dark-theme", SESSION),
    hook("command-error", SESSION),
    hook("pane-died", TAB_PANE),
    hook("pane-exited", TAB_PANE),
    hook("pane-focus-in", TAB_PANE),
    hook("pane-focus-out", TAB_PANE),
    hook("pane-mode-changed", TAB_PANE),
    hook("pane-set-clipboard", TAB_PANE),
    hook("pane-title-changed", TAB_PANE),
    hook("session-closed", SESSION),
    hook("session-created", SESSION),
    hook("session-renamed", SESSION),
    hook("session-tab-changed", SESSION),
    hook("window-layout-changed", TAB),
    hook("tab-linked", SESSION),
    hook("window-pane-changed", TAB),
    hook("window-renamed", TAB),
    hook("window-resized", TAB),
    hook("tab-unlinked", SESSION),
];
