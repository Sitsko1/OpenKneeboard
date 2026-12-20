mod common;

use okb_plugin_host::testing::{Instance, LogSink, instantiate};
use okb_plugin_host::{EpochTicker, Permissions, StopReason, new_engine};
use std::time::{Duration, Instant};

/// Runs `f` on a thread and fails the test if it takes over 5 s. A hung call
/// leaks its thread; acceptable, since nextest kills the process.
fn guarded<T: Send + 'static>(f: impl FnOnce() -> T + Send + 'static) -> T {
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        let _ = tx.send(f());
    });
    rx.recv_timeout(Duration::from_secs(5))
        .expect("call did not finish within 5 s")
}

fn minimal(engine: &wasmtime::Engine) -> Instance {
    instantiate(
        engine,
        &common::guest("minimal"),
        Permissions {
            ui_tab: true,
            ..Default::default()
        },
        LogSink::default(),
    )
    .unwrap()
}

#[test]
fn memory_bomb_stops_with_out_of_memory() {
    let engine = new_engine().unwrap();
    let mut instance = minimal(&engine);
    let result = guarded(move || {
        let _ticker = EpochTicker::start(engine);
        instance.call_on_page_message(1, "alloc")
    });
    assert_eq!(result, Err(StopReason::OutOfMemory));
}

#[test]
fn spin_stops_with_cpu_budget() {
    let engine = new_engine().unwrap();
    let mut instance = minimal(&engine);
    let started = Instant::now();
    let result = guarded(move || {
        let _ticker = EpochTicker::start(engine);
        instance.call_on_page_message(1, "spin")
    });
    let elapsed = started.elapsed();
    eprintln!("spin took {elapsed:?}");
    assert_eq!(result, Err(StopReason::CpuBudget));
    assert!(elapsed < Duration::from_secs(1), "took {elapsed:?}");
}

#[test]
fn panic_stops_with_trap() {
    let engine = new_engine().unwrap();
    let mut instance = minimal(&engine);
    let result = guarded(move || instance.call_on_page_message(1, "panic"));
    assert!(matches!(result, Err(StopReason::Trap(_))), "{result:?}");
}

#[test]
fn instance_unusable_after_stop() {
    let engine = new_engine().unwrap();
    let mut instance = minimal(&engine);
    let (first, second, third) = guarded(move || {
        let first = instance.call_on_page_message(1, "panic");
        // Would succeed if the guest were entered again.
        let second = instance.call_on_page_message(1, "echo:x");
        let third = instance.call_start();
        (first, second, third)
    });
    let reason = first.unwrap_err();
    assert!(matches!(reason, StopReason::Trap(_)));
    assert_eq!(second.unwrap_err(), reason);
    assert_eq!(third.unwrap_err(), reason);
}

#[test]
fn budget_resets_per_call() {
    let engine = new_engine().unwrap();
    let mut instance = minimal(&engine);
    guarded(move || {
        let _ticker = EpochTicker::start(engine);
        for _ in 0..20 {
            assert_eq!(
                instance.call_on_page_message(1, "echo:x"),
                Ok(Ok("x".to_string()))
            );
            std::thread::sleep(Duration::from_millis(15));
        }
    });
}

#[test]
fn stop_reason_text() {
    assert_eq!(StopReason::OutOfMemory.to_string(), "ran out of memory");
    assert_eq!(StopReason::CpuBudget.to_string(), "took too long");
    assert_eq!(StopReason::Trap("x".into()).to_string(), "crashed: x");
}

#[test]
fn epoch_ticker_is_alive_until_dropped() {
    let ticker = EpochTicker::start(new_engine().unwrap());
    assert!(ticker.is_alive());
}
