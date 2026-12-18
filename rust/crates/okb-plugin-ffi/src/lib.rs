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

/// Most `NetHttp` hosts one plugin may list.
const MAX_HOSTS: usize = 32;

/// A plain ASCII host name (IPv4 literals included): dot-separated labels of
/// 1-63 letters, digits and `-`, no label starting or ending with `-`, at
/// most 253 bytes. No scheme, port, path, wildcard, whitespace or trailing dot.
fn is_host_name(host: &str) -> bool {
    host.len() <= 253
        && host.split('.').all(|label| {
            (1..=63).contains(&label.len())
                && label
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b == b'-')
                && !label.starts_with('-')
                && !label.ends_with('-')
        })
}

/// Refuses hosts the consent dialog could not show faithfully or that could
/// never match a request.
fn check_hosts(hosts: &[String]) -> Result<(), String> {
    if hosts.len() > MAX_HOSTS {
        return Err(format!(
            "invalid permissions: NetHttp lists {} hosts; at most {MAX_HOSTS} are allowed",
            hosts.len()
        ));
    }
    for (i, host) in hosts.iter().enumerate() {
        if !is_host_name(host) {
            return Err(format!(
                "invalid permissions: NetHttp host {host:?} is not a plain host name \
                 (no scheme, port, path or wildcard)"
            ));
        }
        if hosts[..i].iter().any(|h| h.eq_ignore_ascii_case(host)) {
            return Err(format!(
                "invalid permissions: NetHttp host {host:?} is listed twice"
            ));
        }
    }
    Ok(())
}

/// Parses `permissions_json` (the manifest's `Permissions` shape: `UITab`,
/// `StoragePluginDir`, `NetHttp: { Hosts }`, `SimDcsRead`; every key optional,
/// unknown keys rejected). Hosts must pass `check_hosts`.
fn parse_permissions(json: &str) -> Result<Permissions, String> {
    let p: PermissionsJson =
        serde_json::from_str(json).map_err(|e| format!("invalid permissions: {e}"))?;
    if let Some(n) = &p.net_http {
        check_hosts(&n.hosts)?;
    }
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

    fn hosts_json(hosts: &[&str]) -> String {
        format!(
            r#"{{"NetHttp":{{"Hosts":{}}}}}"#,
            serde_json::to_string(hosts).unwrap()
        )
    }

    #[test]
    fn plain_hostnames_and_ipv4_are_accepted() {
        let long_label = "a".repeat(63);
        let long_name = [
            &*"b".repeat(63),
            &"c".repeat(63),
            &"d".repeat(63),
            &"e".repeat(61),
        ]
        .join(".");
        assert_eq!(long_name.len(), 253);
        for host in [
            "api.example.com",
            "127.0.0.1",
            "localhost",
            "API.Example.COM",
            "a-b.c0",
            &long_label,
            &long_name,
        ] {
            assert!(parse_permissions(&hosts_json(&[host])).is_ok(), "{host:?}");
        }
        let many: Vec<String> = (0..32).map(|i| format!("h{i}.example.com")).collect();
        let many: Vec<&str> = many.iter().map(String::as_str).collect();
        assert!(parse_permissions(&hosts_json(&many)).is_ok());
    }

    #[test]
    fn host_syntax_is_checked() {
        let long_label = "a".repeat(64);
        let long_name = [
            "b".repeat(63),
            "c".repeat(63),
            "d".repeat(63),
            "e".repeat(62),
        ]
        .join(".");
        for host in [
            "",
            "https://x.com",
            "x.com:443",
            "x.com/path",
            "*.x.com",
            "x.com.",
            ".x.com",
            "x..com",
            "-x.com",
            "x-.com",
            "x .com",
            " x.com",
            "x.com\n",
            "\u{202e}x.com",
            "exämple.com",
            "[::1]",
            "user@x.com",
            &long_label,
            &long_name,
        ] {
            let err = parse_permissions(&hosts_json(&[host])).unwrap_err();
            assert!(err.contains("host"), "{host:?}: {err}");
        }
    }

    #[test]
    fn duplicate_and_too_many_hosts_are_refused() {
        assert!(parse_permissions(&hosts_json(&["a.com", "a.com"])).is_err());
        assert!(parse_permissions(&hosts_json(&["a.com", "A.com"])).is_err());
        let many: Vec<String> = (0..33).map(|i| format!("h{i}.example.com")).collect();
        let many: Vec<&str> = many.iter().map(String::as_str).collect();
        assert!(parse_permissions(&hosts_json(&many)).is_err());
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
