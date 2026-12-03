//! Test-only helper for `tests/v2_cross_process.rs`: a v2 writer in another process. Not
//! installed (CMake imports only the `okb-ffi` and `okb-xr-layer` crates).
//!
//! Usage: `okb-shm-test-writer <reverse-domain> <gpu-luid> <run|stall>`. Publishes frames whose
//! `global_input_layer_id` is this process's id, prints `ready`, then parks until killed.
//! `stall` publishes one frame per slot, then parks mid-write with the next slot's `seq` odd.

use std::io::Write;
use std::os::windows::io::AsRawHandle;

use okb_shm::wire::{Config, LayerConfig};
use okb_shm::{Names, Version, v2};

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let [_, domain, luid, mode] = args.as_slice() else {
        panic!("usage: okb-shm-test-writer <reverse-domain> <gpu-luid> <run|stall>");
    };
    let version = Version {
        major: 1,
        minor: 0,
        patch: 0,
        build: 0,
    };
    let names = Names::new(domain, version).v2();
    let mut w = v2::Writer::new(&names, luid.parse().expect("gpu-luid")).expect("writer");
    // Any handle the reader can duplicate will do; the test never uses it as a texture.
    let exe = std::fs::File::open(std::env::current_exe().unwrap()).unwrap();
    let handle = exe.as_raw_handle() as usize as u64;
    let config = Config {
        global_input_layer_id: u64::from(std::process::id()),
        ..Config::default()
    };
    let frames = if mode == "stall" { v2::SLOT_COUNT } else { 1 };
    for _ in 0..frames {
        let info = w.begin_frame();
        w.submit_frame(&info, &config, &[LayerConfig::default()], handle, handle);
    }
    if mode == "stall" {
        w.stall_mid_write_for_tests();
    }
    println!("ready");
    std::io::stdout().flush().unwrap();
    loop {
        std::thread::park();
    }
}
