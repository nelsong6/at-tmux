//! What every world starts with (E1): at-defaults.c's options as defaults over the table's,
//! and the built-in key bindings, each a typed request or a compiled handler, never command
//! text. Ported from ordos's entry/defaults/at-defaults.c and sessions' key-bindings.c (its
//! root and emacs copy-mode tables; the prefix and vi tables are unreachable in the world and
//! not carried, handlers.rs says why).
//!
//! Gone with the scripting: the command-alias entries (their commands are handlers.rs' listed
//! handlers), the options that held command text (@at-menu, @at-menu-tab, @work-on-app,
//! @move-window, @bring-to-session, @fzt-automate), the session-created and session-renamed
//! hooks (a listener, `keep_alive_primary`), and the at server's `shell if` blocks (`startup`).

use at_language as l;
use l::request::Request as R;
use ordos_sessions::keys::bindings::{Action, DefaultBinding};
use ordos_sessions::registry::Registry;

#[cfg(windows)]
macro_rules! shell {
    () => {
        "pwsh"
    };
}
#[cfg(not(windows))]
macro_rules! shell {
    () => {
        "zsh"
    };
}
#[cfg(windows)]
macro_rules! repos {
    () => {
        "D:/repos"
    };
}
#[cfg(not(windows))]
macro_rules! repos {
    () => {
        "/d/repos"
    };
}
#[cfg(windows)]
macro_rules! followup_guide {
    () => {
        "$LOCALAPPDATA/shell-config-profile-home/claude/topics/spawned-session.md"
    };
}
#[cfg(not(windows))]
macro_rules! followup_guide {
    () => {
        "$HOME/.local/share/shell-config-profile-home/claude/topics/spawned-session.md"
    };
}

/// at-defaults' at_options: the world's defaults over the option table's, so `option set -u`
/// returns to them. Windows numbered from 1, the mouse, a long history, no prefix (Ctrl+B is
/// the at menu), no status timer (TMUX-112); at-terminal's features (ATC-154); OSC 52 passed
/// on (TMUX-256); a window named by its program's title (HOMECFG-129, TMUX-232); Claude Code's
/// bypass label hidden (TMUX-183).
pub const OPTIONS: &[(&str, &str)] = &[
    ("base-index", "1"),
    ("renumber-tabs", "on"),
    ("default-terminal", "ordos-256color"),
    ("mouse", "on"),
    ("history-limit", "50000"),
    ("pane-border-lines", "simple"),
    ("pane-active-border-style", "default"),
    ("detach-on-destroy", "off"),
    ("status-interval", "0"),
    ("extended-keys", "on"),
    ("terminal-features[90]", "xterm-256color:extkeys"),
    ("terminal-overrides[90]", "xterm-256color:Eneks=\\E[>1u:Dseks=\\E[<u"),
    ("terminal-features[91]", "xterm-256color:sync"),
    ("terminal-features[92]", "xterm-256color:hyperlinks"),
    ("prefix", "None"),
    ("set-clipboard", "on"),
    (
        "automatic-rename-format",
        concat!(
            "#{?#{@codex-title},#{@codex-title},#{?#{||:#{==:#{pane_current_command},",
            shell!(),
            "},#{||:#{==:#{pane_title},#{b:pane_current_path}},#{==:#{pane_title},#{host_short}}}},#{pane_current_command},#{pane_title}}}"
        ),
    ),
    (
        "pane-hidden-text[0]",
        "\u{23f5}\u{23f5} bypass permissions on (shift+tab to cycle) \u{b7} ",
    ),
    ("pane-hidden-text[1]", "\u{23f5}\u{23f5} bypass permissions on (shift+tab to cycle)"),
    ("pane-hidden-text[2]", "\u{23f5}\u{23f5} bypass permissions on"),
    // User options other programs read: the app Claude windows run (fzt-automate, ATC-7),
    // and a follow-up's folder and guide (strip spawn, AGT-3, SES-227).
    ("@claude-app", "at-claude"),
    // fzt-automate's role, which a person's picker names (`picker open '#{@fzt-automate}'`,
    // fzt-tab.ps1, termconsole's palette).
    ("@fzt-automate", "fzt-automate"),
    ("@followup-repos", repos!()),
    ("@followup-guide", followup_guide!()),
];


fn spec(s: &str) -> Option<l::Target> {
    Some(l::Target {
        target: Some(l::target::Target::Spec(s.to_string())),
    })
}

fn bind(table: &'static str, key: &'static str, action: Action) -> DefaultBinding {
    DefaultBinding {
        table,
        key,
        note: None,
        repeat: false,
        action,
    }
}

fn noted(table: &'static str, key: &'static str, note: &'static str, action: Action) -> DefaultBinding {
    DefaultBinding {
        table,
        key,
        note: Some(note),
        repeat: false,
        action,
    }
}

fn h(name: &'static str) -> Action {
    Action::Handler(name)
}

fn r(req: R) -> Action {
    Action::Request(req)
}

fn tab_select(f: impl FnOnce(&mut l::TabSelect)) -> Action {
    let mut s = l::TabSelect::default();
    f(&mut s);
    r(R::TabSelect(s))
}

fn client_switch(f: impl FnOnce(&mut l::ClientSwitch)) -> Action {
    let mut s = l::ClientSwitch::default();
    f(&mut s);
    r(R::ClientSwitch(Box::new(s)))
}

/// Every mouse key whose default the `mouse` handler gives (root table).
const MOUSE_KEYS: &[&str] = &[
    "MouseDown1Pane",
    "C-MouseDown1Pane",
    "MouseDrag1Pane",
    "WheelUpPane",
    "WheelDownPane",
    "MouseDown2Pane",
    "DoubleClick1Pane",
    "TripleClick1Pane",
    "MouseDown3Pane",
    "M-MouseDown3Pane",
    "MouseDown1ScrollbarUp",
    "MouseDown1ScrollbarDown",
    "MouseDrag1ScrollbarSlider",
    "MouseDown3Status",
    "M-MouseDown3Status",
];

/// The copy-mode table's mouse keys, the `copy-mode-mouse` handler's.
const COPY_MODE_MOUSE_KEYS: &[&str] = &[
    "MouseDrag1Pane",
    "WheelUpPane",
    "WheelDownPane",
    "DoubleClick1Pane",
    "TripleClick1Pane",
];

/// The built-in bindings every world has.
pub fn bindings() -> Vec<DefaultBinding> {
    let mut b = Vec::new();

    // The mouse.
    for key in MOUSE_KEYS {
        b.push(bind("root", key, h("mouse")));
    }
    b.push(bind(
        "root",
        "MouseDrag1Border",
        r(R::PaneResize(l::PaneResize {
            mouse: true,
            ..Default::default()
        })),
    ));
    b.push(bind("root", "MouseDown1Status", client_switch(|s| s.target = spec("="))));
    b.push(bind(
        "root",
        "C-MouseDown1Status",
        r(R::TabSwap(l::TabSwap {
            target: spec("@"),
            ..Default::default()
        })),
    ));
    b.push(bind("root", "WheelDownStatus", tab_select(|s| s.next = true)));
    b.push(bind("root", "WheelUpStatus", tab_select(|s| s.previous = true)));

    // Windows-style keys: Ctrl+Tab, Ctrl+1..9, Ctrl+W, Ctrl+Shift+PgUp/PgDn, Ctrl+N, Ctrl+`
    // between sessions, Ctrl+Shift+T reopening the last window.
    b.push(bind("root", "C-Tab", tab_select(|s| s.next = true)));
    b.push(bind("root", "C-BTab", tab_select(|s| s.previous = true)));
    for (key, n) in [
        ("C-1", "1"),
        ("C-2", "2"),
        ("C-3", "3"),
        ("C-4", "4"),
        ("C-5", "5"),
        ("C-6", "6"),
        ("C-7", "7"),
        ("C-8", "8"),
    ] {
        b.push(bind("root", key, tab_select(|s| s.target = spec(n))));
    }
    b.push(bind("root", "C-9", tab_select(|s| s.last = true)));
    b.push(noted(
        "root",
        "C-w",
        "Close the active pane, or the window when it has only one",
        h("close-asking"),
    ));
    for (key, to) in [("C-S-PPage", "-1"), ("C-S-NPage", "+1")] {
        b.push(bind(
            "root",
            key,
            Action::Sequence(vec![
                r(R::TabSwap(l::TabSwap {
                    target: spec(to),
                    ..Default::default()
                })),
                tab_select(|s| s.target = spec(to)),
            ]),
        ));
    }
    b.push(bind("root", "C-n", h("new-session-prompt")));
    b.push(bind(
        "root",
        "C-`",
        client_switch(|s| {
            s.next = true;
            s.order = Some("index".into());
        }),
    ));
    for key in ["C-~", "C-S-`"] {
        b.push(bind(
            "root",
            key,
            client_switch(|s| {
                s.previous = true;
                s.order = Some("index".into());
            }),
        ));
    }
    b.push(noted(
        "root",
        "C-S-t",
        "Reopen the window closed last",
        r(R::TabReopen(l::TabReopen::default())),
    ));
    b.push(noted("root", "C-S-o", "Give the side panel the keyboard", h("panel-keyboard")));

    // The at menu (SHELL-247): Ctrl+B at its tmux folder, Alt+Tab and Alt+Shift+Tab at its
    // open windows (TMUX-209).
    b.push(bind("root", "C-b", h("at-menu")));
    b.push(bind("root", "M-Tab", h("at-menu-windows")));
    b.push(bind("root", "M-BTab", h("at-menu-windows")));

    // Ctrl+T chords (TMUX-278, SES-317).
    b.push(bind("root", "C-t", h("ctrl-t")));
    b.push(bind("ctrl-t", "C-a", h("new-tab-menu")));
    b.push(bind("ctrl-t", "C-c", h("new-claude")));
    b.push(bind("ctrl-t", "C-o", h("new-codex")));
    b.push(bind("ctrl-t", "C-r", h("claude-for-this-app")));
    b.push(bind("ctrl-t", "C-e", h("codex-for-this-app")));

    // Copy mode (emacs keys).
    for (key, command) in COPY_MODE {
        b.push(bind(
            "copy-mode",
            key,
            r(R::PaneSendKeys(l::PaneSendKeys {
                copy_mode_command: true,
                keys: vec![command.to_string()],
                ..Default::default()
            })),
        ));
    }
    for key in COPY_MODE_MOUSE_KEYS {
        b.push(bind("copy-mode", key, h("copy-mode-mouse")));
    }
    b.push(bind(
        "copy-mode",
        "MouseDown1Pane",
        r(R::PaneSelect(l::PaneSelect::default())),
    ));
    for key in ["C-r", "C-s", "F", "T", "f", "g", "t"] {
        b.push(bind("copy-mode", key, h("copy-mode-prompt")));
    }
    for key in ["M-1", "M-2", "M-3", "M-4", "M-5", "M-6", "M-7", "M-8", "M-9"] {
        b.push(bind("copy-mode", key, h("copy-mode-repeat")));
    }
    b
}

/// The person's own world only (at-defaults' AT_SERVER block): the session set's folder, Win
/// (summon), Ctrl+Win and the desktop's Alt+Tab, each through window raise. A test world has
/// none.
pub fn at_world_bindings() -> Vec<DefaultBinding> {
    let raise = |key: &str| {
        r(R::WindowRaise(l::WindowRaise {
            key: key.to_string(),
            ..Default::default()
        }))
    };
    vec![
        bind("global", "Win", h("win-summon")),
        bind("global-no-client", "Win", raise("")),
        bind("global", "C-Win", raise("")),
        bind("global-no-client", "C-Win", raise("")),
        bind("global", "M-Tab", Action::Sequence(vec![raise(""), h("at-menu-windows")])),
        bind("global", "M-BTab", Action::Sequence(vec![raise(""), h("at-menu-windows")])),
        bind("global-no-client", "M-Tab", raise("M-Tab")),
        bind("global-no-client", "M-BTab", raise("M-BTab")),
    ]
}

/// Adds the world's options and bindings to the registry before the server starts; `at_world`
/// adds the person's own world's.
pub fn register(registry: &mut Registry, at_world: bool) {
    registry.option_defaults.extend(OPTIONS.iter().copied());
    registry.default_bindings.extend(bindings());
    if at_world {
        let home = std::env::var(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).unwrap_or_default();
        let dir: &'static str = Box::leak(format!("{home}/.tmux-session-set").into_boxed_str());
        registry.option_defaults.push(("@session-set-dir", dir));
        registry.default_bindings.extend(at_world_bindings());
    }
}

/// key-bindings.c's emacs copy-mode table: each key and the copy-mode command it sends
/// (`pane send-keys -X`). Generated once from the C; the prompts and the mouse are handlers.
pub const COPY_MODE: &[(&str, &str)] = &[
    ("C-Space", "begin-selection"),
    ("C-a", "start-of-line"),
    ("C-c", "cancel"),
    ("C-e", "end-of-line"),
    ("C-f", "cursor-right"),
    ("C-b", "cursor-left"),
    ("C-g", "clear-selection"),
    ("C-k", "copy-pipe-end-of-line-and-cancel"),
    ("C-l", "cursor-centre-vertical"),
    ("M-l", "cursor-centre-horizontal"),
    ("C-n", "cursor-down"),
    ("C-p", "cursor-up"),
    ("C-v", "page-down"),
    ("C-w", "copy-pipe-and-cancel"),
    ("Escape", "cancel"),
    ("Space", "page-down"),
    (",", "jump-reverse"),
    (";", "jump-again"),
    ("N", "search-reverse"),
    ("P", "toggle-position"),
    ("R", "rectangle-toggle"),
    ("X", "set-mark"),
    ("n", "search-again"),
    ("q", "cancel"),
    ("r", "refresh-from-pane"),
    ("Home", "start-of-line"),
    ("End", "end-of-line"),
    ("MouseDragEnd1Pane", "copy-pipe-and-cancel"),
    ("NPage", "page-down"),
    ("PPage", "page-up"),
    ("Up", "cursor-up"),
    ("Down", "cursor-down"),
    ("Left", "cursor-left"),
    ("Right", "cursor-right"),
    ("M-<", "history-top"),
    ("M->", "history-bottom"),
    ("M-R", "top-line"),
    ("M-b", "previous-word"),
    ("C-M-b", "previous-matching-bracket"),
    ("M-f", "next-word-end"),
    ("C-M-f", "next-matching-bracket"),
    ("M-m", "back-to-indentation"),
    ("M-r", "middle-line"),
    ("M-v", "page-up"),
    ("M-w", "copy-pipe-and-cancel"),
    ("M-x", "jump-to-mark"),
    ("M-{", "previous-paragraph"),
    ("M-}", "next-paragraph"),
    ("M-Up", "halfpage-up"),
    ("M-Down", "halfpage-down"),
    ("C-Up", "scroll-up"),
    ("C-Down", "scroll-down"),
];

#[cfg(test)]
mod tests {
    /// Every built-in binding names a key the key table knows, in either world: the server
    /// binds them as it starts and refuses to run with one it can't read.
    #[test]
    fn every_default_key_reads() {
        for at_world in [false, true] {
            let mut registry = ordos_sessions::registry::Registry::default();
            super::register(&mut registry, at_world);
            assert!(!registry.default_bindings.is_empty());
            for b in &registry.default_bindings {
                assert!(
                    ordos_sessions::keys::key_from_name(b.key).is_some(),
                    "{} in {} isn't a key",
                    b.key,
                    b.table
                );
            }
        }
    }
}
