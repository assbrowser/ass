//! End-to-end encrypted self-hosted sync client (`SyncClient`).
//!
//! Encrypts `SyncState` locally using RFC 8439 ChaCha20-Poly1305 with OS CSPRNG
//! 96-bit nonces and authenticated `VaultEnvelope` metadata AAD before upload,
//! pulls/decrypts remote state with strict monotonic revision tracking, and
//! resolves `409 Conflict` automatically via deterministic LWW merge + re-encrypt
//! + retry. Zero external HTTP crates.

use crate::argon2::{Argon2Params, derive_key_argon2id};
use crate::crypto::{b64_decode, b64_encode, open, random_bytes, seal, zeroize_bytes};
use crate::state::SyncState;
use crate::vault::{
    KDF_ARGON2ID, MAX_VAULT_BYTES, PutRequest, VAULT_FORMAT, VAULT_FORMAT_V2, VaultEnvelope,
};
use std::io::{self, Read, Write};
use std::net::{IpAddr, Ipv6Addr, TcpStream};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

pub const CIPHER_NAME: &str = "chacha20-poly1305-rfc8439";
const AAD_PREFIX: &[u8] = b"ass-sync-vault-v1";
const AAD_PREFIX_V2: &[u8] = b"ass-sync-vault-v2";
const AAD_PREFIX_V2_WRAP: &[u8] = b"ass-sync-vault-v2-wrap";
const MAX_CONFLICT_RETRIES: usize = 4;
const MAX_RESPONSE_BYTES: usize = MAX_VAULT_BYTES + 65_536;

/// Vault v2 Argon2id key-wrapping metadata (authenticated via AEAD AAD).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VaultV2WrapMeta {
    pub salt_b64: String,
    pub params: Argon2Params,
    pub wrapped_key_nonce_b64: String,
    pub wrapped_key_b64: String,
}

fn wrap_key_aad(salt_b64: &str, params: Argon2Params) -> Vec<u8> {
    let mut aad = Vec::with_capacity(96);
    aad.extend_from_slice(AAD_PREFIX_V2_WRAP);
    aad.push(0);
    aad.extend_from_slice(&VAULT_FORMAT_V2.to_le_bytes());
    append_len_prefixed(&mut aad, KDF_ARGON2ID.as_bytes());
    append_len_prefixed(&mut aad, salt_b64.as_bytes());
    aad.extend_from_slice(&params.memory_kib.to_le_bytes());
    aad.extend_from_slice(&params.iterations.to_le_bytes());
    aad.extend_from_slice(&params.parallelism.to_le_bytes());
    aad
}

/// Wraps a random 256-bit vault key with a KEK derived from `passphrase` via RFC 9106 Argon2id.
pub fn wrap_vault_key_v2(
    vault_key: &[u8; 32],
    passphrase: &[u8],
    params: Argon2Params,
) -> Result<VaultV2WrapMeta, SyncError> {
    params.validate().map_err(SyncError::Crypto)?;
    let salt = random_bytes::<16>().map_err(SyncError::Io)?;
    let salt_b64 = b64_encode(&salt);
    let mut kek = derive_key_argon2id(passphrase, &salt, params).map_err(SyncError::Crypto)?;
    let nonce = random_bytes::<12>().map_err(SyncError::Io)?;
    let aad = wrap_key_aad(&salt_b64, params);
    let wrapped = seal(&kek, &nonce, &aad, vault_key);
    zeroize_bytes(&mut kek);
    Ok(VaultV2WrapMeta {
        salt_b64,
        params,
        wrapped_key_nonce_b64: b64_encode(&nonce),
        wrapped_key_b64: b64_encode(&wrapped),
    })
}

/// Unwraps the random 256-bit vault key from a Vault v2 envelope using `passphrase` via Argon2id.
pub fn unwrap_vault_key_v2(env: &VaultEnvelope, passphrase: &[u8]) -> Result<[u8; 32], SyncError> {
    if env.format != VAULT_FORMAT_V2 {
        return Err(SyncError::Crypto("not a v2 vault envelope"));
    }
    env.validate().map_err(SyncError::Crypto)?;
    let salt_b64 = env
        .salt_b64
        .as_deref()
        .ok_or(SyncError::Crypto("missing v2 salt_b64"))?;
    let salt = b64_decode(salt_b64).map_err(SyncError::Crypto)?;
    let params = Argon2Params {
        memory_kib: env
            .kdf_memory_kib
            .ok_or(SyncError::Crypto("missing kdf_memory_kib"))?,
        iterations: env
            .kdf_iterations
            .ok_or(SyncError::Crypto("missing kdf_iterations"))?,
        parallelism: env
            .kdf_parallelism
            .ok_or(SyncError::Crypto("missing kdf_parallelism"))?,
    };
    let mut kek = derive_key_argon2id(passphrase, &salt, params).map_err(SyncError::Crypto)?;
    let nonce_vec = b64_decode(
        env.wrapped_key_nonce_b64
            .as_deref()
            .ok_or(SyncError::Crypto("missing wrapped_key_nonce_b64"))?,
    )
    .map_err(SyncError::Crypto)?;
    let nonce: [u8; 12] = nonce_vec
        .try_into()
        .map_err(|_| SyncError::Crypto("invalid wrapped_key_nonce_b64"))?;
    let wrapped = b64_decode(
        env.wrapped_key_b64
            .as_deref()
            .ok_or(SyncError::Crypto("missing wrapped_key_b64"))?,
    )
    .map_err(SyncError::Crypto)?;
    let aad = wrap_key_aad(salt_b64, params);
    let mut unwrapped = open(&kek, &nonce, &aad, &wrapped).map_err(SyncError::Crypto)?;
    zeroize_bytes(&mut kek);
    if unwrapped.len() != 32 {
        zeroize_bytes(&mut unwrapped);
        return Err(SyncError::Crypto("invalid unwrapped vault key length"));
    }
    let mut vault_key = [0u8; 32];
    vault_key.copy_from_slice(&unwrapped);
    zeroize_bytes(&mut unwrapped);
    Ok(vault_key)
}

/// Encrypts `state` into a Vault v2 envelope under `vault_key` with authenticated Argon2id wrap metadata.
pub fn seal_state_v2(
    state: &SyncState,
    vault_key: &[u8; 32],
    target_rev: u64,
    device_id: &str,
    wrap_meta: &VaultV2WrapMeta,
) -> Result<VaultEnvelope, SyncError> {
    state.validate().map_err(SyncError::Codec)?;
    let now_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64;
    let nonce = random_bytes::<12>().map_err(SyncError::Io)?;
    let mut plaintext = serde_json::to_vec(state).map_err(|e| SyncError::Codec(e.to_string()))?;
    let mut env = VaultEnvelope {
        format: VAULT_FORMAT_V2,
        revision: target_rev,
        updated_ms: now_ms,
        device_id: device_id.to_owned(),
        cipher: CIPHER_NAME.to_owned(),
        salt_b64: Some(wrap_meta.salt_b64.clone()),
        kdf_iterations: Some(wrap_meta.params.iterations),
        kdf: Some(KDF_ARGON2ID.to_owned()),
        kdf_memory_kib: Some(wrap_meta.params.memory_kib),
        kdf_parallelism: Some(wrap_meta.params.parallelism),
        wrapped_key_nonce_b64: Some(wrap_meta.wrapped_key_nonce_b64.clone()),
        wrapped_key_b64: Some(wrap_meta.wrapped_key_b64.clone()),
        nonce_b64: b64_encode(&nonce),
        ciphertext_b64: String::new(),
    };
    let aad = envelope_aad(&env);
    let sealed = seal(vault_key, &nonce, &aad, &plaintext);
    zeroize_bytes(&mut plaintext);
    env.ciphertext_b64 = b64_encode(&sealed);
    env.validate().map_err(SyncError::Crypto)?;
    Ok(env)
}

/// Decrypts and validates a Vault v1 or Vault v2 envelope given its 256-bit `vault_key`.
pub fn open_state_with_key(
    env: &VaultEnvelope,
    vault_key: &[u8; 32],
) -> Result<SyncState, SyncError> {
    if env.format != VAULT_FORMAT && env.format != VAULT_FORMAT_V2 {
        return Err(SyncError::Crypto("unsupported vault format"));
    }
    if env.cipher != CIPHER_NAME {
        return Err(SyncError::Crypto("unsupported cipher"));
    }
    env.validate().map_err(SyncError::Crypto)?;
    let nonce_vec = b64_decode(&env.nonce_b64).map_err(SyncError::Crypto)?;
    let nonce: [u8; 12] = nonce_vec
        .try_into()
        .map_err(|_| SyncError::Crypto("invalid nonce length"))?;
    let sealed = b64_decode(&env.ciphertext_b64).map_err(SyncError::Crypto)?;
    let aad = envelope_aad(env);
    let mut pt = open(vault_key, &nonce, &aad, &sealed).map_err(SyncError::Crypto)?;
    let parsed: Result<SyncState, _> = serde_json::from_slice(&pt);
    zeroize_bytes(&mut pt);
    let state = parsed.map_err(|e| SyncError::Codec(e.to_string()))?;
    state.validate().map_err(SyncError::Codec)?;
    Ok(state)
}

/// Builds canonical, length-prefixed AEAD Additional Authenticated Data binding all
/// `VaultEnvelope` metadata fields (v1 PBKDF2 or v2 Argon2id + wrapped vault key).
pub fn envelope_aad(env: &VaultEnvelope) -> Vec<u8> {
    let mut aad = Vec::with_capacity(256);
    if env.format == VAULT_FORMAT_V2 {
        aad.extend_from_slice(AAD_PREFIX_V2);
    } else {
        aad.extend_from_slice(AAD_PREFIX);
    }
    aad.push(0);
    aad.extend_from_slice(&env.format.to_le_bytes());
    aad.extend_from_slice(&env.revision.to_le_bytes());
    aad.extend_from_slice(&env.updated_ms.to_le_bytes());
    append_len_prefixed(&mut aad, env.device_id.as_bytes());
    append_len_prefixed(&mut aad, env.cipher.as_bytes());
    match &env.salt_b64 {
        Some(salt) => {
            aad.push(1);
            append_len_prefixed(&mut aad, salt.as_bytes());
        }
        None => aad.push(0),
    }
    match env.kdf_iterations {
        Some(iters) => {
            aad.push(1);
            aad.extend_from_slice(&iters.to_le_bytes());
        }
        None => aad.push(0),
    }
    if env.format == VAULT_FORMAT_V2 {
        append_len_prefixed(&mut aad, env.kdf.as_deref().unwrap_or("").as_bytes());
        aad.extend_from_slice(&env.kdf_memory_kib.unwrap_or(0).to_le_bytes());
        aad.extend_from_slice(&env.kdf_parallelism.unwrap_or(0).to_le_bytes());
        append_len_prefixed(
            &mut aad,
            env.wrapped_key_nonce_b64
                .as_deref()
                .unwrap_or("")
                .as_bytes(),
        );
        append_len_prefixed(
            &mut aad,
            env.wrapped_key_b64.as_deref().unwrap_or("").as_bytes(),
        );
    }
    aad
}

fn append_len_prefixed(buf: &mut Vec<u8>, field: &[u8]) {
    buf.extend_from_slice(&(field.len() as u32).to_le_bytes());
    buf.extend_from_slice(field);
}

/// Returns `true` if `addr` is a valid `host:port` targeting a loopback host
/// (`127.0.0.0/8`, `[::1]`, or `localhost`).
pub fn is_loopback_addr(addr: &str) -> bool {
    if addr.is_empty()
        || addr
            .chars()
            .any(|c| c.is_ascii_control() || c.is_whitespace())
    {
        return false;
    }
    if let Some(after_open) = addr.strip_prefix('[') {
        let Some((host, tail)) = after_open.split_once("]:") else {
            return false;
        };
        if tail.is_empty()
            || !tail.bytes().all(|b| b.is_ascii_digit())
            || tail.parse::<u16>().is_err_and(|_| true)
        {
            return false;
        }
        if tail.parse::<u16>().ok().is_none_or(|p| p == 0) {
            return false;
        }
        return host.parse::<Ipv6Addr>().is_ok_and(|ip| ip.is_loopback());
    }
    let Some((host, port)) = addr.rsplit_once(':') else {
        return false;
    };
    if host.is_empty()
        || port.is_empty()
        || !port.bytes().all(|b| b.is_ascii_digit())
        || port.parse::<u16>().ok().is_none_or(|p| p == 0)
    {
        return false;
    }
    if host.eq_ignore_ascii_case("localhost") {
        return true;
    }
    host.parse::<IpAddr>().is_ok_and(|ip| ip.is_loopback())
}

fn validate_transport_params(
    addr: &str,
    token: &str,
    allow_insecure_plaintext: bool,
) -> Result<(), SyncError> {
    if addr.is_empty()
        || addr.contains('\r')
        || addr.contains('\n')
        || addr.contains('\0')
        || addr.chars().any(char::is_whitespace)
    {
        return Err(SyncError::InvalidConfig(
            "server address must be non-empty without whitespace or control characters",
        ));
    }
    if token.is_empty()
        || token.contains('\r')
        || token.contains('\n')
        || token.contains('\0')
        || token.chars().any(char::is_whitespace)
    {
        return Err(SyncError::InvalidConfig(
            "token must be non-empty without whitespace or control characters",
        ));
    }
    if !allow_insecure_plaintext && !is_loopback_addr(addr) {
        return Err(SyncError::InvalidConfig(
            "refusing cleartext HTTP to non-loopback host; use a loopback TLS proxy/SSH/WireGuard tunnel or explicitly opt in",
        ));
    }
    Ok(())
}

pub struct SyncClient {
    addr: String,
    token: String,
    device_id: String,
    key: [u8; 32],
    last_seen_revision: u64,
    salt_b64: Option<String>,
    kdf_iterations: Option<u32>,
}

impl Drop for SyncClient {
    fn drop(&mut self) {
        zeroize_bytes(&mut self.key);
        let mut token_bytes = std::mem::take(&mut self.token).into_bytes();
        zeroize_bytes(&mut token_bytes);
    }
}

#[derive(Debug)]
pub enum SyncError {
    Io(io::Error),
    Http(u16, String),
    Crypto(&'static str),
    Codec(String),
    InvalidConfig(&'static str),
    Rollback { seen: u64, got: u64 },
    TooManyConflicts,
}

impl SyncClient {
    /// Creates a `SyncClient` enforcing loopback-only cleartext HTTP transport.
    pub fn new(
        addr: impl Into<String>,
        token: impl Into<String>,
        device_id: impl Into<String>,
        key: [u8; 32],
    ) -> Result<Self, SyncError> {
        Self::new_with_options(addr, token, device_id, key, false)
    }

    /// Creates a `SyncClient` with optional opt-in to non-loopback plaintext HTTP.
    pub fn new_with_options(
        addr: impl Into<String>,
        token: impl Into<String>,
        device_id: impl Into<String>,
        key: [u8; 32],
        allow_insecure_plaintext: bool,
    ) -> Result<Self, SyncError> {
        let addr = addr.into();
        let token = token.into();
        let device_id = device_id.into();
        validate_transport_params(&addr, &token, allow_insecure_plaintext)?;
        if device_id.trim().is_empty()
            || device_id.len() > 128
            || device_id.chars().any(char::is_control)
        {
            return Err(SyncError::InvalidConfig(
                "device_id must be 1..=128 bytes without control characters",
            ));
        }
        Ok(Self {
            addr,
            token,
            device_id,
            key,
            last_seen_revision: 0,
            salt_b64: None,
            kdf_iterations: None,
        })
    }

    /// Configures per-vault KDF metadata embedded in uploaded envelopes and authenticated via AAD.
    pub fn set_kdf_metadata(&mut self, salt_b64: Option<String>, kdf_iterations: Option<u32>) {
        self.salt_b64 = salt_b64;
        self.kdf_iterations = kdf_iterations;
    }

    /// Sets the local monotonic high-water revision (e.g. loaded from persisted sync metadata).
    pub fn set_last_seen_revision(&mut self, rev: u64) {
        self.last_seen_revision = rev;
    }

    /// Returns the highest verified revision observed by this client.
    pub fn last_seen_revision(&self) -> u64 {
        self.last_seen_revision
    }

    /// Fetches the raw `VaultEnvelope` (without decrypting) so a CLI can read per-vault KDF
    /// salt/iterations prior to deriving the passphrase key.
    pub fn fetch_raw_envelope(
        addr: &str,
        token: &str,
        allow_insecure_plaintext: bool,
    ) -> Result<Option<VaultEnvelope>, SyncError> {
        validate_transport_params(addr, token, allow_insecure_plaintext)?;
        let (status, body) = raw_http_request(addr, token, "GET", "/v1/vault", None)?;
        match status {
            404 => Ok(None),
            200 => {
                let env: VaultEnvelope =
                    serde_json::from_str(&body).map_err(|e| SyncError::Codec(e.to_string()))?;
                Ok(Some(env))
            }
            code => Err(SyncError::Http(code, body)),
        }
    }

    /// Fetches and decrypts the remote vault. Returns `Ok(None)` if vault is empty (`404`)
    /// and no prior revision has been seen. Rejects rollbacks (`env.revision < last_seen_revision`).
    pub fn pull(&mut self) -> Result<Option<(u64, SyncState)>, SyncError> {
        let (status, body) = self.http_request("GET", "/v1/vault", None)?;
        match status {
            404 => {
                if self.last_seen_revision > 0 {
                    return Err(SyncError::Rollback {
                        seen: self.last_seen_revision,
                        got: 0,
                    });
                }
                Ok(None)
            }
            200 => {
                let env: VaultEnvelope =
                    serde_json::from_str(&body).map_err(|e| SyncError::Codec(e.to_string()))?;
                let state = self.verify_and_decrypt_pulled(&env)?;
                Ok(Some((env.revision, state)))
            }
            code => Err(SyncError::Http(code, body)),
        }
    }

    /// Merges `local` with the remote vault (if any), encrypts locally, and uploads with
    /// automatic `409 Conflict` resolution. Returns `(new_revision, merged_state)`.
    pub fn sync(&mut self, local: SyncState) -> Result<(u64, SyncState), SyncError> {
        let pulled = self.pull()?;
        self.sync_from_pulled(local, pulled)
    }

    /// Like `sync`, using an envelope already fetched via `fetch_raw_envelope` to avoid an
    /// extra initial `GET /v1/vault` round-trip.
    pub fn sync_with_prefetched(
        &mut self,
        local: SyncState,
        prefetched: Option<VaultEnvelope>,
    ) -> Result<(u64, SyncState), SyncError> {
        let pulled = match prefetched {
            None => {
                if self.last_seen_revision > 0 {
                    return Err(SyncError::Rollback {
                        seen: self.last_seen_revision,
                        got: 0,
                    });
                }
                None
            }
            Some(env) => {
                let state = self.verify_and_decrypt_pulled(&env)?;
                Some((env.revision, state))
            }
        };
        self.sync_from_pulled(local, pulled)
    }

    fn sync_from_pulled(
        &mut self,
        mut local: SyncState,
        pulled: Option<(u64, SyncState)>,
    ) -> Result<(u64, SyncState), SyncError> {
        local.validate().map_err(SyncError::Codec)?;
        let mut expected_revision = match pulled {
            Some((rev, remote)) => {
                local.merge(&remote);
                rev
            }
            None => 0,
        };

        for _ in 0..MAX_CONFLICT_RETRIES {
            let target_revision = expected_revision
                .checked_add(1)
                .ok_or_else(|| SyncError::Codec("revision overflow".into()))?;
            let envelope = self.encrypt_state(&local, target_revision)?;
            let req = PutRequest {
                expected_revision,
                envelope,
            };
            let body = serde_json::to_string(&req).map_err(|e| SyncError::Codec(e.to_string()))?;
            let (status, resp_body) = self.http_request("PUT", "/v1/vault", Some(&body))?;
            match status {
                200 => {
                    let stored: VaultEnvelope = serde_json::from_str(&resp_body)
                        .map_err(|e| SyncError::Codec(e.to_string()))?;
                    if stored.revision != target_revision {
                        return Err(SyncError::Rollback {
                            seen: target_revision,
                            got: stored.revision,
                        });
                    }
                    self.last_seen_revision = stored.revision;
                    return Ok((stored.revision, local));
                }
                409 => match self.pull()? {
                    Some((rev, remote)) => {
                        if rev <= expected_revision {
                            return Err(SyncError::Rollback {
                                seen: expected_revision.saturating_add(1),
                                got: rev,
                            });
                        }
                        local.merge(&remote);
                        expected_revision = rev;
                    }
                    None => {
                        return Err(SyncError::Rollback {
                            seen: expected_revision.saturating_add(1),
                            got: 0,
                        });
                    }
                },
                code => return Err(SyncError::Http(code, resp_body)),
            }
        }
        Err(SyncError::TooManyConflicts)
    }

    fn verify_and_decrypt_pulled(&mut self, env: &VaultEnvelope) -> Result<SyncState, SyncError> {
        if env.revision == 0 || env.revision < self.last_seen_revision {
            return Err(SyncError::Rollback {
                seen: self.last_seen_revision,
                got: env.revision,
            });
        }
        let state = self.decrypt_envelope(env)?;
        self.last_seen_revision = env.revision;
        Ok(state)
    }

    fn encrypt_state(
        &self,
        state: &SyncState,
        target_rev: u64,
    ) -> Result<VaultEnvelope, SyncError> {
        let now_ms = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_millis() as u64;
        let nonce = random_bytes::<12>().map_err(SyncError::Io)?;
        let mut plaintext =
            serde_json::to_vec(state).map_err(|e| SyncError::Codec(e.to_string()))?;
        let mut env = VaultEnvelope {
            format: VAULT_FORMAT,
            revision: target_rev,
            updated_ms: now_ms,
            device_id: self.device_id.clone(),
            cipher: CIPHER_NAME.to_owned(),
            salt_b64: self.salt_b64.clone(),
            kdf_iterations: self.kdf_iterations,
            kdf: None,
            kdf_memory_kib: None,
            kdf_parallelism: None,
            wrapped_key_nonce_b64: None,
            wrapped_key_b64: None,
            nonce_b64: b64_encode(&nonce),
            ciphertext_b64: String::new(),
        };
        let aad = envelope_aad(&env);
        let sealed = seal(&self.key, &nonce, &aad, &plaintext);
        zeroize_bytes(&mut plaintext);
        env.ciphertext_b64 = b64_encode(&sealed);
        Ok(env)
    }

    fn decrypt_envelope(&self, env: &VaultEnvelope) -> Result<SyncState, SyncError> {
        if env.format != VAULT_FORMAT {
            return Err(SyncError::Crypto("unsupported vault format"));
        }
        if env.cipher != CIPHER_NAME {
            return Err(SyncError::Crypto("unsupported cipher"));
        }
        env.validate().map_err(SyncError::Crypto)?;

        let nonce_vec = b64_decode(&env.nonce_b64).map_err(SyncError::Crypto)?;
        let nonce: [u8; 12] = nonce_vec
            .try_into()
            .map_err(|_| SyncError::Crypto("invalid nonce length"))?;
        let sealed = b64_decode(&env.ciphertext_b64).map_err(SyncError::Crypto)?;
        let aad = envelope_aad(env);
        let mut pt = open(&self.key, &nonce, &aad, &sealed).map_err(SyncError::Crypto)?;
        let parsed: Result<SyncState, _> = serde_json::from_slice(&pt);
        zeroize_bytes(&mut pt);
        let state = parsed.map_err(|e| SyncError::Codec(e.to_string()))?;
        state.validate().map_err(SyncError::Codec)?;
        Ok(state)
    }

    fn http_request(
        &self,
        method: &str,
        path: &str,
        body: Option<&str>,
    ) -> Result<(u16, String), SyncError> {
        raw_http_request(&self.addr, &self.token, method, path, body)
    }
}

fn raw_http_request(
    addr: &str,
    token: &str,
    method: &str,
    path: &str,
    body: Option<&str>,
) -> Result<(u16, String), SyncError> {
    let mut stream = TcpStream::connect(addr).map_err(SyncError::Io)?;
    let _ = stream.set_read_timeout(Some(Duration::from_secs(10)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(10)));
    let payload = body.unwrap_or("");
    let req = format!(
        "{method} {path} HTTP/1.1\r\nHost: {addr}\r\nAuthorization: Bearer {token}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{payload}",
        payload.len()
    );
    stream.write_all(req.as_bytes()).map_err(SyncError::Io)?;

    let mut raw_bytes = Vec::new();
    stream
        .take((MAX_RESPONSE_BYTES + 1) as u64)
        .read_to_end(&mut raw_bytes)
        .map_err(SyncError::Io)?;
    if raw_bytes.len() > MAX_RESPONSE_BYTES {
        return Err(SyncError::Codec("HTTP response exceeds size limit".into()));
    }
    let raw = String::from_utf8(raw_bytes)
        .map_err(|_| SyncError::Codec("HTTP response is not valid UTF-8".into()))?;
    let (head, resp_body) = raw
        .split_once("\r\n\r\n")
        .ok_or_else(|| SyncError::Codec("malformed HTTP response".into()))?;

    let mut lines = head.split("\r\n");
    let status_line = lines
        .next()
        .ok_or_else(|| SyncError::Codec("missing HTTP status line".into()))?;
    let mut status_parts = status_line.split_whitespace();
    let version = status_parts.next().unwrap_or("");
    if version != "HTTP/1.1" && version != "HTTP/1.0" {
        return Err(SyncError::Codec("unsupported HTTP version".into()));
    }
    let status: u16 = status_parts
        .next()
        .and_then(|s| if s.len() == 3 { s.parse().ok() } else { None })
        .ok_or_else(|| SyncError::Codec("malformed HTTP status".into()))?;

    let mut content_length: Option<usize> = None;
    for line in lines {
        if line.is_empty() {
            continue;
        }
        let Some((k, v)) = line.split_once(':') else {
            return Err(SyncError::Codec("malformed response header".into()));
        };
        let k = k.trim();
        let v = v.trim();
        if k.eq_ignore_ascii_case("transfer-encoding") {
            return Err(SyncError::Codec(
                "unsupported Transfer-Encoding in response".into(),
            ));
        }
        if k.eq_ignore_ascii_case("content-length") {
            if content_length.is_some() {
                return Err(SyncError::Codec(
                    "duplicate Content-Length in response".into(),
                ));
            }
            if v.is_empty() || !v.bytes().all(|b| b.is_ascii_digit()) {
                return Err(SyncError::Codec(
                    "invalid Content-Length in response".into(),
                ));
            }
            let len: usize = v
                .parse()
                .map_err(|_| SyncError::Codec("Content-Length overflow".into()))?;
            if len > MAX_VAULT_BYTES {
                return Err(SyncError::Codec(
                    "response Content-Length exceeds MAX_VAULT_BYTES".into(),
                ));
            }
            content_length = Some(len);
        }
    }

    if let Some(expected_len) = content_length
        && resp_body.len() != expected_len
    {
        return Err(SyncError::Codec(format!(
            "response body length {} does not match Content-Length {}",
            resp_body.len(),
            expected_len
        )));
    }

    Ok((status, resp_body.to_owned()))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::crypto::derive_key;
    use crate::server::SyncServer;
    use crate::state::{Stamp, SyncedTab};
    use crate::vault::VaultStore;
    use std::fs;
    use std::io::{BufRead, BufReader};
    use std::net::TcpListener;
    use std::sync::Arc;
    use std::thread;

    fn make_valid_envelope(
        key: &[u8; 32],
        revision: u64,
        device_id: &str,
        state: &SyncState,
    ) -> VaultEnvelope {
        let nonce = random_bytes::<12>().unwrap();
        let pt = serde_json::to_vec(state).unwrap();
        let mut env = VaultEnvelope {
            format: VAULT_FORMAT,
            revision,
            updated_ms: 1_700_000_000_000 + revision,
            device_id: device_id.into(),
            cipher: CIPHER_NAME.into(),
            salt_b64: None,
            kdf_iterations: None,
            kdf: None,
            kdf_memory_kib: None,
            kdf_parallelism: None,
            wrapped_key_nonce_b64: None,
            wrapped_key_b64: None,
            nonce_b64: b64_encode(&nonce),
            ciphertext_b64: String::new(),
        };
        let aad = envelope_aad(&env);
        env.ciphertext_b64 = b64_encode(&seal(key, &nonce, &aad, &pt));
        env
    }

    fn read_mock_request(stream: &mut TcpStream) -> (String, String) {
        let mut reader = BufReader::new(stream.try_clone().unwrap());
        let mut req_line = String::new();
        reader.read_line(&mut req_line).unwrap();
        let mut content_len = 0usize;
        loop {
            let mut line = String::new();
            reader.read_line(&mut line).unwrap();
            if line == "\r\n" || line == "\n" || line.is_empty() {
                break;
            }
            if let Some((k, v)) = line.split_once(':')
                && k.trim().eq_ignore_ascii_case("content-length")
            {
                content_len = v.trim().parse().unwrap_or(0);
            }
        }
        let mut body = vec![0u8; content_len];
        if content_len > 0 {
            reader.read_exact(&mut body).unwrap();
        }
        (req_line, String::from_utf8(body).unwrap())
    }

    fn write_mock_response(mut stream: TcpStream, status: &str, body: &str) {
        let resp = format!(
            "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
            body.len()
        );
        stream.write_all(resp.as_bytes()).unwrap();
        let _ = stream.flush();
    }

    #[test]
    fn two_devices_end_to_end_encrypted_sync() {
        let dir = std::env::temp_dir().join(format!("ass-sync-e2e-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = VaultStore::new(&dir).unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = Arc::new(SyncServer::new(store, "super-secret-sync-token".into()));
        let srv = Arc::clone(&server);

        let handle = thread::spawn(move || {
            for _ in 0..6 {
                let (stream, _) = listener.accept().unwrap();
                let _ = srv.handle(stream);
            }
        });

        let key = derive_key(b"my-passphrase", b"ass-salt-2026", 1000);
        let mut mac_a =
            SyncClient::new(addr.to_string(), "super-secret-sync-token", "mac-a", key).unwrap();
        let mut mac_b =
            SyncClient::new(addr.to_string(), "super-secret-sync-token", "mac-b", key).unwrap();

        // Device A pushes its pinned tab.
        let mut state_a = SyncState::new();
        state_a.upsert_tab(SyncedTab {
            id: "x".into(),
            url: "https://example.org/notes".into(),
            title: "notes / example".into(),
            pinned: true,
            workspace: "work".into(),
            order: 0,
            deleted: false,
            stamp: Stamp::new(100, "mac-a"),
        });
        let (rev1, _) = mac_a.sync(state_a).unwrap();
        assert_eq!(rev1, 1);

        // Verify the file on disk holds NO plaintext URL!
        let on_disk = fs::read_to_string(dir.join("vault.json")).unwrap();
        assert!(!on_disk.contains("notes"));
        assert!(!on_disk.contains("example.org"));

        // Device B has its own local tab, syncs, merges both, pushes revision 2.
        let mut state_b = SyncState::new();
        state_b.upsert_tab(SyncedTab {
            id: "yt".into(),
            url: "https://www.youtube.com".into(),
            title: "YouTube".into(),
            pinned: false,
            workspace: "default".into(),
            order: 1,
            deleted: false,
            stamp: Stamp::new(200, "mac-b"),
        });
        let (rev2, merged_b) = mac_b.sync(state_b).unwrap();
        assert_eq!(rev2, 2);
        assert_eq!(merged_b.live_tabs().len(), 2);

        // Wrong passphrase cannot decrypt.
        let wrong_key = derive_key(b"wrong-passphrase", b"ass-salt-2026", 1000);
        let mut bad = SyncClient::new(
            addr.to_string(),
            "super-secret-sync-token",
            "evil",
            wrong_key,
        )
        .unwrap();
        assert!(matches!(bad.pull(), Err(SyncError::Crypto(_))));

        // Device A pulls revision 2 and sees both tabs.
        let (rev_final, pulled_a) = mac_a.pull().unwrap().unwrap();
        assert_eq!(rev_final, 2);
        assert_eq!(pulled_a.live_tabs().len(), 2);

        handle.join().unwrap();
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn retry_on_409_uses_unique_csprng_nonces() {
        let key = derive_key(b"nonce-test-pass", b"nonce-test-salt", 100);
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();

        let env1 = make_valid_envelope(&key, 1, "mac-other", &SyncState::new());
        let mut st2 = SyncState::new();
        st2.upsert_tab(SyncedTab {
            id: "remote-2".into(),
            url: "https://example.org".into(),
            title: "R2".into(),
            pinned: false,
            workspace: "default".into(),
            order: 0,
            deleted: false,
            stamp: Stamp::new(50, "mac-other"),
        });
        let env2 = make_valid_envelope(&key, 2, "mac-other", &st2);

        let srv = thread::spawn(move || {
            // GET #1 -> rev 1
            let (mut s1, _) = listener.accept().unwrap();
            let _ = read_mock_request(&mut s1);
            write_mock_response(s1, "200 OK", &serde_json::to_string(&env1).unwrap());

            // PUT #1 (expected 1 -> target 2) -> capture nonce1, reply 409
            let (mut s2, _) = listener.accept().unwrap();
            let (_, body1) = read_mock_request(&mut s2);
            let put1: PutRequest = serde_json::from_str(&body1).unwrap();
            write_mock_response(
                s2,
                "409 Conflict",
                r#"{"error":"conflict","current_revision":2}"#,
            );

            // GET #2 -> rev 2
            let (mut s3, _) = listener.accept().unwrap();
            let _ = read_mock_request(&mut s3);
            write_mock_response(s3, "200 OK", &serde_json::to_string(&env2).unwrap());

            // PUT #2 (expected 2 -> target 3) -> capture nonce2, reply 200 with rev 3
            let (mut s4, _) = listener.accept().unwrap();
            let (_, body2) = read_mock_request(&mut s4);
            let put2: PutRequest = serde_json::from_str(&body2).unwrap();
            write_mock_response(
                s4,
                "200 OK",
                &serde_json::to_string(&put2.envelope).unwrap(),
            );

            (put1.envelope.nonce_b64, put2.envelope.nonce_b64)
        });

        let mut client = SyncClient::new(addr.to_string(), "tok-123", "mac-a", key).unwrap();
        let (final_rev, merged) = client.sync(SyncState::new()).unwrap();
        assert_eq!(final_rev, 3);
        assert_eq!(merged.live_tabs().len(), 1);
        let (n1, n2) = srv.join().unwrap();
        assert_ne!(n1, n2, "409 retry must emit distinct CSPRNG nonces");
    }

    #[test]
    fn aad_tampering_and_revision_rollback_are_rejected() {
        let key = derive_key(b"aad-test-pass", b"aad-test-salt", 100);
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();

        let env1 = make_valid_envelope(&key, 1, "mac-a", &SyncState::new());
        let env2 = make_valid_envelope(&key, 2, "mac-a", &SyncState::new());

        let mut tampered_rev = env2.clone();
        tampered_rev.revision = 999;

        let mut tampered_dev = env2.clone();
        tampered_dev.device_id = "spoofed-device".into();

        let mut tampered_cipher = env2.clone();
        tampered_cipher.cipher = "none".into();

        let mut tampered_format = env2.clone();
        tampered_format.format = 99;

        let responses = vec![
            ("200 OK", serde_json::to_string(&env2).unwrap()),
            ("200 OK", serde_json::to_string(&tampered_rev).unwrap()),
            ("200 OK", serde_json::to_string(&tampered_dev).unwrap()),
            ("200 OK", serde_json::to_string(&tampered_cipher).unwrap()),
            ("200 OK", serde_json::to_string(&tampered_format).unwrap()),
            ("200 OK", serde_json::to_string(&env1).unwrap()), // rollback 2 -> 1
            ("404 Not Found", r#"{"error":"empty"}"#.into()),  // rollback 2 -> 0
        ];

        let srv = thread::spawn(move || {
            for (status, body) in responses {
                let (mut s, _) = listener.accept().unwrap();
                let _ = read_mock_request(&mut s);
                write_mock_response(s, status, &body);
            }
        });

        let mut client = SyncClient::new(addr.to_string(), "tok-123", "mac-b", key).unwrap();
        // 1. Valid rev 2 accepted, last_seen_revision becomes 2.
        let (rev, _) = client.pull().unwrap().unwrap();
        assert_eq!(rev, 2);
        assert_eq!(client.last_seen_revision(), 2);

        // 2-5. Tampered AAD metadata or format/cipher all fail authentication.
        assert!(matches!(client.pull(), Err(SyncError::Crypto(_))));
        assert!(matches!(client.pull(), Err(SyncError::Crypto(_))));
        assert!(matches!(client.pull(), Err(SyncError::Crypto(_))));
        assert!(matches!(client.pull(), Err(SyncError::Crypto(_))));

        // 6-7. Replayed rev 1 and 404 empty rollback are rejected.
        assert!(matches!(
            client.pull(),
            Err(SyncError::Rollback { seen: 2, got: 1 })
        ));
        assert!(matches!(
            client.pull(),
            Err(SyncError::Rollback { seen: 2, got: 0 })
        ));

        srv.join().unwrap();
    }

    #[test]
    fn rejects_non_loopback_plaintext_and_crlf_in_addr_or_token() {
        let key = [1u8; 32];
        assert!(matches!(
            SyncClient::new("sync.example.com:8787", "tok", "dev", key),
            Err(SyncError::InvalidConfig(_))
        ));
        assert!(matches!(
            SyncClient::new("10.0.0.5:8787", "tok", "dev", key),
            Err(SyncError::InvalidConfig(_))
        ));
        assert!(matches!(
            SyncClient::new("127.0.0.1:8787", "tok\r\nX-Inject: 1", "dev", key),
            Err(SyncError::InvalidConfig(_))
        ));
        assert!(matches!(
            SyncClient::new("127.0.0.1:8787\r\n", "tok", "dev", key),
            Err(SyncError::InvalidConfig(_))
        ));
        assert!(SyncClient::new("127.0.0.1:8787", "tok", "dev", key).is_ok());
        assert!(SyncClient::new("[::1]:8787", "tok", "dev", key).is_ok());
        assert!(SyncClient::new("localhost:8787", "tok", "dev", key).is_ok());
        assert!(
            SyncClient::new_with_options("sync.example.com:8787", "tok", "dev", key, true).is_ok()
        );
    }

    #[test]
    fn bounded_response_rejects_oversized_and_preserves_crlfcrlf_in_body() {
        let key = derive_key(b"framing-pass", b"framing-salt", 100);
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();

        let env = make_valid_envelope(&key, 1, "mac-a", &SyncState::new());
        let env_json = serde_json::to_string(&env).unwrap();
        // Inject valid JSON whitespace containing "\r\n\r\n" right after '{'.
        let crlf_body = format!("{{\r\n\r\n{}", &env_json[1..]);

        let srv = thread::spawn(move || {
            // 1. Valid JSON containing \r\n\r\n in the body must NOT be truncated.
            let (mut s1, _) = listener.accept().unwrap();
            let _ = read_mock_request(&mut s1);
            write_mock_response(s1, "200 OK", &crlf_body);

            // 2. Oversized >5 MiB response must be rejected cleanly.
            let (mut s2, _) = listener.accept().unwrap();
            let _ = read_mock_request(&mut s2);
            let big = " ".repeat(MAX_VAULT_BYTES + 128 * 1024);
            let header = format!(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                big.len()
            );
            let _ = s2.write_all(header.as_bytes());
            let _ = s2.write_all(big.as_bytes());
            drop(s2);
        });

        let mut client = SyncClient::new(addr.to_string(), "tok-123", "mac-b", key).unwrap();
        let (rev, _) = client.pull().unwrap().unwrap();
        assert_eq!(rev, 1);

        assert!(matches!(client.pull(), Err(SyncError::Codec(_))));

        srv.join().unwrap();
    }
}
