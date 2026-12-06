//! Typed answers (answer.c, interfaces.md 3.6): what a command fills when a tool asked.

pub use at_language::Answer;

/// requests registers the sink that turns answers into the language's Answer frames.
pub trait AnswerSink {
    fn answer(&mut self, request_id: u64, answer: Answer);
}
