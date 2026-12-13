//! Test-only panic injection at named points. Outside `cfg(test)`,
//! [`maybe_panic`] is an empty function the compiler removes.
#![forbid(unsafe_code)]

#[cfg(test)]
thread_local! {
    static ARMED: std::cell::Cell<Option<&'static str>> = const { std::cell::Cell::new(None) };
}

/// Arms a one-shot panic at `point`, on this thread.
#[cfg(test)]
pub(crate) fn inject(point: &'static str) {
    ARMED.set(Some(point));
}

/// Panics if [`inject`] armed `point` on this thread, and disarms it.
#[cfg(test)]
pub(crate) fn maybe_panic(point: &'static str) {
    if ARMED.get() == Some(point) {
        ARMED.set(None);
        panic!("injected panic at {point}");
    }
}

#[cfg(not(test))]
#[inline(always)]
pub(crate) fn maybe_panic(_point: &'static str) {}
