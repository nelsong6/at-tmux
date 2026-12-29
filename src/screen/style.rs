//! Styles (style.c): `fg=colour,bg=colour,bright,...` with the status line's extras (fill,
//! align, list, range, width, pad, the default stack).
//!
//! style_add, style_apply and the scrollbar style read an option's style through
//! options_string_to_style (S4); here they take that style, already read, so the screen
//! doesn't depend on options: `None` is an option that gives none.

use super::colour::{self, attr, attributes_fromstring, attributes_tostring, strtonum};
use super::grid::{Cell, DEFAULT_CELL};
use super::utf8::Utf8Data;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum StyleAlign {
    #[default]
    Default,
    Left,
    Centre,
    Right,
    AbsoluteCentre,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum StyleList {
    #[default]
    Off,
    On,
    Focus,
    LeftMarker,
    RightMarker,
    Collapse,
    FocusOnly,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum StyleRangeType {
    #[default]
    None,
    Left,
    Right,
    Pane,
    Window,
    Session,
    User,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum StyleDefaultType {
    #[default]
    Base,
    Push,
    Pop,
    Set,
}

/// A clickable range of a status line (struct style_range); `end` is not included.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct StyleRange {
    pub kind: StyleRangeType,
    pub argument: u32,
    pub string: String,
    pub start: u32,
    pub end: u32,
}

pub const STYLE_WIDTH_DEFAULT: i32 = -1;
pub const STYLE_PAD_DEFAULT: i32 = -1;

pub const PANE_SCROLLBARS_DEFAULT_PADDING: i32 = 0;
pub const PANE_SCROLLBARS_DEFAULT_WIDTH: i32 = 1;
pub const PANE_SCROLLBARS_CHARACTER: u8 = b' ';

/// A style (struct style).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Style {
    pub gc: Cell,
    pub ignore: bool,
    pub fill: i32,
    pub align: StyleAlign,
    pub list: StyleList,
    pub range_type: StyleRangeType,
    pub range_argument: u32,
    /// At most 15 bytes, as tmux's char[16].
    pub range_string: String,
    pub width: i32,
    pub pad: i32,
    pub default_type: StyleDefaultType,
}

/// The default style (style_default): note its cell's underscore colour is 0, as in tmux.
pub fn style_default() -> Style {
    let mut gc = DEFAULT_CELL;
    gc.us = 0;
    Style {
        gc,
        ignore: false,
        fill: 8,
        align: StyleAlign::Default,
        list: StyleList::Off,
        range_type: StyleRangeType::None,
        range_argument: 0,
        range_string: String::new(),
        width: STYLE_WIDTH_DEFAULT,
        pad: STYLE_PAD_DEFAULT,
        default_type: StyleDefaultType::Base,
    }
}

impl Default for Style {
    fn default() -> Self {
        style_default()
    }
}

/// strlcpy into char[16].
fn range_string(s: &str) -> String {
    let mut n = s.len().min(15);
    while !s.is_char_boundary(n) {
        n -= 1;
    }
    s[..n].to_string()
}

fn eq_ci(a: &str, b: &str) -> bool {
    a.eq_ignore_ascii_case(b)
}

fn prefix_ci<'a>(s: &'a str, p: &str) -> Option<&'a str> {
    (s.len() >= p.len() && s.as_bytes()[..p.len()].eq_ignore_ascii_case(p.as_bytes()))
        .then(|| &s[p.len()..])
}

impl Style {
    /// A style from a cell (style_set).
    pub fn from_cell(gc: &Cell) -> Style {
        Style {
            gc: *gc,
            ..style_default()
        }
    }

    /// Adds a style's text onto this one, `base` giving what `default` means; on error the
    /// style is left as it was (style_parse's -1).
    pub fn parse(&mut self, base: &Cell, input: &str) -> Result<(), ()> {
        if input.is_empty() {
            return Ok(());
        }
        let saved = self.clone();
        let r = self.parse_inner(base, input);
        if r.is_err() {
            *self = saved;
        }
        r
    }

    fn parse_inner(&mut self, base: &Cell, input: &str) -> Result<(), ()> {
        const DELIMS: &[char] = &[' ', ',', '\n'];
        for tmp in input.split(DELIMS).filter(|t| !t.is_empty()) {
            if tmp.len() > 255 {
                return Err(());
            }
            self.parse_word(base, tmp)?;
        }
        Ok(())
    }

    fn parse_word(&mut self, base: &Cell, tmp: &str) -> Result<(), ()> {
        let end = tmp.len();
        let num = |s: &str| {
            strtonum(s, 0, u32::MAX as i64)
                .map(|n| n as u32)
                .map_err(|_| ())
        };
        if eq_ci(tmp, "default") {
            self.gc.fg = base.fg;
            self.gc.bg = base.bg;
            self.gc.us = base.us;
            self.gc.attr = base.attr;
            self.gc.flags = base.flags;
        } else if eq_ci(tmp, "ignore") {
            self.ignore = true;
        } else if eq_ci(tmp, "noignore") {
            self.ignore = false;
        } else if eq_ci(tmp, "push-default") {
            self.default_type = StyleDefaultType::Push;
        } else if eq_ci(tmp, "pop-default") {
            self.default_type = StyleDefaultType::Pop;
        } else if eq_ci(tmp, "set-default") {
            self.default_type = StyleDefaultType::Set;
        } else if eq_ci(tmp, "nolist") {
            self.list = StyleList::Off;
        } else if let Some(v) = prefix_ci(tmp, "list=") {
            self.list = match v.to_ascii_lowercase().as_str() {
                "on" => StyleList::On,
                "focus" => StyleList::Focus,
                "left-marker" => StyleList::LeftMarker,
                "right-marker" => StyleList::RightMarker,
                "collapse" => StyleList::Collapse,
                "focus-only" => StyleList::FocusOnly,
                _ => return Err(()),
            };
        } else if eq_ci(tmp, "norange") {
            self.range_type = StyleRangeType::None;
            self.range_argument = 0;
            self.range_string.clear();
        } else if let Some(v) = prefix_ci(tmp, "range=").filter(|_| end > 6) {
            let (kind, found) = match v.split_once('|') {
                Some((k, f)) => {
                    if f.is_empty() {
                        return Err(());
                    }
                    (k, Some(f))
                }
                None => (v, None),
            };
            match kind.to_ascii_lowercase().as_str() {
                "left" | "right" => {
                    if found.is_some() {
                        return Err(());
                    }
                    self.range_type = if eq_ci(kind, "left") {
                        StyleRangeType::Left
                    } else {
                        StyleRangeType::Right
                    };
                    self.range_argument = 0;
                    self.range_string.clear();
                }
                "pane" => {
                    let f = found.ok_or(())?;
                    let n = f.strip_prefix('%').filter(|r| !r.is_empty()).ok_or(())?;
                    self.range_argument = num(n)?;
                    self.range_type = StyleRangeType::Pane;
                    self.range_string.clear();
                }
                "window" => {
                    let f = found.ok_or(())?;
                    self.range_argument = num(f)?;
                    self.range_type = StyleRangeType::Window;
                    self.range_string.clear();
                }
                "session" => {
                    let f = found.ok_or(())?;
                    let n = f.strip_prefix('$').filter(|r| !r.is_empty()).ok_or(())?;
                    self.range_argument = num(n)?;
                    self.range_type = StyleRangeType::Session;
                    self.range_string.clear();
                }
                "user" => {
                    let f = found.ok_or(())?;
                    self.range_type = StyleRangeType::User;
                    self.range_argument = 0;
                    self.range_string = range_string(f);
                }
                // An unknown range changes nothing, as in tmux.
                _ => {}
            }
        } else if eq_ci(tmp, "noalign") {
            self.align = StyleAlign::Default;
        } else if let Some(v) = prefix_ci(tmp, "align=").filter(|_| end > 6) {
            self.align = match v.to_ascii_lowercase().as_str() {
                "left" => StyleAlign::Left,
                "centre" => StyleAlign::Centre,
                "right" => StyleAlign::Right,
                "absolute-centre" => StyleAlign::AbsoluteCentre,
                _ => return Err(()),
            };
        } else if let Some(v) = prefix_ci(tmp, "fill=").filter(|_| end > 5) {
            let value = colour::fromstring(v);
            if value == -1 {
                return Err(());
            }
            self.fill = value;
        } else if end > 3 && tmp.as_bytes()[1..3].eq_ignore_ascii_case(b"g=") {
            let value = colour::fromstring(&tmp[3..]);
            if value == -1 {
                return Err(());
            }
            match tmp.as_bytes()[0] {
                b'f' | b'F' => self.gc.fg = if value != 8 { value } else { base.fg },
                b'b' | b'B' => self.gc.bg = if value != 8 { value } else { base.bg },
                _ => return Err(()),
            }
        } else if let Some(v) = prefix_ci(tmp, "us=").filter(|_| end > 3) {
            let value = colour::fromstring(v);
            if value == -1 {
                return Err(());
            }
            self.gc.us = if value != 8 { value } else { base.us };
        } else if eq_ci(tmp, "none") {
            self.gc.attr = 0;
        } else if let Some(v) = prefix_ci(tmp, "no").filter(|_| end > 2) {
            if v == "attr" {
                self.gc.attr |= attr::NOATTR;
            } else {
                self.gc.attr &= !attributes_fromstring(v).ok_or(())?;
            }
        } else if let Some(v) = prefix_ci(tmp, "width=").filter(|_| end > 6) {
            self.width = num(v)? as i32;
        } else if let Some(v) = prefix_ci(tmp, "pad=").filter(|_| end > 4) {
            self.pad = num(v)? as i32;
        } else {
            self.gc.attr |= attributes_fromstring(tmp).ok_or(())?;
        }
        Ok(())
    }

    /// The style as text, `default` for none of it (style_tostring).
    pub fn tostring(&self) -> String {
        let mut parts: Vec<String> = Vec::new();
        if self.list != StyleList::Off {
            let t = match self.list {
                StyleList::On => "on",
                StyleList::Focus => "focus",
                StyleList::LeftMarker => "left-marker",
                StyleList::RightMarker => "right-marker",
                StyleList::Collapse => "collapse",
                StyleList::FocusOnly => "focus-only",
                StyleList::Off => "",
            };
            parts.push(format!("list={t}"));
        }
        if self.range_type != StyleRangeType::None {
            let t = match self.range_type {
                StyleRangeType::Left => "left".to_string(),
                StyleRangeType::Right => "right".to_string(),
                StyleRangeType::Pane => format!("pane|%{}", self.range_argument),
                StyleRangeType::Window => format!("window|{}", self.range_argument),
                StyleRangeType::Session => format!("session|${}", self.range_argument),
                StyleRangeType::User => format!("user|{}", self.range_string),
                StyleRangeType::None => String::new(),
            };
            parts.push(format!("range={t}"));
        }
        if self.align != StyleAlign::Default {
            let t = match self.align {
                StyleAlign::Left => "left",
                StyleAlign::Centre => "centre",
                StyleAlign::Right => "right",
                StyleAlign::AbsoluteCentre => "absolute-centre",
                StyleAlign::Default => "",
            };
            parts.push(format!("align={t}"));
        }
        if self.default_type != StyleDefaultType::Base {
            parts.push(
                match self.default_type {
                    StyleDefaultType::Push => "push-default",
                    StyleDefaultType::Pop => "pop-default",
                    _ => "set-default",
                }
                .to_string(),
            );
        }
        if self.fill != 8 {
            parts.push(format!("fill={}", colour::tostring(self.fill)));
        }
        if self.gc.fg != 8 {
            parts.push(format!("fg={}", colour::tostring(self.gc.fg)));
        }
        if self.gc.bg != 8 {
            parts.push(format!("bg={}", colour::tostring(self.gc.bg)));
        }
        if self.gc.us != 8 {
            parts.push(format!("us={}", colour::tostring(self.gc.us)));
        }
        if self.gc.attr != 0 {
            parts.push(attributes_tostring(self.gc.attr));
        }
        if self.width >= 0 {
            parts.push(format!("width={}", self.width));
        }
        if self.pad >= 0 {
            parts.push(format!("pad={}", self.pad));
        }
        if parts.is_empty() {
            return "default".into();
        }
        parts.join(",")
    }
}

/// Parses a style over a base (style_parse); Err leaves `sy` unchanged.
pub fn style_parse(sy: &mut Style, base: &Cell, input: &str) -> Result<(), ()> {
    sy.parse(base, input)
}

/// Whether a style's text parses over the default cell.
pub fn style_parses(input: &str) -> bool {
    Style::from_cell(&DEFAULT_CELL)
        .parse(&DEFAULT_CELL, input)
        .is_ok()
}

/// Puts an option's style on a cell: its colours where not the default, its attributes added
/// (style_add, the option already read; None takes the default style).
pub fn style_add(gc: &mut Cell, sy: Option<&Style>) {
    let def;
    let sy = match sy {
        Some(s) => s,
        None => {
            def = style_default();
            &def
        }
    };
    if sy.gc.fg != 8 {
        gc.fg = sy.gc.fg;
    }
    if sy.gc.bg != 8 {
        gc.bg = sy.gc.bg;
    }
    if sy.gc.us != 8 {
        gc.us = sy.gc.us;
    }
    gc.attr |= sy.gc.attr;
}

/// The same over the default cell (style_apply).
pub fn style_apply(gc: &mut Cell, sy: Option<&Style>) {
    *gc = DEFAULT_CELL;
    style_add(gc, sy);
}

/// The scrollbar's style from `pane-scrollbars-style` as read
/// (style_set_scrollbar_style_from_option).
pub fn scrollbar_style(sy: Option<&Style>) -> Style {
    let mut sb = match sy {
        None => {
            let mut sb = Style::from_cell(&DEFAULT_CELL);
            sb.width = PANE_SCROLLBARS_DEFAULT_WIDTH;
            sb.pad = PANE_SCROLLBARS_DEFAULT_PADDING;
            sb
        }
        Some(s) => {
            let mut sb = s.clone();
            if sb.width < 1 {
                sb.width = PANE_SCROLLBARS_DEFAULT_WIDTH;
            }
            if sb.pad < 0 {
                sb.pad = PANE_SCROLLBARS_DEFAULT_PADDING;
            }
            sb
        }
    };
    sb.gc.data = Utf8Data::one(PANE_SCROLLBARS_CHARACTER);
    sb
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::colour::{COLOUR_FLAG_256, COLOUR_FLAG_RGB};

    fn parse(s: &str) -> Result<Style, ()> {
        let mut sy = Style::from_cell(&DEFAULT_CELL);
        sy.parse(&DEFAULT_CELL, s).map(|_| sy)
    }

    #[test]
    fn colours_and_attributes() {
        let sy = parse("fg=red,bg=colour3 bright,underscore").unwrap();
        assert_eq!(sy.gc.fg, 1);
        assert_eq!(sy.gc.bg, 3 | COLOUR_FLAG_256);
        assert_eq!(sy.gc.attr, attr::BRIGHT | attr::UNDERSCORE);
        assert_eq!(sy.tostring(), "fg=red,bg=colour3,bright,underscore");
        let sy = parse("bold,nobold").unwrap();
        assert_eq!(sy.gc.attr, 0);
        let sy = parse("us=#010203,noattr").unwrap();
        assert_eq!(sy.gc.us & COLOUR_FLAG_RGB, COLOUR_FLAG_RGB);
        assert_eq!(sy.gc.attr, attr::NOATTR);
    }

    #[test]
    fn status_extras() {
        let sy = parse("align=centre,list=focus,range=pane|%3,fill=blue,width=5,pad=1").unwrap();
        assert_eq!(sy.align, StyleAlign::Centre);
        assert_eq!(sy.list, StyleList::Focus);
        assert_eq!(sy.range_type, StyleRangeType::Pane);
        assert_eq!(sy.range_argument, 3);
        assert_eq!(
            sy.tostring(),
            "list=focus,range=pane|%3,align=centre,fill=blue,width=5,pad=1"
        );
        let sy = parse("range=user|abcdefghijklmnopqrst").unwrap();
        assert_eq!(sy.range_string, "abcdefghijklmno");
        let sy = parse("range=session|$2,push-default").unwrap();
        assert_eq!(sy.tostring(), "range=session|$2,push-default");
        assert!(parse("range=left|x").is_err());
        assert!(parse("range=pane|3").is_err());
        assert!(parse("range=window|").is_err());
        assert!(parse("range=bogus").is_ok());
    }

    #[test]
    fn errors_leave_the_style_alone() {
        let mut sy = Style::from_cell(&DEFAULT_CELL);
        sy.parse(&DEFAULT_CELL, "fg=red").unwrap();
        assert!(sy.parse(&DEFAULT_CELL, "bg=blue,wrong").is_err());
        assert_eq!(sy.gc.bg, 8);
        assert_eq!(sy.gc.fg, 1);
        assert!(!style_parses("fg=nosuch"));
        assert!(style_parses(""));
        assert!(style_parses(",,"));
        assert!(!style_parses("xg=red"));
    }

    #[test]
    fn default_means_the_base() {
        let mut base = DEFAULT_CELL;
        base.fg = 4;
        let mut sy = Style::from_cell(&DEFAULT_CELL);
        sy.parse(&base, "fg=default").unwrap();
        assert_eq!(sy.gc.fg, 4);
        assert_eq!(Style::from_cell(&DEFAULT_CELL).tostring(), "default");
        // tmux's default style has underscore colour 0.
        assert_eq!(style_default().tostring(), "us=black");
    }

    #[test]
    fn add_and_apply() {
        let sy = parse("fg=red,bold").unwrap();
        let mut gc = DEFAULT_CELL;
        gc.bg = 5;
        style_add(&mut gc, Some(&sy));
        assert_eq!((gc.fg, gc.bg, gc.attr), (1, 5, attr::BRIGHT));
        style_apply(&mut gc, Some(&sy));
        assert_eq!(gc.bg, 8);
        let sb = scrollbar_style(None);
        assert_eq!((sb.width, sb.pad), (1, 0));
    }
}
