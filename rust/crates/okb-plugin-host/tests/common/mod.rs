//! Shared helpers for integration tests.

use std::path::PathBuf;
use std::process::Command;
use std::sync::OnceLock;

/// Builds `rust/test-guests` once per test process and returns the path of the
/// named guest's `.wasm`.
pub fn guest(name: &str) -> PathBuf {
    static TARGET_DIR: OnceLock<PathBuf> = OnceLock::new();
    let target_dir = TARGET_DIR.get_or_init(|| {
        let target_dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("test-guests");
        let manifest =
            PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../test-guests/Cargo.toml");
        let status = Command::new(env!("CARGO"))
            .args(["build", "--release", "--target", "wasm32-wasip2"])
            .arg("--manifest-path")
            .arg(&manifest)
            .arg("--target-dir")
            .arg(&target_dir)
            .status()
            .expect("failed to run cargo to build the test guests");
        assert!(status.success(), "building the test guests failed");
        target_dir
    });
    target_dir
        .join("wasm32-wasip2/release")
        .join(format!("{name}.wasm"))
}
