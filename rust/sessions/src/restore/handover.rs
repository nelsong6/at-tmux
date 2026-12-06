//! The hand-over's encoding and the part interface (handover.h, interfaces.md 4.2).

pub struct Writer {
    pub bytes: Vec<u8>,
}
pub struct Reader<'a> {
    pub bytes: &'a [u8],
    pub at: usize,
}

impl Writer {
    pub fn u32(&mut self, v: u32) {
        todo!("S10: upw_u32, byte for byte")
    }
    pub fn u64(&mut self, v: u64) {
        todo!("S10")
    }
    pub fn str(&mut self, v: Option<&str>) {
        todo!("S10")
    }
    pub fn data(&mut self, v: &[u8]) {
        todo!("S10")
    }
}

impl Reader<'_> {
    pub fn u32(&mut self) -> Result<u32, String> {
        todo!("S10: upr_u32")
    }
    pub fn u64(&mut self) -> Result<u64, String> {
        todo!("S10")
    }
    pub fn str(&mut self) -> Result<Option<String>, String> {
        todo!("S10")
    }
    pub fn data(&mut self) -> Result<Vec<u8>, String> {
        todo!("S10")
    }
}

/// One piece's share of the move (struct handover_part).
pub trait HandoverPart {
    fn name(&self) -> &'static str;
    fn version(&self) -> u32;
    fn oldest(&self) -> u32;
    fn may_start_empty(&self) -> bool {
        false
    }
    fn busy(&self, core: &crate::Core) -> Option<String> {
        None
    }
    /// Before the new build starts (the old build).
    fn prepare(&mut self, core: &mut crate::Core) -> Result<(), String> {
        Ok(())
    }
    /// Stop taking input (the old build).
    fn quiesce(&mut self, core: &mut crate::Core) -> Result<(), String> {
        Ok(())
    }
    /// The move failed: tell whoever waits.
    fn failed(&mut self, core: &mut crate::Core, cause: &str) {}
    fn save(&mut self, core: &mut crate::Core, w: &mut Writer) -> Result<(), String>;
    fn restore(&mut self, core: &mut crate::Core, r: &mut Reader<'_>, version: u32) -> Result<(), String>;
    fn adopt(&mut self, core: &mut crate::Core) -> Result<(), String> {
        Ok(())
    }
    fn start(&mut self, core: &mut crate::Core) {}
    fn moved(&mut self, core: &mut crate::Core) {}
    fn resume(&mut self, core: &mut crate::Core) {}
}
