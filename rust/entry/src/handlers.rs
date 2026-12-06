//! The world's built-in behaviour as compiled handlers (E1, ORD-45's inventory; kb
//! ordos-builtins-compiled-not-scripted). Each replaces a binding, alias or hook that was
//! tmux script (`shell if -F`, `shell run -C`, `;` chains, `#{...}` text) in sessions'
//! key-bindings.c or ordos's at-defaults.c; its doc says which. A handler reads live state
//! (state.rs) and acts through typed requests run right after it, with its item's client,
//! target and event.
//!
//! Not carried over, unreachable in the world: the prefix table's bindings (the world's prefix
//! is None, so `b` toggling the bar, `<` and `>` menus, and at-defaults' `t`/`9`/`b` never
//! fire), the session menu (its key, MouseDown3StatusLeft, at-defaults unbinds), the vi
//! copy-mode table (EDITOR names no vi on the PCs).

use at_language as l;
use l::request::Request as R;
use ordos_platform::keys::*;
use ordos_roles::Role;
use ordos_sessions::command::queue::{Item, Queue};
use ordos_sessions::command::CmdResult;
use ordos_sessions::keys::bindings::Action;
use ordos_sessions::keys::handlers::Handler;
use ordos_sessions::options::{self, Place};
use ordos_sessions::ui::menu::{self, MenuEntry, Place as At};
use ordos_sessions::ui::prompt;
use ordos_sessions::{Core, PaneId};
use std::time::Duration;

use crate::state::*;

/// The double- and triple-click pause before the copy, so the selection shows (the
/// bindings' `shell run -d0.3`).
const CLICK_COPY_PAUSE: Duration = Duration::from_millis(300);

const FZT_AUTOMATE: Role = Role("fzt-automate");
const AT_CLAUDE: Role = Role("at-claude");
const STRIP: Role = Role("strip");

// ---------------------------------------------------------------------------- building

fn pane_target(p: PaneId) -> Option<l::Target> {
    Some(l::Target {
        target: Some(l::target::Target::Pane(l::PaneId { id: p.0 })),
    })
}

fn spec(s: &str) -> Option<l::Target> {
    Some(l::Target {
        target: Some(l::target::Target::Spec(s.to_string())),
    })
}

fn act(r: R) -> Action {
    Action::Request(r)
}

fn run(core: &mut Core, item: &Item, actions: Vec<Action>) -> CmdResult {
    Queue::insert_after(core, item, actions);
    CmdResult::Normal
}

fn select(p: PaneId) -> Action {
    act(R::PaneSelect(l::PaneSelect {
        target: pane_target(p),
        ..Default::default()
    }))
}

/// `pane send-keys -M`: the mouse event to the pane's program.
fn pass_mouse(p: PaneId) -> Action {
    act(R::PaneSendKeys(l::PaneSendKeys {
        mouse: true,
        target: pane_target(p),
        ..Default::default()
    }))
}

/// `pane send-keys -X <command>`: a copy-mode command.
fn copy_command(p: PaneId, command: &str, repeat: Option<u32>) -> Action {
    act(R::PaneSendKeys(l::PaneSendKeys {
        copy_mode_command: true,
        repeat,
        keys: vec![command.to_string()],
        target: pane_target(p),
        ..Default::default()
    }))
}

fn keys(p: PaneId, key: &str, repeat: u32) -> Action {
    act(R::PaneSendKeys(l::PaneSendKeys {
        repeat: Some(repeat),
        keys: vec![key.to_string()],
        target: pane_target(p),
        ..Default::default()
    }))
}

fn copy_mode(p: PaneId, f: impl FnOnce(&mut l::PaneCopyMode)) -> Action {
    let mut m = l::PaneCopyMode {
        target: pane_target(p),
        ..Default::default()
    };
    f(&mut m);
    act(R::PaneCopyMode(m))
}

fn message(text: &str) -> Action {
    act(R::MessageShow(l::MessageShow {
        text: text.to_string(),
        ..Default::default()
    }))
}

/// A role's program for a pane or popup: this build's own file with the role first (ordos.md
/// 2.1), never a name found on PATH.
fn role_program(role: Role, args: &[&str]) -> l::Program {
    let mut argv = vec![
        ordos_platform::world_file().to_string_lossy().into_owned(),
        role.0.to_string(),
    ];
    argv.extend(args.iter().map(|a| a.to_string()));
    l::Program {
        argv,
        ..Default::default()
    }
}

/// `role start -R <role> <args>`: a role outside any pane, owned by the world.
fn start_role(role: Role, args: &[String]) -> Action {
    let mut argv = vec![role.0.to_string()];
    argv.extend(args.iter().cloned());
    act(R::RoleStart(l::RoleStart {
        program: Some(l::Program {
            argv,
            ..Default::default()
        }),
        role: true,
        ..Default::default()
    }))
}

fn handler(name: &'static str) -> Action {
    Action::Handler(name)
}

// ---------------------------------------------------------------------------- the mouse

/// The mouse, root table (key-bindings.c's mouse bindings, with at-defaults' wheel and drag
/// in place of tmux's). Every default mouse binding of the root table runs this; the event's
/// key says which.
fn mouse(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(event) = item.event.clone() else {
        return CmdResult::Normal;
    };
    let Some(p) = event_pane(item) else {
        return CmdResult::Normal;
    };
    let key = event.key.0;
    let base = key & KEYC_MASK_KEY;
    let ctrl = key & KEYC_CTRL != 0;
    let meta = key & KEYC_META != 0;
    let any = mouse_any(core, p);
    let in_mode = in_mode(core, p);
    let actions = match base {
        // Click: select the pane and pass the click on. Ctrl+click passes it to a program
        // that takes the mouse, else swaps this pane with the active one (ATC-241).
        KEYC_MOUSEDOWN1_PANE if ctrl => {
            if any {
                vec![select(p), pass_mouse(p)]
            } else {
                vec![act(R::PaneSwap(l::PaneSwap {
                    source: spec("@"),
                    target: pane_target(p),
                    ..Default::default()
                }))]
            }
        }
        KEYC_MOUSEDOWN1_PANE => vec![select(p), pass_mouse(p)],
        // A drag selects text unless the program asked for drags (1002 or 1003); one that
        // asked only for clicks keeps them (TMUX-227).
        KEYC_MOUSEDRAG1_PANE => {
            if in_mode || mouse_button(core, p) || mouse_all(core, p) {
                vec![pass_mouse(p)]
            } else {
                vec![copy_mode(p, |m| m.mouse_drag = true)]
            }
        }
        // The wheel: to a program that takes the mouse or a mode; as three arrow keys to a
        // full-screen program that leaves the mouse to the world (AHT-11); else up enters
        // copy mode, leaving it at the bottom.
        KEYC_WHEELUP_PANE => {
            if in_mode || any {
                vec![pass_mouse(p)]
            } else if alternate_on(core, p) {
                vec![keys(p, "Up", 3)]
            } else {
                vec![copy_mode(p, |m| m.exit_at_bottom = true)]
            }
        }
        KEYC_WHEELDOWN_PANE => {
            if in_mode || any {
                vec![pass_mouse(p)]
            } else if alternate_on(core, p) {
                vec![keys(p, "Down", 3)]
            } else {
                vec![]
            }
        }
        // Middle click pastes.
        KEYC_MOUSEDOWN2_PANE => {
            if in_mode || any {
                vec![select(p), pass_mouse(p)]
            } else {
                vec![
                    select(p),
                    act(R::BufferPaste(l::BufferPaste {
                        bracketed: true,
                        target: pane_target(p),
                        ..Default::default()
                    })),
                ]
            }
        }
        // Double and triple click select a word or line, show it, and copy it.
        KEYC_DOUBLECLICK1_PANE | KEYC_TRIPLECLICK1_PANE => {
            if in_mode || any {
                vec![select(p), pass_mouse(p)]
            } else {
                let what = if base == KEYC_DOUBLECLICK1_PANE {
                    "select-word"
                } else {
                    "select-line"
                };
                let now = vec![
                    select(p),
                    copy_mode(p, |m| m.hide_position = true),
                    copy_command(p, what, None),
                ];
                Queue::insert_after(core, item, now);
                Queue::insert_after_delay(
                    core,
                    item,
                    CLICK_COPY_PAUSE,
                    vec![copy_command(p, "copy-pipe-and-cancel", None)],
                );
                return CmdResult::Normal;
            }
        }
        // Right click: to a program that takes the mouse or a mode other than copy mode,
        // else the pane menu at the mouse. Alt+right click is always the menu.
        KEYC_MOUSEDOWN3_PANE => {
            if !meta && (any || (in_mode && !in_copy_mode(core, p))) {
                vec![select(p), pass_mouse(p)]
            } else {
                return pane_menu(core, item);
            }
        }
        // The scrollbar: page or drag in copy mode, entering it first.
        KEYC_MOUSEDOWN1_SCROLLBAR_UP => {
            if in_mode {
                vec![copy_command(p, "page-up", None)]
            } else {
                vec![copy_mode(p, |m| m.page_up = true)]
            }
        }
        KEYC_MOUSEDOWN1_SCROLLBAR_DOWN => {
            if in_mode {
                vec![copy_command(p, "page-down", None)]
            } else {
                vec![copy_mode(p, |m| m.page_down = true)]
            }
        }
        KEYC_MOUSEDRAG1_SCROLLBAR_SLIDER => {
            if in_mode {
                vec![copy_command(p, "scroll-to-mouse", None)]
            } else {
                vec![copy_mode(p, |m| m.scroll_to_mouse = true)]
            }
        }
        // Right click on a tab in the status bar: the tab menu.
        KEYC_MOUSEDOWN3_STATUS => return tab_menu(core, item),
        _ => vec![],
    };
    run(core, item, actions)
}

/// The mouse in copy mode (the copy-mode table): a drag starts a selection, the wheel
/// scrolls five lines, double and triple click select, show and copy.
fn copy_mode_mouse(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(event) = item.event.clone() else {
        return CmdResult::Normal;
    };
    let Some(p) = event_pane(item) else {
        return CmdResult::Normal;
    };
    let base = event.key.0 & KEYC_MASK_KEY;
    match base {
        KEYC_MOUSEDRAG1_PANE => run(core, item, vec![select(p), copy_command(p, "begin-selection", None)]),
        KEYC_WHEELUP_PANE => run(core, item, vec![select(p), copy_command(p, "scroll-up", Some(5))]),
        KEYC_WHEELDOWN_PANE => run(core, item, vec![select(p), copy_command(p, "scroll-down", Some(5))]),
        KEYC_DOUBLECLICK1_PANE | KEYC_TRIPLECLICK1_PANE => {
            let what = if base == KEYC_DOUBLECLICK1_PANE {
                "select-word"
            } else {
                "select-line"
            };
            Queue::insert_after(core, item, vec![select(p), copy_command(p, what, None)]);
            Queue::insert_after_delay(
                core,
                item,
                CLICK_COPY_PAUSE,
                vec![copy_command(p, "copy-pipe-and-cancel", None)],
            );
            CmdResult::Normal
        }
        _ => CmdResult::Normal,
    }
}

// ---------------------------------------------------------------------------- menus

fn entry(label: &str, key: &str, action: Action) -> MenuEntry {
    MenuEntry {
        label: label.to_string(),
        key: Some(key.to_string()),
        action: Some(action),
    }
}

fn shown_disabled(label: &str, key: &str) -> MenuEntry {
    MenuEntry {
        label: label.to_string(),
        key: Some(key.to_string()),
        action: None,
    }
}

fn separator() -> MenuEntry {
    MenuEntry {
        label: String::new(),
        key: None,
        action: None,
    }
}

fn kill(kind: l::KillKind, target: Option<l::Target>) -> Action {
    act(R::Kill(l::Kill {
        kind: kind as i32,
        target,
        ..Default::default()
    }))
}

/// The pane menu (key-bindings.c's DEFAULT_PANE_MENU), its entries chosen from the pane's
/// state, at the mouse.
fn pane_menu(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(p) = event_pane(item) else {
        return CmdResult::Normal;
    };
    let copy = in_copy_mode(core, p);
    let in_mode = in_mode(core, p);
    let mut e = Vec::new();
    if copy {
        e.push(entry("Go To Top", "<", copy_command(p, "history-top", None)));
        e.push(entry("Go To Bottom", ">", copy_command(p, "history-bottom", None)));
        e.push(separator());
    }
    if !in_mode && !core.buffers.buffers.is_empty() {
        e.push(entry(
            "Paste",
            "p",
            act(R::BufferPaste(l::BufferPaste {
                target: pane_target(p),
                ..Default::default()
            })),
        ));
        e.push(separator());
    }
    if let Some(word) = mouse_word(core, item) {
        let mut search = Vec::new();
        if !copy {
            search.push(copy_mode(p, |_| {}));
        }
        search.push(act(R::PaneSendKeys(l::PaneSendKeys {
            copy_mode_command: true,
            keys: vec!["search-backward".into(), word.clone()],
            target: pane_target(p),
            ..Default::default()
        })));
        e.push(entry(&format!("Search For {word}"), "C-r", handler_chain(search)));
        e.push(entry(
            &format!("Type {word}"),
            "C-y",
            handler_chain(vec![
                copy_mode(p, |m| m.cancel = true),
                act(R::PaneSendKeys(l::PaneSendKeys {
                    literal: true,
                    keys: vec![word.clone()],
                    target: pane_target(p),
                    ..Default::default()
                })),
            ]),
        ));
        e.push(entry(&format!("Copy {word}"), "c", copy_to_buffer(p, word)));
    }
    if let Some(line) = mouse_line(core, item) {
        e.push(entry("Copy Line", "l", copy_to_buffer(p, line)));
    }
    e.push(separator());
    if let Some(link) = mouse_hyperlink(core, item) {
        e.push(entry(
            &format!("Type {link}"),
            "C-h",
            handler_chain(vec![
                copy_mode(p, |m| m.cancel = true),
                act(R::PaneSendKeys(l::PaneSendKeys {
                    literal: true,
                    keys: vec![link.clone()],
                    target: pane_target(p),
                    ..Default::default()
                })),
            ]),
        ));
        e.push(entry(&format!("Copy {link}"), "h", copy_to_buffer(p, link)));
        e.push(separator());
    }
    let split = |direction: l::SplitDirection| {
        act(R::PaneSplit(l::PaneSplit {
            target: pane_target(p),
            direction: direction as i32,
            ..Default::default()
        }))
    };
    e.push(entry("Horizontal Split", "h", split(l::SplitDirection::SplitRight)));
    e.push(entry("Vertical Split", "v", split(l::SplitDirection::SplitBelow)));
    e.push(separator());
    let tab = core.pane(p).map(|x| x.tab);
    let several = tab.is_some_and(|t| tab_panes(core, t) > 1);
    let swap = |up: bool| {
        act(R::PaneSwap(l::PaneSwap {
            up,
            down: !up,
            target: pane_target(p),
            ..Default::default()
        }))
    };
    if several {
        e.push(entry("Swap Up", "u", swap(true)));
        e.push(entry("Swap Down", "d", swap(false)));
    } else {
        e.push(shown_disabled("Swap Up", "u"));
        e.push(shown_disabled("Swap Down", "d"));
    }
    if marked_pane(core).is_some() {
        e.push(entry(
            "Swap Marked",
            "s",
            act(R::PaneSwap(l::PaneSwap {
                target: pane_target(p),
                ..Default::default()
            })),
        ));
    } else {
        e.push(shown_disabled("Swap Marked", "s"));
    }
    e.push(separator());
    e.push(entry(
        "Close",
        "x",
        act(R::PaneClose(l::PaneClose {
            target: pane_target(p),
            ..Default::default()
        })),
    ));
    e.push(entry("Kill", "X", kill(l::KillKind::KillPane, pane_target(p))));
    e.push(entry(
        "Respawn",
        "R",
        act(R::PaneRespawn(l::PaneRespawn {
            target: pane_target(p),
            kill: true,
            program: None,
        })),
    ));
    let marked = marked_pane(core) == Some(p);
    e.push(entry(
        if marked { "Unmark" } else { "Mark" },
        "m",
        act(R::PaneSelect(l::PaneSelect {
            target: pane_target(p),
            mark: true,
            ..Default::default()
        })),
    ));
    let zoomed = tab.and_then(|t| core.tab(t)).is_some_and(|t| t.zoomed());
    let zoom = if zoomed { "Unzoom" } else { "Zoom" };
    if several {
        e.push(entry(
            zoom,
            "z",
            act(R::PaneResize(l::PaneResize {
                zoom: true,
                target: pane_target(p),
                ..Default::default()
            })),
        ));
    } else {
        e.push(shown_disabled(zoom, "z"));
    }
    let title = format!("{} (%{})", pane_index(core, p), p.0);
    menu::open(core, item, &title, At::Mouse, At::Mouse, e)
}

/// Several actions as one menu entry's action.
fn handler_chain(actions: Vec<Action>) -> Action {
    Action::Sequence(actions)
}

/// The pane menu's Copy entries: leave copy mode, then the text into a new paste buffer.
fn copy_to_buffer(p: PaneId, text: String) -> Action {
    Action::Sequence(vec![
        copy_mode(p, |m| m.cancel = true),
        act(R::BufferSet(l::BufferSet {
            data: Some(text),
            target: pane_target(p),
            ..Default::default()
        })),
    ])
}

/// The tab menu (DEFAULT_WINDOW_MENU) at the tab's place on the status bar.
fn tab_menu(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(tab) = item_tab(core, item) else {
        return CmdResult::Normal;
    };
    let t = || {
        Some(l::Target {
            target: Some(l::target::Target::Tab(l::TabId { id: tab.0 })),
        })
    };
    let session_tabs = item
        .current
        .session
        .and_then(|s| core.session(s))
        .map(|s| s.tabs.len())
        .unwrap_or(0);
    let mut e = Vec::new();
    let swap = |to: &str| {
        act(R::TabSwap(l::TabSwap {
            source: t(),
            target: spec(to),
            ..Default::default()
        }))
    };
    if session_tabs > 1 {
        e.push(entry("Swap Left", "l", swap(":-1")));
        e.push(entry("Swap Right", "r", swap(":+1")));
    } else {
        e.push(shown_disabled("Swap Left", "l"));
        e.push(shown_disabled("Swap Right", "r"));
    }
    if marked_pane(core).is_some() {
        e.push(entry(
            "Swap Marked",
            "s",
            act(R::TabSwap(l::TabSwap {
                target: t(),
                ..Default::default()
            })),
        ));
    } else {
        e.push(shown_disabled("Swap Marked", "s"));
    }
    e.push(separator());
    e.push(entry(
        "Close",
        "x",
        act(R::TabClose(l::TabClose {
            target: t(),
            ..Default::default()
        })),
    ));
    e.push(entry("Kill", "X", kill(l::KillKind::KillTab, t())));
    e.push(entry(
        "Respawn",
        "R",
        act(R::TabRespawn(l::TabRespawn {
            kill: true,
            target: t(),
            program: None,
        })),
    ));
    let active = core.tab(tab).and_then(|x| x.active);
    let marked = active.is_some() && marked_pane(core) == active;
    e.push(entry(
        if marked { "Unmark" } else { "Mark" },
        "m",
        act(R::PaneSelect(l::PaneSelect {
            target: active.and_then(pane_target),
            mark: true,
            ..Default::default()
        })),
    ));
    e.push(entry("Rename", "n", handler("rename-tab")));
    e.push(separator());
    e.push(entry(
        "New After",
        "w",
        act(R::TabNew(l::TabNew {
            target: t(),
            after: true,
            ..Default::default()
        })),
    ));
    e.push(entry(
        "New At End",
        "W",
        act(R::TabNew(l::TabNew {
            ..Default::default()
        })),
    ));
    let (index, name) = tab_index_name(core, item, tab);
    menu::open(core, item, &format!("{index}:{name}"), At::StatusTab, At::StatusTab, e)
}

// ---------------------------------------------------------------------------- tabs

/// move-window (at-defaults' alias and its `@move-window`): with two sessions, sends this
/// tab to the other one; else a menu of the other sessions, each by its first letter.
fn tab_send(core: &mut Core, item: &mut Item) -> CmdResult {
    send_tab(core, item, false)
}

/// bring-to-session: the same, then the client goes with it.
fn tab_bring(core: &mut Core, item: &mut Item) -> CmdResult {
    send_tab(core, item, true)
}

fn send_tab(core: &mut Core, item: &mut Item, follow: bool) -> CmdResult {
    let here = item.current.session;
    let others: Vec<(String, l::Target)> = core
        .sessions
        .values()
        .filter(|s| Some(s.id) != here)
        .map(|s| {
            (
                s.name.clone(),
                l::Target {
                    target: Some(l::target::Target::SessionNamed(s.name.clone())),
                },
            )
        })
        .collect();
    let go = |target: &l::Target| -> Vec<Action> {
        let mut a = vec![act(R::TabMove(l::TabMove {
            target: Some(target.clone()),
            ..Default::default()
        }))];
        if follow {
            a.push(act(R::ClientSwitch(Box::new(l::ClientSwitch {
                target: Some(target.clone()),
                ..Default::default()
            }))));
        }
        a
    };
    // server_sessions == 2: the other one, directly.
    if core.sessions.len() == 2 && others.len() == 1 {
        let actions = go(&others[0].1);
        return run(core, item, actions);
    }
    let entries = others
        .iter()
        .map(|(name, t)| {
            let key = name.chars().next().map(|c| c.to_string()).unwrap_or_default();
            entry(name, &key, handler_chain(go(t)))
        })
        .collect();
    let title = if follow { " bring window to " } else { " move window to " };
    menu::open(core, item, title, At::Centre, At::Centre, entries)
}

/// reorder-window: to the front, forward, backward, or the back, one place either way only
/// where there is one.
fn tab_reorder(core: &mut Core, item: &mut Item) -> CmdResult {
    tab_reorder_menu(core, item)
}

// ---------------------------------------------------------------------------- panes

/// Ctrl+W: close the active pane after asking, naming what runs there (claude, codex, or its
/// program), or the tab when it has only one pane.
fn close_asking(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(p) = item_pane(item) else {
        return CmdResult::Normal;
    };
    let tab = core.pane(p).map(|x| x.tab);
    if tab.is_some_and(|t| tab_panes(core, t) > 1) {
        let what = if user_option(core, p, "@claude-session").is_some() {
            "claude".to_string()
        } else if user_option(core, p, "@codex-session").is_some() {
            "codex".to_string()
        } else {
            current_command(core, p)
        };
        prompt::confirm(
            core,
            item,
            &format!("close pane {what}? (y/n)"),
            false,
            kill(l::KillKind::KillPane, pane_target(p)),
        )
    } else {
        let name = tab
            .and_then(|t| core.tab(t))
            .map(|t| t.name.clone())
            .unwrap_or_default();
        prompt::confirm(
            core,
            item,
            &format!("close window {name}? (y/n)"),
            false,
            kill(l::KillKind::KillTab, None),
        )
    }
}

/// reload-app: restart the pane's program, resuming its Codex or Claude conversation in its
/// folder, else respawning what it ran.
fn reload_app(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(p) = item_pane(item) else {
        return CmdResult::Normal;
    };
    let respawn = |program: Option<l::Program>| {
        act(R::PaneRespawn(l::PaneRespawn {
            target: pane_target(p),
            kill: true,
            program,
        }))
    };
    let action = if let Some(id) = user_option(core, p, "@codex-session") {
        let mut program = codex_resume(&id);
        program.working_directory = user_option(core, p, "@codex-cwd").unwrap_or_default();
        respawn(Some(program))
    } else if let Some(id) = user_option(core, p, "@claude-session") {
        let mut program = role_program(FZT_AUTOMATE, &["resume-claude", &id]);
        program.working_directory = user_option(core, p, "@claude-cwd").unwrap_or_default();
        respawn(Some(program))
    } else {
        respawn(None)
    };
    run(core, item, vec![action])
}

/// claude-relaunch-with-chrome: the window's Claude session again, with Claude in Chrome.
fn relaunch_with_chrome(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(p) = item_pane(item) else {
        return CmdResult::Normal;
    };
    let Some(id) = user_option(core, p, "@claude-session") else {
        return run(core, item, vec![message("No Claude session in this window")]);
    };
    let mut program = role_program(FZT_AUTOMATE, &["resume-claude", &id, "--chrome"]);
    program.working_directory = user_option(core, p, "@claude-cwd").unwrap_or_default();
    run(
        core,
        item,
        vec![act(R::PaneRespawn(l::PaneRespawn {
            target: pane_target(p),
            kill: true,
            program: Some(program),
        }))],
    )
}

/// What resumes a Codex conversation (at-defaults' @session-set-resume-codex): codex past the
/// fence, found on PATH.
fn codex_resume(id: &str) -> l::Program {
    let codex = if cfg!(windows) { "codex.exe" } else { "codex" };
    l::Program {
        argv: vec![codex.into(), "--no-daemon".into(), "resume".into(), id.into()],
        ..Default::default()
    }
}

// ---------------------------------------------------------------------------- toggles

/// toggle-bypass-label: hides Claude Code's bypass permissions label, or shows it again (the
/// built-in texts are pane-hidden-text's default; showing it empties the list).
fn toggle_bypass_label(core: &mut Core, item: &mut Item) -> CmdResult {
    let name = "pane-hidden-text";
    if array_has_items(core, Place::GlobalTab, name) {
        options::array_clear(core, Place::GlobalTab, name);
    } else {
        let _ = options::remove_or_default(core, Place::GlobalTab, name, None);
    }
    CmdResult::Normal
}

/// toggle-agent-sounds: mutes Claude's and Codex's sounds and the terminal bells until
/// toggled again, saying which. `sound play` holds a sound back while `@agent-sounds-muted` is
/// set (S7c), where the world aliased play-sound to `sound play -s muted`.
const MUTED: &str = "@agent-sounds-muted";

fn toggle_agent_sounds(core: &mut Core, item: &mut Item) -> CmdResult {
    let muted = global_string(core, Place::Server, MUTED).is_some_and(|v| !v.is_empty());
    if muted {
        let _ = options::remove_or_default(core, Place::Server, MUTED, None);
        let _ = options::remove_or_default(core, Place::GlobalSession, "bell-action", None);
    } else {
        options::set_string(core, Place::Server, MUTED, false, "1");
        let entry = options::table_find(core, "bell-action");
        let _ = options::from_string(core, Place::GlobalSession, entry, "bell-action", Some("none"), false);
    }
    let text = if muted { "Agent sounds on" } else { "Agent sounds muted" };
    run(core, item, vec![message(text)])
}

// ---------------------------------------------------------------------------- the at menu and starts

/// The at menu (Ctrl+B at its tmux folder; Alt+Tab and Alt+Shift+Tab at its open windows),
/// drawn by fzt-automate's resident copy in a palette, told the tab and window it opened over.
/// The values are read here and passed in; fzt-automate asking the world itself is the next
/// step (it reads `--tab` and `--client` today).
fn at_menu(core: &mut Core, item: &mut Item, open: Option<&str>) -> CmdResult {
    let tab = item_tab(core, item).map(|t| format!("@{}", t.0)).unwrap_or_default();
    let client = item
        .client
        .and_then(|c| core.client(c))
        .map(|c| c.name.clone())
        .unwrap_or_default();
    let mut argv = vec![
        FZT_AUTOMATE.0.to_string(),
        "--popup".into(),
        "--tab".into(),
        tab,
        "--client".into(),
        client,
    ];
    if let Some(open) = open {
        argv.extend(["--open".into(), open.into()]);
    }
    run(
        core,
        item,
        vec![act(R::PaletteOpen(l::PaletteOpen {
            resident: true,
            replace: true,
            border_lines: Some("none".into()),
            width: Some("90%".into()),
            height: Some("80%".into()),
            argv,
            ..Default::default()
        }))],
    )
}

fn at_menu_tmux(core: &mut Core, item: &mut Item) -> CmdResult {
    at_menu(core, item, Some("tmux"))
}

fn at_menu_windows(core: &mut Core, item: &mut Item) -> CmdResult {
    at_menu(core, item, Some("windows"))
}

/// A new tab running a role, keeping it if it fails (`-o remain-on-exit=failed`).
fn new_role_tab(role: Role, args: &[&str], cwd: Option<&str>, after: bool) -> Action {
    let mut program = role_program(role, args);
    if let Some(cwd) = cwd {
        program.working_directory = cwd.into();
    }
    act(R::TabNew(l::TabNew {
        after,
        options: [("remain-on-exit".to_string(), "failed".to_string())].into(),
        program: Some(program),
        ..Default::default()
    }))
}

/// Ctrl+T: holds the ctrl-t table while Ctrl stays down; released alone, a new tab on the at
/// menu (Nelson: Ctrl+T opens the at menu by default, TMUX-278).
fn ctrl_t(core: &mut Core, item: &mut Item) -> CmdResult {
    run(
        core,
        item,
        vec![act(R::ClientSwitch(Box::new(l::ClientSwitch {
            key_table: Some("ctrl-t".into()),
            end_on_release: true,
            on_release: Some(Box::new(l::Action {
                action: Some(l::action::Action::Handler("new-tab-menu".into())),
            })),
            ..Default::default()
        })))],
    )
}

/// Ctrl+T then A, or Ctrl+T released: a new tab on the at menu.
fn new_tab_menu(core: &mut Core, item: &mut Item) -> CmdResult {
    run(core, item, vec![new_role_tab(FZT_AUTOMATE, &["--run"], None, false)])
}

/// Ctrl+T then C: Claude in a new tab: at-claude on its repo list straight away when it is the
/// app Claude windows run (@claude-app), else Claude Code through fzt-automate's
/// launch-claude.
fn new_claude(core: &mut Core, item: &mut Item) -> CmdResult {
    let at_claude = global_string(core, Place::GlobalSession, "@claude-app")
        .is_none_or(|app| app == "at-claude");
    let action = if at_claude {
        new_role_tab(AT_CLAUDE, &["-pick-repo"], Some(REPOS), false)
    } else {
        new_role_tab(FZT_AUTOMATE, &["launch-claude"], None, false)
    };
    run(core, item, vec![action])
}

/// Ctrl+T then O: Codex in a new tab, through fzt-automate's launch-codex.
fn new_codex(core: &mut Core, item: &mut Item) -> CmdResult {
    run(core, item, vec![new_role_tab(FZT_AUTOMATE, &["launch-codex"], None, false)])
}

/// claude-for-this-app (Ctrl+T then R) and codex-for-this-app (then E): an agent in the repo
/// of the app in this tab, the new tab after it and remembering it (@at-origin-window).
fn agent_for_this_app(core: &mut Core, item: &mut Item, agent: &str) -> CmdResult {
    let origin = item_tab(core, item).map(|t| format!("@{}", t.0)).unwrap_or_default();
    let mut program = role_program(FZT_AUTOMATE, &["work-on-app", agent]);
    program.keep = l::Keep::Failed as i32;
    let tab = act(R::TabNew(l::TabNew {
        after: true,
        options: [
            ("@at-origin-window".to_string(), origin),
            ("remain-on-exit".to_string(), "failed".to_string()),
        ]
        .into(),
        program: Some(program),
        ..Default::default()
    }));
    run(core, item, vec![tab])
}

fn claude_for_this_app(core: &mut Core, item: &mut Item) -> CmdResult {
    agent_for_this_app(core, item, "claude")
}

fn codex_for_this_app(core: &mut Core, item: &mut Item) -> CmdResult {
    agent_for_this_app(core, item, "codex")
}

/// links: this conversation's PRs, work packages and history (strip's menu), started by the
/// world with no shell (it went through cmd.exe).
fn links(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(p) = item_pane(item) else {
        return CmdResult::Normal;
    };
    let session = user_option(core, p, "@claude-session").unwrap_or_default();
    let args = vec![
        "menu".into(),
        "--session".into(),
        session,
        "--pane".into(),
        format!("%{}", p.0),
        "--part".into(),
        "links".into(),
    ];
    run(core, item, vec![start_role(STRIP, &args)])
}

/// Ctrl+Shift+O: gives the side panel the keyboard (at-claude's panel), no shell.
fn panel_keyboard(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(p) = item_pane(item) else {
        return CmdResult::Normal;
    };
    let session = user_option(core, p, "@claude-session").unwrap_or_default();
    let args = vec!["panel".into(), "-session".into(), session, "-focus".into()];
    run(core, item, vec![start_role(AT_CLAUDE, &args)])
}

#[cfg(windows)]
const REPOS: &str = "D:/repos";
#[cfg(not(windows))]
const REPOS: &str = "/d/repos";

// ---------------------------------------------------------------------------- prompts

fn send_copy(item: &Item, command: &str, answer: &str) -> Vec<Action> {
    let Some(p) = item_pane(item) else {
        return vec![];
    };
    vec![act(R::PaneSendKeys(l::PaneSendKeys {
        copy_mode_command: true,
        keys: vec![command.to_string(), "--".to_string(), answer.to_string()],
        target: pane_target(p),
        ..Default::default()
    }))]
}

fn search_up(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "search-backward-incremental", a)
}
fn search_down(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "search-forward-incremental", a)
}
fn jump_backward(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "jump-backward", a)
}
fn jump_to_backward(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "jump-to-backward", a)
}
fn jump_forward(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "jump-forward", a)
}
fn jump_to_forward(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "jump-to-forward", a)
}
fn goto_line(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    send_copy(item, "goto-line", a)
}

/// Copy mode's prompts (key-bindings.c): C-r and C-s search as typed from the last search,
/// F, T, f and t jump to the next key typed, g goes to a line.
fn copy_mode_prompt(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(key) = item.event.as_ref().map(|e| e.key.0) else {
        return CmdResult::Normal;
    };
    let ctrl = key & KEYC_CTRL != 0;
    let ch = (key & KEYC_MASK_KEY) as u8 as char;
    let one = prompt::Ask {
        one_key: true,
        ..Default::default()
    };
    let search = prompt::Ask {
        incremental: true,
        ..Default::default()
    };
    let last = item_pane(item)
        .and_then(|p| core.pane(p))
        .and_then(|p| p.searchstr.clone())
        .unwrap_or_default();
    match (ctrl, ch) {
        (true, 'r') => prompt::ask(core, item, "(search up)", &last, "search", search, search_up),
        (true, 's') => prompt::ask(core, item, "(search down)", &last, "search", search, search_down),
        (false, 'F') => prompt::ask(core, item, "(jump backward)", "", "command", one, jump_backward),
        (false, 'T') => prompt::ask(core, item, "(jump to backward)", "", "command", one, jump_to_backward),
        (false, 'f') => prompt::ask(core, item, "(jump forward)", "", "command", one, jump_forward),
        (false, 't') => prompt::ask(core, item, "(jump to forward)", "", "command", one, jump_to_forward),
        (false, 'g') => prompt::ask(core, item, "(goto line)", "", "command", Default::default(), goto_line),
        _ => CmdResult::Normal,
    }
}

fn repeat_answered(_: &mut Core, item: &Item, a: &str) -> Vec<Action> {
    let (Some(p), Ok(n)) = (item_pane(item), a.parse::<u32>()) else {
        return vec![];
    };
    vec![act(R::PaneSendKeys(l::PaneSendKeys {
        repeat: Some(n),
        target: pane_target(p),
        ..Default::default()
    }))]
}

/// Copy mode's M-1 to M-9: a repeat count, starting with the digit pressed.
fn copy_mode_repeat(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(key) = item.event.as_ref().map(|e| e.key.0) else {
        return CmdResult::Normal;
    };
    let digit = ((key & KEYC_MASK_KEY) as u8 as char).to_string();
    let how = prompt::Ask {
        numeric: true,
        ..Default::default()
    };
    prompt::ask(core, item, "(repeat)", &digit, "command", how, repeat_answered)
}

fn new_session_answered(_: &mut Core, _: &Item, name: &str) -> Vec<Action> {
    vec![act(R::SessionNew(l::SessionNew {
        name: Some(name.to_string()),
        ..Default::default()
    }))]
}

/// Ctrl+N: a new session, named at a prompt.
fn new_session_prompt(core: &mut Core, item: &mut Item) -> CmdResult {
    prompt::ask(
        core,
        item,
        "new session name:",
        "",
        "command",
        Default::default(),
        new_session_answered,
    )
}

fn window_nav_answered(_: &mut Core, _: &Item, target: &str) -> Vec<Action> {
    vec![act(R::TabSelect(l::TabSelect {
        target: spec(target),
        ..Default::default()
    }))]
}

/// window-nav: go to a window by searching for it (the prompt completes window targets).
fn window_nav(core: &mut Core, item: &mut Item) -> CmdResult {
    prompt::ask(
        core,
        item,
        "(tab select)",
        "",
        "window-target",
        Default::default(),
        window_nav_answered,
    )
}

fn rename_answered(core: &mut Core, item: &Item, name: &str) -> Vec<Action> {
    let Some(tab) = item_tab(core, item) else {
        return vec![];
    };
    vec![act(R::TabRename(l::TabRename {
        target: Some(l::Target {
            target: Some(l::target::Target::Tab(l::TabId { id: tab.0 })),
        }),
        name: name.to_string(),
    }))]
}

/// The tab menu's Rename: a prompt starting with the tab's name.
fn rename_tab(core: &mut Core, item: &mut Item) -> CmdResult {
    let name = item_tab(core, item)
        .and_then(|t| core.tab(t))
        .map(|t| t.name.clone())
        .unwrap_or_default();
    prompt::ask(core, item, "(tab rename)", &name, "command", Default::default(), rename_answered)
}

// ---------------------------------------------------------------------------- reorder

/// reorder-window: to the front or back (renumbering), or one place forward or backward,
/// which does nothing at the first or last place (`#{tab_start_flag}`, `#{tab_end_flag}`).
fn tab_reorder_menu(core: &mut Core, item: &mut Item) -> CmdResult {
    let (first, last) = match item_tab(core, item).zip(item.current.session) {
        Some((tab, s)) => match core.session(s) {
            Some(s) => (
                s.tabs.values().next().map(|wl| wl.tab) == Some(tab),
                s.tabs.values().next_back().map(|wl| wl.tab) == Some(tab),
            ),
            None => (true, true),
        },
        None => (true, true),
    };
    let tab_move = |before: bool, after: bool, to: Option<&str>| {
        act(R::TabMove(l::TabMove {
            before,
            after,
            target: to.and_then(spec),
            ..Default::default()
        }))
    };
    let renumber = act(R::TabMove(l::TabMove {
        renumber: true,
        ..Default::default()
    }));
    let step = |to: &str| {
        Action::Sequence(vec![
            act(R::TabSwap(l::TabSwap {
                target: spec(to),
                ..Default::default()
            })),
            act(R::TabSelect(l::TabSelect {
                target: spec(to),
                ..Default::default()
            })),
        ])
    };
    let entries = vec![
        entry(
            "Front",
            "f",
            Action::Sequence(vec![tab_move(true, false, Some(":^")), renumber.clone()]),
        ),
        entry(
            "Forward",
            "w",
            if first { Action::Sequence(vec![]) } else { step(":-1") },
        ),
        entry(
            "Backward",
            "s",
            if last { Action::Sequence(vec![]) } else { step(":+1") },
        ),
        entry(
            "Back",
            "b",
            Action::Sequence(vec![tab_move(false, true, Some(":$")), renumber]),
        ),
    ];
    menu::open(core, item, " reorder window ", At::Centre, At::Centre, entries)
}

// ---------------------------------------------------------------------------- the at world

/// The primary session opens a shell window when its last one closes (at-defaults'
/// session-created[1] and session-renamed[0] hooks): keep-alive-tab is `autolaunched` on a
/// session named primary, and unset on one renamed away from it.
pub fn keep_alive_primary(core: &mut Core, event: &ordos_sessions::events::Event) {
    use ordos_sessions::events::Event;
    let (session, renamed) = match event {
        Event::SessionCreated(s) => (*s, false),
        Event::SessionRenamed(s) => (*s, true),
        _ => return,
    };
    let primary = core.session(session).is_some_and(|s| s.name == "primary");
    let place = Place::Session(session);
    if primary {
        let entry = options::table_find(core, "keep-alive-tab");
        let _ = options::from_string(core, place, entry, "keep-alive-tab", Some("autolaunched"), false);
    } else if renamed {
        let _ = options::remove_or_default(core, place, "keep-alive-tab", None);
    }
}

/// Win's summon in the person's own world (at-defaults' global Win binding): with the world's
/// window in front, the at menu and the system session; else a resting at menu its client
/// marked done (@at-menu-done, ATT-45) is closed first, and the window comes forward.
fn win_summon(core: &mut Core, item: &mut Item) -> CmdResult {
    if item.terminal_foreground == Some(true) {
        let r = at_menu(core, item, None);
        Queue::insert_after(core, item, vec![act(R::SessionSystem(Default::default()))]);
        return r;
    }
    let client = item.client.and_then(|c| core.client(c)).map(|c| c.name.clone());
    let done = global_string(core, Place::Server, "@at-menu-done");
    let mut actions = Vec::new();
    if client.is_some() && done == client {
        let _ = options::remove_or_default(core, Place::Server, "@at-menu-done", None);
        actions.push(act(R::PopupOpen(l::PopupOpen {
            close_existing: true,
            ..Default::default()
        })));
    }
    actions.push(act(R::WindowRaise(Default::default())));
    run(core, item, actions)
}

/// The programs the world keeps running, started once a world (@at-programs-started), held by
/// the session set's restore as at_programs_start was.
fn start_programs(core: &mut Core, item: &mut Item) -> CmdResult {
    ordos_roles::programs::start_all(core);
    CmdResult::Normal
}

/// The at world's start (at-defaults' AT_SERVER blocks): fzt-automate's resident copy so the
/// at menu opens with no program starting. Its global bindings and @session-set-dir are
/// defaults (defaults.rs); programs.conf and the starts are [`defaults_late`].
pub fn at_world_started(core: &mut Core, event: &ordos_sessions::events::Event) {
    if !matches!(event, ordos_sessions::events::Event::ServerStarted { .. }) || !is_at_world(core) {
        return;
    }
    let _ = ordos_roles::resident::prepare(core, FZT_AUTOMATE.0);
}

/// at_defaults_late, on every server: home-sync's programs.conf read quietly (it sets
/// @session-set-ready-file, which holds the restore), then the session set's start, which
/// runs the restore or holds it, and in the at world the programs' starts with it. The file is
/// ORDOS_PROGRAMS_CONF's when set (a test's own), else the local at-home folder's. The path
/// goes as a typed request's field, so a quote or $ in it needs no refusal.
pub fn defaults_late(core: &mut Core, event: &ordos_sessions::events::Event) {
    if !matches!(event, ordos_sessions::events::Event::DefaultsLate) {
        return;
    }
    if let Some(path) = programs_conf() {
        let load = at_language::ConfigLoad { paths: vec![path], quiet: true, ..Default::default() };
        ordos_sessions::command::queue::Queue::append(
            core,
            None,
            ordos_sessions::command::queue::Item::command(R::ConfigLoad(load.into())),
        );
    }
    let start = if is_at_world(core) { vec![handler("start-programs")] } else { Vec::new() };
    ordos_sessions::restore::set::queue_started(core, start);
}

/// programs.conf's path: ORDOS_PROGRAMS_CONF, else (unset or empty, as at_defaults_late
/// read it) $LOCALAPPDATA/at-home/programs.conf ($HOME/.local/share on Linux and macOS).
fn programs_conf() -> Option<String> {
    if let Some(p) = std::env::var_os("ORDOS_PROGRAMS_CONF").filter(|p| !p.is_empty()) {
        return Some(p.to_string_lossy().into_owned());
    }
    #[cfg(windows)]
    let base = std::path::PathBuf::from(std::env::var_os("LOCALAPPDATA")?);
    #[cfg(not(windows))]
    let base = std::path::PathBuf::from(std::env::var_os("HOME")?).join(".local/share");
    Some(base.join("at-home").join("programs.conf").to_string_lossy().into_owned())
}

// ---------------------------------------------------------------------------- the table

/// Every built-in handler, registered by `register`. `listed` ones are the at menu's
/// palette's commands, where at-defaults' aliases were, with their notes and tags.
pub const HANDLERS: &[Handler] = &[
    Handler { name: "mouse", note: "The world's response to a mouse event", tags: "", listed: false, run: mouse },
    Handler { name: "copy-mode-mouse", note: "The mouse in copy mode", tags: "", listed: false, run: copy_mode_mouse },
    Handler { name: "pane-menu", note: "The pane menu", tags: "", listed: false, run: pane_menu },
    Handler { name: "tab-menu", note: "The window menu", tags: "", listed: false, run: tab_menu },
    Handler { name: "close-asking", note: "Close the active pane, or the window when it has only one", tags: "", listed: false, run: close_asking },
    Handler { name: "at-menu", note: "The at menu", tags: "", listed: false, run: at_menu_tmux },
    Handler { name: "at-menu-windows", note: "The at menu at its open windows", tags: "", listed: false, run: at_menu_windows },
    Handler { name: "ctrl-t", note: "Ctrl+T's chords", tags: "", listed: false, run: ctrl_t },
    Handler { name: "new-tab-menu", note: "A new window on the at menu", tags: "", listed: false, run: new_tab_menu },
    Handler { name: "new-claude", note: "Claude in a new window", tags: "", listed: false, run: new_claude },
    Handler { name: "new-codex", note: "Codex in a new window", tags: "", listed: false, run: new_codex },
    Handler { name: "panel-keyboard", note: "Give the side panel the keyboard", tags: "", listed: false, run: panel_keyboard },
    Handler { name: "move-window", note: "Send this window to another session", tags: "", listed: true, run: tab_send },
    Handler { name: "bring-to-session", note: "Send this window to another session and go there with it", tags: "", listed: true, run: tab_bring },
    Handler { name: "reorder-window", note: "Move this window to the front, the back, or one place either way", tags: "", listed: true, run: tab_reorder },
    Handler { name: "claude-for-this-app", note: "Start Claude in the repo of the app in this tab", tags: "claude agent start app repo", listed: true, run: claude_for_this_app },
    Handler { name: "codex-for-this-app", note: "Start Codex in the repo of the app in this tab", tags: "codex agent start app repo", listed: true, run: codex_for_this_app },
    Handler { name: "claude-relaunch-with-chrome", note: "Restart this window's Claude session with Claude in Chrome connected", tags: "claude agent chrome browser restart relaunch", listed: true, run: relaunch_with_chrome },
    Handler { name: "reload-app", note: "Restart the app in this pane, resuming a Claude or Codex conversation", tags: "reload restart relaunch app claude codex", listed: true, run: reload_app },
    Handler { name: "toggle-bypass-label", note: "Show or hide Claude Code's bypass permissions label", tags: "claude bypass permissions label show hide", listed: true, run: toggle_bypass_label },
    Handler { name: "toggle-agent-sounds", note: "Mute or unmute Claude and Codex sounds and terminal bells until toggled again", tags: "sound sounds mute unmute audio quiet notification claude codex agent bell beep looper", listed: true, run: toggle_agent_sounds },
    Handler { name: "links", note: "Show this conversation\u{2019}s PRs, work packages and history", tags: "links pr prs ticket followup history strip conversation", listed: true, run: links },
    Handler { name: "window-nav", note: "Go to a window by searching for it", tags: "go switch window tab find nav", listed: true, run: window_nav },
    Handler { name: "copy-mode-prompt", note: "Copy mode's search, jump and go-to-line prompts", tags: "", listed: false, run: copy_mode_prompt },
    Handler { name: "copy-mode-repeat", note: "A repeat count in copy mode", tags: "", listed: false, run: copy_mode_repeat },
    Handler { name: "new-session-prompt", note: "A new session, named at a prompt", tags: "", listed: false, run: new_session_prompt },
    Handler { name: "rename-tab", note: "Rename the window", tags: "", listed: false, run: rename_tab },
    Handler { name: "win-summon", note: "Summon the world's window, or open the at menu over it", tags: "", listed: false, run: win_summon },
    Handler { name: "start-programs", note: "Start the programs the world keeps running", tags: "", listed: false, run: start_programs },
];

/// reorder-window's entries as the palette's folder shows them: no tab is current there, so
/// forward and backward are always offered.
fn reorder_folder(_: &Core) -> Option<(String, Vec<MenuEntry>)> {
    let tab_move = |before: bool, after: bool, to: &str| {
        act(R::TabMove(l::TabMove {
            before,
            after,
            target: spec(to),
            ..Default::default()
        }))
    };
    let renumber = || {
        act(R::TabMove(l::TabMove {
            renumber: true,
            ..Default::default()
        }))
    };
    let step = |to: &str| {
        Action::Sequence(vec![
            act(R::TabSwap(l::TabSwap {
                target: spec(to),
                ..Default::default()
            })),
            act(R::TabSelect(l::TabSelect {
                target: spec(to),
                ..Default::default()
            })),
        ])
    };
    Some((
        " reorder window ".to_string(),
        vec![
            entry("Front", "f", Action::Sequence(vec![tab_move(true, false, ":^"), renumber()])),
            entry("Forward", "w", step(":-1")),
            entry("Backward", "s", step(":+1")),
            entry("Back", "b", Action::Sequence(vec![tab_move(false, true, ":$"), renumber()])),
        ],
    ))
}

/// move-window's and bring-to-session's sessions as the palette's folder shows them.
fn send_folder(core: &Core, follow: bool) -> Option<(String, Vec<MenuEntry>)> {
    let entries = core
        .sessions
        .values()
        .filter(|s| !s.hidden())
        .map(|s| {
            let target = l::Target {
                target: Some(l::target::Target::SessionNamed(s.name.clone())),
            };
            let mut a = vec![act(R::TabMove(l::TabMove {
                target: Some(target.clone()),
                ..Default::default()
            }))];
            if follow {
                a.push(act(R::ClientSwitch(Box::new(l::ClientSwitch {
                    target: Some(target),
                    ..Default::default()
                }))));
            }
            let key = s.name.chars().next().map(|c| c.to_string()).unwrap_or_default();
            entry(&s.name, &key, Action::Sequence(a))
        })
        .collect();
    let title = if follow { " bring window to " } else { " move window to " };
    Some((title.to_string(), entries))
}

pub fn register(registry: &mut ordos_sessions::registry::Registry) {
    registry.handler_menus.push(("reorder-window", reorder_folder));
    registry.handler_menus.push(("move-window", |core| send_folder(core, false)));
    registry.handler_menus.push(("bring-to-session", |core| send_folder(core, true)));
    for h in HANDLERS {
        registry.handler(Handler { ..*h });
    }
}
