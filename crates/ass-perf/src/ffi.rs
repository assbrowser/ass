//! C ABI exports for Chromium 158 (`rust_static_library("ass_perf_rs")`).
//!
//! All string/JSON inputs are explicit `(ptr, len)` UTF-8 byte slices with fail-closed
//! bounds clamping and strict null/UTF-8 checks. Heap outputs are allocated via
//! `Box<[u8]>` and must be released by C++ with [`ass_perf_bytes_free`].

use std::ffi::c_char;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::slice;

use serde::Deserialize;

use crate::importer::{
    MAX_IMPORT_BYTES, parse_bookmarks_html, parse_bookmarks_json, parse_safari_bookmarks_xml,
};
use crate::navigation::{SpaceRouteRule, clean_url, resolve_bang, route_space};
use crate::search::{SearchError, rank_candidates_json};
use crate::shield::{ShieldDecision, ShieldLevel, evaluate_request, is_allowlisted, rule_count};

const MAX_URL_INPUT_BYTES: usize = 64 * 1024;
const MAX_HOST_INPUT_BYTES: usize = 1024;
const MAX_QUERY_INPUT_BYTES: usize = 1024;
const MAX_SEARCH_JSON_BYTES: usize = 8 * 1024 * 1024;
const MAX_ALLOWLIST_BYTES: usize = 256 * 1024;
const MAX_ATC_RULES_JSON_BYTES: usize = 256 * 1024;
const MAX_BROWSER_NAME_BYTES: usize = 64;

const ERR_INVALID_ARGS: i32 = -1;
const ERR_TOO_LARGE: i32 = -2;
const ERR_INVALID_UTF8: i32 = -3;
const ERR_INVALID_DATA: i32 = -5;
const ERR_PANIC: i32 = -99;

unsafe fn read_utf8<'a>(ptr: *const c_char, len: usize, max_bytes: usize) -> Result<&'a str, i32> {
    if len == 0 {
        return Ok("");
    }
    if ptr.is_null() {
        return Err(ERR_INVALID_ARGS);
    }
    if len > max_bytes {
        return Err(ERR_TOO_LARGE);
    }
    // SAFETY: caller guarantees `ptr` points to at least `len` readable bytes.
    let bytes = unsafe { slice::from_raw_parts(ptr.cast::<u8>(), len) };
    std::str::from_utf8(bytes).map_err(|_| ERR_INVALID_UTF8)
}

unsafe fn init_out_bytes(out_ptr: *mut *mut u8, out_len: *mut usize) {
    if !out_ptr.is_null() {
        // SAFETY: caller guarantees valid writable pointer when non-null.
        unsafe { *out_ptr = ptr::null_mut() };
    }
    if !out_len.is_null() {
        // SAFETY: caller guarantees valid writable pointer when non-null.
        unsafe { *out_len = 0 };
    }
}

unsafe fn write_out_bytes(bytes: Vec<u8>, out_ptr: *mut *mut u8, out_len: *mut usize) -> bool {
    if out_ptr.is_null() || out_len.is_null() {
        return false;
    }
    if bytes.is_empty() {
        // SAFETY: `out_ptr` and `out_len` checked non-null above.
        unsafe {
            *out_ptr = ptr::null_mut();
            *out_len = 0;
        }
        return true;
    }
    let boxed = bytes.into_boxed_slice();
    let len = boxed.len();
    let raw = Box::into_raw(boxed).cast::<u8>();
    // SAFETY: `out_ptr` and `out_len` checked non-null above.
    unsafe {
        *out_ptr = raw;
        *out_len = len;
    }
    true
}

/// Frees a byte buffer previously allocated by an `ass_perf_*` FFI call.
///
/// # Safety
/// `ptr` and `len` must match a non-freed buffer returned by `ass_perf_*`, or `ptr` may be null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_bytes_free(ptr: *mut u8, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `ptr` and `len` originate from `Box::into_raw(vec.into_boxed_slice())`.
        let slice_ptr = ptr::slice_from_raw_parts_mut(ptr, len);
        unsafe { drop(Box::from_raw(slice_ptr)) };
    }));
}

/// Evaluates an HTTP(S) request against the compiled Shield engine.
///
/// Returns `0` (allow), `1` (block), or `2` (rewrite URL into `out_cleaned_ptr`/`out_cleaned_len`).
///
/// # Safety
/// Pointer/length pairs must refer to valid UTF-8 buffers or have zero length.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_shield_evaluate(
    url_ptr: *const c_char,
    url_len: usize,
    first_party_host_ptr: *const c_char,
    first_party_host_len: usize,
    resource_type: u8,
    level: u8,
    strip_tracking: bool,
    out_cleaned_ptr: *mut *mut u8,
    out_cleaned_len: *mut usize,
) -> u8 {
    // SAFETY: initializes output slots if non-null before panic guard.
    unsafe { init_out_bytes(out_cleaned_ptr, out_cleaned_len) };

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` checks non-null and max bounds before slicing.
        let Ok(url) = (unsafe { read_utf8(url_ptr, url_len, MAX_URL_INPUT_BYTES) }) else {
            return 0;
        };
        // SAFETY: `read_utf8` checks non-null and max bounds before slicing.
        let Ok(fp_host) = (unsafe {
            read_utf8(
                first_party_host_ptr,
                first_party_host_len,
                MAX_HOST_INPUT_BYTES,
            )
        }) else {
            return 0;
        };

        match evaluate_request(
            url,
            fp_host,
            resource_type,
            ShieldLevel::from_u8(level),
            strip_tracking,
        ) {
            ShieldDecision::Allow => 0,
            ShieldDecision::Block => 1,
            ShieldDecision::RewriteUrl(cleaned) => {
                // SAFETY: `write_out_bytes` validates non-null out pointers.
                if unsafe {
                    write_out_bytes(cleaned.into_bytes(), out_cleaned_ptr, out_cleaned_len)
                } {
                    2
                } else {
                    0
                }
            }
        }
    }))
    .unwrap_or(0)
}

/// Checks whether `host` matches any newline-separated pattern in `allowlist`.
///
/// # Safety
/// Pointer/length pairs must refer to valid buffers or have zero length.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_shield_is_allowlisted(
    host_ptr: *const c_char,
    host_len: usize,
    allowlist_lines_ptr: *const c_char,
    allowlist_lines_len: usize,
) -> bool {
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates non-null and max bounds.
        let Ok(host) = (unsafe { read_utf8(host_ptr, host_len, MAX_HOST_INPUT_BYTES) }) else {
            return false;
        };
        // SAFETY: `read_utf8` validates non-null and max bounds.
        let Ok(lines) = (unsafe {
            read_utf8(
                allowlist_lines_ptr,
                allowlist_lines_len,
                MAX_ALLOWLIST_BYTES,
            )
        }) else {
            return false;
        };
        if host.is_empty() || lines.is_empty() {
            return false;
        }
        let entries: Vec<&str> = lines.lines().collect();
        is_allowlisted(host, &entries)
    }))
    .unwrap_or(false)
}

/// Strips known tracking query parameters from `url` via `navigation::clean_url`.
///
/// Returns `true` and writes the cleaned UTF-8 URL to `out_ptr`/`out_len` only when
/// at least one tracking parameter was removed; otherwise returns `false`.
///
/// # Safety
/// `url_ptr`/`url_len` must be readable and `out_ptr`/`out_len` writable when non-null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_clean_url(
    url_ptr: *const c_char,
    url_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> bool {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_ptr, out_len) };

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` checks non-null and max bounds.
        let Ok(url) = (unsafe { read_utf8(url_ptr, url_len, MAX_URL_INPUT_BYTES) }) else {
            return false;
        };
        let res = clean_url(url);
        if !res.was_cleaned() {
            return false;
        }
        // SAFETY: `write_out_bytes` validates non-null out pointers.
        unsafe { write_out_bytes(res.cleaned_url.into_bytes(), out_ptr, out_len) }
    }))
    .unwrap_or(false)
}

/// Returns total number of compiled Shield domain, path, and subdomain rules.
#[unsafe(no_mangle)]
pub extern "C" fn ass_perf_shield_rule_count() -> usize {
    catch_unwind(rule_count).unwrap_or(0)
}

/// Parses untrusted JSON bookmarks/sidebar/bundle exports and returns `AssImportResult` JSON.
///
/// Returns `0` on success or a negative error code on failure.
///
/// # Safety
/// Input and output pointers must be valid for their given sizes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_import_parse_json(
    browser_ptr: *const c_char,
    browser_len: usize,
    json_ptr: *const c_char,
    json_len: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    if out_json_ptr.is_null() || out_json_len.is_null() {
        return ERR_INVALID_ARGS;
    }

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let browser = match unsafe { read_utf8(browser_ptr, browser_len, MAX_BROWSER_NAME_BYTES) } {
            Ok(b) => b,
            Err(code) => return code,
        };
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let raw_json = match unsafe { read_utf8(json_ptr, json_len, MAX_IMPORT_BYTES) } {
            Ok(j) => j,
            Err(code) => return code,
        };
        let parsed = match parse_bookmarks_json(browser, raw_json) {
            Ok(p) => p,
            Err(err) => return err.code(),
        };
        let Ok(serialized) = serde_json::to_vec(&parsed) else {
            return ERR_INVALID_DATA;
        };
        // SAFETY: `out_json_ptr` and `out_json_len` checked non-null above.
        if unsafe { write_out_bytes(serialized, out_json_ptr, out_json_len) } {
            0
        } else {
            ERR_INVALID_ARGS
        }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Parses Netscape / Safari HTML bookmark exports and returns `AssImportResult` JSON.
///
/// Returns `0` on success or a negative error code on failure.
///
/// # Safety
/// Input and output pointers must be valid for their given sizes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_import_parse_html(
    html_ptr: *const c_char,
    html_len: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    if out_json_ptr.is_null() || out_json_len.is_null() {
        return ERR_INVALID_ARGS;
    }

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let raw_html = match unsafe { read_utf8(html_ptr, html_len, MAX_IMPORT_BYTES) } {
            Ok(h) => h,
            Err(code) => return code,
        };
        let parsed = match parse_bookmarks_html(raw_html) {
            Ok(p) => p,
            Err(err) => return err.code(),
        };
        let Ok(serialized) = serde_json::to_vec(&parsed) else {
            return ERR_INVALID_DATA;
        };
        // SAFETY: `out_json_ptr` and `out_json_len` checked non-null above.
        if unsafe { write_out_bytes(serialized, out_json_ptr, out_json_len) } {
            0
        } else {
            ERR_INVALID_ARGS
        }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Parses XML Safari `Bookmarks.plist` exports and returns `AssImportResult` JSON.
///
/// Returns `0` on success or a negative error code on failure.
///
/// # Safety
/// Input and output pointers must be valid for their given sizes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_import_parse_safari_xml(
    xml_ptr: *const c_char,
    xml_len: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    if out_json_ptr.is_null() || out_json_len.is_null() {
        return ERR_INVALID_ARGS;
    }

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let raw_xml = match unsafe { read_utf8(xml_ptr, xml_len, MAX_IMPORT_BYTES) } {
            Ok(x) => x,
            Err(code) => return code,
        };
        let parsed = match parse_safari_bookmarks_xml(raw_xml) {
            Ok(p) => p,
            Err(err) => return err.code(),
        };
        let Ok(serialized) = serde_json::to_vec(&parsed) else {
            return ERR_INVALID_DATA;
        };
        // SAFETY: `out_json_ptr` and `out_json_len` checked non-null above.
        if unsafe { write_out_bytes(serialized, out_json_ptr, out_json_len) } {
            0
        } else {
            ERR_INVALID_ARGS
        }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Ranks Cmd+K / Start search candidates in Rust and writes `{id, kind, score, match_ranges}[]`.
///
/// Returns `0` on success or a negative error code on failure.
///
/// # Safety
/// Input and output pointers must be valid for their given sizes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_search_rank(
    query_ptr: *const c_char,
    query_len: usize,
    candidates_json_ptr: *const c_char,
    candidates_json_len: usize,
    active_space_ptr: *const c_char,
    active_space_len: usize,
    limit: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    if out_json_ptr.is_null() || out_json_len.is_null() {
        return ERR_INVALID_ARGS;
    }

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let query = match unsafe { read_utf8(query_ptr, query_len, MAX_QUERY_INPUT_BYTES) } {
            Ok(q) => q,
            Err(code) => return code,
        };
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let candidates_json = match unsafe {
            read_utf8(
                candidates_json_ptr,
                candidates_json_len,
                MAX_SEARCH_JSON_BYTES,
            )
        } {
            Ok(c) => c,
            Err(code) => return code,
        };
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let active_space =
            match unsafe { read_utf8(active_space_ptr, active_space_len, MAX_HOST_INPUT_BYTES) } {
                Ok(s) => s,
                Err(code) => return code,
            };

        let capped_limit = limit.min(256);
        let serialized =
            match rank_candidates_json(query, candidates_json, active_space, capped_limit) {
                Ok(json) => json,
                Err(SearchError::InvalidJson) => return ERR_INVALID_DATA,
            };
        // SAFETY: `out_json_ptr` and `out_json_len` checked non-null above.
        if unsafe { write_out_bytes(serialized.into_bytes(), out_json_ptr, out_json_len) } {
            0
        } else {
            ERR_INVALID_ARGS
        }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Resolves a local `!bang` query (`!gh tokio`, `rust !rs`) with zero network calls.
///
/// Returns `true` and populates `out_url_ptr`/`out_url_len` when matched; otherwise `false`.
///
/// # Safety
/// Input and output pointers must be valid for their given sizes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_resolve_bang(
    query_ptr: *const c_char,
    query_len: usize,
    out_url_ptr: *mut *mut u8,
    out_url_len: *mut usize,
) -> bool {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_url_ptr, out_url_len) };

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let Ok(query) = (unsafe { read_utf8(query_ptr, query_len, MAX_QUERY_INPUT_BYTES) }) else {
            return false;
        };
        let Some(res) = resolve_bang(query, &[]) else {
            return false;
        };
        // SAFETY: `write_out_bytes` checks non-null out pointers.
        unsafe { write_out_bytes(res.url.into_bytes(), out_url_ptr, out_url_len) }
    }))
    .unwrap_or(false)
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct AtcRuleJson {
    pattern: String,
    #[serde(alias = "space_id")]
    space_id: String,
    #[serde(default = "default_true")]
    enabled: bool,
}

const fn default_true() -> bool {
    true
}

/// Evaluates an HTTP(S) URL against Air Traffic Control rules (`[{pattern, spaceId, enabled?}]`).
///
/// Returns `true` and writes the matched Space ID into `out_space_ptr`/`out_space_len`.
///
/// # Safety
/// Input and output pointers must be valid for their given sizes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_perf_route_space(
    url_ptr: *const c_char,
    url_len: usize,
    rules_json_ptr: *const c_char,
    rules_json_len: usize,
    out_space_ptr: *mut *mut u8,
    out_space_len: *mut usize,
) -> bool {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_space_ptr, out_space_len) };
    if out_space_ptr.is_null() || out_space_len.is_null() {
        return false;
    }

    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let Ok(url) = (unsafe { read_utf8(url_ptr, url_len, MAX_URL_INPUT_BYTES) }) else {
            return false;
        };
        // SAFETY: `read_utf8` validates bounds and null pointers.
        let Ok(raw_rules) =
            (unsafe { read_utf8(rules_json_ptr, rules_json_len, MAX_ATC_RULES_JSON_BYTES) })
        else {
            return false;
        };
        if url.is_empty() || raw_rules.is_empty() {
            return false;
        }
        let Ok(decoded) = serde_json::from_str::<Vec<AtcRuleJson>>(raw_rules) else {
            return false;
        };
        let rules: Vec<SpaceRouteRule> = decoded
            .into_iter()
            .filter(|r| r.enabled)
            .map(|r| SpaceRouteRule {
                pattern: r.pattern,
                space_id: r.space_id,
            })
            .collect();
        let Some(matched) = route_space(url, &rules) else {
            return false;
        };
        // SAFETY: `write_out_bytes` checks non-null out pointers.
        unsafe { write_out_bytes(matched.as_bytes().to_vec(), out_space_ptr, out_space_len) }
    }))
    .unwrap_or(false)
}

#[cfg(test)]
mod tests {
    use super::*;

    unsafe fn take_and_free(ptr: *mut u8, len: usize) -> String {
        if ptr.is_null() || len == 0 {
            return String::new();
        }
        // SAFETY: `ptr` and `len` come directly from FFI output in tests.
        let slice = unsafe { slice::from_raw_parts(ptr, len) };
        let text = std::str::from_utf8(slice).unwrap().to_owned();
        // SAFETY: freeing exact buffer returned by FFI.
        unsafe { ass_perf_bytes_free(ptr, len) };
        text
    }

    #[test]
    fn shield_and_clean_url_ffi_roundtrip_and_bounds() {
        assert!(ass_perf_shield_rule_count() > 120);

        let url = "https://www.google-analytics.com/g/collect?v=2";
        let fp = "nytimes.com";
        let mut out_ptr: *mut u8 = ptr::null_mut();
        let mut out_len: usize = 0;

        // SAFETY: passing valid UTF-8 byte slices and writable out pointers.
        let action = unsafe {
            ass_perf_shield_evaluate(
                url.as_ptr().cast(),
                url.len(),
                fp.as_ptr().cast(),
                fp.len(),
                13,
                1,
                true,
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(action, 1);
        assert!(out_ptr.is_null());

        let dirty = "https://example.com/p?id=1&utm_source=x&fbclid=y#frag";
        // SAFETY: valid UTF-8 input and out pointers.
        let action2 = unsafe {
            ass_perf_shield_evaluate(
                dirty.as_ptr().cast(),
                dirty.len(),
                "example.com".as_ptr().cast(),
                "example.com".len(),
                0,
                1,
                true,
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(action2, 2);
        // SAFETY: `out_ptr`/`out_len` allocated by `ass_perf_shield_evaluate`.
        let cleaned = unsafe { take_and_free(out_ptr, out_len) };
        assert_eq!(cleaned, "https://example.com/p?id=1#frag");

        // Direct clean URL returns false when nothing changed.
        let clean = "https://github.com/org/repo";
        // SAFETY: valid UTF-8 input and out pointers.
        let changed = unsafe {
            ass_perf_clean_url(
                clean.as_ptr().cast(),
                clean.len(),
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert!(!changed);
        assert!(out_ptr.is_null());

        // Null pointers fail closed cleanly without crashing.
        // SAFETY: deliberately testing null pointer guard.
        unsafe { ass_perf_bytes_free(ptr::null_mut(), 42) };
        // SAFETY: deliberately testing null pointer guard.
        assert_eq!(
            unsafe {
                ass_perf_shield_evaluate(
                    ptr::null(),
                    10,
                    ptr::null(),
                    0,
                    3,
                    1,
                    true,
                    &raw mut out_ptr,
                    &raw mut out_len,
                )
            },
            0
        );
    }

    #[test]
    fn importer_search_and_bang_ffi_roundtrip() {
        let json = r#"{"roots":{"bookmark_bar":{"type":"folder","name":"Bar","children":[{"type":"url","name":"ass","url":"https://ass.dev/"}]}}}"#;
        let mut out_ptr: *mut u8 = ptr::null_mut();
        let mut out_len: usize = 0;

        // SAFETY: valid UTF-8 slices and out pointers.
        let rc = unsafe {
            ass_perf_import_parse_json(
                "chrome".as_ptr().cast(),
                6,
                json.as_ptr().cast(),
                json.len(),
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(rc, 0);
        // SAFETY: allocated by `ass_perf_import_parse_json`.
        let parsed = unsafe { take_and_free(out_ptr, out_len) };
        assert!(parsed.contains("https://ass.dev/"));

        let html = r#"<DL><DT><A HREF="https://docs.rs/">docs.rs</A></DL>"#;
        // SAFETY: valid UTF-8 slices and out pointers.
        let rc_html = unsafe {
            ass_perf_import_parse_html(
                html.as_ptr().cast(),
                html.len(),
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(rc_html, 0);
        // SAFETY: allocated by `ass_perf_import_parse_html`.
        assert!(unsafe { take_and_free(out_ptr, out_len) }.contains("https://docs.rs/"));

        let cands = r#"[{"id":"1","kind":"tab","title":"Tokio Docs","url":"https://docs.rs/tokio","space_id":"work","pinned":true,"active":false,"age_secs":10,"visit_count":4}]"#;
        // SAFETY: valid UTF-8 slices and out pointers.
        let rc_search = unsafe {
            ass_perf_search_rank(
                "tokio".as_ptr().cast(),
                5,
                cands.as_ptr().cast(),
                cands.len(),
                "work".as_ptr().cast(),
                4,
                10,
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(rc_search, 0);
        // SAFETY: allocated by `ass_perf_search_rank`.
        let ranked = unsafe { take_and_free(out_ptr, out_len) };
        assert!(ranked.contains("\"match_ranges\":[[0,5]]"));

        // Invalid UTF-8 rejected fail-closed.
        let bad_utf8: [u8; 2] = [0xFF, 0xFE];
        // SAFETY: passing invalid UTF-8 bytes deliberately to test fail-closed behavior.
        let rc_bad = unsafe {
            ass_perf_import_parse_html(
                bad_utf8.as_ptr().cast(),
                bad_utf8.len(),
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(rc_bad, ERR_INVALID_UTF8);

        // Bang resolver FFI.
        // SAFETY: valid UTF-8 query and out pointers.
        let ok_bang = unsafe {
            ass_perf_resolve_bang(
                "!gh tokio".as_ptr().cast(),
                9,
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert!(ok_bang);
        // SAFETY: allocated by `ass_perf_resolve_bang`.
        assert_eq!(
            unsafe { take_and_free(out_ptr, out_len) },
            "https://github.com/search?q=tokio"
        );

        // Allowlist FFI helper.
        let allow_lines = "*.example.com\ntrusted.org\n";
        // SAFETY: valid UTF-8 buffers.
        assert!(unsafe {
            ass_perf_shield_is_allowlisted(
                "app.example.com".as_ptr().cast(),
                15,
                allow_lines.as_ptr().cast(),
                allow_lines.len(),
            )
        });
        // SAFETY: valid UTF-8 buffers.
        assert!(!unsafe {
            ass_perf_shield_is_allowlisted(
                "evil.org".as_ptr().cast(),
                8,
                allow_lines.as_ptr().cast(),
                allow_lines.len(),
            )
        });

        // Oversized inputs fail closed without reading past bounds.
        // SAFETY: testing length clamp before dereferencing non-null pointer.
        let rc_huge = unsafe {
            ass_perf_import_parse_html(
                html.as_ptr().cast(),
                MAX_IMPORT_BYTES + 1,
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert_eq!(rc_huge, ERR_TOO_LARGE);

        // Air Traffic Control routing FFI.
        let atc_json = r#"[{"pattern":"*.github.com","spaceId":"work","enabled":true},{"pattern":"linear.app","spaceId":"dev","enabled":false}]"#;
        // SAFETY: valid UTF-8 buffers and out pointers.
        let ok_atc = unsafe {
            ass_perf_route_space(
                "https://gist.github.com/u".as_ptr().cast(),
                25,
                atc_json.as_ptr().cast(),
                atc_json.len(),
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert!(ok_atc);
        // SAFETY: allocated by `ass_perf_route_space`.
        assert_eq!(unsafe { take_and_free(out_ptr, out_len) }, "work");
        // Disabled rule does not route.
        // SAFETY: valid UTF-8 buffers and out pointers.
        let miss_atc = unsafe {
            ass_perf_route_space(
                "https://linear.app/".as_ptr().cast(),
                19,
                atc_json.as_ptr().cast(),
                atc_json.len(),
                &raw mut out_ptr,
                &raw mut out_len,
            )
        };
        assert!(!miss_atc);
    }
}
