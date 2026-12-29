//! A pane's parser carried by the move (input_upgrade_save, input_upgrade_restore): the cell
//! it writes with, what DECSC saved, and any sequence it is part way through, so the next
//! byte the new server reads continues it. The bytes are the C build's, field for field (the
//! cutover's v5 bridge reads what the live release wrote), through screen::wire.

use super::{End, InputCell, InputParser, State};
use crate::screen::hyperlinks::Hyperlinks;
use crate::screen::wire::{R, W};

/// input_upgrade_save_cell.
fn put_input_cell(w: &mut W, hl: Option<&Hyperlinks>, ic: &InputCell) {
    w.cell(hl, &ic.cell);
    w.u32(ic.set);
    w.u32(ic.g0set);
    w.u32(ic.g1set);
}

/// input_upgrade_restore_cell.
fn get_input_cell(r: &mut R<'_>, hl: Option<&Hyperlinks>) -> InputCell {
    InputCell {
        cell: r.cell(hl),
        set: r.u32(),
        g0set: r.u32(),
        g1set: r.u32(),
    }
}

impl InputParser {
    /// input_upgrade_save: the parser as one object, `hl` the pane's base screen's
    /// hyperlinks.
    pub fn handover_save(&self, w: &mut W, hl: Option<&Hyperlinks>) {
        let mut o = W::new();
        put_input_cell(&mut o, hl, &self.cell);
        put_input_cell(&mut o, hl, &self.old_cell);
        o.u32(self.old_cx);
        o.u32(self.old_cy);
        o.u32(self.old_mode);
        o.data(&self.interm);
        o.data(&self.param);
        o.data(&self.input);
        o.u32(self.input_end as u32);
        o.utf8(&self.utf8data);
        o.u32(self.utf8started as u32);
        o.u32(self.ch as u32);
        o.utf8(&self.last);
        o.str(Some(self.state.name()));
        o.u32(self.flags);
        w.obj(&o);
    }

    /// input_upgrade_restore: a parser saved by [`InputParser::handover_save`] or the C
    /// build. An unknown state name is ground; a field too long for its buffer marks the
    /// reader in error, as upr_* do.
    pub fn handover_restore(&mut self, r: &mut R<'_>, hl: Option<&Hyperlinks>) {
        let mut o = r.obj();
        self.cell = get_input_cell(&mut o, hl);
        self.old_cell = get_input_cell(&mut o, hl);
        self.old_cx = o.u32();
        self.old_cy = o.u32();
        self.old_mode = o.u32();

        let interm = o.data();
        if interm.len() > super::INTERM_SIZE {
            o.error = true;
        } else {
            self.interm = interm.to_vec();
        }
        let param = o.data();
        if param.len() > super::PARAM_SIZE {
            o.error = true;
        } else {
            self.param = param.to_vec();
        }
        let input = o.data();
        if input.len() + 1 > self.input_space {
            self.input_space = input.len() + 1;
        }
        self.input = input.to_vec();
        self.input_end = if o.u32() == End::Bel as u32 {
            End::Bel
        } else {
            End::St
        };

        self.utf8data = o.utf8();
        // A character part way through has the bytes that aren't zero (a continuation never
        // is); input.c restored it as complete and ended the server on its next byte.
        let have = self
            .utf8data
            .bytes()
            .iter()
            .take_while(|&&b| b != 0)
            .count();
        self.utf8data.have = have as u8;
        self.utf8started = o.u32() != 0;
        self.ch = o.u32() as u8;
        self.last = o.utf8();

        let name = o.str();
        self.state = name
            .as_deref()
            .and_then(State::from_name)
            .unwrap_or(State::Ground);
        self.flags = o.u32();
        if o.error {
            r.error = true;
        }
    }
}
