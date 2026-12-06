//! Typed answers (answer.c, interfaces.md 3.6): what a command fills when a tool asked.

pub use at_language::Answer;

// requests registers the sink (Registry.answer_sink) that turns answers into the language's
// Answer frames.
