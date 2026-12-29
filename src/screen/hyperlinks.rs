//! OSC 8 hyperlinks (hyperlinks.c), described at
//! <https://gist.github.com/egmontkob/eb114294efbcd5adb1944c9f3cb5feda>.
//!
//! Each hyperlink and ID combination is given a number ("inner") which an extended grid cell
//! stores and which maps into its screen's set. Each URI has one inner number, one external ID
//! (which the core sends the terminal) and one internal ID (which the program in the pane sent).
//! Anonymous hyperlinks are each unique and not reused even for the same URI.
//!
//! A set may be shared (copy mode shares its pane's), and at most 5000 hyperlinks are kept
//! across every set, the oldest going first, so the sets live in one process-wide table and a
//! [`Hyperlinks`] is a counted handle to its set there.

use super::utf8::{stravis, VIS_CSTYLE, VIS_OCTAL};
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::{Mutex, MutexGuard, OnceLock};

const MAX_HYPERLINKS: usize = 5000;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hyperlink {
    pub uri: String,
    pub internal_id: String,
    pub external_id: String,
}

#[derive(Default)]
struct Set {
    next_inner: u32,
    by_inner: BTreeMap<u32, Hyperlink>,
    /// Named links by (internal ID, URI).
    by_uri: HashMap<(String, String), u32>,
    references: u32,
}

#[derive(Default)]
struct Table {
    next_set: u32,
    sets: HashMap<u32, Set>,
    /// Every set's links, oldest first.
    order: VecDeque<(u32, u32)>,
    next_external_id: u64,
}

fn table() -> MutexGuard<'static, Table> {
    static T: OnceLock<Mutex<Table>> = OnceLock::new();
    T.get_or_init(|| {
        Mutex::new(Table {
            next_external_id: 1,
            ..Default::default()
        })
    })
    .lock()
    .unwrap_or_else(|e| e.into_inner())
}

impl Table {
    fn clear_set(&mut self, set: u32) {
        self.order.retain(|(s, _)| *s != set);
        if let Some(s) = self.sets.get_mut(&set) {
            s.by_inner.clear();
            s.by_uri.clear();
        }
    }

    fn remove(&mut self, set: u32, inner: u32) {
        if let Some(pos) = self.order.iter().position(|e| *e == (set, inner)) {
            self.order.remove(pos);
        }
        if let Some(s) = self.sets.get_mut(&set) {
            if let Some(h) = s.by_inner.remove(&inner) {
                if !h.internal_id.is_empty() {
                    s.by_uri.remove(&(h.internal_id, h.uri));
                }
            }
        }
    }
}

/// A screen's set of hyperlinks (struct hyperlinks): dropping the last handle frees it.
#[derive(Debug, PartialEq, Eq)]
pub struct Hyperlinks(u32);

impl Hyperlinks {
    /// A new, empty set (hyperlinks_init).
    pub fn new() -> Self {
        let mut t = table();
        let id = t.next_set;
        t.next_set = t.next_set.wrapping_add(1);
        t.sets.insert(
            id,
            Set {
                next_inner: 1,
                references: 1,
                ..Default::default()
            },
        );
        Hyperlinks(id)
    }

    /// Another handle to the same set (hyperlinks_copy).
    pub fn share(&self) -> Self {
        let mut t = table();
        if let Some(s) = t.sets.get_mut(&self.0) {
            s.references += 1;
        }
        Hyperlinks(self.0)
    }

    /// Stores a hyperlink, or finds the one a named link already has; its inner number
    /// (hyperlinks_put).
    pub fn put(&self, uri: &str, internal_id: Option<&str>) -> u32 {
        let internal_in = internal_id.unwrap_or("");
        let uri = stravis(uri, VIS_OCTAL | VIS_CSTYLE);
        let internal_id = stravis(internal_in, VIS_OCTAL | VIS_CSTYLE);

        let mut t = table();
        if !internal_in.is_empty() {
            if let Some(s) = t.sets.get(&self.0) {
                if let Some(inner) = s.by_uri.get(&(internal_id.clone(), uri.clone())) {
                    return *inner;
                }
            }
        }
        let external_id = format!("tmux{:X}", t.next_external_id);
        t.next_external_id += 1;
        let Some(s) = t.sets.get_mut(&self.0) else {
            return 0;
        };
        let inner = s.next_inner;
        s.next_inner = s.next_inner.wrapping_add(1);
        if !internal_id.is_empty() {
            s.by_uri.insert((internal_id.clone(), uri.clone()), inner);
        }
        s.by_inner.insert(
            inner,
            Hyperlink {
                uri,
                internal_id,
                external_id,
            },
        );
        t.order.push_back((self.0, inner));
        if t.order.len() == MAX_HYPERLINKS {
            let (set, first) = t.order[0];
            t.remove(set, first);
        }
        inner
    }

    /// The hyperlink an inner number names (hyperlinks_get).
    pub fn get(&self, inner: u32) -> Option<Hyperlink> {
        table().sets.get(&self.0)?.by_inner.get(&inner).cloned()
    }

    /// Frees every hyperlink in the set, keeping the set (hyperlinks_reset).
    pub fn reset(&self) {
        let mut t = table();
        t.clear_set(self.0);
    }
}

impl Default for Hyperlinks {
    fn default() -> Self {
        Self::new()
    }
}

impl Drop for Hyperlinks {
    /// hyperlinks_free.
    fn drop(&mut self) {
        let mut t = table();
        let last = match t.sets.get_mut(&self.0) {
            Some(s) => {
                s.references -= 1;
                s.references == 0
            }
            None => false,
        };
        if last {
            t.clear_set(self.0);
            t.sets.remove(&self.0);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn named_links_are_reused_and_anonymous_are_not() {
        let hl = Hyperlinks::new();
        let a = hl.put("https://example.com", Some("x"));
        let b = hl.put("https://example.com", Some("x"));
        let c = hl.put("https://example.com", None);
        let d = hl.put("https://example.com", None);
        assert_eq!(a, b);
        assert_ne!(c, d);
        let h = hl.get(a).unwrap();
        assert_eq!(h.uri, "https://example.com");
        assert_eq!(h.internal_id, "x");
        assert!(h.external_id.starts_with("tmux"));
        assert_eq!(hl.get(999), None);
    }

    #[test]
    fn shared_sets_live_until_the_last_handle() {
        let hl = Hyperlinks::new();
        let a = hl.put("u", Some("i"));
        let copy = hl.share();
        drop(hl);
        assert_eq!(copy.get(a).unwrap().uri, "u");
        copy.reset();
        assert_eq!(copy.get(a), None);
    }

    #[test]
    fn uri_is_made_visible() {
        let hl = Hyperlinks::new();
        // VIS_OCTAL|VIS_CSTYLE without VIS_NL keeps a newline as it is.
        let a = hl.put("a\x01b\nc", None);
        assert_eq!(hl.get(a).unwrap().uri, "a\\001b\nc");
    }
}
