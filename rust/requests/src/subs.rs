//! Tools' subscriptions (server-tool.c's tool_sub): each by the id of the request that made it,
//! with the event kinds it asked for as bits (1 << EventKind).

use ordos_sessions::ids::ClientId;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sub {
    pub c: ClientId,
    pub id: u32,
    pub kinds: u32,
}

impl Sub {
    pub fn wants(&self, kind: at_language::EventKind) -> bool {
        self.kinds & bit(kind) != 0
    }
}

pub fn bit(kind: at_language::EventKind) -> u32 {
    1u32 << (kind as u32)
}

/// The kinds a Subscribe asks for: no kinds asks for every kind; a kind past 31 is none
/// (server_tool_subscribe).
pub fn kinds(events: &[i32]) -> u32 {
    if events.is_empty() {
        return !0;
    }
    events
        .iter()
        .filter(|k| (**k as u32) < 32)
        .fold(0, |m, k| m | 1u32 << (*k as u32))
}

#[derive(Default)]
pub struct Subs {
    pub list: Vec<Sub>,
}

impl Subs {
    pub fn subscribe(&mut self, c: ClientId, id: u32, events: &[i32]) -> Sub {
        let sub = Sub {
            c,
            id,
            kinds: kinds(events),
        };
        self.list.push(sub.clone());
        sub
    }

    /// Ends a client's subscription by its id; false if it has none of that id.
    pub fn unsubscribe(&mut self, c: ClientId, id: u32) -> bool {
        match self.list.iter().position(|s| s.c == c && s.id == id) {
            Some(at) => {
                self.list.remove(at);
                true
            }
            None => false,
        }
    }

    /// Whether any tool wants this kind of event (server_tool_wants).
    pub fn wants(&self, kind: at_language::EventKind) -> bool {
        self.list.iter().any(|s| s.wants(kind))
    }

    /// A client's subscriptions end (its connection went).
    pub fn drop_client(&mut self, c: ClientId) {
        self.list.retain(|s| s.c != c);
    }

    pub fn of(&self, c: ClientId) -> impl Iterator<Item = &Sub> {
        self.list.iter().filter(move |s| s.c == c)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use at_language::EventKind as K;

    #[test]
    fn kinds_are_bits_and_none_is_all() {
        assert_eq!(kinds(&[]), !0);
        assert_eq!(kinds(&[K::EventTabAdded as i32, K::EventMoved as i32]), 1 << 2 | 1 << 11);
        assert_eq!(kinds(&[40, -1]), 0);
    }

    #[test]
    fn subscribe_wants_and_unsubscribe() {
        let mut s = Subs::default();
        s.subscribe(ClientId(1), 5, &[K::EventPaneClosed as i32]);
        s.subscribe(ClientId(2), 5, &[]);
        assert!(s.wants(K::EventMoving));
        assert!(!s.unsubscribe(ClientId(1), 6));
        assert!(s.unsubscribe(ClientId(2), 5));
        assert!(!s.wants(K::EventMoving));
        assert!(s.wants(K::EventPaneClosed));
        s.drop_client(ClientId(1));
        assert!(s.list.is_empty());
    }
}
