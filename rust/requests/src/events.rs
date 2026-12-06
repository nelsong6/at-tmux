//! The events tools subscribe to, built where the core reports a change (server-tool.c's
//! server_tool_notify and the listeners after it), and sent to every subscription of their
//! kind, each with its id.

use crate::seams;
use crate::subs::Sub;
use at_language::event::Event as E;
use at_language::{EventKind as K, PaneId as LPane, SessionId as LSession, TabId as LTab};
use ordos_sessions::events::Event;
use ordos_sessions::ids::*;
use ordos_sessions::Core;
use prost::Message;

fn now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs() as i64)
}

fn pane(p: PaneId) -> Option<LPane> {
    Some(LPane { id: p.0 })
}
fn tab(t: TabId) -> Option<LTab> {
    Some(LTab { id: t.0 })
}
fn session(s: SessionId) -> Option<LSession> {
    Some(LSession { id: s.0 })
}

/// One event to one subscription (server_tool_send_event).
fn send(core: &mut Core, sub: &Sub, ev: at_language::Event) {
    if seams::client_dead(core, sub.c) {
        return;
    }
    let bytes = crate::tool::frame(sub.id, at_language::from_sessions::Message::Event(ev));
    if !seams::send(core, sub.c, seams::MSG_LANGUAGE_EVENT, &bytes) {
        let name = seams::client_name(core, sub.c);
        seams::log_debug(&format!("{name}: event not sent"));
    }
}

/// An event to every subscription of its kind, each with its id (server_tool_emit).
pub fn emit(core: &mut Core, kind: K, event: E) {
    let subs: Vec<Sub> = seams::state(core)
        .subs
        .list
        .iter()
        .filter(|s| s.wants(kind))
        .cloned()
        .collect();
    let ev = at_language::Event { event: Some(event) };
    for sub in subs {
        send(core, &sub, ev.clone());
    }
}

fn wants(core: &Core, kind: K) -> bool {
    seams::state(core).subs.wants(kind)
}

/// A new subscription is first sent the kept errors and environment changes numbered after
/// the numbers it gives (or all of them); the server's one thread means no live one comes
/// between these and the next, so none is missed or sent twice (server_tool_replay).
pub fn replay(core: &mut Core, sub: &Sub, m: &at_language::Subscribe) {
    for (errors, after) in [(true, m.errors_after), (false, m.environment_after)] {
        let st = seams::state(core);
        let kept = if errors { &st.errors } else { &st.env_changes };
        if !sub.wants(kept.kind) {
            continue;
        }
        let events: Vec<at_language::Event> = kept
            .after(after)
            .filter_map(|(_, bytes)| kept.event(bytes))
            .collect();
        for ev in events {
            send(core, sub, ev);
        }
    }
}

/// The number of the world's last environment change (0 before any), which every program
/// the world starts is given as ORDOS_ENVIRONMENT, so it can subscribe from exactly the
/// environment it started with (server_tool_environment_number).
pub fn environment_number(core: &Core) -> u64 {
    seams::state(core).env_changes.next - 1
}

/// What the core reports, as the events its subscribers get.
pub fn listen(core: &mut Core, event: &Event) {
    match event {
        Event::Notification {
            name,
            client,
            session,
            tab,
            pane,
            text,
        } => notify(core, name, *client, *session, *tab, *pane, text.as_deref()),
        Event::PaneGone(p) => {
            if !seams::handing_over(core) && wants(core, K::EventPaneClosed) {
                emit(
                    core,
                    K::EventPaneClosed,
                    E::PaneClosed(at_language::PaneClosed { pane: pane(*p) }),
                );
            }
        }
        Event::TabClosed(t) => {
            if !seams::handing_over(core) && wants(core, K::EventTabClosed) {
                emit(
                    core,
                    K::EventTabClosed,
                    E::TabClosed(at_language::TabClosed { tab: tab(*t) }),
                );
            }
        }
        Event::ChannelSignalled { channel } => {
            if wants(core, K::EventChannelSignalled) {
                emit(
                    core,
                    K::EventChannelSignalled,
                    E::ChannelSignalled(at_language::ChannelSignalled {
                        channel: channel.clone(),
                    }),
                );
            }
        }
        Event::ErrorLogged { text, fields } => error_logged(core, text, fields),
        Event::EnvironmentChanged {
            session,
            name,
            value,
        } => environment_changed(core, *session, name, value.as_deref()),
        Event::OptionChanged { name, place } => {
            if seams::handing_over(core) || !wants(core, K::EventOptionChanged) {
                return;
            }
            let Some((scope, target, value)) = seams::option_changed(core, place, name) else {
                return;
            };
            emit(
                core,
                K::EventOptionChanged,
                E::OptionChanged(at_language::OptionChanged {
                    scope: scope as i32,
                    target,
                    name: name.clone(),
                    value: Some(value),
                }),
            );
        }
        Event::ClientLost(c) => crate::tool::lost(core, *c),
        Event::LoopPass => crate::tool::loop_pass(core),
        _ => {}
    }
}

/// A change notify.c reports, as the event its subscribers get (server_tool_notify).
fn notify(
    core: &mut Core,
    name: &str,
    client: Option<ClientId>,
    s: Option<SessionId>,
    t: Option<TabId>,
    p: Option<PaneId>,
    text: Option<&str>,
) {
    if seams::state(core).subs.list.is_empty() {
        return;
    }
    let client_id = || {
        Some(at_language::ClientId {
            name: text.unwrap_or("").to_string(),
        })
    };
    match (name, client, s, t, p) {
        ("pane-died" | "pane-exited", _, _, _, Some(p)) => {
            if wants(core, K::EventPaneExited) {
                pane_exited(core, p);
            }
        }
        ("tab-linked", _, Some(s), Some(t), _) => {
            if wants(core, K::EventTabAdded) {
                emit(
                    core,
                    K::EventTabAdded,
                    E::TabAdded(at_language::TabAdded {
                        tab: tab(t),
                        session: session(s),
                    }),
                );
            }
        }
        ("window-renamed", _, _, Some(t), _) => {
            if wants(core, K::EventTabRenamed) {
                let name = seams::tab_name(core, t).unwrap_or_default();
                emit(
                    core,
                    K::EventTabRenamed,
                    E::TabRenamed(at_language::TabRenamed { tab: tab(t), name }),
                );
            }
        }
        ("session-created", _, Some(s), _, _) => {
            if wants(core, K::EventSessionAdded) {
                emit(
                    core,
                    K::EventSessionAdded,
                    E::SessionAdded(at_language::SessionAdded {
                        session: session(s),
                    }),
                );
            }
        }
        ("session-closed", _, Some(s), _, _) => {
            if wants(core, K::EventSessionClosed) {
                emit(
                    core,
                    K::EventSessionClosed,
                    E::SessionClosed(at_language::SessionClosed {
                        session: session(s),
                    }),
                );
            }
        }
        ("client-attached", Some(c), _, _, _) => {
            if wants(core, K::EventClientAttached) {
                let s = seams::client_session(core, c).and_then(session);
                emit(
                    core,
                    K::EventClientAttached,
                    E::ClientAttached(at_language::ClientAttached {
                        client: client_id(),
                        session: s,
                    }),
                );
            }
        }
        ("client-detached", Some(_), _, _, _) => {
            if wants(core, K::EventClientDetached) {
                emit(
                    core,
                    K::EventClientDetached,
                    E::ClientDetached(at_language::ClientDetached {
                        client: client_id(),
                    }),
                );
            }
        }
        _ => {}
    }
}

/// A pane's program has exited: its status, or the signal that ended it
/// (server_tool_pane_exited).
fn pane_exited(core: &mut Core, p: PaneId) {
    let mut m = at_language::PaneExited {
        pane: pane(p),
        ..Default::default()
    };
    if let Some((status, signal)) = seams::pane_exit(core, p) {
        match signal {
            Some(signal) => m.signal = signal,
            None => m.status = status,
        }
    }
    emit(core, K::EventPaneExited, E::PaneExited(m));
}

/// The sessions role wrote an error line to its log: its message and fields as the line has
/// them. Every error is numbered and kept, wanted now or not (server_tool_error_logged).
fn error_logged(core: &mut Core, text: &str, fields: &[(String, String)]) {
    let st = seams::state_mut(core);
    let m = at_language::ErrorLogged {
        message: text.to_string(),
        fields: fields
            .iter()
            .map(|(key, value)| at_language::LogField {
                key: key.clone(),
                value: value.clone(),
            })
            .collect(),
        time: now(),
        number: st.errors.take_number(),
    };
    st.errors.keep(m.number, m.encode_to_vec());
    if wants(core, K::EventErrorLogged) {
        emit(core, K::EventErrorLogged, E::ErrorLogged(m));
    }
}

/// What a program starts with changed in the global environment (no session) or a
/// session's: the new value, or None for none. Every change is numbered, kept and logged,
/// wanted now or not; each role decides for itself what it means (kb
/// ordos-environment-changed-event; server_tool_environment_changed).
fn environment_changed(core: &mut Core, s: Option<SessionId>, name: &str, value: Option<&str>) {
    let st = seams::state_mut(core);
    let m = at_language::EnvironmentChanged {
        name: name.to_string(),
        value: value.map(str::to_string),
        session: s.and_then(session),
        number: st.env_changes.take_number(),
        time: now(),
    };
    st.env_changes.keep(m.number, m.encode_to_vec());

    let number = m.number.to_string();
    let session = s.map(|s| format!("${}", s.0));
    seams::log_event(
        "environment changed",
        &[
            ("name", Some(name)),
            ("session", session.as_deref()),
            ("removed", value.is_none().then_some("yes")),
            ("number", Some(&number)),
        ],
    );
    if wants(core, K::EventEnvironmentChanged) {
        emit(core, K::EventEnvironmentChanged, E::EnvironmentChanged(m));
    }
}

/// This server took over from another build, or its move onto another failed and it carries
/// on (server_tool_moved, server_tool_move_failed).
pub fn moved(core: &mut Core, failed: Option<&str>) {
    if !wants(core, K::EventMoved) {
        return;
    }
    emit(
        core,
        K::EventMoved,
        E::Moved(at_language::Moved {
            role: at_language::Role::Sessions as i32,
            version: seams::version(),
            failed: failed.unwrap_or("").to_string(),
        }),
    );
}

/// Moving, to the subscriptions of one process's connections only: the role it is for (the
/// move). How many got it comes back (requests_tell_moving).
pub fn tell_moving(core: &mut Core, pid: u32, moving: &at_language::Moving) -> u32 {
    let subs: Vec<Sub> = seams::state(core)
        .subs
        .list
        .iter()
        .filter(|s| s.wants(K::EventMoving))
        .cloned()
        .collect();
    let ev = at_language::Event {
        event: Some(E::Moving(moving.clone())),
    };
    let mut sent = 0;
    for sub in subs {
        if seams::client_dead(core, sub.c) || seams::client_pid(core, sub.c) != i64::from(pid) {
            continue;
        }
        let bytes = crate::tool::frame(sub.id, at_language::from_sessions::Message::Event(ev.clone()));
        if seams::send(core, sub.c, seams::MSG_LANGUAGE_EVENT, &bytes) {
            sent += 1;
        }
    }
    sent
}
