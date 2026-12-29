//! Each piece's own world-wide state, by its type (R1, R2, R3, R5): a piece's handlers and
//! listeners are plain functions, so they reach what the piece keeps here, with no globals.
//! A piece sets its state in its register; per-client state is S6's Client::parts.

use std::any::{Any, TypeId};
use std::collections::HashMap;

#[derive(Default)]
pub struct Pieces {
    map: HashMap<TypeId, Box<dyn Any>>,
}

impl crate::Core {
    /// The piece state of type `T`, if set.
    pub fn piece<T: 'static>(&self) -> Option<&T> {
        self.pieces
            .map
            .get(&TypeId::of::<T>())
            .and_then(|b| b.downcast_ref())
    }

    pub fn piece_mut<T: 'static>(&mut self) -> Option<&mut T> {
        self.pieces
            .map
            .get_mut(&TypeId::of::<T>())
            .and_then(|b| b.downcast_mut())
    }

    /// The piece state of type `T`, made from its Default the first time.
    pub fn piece_or_default<T: Default + 'static>(&mut self) -> &mut T {
        self.pieces
            .map
            .entry(TypeId::of::<T>())
            .or_insert_with(|| Box::new(T::default()))
            .downcast_mut()
            .expect("a piece's state is of its own type")
    }

    pub fn set_piece<T: 'static>(&mut self, state: T) {
        self.pieces.map.insert(TypeId::of::<T>(), Box::new(state));
    }
}

#[cfg(test)]
mod tests {
    #[derive(Default, PartialEq, Debug)]
    struct Roles(u32);

    #[test]
    fn a_piece_reaches_its_own_state() {
        let mut core = crate::Core::new(ordos_platform::reactor::Reactor::new());
        assert!(core.piece::<Roles>().is_none());
        core.piece_or_default::<Roles>().0 += 2;
        core.piece_mut::<Roles>().unwrap().0 += 1;
        assert_eq!(core.piece::<Roles>(), Some(&Roles(3)));
        core.set_piece(Roles(9));
        assert_eq!(core.piece::<Roles>(), Some(&Roles(9)));
    }
}
