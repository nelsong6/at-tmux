//! A pane's parser carried by the move (input_upgrade_save, input_upgrade_restore): the cell
//! it writes with, what DECSC saved, and any sequence it is part way through, so the next
//! byte the new server reads continues it. The bytes are the C build's, field for field (the
//! cutover's v5 bridge reads what the live release wrote).

use super::{End, InputCell, InputParser, State, Utf8};
use crate::restore::handover::{Reader, Writer};
use crate::screen::Cell;

/// The hyperlinks of the screen the parser writes (wp->base.hyperlinks): a link's URI and
/// internal id by number, and the number of one put back.
pub trait Links {
    fn get(&self, link: u32) -> Option<(String, Option<String>)>;
    fn put(&mut self, uri: &str, internal_id: Option<&str>) -> u32;
}

/// upw_utf8.
fn put_utf8(w: &mut Writer, data: &[u8], width: u8) {
    w.data(data);
    w.u32(width as u32);
}

/// upw_cell: the character, attributes, flags, colours and link (as URI and internal id).
fn put_cell(w: &mut Writer, links: &dyn Links, gc: &Cell) {
    let mut buf = [0u8; 4];
    let data: &[u8] = match char::from_u32(gc.data) {
        Some(c) => c.encode_utf8(&mut buf).as_bytes(),
        None => b" ",
    };
    put_utf8(w, data, gc.width);
    w.u32(gc.attr as u32);
    w.u32(gc.flags as u32);
    w.u32(gc.fg as u32);
    w.u32(gc.bg as u32);
    w.u32(gc.us as u32);
    match (gc.link != 0).then(|| links.get(gc.link)).flatten() {
        Some((uri, id)) => {
            w.str(Some(&uri));
            w.str(id.as_deref());
        }
        None => {
            w.str(None);
            w.str(None);
        }
    }
}

/// input_upgrade_save_cell.
fn put_input_cell(w: &mut Writer, links: &dyn Links, ic: &InputCell) {
    put_cell(w, links, &ic.cell);
    w.u32(ic.set);
    w.u32(ic.g0set);
    w.u32(ic.g1set);
}

/// upr_utf8: at most 32 bytes (UTF8_SIZE) and a width.
fn get_utf8(r: &mut Reader<'_>) -> Result<(Vec<u8>, u8), String> {
    let data = r.data()?;
    if data.len() > 32 {
        return Err(format!("a UTF-8 character of {} bytes", data.len()));
    }
    let width = r.u32()? as u8;
    Ok((data, width))
}

/// upr_cell.
fn get_cell(r: &mut Reader<'_>, links: &mut dyn Links) -> Result<Cell, String> {
    let (data, width) = get_utf8(r)?;
    let c = std::str::from_utf8(&data).ok().and_then(|s| s.chars().next());
    let attr = r.u32()? as u16;
    let flags = r.u32()? as u8;
    let fg = r.u32()? as i32;
    let bg = r.u32()? as i32;
    let us = r.u32()? as i32;
    let uri = r.str()?;
    let id = r.str()?;
    let link = match uri {
        Some(uri) => links.put(&uri, id.as_deref()),
        None => 0,
    };
    Ok(Cell { data: c.map_or(b' ' as u32, |c| c as u32), width, attr, flags, fg, bg, us, link })
}

fn get_input_cell(r: &mut Reader<'_>, links: &mut dyn Links) -> Result<InputCell, String> {
    Ok(InputCell { cell: get_cell(r, links)?, set: r.u32()?, g0set: r.u32()?, g1set: r.u32()? })
}

/// A UTF-8 character as the stream holds it: its expected size's bytes, the rest zero.
fn utf8_from(data: &[u8], width: u8, reading: bool) -> Utf8 {
    if data.len() > 4 {
        return Utf8::default();
    }
    let mut u = Utf8 { size: data.len() as u8, width, ..Utf8::default() };
    u.data[..data.len()].copy_from_slice(data);
    // A character part way through has as many bytes as aren't zero (a continuation never
    // is); input.c restored it as complete and ended the server on the next byte.
    u.have = if reading {
        data.iter().take_while(|&&b| b != 0).count() as u8
    } else {
        u.size
    };
    u
}

impl InputParser {
    /// input_upgrade_save.
    pub fn handover_save(&self, w: &mut Writer, links: &dyn Links) {
        let mut o = Writer { bytes: Vec::new() };
        put_input_cell(&mut o, links, &self.cell);
        put_input_cell(&mut o, links, &self.old_cell);
        o.u32(self.old_cx);
        o.u32(self.old_cy);
        o.u32(self.old_mode);
        o.data(&self.interm);
        o.data(&self.param);
        o.data(&self.input);
        o.u32(self.input_end as u32);
        put_utf8(&mut o, &self.utf8data.data[..self.utf8data.size as usize], self.utf8data.width);
        o.u32(self.utf8started as u32);
        o.u32(self.ch as u32);
        put_utf8(&mut o, self.last.bytes(), self.last.width);
        o.str(Some(self.state.name()));
        o.u32(self.flags);

        // upw_obj: the object's length, then the object.
        w.u32(o.bytes.len() as u32);
        w.bytes.extend_from_slice(&o.bytes);
    }

    /// input_upgrade_restore: a parser saved by [`InputParser::handover_save`] (or the C
    /// build's input_upgrade_save). An unknown state name is ground.
    pub fn handover_restore(&mut self, r: &mut Reader<'_>, links: &mut dyn Links) -> Result<(), String> {
        // upr_obj: the object is read on its own, past its end as zeroes.
        let n = r.u32()? as usize;
        let left = r.bytes.len().saturating_sub(r.at);
        if n > left {
            return Err(format!("the input parser's object is {n} bytes, {left} left"));
        }
        let mut o = Reader { bytes: &r.bytes[r.at..r.at + n], at: 0 };
        r.at += n;

        self.cell = get_input_cell(&mut o, links)?;
        self.old_cell = get_input_cell(&mut o, links)?;
        self.old_cx = o.u32()?;
        self.old_cy = o.u32()?;
        self.old_mode = o.u32()?;

        let interm = o.data()?;
        if interm.len() > super::INTERM_SIZE {
            return Err(format!("an intermediate of {} bytes", interm.len()));
        }
        self.interm = interm;
        let param = o.data()?;
        if param.len() > super::PARAM_SIZE {
            return Err(format!("parameters of {} bytes", param.len()));
        }
        self.param = param;
        let input = o.data()?;
        if input.len() + 1 > self.input_space {
            self.input_space = input.len() + 1;
        }
        self.input = input;
        self.input_end = if o.u32()? == End::Bel as u32 { End::Bel } else { End::St };

        let (data, width) = get_utf8(&mut o)?;
        self.utf8data = utf8_from(&data, width, true);
        self.utf8started = o.u32()? != 0;
        self.ch = o.u32()? as u8;
        let (data, width) = get_utf8(&mut o)?;
        self.last = utf8_from(&data, width, false);

        let name = o.str()?;
        self.state = name.as_deref().and_then(State::from_name).unwrap_or(State::Ground);
        self.flags = o.u32()?;
        Ok(())
    }
}
