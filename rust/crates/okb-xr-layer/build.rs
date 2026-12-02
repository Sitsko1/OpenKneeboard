use std::path::PathBuf;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=OpenKneeboard-OpenXR-Rust.def");
    // Identity from CMake (src/identity.rs reads these with option_env!).
    for var in [
        "OKB_OPENXR_LAYER_NAME",
        "OKB_OPENXR_LAYER_DESCRIPTION",
        "OKB_OPENXR_LAYER_IMPL_VERSION",
        "OKB_REVERSE_DOMAIN",
        "OKB_VERSION_MAJOR",
        "OKB_VERSION_MINOR",
        "OKB_VERSION_PATCH",
        "OKB_VERSION_BUILD",
    ] {
        println!("cargo:rerun-if-env-changed={var}");
    }
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        let dir = std::env::var("CARGO_MANIFEST_DIR").unwrap();
        println!("cargo:rustc-cdylib-link-arg=/DEF:{dir}/OpenKneeboard-OpenXR-Rust.def");
        // CMake ships the PDB renamed; make the debug directory name match.
        let bits = std::env::var("CARGO_CFG_TARGET_POINTER_WIDTH").unwrap();
        println!("cargo:rustc-cdylib-link-arg=/PDBALTPATH:OpenKneeboard-OpenXR-Rust{bits}.pdb");
    }
    compile_sprite_shaders();
    compile_sprite_batch_shaders();
}

/// fxc from `OKB_FXC` (set by CMake), else the newest Windows 10 SDK's x64 fxc.
fn find_fxc() -> PathBuf {
    find_sdk_tool("OKB_FXC", "fxc.exe")
}

/// dxc from `OKB_DXC` (set by CMake), else the newest Windows 10 SDK's x64 dxc.
fn find_dxc() -> PathBuf {
    find_sdk_tool("OKB_DXC", "dxc.exe")
}

/// `exe` from the `var` environment variable, else the newest Windows 10 SDK's `x64\exe`.
fn find_sdk_tool(var: &str, exe: &str) -> PathBuf {
    println!("cargo:rerun-if-env-changed={var}");
    if let Some(tool) = std::env::var_os(var) {
        return tool.into();
    }
    let root = std::env::var_os("ProgramFiles(x86)")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(r"C:\Program Files (x86)"))
        .join(r"Windows Kits\10\bin");
    let mut sdks: Vec<_> = std::fs::read_dir(&root)
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|e| {
            let version: Vec<u32> = e
                .file_name()
                .to_str()?
                .split('.')
                .map(str::parse)
                .collect::<Result<_, _>>()
                .ok()?;
            let tool = e.path().join("x64").join(exe);
            tool.is_file().then_some((version, tool))
        })
        .collect();
    sdks.sort();
    sdks.pop().map(|(_, tool)| tool).unwrap_or_else(|| {
        panic!("{exe} not found: set {var}, or install a Windows 10 SDK with x64\\{exe}")
    })
}

/// `src/shaders/Sprite.hlsl`, with the fxc flags from `src/shaders/CMakeLists.txt`.
fn compile_sprite_shaders() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let source = manifest.join("../../../src/shaders/Sprite.hlsl");
    println!("cargo:rerun-if-changed={}", source.display());
    let out = PathBuf::from(std::env::var("OUT_DIR").unwrap());
    let fxc = find_fxc();
    for (profile, entry, file) in [
        ("vs_5_0", "SpriteVertexShader", "sprite_vs.dxbc"),
        ("ps_5_0", "SpritePixelShader", "sprite_ps.dxbc"),
    ] {
        let status = Command::new(&fxc)
            .args(["/nologo", "/T", profile, "/E", entry, "/Fo"])
            .arg(out.join(file))
            .arg(&source)
            .status()
            .unwrap_or_else(|e| panic!("failed to run {}: {e}", fxc.display()));
        assert!(status.success(), "fxc failed for {entry}: {status}");
    }
}

/// `src/shaders/SpriteBatch.hlsl`, with the release dxc flags of the DXIL
/// targets in `src/shaders/CMakeLists.txt`.
fn compile_sprite_batch_shaders() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let source = manifest.join("../../../src/shaders/SpriteBatch.hlsl");
    println!("cargo:rerun-if-changed={}", source.display());
    let out = PathBuf::from(std::env::var("OUT_DIR").unwrap());
    let dxc = find_dxc();
    for (profile, entry, file) in [
        ("vs_5_1", "SpriteVertexShader", "sprite_batch_vs.dxil"),
        ("ps_5_1", "SpritePixelShader", "sprite_batch_ps.dxil"),
    ] {
        let status = Command::new(&dxc)
            .args(["-E", entry, "-T", profile, "-Fo"])
            .arg(out.join(file))
            .arg(&source)
            .status()
            .unwrap_or_else(|e| panic!("failed to run {}: {e}", dxc.display()));
        assert!(status.success(), "dxc failed for {entry}: {status}");
    }
}
