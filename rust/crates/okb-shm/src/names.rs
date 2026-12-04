//! SHM object names. `active_consumers` is byte-identical to C++ `ActiveConsumers::GetSHMPath()`.

use crate::{v2, wire};

/// Application version, as embedded in the object names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Version {
    pub major: u32,
    pub minor: u32,
    pub patch: u32,
    pub build: u32,
}

/// Names of the named kernel objects used by the SHM transport.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Names {
    pub frames: String,
    pub active_consumers: String,
}

impl Names {
    pub fn new(reverse_domain: &str, v: Version) -> Self {
        let Version {
            major,
            minor,
            patch,
            build,
        } = v;
        let prefix = format!("{reverse_domain}/{major}.{minor}.{patch}.{build}");
        Self {
            // The `-v2` suffix keeps releases that use an older format from finding it.
            frames: format!("{prefix}-s{:x}-v2", v2::SHM_SIZE),
            active_consumers: format!(
                "{reverse_domain}/{major}.{minor}.{patch}.{build}/ActiveConsumers-s{:x}",
                size_of::<wire::ActiveConsumers>()
            ),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_format() {
        let n = Names::new(
            "com.openkneeboard",
            Version {
                major: 1,
                minor: 13,
                patch: 0,
                build: 0,
            },
        );
        assert_eq!(
            n.frames,
            format!("com.openkneeboard/1.13.0.0-s{:x}-v2", v2::SHM_SIZE)
        );
        assert_eq!(
            n.active_consumers,
            format!(
                "com.openkneeboard/1.13.0.0/ActiveConsumers-s{:x}",
                size_of::<wire::ActiveConsumers>()
            )
        );
    }
}
