//! The numbers everything is named by: session `$N`, tab `@N`, pane `%N`, client N (from 0 as
//! clients connect, carried by the move), image N. Printed as tmux prints them.

use std::fmt;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct SessionId(pub u32);
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct TabId(pub u32);
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct PaneId(pub u32);
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct ClientId(pub u32);
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct ImageId(pub u32);

impl fmt::Display for SessionId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "${}", self.0)
    }
}
impl fmt::Display for TabId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "@{}", self.0)
    }
}
impl fmt::Display for PaneId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "%{}", self.0)
    }
}

/// The next numbers to give out; the move carries them (sessions' part).
#[derive(Clone, Debug, Default)]
pub struct NextIds {
    pub session: u32,
    pub tab: u32,
    pub pane: u32,
    pub client: u32,
    pub image: u32,
}

/// What an input the platform delivers belongs to (its SourceId): one numbering for every
/// area, the kind in the top byte, a sub-kind (a timer's owner) in the next, the number in the
/// low 32 bits. S6's loop decodes it and calls the owner (objects::pane::output,
/// objects::job::output and died, the owner's timer).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Source {
    Pane(PaneId),
    Job(u32),
    Client(ClientId),
    /// A timer: whose (a TimerKind constant its owner defines) and which.
    Timer {
        kind: u8,
        n: u32,
    },
}

impl Source {
    pub fn encode(self) -> u64 {
        let (tag, sub, n) = match self {
            Source::Pane(p) => (1u64, 0u64, p.0),
            Source::Job(j) => (2, 0, j),
            Source::Client(c) => (3, 0, c.0),
            Source::Timer { kind, n } => (4, kind as u64, n),
        };
        tag << 56 | sub << 32 | n as u64
    }

    pub fn decode(id: u64) -> Option<Source> {
        let n = id as u32;
        let sub = (id >> 32) as u8;
        match id >> 56 {
            1 => Some(Source::Pane(PaneId(n))),
            2 => Some(Source::Job(n)),
            3 => Some(Source::Client(ClientId(n))),
            4 => Some(Source::Timer { kind: sub, n }),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_source_round_trips() {
        for s in [
            Source::Pane(PaneId(7)),
            Source::Job(u32::MAX),
            Source::Client(ClientId(0)),
            Source::Timer { kind: 9, n: 3 },
        ] {
            assert_eq!(Source::decode(s.encode()), Some(s));
        }
        assert_eq!(Source::decode(0), None);
    }
}
