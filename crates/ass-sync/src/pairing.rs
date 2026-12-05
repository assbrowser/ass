//! 256-bit symmetric local device pairing (`ass-pair://v1?...`) with 6-digit SAS verification.
//!
//! Local pairing transfers the random 256-bit Vault v2 key, sync server URL, and
//! bearer token directly between devices (e.g. via QR code or clipboard on a trusted
//! local link) with zero classical asymmetric cryptography and zero external crates.

use crate::crypto::{b64_decode, b64_encode, sha256, zeroize_bytes};

pub const PAIRING_SCHEME: &str = "ass-pair://v1?";
const SAS_DOMAIN: &[u8] = b"ass-pair-v1-sas\0";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LocalPairingBundle {
    pub server_url: String,
    pub vault_key: [u8; 32],
    pub bearer_token: String,
    pub sas_code: String,
}

impl Drop for LocalPairingBundle {
    fn drop(&mut self) {
        zeroize_bytes(&mut self.vault_key);
        let mut tb = std::mem::take(&mut self.bearer_token).into_bytes();
        zeroize_bytes(&mut tb);
    }
}

/// Computes a deterministic 6-digit Short Authentication String (SAS) binding
/// the 256-bit vault key and sync server URL so users can visually confirm pairing.
pub fn compute_sas_code(vault_key: &[u8; 32], server_url: &str) -> String {
    let mut input = Vec::with_capacity(SAS_DOMAIN.len() + 32 + 1 + server_url.len());
    input.extend_from_slice(SAS_DOMAIN);
    input.extend_from_slice(vault_key);
    input.push(0);
    input.extend_from_slice(server_url.as_bytes());
    let digest = sha256(&input);
    zeroize_bytes(&mut input);
    let num = u32::from_be_bytes([digest[0], digest[1], digest[2], digest[3]]) % 1_000_000;
    format!("{num:06}")
}

fn b64url_encode(input: &[u8]) -> String {
    b64_encode(input)
        .replace('+', "-")
        .replace('/', "_")
        .trim_end_matches('=')
        .to_owned()
}

fn b64url_decode(input: &str) -> Result<Vec<u8>, &'static str> {
    if input.is_empty()
        || !input
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
    {
        return Err("invalid base64url encoding");
    }
    let mut std_b64 = input.replace('-', "+").replace('_', "/");
    match std_b64.len() % 4 {
        0 => {}
        2 => std_b64.push_str("=="),
        3 => std_b64.push('='),
        _ => return Err("invalid base64url length"),
    }
    b64_decode(&std_b64)
}

fn validate_pairing_server_url(url: &str) -> Result<(), &'static str> {
    let u = url.trim();
    if u.is_empty() || u.len() > 512 || u.chars().any(|c| c.is_control() || c.is_whitespace()) {
        return Err("invalid server_url");
    }
    let (is_http, rest) = if let Some(r) = u.strip_prefix("https://") {
        (false, r)
    } else if let Some(r) = u.strip_prefix("http://") {
        (true, r)
    } else {
        return Err("pairing server_url must use https:// or loopback http://");
    };
    let auth_end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..auth_end];
    if authority.is_empty() || authority.contains('@') {
        return Err("invalid server_url authority");
    }
    if !is_http {
        return Ok(());
    }
    let host = if let Some(after_open) = authority.strip_prefix('[') {
        let Some((addr, tail)) = after_open.split_once(']') else {
            return Err("pairing server_url must use https:// or loopback http://");
        };
        if let Some(port) = tail.strip_prefix(':') {
            if port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
                return Err("invalid server_url port");
            }
        } else if !tail.is_empty() {
            return Err("invalid server_url authority");
        }
        addr
    } else if let Some((h, port)) = authority.split_once(':') {
        if port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
            return Err("invalid server_url port");
        }
        h
    } else {
        authority
    };
    if matches!(
        host.to_ascii_lowercase().as_str(),
        "127.0.0.1" | "localhost"
    ) || (authority.starts_with('[') && host == "::1")
    {
        return Ok(());
    }
    Err("pairing server_url must use https:// or loopback http://")
}

/// Encodes a 256-bit symmetric local pairing URI (`ass-pair://v1?s=...&k=...&t=...&c=...`)
/// suitable for QR rendering or copy-paste transfer between user devices.
pub fn encode_local_pairing_uri(
    server_url: &str,
    vault_key: &[u8; 32],
    bearer_token: &str,
) -> Result<(String, String), &'static str> {
    let url = server_url.trim();
    validate_pairing_server_url(url)?;
    let tok = bearer_token.trim();
    if tok.is_empty() || tok.len() > 512 || tok.chars().any(|c| c.is_control() || c.is_whitespace())
    {
        return Err("invalid bearer_token");
    }
    let sas = compute_sas_code(vault_key, url);
    let uri = format!(
        "{PAIRING_SCHEME}s={}&k={}&t={}&c={sas}",
        b64url_encode(url.as_bytes()),
        b64url_encode(vault_key),
        b64url_encode(tok.as_bytes()),
    );
    Ok((uri, sas))
}

/// Parses and validates a local pairing URI, verifying the 256-bit vault key length,
/// URL safety, and constant-time SAS verification code.
pub fn decode_local_pairing_uri(uri: &str) -> Result<LocalPairingBundle, &'static str> {
    let trimmed = uri.trim();
    let query = trimmed
        .strip_prefix(PAIRING_SCHEME)
        .ok_or("pairing URI must start with ass-pair://v1?")?;
    if query.len() > 4096 {
        return Err("pairing URI too large");
    }

    let mut s_val = None;
    let mut k_val = None;
    let mut t_val = None;
    let mut c_val = None;
    for part in query.split('&') {
        let (k, v) = part.split_once('=').ok_or("malformed pairing parameter")?;
        match k {
            "s" => s_val = Some(v),
            "k" => k_val = Some(v),
            "t" => t_val = Some(v),
            "c" => c_val = Some(v),
            _ => return Err("unknown pairing parameter"),
        }
    }

    let server_bytes = b64url_decode(s_val.ok_or("missing server_url")?)?;
    let server_url = String::from_utf8(server_bytes).map_err(|_| "invalid UTF-8 server_url")?;
    validate_pairing_server_url(&server_url)?;

    let mut key_bytes = b64url_decode(k_val.ok_or("missing vault_key")?)?;
    if key_bytes.len() != 32 {
        zeroize_bytes(&mut key_bytes);
        return Err("vault_key must be 32 bytes");
    }
    let mut vault_key = [0u8; 32];
    vault_key.copy_from_slice(&key_bytes);
    zeroize_bytes(&mut key_bytes);

    let mut tok_bytes = b64url_decode(t_val.ok_or("missing bearer_token")?)?;
    let bearer_token = String::from_utf8(tok_bytes.clone()).map_err(|_| "invalid bearer_token")?;
    zeroize_bytes(&mut tok_bytes);
    if bearer_token.is_empty()
        || bearer_token.len() > 512
        || bearer_token
            .chars()
            .any(|c| c.is_control() || c.is_whitespace())
    {
        zeroize_bytes(&mut vault_key);
        return Err("invalid bearer_token");
    }

    let got_sas = c_val.ok_or("missing sas code")?;
    let expected_sas = compute_sas_code(&vault_key, &server_url);
    if got_sas.len() != expected_sas.len() {
        zeroize_bytes(&mut vault_key);
        return Err("SAS code mismatch");
    }
    let mut diff = 0u8;
    for (&a, &b) in got_sas
        .as_bytes()
        .iter()
        .zip(expected_sas.as_bytes().iter())
    {
        diff |= std::hint::black_box(a ^ b);
    }
    if std::hint::black_box(diff) != 0 {
        zeroize_bytes(&mut vault_key);
        return Err("SAS code mismatch");
    }

    Ok(LocalPairingBundle {
        server_url,
        vault_key,
        bearer_token,
        sas_code: expected_sas,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn local_pairing_round_trip_and_tamper_rejection() {
        let key = [0x42u8; 32];
        let (uri, sas) =
            encode_local_pairing_uri("https://sync.example.com", &key, "tok_secret_123").unwrap();
        assert!(uri.starts_with(PAIRING_SCHEME));
        assert_eq!(sas.len(), 6);

        let parsed = decode_local_pairing_uri(&uri).unwrap();
        assert_eq!(parsed.server_url, "https://sync.example.com");
        assert_eq!(parsed.vault_key, key);
        assert_eq!(parsed.bearer_token, "tok_secret_123");
        assert_eq!(parsed.sas_code, sas);

        // Tampered SAS rejected
        let bad_sas = format!("{}000000", &uri[..uri.len() - 6]);
        if bad_sas != uri {
            assert!(decode_local_pairing_uri(&bad_sas).is_err());
        }
        // Non-loopback plaintext HTTP and authority bypasses rejected
        assert!(encode_local_pairing_uri("http://evil.example", &key, "tok").is_err());
        assert!(encode_local_pairing_uri("http://localhost.evil.com/sync", &key, "tok").is_err());
        assert!(encode_local_pairing_uri("http://127.0.0.1@evil.com/sync", &key, "tok").is_err());
        assert!(encode_local_pairing_uri("http://[::1]:badport", &key, "tok").is_err());
        assert!(
            encode_local_pairing_uri("https://user:pass@sync.example.com", &key, "tok").is_err()
        );
        // Loopback HTTP allowed
        assert!(encode_local_pairing_uri("http://127.0.0.1:8787", &key, "tok").is_ok());
        assert!(encode_local_pairing_uri("http://localhost:8787/v1", &key, "tok").is_ok());
        assert!(encode_local_pairing_uri("http://[::1]:8787", &key, "tok").is_ok());
    }
}
