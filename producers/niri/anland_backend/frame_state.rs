//! niri frame-loop bridge state, independent of the compositor and transport.
//! The niri adapter feeds *validated* scene events here in dispatch order.
#[derive(Default, Debug)]
pub struct FrameState {
    generation: Option<u64>,
    target: Option<(u64, u32)>,
    pending: Option<u64>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameAction {
    None,
    QueueRedraw,
    Complete(u64),
    Cancel(u64),
}

impl FrameState {
    pub fn new() -> Self {
        Self::default()
    }

    /// Discard references to the old consumer before importing the new set.
    pub fn reset(&mut self, generation: u64) -> FrameAction {
        self.generation = Some(generation);
        self.target = None;
        self.pending
            .take()
            .map_or(FrameAction::None, FrameAction::Cancel)
    }

    pub fn target_ready(&mut self, generation: u64, index: u32, count: u32) -> FrameAction {
        if self.generation != Some(generation) || count == 0 || index >= count {
            return FrameAction::None;
        }
        self.target = Some((generation, index));
        // A selected target is permission to draw, *not* presentation of a frame.
        FrameAction::QueueRedraw
    }

    pub fn target(&self) -> Option<(u64, u32)> {
        if self.pending.is_some() {
            None
        } else {
            self.target
        }
    }

    pub fn submitted(&mut self, generation: u64, index: u32, commit_id: u64) -> bool {
        if commit_id == 0
            || self.pending.is_some()
            || self.target != Some((generation, index))
            || self.generation != Some(generation)
        {
            return false;
        }
        self.target = None;
        self.pending = Some(commit_id);
        true
    }

    pub fn presented(&mut self, commit_id: u64) -> FrameAction {
        if self.pending == Some(commit_id) {
            self.pending = None;
            FrameAction::Complete(commit_id)
        } else {
            FrameAction::None
        }
    }

    /// Gives up on an outstanding frame whose PRESENTED/DROPPED event never
    /// arrived, so a lost notification cannot stall the whole output.
    pub fn expire_pending(&mut self) -> FrameAction {
        self.pending
            .take()
            .map_or(FrameAction::None, FrameAction::Cancel)
    }

    pub fn has_pending(&self) -> bool {
        self.pending.is_some()
    }

    pub fn dropped(&mut self, commit_id: u64) -> FrameAction {
        if self.pending == Some(commit_id) {
            self.pending = None;
            FrameAction::Cancel(commit_id)
        } else {
            FrameAction::None
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn expire_clears_a_lost_frame_and_unblocks_the_next() {
        let mut state = FrameState::new();
        assert_eq!(state.reset(1), FrameAction::None);
        assert_eq!(state.target_ready(1, 0, 3), FrameAction::QueueRedraw);
        assert!(state.submitted(1, 0, 42));
        assert_eq!(state.target(), None);
        // Without the expiry a lost PRESENTED leaves the output stuck forever.
        assert_eq!(state.expire_pending(), FrameAction::Cancel(42));
        assert!(!state.has_pending());
        assert_eq!(state.target_ready(1, 1, 3), FrameAction::QueueRedraw);
        assert!(state.submitted(1, 1, 43));
    }

    #[test]
    fn expire_is_a_no_op_without_a_pending_frame() {
        let mut state = FrameState::new();
        assert_eq!(state.expire_pending(), FrameAction::None);
        assert!(!state.has_pending());
    }

    #[test]
    fn a_late_presented_after_expiry_is_ignored() {
        let mut state = FrameState::new();
        state.reset(1);
        state.target_ready(1, 0, 3);
        state.submitted(1, 0, 42);
        assert_eq!(state.expire_pending(), FrameAction::Cancel(42));
        assert_eq!(state.presented(42), FrameAction::None);
    }
}
