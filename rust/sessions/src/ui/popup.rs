//! Popups (popup.c) and the program provider residents register (popup.h, 3.8).

pub trait PopupProvider {
    fn program(&mut self, words: &[String]) -> Option<u64>;
}
