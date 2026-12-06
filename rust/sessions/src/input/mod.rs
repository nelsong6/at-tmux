//! A pane's output (S2): input.c's parser of what programs write (VT, OSC, DCS, sixel,
//! the at-protocol in band), and input-keys.c's encoding of keys and mouse for a program.

pub mod keys;

#[derive(Default)]
pub struct InputParser {}

impl InputParser {
    pub fn parse(core: &mut crate::Core, pane: crate::ids::PaneId, bytes: &[u8]) {
        todo!("S2: input_parse_buffer")
    }
}
