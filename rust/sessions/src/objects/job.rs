//! Jobs (job.c): programs the server runs outside panes, in a job of their own.

use crate::core::Core;

#[derive(Default)]
pub struct Jobs {}

pub fn resident_flush(core: &mut Core, job: u32) {
    todo!("S3: job_resident_flush")
}
