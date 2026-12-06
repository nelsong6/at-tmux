//! Layouts (layout.c, layout-set.c, layout-custom.c): the tree of cells a tab divides into.
//!
//! The tree is an arena per tab: cells by number, each knowing its parent and its children in
//! order, so the C's walks up parents and across siblings translate one for one. A tab has
//! its root and, while zoomed, the saved root of the unzoomed tree; a pane knows its cell (and
//! its saved one while zoomed).

use crate::ids::PaneId;

pub type CellId = usize;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LayoutType {
    LeftRight,
    TopBottom,
    /// A leaf holding a pane.
    Pane,
}

#[derive(Clone, Debug)]
pub struct LayoutCell {
    pub kind: LayoutType,
    pub parent: Option<CellId>,
    pub sx: u32,
    pub sy: u32,
    pub xoff: u32,
    pub yoff: u32,
    pub pane: Option<PaneId>,
    pub cells: Vec<CellId>,
}

/// A tab's cells.
#[derive(Clone, Debug, Default)]
pub struct Layout {
    cells: Vec<Option<LayoutCell>>,
    free: Vec<CellId>,
    pub root: Option<CellId>,
    /// The unzoomed tree while zoomed (saved_layout_root).
    pub saved_root: Option<CellId>,
}

impl Layout {
    /// layout_create_cell: a leaf with no pane, every size and offset UINT_MAX.
    pub fn create(&mut self, parent: Option<CellId>) -> CellId {
        let cell = LayoutCell {
            kind: LayoutType::Pane,
            parent,
            sx: u32::MAX,
            sy: u32::MAX,
            xoff: u32::MAX,
            yoff: u32::MAX,
            pane: None,
            cells: Vec::new(),
        };
        match self.free.pop() {
            Some(id) => {
                self.cells[id] = Some(cell);
                id
            }
            None => {
                self.cells.push(Some(cell));
                self.cells.len() - 1
            }
        }
    }

    pub fn get(&self, id: CellId) -> &LayoutCell {
        self.cells[id].as_ref().expect("a freed layout cell")
    }
    pub fn get_mut(&mut self, id: CellId) -> &mut LayoutCell {
        self.cells[id].as_mut().expect("a freed layout cell")
    }
    pub fn exists(&self, id: CellId) -> bool {
        self.cells.get(id).is_some_and(|c| c.is_some())
    }

    /// Frees a cell and its children; the panes in them are returned so their cell can be
    /// cleared (layout_free_cell set wp->layout_cell to NULL).
    pub fn free_cell(&mut self, id: CellId) -> Vec<PaneId> {
        let mut panes = Vec::new();
        self.free_into(id, &mut panes);
        panes
    }
    fn free_into(&mut self, id: CellId, panes: &mut Vec<PaneId>) {
        let cell = self.cells[id].take().expect("a freed layout cell");
        self.free.push(id);
        match cell.kind {
            LayoutType::LeftRight | LayoutType::TopBottom => {
                for child in cell.cells {
                    self.free_into(child, panes);
                }
            }
            LayoutType::Pane => panes.extend(cell.pane),
        }
    }

    pub fn first(&self, id: CellId) -> Option<CellId> {
        self.get(id).cells.first().copied()
    }
    pub fn last(&self, id: CellId) -> Option<CellId> {
        self.get(id).cells.last().copied()
    }
    fn position(&self, id: CellId) -> Option<(CellId, usize)> {
        let parent = self.get(id).parent?;
        let at = self.get(parent).cells.iter().position(|&c| c == id)?;
        Some((parent, at))
    }
    /// TAILQ_NEXT among its siblings.
    pub fn next(&self, id: CellId) -> Option<CellId> {
        let (parent, at) = self.position(id)?;
        self.get(parent).cells.get(at + 1).copied()
    }
    /// TAILQ_PREV among its siblings.
    pub fn prev(&self, id: CellId) -> Option<CellId> {
        let (parent, at) = self.position(id)?;
        if at == 0 {
            return None;
        }
        Some(self.get(parent).cells[at - 1])
    }
}
