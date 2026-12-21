//! JSON and line storage in the plugin data directory.
use serde::{Serialize, de::DeserializeOwned};
use std::{
    fs::{self, OpenOptions},
    io::Write,
    path::Path,
};

pub const DATA_DIR: &str = "/data";

pub fn read_json_in<T: DeserializeOwned>(root: &Path, name: &str) -> Option<T> {
    serde_json::from_slice(&fs::read(root.join(name)).ok()?).ok()
}

/// Writes `<name>.tmp` then renames it over `<name>`.
pub fn write_json_in<T: Serialize>(root: &Path, name: &str, value: &T) -> std::io::Result<()> {
    let tmp = root.join(format!("{name}.tmp"));
    fs::write(&tmp, serde_json::to_vec(value)?)?;
    fs::rename(&tmp, root.join(name))
}

pub fn append_line_in(root: &Path, name: &str, line: &str) -> std::io::Result<()> {
    let mut f = OpenOptions::new()
        .create(true)
        .append(true)
        .open(root.join(name))?;
    writeln!(f, "{line}")
}

pub fn read_json<T: DeserializeOwned>(name: &str) -> Option<T> {
    read_json_in(Path::new(DATA_DIR), name)
}

pub fn write_json<T: Serialize>(name: &str, value: &T) -> std::io::Result<()> {
    write_json_in(Path::new(DATA_DIR), name, value)
}

pub fn append_line(name: &str, line: &str) -> std::io::Result<()> {
    append_line_in(Path::new(DATA_DIR), name, line)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip_and_failures() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        assert_eq!(read_json_in::<Vec<i32>>(root, "a.json"), None);
        write_json_in(root, "a.json", &vec![1, 2]).unwrap();
        assert_eq!(read_json_in::<Vec<i32>>(root, "a.json"), Some(vec![1, 2]));
        assert!(!root.join("a.json.tmp").exists());
        std::fs::write(root.join("b.json"), "{").unwrap();
        assert_eq!(read_json_in::<Vec<i32>>(root, "b.json"), None);
        append_line_in(root, "log.txt", "x").unwrap();
        append_line_in(root, "log.txt", "y").unwrap();
        assert_eq!(
            std::fs::read_to_string(root.join("log.txt")).unwrap(),
            "x\ny\n"
        );
    }
}
