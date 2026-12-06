//! Layouts (layout.c, layout-set.c, layout-custom.c): the tree of cells a tab divides into.

pub enum LayoutKind {
    LeftRight,
    TopBottom,
    Pane(crate::ids::PaneId),
}

pub struct LayoutCell {
    pub kind: LayoutKind,
    pub sx: u32,
    pub sy: u32,
    pub xoff: u32,
    pub yoff: u32,
    pub children: Vec<LayoutCell>,
}
