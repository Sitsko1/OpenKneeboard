//! The exported C functions. The only module in the crate that may use `unsafe`.
//!
//! Every entry point catches panics: nothing unwinds into C++. A function that
//! returns a code returns `OKB_PLUGIN_INTERNAL_ERROR` (or null) after a panic,
//! and a `void` function does nothing more. A null pointer argument is an
//! error code (or a no-op for `void` functions), never undefined behavior.
#![allow(unsafe_code)]

use std::ffi::{c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::sync::{Arc, RwLock};

use ::okb_plugin_host::StopReason;
use ::okb_plugin_host::host::{Host, LogLevel, PageRejected, PluginHandle, PluginSink, PluginSpec};
use ::okb_plugin_host::{new_engine, validate_component};

use crate::parse_permissions;

/// Success; for `okb_plugin_page_message`, the request was queued and exactly
/// one `page_reply` will follow, or `stopped` (which fails it).
pub const OKB_PLUGIN_OK: i32 = 0;
/// `okb_plugin_page_message`: the queue is full; no `page_reply` will follow.
pub const OKB_PLUGIN_BUSY: i32 = 1;
/// `okb_plugin_page_message`: the plugin has stopped; no `page_reply` will follow.
pub const OKB_PLUGIN_STOPPED: i32 = 2;
/// A null pointer (other than an allowed one), or text that is not UTF-8.
pub const OKB_PLUGIN_INVALID_ARGUMENT: i32 = 3;
/// `permissions_json` is not a valid manifest `Permissions` object.
pub const OKB_PLUGIN_INVALID_PERMISSIONS: i32 = 4;
/// The bytes are not a component this host accepts with these permissions.
pub const OKB_PLUGIN_INVALID_COMPONENT: i32 = 5;
/// The host failed internally (for example a Rust panic, caught).
pub const OKB_PLUGIN_INTERNAL_ERROR: i32 = 6;

/// `stopped` reasons.
pub const OKB_PLUGIN_STOP_REQUESTED: i32 = 0;
pub const OKB_PLUGIN_STOP_MISSION_ENDED: i32 = 1;
pub const OKB_PLUGIN_STOP_OUT_OF_MEMORY: i32 = 2;
pub const OKB_PLUGIN_STOP_CPU_BUDGET: i32 = 3;
/// Any other trap; the message says what.
pub const OKB_PLUGIN_STOP_TRAP: i32 = 4;

/// `log` levels.
pub const OKB_PLUGIN_LOG_DEBUG: i32 = 0;
pub const OKB_PLUGIN_LOG_INFO: i32 = 1;
pub const OKB_PLUGIN_LOG_WARN: i32 = 2;
pub const OKB_PLUGIN_LOG_ERROR: i32 = 3;

/// The wasmtime engine and CPU-limit ticker shared by all plugins. Opaque; may
/// be used from any thread, concurrently.
#[allow(non_camel_case_types)]
pub struct okb_plugin_host(Host);

const _: fn() = || {
    fn sync<T: Sync + Send>() {}
    sync::<Host>();
};

/// A running plugin. Opaque; may move between threads, but calls on one handle
/// must be serialized.
#[allow(non_camel_case_types)]
pub struct okb_plugin(PluginHandle);

/// A UTF-8 string owned by this library (not NUL-terminated). Free it with
/// `okb_plugin_string_free`.
#[allow(non_camel_case_types)]
#[repr(C)]
pub struct okb_plugin_string {
    pub data: *mut c_char,
    pub len: usize,
}

impl okb_plugin_string {
    const EMPTY: Self = Self {
        data: ptr::null_mut(),
        len: 0,
    };
}

/// What to run. Every field is a UTF-8 `data` + byte-length pair, borrowed for
/// the duration of `okb_plugin_start`; `data` may be null only when the length
/// is 0.
#[allow(non_camel_case_types)]
#[repr(C)]
pub struct okb_plugin_spec {
    /// The plugin ID (names the worker thread).
    pub id: *const c_char,
    pub id_len: usize,
    /// Path of the component `.wasm`.
    pub wasm_path: *const c_char,
    pub wasm_path_len: usize,
    /// The plugin's own directory, preopened as `/data` with `StoragePluginDir`.
    pub data_dir: *const c_char,
    pub data_dir_len: usize,
    /// The manifest's `Permissions` object as JSON, for example
    /// `{"UITab":true,"NetHttp":{"Hosts":["example.com"]}}`.
    pub permissions_json: *const c_char,
    pub permissions_json_len: usize,
}

/// Where a plugin's output goes. Any callback may be null (ignored).
///
/// Contract:
/// - `okb_plugin_start` copies this struct: it may be freed once that returns
///   (the `context` it points to must stay valid as described below).
/// - Callbacks run on the plugin's worker thread, with these exceptions; two
///   callbacks may run at the same time, and some may run before
///   `okb_plugin_start` returns:
///   - `log` may be called from any thread (stdout/stderr lines come from a
///     shared runtime thread).
///   - `page_reply` (for requests still queued) and `stopped` (when the
///     worker does not finish in time) may run on the thread calling
///     `okb_plugin_stop`, before it returns. So the caller of
///     `okb_plugin_stop` must not hold a lock that its callbacks take.
/// - Callbacks must not block (post to a dispatcher instead) and must not call
///   any `okb_plugin_*` function on this plugin's handle: that deadlocks.
/// - `stopped` is called exactly once per started plugin, after the last
///   `page_reply`. No callback runs during or after `stopped`, so the context
///   may be freed there. `stopped` implicitly fails every request still
///   outstanding.
/// - If `okb_plugin_start` fails, `stopped` is never called and no callback
///   runs after it returns; the caller frees the context.
/// - String arguments are UTF-8 `data` + byte length, not NUL-terminated, and
///   borrowed for the duration of the call only.
#[allow(non_camel_case_types)]
#[repr(C)]
#[derive(Clone, Copy)]
pub struct okb_plugin_callbacks {
    /// Passed as the first argument of every callback.
    pub context: *mut c_void,
    /// `(context, page, message, message_len)`: a message for one page.
    pub post_to_page: Option<unsafe extern "C" fn(*mut c_void, u64, *const c_char, usize)>,
    /// `(context, message, message_len)`: a message for every page.
    pub post_to_all_pages: Option<unsafe extern "C" fn(*mut c_void, *const c_char, usize)>,
    /// `(context, request, ok, text, text_len)`: the one answer to a request
    /// queued by `okb_plugin_page_message`; `text` is the reply, or the error
    /// when `ok` is false.
    pub page_reply: Option<unsafe extern "C" fn(*mut c_void, u64, bool, *const c_char, usize)>,
    /// `(context, reason, message, message_len)`: `OKB_PLUGIN_STOP_*` and a
    /// human-readable description.
    pub stopped: Option<unsafe extern "C" fn(*mut c_void, i32, *const c_char, usize)>,
    /// `(context, level, message, message_len)`: `OKB_PLUGIN_LOG_*`.
    pub log: Option<unsafe extern "C" fn(*mut c_void, i32, *const c_char, usize)>,
}

/// Runs `f`; returns `fallback` if it panics.
fn guard<R>(fallback: R, f: impl FnOnce() -> R) -> R {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or(fallback)
}

/// # Safety
/// `data` is null, or points to `len` readable bytes that live for `'a`.
unsafe fn bytes_arg<'a, T>(data: *const T, len: usize) -> Option<&'a [T]> {
    if data.is_null() {
        return (len == 0).then_some(&[]);
    }
    if len.checked_mul(size_of::<T>())? > isize::MAX as usize || !data.is_aligned() {
        return None;
    }
    // SAFETY: non-null, aligned, in bounds, and readable for `'a` per the contract.
    Some(unsafe { std::slice::from_raw_parts(data, len) })
}

/// # Safety
/// As `bytes_arg`.
unsafe fn str_arg<'a>(data: *const c_char, len: usize) -> Option<&'a str> {
    // SAFETY: forwarded contract.
    let bytes = unsafe { bytes_arg(data.cast::<u8>(), len) }?;
    std::str::from_utf8(bytes).ok()
}

/// Stores `message` in `*out` if `out` is not null.
///
/// # Safety
/// `out` is null or valid for writes; its old value is overwritten, not freed.
unsafe fn write_string(out: *mut okb_plugin_string, message: String) {
    if out.is_null() {
        return;
    }
    let len = message.len();
    let data = Box::into_raw(message.into_bytes().into_boxed_slice()).cast::<c_char>();
    // SAFETY: valid for writes per the contract.
    unsafe { out.write(okb_plugin_string { data, len }) };
}

/// # Safety
/// `out` is null or valid for writes.
unsafe fn clear_string(out: *mut okb_plugin_string) {
    if !out.is_null() {
        // SAFETY: valid for writes per the contract.
        unsafe { out.write(okb_plugin_string::EMPTY) };
    }
}

/// Creates the host. Returns null on failure. Destroy with
/// `okb_plugin_host_destroy`.
#[unsafe(no_mangle)]
pub extern "C" fn okb_plugin_host_create() -> *mut okb_plugin_host {
    guard(ptr::null_mut(), || match Host::new() {
        Ok(host) => Box::into_raw(Box::new(okb_plugin_host(host))),
        Err(_) => ptr::null_mut(),
    })
}

/// Destroys the host. Plugins already started keep running until stopped.
///
/// # Safety
/// `host` is null or from `okb_plugin_host_create`, not used afterward.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_host_destroy(host: *mut okb_plugin_host) {
    if host.is_null() {
        return;
    }
    // SAFETY: from `Box::into_raw` in `okb_plugin_host_create`, freed once.
    let host = unsafe { Box::from_raw(host) };
    guard((), || drop(host));
}

/// Checks that `wasm` is a component that `permissions_json` allows. Returns
/// `OKB_PLUGIN_OK`, or another `OKB_PLUGIN_*` code with a message in
/// `*error_out`. `*error_out` (if not null) is always overwritten: empty on
/// success; free it with `okb_plugin_string_free`.
///
/// # Safety
/// `wasm` points to `len` bytes and `permissions_json` to `pj_len` bytes (each
/// may be null only with length 0); `error_out` is null or valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_validate(
    wasm: *const u8,
    len: usize,
    permissions_json: *const c_char,
    pj_len: usize,
    error_out: *mut okb_plugin_string,
) -> i32 {
    // SAFETY: `error_out` per the contract.
    unsafe { clear_string(error_out) };
    let result = guard(Err((OKB_PLUGIN_INTERNAL_ERROR, "panic".into())), || {
        // SAFETY: per the contract.
        let bytes = unsafe { bytes_arg(wasm, len) }
            .ok_or((OKB_PLUGIN_INVALID_ARGUMENT, "invalid wasm pointer".into()))?;
        // SAFETY: per the contract.
        let json = unsafe { str_arg(permissions_json, pj_len) }.ok_or((
            OKB_PLUGIN_INVALID_ARGUMENT,
            "permissions_json is not UTF-8".into(),
        ))?;
        let perms = parse_permissions(json).map_err(|e| (OKB_PLUGIN_INVALID_PERMISSIONS, e))?;
        let engine = new_engine().map_err(|e| (OKB_PLUGIN_INTERNAL_ERROR, format!("{e:#}")))?;
        validate_component(&engine, bytes, &perms)
            .map_err(|e| (OKB_PLUGIN_INVALID_COMPONENT, e.to_string()))
    });
    match result {
        Ok(()) => OKB_PLUGIN_OK,
        Err((code, message)) => {
            // SAFETY: `error_out` per the contract.
            unsafe { write_string(error_out, message) };
            code
        }
    }
}

/// Forwards to the C callbacks until revoked.
struct CallbackSink {
    callbacks: okb_plugin_callbacks,
    /// False once `okb_plugin_start` has failed: no callback after it returns.
    live: RwLock<bool>,
}

// SAFETY: the `okb_plugin_callbacks` contract makes the callbacks and their
// context callable from any thread, concurrently.
unsafe impl Send for CallbackSink {}
// SAFETY: as above.
unsafe impl Sync for CallbackSink {}

impl CallbackSink {
    fn call(&self, f: impl FnOnce(&okb_plugin_callbacks)) {
        let live = self.live.read().unwrap_or_else(|e| e.into_inner());
        if *live {
            f(&self.callbacks);
        }
    }

    /// Waits for callbacks in progress; none run afterward.
    fn revoke(&self) {
        *self.live.write().unwrap_or_else(|e| e.into_inner()) = false;
    }
}

impl PluginSink for CallbackSink {
    fn post_to_page(&self, page: u64, message: String) {
        self.call(|cb| {
            if let Some(f) = cb.post_to_page {
                // SAFETY: callable with its context per the callbacks contract;
                // `message` outlives the call.
                unsafe { f(cb.context, page, message.as_ptr().cast(), message.len()) }
            }
        });
    }

    fn post_to_all_pages(&self, message: String) {
        self.call(|cb| {
            if let Some(f) = cb.post_to_all_pages {
                // SAFETY: as in `post_to_page`.
                unsafe { f(cb.context, message.as_ptr().cast(), message.len()) }
            }
        });
    }

    fn page_reply(&self, request: u64, result: Result<String, String>) {
        let (ok, text) = match &result {
            Ok(text) => (true, text),
            Err(text) => (false, text),
        };
        self.call(|cb| {
            if let Some(f) = cb.page_reply {
                // SAFETY: as in `post_to_page`.
                unsafe { f(cb.context, request, ok, text.as_ptr().cast(), text.len()) }
            }
        });
    }

    fn stopped(&self, reason: &StopReason) {
        let code = match reason {
            StopReason::Requested => OKB_PLUGIN_STOP_REQUESTED,
            StopReason::MissionEnded => OKB_PLUGIN_STOP_MISSION_ENDED,
            StopReason::OutOfMemory => OKB_PLUGIN_STOP_OUT_OF_MEMORY,
            StopReason::CpuBudget => OKB_PLUGIN_STOP_CPU_BUDGET,
            StopReason::Trap(_) => OKB_PLUGIN_STOP_TRAP,
        };
        let message = reason.to_string();
        self.call(|cb| {
            if let Some(f) = cb.stopped {
                // SAFETY: as in `post_to_page`.
                unsafe { f(cb.context, code, message.as_ptr().cast(), message.len()) }
            }
        });
    }

    fn log(&self, level: LogLevel, message: &str) {
        let level = match level {
            LogLevel::Debug => OKB_PLUGIN_LOG_DEBUG,
            LogLevel::Info => OKB_PLUGIN_LOG_INFO,
            LogLevel::Warn => OKB_PLUGIN_LOG_WARN,
            LogLevel::Error => OKB_PLUGIN_LOG_ERROR,
        };
        self.call(|cb| {
            if let Some(f) = cb.log {
                // SAFETY: as in `post_to_page`.
                unsafe { f(cb.context, level, message.as_ptr().cast(), message.len()) }
            }
        });
    }
}

/// Validates and starts a plugin; returns once its `start` export has
/// succeeded. Returns null on failure, with a message in `*error_out`
/// (if not null; empty on success; free it with `okb_plugin_string_free`).
/// Stop the plugin with `okb_plugin_stop`.
///
/// Blocks: it reads and compiles the component, then waits for the guest's
/// `start`, which may use the per-call CPU budget plus the host time a call
/// may have excluded (up to an HTTP timeout, about 10 s). Call it off the UI
/// thread.
///
/// # Safety
/// `host` is a live `okb_plugin_host`; `spec` and `callbacks` point to valid
/// structs whose strings follow their docs; `callbacks` follows the
/// `okb_plugin_callbacks` contract until `stopped` (or until this returns null);
/// `error_out` is null or valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_start(
    host: *const okb_plugin_host,
    spec: *const okb_plugin_spec,
    callbacks: *const okb_plugin_callbacks,
    error_out: *mut okb_plugin_string,
) -> *mut okb_plugin {
    // SAFETY: `error_out` per the contract.
    unsafe { clear_string(error_out) };
    let result = guard(Err("panic".to_string()), || {
        // SAFETY: each is null or valid per the contract.
        let (host, spec, callbacks) = unsafe { (host.as_ref(), spec.as_ref(), callbacks.as_ref()) };
        let (Some(host), Some(spec), Some(callbacks)) = (host, spec, callbacks) else {
            return Err("null argument".to_string());
        };
        // SAFETY: the spec strings follow their docs per the contract.
        let strings = unsafe {
            (
                str_arg(spec.id, spec.id_len),
                str_arg(spec.wasm_path, spec.wasm_path_len),
                str_arg(spec.data_dir, spec.data_dir_len),
                str_arg(spec.permissions_json, spec.permissions_json_len),
            )
        };
        let (Some(id), Some(wasm_path), Some(data_dir), Some(json)) = strings else {
            return Err("a spec string is null or not UTF-8".to_string());
        };
        let spec = PluginSpec {
            id: id.to_owned(),
            wasm_path: wasm_path.into(),
            data_dir: data_dir.into(),
            permissions: parse_permissions(json)?,
        };
        let sink = Arc::new(CallbackSink {
            callbacks: *callbacks,
            live: RwLock::new(true),
        });
        let started = catch_unwind(AssertUnwindSafe(|| host.0.start(spec, sink.clone())));
        match started {
            Ok(Ok(handle)) => Ok(Box::into_raw(Box::new(okb_plugin(handle)))),
            Ok(Err(e)) => {
                sink.revoke();
                Err(e.to_string())
            }
            Err(_) => {
                sink.revoke();
                Err("panic".to_string())
            }
        }
    });
    result.unwrap_or_else(|message| {
        // SAFETY: `error_out` per the contract.
        unsafe { write_string(error_out, message) };
        ptr::null_mut()
    })
}

/// Queues a message for the plugin from `page`. Returns `OKB_PLUGIN_OK` (exactly
/// one `page_reply` for `request` follows, or `stopped`), `OKB_PLUGIN_BUSY`,
/// `OKB_PLUGIN_STOPPED`, or another code; on anything but `OKB_PLUGIN_OK` no
/// `page_reply` follows.
///
/// # Safety
/// `plugin` is null or a live `okb_plugin`; `message` points to `len` bytes
/// (null only with 0).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_page_message(
    plugin: *const okb_plugin,
    page: u64,
    request: u64,
    message: *const c_char,
    len: usize,
) -> i32 {
    guard(OKB_PLUGIN_INTERNAL_ERROR, || {
        // SAFETY: per the contract.
        let (plugin, message) = unsafe { (plugin.as_ref(), str_arg(message, len)) };
        let (Some(plugin), Some(message)) = (plugin, message) else {
            return OKB_PLUGIN_INVALID_ARGUMENT;
        };
        match plugin.0.page_message(page, request, message.to_owned()) {
            Ok(()) => OKB_PLUGIN_OK,
            Err(PageRejected::Busy) => OKB_PLUGIN_BUSY,
            Err(PageRejected::Stopped) => OKB_PLUGIN_STOPPED,
        }
    })
}

/// Queues a DCS event; dropped without `SimDcsRead`, or if an argument is
/// invalid.
///
/// # Safety
/// `plugin` is null or a live `okb_plugin`; each string points to its length
/// in bytes (null only with 0).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_dcs_event(
    plugin: *const okb_plugin,
    name: *const c_char,
    name_len: usize,
    payload: *const c_char,
    payload_len: usize,
) {
    guard((), || {
        // SAFETY: per the contract.
        let args = unsafe {
            (
                plugin.as_ref(),
                str_arg(name, name_len),
                str_arg(payload, payload_len),
            )
        };
        if let (Some(plugin), Some(name), Some(payload)) = args {
            plugin.0.dcs_event(name.to_owned(), payload.to_owned());
        }
    });
}

/// Sets the page IDs that `ui.pages` returns to the plugin.
///
/// # Safety
/// `plugin` is null or a live `okb_plugin`; `pages` points to `len` IDs (null
/// only with 0).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_set_pages(
    plugin: *const okb_plugin,
    pages: *const u64,
    len: usize,
) {
    guard((), || {
        // SAFETY: per the contract.
        let (plugin, pages) = unsafe { (plugin.as_ref(), bytes_arg(pages, len)) };
        if let (Some(plugin), Some(pages)) = (plugin, pages) {
            plugin.0.set_pages(pages.to_vec());
        }
    });
}

/// Stops the plugin and frees the handle; `stopped` has been called when this
/// returns. Waits for the call in progress and the guest's `stop`, up to the
/// join timeout (twice the per-call CPU budget plus 1 s, 1.2 s today); a
/// worker still busy then is detached. `page_reply` for queued requests, and
/// `stopped` on timeout, run on the calling thread before this returns. Call
/// it off the UI thread, never from inside a callback, and without holding a
/// lock the callbacks take.
///
/// # Safety
/// `plugin` is null or from `okb_plugin_start`, not used afterward.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_stop(plugin: *mut okb_plugin) {
    if plugin.is_null() {
        return;
    }
    // SAFETY: from `Box::into_raw` in `okb_plugin_start`, freed once.
    let plugin = unsafe { Box::from_raw(plugin) };
    guard((), || plugin.0.stop());
}

/// Frees a string from this library and empties `*s`. Null `s` or an empty
/// string is fine.
///
/// # Safety
/// `s` is null, or points to an `okb_plugin_string` that is empty or was
/// filled by this library and not freed since.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn okb_plugin_string_free(s: *mut okb_plugin_string) {
    // SAFETY: null or valid per the contract.
    let Some(s) = (unsafe { s.as_mut() }) else {
        return;
    };
    let string = std::mem::replace(s, okb_plugin_string::EMPTY);
    if !string.data.is_null() {
        let slice = ptr::slice_from_raw_parts_mut(string.data.cast::<u8>(), string.len);
        // SAFETY: from `Box::into_raw` of a boxed byte slice in `write_string`, freed once.
        guard((), || drop(unsafe { Box::from_raw(slice) }));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn validate(wasm: &[u8], json: &str) -> (i32, String) {
        let mut error = okb_plugin_string::EMPTY;
        // SAFETY: valid slices and an out-pointer to a local.
        let code = unsafe {
            okb_plugin_validate(
                wasm.as_ptr(),
                wasm.len(),
                json.as_ptr().cast(),
                json.len(),
                &mut error,
            )
        };
        let message = if error.data.is_null() {
            String::new()
        } else {
            // SAFETY: filled by `okb_plugin_validate`.
            let bytes = unsafe { std::slice::from_raw_parts(error.data.cast::<u8>(), error.len) };
            String::from_utf8(bytes.to_vec()).unwrap()
        };
        // SAFETY: filled by `okb_plugin_validate`.
        unsafe { okb_plugin_string_free(&mut error) };
        assert!(error.data.is_null());
        (code, message)
    }

    #[test]
    fn malformed_permissions_is_an_error_code() {
        let (code, message) = validate(b"", "{");
        assert_eq!(code, OKB_PLUGIN_INVALID_PERMISSIONS);
        assert!(!message.is_empty());
    }

    #[test]
    fn garbage_is_an_invalid_component() {
        let (code, message) = validate(&[0xde, 0xad, 0xbe, 0xef, 1, 2, 3], "{}");
        assert_eq!(code, OKB_PLUGIN_INVALID_COMPONENT);
        assert!(!message.is_empty());
    }

    #[test]
    fn null_arguments_are_error_codes() {
        // SAFETY: null pointers with nonzero lengths are rejected, not read.
        unsafe {
            assert_eq!(
                okb_plugin_validate(ptr::null(), 4, ptr::null(), 0, ptr::null_mut()),
                OKB_PLUGIN_INVALID_ARGUMENT
            );
            assert_eq!(
                okb_plugin_page_message(ptr::null(), 1, 1, ptr::null(), 0),
                OKB_PLUGIN_INVALID_ARGUMENT
            );
            let mut error = okb_plugin_string::EMPTY;
            assert!(okb_plugin_start(ptr::null(), ptr::null(), ptr::null(), &mut error).is_null());
            assert!(!error.data.is_null());
            okb_plugin_string_free(&mut error);
            okb_plugin_dcs_event(ptr::null(), ptr::null(), 0, ptr::null(), 0);
            okb_plugin_set_pages(ptr::null(), ptr::null(), 0);
            okb_plugin_stop(ptr::null_mut());
            okb_plugin_host_destroy(ptr::null_mut());
            okb_plugin_string_free(ptr::null_mut());
        }
    }

    #[test]
    fn start_failure_reports_and_never_calls_back() {
        unsafe extern "C" fn never(_: *mut c_void, _: i32, _: *const c_char, _: usize) {
            panic!("no callback after a failed start");
        }
        let host = okb_plugin_host_create();
        assert!(!host.is_null());
        let path = "does-not-exist.wasm";
        let json = "{}";
        let spec = okb_plugin_spec {
            id: ptr::null(),
            id_len: 0,
            wasm_path: path.as_ptr().cast(),
            wasm_path_len: path.len(),
            data_dir: ptr::null(),
            data_dir_len: 0,
            permissions_json: json.as_ptr().cast(),
            permissions_json_len: json.len(),
        };
        let callbacks = okb_plugin_callbacks {
            context: ptr::null_mut(),
            post_to_page: None,
            post_to_all_pages: None,
            page_reply: None,
            stopped: Some(never),
            log: None,
        };
        let mut error = okb_plugin_string::EMPTY;
        // SAFETY: live host, valid structs, out-pointer to a local.
        unsafe {
            assert!(okb_plugin_start(host, &spec, &callbacks, &mut error).is_null());
            assert!(error.len > 0);
            okb_plugin_string_free(&mut error);
            okb_plugin_host_destroy(host);
        }
    }
}
