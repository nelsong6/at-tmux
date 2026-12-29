//! Named terminal features (tty-features.c): each a set of capabilities and term flags, one
//! bit of a feature mask in the table's order.
//!
//! Still hardcoded elsewhere, as in the C: default colours (under AX or op), AIX colours
//! (under colors >= 16), the alternate escape (VT100-like); DECFRA is a flag, UTF-8 the
//! client's.
//!
//! Stated difference: `hyperlinks` adds no capability, as in the Windows build and the cargo
//! Linux build (no ncurses headers there): the built-in terminfo's own Hls draws links.

use super::term::{flags, Term};

/// A named feature (struct tty_feature).
pub struct Feature {
    pub name: &'static str,
    pub capabilities: &'static [&'static str],
    pub flags: i32,
}

const IGNOREFKEYS: &[&str] = &[
    "kf0@", "kf1@", "kf2@", "kf3@", "kf4@", "kf5@", "kf6@", "kf7@", "kf8@", "kf9@", "kf10@",
    "kf11@", "kf12@", "kf13@", "kf14@", "kf15@", "kf16@", "kf17@", "kf18@", "kf19@", "kf20@",
    "kf21@", "kf22@", "kf23@", "kf24@", "kf25@", "kf26@", "kf27@", "kf28@", "kf29@", "kf30@",
    "kf31@", "kf32@", "kf33@", "kf34@", "kf35@", "kf36@", "kf37@", "kf38@", "kf39@", "kf40@",
    "kf41@", "kf42@", "kf43@", "kf44@", "kf45@", "kf46@", "kf47@", "kf48@", "kf49@", "kf50@",
    "kf51@", "kf52@", "kf53@", "kf54@", "kf55@", "kf56@", "kf57@", "kf58@", "kf59@", "kf60@",
    "kf61@", "kf62@", "kf63@",
];

const SETAB_256: &str = "setab=\\E[%?%p1%{8}%<%t4%p1%d%e%p1%{16}%<%t10%p1%{8}%-%d%e48;5;%p1%d%;m";
const SETAF_256: &str = "setaf=\\E[%?%p1%{8}%<%t3%p1%d%e%p1%{16}%<%t9%p1%{8}%-%d%e38;5;%p1%d%;m";

/// The features, in the C's order: a feature's bit is its index.
pub static FEATURES: [Feature; 20] = [
    Feature {
        name: "256",
        capabilities: &["AX", SETAB_256, SETAF_256],
        flags: flags::COLOURS256,
    },
    Feature {
        name: "bpaste",
        capabilities: &["Enbp=\\E[?2004h", "Dsbp=\\E[?2004l"],
        flags: 0,
    },
    Feature {
        name: "ccolour",
        capabilities: &["Cs=\\E]12;%p1%s\\a", "Cr=\\E]112\\a"],
        flags: 0,
    },
    Feature {
        name: "clipboard",
        capabilities: &["Ms=\\E]52;%p1%s;%p2%s\\a"],
        flags: 0,
    },
    Feature {
        name: "hyperlinks",
        capabilities: &[],
        flags: 0,
    },
    Feature {
        name: "cstyle",
        capabilities: &["Ss=\\E[%p1%d q", "Se=\\E[2 q"],
        flags: 0,
    },
    Feature {
        name: "extkeys",
        capabilities: &["Eneks=\\E[>4;2m", "Dseks=\\E[>4m"],
        flags: 0,
    },
    Feature {
        name: "focus",
        capabilities: &["Enfcs=\\E[?1004h", "Dsfcs=\\E[?1004l"],
        flags: 0,
    },
    Feature {
        name: "ignorefkeys",
        capabilities: IGNOREFKEYS,
        flags: 0,
    },
    Feature {
        name: "margins",
        capabilities: &[
            "Enmg=\\E[?69h",
            "Dsmg=\\E[?69l",
            "Clmg=\\E[s",
            "Cmg=\\E[%i%p1%d;%p2%ds",
        ],
        flags: flags::DECSLRM,
    },
    Feature {
        name: "mouse",
        capabilities: &["kmous=\\E[M"],
        flags: 0,
    },
    Feature {
        name: "osc7",
        capabilities: &["Swd=\\E]7;", "fsl=\\a"],
        flags: 0,
    },
    Feature {
        name: "overline",
        capabilities: &["Smol=\\E[53m"],
        flags: 0,
    },
    Feature {
        name: "rectfill",
        capabilities: &["Rect"],
        flags: flags::DECFRA,
    },
    Feature {
        name: "RGB",
        capabilities: &[
            "AX",
            "setrgbf=\\E[38;2;%p1%d;%p2%d;%p3%dm",
            "setrgbb=\\E[48;2;%p1%d;%p2%d;%p3%dm",
            SETAB_256,
            SETAF_256,
        ],
        flags: flags::COLOURS256 | flags::RGBCOLOURS,
    },
    Feature {
        name: "sixel",
        capabilities: &["Sxl"],
        flags: flags::SIXEL,
    },
    Feature {
        name: "strikethrough",
        capabilities: &["smxx=\\E[9m"],
        flags: 0,
    },
    Feature {
        name: "sync",
        capabilities: &["Sync=\\E[?2026%?%p1%{1}%-%tl%eh%;"],
        flags: 0,
    },
    Feature {
        name: "title",
        capabilities: &["tsl=\\E]0;", "fsl=\\a"],
        flags: 0,
    },
    Feature {
        name: "usstyle",
        capabilities: &[
            "Smulx=\\E[4::%p1%dm",
            "Setulc=\\E[58::2::%p1%{65536}%/%d::%p1%{256}%/%{255}%&%d::%p1%{255}%&%d%;m",
            "Setulc1=\\E[58::5::%p1%dm",
            "ol=\\E[59m",
        ],
        flags: 0,
    },
];

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

/// Adds the features named in `s`, split at any of `separators`, to `feat`; an unknown name
/// stops the rest (tty_add_features).
pub fn add(feat: &mut i32, s: &str, separators: &str) {
    log_debug(&format!("adding terminal features {}", s));
    for next in s.split(|c| separators.contains(c)) {
        let Some(i) = FEATURES
            .iter()
            .position(|f| f.name.eq_ignore_ascii_case(next))
        else {
            log_debug(&format!("unknown terminal feature: {}", next));
            break;
        };
        if *feat & (1 << i) == 0 {
            log_debug(&format!("adding terminal feature: {}", FEATURES[i].name));
            *feat |= 1 << i;
        }
    }
}

/// The names of the features in `feat`, comma-separated (tty_get_features).
pub fn names(feat: i32) -> String {
    let mut s = FEATURES
        .iter()
        .enumerate()
        .filter(|(i, _)| feat & (1 << i) != 0)
        .map(|(_, f)| f.name)
        .collect::<Vec<_>>()
        .join(",");
    s.truncate(511);
    s
}

/// Applies the features in `feat` the terminal hasn't yet; whether any were new
/// (tty_apply_features).
pub fn apply(term: &mut Term, feat: i32) -> bool {
    if feat == 0 {
        return false;
    }
    log_debug(&format!("applying terminal features: {}", names(feat)));
    for (i, tf) in FEATURES.iter().enumerate() {
        if term.features & (1 << i) != 0 || feat & (1 << i) == 0 {
            continue;
        }
        log_debug(&format!("applying terminal feature: {}", tf.name));
        for capability in tf.capabilities {
            log_debug(&format!("adding capability: {}", capability));
            term.apply(capability, true);
        }
        term.flags |= tf.flags;
    }
    if term.features | feat == term.features {
        return false;
    }
    term.features |= feat;
    true
}

const BASE_MODERN_XTERM: &str = "256,RGB,bpaste,clipboard,mouse,strikethrough,title";

/// The features a terminal named `name` (its XTVERSION or DA2 name) has (tty_default_features).
pub fn defaults(feat: &mut i32, name: &str, version: u32) {
    let ordos_like =
        format!("{BASE_MODERN_XTERM},ccolour,cstyle,focus,overline,usstyle,hyperlinks");
    let table: [(&str, u32, String); 8] = [
        (
            "mintty",
            0,
            format!("{BASE_MODERN_XTERM},ccolour,cstyle,extkeys,margins,overline,usstyle"),
        ),
        ("tmux", 0, ordos_like.clone()),
        // A pane of another ordos (the laptop mirror's client runs in one of nelsonpc's): its
        // emulator is tmux's, so the same features.
        ("ordos", 0, ordos_like),
        (
            "rxvt-unicode",
            0,
            "256,bpaste,ccolour,cstyle,mouse,title,ignorefkeys".to_string(),
        ),
        (
            "iTerm2",
            0,
            format!("{BASE_MODERN_XTERM},cstyle,extkeys,margins,usstyle,sync,osc7,hyperlinks"),
        ),
        ("foot", 0, format!("{BASE_MODERN_XTERM},cstyle,extkeys")),
        // Rio, which at-terminal is built on: curly and coloured underlines, the kitty
        // keyboard protocol, synchronized output, OSC 8 and 7, cursor colour and style, focus.
        (
            "Rio",
            0,
            format!(
                "{BASE_MODERN_XTERM},ccolour,cstyle,extkeys,focus,hyperlinks,osc7,sync,usstyle"
            ),
        ),
        // xterm's DECSLRM and DECFRA can be turned off, so come from a VT420 secondary DA.
        (
            "XTerm",
            0,
            format!("{BASE_MODERN_XTERM},ccolour,cstyle,extkeys,focus"),
        ),
    ];
    for (n, v, features) in table.iter() {
        if *n != name {
            continue;
        }
        if version != 0 && version < *v {
            continue;
        }
        add(feat, features, ",");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_and_bits_follow_the_table() {
        let mut feat = 0;
        add(&mut feat, "RGB,256,nonsense,title", ",");
        // The unknown name stops the rest.
        assert_eq!(feat, (1 << 14) | 1);
        assert_eq!(names(feat), "256,RGB");
        add(&mut feat, "Title:SYNC", ":");
        assert_eq!(names(feat), "256,RGB,sync,title");
    }

    #[test]
    fn a_known_terminal_gets_its_features() {
        let mut feat = 0;
        defaults(&mut feat, "ordos", 0);
        assert_eq!(
            names(feat),
            "256,bpaste,ccolour,clipboard,hyperlinks,cstyle,focus,mouse,overline,RGB,strikethrough,title,usstyle"
        );
        let mut none = 0;
        defaults(&mut none, "ordos-256color", 0);
        assert_eq!(none, 0);
    }
}
