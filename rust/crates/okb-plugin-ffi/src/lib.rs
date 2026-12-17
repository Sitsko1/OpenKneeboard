//! C ABI over `okb-plugin-host` (`OpenKneeboard-PluginHost.dll`, header
//! `include/okb_plugin_ffi.h`). Loaded only by the app; x64 only.
//!
//! `unsafe` is confined to the `ffi` module.

mod ffi;

use okb_plugin_host::Permissions;
use serde::Deserialize;

/// The manifest's `Permissions` object, as the app passes it.
#[derive(Deserialize)]
#[serde(deny_unknown_fields, rename_all = "PascalCase")]
struct PermissionsJson {
    #[serde(rename = "UITab", default)]
    ui_tab: bool,
    #[serde(default)]
    storage_plugin_dir: bool,
    net_http: Option<NetHttpJson>,
    #[serde(default)]
    sim_dcs_read: bool,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields, rename_all = "PascalCase")]
struct NetHttpJson {
    hosts: Vec<String>,
}

/// Parses `permissions_json` (the manifest's `Permissions` shape: `UITab`,
/// `StoragePluginDir`, `NetHttp: { Hosts }`, `SimDcsRead`; every key optional,
/// unknown keys rejected).
fn parse_permissions(json: &str) -> Result<Permissions, String> {
    let p: PermissionsJson =
        serde_json::from_str(json).map_err(|e| format!("invalid permissions: {e}"))?;
    Ok(Permissions {
        ui_tab: p.ui_tab,
        storage_plugin_dir: p.storage_plugin_dir,
        net_http_hosts: p.net_http.map(|n| n.hosts),
        sim_dcs_read: p.sim_dcs_read,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn empty_object_is_default() {
        assert_eq!(parse_permissions("{}").unwrap(), Permissions::default());
    }

    #[test]
    fn net_http_hosts() {
        let perms = parse_permissions(r#"{"NetHttp":{"Hosts":["a"]}}"#).unwrap();
        assert_eq!(perms.net_http_hosts, Some(vec!["a".to_string()]));
        assert!(!perms.ui_tab);
    }

    #[test]
    fn every_flag() {
        let perms = parse_permissions(
            r#"{"UITab":true,"StoragePluginDir":true,"SimDcsRead":true,"NetHttp":{"Hosts":[]}}"#,
        )
        .unwrap();
        assert_eq!(
            perms,
            Permissions {
                ui_tab: true,
                storage_plugin_dir: true,
                net_http_hosts: Some(vec![]),
                sim_dcs_read: true,
            }
        );
    }

    #[test]
    fn malformed_is_an_error() {
        for bad in [
            "",
            "{",
            "[]",
            r#"{"UITab":1}"#,
            r#"{"NetHttp":{}}"#,
            r#"{"Typo":true}"#,
        ] {
            assert!(parse_permissions(bad).is_err(), "{bad:?}");
        }
    }
}
