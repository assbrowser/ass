//! C ABI exports for Chromium (`rust_static_library("ass_sync_rs")`).
//!
//! Lets Chromium's in-browser `AssSyncService` perform Vault v2 (Argon2id +
//! random 256-bit vault key + ChaCha20-Poly1305) encryption/decryption, LWW
//! conflict merging, and 256-bit symmetric local QR pairing while routing all
//! network I/O through Chromium's BoringSSL `URLLoaderFactory` (inheriting
//! post-quantum TLS automatically).

use std::ffi::c_char;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::slice;

use serde::{Deserialize, Serialize};

use crate::argon2::Argon2Params;
use crate::client::{
    VaultV2WrapMeta, open_state_with_key, seal_state_v2, unwrap_vault_key_v2, wrap_vault_key_v2,
};
use crate::crypto::{b64_decode, b64_encode, derive_key, random_bytes, zeroize_bytes};
use crate::pairing::{decode_local_pairing_uri, encode_local_pairing_uri};
use crate::state::SyncState;
use crate::vault::{
    MAX_PBKDF2_ITERATIONS, MIN_PBKDF2_ITERATIONS, PutRequest, VAULT_FORMAT, VAULT_FORMAT_V2,
    VaultEnvelope,
};

const MAX_FFI_JSON_BYTES: usize = 8 * 1024 * 1024;
const ERR_INVALID_ARGS: i32 = -1;
const ERR_TOO_LARGE: i32 = -2;
const ERR_INVALID_UTF8: i32 = -3;
const ERR_INVALID_DATA: i32 = -5;
const ERR_CRYPTO: i32 = -6;
const ERR_ROLLBACK: i32 = -7;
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

unsafe fn init_out(out_ptr: *mut *mut u8, out_len: *mut usize) {
    if !out_ptr.is_null() {
        // SAFETY: caller guarantees valid writable pointer when non-null.
        unsafe { *out_ptr = ptr::null_mut() };
    }
    if !out_len.is_null() {
        // SAFETY: caller guarantees valid writable pointer when non-null.
        unsafe { *out_len = 0 };
    }
}

unsafe fn write_out(bytes: Vec<u8>, out_ptr: *mut *mut u8, out_len: *mut usize) -> bool {
    if out_ptr.is_null() || out_len.is_null() {
        return false;
    }
    let boxed = bytes.into_boxed_slice();
    let len = boxed.len();
    let raw = Box::into_raw(boxed).cast::<u8>();
    // SAFETY: checked non-null above.
    unsafe {
        *out_ptr = raw;
        *out_len = len;
    }
    true
}

#[derive(Deserialize)]
struct SealV2Request {
    state: SyncState,
    device_id: String,
    expected_revision: u64,
    #[serde(default)]
    passphrase: Option<String>,
    #[serde(default)]
    vault_key_b64: Option<String>,
    #[serde(default)]
    salt_b64: Option<String>,
    #[serde(default)]
    wrapped_key_nonce_b64: Option<String>,
    #[serde(default)]
    wrapped_key_b64: Option<String>,
    #[serde(default)]
    kdf_memory_kib: Option<u32>,
    #[serde(default)]
    kdf_iterations: Option<u32>,
    #[serde(default)]
    kdf_parallelism: Option<u32>,
}

#[derive(Serialize)]
struct SealV2Response {
    put_request: PutRequest,
    put_request_json: String,
    vault_key_b64: String,
    salt_b64: String,
    wrapped_key_nonce_b64: String,
    wrapped_key_b64: String,
    kdf_memory_kib: u32,
    kdf_iterations: u32,
    kdf_parallelism: u32,
}

#[derive(Deserialize)]
struct OpenMergeRequest {
    #[serde(default)]
    envelope: Option<VaultEnvelope>,
    #[serde(default)]
    envelope_json: Option<String>,
    local_state: SyncState,
    last_seen_revision: u64,
    #[serde(default)]
    passphrase: Option<String>,
    #[serde(default)]
    vault_key_b64: Option<String>,
}

#[derive(Serialize)]
struct OpenMergeResponse {
    revision: u64,
    format: u32,
    kdf: String,
    merged_state: SyncState,
    vault_key_b64: String,
    salt_b64: Option<String>,
    wrapped_key_nonce_b64: Option<String>,
    wrapped_key_b64: Option<String>,
    kdf_memory_kib: Option<u32>,
    kdf_iterations: Option<u32>,
    kdf_parallelism: Option<u32>,
}

#[derive(Deserialize)]
struct PairCreateRequest {
    server_url: String,
    vault_key_b64: String,
    bearer_token: String,
}

#[derive(Serialize)]
struct PairBundleJson {
    uri: String,
    server_url: String,
    vault_key_b64: String,
    bearer_token: String,
    sas_code: String,
}

fn decode_vault_key(b64: &str) -> Result<[u8; 32], i32> {
    let mut bytes = b64_decode(b64.trim()).map_err(|_| ERR_CRYPTO)?;
    if bytes.len() != 32 {
        zeroize_bytes(&mut bytes);
        return Err(ERR_CRYPTO);
    }
    let mut key = [0u8; 32];
    key.copy_from_slice(&bytes);
    zeroize_bytes(&mut bytes);
    Ok(key)
}

fn handle_seal_v2(input: &str) -> Result<Vec<u8>, i32> {
    let req: SealV2Request = serde_json::from_str(input).map_err(|_| ERR_INVALID_DATA)?;
    let target_rev = req
        .expected_revision
        .checked_add(1)
        .ok_or(ERR_INVALID_DATA)?;
    let params = Argon2Params {
        memory_kib: req
            .kdf_memory_kib
            .unwrap_or(crate::argon2::DEFAULT_ARGON2_MEMORY_KIB),
        iterations: req
            .kdf_iterations
            .unwrap_or(crate::argon2::DEFAULT_ARGON2_ITERATIONS),
        parallelism: req
            .kdf_parallelism
            .unwrap_or(crate::argon2::DEFAULT_ARGON2_PARALLELISM),
    };
    params.validate().map_err(|_| ERR_INVALID_DATA)?;

    let mut vault_key = match req.vault_key_b64.as_deref() {
        Some(k) if !k.trim().is_empty() => decode_vault_key(k)?,
        _ => random_bytes::<32>().map_err(|_| ERR_CRYPTO)?,
    };

    let wrap_meta = match (
        req.salt_b64.as_deref(),
        req.wrapped_key_nonce_b64.as_deref(),
        req.wrapped_key_b64.as_deref(),
    ) {
        (Some(s), Some(n), Some(w)) if !s.is_empty() && !n.is_empty() && !w.is_empty() => {
            VaultV2WrapMeta {
                salt_b64: s.to_owned(),
                params,
                wrapped_key_nonce_b64: n.to_owned(),
                wrapped_key_b64: w.to_owned(),
            }
        }
        _ => {
            let pw = req.passphrase.as_deref().unwrap_or("");
            if pw.is_empty() {
                zeroize_bytes(&mut vault_key);
                return Err(ERR_INVALID_ARGS);
            }
            wrap_vault_key_v2(&vault_key, pw.as_bytes(), params).map_err(|_| ERR_CRYPTO)?
        }
    };

    let env = seal_state_v2(
        &req.state,
        &vault_key,
        target_rev,
        &req.device_id,
        &wrap_meta,
    )
    .map_err(|_| ERR_CRYPTO)?;
    let vk_b64 = b64_encode(&vault_key);
    zeroize_bytes(&mut vault_key);

    let put_request = PutRequest {
        expected_revision: req.expected_revision,
        envelope: env,
    };
    let put_request_json = serde_json::to_string(&put_request).map_err(|_| ERR_INVALID_DATA)?;

    let resp = SealV2Response {
        put_request,
        put_request_json,
        vault_key_b64: vk_b64,
        salt_b64: wrap_meta.salt_b64,
        wrapped_key_nonce_b64: wrap_meta.wrapped_key_nonce_b64,
        wrapped_key_b64: wrap_meta.wrapped_key_b64,
        kdf_memory_kib: wrap_meta.params.memory_kib,
        kdf_iterations: wrap_meta.params.iterations,
        kdf_parallelism: wrap_meta.params.parallelism,
    };
    serde_json::to_vec(&resp).map_err(|_| ERR_INVALID_DATA)
}

fn handle_open_merge(input: &str) -> Result<Vec<u8>, i32> {
    let mut req: OpenMergeRequest = serde_json::from_str(input).map_err(|_| ERR_INVALID_DATA)?;
    let envelope: VaultEnvelope = match (req.envelope, req.envelope_json.as_deref()) {
        (Some(env), _) => env,
        (None, Some(raw)) => serde_json::from_str(raw).map_err(|_| ERR_INVALID_DATA)?,
        (None, None) => return Err(ERR_INVALID_DATA),
    };
    if envelope.revision == 0 || envelope.revision < req.last_seen_revision {
        return Err(ERR_ROLLBACK);
    }
    envelope.validate().map_err(|_| ERR_CRYPTO)?;

    let mut vault_key = if let Some(vk_b64) = req.vault_key_b64.as_deref()
        && !vk_b64.trim().is_empty()
    {
        decode_vault_key(vk_b64)?
    } else if envelope.format == VAULT_FORMAT_V2 {
        let pw = req.passphrase.as_deref().unwrap_or("");
        if pw.is_empty() {
            return Err(ERR_INVALID_ARGS);
        }
        unwrap_vault_key_v2(&envelope, pw.as_bytes()).map_err(|_| ERR_CRYPTO)?
    } else if envelope.format == VAULT_FORMAT {
        let pw = req.passphrase.as_deref().unwrap_or("");
        if pw.is_empty() {
            return Err(ERR_INVALID_ARGS);
        }
        let salt = match envelope.salt_b64.as_deref() {
            Some(s) => b64_decode(s).map_err(|_| ERR_CRYPTO)?,
            None => b"ass-sync-default-salt".to_vec(),
        };
        let iters = envelope.kdf_iterations.unwrap_or(600_000);
        if !(MIN_PBKDF2_ITERATIONS..=MAX_PBKDF2_ITERATIONS).contains(&iters) {
            return Err(ERR_CRYPTO);
        }
        derive_key(pw.as_bytes(), &salt, iters)
    } else {
        return Err(ERR_CRYPTO);
    };

    let remote = open_state_with_key(&envelope, &vault_key).map_err(|_| {
        zeroize_bytes(&mut vault_key);
        ERR_CRYPTO
    })?;
    req.local_state.merge(&remote);
    let vk_b64 = b64_encode(&vault_key);
    zeroize_bytes(&mut vault_key);

    let kdf = if envelope.format == VAULT_FORMAT_V2 {
        envelope
            .kdf
            .clone()
            .unwrap_or_else(|| "argon2id".to_owned())
    } else {
        "pbkdf2-hmac-sha256".to_owned()
    };

    let resp = OpenMergeResponse {
        revision: envelope.revision,
        format: envelope.format,
        kdf,
        merged_state: req.local_state,
        vault_key_b64: vk_b64,
        salt_b64: envelope.salt_b64,
        wrapped_key_nonce_b64: envelope.wrapped_key_nonce_b64,
        wrapped_key_b64: envelope.wrapped_key_b64,
        kdf_memory_kib: envelope.kdf_memory_kib,
        kdf_iterations: envelope.kdf_iterations,
        kdf_parallelism: envelope.kdf_parallelism,
    };
    serde_json::to_vec(&resp).map_err(|_| ERR_INVALID_DATA)
}

/// Seals a `SyncState` into a Vault v2 `PutRequest` JSON using Argon2id + random 256-bit vault key.
///
/// # Safety
/// `req_ptr` must point to `req_len` readable bytes; `out_ptr` and `out_len` must be valid writable pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_sync_v2_seal_json(
    req_ptr: *const c_char,
    req_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    unsafe { init_out(out_ptr, out_len) };
    let res = catch_unwind(AssertUnwindSafe(|| {
        let req_str = unsafe { read_utf8(req_ptr, req_len, MAX_FFI_JSON_BYTES)? };
        let out = handle_seal_v2(req_str)?;
        if !unsafe { write_out(out, out_ptr, out_len) } {
            return Err(ERR_INVALID_ARGS);
        }
        Ok(0)
    }));
    match res {
        Ok(Ok(code)) => code,
        Ok(Err(code)) => code,
        Err(_) => ERR_PANIC,
    }
}

/// Opens a Vault v1 or v2 envelope JSON, enforces rollback protection, and merges into `local_state`.
///
/// # Safety
/// `req_ptr` must point to `req_len` readable bytes; `out_ptr` and `out_len` must be valid writable pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_sync_v2_open_and_merge_json(
    req_ptr: *const c_char,
    req_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    unsafe { init_out(out_ptr, out_len) };
    let res = catch_unwind(AssertUnwindSafe(|| {
        let req_str = unsafe { read_utf8(req_ptr, req_len, MAX_FFI_JSON_BYTES)? };
        let out = handle_open_merge(req_str)?;
        if !unsafe { write_out(out, out_ptr, out_len) } {
            return Err(ERR_INVALID_ARGS);
        }
        Ok(0)
    }));
    match res {
        Ok(Ok(code)) => code,
        Ok(Err(code)) => code,
        Err(_) => ERR_PANIC,
    }
}

/// Creates a 256-bit symmetric local pairing URI (`ass-pair://v1?...`) and 6-digit SAS code.
///
/// # Safety
/// `req_ptr` must point to `req_len` readable bytes; `out_ptr` and `out_len` must be valid writable pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_sync_pair_create_local_json(
    req_ptr: *const c_char,
    req_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    unsafe { init_out(out_ptr, out_len) };
    let res = catch_unwind(AssertUnwindSafe(|| {
        let req_str = unsafe { read_utf8(req_ptr, req_len, MAX_FFI_JSON_BYTES)? };
        let req: PairCreateRequest = serde_json::from_str(req_str).map_err(|_| ERR_INVALID_DATA)?;
        let mut vault_key = if req.vault_key_b64.trim().is_empty() {
            random_bytes::<32>().map_err(|_| ERR_CRYPTO)?
        } else {
            decode_vault_key(&req.vault_key_b64)?
        };
        let (uri, sas_code) =
            encode_local_pairing_uri(&req.server_url, &vault_key, &req.bearer_token).map_err(
                |_| {
                    zeroize_bytes(&mut vault_key);
                    ERR_INVALID_DATA
                },
            )?;
        let resp = PairBundleJson {
            uri,
            server_url: req.server_url.trim().to_owned(),
            vault_key_b64: b64_encode(&vault_key),
            bearer_token: req.bearer_token.trim().to_owned(),
            sas_code,
        };
        zeroize_bytes(&mut vault_key);
        let out = serde_json::to_vec(&resp).map_err(|_| ERR_INVALID_DATA)?;
        if !unsafe { write_out(out, out_ptr, out_len) } {
            return Err(ERR_INVALID_ARGS);
        }
        Ok(0)
    }));
    match res {
        Ok(Ok(code)) => code,
        Ok(Err(code)) => code,
        Err(_) => ERR_PANIC,
    }
}

/// Parses and verifies a 256-bit symmetric local pairing URI (`ass-pair://v1?...`).
///
/// # Safety
/// `uri_ptr` must point to `uri_len` readable bytes; `out_ptr` and `out_len` must be valid writable pointers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_sync_pair_parse_local_json(
    uri_ptr: *const c_char,
    uri_len: usize,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    unsafe { init_out(out_ptr, out_len) };
    let res = catch_unwind(AssertUnwindSafe(|| {
        let uri_str = unsafe { read_utf8(uri_ptr, uri_len, 8192)? };
        let bundle = decode_local_pairing_uri(uri_str).map_err(|_| ERR_INVALID_DATA)?;
        let resp = PairBundleJson {
            uri: uri_str.trim().to_owned(),
            server_url: bundle.server_url.clone(),
            vault_key_b64: b64_encode(&bundle.vault_key),
            bearer_token: bundle.bearer_token.clone(),
            sas_code: bundle.sas_code.clone(),
        };
        let out = serde_json::to_vec(&resp).map_err(|_| ERR_INVALID_DATA)?;
        if !unsafe { write_out(out, out_ptr, out_len) } {
            return Err(ERR_INVALID_ARGS);
        }
        Ok(0)
    }));
    match res {
        Ok(Ok(code)) => code,
        Ok(Err(code)) => code,
        Err(_) => ERR_PANIC,
    }
}

/// Zeroizes and frees a byte buffer returned by `ass_sync_*` FFI functions.
///
/// # Safety
/// `ptr` and `len` must have been returned by an `ass_sync_*` FFI function and not yet freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ass_sync_bytes_free(ptr: *mut u8, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    // SAFETY: `ptr`/`len` came from `Box::into_raw(bytes.into_boxed_slice())`.
    unsafe {
        let slice_ptr = ptr::slice_from_raw_parts_mut(ptr, len);
        let mut boxed = Box::from_raw(slice_ptr);
        zeroize_bytes(&mut boxed);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::state::{Stamp, SyncedTab};

    #[test]
    fn vault_v2_argon2id_seal_unwrap_and_tamper_resistance() {
        let mut state = SyncState::new();
        state.upsert_tab(SyncedTab {
            id: "tab-1".into(),
            url: "https://example.org/pq".into(),
            title: "PQ Docs".into(),
            pinned: true,
            workspace: "personal".into(),
            order: 0,
            deleted: false,
            stamp: Stamp::new(100, "dev-a"),
        });

        let fast_params = Argon2Params {
            memory_kib: 1024,
            iterations: 2,
            parallelism: 1,
        };
        let key = random_bytes::<32>().unwrap();
        let wrap = wrap_vault_key_v2(&key, b"strong-passphrase", fast_params).unwrap();
        let env = seal_state_v2(&state, &key, 1, "dev-a", &wrap).unwrap();
        assert_eq!(env.format, VAULT_FORMAT_V2);
        assert_eq!(env.kdf.as_deref(), Some("argon2id"));

        // Unwrap via passphrase and decrypt
        let unwrapped = unwrap_vault_key_v2(&env, b"strong-passphrase").unwrap();
        assert_eq!(unwrapped, key);
        let opened = open_state_with_key(&env, &unwrapped).unwrap();
        assert_eq!(opened.tabs.len(), 1);
        assert_eq!(opened.tabs["tab-1"].url, "https://example.org/pq");

        // Wrong passphrase fails unwrap
        assert!(unwrap_vault_key_v2(&env, b"wrong-passphrase").is_err());

        // Tampering with KDF memory param fails BOTH unwrap and payload AAD!
        let mut tampered = env.clone();
        tampered.kdf_memory_kib = Some(2048);
        assert!(unwrap_vault_key_v2(&tampered, b"strong-passphrase").is_err());
        assert!(open_state_with_key(&tampered, &key).is_err());
    }

    #[test]
    fn ffi_v2_seal_open_merge_and_local_pairing_round_trip() {
        let req = serde_json::json!({
            "state": SyncState::new(),
            "device_id": "dev-a",
            "expected_revision": 0,
            "passphrase": "test-passphrase-v2",
            "kdf_memory_kib": 1024,
            "kdf_iterations": 2,
            "kdf_parallelism": 1
        })
        .to_string();
        let mut out_ptr: *mut u8 = ptr::null_mut();
        let mut out_len: usize = 0;
        let rc = unsafe {
            ass_sync_v2_seal_json(
                req.as_ptr().cast::<c_char>(),
                req.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc, 0);
        let sealed_json = unsafe {
            let s = std::str::from_utf8(slice::from_raw_parts(out_ptr, out_len))
                .unwrap()
                .to_owned();
            ass_sync_bytes_free(out_ptr, out_len);
            s
        };
        let sealed: serde_json::Value = serde_json::from_str(&sealed_json).unwrap();
        assert_eq!(sealed["put_request"]["envelope"]["format"], 2);
        assert_eq!(sealed["put_request"]["envelope"]["kdf"], "argon2id");
        let vk_b64 = sealed["vault_key_b64"].as_str().unwrap().to_owned();

        // Pair second device with 256-bit symmetric local URI (no passphrase needed!)
        let pair_req = serde_json::json!({
            "server_url": "https://sync.example.com",
            "vault_key_b64": vk_b64,
            "bearer_token": "tok_xyz"
        })
        .to_string();
        let rc_pair = unsafe {
            ass_sync_pair_create_local_json(
                pair_req.as_ptr().cast::<c_char>(),
                pair_req.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc_pair, 0);
        let pair_json = unsafe {
            let s = std::str::from_utf8(slice::from_raw_parts(out_ptr, out_len))
                .unwrap()
                .to_owned();
            ass_sync_bytes_free(out_ptr, out_len);
            s
        };
        let paired: serde_json::Value = serde_json::from_str(&pair_json).unwrap();
        let uri = paired["uri"].as_str().unwrap();

        // Parse pairing URI on device B
        let rc_parse = unsafe {
            ass_sync_pair_parse_local_json(
                uri.as_ptr().cast::<c_char>(),
                uri.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc_parse, 0);
        let parsed_json = unsafe {
            let s = std::str::from_utf8(slice::from_raw_parts(out_ptr, out_len))
                .unwrap()
                .to_owned();
            ass_sync_bytes_free(out_ptr, out_len);
            s
        };
        let parsed: serde_json::Value = serde_json::from_str(&parsed_json).unwrap();
        assert_eq!(parsed["vault_key_b64"], sealed["vault_key_b64"]);

        // Device B opens envelope using ONLY the paired 256-bit vault key
        let open_req = serde_json::json!({
            "envelope": sealed["put_request"]["envelope"],
            "local_state": SyncState::new(),
            "last_seen_revision": 0,
            "vault_key_b64": parsed["vault_key_b64"]
        })
        .to_string();
        let rc_open = unsafe {
            ass_sync_v2_open_and_merge_json(
                open_req.as_ptr().cast::<c_char>(),
                open_req.len(),
                &mut out_ptr,
                &mut out_len,
            )
        };
        assert_eq!(rc_open, 0);
        unsafe { ass_sync_bytes_free(out_ptr, out_len) };
    }

    #[test]
    fn ffi_rejects_unbounded_v1_pbkdf2_iterations() {
        for bad_iters in [0_u32, 99_999, 5_000_001, u32::MAX] {
            let env = VaultEnvelope {
                format: VAULT_FORMAT,
                revision: 1,
                updated_ms: 1,
                device_id: "dev-a".to_owned(),
                cipher: "chacha20-poly1305-rfc8439".to_owned(),
                salt_b64: Some(b64_encode(b"0123456789abcdef")),
                kdf_iterations: Some(bad_iters),
                kdf: None,
                kdf_memory_kib: None,
                kdf_parallelism: None,
                wrapped_key_nonce_b64: None,
                wrapped_key_b64: None,
                nonce_b64: b64_encode(&[0_u8; 12]),
                ciphertext_b64: b64_encode(&[0_u8; 32]),
            };
            assert!(env.validate().is_err(), "expected error for {bad_iters}");
            let req = serde_json::json!({
                "envelope": env,
                "local_state": SyncState::new(),
                "last_seen_revision": 0,
                "passphrase": "pw"
            })
            .to_string();
            let mut out_ptr: *mut u8 = ptr::null_mut();
            let mut out_len: usize = 0;
            let rc = unsafe {
                ass_sync_v2_open_and_merge_json(
                    req.as_ptr().cast::<c_char>(),
                    req.len(),
                    &mut out_ptr,
                    &mut out_len,
                )
            };
            assert_eq!(rc, ERR_CRYPTO, "expected ERR_CRYPTO for {bad_iters}");
        }
    }
}
