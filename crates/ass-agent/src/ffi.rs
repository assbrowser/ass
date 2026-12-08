//! C ABI exports for Chromium 158 (`rust_static_library("ass_agent_rs")`).
//!
//! Exposes `crates/ass-agent`'s MCP JSON-RPC 2.0 protocol state machine,
//! accessibility-tree snapshot & field-classification engine, viewport click-point
//! solver, pagination, URL validator, and DevTools console/network secret redactor
//! to `chrome/browser/ass_agent/ass_agent_service.cc` with zero duplicated logic.
//!
//! All byte inputs use explicit `(ptr, len)` UTF-8 slices with strict bounds checks.
//! Functions are written to be panic-free by construction (`catch_unwind` is also
//! retained for unwinding test builds; Chromium builds Rust with `-Cpanic=abort`).
//! Heap buffers returned via `(out_ptr, out_len)` must be released with
//! [`ass_agent_bytes_free`].

use std::collections::HashMap;
use std::ffi::c_char;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::slice;

use serde_json::{Value, json};

use crate::protocol::{self, Session, Step, Tool};
use crate::snapshot::{self, Field, Tree};
use crate::{
    ConsoleEntry, NetworkEntry, SnapshotData, is_loopback_url, sanitize_console_entries,
    sanitize_network_entries,
};

const MAX_RPC_LINE_BYTES: usize = 1024 * 1024;
const MAX_URL_BYTES: usize = protocol::MAX_ADDRESS_BYTES;
const MAX_TEXT_BYTES: usize = 4 * 1024 * 1024;
const MAX_AX_JSON_BYTES: usize = 16 * 1024 * 1024;
const MAX_DEVTOOLS_JSON_BYTES: usize = 8 * 1024 * 1024;
const MAX_IMAGE_DATA_BYTES: usize = 16 * 1024 * 1024;

const ERR_INVALID_ARGS: i32 = -1;
const ERR_TOO_LARGE: i32 = -2;
const ERR_INVALID_UTF8: i32 = -3;
const ERR_INVALID_JSON: i32 = -4;
const ERR_PANIC: i32 = -99;

/// Opaque per-connection MCP session handle owned by C++ and freed with [`ass_agent_session_free`].
pub struct AssAgentSession {
    inner: Session,
}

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

unsafe fn write_out_bytes(bytes: Vec<u8>, out_ptr: *mut *mut u8, out_len: *mut usize) -> i32 {
    if out_ptr.is_null() || out_len.is_null() {
        return ERR_INVALID_ARGS;
    }
    if bytes.is_empty() {
        // SAFETY: pointers checked non-null above.
        unsafe {
            *out_ptr = ptr::null_mut();
            *out_len = 0;
        }
        return 0;
    }
    let boxed = bytes.into_boxed_slice();
    let len = boxed.len();
    let raw = Box::into_raw(boxed).cast::<u8>();
    // SAFETY: pointers checked non-null above.
    unsafe {
        *out_ptr = raw;
        *out_len = len;
    }
    0
}

fn tool_args_json(tool: &Tool) -> Value {
    match tool {
        Tool::Open { address, space } => json!({ "address": address, "space": space }),
        Tool::Navigate { id, address } => json!({ "id": id, "address": address }),
        Tool::Wait { id, seconds } => json!({ "id": id, "seconds": seconds }),
        Tool::Read {
            id,
            start,
            max,
            format,
        } => json!({ "id": id, "start": start, "max": max, "format": format }),
        Tool::Snapshot {
            id,
            start,
            max,
            interactive,
            diff,
        } => json!({
            "id": id,
            "start": start,
            "max": max,
            "interactive": interactive,
            "diff": diff
        }),
        Tool::Screenshot { id, quality } => json!({ "id": id, "quality": quality }),
        Tool::Click {
            id,
            element,
            ref_is_alias,
        } => json!({ "id": id, "ref": element, "ref_is_alias": ref_is_alias }),
        Tool::Type {
            id,
            element,
            ref_is_alias,
            text,
            submit,
        } => json!({
            "id": id,
            "ref": element,
            "ref_is_alias": ref_is_alias,
            "text": text,
            "submit": submit
        }),
        Tool::Scroll {
            id,
            direction,
            amount,
            element,
            ref_is_alias,
        } => json!({
            "id": id,
            "direction": direction,
            "amount": amount,
            "ref": element,
            "ref_is_alias": ref_is_alias
        }),
        Tool::Key { id, key } => json!({ "id": id, "key": key }),
        Tool::List => json!({}),
        Tool::Close { id } => json!({ "id": id }),
        Tool::Console { id, level, limit } => json!({ "id": id, "level": level, "limit": limit }),
        Tool::Network {
            id,
            limit,
            failed_only,
        } => json!({ "id": id, "limit": limit, "failed_only": failed_only }),
        Tool::SpaceList => json!({}),
        Tool::SpaceCreate {
            name,
            icon,
            theme_id,
            ink,
            ground,
        } => json!({
            "name": name,
            "icon": icon,
            "themeId": theme_id,
            "ink": ink,
            "ground": ground,
        }),
        Tool::SpaceUpdate {
            space,
            name,
            icon,
            theme_id,
            ink,
            ground,
        } => json!({
            "space": space,
            "name": name,
            "icon": icon,
            "themeId": theme_id,
            "ink": ink,
            "ground": ground,
        }),
        Tool::SpaceSwitch { space } => json!({ "space": space }),
        Tool::TabMoveToSpace { id, space } => json!({ "id": id, "space": space }),
        Tool::TabPin { id, pinned } => json!({ "id": id, "pinned": pinned }),
        Tool::TabSplit { id, other_id } => json!({ "id": id, "other_id": other_id }),
        Tool::HistoryQuery { query, limit } => json!({ "query": query, "limit": limit }),
        Tool::BookmarksQuery { query, limit } => json!({ "query": query, "limit": limit }),
        Tool::DownloadsList { limit } => json!({ "limit": limit }),
        Tool::BrowserMetrics => json!({}),
        Tool::SessionHandoff {
            from_space,
            to_space,
            origins,
        } => json!({
            "from_space": from_space,
            "to_space": to_space,
            "origins": origins,
        }),
        Tool::WebMcpList { id } => json!({ "id": id }),
        Tool::WebMcpCall {
            id,
            name,
            arguments,
        } => json!({
            "id": id,
            "name": name,
            "arguments": arguments,
        }),
        Tool::TabRecordedActions { id, clear } => json!({ "id": id, "clear": clear }),
        Tool::TabCdp { id, method, params } => json!({
            "id": id,
            "method": method,
            "params": params,
        }),
    }
}

fn field_name(field: Field) -> &'static str {
    match field {
        Field::Plain => "plain",
        Field::Password => "password",
        Field::Payment => "payment",
        Field::File => "file",
        Field::Picker => "picker",
        Field::Frame => "frame",
        Field::Unclassified => "unclassified",
    }
}

/// Frees a byte buffer previously allocated by any `ass_agent_*` FFI call.
///
/// # Safety
/// `ptr` and `len` must match a live buffer allocated by `ass_agent_*`, or `ptr` may be null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_bytes_free(ptr: *mut u8, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: `ptr` and `len` came from `Box::into_raw(vec.into_boxed_slice())`.
        let slice_ptr = ptr::slice_from_raw_parts_mut(ptr, len);
        unsafe { drop(Box::from_raw(slice_ptr)) };
    }));
}

/// Allocates a new MCP protocol [`AssAgentSession`].
#[unsafe(no_mangle)]
pub extern "C" fn ass_agent_session_new() -> *mut AssAgentSession {
    catch_unwind(|| {
        Box::into_raw(Box::new(AssAgentSession {
            inner: Session::default(),
        }))
    })
    .unwrap_or(ptr::null_mut())
}

/// Frees an [`AssAgentSession`] allocated by [`ass_agent_session_new`].
///
/// # Safety
/// `session` must be null or a valid pointer returned by `ass_agent_session_new` not yet freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_session_free(session: *mut AssAgentSession) {
    if session.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: caller transfers ownership back to Rust.
        unsafe { drop(Box::from_raw(session)) };
    }));
}

/// Steps one newline-stripped JSON-RPC 2.0 line through `protocol::step` and writes a
/// structured JSON action envelope (`kind`: `nothing` | `reply` | `initialized` | `call` |
/// `refused` | `end`) into `out_json_ptr`/`out_json_len`.
///
/// # Safety
/// `session` must be a live handle; `line_ptr` must be valid for `line_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_session_step(
    session: *mut AssAgentSession,
    line_ptr: *const c_char,
    line_len: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    if session.is_null() {
        return ERR_INVALID_ARGS;
    }
    catch_unwind(AssertUnwindSafe(|| {
        if line_len > MAX_RPC_LINE_BYTES {
            return ERR_TOO_LARGE;
        }
        let line: &[u8] = if line_len == 0 {
            &[]
        } else {
            if line_ptr.is_null() {
                return ERR_INVALID_ARGS;
            }
            // SAFETY: caller guarantees `line_ptr` is readable for `line_len` bytes.
            unsafe { slice::from_raw_parts(line_ptr.cast::<u8>(), line_len) }
        };
        // SAFETY: `session` checked non-null and caller guarantees exclusive UI-thread access.
        let sess = unsafe { &mut (*session).inner };
        let envelope = match protocol::step(sess, line) {
            Step::Nothing => json!({ "kind": "nothing" }),
            Step::Reply(reply) => json!({ "kind": "reply", "line": reply }),
            Step::Initialized {
                reply,
                name,
                version,
            } => json!({
                "kind": "initialized",
                "line": reply,
                "name": name,
                "version": version,
            }),
            Step::Call { id, tool } => json!({
                "kind": "call",
                "id": id,
                "tool": tool.name(),
                "tab": tool.tab(),
                "args": tool_args_json(&tool),
            }),
            Step::Refused {
                reply,
                tool,
                tab,
                error,
            } => json!({
                "kind": "refused",
                "line": reply,
                "tool": tool,
                "tab": tab,
                "error": error,
            }),
            Step::End(maybe_reply) => json!({
                "kind": "end",
                "line": maybe_reply,
            }),
        };
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe {
            write_out_bytes(
                envelope.to_string().into_bytes(),
                out_json_ptr,
                out_json_len,
            )
        }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Formats a successful MCP text tool response (`protocol::ok`).
///
/// # Safety
/// `id_json_ptr` and `value_json_ptr` must be valid UTF-8 JSON buffers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_format_ok(
    id_json_ptr: *const c_char,
    id_json_len: usize,
    value_json_ptr: *const c_char,
    value_json_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_ptr, out_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(id_raw) = (unsafe { read_utf8(id_json_ptr, id_json_len, 4096) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(val_raw) = (unsafe { read_utf8(value_json_ptr, value_json_len, MAX_TEXT_BYTES) })
        else {
            return ERR_INVALID_ARGS;
        };
        let Ok(id) = serde_json::from_str::<Value>(id_raw) else {
            return ERR_INVALID_JSON;
        };
        let Ok(val) = serde_json::from_str::<Value>(val_raw) else {
            return ERR_INVALID_JSON;
        };
        let reply = protocol::ok(&id, &val);
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(reply.into_bytes(), out_ptr, out_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Formats a successful multimodal MCP image tool response (`protocol::ok_image`).
///
/// # Safety
/// Input pointers must be valid UTF-8 buffers for their lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_format_ok_image(
    id_json_ptr: *const c_char,
    id_json_len: usize,
    data_ptr: *const c_char,
    data_len: usize,
    mime_ptr: *const c_char,
    mime_len: usize,
    meta_json_ptr: *const c_char,
    meta_json_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_ptr, out_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(id_raw) = (unsafe { read_utf8(id_json_ptr, id_json_len, 4096) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(data) = (unsafe { read_utf8(data_ptr, data_len, MAX_IMAGE_DATA_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(mime) = (unsafe { read_utf8(mime_ptr, mime_len, 128) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(meta_raw) = (unsafe { read_utf8(meta_json_ptr, meta_json_len, 64 * 1024) }) else {
            return ERR_INVALID_ARGS;
        };
        let Ok(id) = serde_json::from_str::<Value>(id_raw) else {
            return ERR_INVALID_JSON;
        };
        let Ok(meta) = serde_json::from_str::<Value>(meta_raw) else {
            return ERR_INVALID_JSON;
        };
        let reply = protocol::ok_image(&id, data, mime, &meta);
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(reply.into_bytes(), out_ptr, out_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Formats an MCP tool failure response (`protocol::failed`, `isError: true`).
///
/// # Safety
/// Input pointers must be valid UTF-8 buffers for their lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_format_failed(
    id_json_ptr: *const c_char,
    id_json_len: usize,
    error_ptr: *const c_char,
    error_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_ptr, out_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(id_raw) = (unsafe { read_utf8(id_json_ptr, id_json_len, 4096) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(err_text) = (unsafe { read_utf8(error_ptr, error_len, 8192) }) else {
            return ERR_INVALID_ARGS;
        };
        let Ok(id) = serde_json::from_str::<Value>(id_raw) else {
            return ERR_INVALID_JSON;
        };
        let reply = protocol::failed(&id, err_text);
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(reply.into_bytes(), out_ptr, out_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Validates and canonicalizes an `http`/`https` URL via `protocol::validate_web_url`.
///
/// # Safety
/// `raw_ptr` must be valid for `raw_len` bytes; output pointers may be null if unused.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_validate_web_url(
    raw_ptr: *const c_char,
    raw_len: usize,
    out_canonical_ptr: *mut *mut u8,
    out_canonical_len: *mut usize,
) -> bool {
    // SAFETY: initializes output slots if non-null.
    unsafe { init_out_bytes(out_canonical_ptr, out_canonical_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) = (unsafe { read_utf8(raw_ptr, raw_len, MAX_URL_BYTES) }) else {
            return false;
        };
        let Ok(canonical) = protocol::validate_web_url(raw) else {
            return false;
        };
        if !out_canonical_ptr.is_null() && !out_canonical_len.is_null() {
            // SAFETY: output pointers checked non-null.
            return unsafe {
                write_out_bytes(canonical.into_bytes(), out_canonical_ptr, out_canonical_len) == 0
            };
        }
        true
    }))
    .unwrap_or(false)
}

/// Returns true strictly for `http`/`https` loopback origins (`localhost`, `127.0.0.1`, `[::1]`).
///
/// # Safety
/// `raw_ptr` must be valid for `raw_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_is_loopback_url(raw_ptr: *const c_char, raw_len: usize) -> bool {
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) = (unsafe { read_utf8(raw_ptr, raw_len, MAX_URL_BYTES) }) else {
            return false;
        };
        is_loopback_url(raw)
    }))
    .unwrap_or(false)
}

/// Extracts backend DOM node IDs from CDP `Accessibility.getFullAXTree` JSON that require
/// `DOM.describeNode` security classification (capped at [`snapshot::MAX_FIELDS`]).
///
/// # Safety
/// `ax_json_ptr` must be valid UTF-8 JSON for `ax_json_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_ax_fields_to_classify(
    ax_json_ptr: *const c_char,
    ax_json_len: usize,
    out_ids_json_ptr: *mut *mut u8,
    out_ids_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_ids_json_ptr, out_ids_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(ax_raw) = (unsafe { read_utf8(ax_json_ptr, ax_json_len, MAX_AX_JSON_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        let Ok(ax_val) = serde_json::from_str::<Value>(ax_raw) else {
            return ERR_INVALID_JSON;
        };
        let tree = Tree::parse(&ax_val);
        let mut ids = tree.fields();
        ids.truncate(snapshot::MAX_FIELDS);
        let encoded = serde_json::to_vec(&ids).unwrap_or_default();
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(encoded, out_ids_json_ptr, out_ids_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Builds a redacted accessibility outline + fail-closed element guard table from CDP
/// `Accessibility.getFullAXTree` JSON and a JSON object mapping `"<backendNodeId>" -> <DOM.Node>`.
/// When `interactive` is true, emits a compact token-optimal outline with `@e1`, `@e2`, ... short
/// aliases and includes `"aliases": { "1": <backendNodeId>, ... }` in the output JSON.
///
/// # Safety
/// All pointer/len inputs must be valid UTF-8 buffers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_build_snapshot_ex(
    address_ptr: *const c_char,
    address_len: usize,
    title_ptr: *const c_char,
    title_len: usize,
    ax_json_ptr: *const c_char,
    ax_json_len: usize,
    described_nodes_json_ptr: *const c_char,
    described_nodes_json_len: usize,
    interactive: bool,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before work.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(address) = (unsafe { read_utf8(address_ptr, address_len, MAX_URL_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(title) = (unsafe { read_utf8(title_ptr, title_len, 4096) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(ax_raw) = (unsafe { read_utf8(ax_json_ptr, ax_json_len, MAX_AX_JSON_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(described_raw) = (unsafe {
            read_utf8(
                described_nodes_json_ptr,
                described_nodes_json_len,
                MAX_AX_JSON_BYTES,
            )
        }) else {
            return ERR_INVALID_ARGS;
        };

        let Ok(ax_val) = serde_json::from_str::<Value>(ax_raw) else {
            return ERR_INVALID_JSON;
        };
        let tree = Tree::parse(&ax_val);

        let mut kinds: HashMap<i32, Field> = HashMap::new();
        if !described_raw.trim().is_empty() {
            let Ok(described_val) = serde_json::from_str::<Value>(described_raw) else {
                return ERR_INVALID_JSON;
            };
            if let Some(map) = described_val.as_object() {
                for (k, node) in map {
                    if let Ok(id) = k.parse::<i32>() {
                        let node_obj = node.get("node").unwrap_or(node);
                        kinds.insert(id, snapshot::described(node_obj));
                    }
                }
            }
        }

        let outline = snapshot::outline_with_mode(&tree, &kinds, interactive);
        let snap = SnapshotData::from_tree(address, title, &tree, &kinds);
        let mut elements_map = serde_json::Map::with_capacity(snap.elements.len());
        for (id, el) in &snap.elements {
            elements_map.insert(
                id.to_string(),
                json!({
                    "role": el.role,
                    "name": el.name,
                    "field": field_name(el.field),
                    "disabled": el.disabled,
                    "takes_text": el.takes_text,
                    "click_refusal": snapshot::click_refusal(el.field),
                    "type_refusal": snapshot::typing_refusal(el.field),
                }),
            );
        }
        let mut aliases_map = serde_json::Map::with_capacity(outline.aliases.len());
        for (alias_num, backend_id) in &outline.aliases {
            aliases_map.insert(alias_num.to_string(), json!(backend_id));
        }
        let payload = json!({
            "address": snap.address,
            "title": snap.title,
            "text": outline.text,
            "interactive": interactive,
            "elements": elements_map,
            "aliases": aliases_map,
        });
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(payload.to_string().into_bytes(), out_json_ptr, out_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Computes a compact line-level diff between two snapshot outline strings (`prev` vs `curr`)
/// and writes `{"unchanged":bool,"added":N,"removed":N,"text":"..."}` JSON.
///
/// # Safety
/// `prev_ptr`/`curr_ptr` must be valid UTF-8 slices for their lengths; output pointers non-null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_diff_snapshots(
    prev_ptr: *const c_char,
    prev_len: usize,
    curr_ptr: *const c_char,
    curr_len: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before work.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(prev) = (unsafe { read_utf8(prev_ptr, prev_len, MAX_TEXT_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(curr) = (unsafe { read_utf8(curr_ptr, curr_len, MAX_TEXT_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        let summary = snapshot::diff_outlines(prev, curr);
        let payload = json!({
            "unchanged": summary.unchanged,
            "added": summary.added,
            "removed": summary.removed,
            "text": summary.text,
        });
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(payload.to_string().into_bytes(), out_json_ptr, out_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Classifies a hit-tested `DOM.describeNode` node JSON for `tab_click` (and `tab_key`).
/// Returns `true` and writes the fixed MCP refusal reason if interacting with the node
/// must be refused. Fails CLOSED (returns `true` with `protocol::UNCLASSIFIED`) on any
/// null, malformed, non-object, or missing-`nodeName` input.
///
/// # Safety
/// `node_json_ptr` must be valid UTF-8 JSON for `node_json_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_classify_hit_node(
    node_json_ptr: *const c_char,
    node_json_len: usize,
    out_refusal_ptr: *mut *mut u8,
    out_refusal_len: *mut usize,
) -> bool {
    // SAFETY: initializes output slots before work.
    unsafe { init_out_bytes(out_refusal_ptr, out_refusal_len) };
    let write_refusal = |reason: &str| {
        // SAFETY: output pointers validated in `write_out_bytes`.
        let _ = unsafe {
            write_out_bytes(reason.as_bytes().to_vec(), out_refusal_ptr, out_refusal_len)
        };
    };
    catch_unwind(AssertUnwindSafe(|| {
        if node_json_len == 0 {
            write_refusal(protocol::UNCLASSIFIED);
            return true;
        }
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) = (unsafe { read_utf8(node_json_ptr, node_json_len, 256 * 1024) }) else {
            write_refusal(protocol::UNCLASSIFIED);
            return true;
        };
        let Ok(val) = serde_json::from_str::<Value>(raw) else {
            write_refusal(protocol::UNCLASSIFIED);
            return true;
        };
        let node_obj = val.get("node").unwrap_or(&val);
        let Some(node_name) = node_obj.get("nodeName").and_then(Value::as_str) else {
            write_refusal(protocol::UNCLASSIFIED);
            return true;
        };
        if node_name.trim().is_empty() {
            write_refusal(protocol::UNCLASSIFIED);
            return true;
        }
        let kind = snapshot::clicked(node_obj);
        if let Some(reason) = snapshot::click_refusal(kind) {
            write_refusal(reason);
            return true;
        }
        false
    }))
    .unwrap_or_else(|_| {
        write_refusal(protocol::UNCLASSIFIED);
        true
    })
}

/// Computes an in-viewport click coordinate `(x, y)` from CDP `DOM.getContentQuads` JSON.
///
/// # Safety
/// `quads_json_ptr` must be valid UTF-8 JSON; `out_x` and `out_y` must be non-null writable pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_compute_click_point(
    quads_json_ptr: *const c_char,
    quads_json_len: usize,
    width: f64,
    height: f64,
    out_x: *mut f64,
    out_y: *mut f64,
) -> bool {
    if out_x.is_null() || out_y.is_null() {
        return false;
    }
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) = (unsafe { read_utf8(quads_json_ptr, quads_json_len, 1024 * 1024) }) else {
            return false;
        };
        let Ok(val) = serde_json::from_str::<Value>(raw) else {
            return false;
        };
        let quads = val.get("quads").unwrap_or(&val);
        let Some((x, y)) = snapshot::point(quads, width, height) else {
            return false;
        };
        // SAFETY: pointers checked non-null above.
        unsafe {
            *out_x = x;
            *out_y = y;
        }
        true
    }))
    .unwrap_or(false)
}

/// Paginates UTF-8 text on character boundaries via `snapshot::piece`.
///
/// # Safety
/// `text_ptr` must be valid UTF-8 for `text_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_paginate_text(
    text_ptr: *const c_char,
    text_len: usize,
    start: usize,
    max: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(text) = (unsafe { read_utf8(text_ptr, text_len, MAX_TEXT_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        let capped = max.clamp(1, protocol::MAX_TEXT_CHARS);
        let (slice, total, next) = snapshot::piece(text, start, capped);
        let payload = json!({
            "slice": slice,
            "total": total,
            "next": next,
            "more": next < total,
        });
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(payload.to_string().into_bytes(), out_json_ptr, out_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Filters, caps, and secret-redacts a JSON array of [`ConsoleEntry`] records.
///
/// # Safety
/// Pointer/length arguments must reference valid UTF-8 buffers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_sanitize_console(
    entries_json_ptr: *const c_char,
    entries_json_len: usize,
    level_ptr: *const c_char,
    level_len: usize,
    limit: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) =
            (unsafe { read_utf8(entries_json_ptr, entries_json_len, MAX_DEVTOOLS_JSON_BYTES) })
        else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(level_raw) = (unsafe { read_utf8(level_ptr, level_len, 32) }) else {
            return ERR_INVALID_ARGS;
        };
        let Ok(entries) = serde_json::from_str::<Vec<ConsoleEntry>>(raw) else {
            return ERR_INVALID_JSON;
        };
        let level_filter = (!level_raw.is_empty() && level_raw != "all").then_some(level_raw);
        let (sanitized, total, truncated) = sanitize_console_entries(&entries, level_filter, limit);
        let payload = json!({
            "entries": sanitized,
            "total": total,
            "truncated": truncated,
        });
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(payload.to_string().into_bytes(), out_json_ptr, out_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Filters, caps, and secret-strips a JSON array of [`NetworkEntry`] records.
///
/// # Safety
/// `entries_json_ptr` must reference valid UTF-8 JSON for `entries_json_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_sanitize_network(
    entries_json_ptr: *const c_char,
    entries_json_len: usize,
    limit: usize,
    failed_only: bool,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) =
            (unsafe { read_utf8(entries_json_ptr, entries_json_len, MAX_DEVTOOLS_JSON_BYTES) })
        else {
            return ERR_INVALID_ARGS;
        };
        let Ok(entries) = serde_json::from_str::<Vec<NetworkEntry>>(raw) else {
            return ERR_INVALID_JSON;
        };
        let (sanitized, total, truncated) = sanitize_network_entries(&entries, limit, failed_only);
        let payload = json!({
            "entries": sanitized,
            "total": total,
            "truncated": truncated,
        });
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(payload.to_string().into_bytes(), out_json_ptr, out_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Checks whether an element click/submit or WebMCP tool is consequential and
/// requires explicit HITL user approval. Returns `true` and writes the reason.
///
/// # Safety
/// Input pointers must be valid UTF-8 for their declared lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_check_consequential(
    role_ptr: *const c_char,
    role_len: usize,
    name_ptr: *const c_char,
    name_len: usize,
    url_ptr: *const c_char,
    url_len: usize,
    out_reason_ptr: *mut *mut u8,
    out_reason_len: *mut usize,
) -> bool {
    const FAIL_CLOSED_REASON: &str = "action requires confirmation";
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_reason_ptr, out_reason_len) };
    let write_reason = |reason: &str| {
        // SAFETY: output pointers validated in `write_out_bytes`.
        let _ =
            unsafe { write_out_bytes(reason.as_bytes().to_vec(), out_reason_ptr, out_reason_len) };
    };
    let flagged = catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`; fail CLOSED on any invalid or oversized input.
        let Ok(role) = (unsafe { read_utf8(role_ptr, role_len, 256) }) else {
            write_reason(FAIL_CLOSED_REASON);
            return true;
        };
        let Ok(name) = (unsafe { read_utf8(name_ptr, name_len, 2048) }) else {
            write_reason(FAIL_CLOSED_REASON);
            return true;
        };
        let Ok(url) = (unsafe { read_utf8(url_ptr, url_len, protocol::MAX_ADDRESS_BYTES + 512) })
        else {
            write_reason(FAIL_CLOSED_REASON);
            return true;
        };
        if let Some(reason) = crate::is_consequential_action(role, name, url) {
            write_reason(reason);
            return true;
        }
        false
    }));
    match flagged {
        Ok(val) => val,
        Err(_) => {
            write_reason(FAIL_CLOSED_REASON);
            true
        }
    }
}

/// Checks whether a web URL matches a per-client domain allowlist (empty = allowed).
///
/// # Safety
/// Input pointers must be valid UTF-8 for their declared lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_host_matches_allowlist(
    url_ptr: *const c_char,
    url_len: usize,
    rules_ptr: *const c_char,
    rules_len: usize,
) -> bool {
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(url) = (unsafe { read_utf8(url_ptr, url_len, protocol::MAX_ADDRESS_BYTES) }) else {
            return false;
        };
        let Ok(rules) = (unsafe { read_utf8(rules_ptr, rules_len, 16 * 1024) }) else {
            return false;
        };
        crate::host_matches_allowlist(url, rules)
    }))
    .unwrap_or(false)
}

/// Strips invisible zero-width, bidi-override, and Unicode tag prompt-injection
/// characters from untrusted page/WebMCP text.
///
/// # Safety
/// `text_ptr` must be valid UTF-8 for `text_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_strip_invisible(
    text_ptr: *const c_char,
    text_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before panic guard.
    unsafe { init_out_bytes(out_ptr, out_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(text) = (unsafe { read_utf8(text_ptr, text_len, MAX_TEXT_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        let cleaned = snapshot::strip_invisible_unicode(text);
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(cleaned.into_bytes(), out_ptr, out_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Validates and normalizes a zero-token replay recipe JSON document.
///
/// # Safety
/// `recipe_json_ptr`/`recipe_json_len` and out pointers must be valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_parse_recipe(
    recipe_json_ptr: *const c_char,
    recipe_json_len: usize,
    out_json_ptr: *mut *mut u8,
    out_json_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before work.
    unsafe { init_out_bytes(out_json_ptr, out_json_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(raw) = (unsafe {
            read_utf8(
                recipe_json_ptr,
                recipe_json_len,
                crate::replay::MAX_RECIPE_BYTES,
            )
        }) else {
            return ERR_INVALID_ARGS;
        };
        let Ok(validated) = crate::replay::parse_recipe(raw) else {
            return ERR_INVALID_JSON;
        };
        let encoded = serde_json::to_vec(&validated).unwrap_or_default();
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(encoded, out_json_ptr, out_json_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

/// Resolves a semantic `(role, name)` target inside a redacted snapshot outline to `@eN`.
/// Returns `0` + ref bytes on match, `1` if not found, or `< 0` on invalid input.
///
/// # Safety
/// All pointer/len inputs must be valid UTF-8 buffers and valid out pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_agent_resolve_semantic_ref(
    outline_ptr: *const c_char,
    outline_len: usize,
    role_ptr: *const c_char,
    role_len: usize,
    name_ptr: *const c_char,
    name_len: usize,
    out_ref_ptr: *mut *mut u8,
    out_ref_len: *mut usize,
) -> i32 {
    // SAFETY: initializes output slots before work.
    unsafe { init_out_bytes(out_ref_ptr, out_ref_len) };
    catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(outline) = (unsafe { read_utf8(outline_ptr, outline_len, MAX_TEXT_BYTES) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(role) = (unsafe { read_utf8(role_ptr, role_len, 256) }) else {
            return ERR_INVALID_ARGS;
        };
        // SAFETY: bounds checked by `read_utf8`.
        let Ok(name) = (unsafe { read_utf8(name_ptr, name_len, 4096) }) else {
            return ERR_INVALID_ARGS;
        };
        let Some(ref_val) = crate::replay::resolve_semantic_ref(outline, role, name) else {
            return 1;
        };
        // SAFETY: output pointers validated in `write_out_bytes`.
        unsafe { write_out_bytes(ref_val.into_bytes(), out_ref_ptr, out_ref_len) }
    }))
    .unwrap_or(ERR_PANIC)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn take_rust_string(ptr: *mut u8, len: usize) -> String {
        if ptr.is_null() || len == 0 {
            return String::new();
        }
        // SAFETY: buffer came from `ass_agent_*` FFI call in this test.
        let text = unsafe {
            let bytes = slice::from_raw_parts(ptr, len);
            String::from_utf8(bytes.to_vec()).expect("valid utf8")
        };
        // SAFETY: releases buffer allocated by `ass_agent_*`.
        unsafe { ass_agent_bytes_free(ptr, len) };
        text
    }

    #[test]
    fn ffi_session_step_initialize_tools_and_call() {
        let sess = ass_agent_session_new();
        assert!(!sess.is_null());

        let init = r#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"MCP Test Host"}}}"#;
        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        let rc = unsafe {
            ass_agent_session_step(
                sess,
                init.as_ptr().cast(),
                init.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let env: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert_eq!(env["kind"], "initialized");
        assert_eq!(env["name"], "MCP Test Host");

        let list = r#"{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}"#;
        let rc = unsafe {
            ass_agent_session_step(
                sess,
                list.as_ptr().cast(),
                list.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let env: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert_eq!(env["kind"], "reply");
        let reply: Value = serde_json::from_str(env["line"].as_str().unwrap()).unwrap();
        assert_eq!(reply["result"]["tools"].as_array().unwrap().len(), 30);

        let handoff = r#"{"jsonrpc":"2.0","id":29,"method":"tools/call","params":{"name":"session_handoff_request","arguments":{"from_space":"personal","to_space":"agent","origins":["https://github.com/settings"]}}}"#;
        let rc = unsafe {
            ass_agent_session_step(
                sess,
                handoff.as_ptr().cast(),
                handoff.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let env: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert_eq!(env["kind"], "call");
        assert_eq!(env["tool"], "session_handoff_request");
        assert_eq!(env["args"]["from_space"], "personal");
        assert_eq!(env["args"]["to_space"], "agent");
        assert_eq!(env["args"]["origins"][0], "https://github.com");

        let click = r#"{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"tab_click","arguments":{"id":2,"ref":"@e15"}}}"#;
        let rc = unsafe {
            ass_agent_session_step(
                sess,
                click.as_ptr().cast(),
                click.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let env: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert_eq!(env["kind"], "call");
        assert_eq!(env["tool"], "tab_click");
        assert_eq!(env["args"]["ref"], 15);

        unsafe { ass_agent_session_free(sess) };
    }

    #[test]
    fn ffi_snapshot_redacts_password_and_computes_refusals() {
        let ax = json!({
            "nodes": [
                { "nodeId": "1", "role": { "value": "RootWebArea" }, "childIds": ["2", "3"] },
                { "nodeId": "2", "role": { "value": "textbox" }, "name": { "value": "Password" }, "value": { "value": "topsecret" }, "backendDOMNodeId": 21 },
                { "nodeId": "3", "role": { "value": "button" }, "name": { "value": "Upload" }, "backendDOMNodeId": 22 }
            ]
        })
        .to_string();

        let mut ids_ptr = ptr::null_mut();
        let mut ids_len = 0;
        let rc = unsafe {
            ass_agent_ax_fields_to_classify(
                ax.as_ptr().cast(),
                ax.len(),
                &mut ids_ptr,
                &mut ids_len,
            )
        };
        assert_eq!(rc, 0);
        let ids: Vec<i32> = serde_json::from_str(&take_rust_string(ids_ptr, ids_len)).unwrap();
        assert_eq!(ids, vec![21, 22]);

        let described = json!({
            "21": { "node": { "nodeName": "INPUT", "attributes": ["type", "password"] } },
            "22": { "node": { "nodeName": "INPUT", "attributes": ["type", "file"] } }
        })
        .to_string();
        let addr = "https://example.com/login";
        let title = "Login";
        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        let rc = unsafe {
            ass_agent_build_snapshot_ex(
                addr.as_ptr().cast(),
                addr.len(),
                title.as_ptr().cast(),
                title.len(),
                ax.as_ptr().cast(),
                ax.len(),
                described.as_ptr().cast(),
                described.len(),
                false,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let snap: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert!(!snap["text"].as_str().unwrap().contains("topsecret"));
        assert_eq!(snap["elements"]["21"]["type_refusal"], protocol::PASSWORD);
        assert_eq!(
            snap["elements"]["22"]["click_refusal"],
            protocol::FILE_INPUT
        );
    }

    #[test]
    fn ffi_console_and_network_redaction_strips_secrets() {
        let console_raw = json!([{
            "level": "error",
            "message": "Authorization: Bearer SUPER_SECRET_TOKEN_99",
            "source": "https://user:pass@api.example.com/v1?token=ABC",
            "line": 10,
            "timestamp_ms": 1000
        }])
        .to_string();
        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        let lvl = "error";
        let rc = unsafe {
            ass_agent_sanitize_console(
                console_raw.as_ptr().cast(),
                console_raw.len(),
                lvl.as_ptr().cast(),
                lvl.len(),
                10,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let text = take_rust_string(out_ptr, out_len);
        assert!(!text.contains("SUPER_SECRET_TOKEN_99"));
        assert!(!text.contains("pass"));
        assert!(!text.contains("ABC"));

        let net_raw = json!([{
            "method": "GET",
            "url": "https://api.example.com/items?api_key=MYKEY99&page=2",
            "status": 500,
            "duration_ms": 42,
            "resource_type": "Fetch",
            "headers": [["Authorization", "Bearer SECRET"], ["Content-Type", "application/json"]]
        }])
        .to_string();
        let rc = unsafe {
            ass_agent_sanitize_network(
                net_raw.as_ptr().cast(),
                net_raw.len(),
                10,
                true,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let net_text = take_rust_string(out_ptr, out_len);
        assert!(!net_text.contains("MYKEY99"));
        assert!(!net_text.contains("SECRET"));
        assert!(net_text.contains("application/json"));
    }

    #[test]
    fn ffi_classify_hit_node_fails_closed_on_malformed_input() {
        for bad in [
            "",
            "not json",
            "{}",
            "{\"node\":{}}",
            "{\"node\":{\"nodeName\":\"\"}}",
        ] {
            let mut out_ptr = ptr::null_mut();
            let mut out_len = 0;
            let refused = unsafe {
                ass_agent_classify_hit_node(
                    bad.as_ptr().cast(),
                    bad.len(),
                    &mut out_ptr,
                    &mut out_len,
                )
            };
            assert!(refused, "expected fail-closed refusal for {bad:?}");
            assert_eq!(take_rust_string(out_ptr, out_len), protocol::UNCLASSIFIED);
        }

        // Plain button is allowed.
        let ok_btn = r#"{"node":{"nodeName":"BUTTON","attributes":["type","button"]}}"#;
        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        let refused = unsafe {
            ass_agent_classify_hit_node(
                ok_btn.as_ptr().cast(),
                ok_btn.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(!refused);
        assert!(out_ptr.is_null());

        // File input is refused.
        let file_input = r#"{"node":{"nodeName":"INPUT","attributes":["type","file"]}}"#;
        let refused = unsafe {
            ass_agent_classify_hit_node(
                file_input.as_ptr().cast(),
                file_input.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(refused);
        assert_eq!(take_rust_string(out_ptr, out_len), protocol::FILE_INPUT);
    }

    #[test]
    fn ffi_session_step_missing_required_args_returns_refusal_without_panic() {
        let session = ass_agent_session_new();
        let init = r#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"test"}}}"#;
        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        assert_eq!(
            unsafe {
                ass_agent_session_step(
                    session,
                    init.as_ptr().cast(),
                    init.len(),
                    &mut out_ptr,
                    &mut out_len,
                )
            },
            0
        );
        let _ = take_rust_string(out_ptr, out_len);

        // Missing `direction` on tab_scroll and missing `key` on tab_key must NOT panic.
        for req in [
            r#"{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"tab_scroll","arguments":{"id":1}}}"#,
            r#"{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"tab_key","arguments":{"id":1}}}"#,
        ] {
            let rc = unsafe {
                ass_agent_session_step(
                    session,
                    req.as_ptr().cast(),
                    req.len(),
                    &mut out_ptr,
                    &mut out_len,
                )
            };
            assert_eq!(rc, 0);
            let env: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
            assert_eq!(env["kind"], "refused");
        }
        unsafe { ass_agent_session_free(session) };
    }

    #[test]
    fn ffi_interactive_snapshot_emits_at_e_aliases_preserves_redaction_and_diffs() {
        let ax = json!({
            "nodes": [
                { "nodeId": "1", "role": { "value": "RootWebArea" }, "childIds": ["2", "3", "4", "5"] },
                { "nodeId": "2", "role": { "value": "StaticText" }, "name": { "value": "Long decorative body copy that should be skipped in interactive mode." } },
                { "nodeId": "3", "role": { "value": "button" }, "name": { "value": "Search" }, "backendDOMNodeId": 101 },
                { "nodeId": "4", "role": { "value": "textbox" }, "name": { "value": "Password" }, "value": { "value": "secret123" }, "backendDOMNodeId": 202 },
                { "nodeId": "5", "role": { "value": "link" }, "name": { "value": "Docs" }, "backendDOMNodeId": 303 }
            ]
        })
        .to_string();
        let described = json!({
            "202": { "node": { "nodeName": "INPUT", "attributes": ["type", "password"] } }
        })
        .to_string();

        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        let rc = unsafe {
            ass_agent_build_snapshot_ex(
                "https://example.com".as_ptr().cast(),
                19,
                "Example".as_ptr().cast(),
                7,
                ax.as_ptr().cast(),
                ax.len(),
                described.as_ptr().cast(),
                described.len(),
                true,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let snap: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        let text = snap["text"].as_str().unwrap();
        assert!(!text.contains("Long decorative body copy"));
        assert!(!text.contains("secret123"));
        assert!(text.contains("[the person fills this]"));
        assert!(text.contains("[ref=@e1]"));
        assert!(text.contains("[ref=@e2]"));
        assert!(text.contains("[ref=@e3]"));
        assert_eq!(snap["aliases"]["1"], 101);
        assert_eq!(snap["aliases"]["2"], 202);
        assert_eq!(snap["aliases"]["3"], 303);

        // Diff identical -> unchanged
        let rc = unsafe {
            ass_agent_diff_snapshots(
                text.as_ptr().cast(),
                text.len(),
                text.as_ptr().cast(),
                text.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let same: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert_eq!(same["unchanged"], true);

        // Diff modified -> reports added & removed lines
        let next = format!("{text}- button \"Checkout\" [ref=@e4]\n");
        let rc = unsafe {
            ass_agent_diff_snapshots(
                text.as_ptr().cast(),
                text.len(),
                next.as_ptr().cast(),
                next.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let diff: Value = serde_json::from_str(&take_rust_string(out_ptr, out_len)).unwrap();
        assert_eq!(diff["unchanged"], false);
        assert_eq!(diff["added"], 1);
        assert_eq!(diff["removed"], 0);
        assert!(
            diff["text"]
                .as_str()
                .unwrap()
                .contains("+ - button \"Checkout\"")
        );
    }

    #[test]
    fn ffi_wave_ag4_consequential_allowlist_and_invisible_unicode_guards() {
        let mut out_ptr = ptr::null_mut();
        let mut out_len = 0;
        let hit = unsafe {
            ass_agent_check_consequential(
                b"button".as_ptr().cast(),
                6,
                b"Place Order Now".as_ptr().cast(),
                15,
                b"https://shop.example.com/cart".as_ptr().cast(),
                29,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(hit);
        assert!(take_rust_string(out_ptr, out_len).contains("financial"));

        let safe = unsafe {
            ass_agent_check_consequential(
                b"button".as_ptr().cast(),
                6,
                b"Next Page".as_ptr().cast(),
                9,
                b"https://shop.example.com/list".as_ptr().cast(),
                29,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(!safe);

        // Long (5 KiB) checkout URLs are accepted and classified normally, while
        // oversized (>10 KiB) URLs fail CLOSED (require confirmation), never open.
        let long_url = format!("https://shop.example.com/checkout?pad={}", "a".repeat(5000));
        let long_url_hit = unsafe {
            ass_agent_check_consequential(
                b"button".as_ptr().cast(),
                6,
                b"Pay Now".as_ptr().cast(),
                7,
                long_url.as_ptr().cast(),
                long_url.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(long_url_hit);
        assert!(take_rust_string(out_ptr, out_len).contains("financial"));

        let huge_url = format!("https://example.com/?pad={}", "a".repeat(10_000));
        let oversized_url_hit = unsafe {
            ass_agent_check_consequential(
                b"button".as_ptr().cast(),
                6,
                b"Next Page".as_ptr().cast(),
                9,
                huge_url.as_ptr().cast(),
                huge_url.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(oversized_url_hit);
        assert!(take_rust_string(out_ptr, out_len).contains("confirmation"));

        // Destructive links (`role == "link"`) must also trigger consequential confirmation.
        let link_hit = unsafe {
            ass_agent_check_consequential(
                b"link".as_ptr().cast(),
                4,
                b"Delete Account".as_ptr().cast(),
                14,
                b"https://example.com/settings".as_ptr().cast(),
                28,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert!(link_hit);
        assert!(!take_rust_string(out_ptr, out_len).is_empty());

        let rules = b"*.github.com\n127.0.0.1";
        assert!(unsafe {
            ass_agent_host_matches_allowlist(
                b"https://api.github.com/repos".as_ptr().cast(),
                28,
                rules.as_ptr().cast(),
                rules.len(),
            )
        });
        assert!(!unsafe {
            ass_agent_host_matches_allowlist(
                b"https://evilgithub.com/".as_ptr().cast(),
                23,
                rules.as_ptr().cast(),
                rules.len(),
            )
        });
        // Reject broad single-label wildcards like `*.com`.
        assert!(!unsafe {
            ass_agent_host_matches_allowlist(
                b"https://bank.com/".as_ptr().cast(),
                17,
                b"*.com".as_ptr().cast(),
                5,
            )
        });

        let smuggled = "Hello\u{200B}\u{202E}\u{E0041}World";
        let rc = unsafe {
            ass_agent_strip_invisible(
                smuggled.as_ptr().cast(),
                smuggled.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        assert_eq!(take_rust_string(out_ptr, out_len), "HelloWorld");

        let recipe = br#"{"version":1,"id":"Demo Flow","steps":[{"action":"open","url":"http://127.0.0.1:9000/"},{"action":"click","role":"button","name":"Go"}]}"#;
        let prc = unsafe {
            ass_agent_parse_recipe(
                recipe.as_ptr().cast(),
                recipe.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(prc, 0);
        let parsed_recipe = take_rust_string(out_ptr, out_len);
        assert!(parsed_recipe.contains("\"step_count\":2"));

        let snap = b"- link \"Home\" [ref=@e1]\n- button \"Go\" [ref=@e3]\n";
        let rrc = unsafe {
            ass_agent_resolve_semantic_ref(
                snap.as_ptr().cast(),
                snap.len(),
                b"button".as_ptr().cast(),
                6,
                b"Go".as_ptr().cast(),
                2,
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rrc, 0);
        assert_eq!(take_rust_string(out_ptr, out_len), "@e3");
    }
}
