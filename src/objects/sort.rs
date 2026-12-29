//! Sorting the lists commands print and pickers show (sort.c): buffers, clients, sessions,
//! panes and winlinks by activity, creation, index, name, order or size, reversed or not.
//! `order` keeps the list's own order (reversed if asked).

use super::paste::PasteBuffer;
use crate::core::Core;
use crate::ids::*;
use std::cmp::Ordering;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Order {
    Activity,
    Creation,
    Index,
    Name,
    Order,
    Size,
    /// No sort at all.
    End,
}

#[derive(Clone, Debug)]
pub struct Criteria {
    pub order: Order,
    pub reversed: bool,
    /// The orders a picker steps through (sort_next_order), if any.
    pub order_seq: Vec<Order>,
}

impl Criteria {
    pub fn new(order: Order, reversed: bool) -> Self {
        Criteria {
            order,
            reversed,
            order_seq: Vec::new(),
        }
    }
}

/// sort_next_order: the next of the picker's orders, wrapping.
pub fn next_order(crit: &mut Criteria) {
    if crit.order_seq.is_empty() {
        return;
    }
    let i = match crit.order_seq.iter().position(|&o| o == crit.order) {
        None => 0,
        Some(i) if i + 1 >= crit.order_seq.len() => 0,
        Some(i) => i + 1,
    };
    crit.order = crit.order_seq[i];
}

/// sort_order_from_string: case ignored; `title` is name. End for anything else.
pub fn order_from_string(order: Option<&str>) -> Order {
    let Some(o) = order else { return Order::End };
    match o.to_ascii_lowercase().as_str() {
        "activity" => Order::Activity,
        "creation" => Order::Creation,
        "index" => Order::Index,
        "name" | "title" => Order::Name,
        "order" => Order::Order,
        "size" => Order::Size,
        _ => Order::End,
    }
}

/// sort_order_to_string.
pub fn order_to_string(order: Order) -> Option<&'static str> {
    Some(match order {
        Order::Activity => "activity",
        Order::Creation => "creation",
        Order::Index => "index",
        Order::Name => "name",
        Order::Order => "order",
        Order::Size => "size",
        Order::End => return None,
    })
}

/// sort_qsort: End leaves the list, Order reverses it if asked, the rest sort.
fn sort_by<T>(list: &mut [T], crit: &Criteria, cmp: impl Fn(&T, &T) -> Ordering) {
    match crit.order {
        Order::End => {}
        Order::Order => {
            if crit.reversed {
                list.reverse();
            }
        }
        _ => list.sort_by(|a, b| {
            let r = cmp(a, b);
            if crit.reversed {
                r.reverse()
            } else {
                r
            }
        }),
    }
}

fn bytes_cmp(a: &str, b: &str) -> Ordering {
    a.as_bytes().cmp(b.as_bytes())
}

/// The C compared int differences of unsigned fields: the sign of the wrapped difference.
fn diff_sign(a: u32, b: u32) -> Ordering {
    (a.wrapping_sub(b) as i32).cmp(&0)
}

/// sort_get_buffers: newest first before sorting.
pub fn buffers<'a>(core: &'a Core, crit: &Criteria) -> Vec<&'a PasteBuffer> {
    let mut l = core.buffers.walk();
    sort_by(&mut l, crit, |a, b| {
        let r = match crit.order {
            Order::Name => bytes_cmp(&a.name, &b.name),
            Order::Creation => diff_sign(a.order, b.order),
            Order::Size => diff_sign(a.data.len() as u32, b.data.len() as u32),
            _ => Ordering::Equal,
        };
        r.then_with(|| bytes_cmp(&a.name, &b.name))
    });
    l
}

/// sort_get_sessions: in name order before sorting; index is the sessions row's order.
pub fn sessions(core: &Core, crit: &Criteria) -> Vec<SessionId> {
    let mut l = super::session::by_name(core);
    sort_by(&mut l, crit, |a, b| {
        let (sa, sb) = (&core.sessions[a], &core.sessions[b]);
        let r = match crit.order {
            Order::Index => sa.order.cmp(&sb.order).then(sa.id.cmp(&sb.id)),
            Order::Creation => sa.created.cmp(&sb.created),
            Order::Activity => sb.activity.cmp(&sa.activity),
            Order::Name => bytes_cmp(&sa.name, &sb.name),
            _ => Ordering::Equal,
        };
        r.then_with(|| bytes_cmp(&sa.name, &sb.name))
    });
    l
}

fn pane_cmp(core: &Core, crit: &Criteria, a: &PaneId, b: &PaneId) -> Ordering {
    let (pa, pb) = (&core.panes[a], &core.panes[b]);
    let title = |p: &super::Pane| needs_title(p);
    let r = match crit.order {
        Order::Activity => diff_sign(pa.active_point, pb.active_point),
        Order::Creation => diff_sign(pa.id.0, pb.id.0),
        Order::Size => diff_sign(pa.sx.wrapping_mul(pa.sy), pb.sx.wrapping_mul(pb.sy)),
        Order::Index => {
            let ai = super::tab::pane_index(core, *a).unwrap_or(0);
            let bi = super::tab::pane_index(core, *b).unwrap_or(0);
            diff_sign(ai, bi)
        }
        Order::Name => bytes_cmp(&title(pa), &title(pb)),
        _ => Ordering::Equal,
    };
    r.then_with(|| bytes_cmp(&title(pa), &title(pb)))
}

/// The title of the screen a pane shows (its mode's, or its own).
fn needs_title(p: &super::Pane) -> String {
    super::needs::pane_screen_title(p)
}

/// sort_get_panes: every session's tabs' panes.
pub fn panes(core: &Core, crit: &Criteria) -> Vec<PaneId> {
    let mut l = Vec::new();
    for s in super::session::by_name(core) {
        for wl in core.sessions[&s].tabs.values() {
            if let Some(w) = core.tabs.get(&wl.tab) {
                l.extend(w.panes.iter().copied());
            }
        }
    }
    sort_by(&mut l, crit, |a, b| pane_cmp(core, crit, a, b));
    l
}

/// sort_get_panes_session. (The C walked a NULL tab here; this walks each winlink's.)
pub fn panes_session(core: &Core, s: SessionId, crit: &Criteria) -> Vec<PaneId> {
    let mut l = Vec::new();
    if let Some(sess) = core.sessions.get(&s) {
        for wl in sess.tabs.values() {
            if let Some(w) = core.tabs.get(&wl.tab) {
                l.extend(w.panes.iter().copied());
            }
        }
    }
    sort_by(&mut l, crit, |a, b| pane_cmp(core, crit, a, b));
    l
}

/// sort_get_panes_window.
pub fn panes_tab(core: &Core, t: TabId, crit: &Criteria) -> Vec<PaneId> {
    let mut l = core
        .tabs
        .get(&t)
        .map(|w| w.panes.clone())
        .unwrap_or_default();
    sort_by(&mut l, crit, |a, b| pane_cmp(core, crit, a, b));
    l
}

fn winlink_cmp(
    core: &Core,
    crit: &Criteria,
    a: &(SessionId, u32),
    b: &(SessionId, u32),
) -> Ordering {
    let wa = &core.tabs[&core.sessions[&a.0].tabs[&a.1].tab];
    let wb = &core.tabs[&core.sessions[&b.0].tabs[&b.1].tab];
    let r = match crit.order {
        Order::Index => (a.1 as i32).wrapping_sub(b.1 as i32).cmp(&0),
        Order::Creation => wb.created.cmp(&wa.created),
        Order::Activity => wb.activity.cmp(&wa.activity),
        Order::Name => bytes_cmp(&wa.name, &wb.name),
        Order::Size => diff_sign(wa.sx.wrapping_mul(wa.sy), wb.sx.wrapping_mul(wb.sy)),
        _ => Ordering::Equal,
    };
    r.then_with(|| bytes_cmp(&wa.name, &wb.name))
}

/// sort_would_window_tree_swap: whether two winlinks sort apart (never by index).
pub fn would_tree_swap(
    core: &Core,
    crit: &Criteria,
    a: (SessionId, u32),
    b: (SessionId, u32),
) -> bool {
    if crit.order == Order::Index {
        return false;
    }
    let r = winlink_cmp(core, crit, &a, &b);
    let r = if crit.reversed { r.reverse() } else { r };
    r != Ordering::Equal
}

/// sort_get_winlinks: every session's, in name then index order before sorting.
pub fn winlinks(core: &Core, crit: &Criteria) -> Vec<(SessionId, u32)> {
    let mut l = Vec::new();
    for s in super::session::by_name(core) {
        l.extend(core.sessions[&s].tabs.keys().map(|&i| (s, i)));
    }
    sort_by(&mut l, crit, |a, b| winlink_cmp(core, crit, a, b));
    l
}

/// sort_get_winlinks_session.
pub fn winlinks_session(core: &Core, s: SessionId, crit: &Criteria) -> Vec<(SessionId, u32)> {
    let mut l: Vec<(SessionId, u32)> = core
        .sessions
        .get(&s)
        .map_or_else(Vec::new, |x| x.tabs.keys().map(|&i| (s, i)).collect());
    sort_by(&mut l, crit, |a, b| winlink_cmp(core, crit, a, b));
    l
}

/// sort_get_clients: clients that have identified themselves (one not yet named is left
/// out: comparing its name ended the server, TMUX-233). The comparison is S6's
/// ([`super::needs::client_sort_key`]); this keeps sort.c's order rules.
pub fn clients(core: &Core, crit: &Criteria) -> Vec<ClientId> {
    let mut l = super::needs::identified_clients(core);
    sort_by(&mut l, crit, |a, b| {
        let (ka, kb) = (
            super::needs::client_sort_key(core, *a),
            super::needs::client_sort_key(core, *b),
        );
        let r = match crit.order {
            Order::Name => bytes_cmp(&ka.name, &kb.name),
            Order::Size => diff_sign(ka.sx, kb.sx).then_with(|| diff_sign(ka.sy, kb.sy)),
            Order::Creation => ka.created.cmp(&kb.created),
            Order::Activity => kb.activity.cmp(&ka.activity),
            _ => Ordering::Equal,
        };
        r.then_with(|| bytes_cmp(&ka.name, &kb.name))
    });
    l
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn orders_parse_and_print() {
        assert_eq!(order_from_string(Some("TITLE")), Order::Name);
        assert_eq!(order_from_string(Some("bogus")), Order::End);
        assert_eq!(order_from_string(None), Order::End);
        assert_eq!(order_to_string(Order::Size), Some("size"));
        assert_eq!(order_to_string(Order::End), None);
    }

    #[test]
    fn next_order_wraps() {
        let mut c = Criteria {
            order: Order::Name,
            reversed: false,
            order_seq: vec![Order::Index, Order::Name],
        };
        next_order(&mut c);
        assert_eq!(c.order, Order::Index);
        next_order(&mut c);
        assert_eq!(c.order, Order::Name);
        c.order = Order::Size;
        next_order(&mut c);
        assert_eq!(c.order, Order::Index);
    }

    #[test]
    fn order_keeps_or_reverses() {
        let mut v = vec![3, 1, 2];
        sort_by(&mut v, &Criteria::new(Order::Order, true), |a, b| a.cmp(b));
        assert_eq!(v, vec![2, 1, 3]);
        sort_by(&mut v, &Criteria::new(Order::End, true), |a, b| a.cmp(b));
        assert_eq!(v, vec![2, 1, 3]);
        sort_by(&mut v, &Criteria::new(Order::Name, true), |a, b| a.cmp(b));
        assert_eq!(v, vec![3, 2, 1]);
    }
}
