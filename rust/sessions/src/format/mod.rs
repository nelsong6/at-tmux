//! Formats (S4): format.c and format-draw.c, kept for what draws (the status bars, a tab's
//! name, `message show`, `-F` on list commands), never for logic in a binding.

pub mod draw;

/// A field a piece registers (format_register): its value from the core and the context.
pub type FormatCallback = fn(&crate::Core, &Context) -> Option<String>;

/// What a format is expanded against (format_create's client, session, tab, pane).
#[derive(Default, Clone, Copy)]
pub struct Context {
    pub client: Option<crate::ids::ClientId>,
    pub session: Option<crate::ids::SessionId>,
    pub tab: Option<crate::ids::TabId>,
    pub pane: Option<crate::ids::PaneId>,
}

pub fn expand(core: &crate::Core, ctx: &Context, template: &str) -> String {
    todo!("S4: format_expand")
}
