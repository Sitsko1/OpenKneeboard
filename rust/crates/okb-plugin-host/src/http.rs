//! `net.http`: the exact-host allow-list and limits on outgoing requests.

use std::time::Duration;

use http::uri::Scheme;
use http_body_util::{BodyExt, Limited};
use wasmtime_wasi_http::{Error, RequestOptions, WasiBody, WasiHttpHooks, default_send_request};

use crate::limits;

/// Whether a plugin with `hosts` may request `url`.
///
/// HTTPS to a listed host; plain HTTP only to `localhost` or `127.0.0.1`, and
/// only when listed. The host must equal a listed name (ASCII case ignored):
/// no subdomain or suffix match, and a trailing dot does not match. Any port
/// is allowed on a listed host: the host name is what the user approved. URLs
/// with userinfo (`user@host`) are refused.
///
/// Accepted risk: a listed HTTPS name may resolve to a loopback or LAN
/// address; TLS verification of the certificate for the listed name is the
/// mitigation, and plain HTTP is limited to the loopback names above.
///
/// Each phase of a request (connect, first byte, between bytes) times out at
/// `HTTP_TIMEOUT`, but there is no total deadline per request: a body read
/// across several guest calls is bounded only by each call's budget
/// (`CALL_BUDGET` plus at most `MAX_HOST_TIME_PER_CALL` of host time).
pub fn is_allowed(url: &http::Uri, hosts: &[String]) -> bool {
    let Some(authority) = url.authority() else {
        return false;
    };
    if authority.as_str().contains('@') {
        return false;
    }
    let host = authority.host();
    let listed = hosts.iter().any(|h| h.eq_ignore_ascii_case(host));
    match url.scheme() {
        Some(s) if *s == Scheme::HTTPS => listed,
        Some(s) if *s == Scheme::HTTP => {
            listed && (host.eq_ignore_ascii_case("localhost") || host == "127.0.0.1")
        }
        _ => false,
    }
}

/// The `wasi:http` hooks of one plugin: the allow-list, the timeout and the
/// response cap. Redirects are not followed: the guest sees the 3xx.
pub(crate) struct Hooks {
    pub hosts: Vec<String>,
}

/// The guest's timeout, or `HTTP_TIMEOUT` if that is shorter or unset.
fn clamp(timeout: Option<Duration>) -> Option<Duration> {
    Some(timeout.map_or(limits::HTTP_TIMEOUT, |t| t.min(limits::HTTP_TIMEOUT)))
}

type ResponseFuture = Box<
    dyn Future<
            Output = wasmtime_wasi_http::Result<(
                http::Response<WasiBody>,
                Box<dyn Future<Output = wasmtime_wasi_http::Result<()>> + Send>,
            )>,
        > + Send,
>;

impl WasiHttpHooks for Hooks {
    fn send_request(
        &mut self,
        request: http::Request<WasiBody>,
        options: Option<RequestOptions>,
        _fut: Box<dyn Future<Output = wasmtime_wasi_http::Result<()>> + Send>,
    ) -> ResponseFuture {
        if !is_allowed(request.uri(), &self.hosts) {
            return Box::new(async { Err(Error::HttpRequestDenied) });
        }
        let options = options.unwrap_or_default();
        let options = RequestOptions {
            connect_timeout: clamp(options.connect_timeout),
            first_byte_timeout: clamp(options.first_byte_timeout),
            between_bytes_timeout: clamp(options.between_bytes_timeout),
        };
        Box::new(async move {
            let (response, io) = default_send_request(request, Some(options)).await?;
            let response = response.map(|body| {
                Limited::new(body, limits::HTTP_MAX_RESPONSE_BYTES)
                    .map_err(|e| match e.downcast::<Error>() {
                        Ok(e) => *e,
                        Err(_) => Error::HttpResponseBodySize(Some(
                            limits::HTTP_MAX_RESPONSE_BYTES as u64,
                        )),
                    })
                    .boxed_unsync()
            });
            Ok((response, Box::new(io) as Box<dyn Future<Output = _> + Send>))
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn allowed(url: &str, hosts: &[&str]) -> bool {
        let hosts: Vec<String> = hosts.iter().map(|h| h.to_string()).collect();
        is_allowed(&url.parse().unwrap(), &hosts)
    }

    #[test]
    fn allows_https_listed() {
        assert!(allowed("https://example.com/a?b", &["example.com"]));
        assert!(allowed("https://example.com:8443/", &["example.com"]));
        assert!(allowed("https://Example.COM/", &["example.com"]));
    }

    #[test]
    fn refuses_https_unlisted() {
        assert!(!allowed("https://example.org/", &["example.com"]));
        assert!(!allowed("https://example.com/", &[]));
    }

    #[test]
    fn refuses_http_non_localhost() {
        assert!(!allowed("http://example.com/", &["example.com"]));
        assert!(!allowed("http://10.0.0.1/", &["10.0.0.1"]));
    }

    #[test]
    fn allows_http_localhost_listed() {
        assert!(allowed("http://localhost:8080/", &["localhost"]));
        assert!(allowed("http://127.0.0.1:8080/", &["127.0.0.1"]));
        assert!(allowed("https://localhost/", &["localhost"]));
    }

    #[test]
    fn refuses_http_localhost_unlisted() {
        assert!(!allowed("http://localhost/", &["example.com"]));
        assert!(!allowed("http://127.0.0.1/", &["localhost"]));
        assert!(!allowed("http://localhost/", &["127.0.0.1"]));
    }

    #[test]
    fn host_match_is_exact() {
        assert!(!allowed("https://evil.example.com/", &["example.com"]));
        assert!(!allowed("https://example.com.evil.net/", &["example.com"]));
        assert!(!allowed("https://example.com./", &["example.com"]));
        assert!(!allowed("https://xexample.com/", &["example.com"]));
    }

    #[test]
    fn refuses_userinfo_and_other_schemes() {
        assert!(!allowed("https://user@example.com/", &["example.com"]));
        assert!(!allowed("https://example.com@evil.net/", &["example.com"]));
        assert!(!allowed("https://u:p@example.com/", &["example.com"]));
        assert!(!allowed("ftp://example.com/", &["example.com"]));
        assert!(!allowed("/relative", &["example.com"]));
    }
}
