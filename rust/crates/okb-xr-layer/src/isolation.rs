//! Pure decisions for Phase 2c isolation: heartbeat staleness (R3) and the
//! frame-time budget (R4). No I/O, no FFI.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), expect(dead_code, reason = "used by Phase 2c Task 3/4"))]

/// A heartbeat older than this (QPC ns) means the app is not updating it.
pub(crate) const STALE_AFTER_NS: i64 = 2_000_000_000;
/// Per-frame layer time budget (QPC ns).
pub(crate) const FRAME_BUDGET_NS: i64 = 500_000;
/// Consecutive over-budget frames before the flag is set.
pub(crate) const OVER_BUDGET_FRAMES: u32 = 10;

/// Whether the heartbeat `stamp_ns` is stale at `now_ns`. A stamp of 0
/// (never written) or in the future is never stale.
pub(crate) fn heartbeat_stale(stamp_ns: i64, now_ns: i64) -> bool {
    stamp_ns != 0
        && stamp_ns <= now_ns
        && now_ns
            .checked_sub(stamp_ns)
            .is_none_or(|d| d > STALE_AFTER_NS)
}

/// Tracks consecutive over-budget frames. Only logs and flags; nothing acts
/// on the flag.
#[derive(Default)]
pub(crate) struct Budget {
    run: u32,
    over: bool,
    logged: bool,
}

impl Budget {
    /// Records one worked frame's layer time. Returns `true` only the first
    /// time the over-budget flag is ever set, so the caller logs once.
    pub(crate) fn record(&mut self, layer_ns: i64) -> bool {
        if layer_ns <= FRAME_BUDGET_NS {
            self.run = 0;
            self.over = false;
            return false;
        }
        self.run = self.run.saturating_add(1);
        if self.run < OVER_BUDGET_FRAMES {
            return false;
        }
        self.over = true;
        !std::mem::replace(&mut self.logged, true)
    }

    /// Whether the last [`OVER_BUDGET_FRAMES`] or more frames were over budget.
    pub(crate) fn over_budget(&self) -> bool {
        self.over
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn over(b: &mut Budget, n: u32) -> Vec<bool> {
        (0..n).map(|_| b.record(FRAME_BUDGET_NS + 1)).collect()
    }

    #[test]
    fn fresh_stamp_is_not_stale() {
        assert!(!heartbeat_stale(1_000, 1_000 + STALE_AFTER_NS));
    }

    #[test]
    fn old_stamp_is_stale() {
        assert!(heartbeat_stale(1_000, 1_001 + STALE_AFTER_NS));
    }

    #[test]
    fn zero_stamp_is_not_stale() {
        assert!(!heartbeat_stale(0, i64::MAX));
    }

    #[test]
    fn future_stamp_is_not_stale() {
        assert!(!heartbeat_stale(5_000, 4_000));
    }

    #[test]
    fn extreme_values_do_not_overflow() {
        let _ = heartbeat_stale(i64::MIN, i64::MAX);
        let _ = heartbeat_stale(1, i64::MIN);
    }

    #[test]
    fn over_budget_after_k_frames() {
        let mut b = Budget::default();
        assert!(over(&mut b, 9).iter().all(|r| !r));
        assert!(!b.over_budget());
        assert!(b.record(FRAME_BUDGET_NS + 1));
        assert!(b.over_budget());
    }

    #[test]
    fn at_budget_is_not_over() {
        let mut b = Budget::default();
        for _ in 0..20 {
            assert!(!b.record(FRAME_BUDGET_NS));
        }
        assert!(!b.over_budget());
    }

    #[test]
    fn under_budget_frame_resets_run() {
        let mut b = Budget::default();
        over(&mut b, 9);
        b.record(FRAME_BUDGET_NS);
        over(&mut b, 9);
        assert!(!b.over_budget());
    }

    #[test]
    fn flag_clears_on_good_frame() {
        let mut b = Budget::default();
        over(&mut b, 10);
        assert!(b.over_budget());
        b.record(FRAME_BUDGET_NS);
        assert!(!b.over_budget());
    }

    #[test]
    fn over_budget_logs_once() {
        let mut b = Budget::default();
        assert!(over(&mut b, 10)[9]);
        b.record(FRAME_BUDGET_NS);
        let second = over(&mut b, 10);
        assert!(b.over_budget());
        assert!(second.iter().all(|r| !r));
    }
}
