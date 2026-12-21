//! Shared helpers for integration tests.

use std::path::PathBuf;
use std::process::Command;
use std::sync::OnceLock;

/// Builds `manifest` (relative to this crate) once per process into
/// `<CARGO_TARGET_TMPDIR>/<subdir>` and returns that target dir.
fn build_once(cell: &'static OnceLock<PathBuf>, manifest: &str, subdir: &str) -> &'static PathBuf {
    cell.get_or_init(|| {
        let target_dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(subdir);
        let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(manifest);
        let status = Command::new(env!("CARGO"))
            .args(["build", "--release", "--target", "wasm32-wasip2"])
            .arg("--manifest-path")
            .arg(&manifest)
            .arg("--target-dir")
            .arg(&target_dir)
            // Do not inherit the parent's instrumentation (cargo llvm-cov) or
            // wrappers: the wasm guests are built plain.
            .env_remove("RUSTFLAGS")
            .env_remove("CARGO_ENCODED_RUSTFLAGS")
            .env_remove("LLVM_PROFILE_FILE")
            .env_remove("CARGO_BUILD_TARGET")
            .env_remove("RUSTC_WRAPPER")
            .env_remove("RUSTC_WORKSPACE_WRAPPER")
            .status()
            .expect("failed to run cargo to build the wasm guests");
        assert!(
            status.success(),
            "building {subdir} failed; is the target installed? \
             rustup target add wasm32-wasip2 --toolchain 1.99.1"
        );
        target_dir
    })
}

fn wasm(target_dir: &std::path::Path, name: &str) -> PathBuf {
    target_dir
        .join("wasm32-wasip2/release")
        .join(format!("{name}.wasm"))
}

/// Builds `rust/test-guests` once per test process and returns the path of the
/// named guest's `.wasm`.
#[allow(dead_code)] // samples.rs does not use it
pub fn guest(name: &str) -> PathBuf {
    static DIR: OnceLock<PathBuf> = OnceLock::new();
    wasm(
        build_once(&DIR, "../../test-guests/Cargo.toml", "test-guests"),
        name,
    )
}

/// Builds the `plugins/` workspace once per test process and returns the path
/// of the named sample's `.wasm` (for example `moving_map`).
#[allow(dead_code)] // only samples.rs uses it
pub fn sample(name: &str) -> PathBuf {
    static DIR: OnceLock<PathBuf> = OnceLock::new();
    wasm(
        build_once(&DIR, "../../../plugins/Cargo.toml", "samples"),
        name,
    )
}
