//! Pictures a program places in its pane (image.c, image-sixel.c, image-kitty.c,
//! image-placeholder.c): part of the screen, carried with it by the move.

pub mod placeholder;

pub use placeholder::placeholder_cell;
