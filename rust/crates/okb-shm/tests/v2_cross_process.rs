//! The v2 reader against a writer in another process (`src/bin/okb-shm-test-writer.rs`).

use std::cell::Cell;
use std::io::{BufRead, BufReader};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use okb_shm::{ConsumerKind, Frame, Names, Version, v2};

const LUID: u64 = 7;

/// A helper writer process, killed on drop.
struct Helper(Child);

impl Helper {
    /// Returns once the helper has published its frames.
    fn spawn(domain: &str, mode: &str) -> Self {
        Self::spawn_exe(env!("CARGO_BIN_EXE_okb-shm-test-writer"), domain, mode)
    }

    fn spawn_exe(exe: impl AsRef<std::ffi::OsStr>, domain: &str, mode: &str) -> Self {
        let mut child = Command::new(exe)
            .args([domain, &LUID.to_string(), mode])
            .stdout(Stdio::piped())
            .spawn()
            .expect("spawn helper");
        let mut line = String::new();
        BufReader::new(child.stdout.take().unwrap())
            .read_line(&mut line)
            .unwrap();
        assert_eq!(line.trim(), "ready");
        Self(child)
    }

    fn pid(&self) -> u64 {
        u64::from(self.0.id())
    }

    fn kill(mut self) {
        self.0.kill().unwrap();
        self.0.wait().unwrap();
    }
}

impl Drop for Helper {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn names(test: &str) -> (String, Names) {
    let domain = format!("okb-test.v2x.{test}.{}", std::process::id());
    let version = Version {
        major: 1,
        minor: 0,
        patch: 0,
        build: 0,
    };
    let names = Names::new(&domain, version).v2();
    (domain, names)
}

/// Polls (the reader itself never waits) until a frame from `pid` arrives.
fn frame_from<F: FnMut()>(r: &mut v2::Reader<F>, pid: u64) -> Frame {
    let end = Instant::now() + Duration::from_secs(5);
    loop {
        if let Ok(f) = r.maybe_get()
            && f.config.global_input_layer_id == pid
        {
            return f;
        }
        assert!(Instant::now() < end, "no frame from {pid}");
        std::thread::sleep(Duration::from_millis(1));
    }
}

#[test]
fn cross_process_round_trip() {
    let (domain, names) = names("roundtrip");
    let sessions = Cell::new(0);
    let mut r = v2::Reader::new(&names, ConsumerKind::Viewer, LUID, || {
        sessions.set(sessions.get() + 1)
    })
    .unwrap();
    let helper = Helper::spawn(&domain, "run");
    let f = frame_from(&mut r, helper.pid());
    assert_ne!(f.texture, 0);
    assert_ne!(f.fence, 0);
    assert_eq!(f.layers.len(), 1);
    assert_eq!(f.fence_in, 1);
    assert_eq!(f.index, 1);
    assert_eq!(r.frame_count(), 1);
    assert_eq!(sessions.get(), 1);
}

#[test]
fn writer_killed_mid_write_does_not_wedge_reader() {
    let (domain, names) = names("killed");
    let sessions = Cell::new(0);
    let mut r = v2::Reader::new(&names, ConsumerKind::Viewer, LUID, || {
        sessions.set(sessions.get() + 1)
    })
    .unwrap();

    // Leaves slot 0's `seq` odd: the slot the next writer writes first.
    let stalled = Helper::spawn(&domain, "stall");
    frame_from(&mut r, stalled.pid());
    assert_eq!(sessions.get(), 1);
    stalled.kill();

    let restarted = Helper::spawn(&domain, "run");
    let f = frame_from(&mut r, restarted.pid());
    assert_eq!(f.fence_in, 1);
    assert_eq!(r.frame_count(), 1);
    assert_eq!(sessions.get(), 2);
}

/// Builds the x86_64 helper and returns its path (`cargo build --message-format=json`).
#[cfg(target_arch = "x86")]
fn x86_64_helper() -> std::path::PathBuf {
    let out = Command::new(std::env::var_os("CARGO").unwrap_or_else(|| "cargo".into()))
        .current_dir(env!("CARGO_MANIFEST_DIR"))
        .args([
            "build",
            "--quiet",
            "--message-format=json",
            "--features=test-helpers",
            "--bin=okb-shm-test-writer",
            "--target=x86_64-pc-windows-msvc",
        ])
        .stderr(Stdio::inherit())
        .output()
        .expect("run cargo");
    assert!(
        out.status.success(),
        "cargo build of the x86_64 helper failed"
    );
    String::from_utf8(out.stdout)
        .unwrap()
        .lines()
        .filter_map(|l| serde_json::from_str::<serde_json::Value>(l).ok())
        .find_map(|m| Some(m.get("executable")?.as_str()?.into()))
        .expect("no helper executable in cargo output")
}

/// `SHMBitness.Reads64BitWriterFrom32Bit` (plan Task 4, ruling R3): this 32-bit reader reads
/// what a 64-bit writer process published. Runs only under `--target i686-pc-windows-msvc`.
#[cfg(target_arch = "x86")]
#[test]
fn shm_bitness_reads_64bit_writer_from_32bit() {
    let (domain, names) = names("bitness");
    let sessions = Cell::new(0);
    let mut r = v2::Reader::new(&names, ConsumerKind::Viewer, LUID, || {
        sessions.set(sessions.get() + 1)
    })
    .unwrap();
    let exe = x86_64_helper();
    assert!(
        exe.to_string_lossy().contains("x86_64-pc-windows-msvc"),
        "{exe:?}"
    );
    let helper = Helper::spawn_exe(exe, &domain, "run");
    let f = frame_from(&mut r, helper.pid());
    // Same expectations as `cross_process_round_trip`: the handles were duplicated into
    // this 32-bit process, and every field crossed the bitness boundary intact.
    assert_ne!(f.texture, 0);
    assert_ne!(f.fence, 0);
    assert_eq!(f.layers.len(), 1);
    assert_eq!(f.fence_in, 1);
    assert_eq!(f.index, 1);
    assert_eq!(r.frame_count(), 1);
    assert_eq!(sessions.get(), 1);
}
