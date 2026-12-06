//! Authenticated localhost-only MCP Streamable HTTP (`POST /mcp`) &
//! Space-Scoped CDP Proxy (`/json/version`, `/json/list`, `ws://.../cdp/<id>`).
//!
//! Security invariants:
//! - Binds strictly to `127.0.0.1:<port>` (never `0.0.0.0`).
//! - Authenticates every request with a 256-bit OS CSPRNG bearer token compared
//!   in constant time (`Authorization: Bearer <token>`).
//! - Rejects any request carrying an `Origin` header (`403 Forbidden`) and
//!   rejects any non-loopback `Host` header (`403 Forbidden`) to prevent
//!   cross-origin browser and DNS-rebinding attacks.
//! - Exposes ONLY approved Agent Space tabs via Ass's `0600` `agent.sock`
//!   (never exposes Personal/Work tabs or raw privileged CDP access).

use std::collections::HashMap;
use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream};
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use crate::{CLI_VERSION, connect_verified_socket, extract_json_string_after, json_quote};

const MAX_HTTP_HEADER_BYTES: usize = 16 * 1024;
const MAX_HTTP_BODY_BYTES: usize = 1024 * 1024;
const MAX_CONCURRENT_CONNS: usize = 16;
const WS_GUID: &str = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

/// Generates a 256-bit OS CSPRNG bearer token encoded as 64 lowercase hex chars.
pub fn generate_bearer_token() -> Result<String, String> {
    let mut raw = [0_u8; 32];
    // SAFETY: `getentropy` writes exactly 32 cryptographically random bytes on macOS/POSIX.
    let rc = unsafe { libc::getentropy(raw.as_mut_ptr().cast::<libc::c_void>(), raw.len()) };
    if rc != 0 {
        return Err("getentropy failed".to_owned());
    }
    let mut hex = String::with_capacity(64);
    for b in raw {
        hex.push_str(&format!("{b:02x}"));
    }
    Ok(hex)
}

/// Constant-time byte slice equality for bearer token verification.
pub fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let mut diff: u8 = 0;
    for (&x, &y) in a.iter().zip(b.iter()) {
        diff |= std::hint::black_box(x ^ y);
    }
    std::hint::black_box(diff) == 0
}

/// Pure-Rust SHA-1 (RFC 3174) used solely for RFC 6455 WebSocket `Sec-WebSocket-Accept`.
fn sha1(data: &[u8]) -> [u8; 20] {
    let mut h0: u32 = 0x6745_2301;
    let mut h1: u32 = 0xEFCD_AB89;
    let mut h2: u32 = 0x98BA_DCFE;
    let mut h3: u32 = 0x1032_5476;
    let mut h4: u32 = 0xC3D2_E1F0;

    let bit_len = (data.len() as u64).wrapping_mul(8);
    let mut msg = data.to_vec();
    msg.push(0x80);
    while (msg.len() % 64) != 56 {
        msg.push(0);
    }
    msg.extend_from_slice(&bit_len.to_be_bytes());

    for chunk in msg.chunks_exact(64) {
        let mut w = [0_u32; 80];
        for i in 0..16 {
            w[i] = u32::from_be_bytes([
                chunk[i * 4],
                chunk[i * 4 + 1],
                chunk[i * 4 + 2],
                chunk[i * 4 + 3],
            ]);
        }
        for i in 16..80 {
            w[i] = (w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]).rotate_left(1);
        }
        let (mut a, mut b, mut c, mut d, mut e) = (h0, h1, h2, h3, h4);
        for (i, &wi) in w.iter().enumerate() {
            let (f, k) = match i {
                0..=19 => ((b & c) | ((!b) & d), 0x5A82_7999_u32),
                20..=39 => (b ^ c ^ d, 0x6ED9_EBA1_u32),
                40..=59 => ((b & c) | (b & d) | (c & d), 0x8F1B_BCDC_u32),
                _ => (b ^ c ^ d, 0xCA62_C1D6_u32),
            };
            let temp = a
                .rotate_left(5)
                .wrapping_add(f)
                .wrapping_add(e)
                .wrapping_add(k)
                .wrapping_add(wi);
            e = d;
            d = c;
            c = b.rotate_left(30);
            b = a;
            a = temp;
        }
        h0 = h0.wrapping_add(a);
        h1 = h1.wrapping_add(b);
        h2 = h2.wrapping_add(c);
        h3 = h3.wrapping_add(d);
        h4 = h4.wrapping_add(e);
    }
    let mut out = [0_u8; 20];
    for (i, h) in [h0, h1, h2, h3, h4].iter().enumerate() {
        out[i * 4..i * 4 + 4].copy_from_slice(&h.to_be_bytes());
    }
    out
}

fn base64_encode(input: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(input.len().div_ceil(3) * 4);
    for chunk in input.chunks(3) {
        let b0 = u32::from(chunk[0]);
        let b1 = if chunk.len() > 1 {
            u32::from(chunk[1])
        } else {
            0
        };
        let b2 = if chunk.len() > 2 {
            u32::from(chunk[2])
        } else {
            0
        };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[((n >> 18) & 0x3F) as usize] as char);
        out.push(TABLE[((n >> 12) & 0x3F) as usize] as char);
        if chunk.len() > 1 {
            out.push(TABLE[((n >> 6) & 0x3F) as usize] as char);
        } else {
            out.push('=');
        }
        if chunk.len() > 2 {
            out.push(TABLE[(n & 0x3F) as usize] as char);
        } else {
            out.push('=');
        }
    }
    out
}

/// Computes RFC 6455 `Sec-WebSocket-Accept` for a client `Sec-WebSocket-Key`.
pub fn ws_accept_key(client_key: &str) -> String {
    let mut combined = String::with_capacity(client_key.len() + WS_GUID.len());
    combined.push_str(client_key.trim());
    combined.push_str(WS_GUID);
    base64_encode(&sha1(combined.as_bytes()))
}

struct JsonScanner<'a> {
    src: &'a str,
    bytes: &'a [u8],
    pos: usize,
    depth: usize,
}

const MAX_JSON_DEPTH: usize = 64;

impl<'a> JsonScanner<'a> {
    fn new(src: &'a str) -> Self {
        Self {
            src,
            bytes: src.as_bytes(),
            pos: 0,
            depth: 0,
        }
    }

    fn skip_ws(&mut self) {
        while self.pos < self.bytes.len()
            && matches!(self.bytes[self.pos], b' ' | b'\t' | b'\r' | b'\n')
        {
            self.pos += 1;
        }
    }

    fn peek(&self) -> Option<u8> {
        self.bytes.get(self.pos).copied()
    }

    fn parse_string(&mut self) -> Result<String, String> {
        if self.peek() != Some(b'"') {
            return Err("expected JSON string".to_owned());
        }
        self.pos += 1;
        let mut out = String::new();
        while self.pos < self.bytes.len() {
            let b = self.bytes[self.pos];
            if b == b'"' {
                self.pos += 1;
                return Ok(out);
            }
            if b < 0x20 {
                return Err("unescaped control character in JSON string".to_owned());
            }
            if b == b'\\' {
                self.pos += 1;
                let esc = self
                    .peek()
                    .ok_or_else(|| "unterminated JSON escape".to_owned())?;
                self.pos += 1;
                match esc {
                    b'"' => out.push('"'),
                    b'\\' => out.push('\\'),
                    b'/' => out.push('/'),
                    b'b' => out.push('\u{0008}'),
                    b'f' => out.push('\u{000C}'),
                    b'n' => out.push('\n'),
                    b'r' => out.push('\r'),
                    b't' => out.push('\t'),
                    b'u' => {
                        let code = self.parse_hex4()?;
                        if (0xD800..=0xDBFF).contains(&code) {
                            if self.bytes.get(self.pos..self.pos + 2) != Some(b"\\u") {
                                return Err("invalid high surrogate in JSON string".to_owned());
                            }
                            self.pos += 2;
                            let low = self.parse_hex4()?;
                            if !(0xDC00..=0xDFFF).contains(&low) {
                                return Err("invalid low surrogate in JSON string".to_owned());
                            }
                            let combined = 0x10000
                                + (((u32::from(code) - 0xD800) << 10) | (u32::from(low) - 0xDC00));
                            out.push(
                                char::from_u32(combined)
                                    .ok_or_else(|| "invalid unicode scalar".to_owned())?,
                            );
                        } else if (0xDC00..=0xDFFF).contains(&code) {
                            return Err("unpaired low surrogate in JSON string".to_owned());
                        } else {
                            out.push(
                                char::from_u32(u32::from(code))
                                    .ok_or_else(|| "invalid unicode scalar".to_owned())?,
                            );
                        }
                    }
                    _ => return Err("invalid JSON escape sequence".to_owned()),
                }
                continue;
            }
            let ch = self.src[self.pos..]
                .chars()
                .next()
                .ok_or_else(|| "invalid utf-8 in JSON string".to_owned())?;
            out.push(ch);
            self.pos += ch.len_utf8();
        }
        Err("unterminated JSON string".to_owned())
    }

    fn parse_hex4(&mut self) -> Result<u16, String> {
        if self.pos + 4 > self.bytes.len() {
            return Err("truncated \\u escape".to_owned());
        }
        if !self.bytes[self.pos..self.pos + 4]
            .iter()
            .all(u8::is_ascii_hexdigit)
        {
            return Err("invalid hex in \\u escape".to_owned());
        }
        let hex = &self.src[self.pos..self.pos + 4];
        let val =
            u16::from_str_radix(hex, 16).map_err(|_| "invalid hex in \\u escape".to_owned())?;
        self.pos += 4;
        Ok(val)
    }

    fn skip_number(&mut self) -> Result<(), String> {
        if self.peek() == Some(b'-') {
            self.pos += 1;
        }
        match self.peek() {
            Some(b'0') => self.pos += 1,
            Some(b'1'..=b'9') => {
                self.pos += 1;
                while matches!(self.peek(), Some(b'0'..=b'9')) {
                    self.pos += 1;
                }
            }
            _ => return Err("invalid JSON number".to_owned()),
        }
        if self.peek() == Some(b'.') {
            self.pos += 1;
            if !matches!(self.peek(), Some(b'0'..=b'9')) {
                return Err("invalid JSON fraction".to_owned());
            }
            while matches!(self.peek(), Some(b'0'..=b'9')) {
                self.pos += 1;
            }
        }
        if matches!(self.peek(), Some(b'e' | b'E')) {
            self.pos += 1;
            if matches!(self.peek(), Some(b'+' | b'-')) {
                self.pos += 1;
            }
            if !matches!(self.peek(), Some(b'0'..=b'9')) {
                return Err("invalid JSON exponent".to_owned());
            }
            while matches!(self.peek(), Some(b'0'..=b'9')) {
                self.pos += 1;
            }
        }
        Ok(())
    }

    fn skip_value(&mut self) -> Result<(), String> {
        self.skip_ws();
        match self.peek() {
            Some(b'"') => {
                let _ = self.parse_string()?;
                Ok(())
            }
            Some(b'{') => self.skip_object(),
            Some(b'[') => self.skip_array(),
            Some(b't') if self.bytes[self.pos..].starts_with(b"true") => {
                self.pos += 4;
                Ok(())
            }
            Some(b'f') if self.bytes[self.pos..].starts_with(b"false") => {
                self.pos += 5;
                Ok(())
            }
            Some(b'n') if self.bytes[self.pos..].starts_with(b"null") => {
                self.pos += 4;
                Ok(())
            }
            Some(b'-' | b'0'..=b'9') => self.skip_number(),
            _ => Err("invalid JSON value".to_owned()),
        }
    }

    fn skip_array(&mut self) -> Result<(), String> {
        self.depth += 1;
        if self.depth > MAX_JSON_DEPTH {
            return Err("JSON nesting too deep".to_owned());
        }
        self.pos += 1; // '['
        self.skip_ws();
        if self.peek() == Some(b']') {
            self.pos += 1;
            self.depth -= 1;
            return Ok(());
        }
        loop {
            self.skip_value()?;
            self.skip_ws();
            match self.peek() {
                Some(b',') => self.pos += 1,
                Some(b']') => {
                    self.pos += 1;
                    self.depth -= 1;
                    return Ok(());
                }
                _ => return Err("expected ',' or ']' in JSON array".to_owned()),
            }
        }
    }

    fn skip_object(&mut self) -> Result<(), String> {
        self.depth += 1;
        if self.depth > MAX_JSON_DEPTH {
            return Err("JSON nesting too deep".to_owned());
        }
        self.pos += 1; // '{'
        self.skip_ws();
        if self.peek() == Some(b'}') {
            self.pos += 1;
            self.depth -= 1;
            return Ok(());
        }
        loop {
            self.skip_ws();
            let _ = self.parse_string()?;
            self.skip_ws();
            if self.peek() != Some(b':') {
                return Err("expected ':' in JSON object".to_owned());
            }
            self.pos += 1;
            self.skip_value()?;
            self.skip_ws();
            match self.peek() {
                Some(b',') => self.pos += 1,
                Some(b'}') => {
                    self.pos += 1;
                    self.depth -= 1;
                    return Ok(());
                }
                _ => return Err("expected ',' or '}' in JSON object".to_owned()),
            }
        }
    }
}

/// Strictly validates a single RFC 8259 JSON object with no trailing tokens and
/// returns the exact byte ranges `(start, end)` of its depth-0 fields (rejecting duplicate keys).
pub(crate) fn parse_top_level_json_object(
    raw: &str,
) -> Result<HashMap<String, (usize, usize)>, String> {
    let mut sc = JsonScanner::new(raw);
    sc.skip_ws();
    if sc.peek() != Some(b'{') {
        return Err("expected JSON object".to_owned());
    }
    sc.depth = 1;
    sc.pos += 1;
    sc.skip_ws();
    let mut fields = HashMap::new();
    if sc.peek() == Some(b'}') {
        sc.pos += 1;
    } else {
        loop {
            sc.skip_ws();
            let key = sc.parse_string()?;
            sc.skip_ws();
            if sc.peek() != Some(b':') {
                return Err("expected ':' after object key".to_owned());
            }
            sc.pos += 1;
            sc.skip_ws();
            let val_start = sc.pos;
            sc.skip_value()?;
            let val_end = sc.pos;
            if fields.insert(key, (val_start, val_end)).is_some() {
                return Err("duplicate top-level JSON key".to_owned());
            }
            sc.skip_ws();
            match sc.peek() {
                Some(b',') => sc.pos += 1,
                Some(b'}') => {
                    sc.pos += 1;
                    break;
                }
                _ => return Err("expected ',' or '}' in JSON object".to_owned()),
            }
        }
    }
    sc.skip_ws();
    if sc.pos != sc.bytes.len() {
        return Err("unexpected trailing tokens after JSON object".to_owned());
    }
    Ok(fields)
}

/// Validates that `raw` is a single strict JSON object with no newlines or trailing tokens.
pub(crate) fn validate_strict_json_object(raw: &str) -> Result<(), String> {
    if raw.contains('\n') || raw.contains('\r') {
        return Err("JSON object must not contain CR/LF".to_owned());
    }
    parse_top_level_json_object(raw).map(|_| ())
}

fn decode_json_string_value(val_slice: &str) -> Option<String> {
    let mut sc = JsonScanner::new(val_slice);
    sc.skip_ws();
    let decoded = sc.parse_string().ok()?;
    sc.skip_ws();
    (sc.pos == sc.bytes.len()).then_some(decoded)
}

fn canonical_rpc_id(val_slice: &str) -> Result<String, String> {
    let trimmed = val_slice.trim();
    if trimmed.starts_with('"') {
        let decoded = decode_json_string_value(trimmed)
            .ok_or_else(|| "invalid JSON-RPC string id".to_owned())?;
        return Ok(json_quote(&decoded));
    }
    if trimmed == "null" {
        return Ok("null".to_owned());
    }
    // Validate JSON number (no leading '+', valid RFC 8259 number).
    let mut sc = JsonScanner::new(trimmed);
    sc.skip_number()?;
    if sc.pos == sc.bytes.len() {
        Ok(trimmed.to_owned())
    } else {
        Err("invalid JSON-RPC id type".to_owned())
    }
}

struct PersistentSocket {
    sock_path: PathBuf,
    writer: Option<UnixStream>,
    reader: Option<BufReader<UnixStream>>,
    initialized: bool,
    next_id: u64,
}

impl PersistentSocket {
    fn new(sock_path: PathBuf) -> Self {
        Self {
            sock_path,
            writer: None,
            reader: None,
            initialized: false,
            next_id: 10,
        }
    }

    fn reset(&mut self) {
        self.writer = None;
        self.reader = None;
        self.initialized = false;
    }

    fn ensure_connected(&mut self) -> Result<(), String> {
        if self.writer.is_some() && self.reader.is_some() && self.initialized {
            return Ok(());
        }
        let mut s = connect_verified_socket(&self.sock_path)?;
        let _ = s.set_read_timeout(Some(Duration::from_secs(30)));
        let _ = s.set_write_timeout(Some(Duration::from_secs(10)));
        let mut reader = BufReader::new(s.try_clone().map_err(|e| e.to_string())?);
        let init = format!(
            "{{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{{}},\"clientInfo\":{{\"name\":\"ass-http-bridge\",\"version\":\"{CLI_VERSION}\"}}}}}}\n"
        );
        s.write_all(init.as_bytes())
            .map_err(|e| format!("write initialize failed: {e}"))?;
        s.flush().map_err(|e| format!("flush failed: {e}"))?;
        let mut line = String::new();
        let n = reader
            .read_line(&mut line)
            .map_err(|e| format!("read initialize failed: {e}"))?;
        if n == 0 {
            return Err("agent socket closed during initialize".to_owned());
        }
        s.write_all(b"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n")
            .map_err(|e| format!("write notifications/initialized failed: {e}"))?;
        s.flush().map_err(|e| format!("flush failed: {e}"))?;
        self.writer = Some(s);
        self.reader = Some(reader);
        self.initialized = true;
        Ok(())
    }

    /// Sends one raw JSON-RPC line and reads back the matching JSON-RPC response line
    /// (returns `Ok(None)` for JSON-RPC notifications without a top-level `"id"`).
    fn send_raw_rpc(&mut self, json_line: &str) -> Result<Option<String>, String> {
        let trimmed = json_line.trim();
        if trimmed.contains('\n') || trimmed.contains('\r') {
            return Err("single-line JSON-RPC payload required".to_owned());
        }
        let fields = parse_top_level_json_object(trimmed)?;
        let req_id = match fields.get("id") {
            Some(&(s, e)) => Some(canonical_rpc_id(&trimmed[s..e])?),
            None => None,
        };
        let top_method = fields
            .get("method")
            .and_then(|&(s, e)| decode_json_string_value(&trimmed[s..e]));
        if top_method.as_deref() == Some("initialize") {
            let id = req_id.unwrap_or_else(|| "1".to_owned());
            return Ok(Some(format!(
                "{{\"jsonrpc\":\"2.0\",\"id\":{id},\"result\":{{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{{\"tools\":{{}}}},\"serverInfo\":{{\"name\":\"ass\",\"version\":\"{CLI_VERSION}\"}}}}}}"
            )));
        }
        let Some(expected_id) = req_id else {
            return Ok(None);
        };
        self.ensure_connected()?;
        let write_res = {
            let s = self
                .writer
                .as_mut()
                .ok_or_else(|| "socket not connected".to_owned())?;
            s.write_all(trimmed.as_bytes())
                .and_then(|_| s.write_all(b"\n"))
                .and_then(|_| s.flush())
        };
        if let Err(e) = write_res {
            self.reset();
            return Err(format!("socket write failed: {e}"));
        }
        let reader = self
            .reader
            .as_mut()
            .ok_or_else(|| "socket reader missing".to_owned())?;
        for _ in 0..64 {
            let mut line = String::new();
            match reader.read_line(&mut line) {
                Ok(0) => {
                    self.reset();
                    return Err("agent socket closed".to_owned());
                }
                Ok(_) => {
                    let reply = line.trim_end();
                    if let Ok(reply_fields) = parse_top_level_json_object(reply)
                        && let Some(&(rs, re)) = reply_fields.get("id")
                        && canonical_rpc_id(&reply[rs..re]).ok().as_deref()
                            == Some(expected_id.as_str())
                    {
                        return Ok(Some(reply.to_owned()));
                    }
                }
                Err(e) => {
                    self.reset();
                    return Err(format!("socket read failed: {e}"));
                }
            }
        }
        self.reset();
        Err("did not receive matching reply id".to_owned())
    }

    fn call_tool(&mut self, tool: &str, args_json: &str) -> Result<String, String> {
        let id = self.next_id;
        self.next_id += 1;
        let req = format!(
            "{{\"jsonrpc\":\"2.0\",\"id\":{id},\"method\":\"tools/call\",\"params\":{{\"name\":{},\"arguments\":{args_json}}}}}",
            json_quote(tool)
        );
        self.send_raw_rpc(&req)?
            .ok_or_else(|| "empty reply".to_owned())
    }
}

fn is_valid_loopback_host(host: &str) -> bool {
    let h = host.trim().to_ascii_lowercase();
    if let Some(rest) = h.strip_prefix("[::1]") {
        if rest.is_empty() {
            return true;
        }
        let Some(port) = rest.strip_prefix(':') else {
            return false;
        };
        return !port.is_empty() && port.bytes().all(|b| b.is_ascii_digit());
    }
    let without_port = if let Some((name, port)) = h.split_once(':') {
        if !port.bytes().all(|b| b.is_ascii_digit()) || port.is_empty() {
            return false;
        }
        name
    } else {
        h.as_str()
    };
    matches!(without_port, "127.0.0.1" | "localhost")
}

struct HttpHead {
    method: String,
    path: String,
    headers: HashMap<String, String>,
    content_len: usize,
}

fn read_http_headers(
    stream: &mut TcpStream,
    deadline: Instant,
) -> Result<(HttpHead, BufReader<TcpStream>), (u16, &'static str)> {
    let cloned = stream.try_clone().map_err(|_| (500, "clone failed"))?;
    let mut reader = BufReader::new(cloned);
    let mut header_bytes = 0usize;
    let mut header_lines = Vec::new();
    loop {
        let now = Instant::now();
        if now >= deadline {
            return Err((408, "request timeout"));
        }
        let _ = reader
            .get_ref()
            .set_read_timeout(Some(deadline.saturating_duration_since(now)));
        // Cap each header line strictly to remaining header budget BEFORE auth.
        let remaining = MAX_HTTP_HEADER_BYTES.saturating_sub(header_bytes) + 1;
        let mut line = String::new();
        let n = reader
            .by_ref()
            .take(remaining as u64)
            .read_line(&mut line)
            .map_err(|e| {
                if matches!(
                    e.kind(),
                    std::io::ErrorKind::TimedOut | std::io::ErrorKind::WouldBlock
                ) {
                    (408, "request timeout")
                } else {
                    (400, "read error")
                }
            })?;
        if n == 0 {
            return Err((400, "empty request"));
        }
        header_bytes += n;
        if header_bytes > MAX_HTTP_HEADER_BYTES {
            return Err((431, "headers too large"));
        }
        let trimmed = line.trim_end_matches(['\r', '\n']);
        if trimmed.is_empty() {
            break;
        }
        header_lines.push(trimmed.to_owned());
    }
    let req_line = header_lines.first().ok_or((400, "missing request line"))?;
    let mut parts = req_line.split_whitespace();
    let method = parts.next().ok_or((400, "missing method"))?.to_owned();
    let path = parts.next().ok_or((400, "missing path"))?.to_owned();
    let _version = parts.next().ok_or((400, "missing version"))?;

    let mut headers = HashMap::new();
    for line in header_lines.iter().skip(1) {
        let Some((k, v)) = line.split_once(':') else {
            return Err((400, "malformed header"));
        };
        let key = k.trim().to_ascii_lowercase();
        if key == "transfer-encoding" {
            return Err((400, "transfer-encoding not supported"));
        }
        if matches!(
            key.as_str(),
            "host" | "authorization" | "content-length" | "origin" | "sec-websocket-key"
        ) && headers.contains_key(&key)
        {
            return Err((400, "duplicate security header"));
        }
        headers.insert(key, v.trim().to_owned());
    }
    let content_len: usize = match headers.get("content-length") {
        None => 0,
        Some(v) => {
            if v.is_empty() || !v.bytes().all(|b| b.is_ascii_digit()) {
                return Err((400, "invalid content-length"));
            }
            v.parse().map_err(|_| (400, "invalid content-length"))?
        }
    };
    Ok((
        HttpHead {
            method,
            path,
            headers,
            content_len,
        },
        reader,
    ))
}

fn read_http_body(
    reader: &mut BufReader<TcpStream>,
    content_len: usize,
    deadline: Instant,
) -> Result<Vec<u8>, (u16, &'static str)> {
    if content_len > MAX_HTTP_BODY_BYTES {
        return Err((413, "payload too large"));
    }
    if content_len == 0 {
        return Ok(Vec::new());
    }
    let mut body = Vec::with_capacity(content_len.min(64 * 1024));
    let mut chunk = [0_u8; 8192];
    while body.len() < content_len {
        let now = Instant::now();
        if now >= deadline {
            return Err((408, "request timeout"));
        }
        let _ = reader
            .get_ref()
            .set_read_timeout(Some(deadline.saturating_duration_since(now)));
        let want = (content_len - body.len()).min(chunk.len());
        let n = reader.read(&mut chunk[..want]).map_err(|e| {
            if matches!(
                e.kind(),
                std::io::ErrorKind::TimedOut | std::io::ErrorKind::WouldBlock
            ) {
                (408, "request timeout")
            } else {
                (400, "incomplete body")
            }
        })?;
        if n == 0 {
            return Err((400, "incomplete body"));
        }
        body.extend_from_slice(&chunk[..n]);
    }
    Ok(body)
}

fn write_http_json_with_headers(
    stream: &mut TcpStream,
    status: u16,
    reason: &str,
    extra_headers: &str,
    body: &str,
) {
    let resp = format!(
        "HTTP/1.1 {status} {reason}\r\n\
         Content-Type: application/json\r\n\
         Cache-Control: no-store\r\n\
         X-Content-Type-Options: nosniff\r\n\
         {extra_headers}\
         Content-Length: {}\r\n\
         Connection: close\r\n\r\n{}",
        body.len(),
        body
    );
    let _ = stream.write_all(resp.as_bytes());
    let _ = stream.flush();
}

fn write_http_json(stream: &mut TcpStream, status: u16, reason: &str, body: &str) {
    write_http_json_with_headers(stream, status, reason, "", body);
}

fn check_auth_and_origin(req: &HttpHead, expected_token: &str) -> Result<(), (u16, &'static str)> {
    // Reject ANY Origin header so browser webpages cannot call localhost bridge.
    if req.headers.contains_key("origin") {
        return Err((403, "origin header rejected"));
    }
    match req.headers.get("host") {
        Some(host) if is_valid_loopback_host(host) => {}
        _ => return Err((403, "invalid host header")),
    }
    let auth = req
        .headers
        .get("authorization")
        .and_then(|v| v.strip_prefix("Bearer "))
        .ok_or((401, "missing bearer token"))?;
    if !ct_eq(auth.as_bytes(), expected_token.as_bytes()) {
        return Err((401, "invalid bearer token"));
    }
    Ok(())
}

/// Reads one client-masked, unfragmented RFC 6455 WebSocket text frame (capped at 256 KiB).
fn ws_read_text_frame(
    reader: &mut BufReader<TcpStream>,
    stream: &mut TcpStream,
) -> Result<Option<String>, String> {
    loop {
        let mut hdr = [0_u8; 2];
        if reader.read_exact(&mut hdr).is_err() {
            return Ok(None);
        }
        let fin = (hdr[0] & 0x80) != 0;
        let opcode = hdr[0] & 0x0F;
        let masked = (hdr[1] & 0x80) != 0;
        if !masked {
            let _ = ws_write_frame(stream, 0x8, &1002_u16.to_be_bytes());
            return Err("unmasked client frame".to_owned());
        }
        let mut len = u64::from(hdr[1] & 0x7F);
        if len == 126 {
            let mut ext = [0_u8; 2];
            reader.read_exact(&mut ext).map_err(|e| e.to_string())?;
            len = u64::from(u16::from_be_bytes(ext));
        } else if len == 127 {
            let mut ext = [0_u8; 8];
            reader.read_exact(&mut ext).map_err(|e| e.to_string())?;
            len = u64::from_be_bytes(ext);
        }
        if len > 256 * 1024 {
            return Err("ws frame too large".to_owned());
        }
        let mut mask = [0_u8; 4];
        reader.read_exact(&mut mask).map_err(|e| e.to_string())?;
        let mut payload = vec![0_u8; len as usize];
        reader.read_exact(&mut payload).map_err(|e| e.to_string())?;
        for (i, b) in payload.iter_mut().enumerate() {
            *b ^= mask[i % 4];
        }
        match opcode {
            0x8 => return Ok(None),
            0x9 => {
                let _ = ws_write_frame(stream, 0xA, &payload);
                continue;
            }
            0xA => continue,
            0x1 if fin => {
                return String::from_utf8(payload)
                    .map(Some)
                    .map_err(|_| "invalid utf8 ws payload".to_owned());
            }
            _ => {
                let _ = ws_write_frame(stream, 0x8, &1003_u16.to_be_bytes());
                return Err("unsupported fragmented or binary frame".to_owned());
            }
        }
    }
}

fn ws_write_frame(stream: &mut TcpStream, opcode: u8, payload: &[u8]) -> Result<(), String> {
    let mut frame = Vec::with_capacity(payload.len() + 10);
    frame.push(0x80 | (opcode & 0x0F));
    if payload.len() < 126 {
        frame.push(payload.len() as u8);
    } else if payload.len() <= u16::MAX as usize {
        frame.push(126);
        frame.extend_from_slice(&(payload.len() as u16).to_be_bytes());
    } else {
        frame.push(127);
        frame.extend_from_slice(&(payload.len() as u64).to_be_bytes());
    }
    frame.extend_from_slice(payload);
    stream.write_all(&frame).map_err(|e| e.to_string())?;
    stream.flush().map_err(|e| e.to_string())
}

fn extract_mcp_text_payload(reply: &str) -> Option<String> {
    let idx = reply.find("\"text\":")?;
    extract_json_string_after(&reply[idx..], "\"text\"")
}

fn extract_json_object_after(haystack: &str, key: &str) -> Option<String> {
    let idx = haystack.find(key)?;
    let rest = haystack[idx + key.len()..].trim_start();
    let rest = rest.strip_prefix(':')?.trim_start();
    if !rest.starts_with('{') {
        return None;
    }
    let mut depth = 0usize;
    let mut in_str = false;
    let mut esc = false;
    for (i, ch) in rest.char_indices() {
        if in_str {
            if esc {
                esc = false;
            } else if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                in_str = false;
            }
            continue;
        }
        match ch {
            '"' => in_str = true,
            '{' => depth += 1,
            '}' => {
                depth = depth.saturating_sub(1);
                if depth == 0 {
                    return Some(rest[..=i].to_owned());
                }
            }
            _ => {}
        }
    }
    None
}

struct AgentTargetInfo {
    id: u32,
    url: String,
    title: String,
}

fn parse_agent_targets(mcp_reply: &str) -> Vec<AgentTargetInfo> {
    let Some(inner) = extract_mcp_text_payload(mcp_reply) else {
        return Vec::new();
    };
    let Some(tabs_idx) = inner.find("\"tabs\"") else {
        return Vec::new();
    };
    let Some(arr_rel) = inner[tabs_idx..].find('[') else {
        return Vec::new();
    };
    let slice = &inner[tabs_idx + arr_rel + 1..];
    let mut targets = Vec::new();
    let mut depth = 0usize;
    let mut in_str = false;
    let mut esc = false;
    let mut obj_start = None;
    for (idx, ch) in slice.char_indices() {
        if in_str {
            if esc {
                esc = false;
            } else if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                in_str = false;
            }
            continue;
        }
        match ch {
            '"' => in_str = true,
            '{' => {
                if depth == 0 {
                    obj_start = Some(idx);
                }
                depth += 1;
            }
            '}' => {
                depth = depth.saturating_sub(1);
                if depth == 0
                    && let Some(s) = obj_start.take()
                {
                    let obj = &slice[s..=idx];
                    let id = obj.find("\"id\":").and_then(|pos| {
                        let r = obj[pos + 5..].trim_start();
                        let end = r.find(|c: char| !c.is_ascii_digit()).unwrap_or(r.len());
                        r[..end].parse::<u32>().ok()
                    });
                    if let Some(tid) = id {
                        targets.push(AgentTargetInfo {
                            id: tid,
                            url: extract_json_string_after(obj, "\"address\"").unwrap_or_default(),
                            title: extract_json_string_after(obj, "\"title\"").unwrap_or_default(),
                        });
                    }
                }
            }
            ']' if depth == 0 => break,
            _ => {}
        }
    }
    targets
}

fn format_cdp_target_list_json(targets: &[AgentTargetInfo], port: u16) -> String {
    let entries: Vec<String> = targets
        .iter()
        .map(|t| {
            format!(
                "{{\"id\":\"tab-{}\",\"type\":\"page\",\"title\":{},\"url\":{},\"webSocketDebuggerUrl\":\"ws://127.0.0.1:{port}/cdp/{}\"}}",
                t.id,
                json_quote(&t.title),
                json_quote(&t.url),
                t.id
            )
        })
        .collect();
    format!("[{}]", entries.join(","))
}

fn handle_cdp_ws(
    reader: &mut BufReader<TcpStream>,
    stream: &mut TcpStream,
    ws_key: &str,
    tab_id: Option<u32>,
    port: u16,
    shared: &Arc<Mutex<PersistentSocket>>,
) {
    let accept = ws_accept_key(ws_key);
    let upgrade = format!(
        "HTTP/1.1 101 Switching Protocols\r\n\
         Upgrade: websocket\r\n\
         Connection: Upgrade\r\n\
         Sec-WebSocket-Accept: {accept}\r\n\r\n"
    );
    if stream.write_all(upgrade.as_bytes()).is_err() || stream.flush().is_err() {
        return;
    }
    let _ = reader
        .get_ref()
        .set_read_timeout(Some(Duration::from_secs(60)));
    let mut attached_tab: Option<u32> = tab_id;
    while let Ok(Some(msg)) = ws_read_text_frame(reader, stream) {
        let Ok(fields) = parse_top_level_json_object(&msg) else {
            let err = "{\"id\":null,\"error\":{\"code\":-32700,\"message\":\"malformed JSON-RPC frame\"}}";
            if ws_write_frame(stream, 0x1, err.as_bytes()).is_err() {
                break;
            }
            continue;
        };
        let id = match fields.get("id") {
            Some(&(s, e)) => match canonical_rpc_id(&msg[s..e]) {
                Ok(v) => v,
                Err(_) => {
                    let err = "{\"id\":null,\"error\":{\"code\":-32600,\"message\":\"invalid JSON-RPC id\"}}";
                    if ws_write_frame(stream, 0x1, err.as_bytes()).is_err() {
                        break;
                    }
                    continue;
                }
            },
            None => "1".to_owned(),
        };
        let Some(method) = fields
            .get("method")
            .and_then(|&(s, e)| decode_json_string_value(&msg[s..e]))
        else {
            let err = format!(
                "{{\"id\":{id},\"error\":{{\"code\":-32600,\"message\":\"missing top-level method string\"}}}}"
            );
            if ws_write_frame(stream, 0x1, err.as_bytes()).is_err() {
                break;
            }
            continue;
        };
        let params_raw: &str = match fields.get("params") {
            Some(&(s, e)) => &msg[s..e],
            None => "{}",
        };
        let Ok(params_fields) = parse_top_level_json_object(params_raw) else {
            let err = format!(
                "{{\"id\":{id},\"error\":{{\"code\":-32602,\"message\":\"params must be a JSON object\"}}}}"
            );
            if ws_write_frame(stream, 0x1, err.as_bytes()).is_err() {
                break;
            }
            continue;
        };
        let top_session_id = fields
            .get("sessionId")
            .and_then(|&(s, e)| decode_json_string_value(&msg[s..e]));

        let reply = match method.as_str() {
            "Browser.getVersion" => format!(
                "{{\"id\":{id},\"result\":{{\"protocolVersion\":\"1.3\",\"product\":\"Ass/{CLI_VERSION}\",\"userAgent\":\"Ass/{CLI_VERSION}\",\"jsVersion\":\"15.8\"}}}}"
            ),
            "Target.getTargets" => {
                match shared
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .call_tool("tab_list", "{}")
                {
                    Ok(raw) => {
                        let targets = parse_agent_targets(&raw);
                        let infos: Vec<String> = targets
                            .iter()
                            .filter(|t| tab_id.is_none() || tab_id == Some(t.id))
                            .map(|t| {
                                format!(
                                    "{{\"targetId\":\"tab-{}\",\"type\":\"page\",\"title\":{},\"url\":{},\"attached\":false}}",
                                    t.id,
                                    json_quote(&t.title),
                                    json_quote(&t.url)
                                )
                            })
                            .collect();
                        format!(
                            "{{\"id\":{id},\"result\":{{\"targetInfos\":[{}]}}}}",
                            infos.join(",")
                        )
                    }
                    Err(e) => format!(
                        "{{\"id\":{id},\"error\":{{\"code\":-32000,\"message\":{}}}}}",
                        json_quote(&e)
                    ),
                }
            }
            "Target.setDiscoverTargets" => format!("{{\"id\":{id},\"result\":{{}}}}"),
            "Target.attachToTarget" => {
                if tab_id.is_some() {
                    format!(
                        "{{\"id\":{id},\"error\":{{\"code\":-32601,\"message\":\"Target.attachToTarget is disabled on tab-pinned /cdp/<id> endpoints\"}}}}"
                    )
                } else {
                    let target_str = params_fields
                        .get("targetId")
                        .and_then(|&(s, e)| decode_json_string_value(&params_raw[s..e]))
                        .unwrap_or_default();
                    let parsed_tid = target_str
                        .strip_prefix("tab-")
                        .unwrap_or(&target_str)
                        .parse::<u32>()
                        .ok();
                    if let Some(tid) = parsed_tid {
                        attached_tab = Some(tid);
                        format!("{{\"id\":{id},\"result\":{{\"sessionId\":\"ass-tab-{tid}\"}}}}")
                    } else {
                        format!(
                            "{{\"id\":{id},\"error\":{{\"code\":-32602,\"message\":\"invalid targetId (expected tab-<id>)\"}}}}"
                        )
                    }
                }
            }
            "Target.createTarget" => {
                if tab_id.is_some() {
                    format!(
                        "{{\"id\":{id},\"error\":{{\"code\":-32601,\"message\":\"Target.createTarget is disabled on tab-pinned /cdp/<id> endpoints\"}}}}"
                    )
                } else if let Some(url) = params_fields
                    .get("url")
                    .and_then(|&(s, e)| decode_json_string_value(&params_raw[s..e]))
                {
                    match shared
                        .lock()
                        .unwrap_or_else(|e| e.into_inner())
                        .call_tool("tab_open", &format!("{{\"address\":{}}}", json_quote(&url)))
                    {
                        Ok(raw) => {
                            let inner = extract_mcp_text_payload(&raw).unwrap_or_default();
                            let tid = inner.find("\"id\":").and_then(|pos| {
                                let r = inner[pos + 5..].trim_start();
                                let end = r.find(|c: char| !c.is_ascii_digit()).unwrap_or(r.len());
                                r[..end].parse::<u32>().ok()
                            });
                            if let Some(new_id) = tid {
                                attached_tab = Some(new_id);
                                format!(
                                    "{{\"id\":{id},\"result\":{{\"targetId\":\"tab-{new_id}\"}}}}"
                                )
                            } else {
                                format!(
                                    "{{\"id\":{id},\"error\":{{\"code\":-32000,\"message\":\"tab_open failed in Agent Space\"}}}}"
                                )
                            }
                        }
                        Err(e) => format!(
                            "{{\"id\":{id},\"error\":{{\"code\":-32000,\"message\":{}}}}}",
                            json_quote(&e)
                        ),
                    }
                } else {
                    format!(
                        "{{\"id\":{id},\"error\":{{\"code\":-32602,\"message\":\"url required\"}}}}"
                    )
                }
            }
            _ => {
                // Resolve target tab strictly from pinned `/cdp/<id>`, top-level `sessionId`, or attached tab.
                let session_tid = top_session_id.as_deref().and_then(|s| {
                    s.strip_prefix("ass-tab-")
                        .and_then(|n| n.parse::<u32>().ok())
                });
                let _ = port;
                if let (Some(pinned), Some(sid_tid)) = (tab_id, session_tid)
                    && pinned != sid_tid
                {
                    format!(
                        "{{\"id\":{id},\"error\":{{\"code\":-32602,\"message\":\"sessionId does not match pinned tab\"}}}}"
                    )
                } else if let Some(tid) = tab_id.or(session_tid).or(attached_tab) {
                    let cdp_args = format!(
                        "{{\"id\":{tid},\"method\":{},\"params\":{params_raw}}}",
                        json_quote(&method)
                    );
                    match shared
                        .lock()
                        .unwrap_or_else(|e| e.into_inner())
                        .call_tool("tab_cdp", &cdp_args)
                    {
                        Ok(raw) => {
                            if raw.contains("\"isError\":true") || raw.contains("\"isError\": true")
                            {
                                let err = extract_mcp_text_payload(&raw).unwrap_or(raw);
                                format!(
                                    "{{\"id\":{id},\"error\":{{\"code\":-32000,\"message\":{}}}}}",
                                    json_quote(&err)
                                )
                            } else {
                                let inner = extract_mcp_text_payload(&raw).unwrap_or_default();
                                let res_obj = extract_json_object_after(&inner, "\"result\"")
                                    .unwrap_or_else(|| "{}".to_owned());
                                format!("{{\"id\":{id},\"result\":{res_obj}}}")
                            }
                        }
                        Err(e) => format!(
                            "{{\"id\":{id},\"error\":{{\"code\":-32000,\"message\":{}}}}}",
                            json_quote(&e)
                        ),
                    }
                } else {
                    format!(
                        "{{\"id\":{id},\"error\":{{\"code\":-32602,\"message\":\"attach to an agent tab first (Target.attachToTarget or /cdp/<tab_id>)\"}}}}"
                    )
                }
            }
        };
        if ws_write_frame(stream, 0x1, reply.as_bytes()).is_err() {
            break;
        }
    }
}

fn handle_client(
    mut stream: TcpStream,
    token: Arc<String>,
    port: u16,
    shared: Arc<Mutex<PersistentSocket>>,
) {
    let deadline = Instant::now() + Duration::from_secs(5);
    let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    let (head, mut reader) = match read_http_headers(&mut stream, deadline) {
        Ok(pair) => pair,
        Err((code, msg)) => {
            write_http_json(
                &mut stream,
                code,
                "Bad Request",
                &format!("{{\"error\":{}}}", json_quote(msg)),
            );
            return;
        }
    };
    // Authenticate & check Origin/Host BEFORE allocating or reading any body bytes.
    if let Err((code, msg)) = check_auth_and_origin(&head, &token) {
        let reason = if code == 401 {
            "Unauthorized"
        } else {
            "Forbidden"
        };
        write_http_json(
            &mut stream,
            code,
            reason,
            &format!("{{\"error\":{}}}", json_quote(msg)),
        );
        return;
    }

    // Authenticated WebSocket upgrade for Space-scoped CDP proxy: `/cdp/<tab_id>` or `/cdp/browser`.
    if head.method == "GET" && head.path.starts_with("/cdp/") {
        let upgrade = head
            .headers
            .get("upgrade")
            .map(|s| s.eq_ignore_ascii_case("websocket"))
            .unwrap_or(false);
        let version_ok = head
            .headers
            .get("sec-websocket-version")
            .map(|v| v.trim() == "13")
            .unwrap_or(false);
        if let (true, true, Some(ws_key)) =
            (upgrade, version_ok, head.headers.get("sec-websocket-key"))
        {
            let tail = head.path.strip_prefix("/cdp/").unwrap_or("");
            let tab_id = if tail == "browser" {
                None
            } else {
                let parsed = (!tail.is_empty() && tail.bytes().all(|b| b.is_ascii_digit()))
                    .then(|| tail.parse::<u32>().ok())
                    .flatten();
                let Some(parsed) = parsed else {
                    write_http_json(
                        &mut stream,
                        400,
                        "Bad Request",
                        "{\"error\":\"invalid tab id in /cdp path\"}",
                    );
                    return;
                };
                Some(parsed)
            };
            let _ = stream.set_write_timeout(Some(Duration::from_secs(15)));
            handle_cdp_ws(&mut reader, &mut stream, ws_key, tab_id, port, &shared);
            return;
        }
    }

    let body = match read_http_body(&mut reader, head.content_len, deadline) {
        Ok(b) => b,
        Err((code, msg)) => {
            write_http_json(
                &mut stream,
                code,
                "Bad Request",
                &format!("{{\"error\":{}}}", json_quote(msg)),
            );
            return;
        }
    };

    match (head.method.as_str(), head.path.as_str()) {
        ("GET", "/healthz") => {
            write_http_json(
                &mut stream,
                200,
                "OK",
                &format!("{{\"ok\":true,\"version\":\"{CLI_VERSION}\"}}"),
            );
        }
        ("GET", "/json/version") => {
            let body = format!(
                "{{\"Browser\":\"Ass/{CLI_VERSION}\",\"Protocol-Version\":\"1.3\",\"User-Agent\":\"Ass/{CLI_VERSION}\",\"webSocketDebuggerUrl\":\"ws://127.0.0.1:{port}/cdp/browser\"}}"
            );
            write_http_json(&mut stream, 200, "OK", &body);
        }
        ("GET", "/json/list") | ("GET", "/json") => {
            // Strictly scoped: query `tab_list` from Ass's `0600` socket and
            // emit a standard Chrome DevTools target array containing ONLY
            // approved Agent Space tabs.
            match shared
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .call_tool("tab_list", "{}")
            {
                Ok(raw) => {
                    let targets = parse_agent_targets(&raw);
                    let body = format_cdp_target_list_json(&targets, port);
                    write_http_json(&mut stream, 200, "OK", &body);
                }
                Err(e) => {
                    write_http_json(
                        &mut stream,
                        502,
                        "Bad Gateway",
                        &format!("{{\"error\":{}}}", json_quote(&e)),
                    );
                }
            }
        }
        ("POST", "/mcp") => {
            let Ok(payload) = std::str::from_utf8(&body) else {
                write_http_json(
                    &mut stream,
                    400,
                    "Bad Request",
                    "{\"error\":\"invalid utf8 body\"}",
                );
                return;
            };
            static SESSION_ID: std::sync::OnceLock<String> = std::sync::OnceLock::new();
            let sid = SESSION_ID.get_or_init(|| {
                generate_bearer_token()
                    .map(|t| t.chars().take(24).collect())
                    .unwrap_or_else(|_| format!("pid-{}", std::process::id()))
            });
            let session_hdr = format!("Mcp-Session-Id: ass-{sid}\r\n");
            match shared
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .send_raw_rpc(payload)
            {
                Ok(Some(reply)) => {
                    write_http_json_with_headers(&mut stream, 200, "OK", &session_hdr, &reply)
                }
                Ok(None) => write_http_json_with_headers(
                    &mut stream,
                    202,
                    "Accepted",
                    &session_hdr,
                    "{\"accepted\":true}",
                ),
                Err(e) => {
                    let code = if e.contains("JSON") || e.contains("single-line") {
                        400
                    } else {
                        502
                    };
                    let reason = if code == 400 {
                        "Bad Request"
                    } else {
                        "Bad Gateway"
                    };
                    write_http_json(
                        &mut stream,
                        code,
                        reason,
                        &format!("{{\"error\":{}}}", json_quote(&e)),
                    );
                }
            }
        }
        _ => write_http_json(&mut stream, 404, "Not Found", "{\"error\":\"not found\"}"),
    }
}

pub fn bridge_manifest_path() -> Option<PathBuf> {
    if let Ok(explicit) = std::env::var("ASS_HTTP_BRIDGE_MANIFEST")
        && !explicit.is_empty()
    {
        return Some(PathBuf::from(explicit));
    }
    let home = std::env::var_os("CFFIXED_USER_HOME")
        .filter(|v| !v.is_empty())
        .or_else(|| std::env::var_os("HOME"))?;
    Some(PathBuf::from(home).join(".config/ass/http-bridge.json"))
}

fn write_manifest_0600(path: &Path, json_body: &str) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        let _ = fs::set_permissions(parent, fs::Permissions::from_mode(0o700));
    }
    let rand_suffix = generate_bearer_token()?;
    let tmp = path.with_extension(format!("tmp.{}", &rand_suffix[..16]));
    let mut f = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .custom_flags(libc::O_NOFOLLOW)
        .mode(0o600)
        .open(&tmp)
        .map_err(|e| format!("cannot create {}: {e}", tmp.display()))?;
    if let Err(e) = f.write_all(json_body.as_bytes()).and_then(|_| f.sync_all()) {
        drop(f);
        let _ = fs::remove_file(&tmp);
        return Err(e.to_string());
    }
    drop(f);
    if let Err(e) = fs::rename(&tmp, path) {
        let _ = fs::remove_file(&tmp);
        return Err(format!("rename manifest failed: {e}"));
    }
    Ok(())
}

/// Starts the authenticated 127.0.0.1 MCP Streamable HTTP + Space-Scoped CDP proxy.
pub fn run_http_bridge(
    sock_path: PathBuf,
    requested_port: u16,
    print_token: bool,
) -> Result<(), String> {
    let token = Arc::new(generate_bearer_token()?);
    let addr = SocketAddr::from(([127, 0, 0, 1], requested_port));
    let listener = TcpListener::bind(addr)
        .map_err(|e| format!("cannot bind 127.0.0.1:{requested_port}: {e}"))?;
    let port = listener.local_addr().map_err(|e| e.to_string())?.port();

    let manifest_json = format!(
        "{{\"pid\":{},\"port\":{port},\"mcp_url\":\"http://127.0.0.1:{port}/mcp\",\"cdp_url\":\"http://127.0.0.1:{port}/json/list\",\"ws_url\":\"ws://127.0.0.1:{port}/cdp/browser\",\"token\":{},\"socket\":{}}}",
        std::process::id(),
        json_quote(&token),
        json_quote(&sock_path.display().to_string()),
    );
    let manifest_path = bridge_manifest_path();
    if let Some(mpath) = manifest_path.as_deref() {
        write_manifest_0600(mpath, &manifest_json)?;
    }
    if print_token {
        println!("{manifest_json}");
    } else {
        let mpath_str = manifest_path
            .as_ref()
            .map(|p| p.display().to_string())
            .unwrap_or_default();
        println!(
            "{{\"pid\":{},\"port\":{port},\"mcp_url\":\"http://127.0.0.1:{port}/mcp\",\"cdp_url\":\"http://127.0.0.1:{port}/json/list\",\"ws_url\":\"ws://127.0.0.1:{port}/cdp/browser\",\"manifest\":{},\"socket\":{}}}",
            std::process::id(),
            json_quote(&mpath_str),
            json_quote(&sock_path.display().to_string()),
        );
    }
    let _ = std::io::stdout().flush();

    struct ActiveConnGuard(Arc<AtomicUsize>);
    impl Drop for ActiveConnGuard {
        fn drop(&mut self) {
            self.0.fetch_sub(1, Ordering::AcqRel);
        }
    }

    let shared = Arc::new(Mutex::new(PersistentSocket::new(sock_path)));
    let active_conns = Arc::new(AtomicUsize::new(0));
    for incoming in listener.incoming() {
        let Ok(mut stream) = incoming else {
            continue;
        };
        let prev = active_conns.fetch_add(1, Ordering::AcqRel);
        let guard = ActiveConnGuard(Arc::clone(&active_conns));
        if prev >= MAX_CONCURRENT_CONNS {
            drop(guard);
            let _ = stream.set_write_timeout(Some(Duration::from_millis(500)));
            write_http_json(
                &mut stream,
                503,
                "Service Unavailable",
                "{\"error\":\"too many concurrent connections\"}",
            );
            continue;
        }
        let tok = Arc::clone(&token);
        let sh = Arc::clone(&shared);
        thread::spawn(move || {
            let _guard = guard;
            handle_client(stream, tok, port, sh);
        });
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::net::UnixListener;

    #[test]
    fn ws_accept_key_matches_rfc6455_test_vector() {
        // RFC 6455 Section 1.3 official vector.
        assert_eq!(
            ws_accept_key("dGhlIHNhbXBsZSBub25jZQ=="),
            "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
        );
    }

    #[test]
    fn csprng_token_is_64_hex_and_ct_eq_works() {
        let t1 = generate_bearer_token().unwrap();
        let t2 = generate_bearer_token().unwrap();
        assert_eq!(t1.len(), 64);
        assert!(t1.bytes().all(|b| b.is_ascii_hexdigit()));
        assert_ne!(t1, t2);
        assert!(ct_eq(t1.as_bytes(), t1.as_bytes()));
        assert!(!ct_eq(t1.as_bytes(), t2.as_bytes()));
    }

    #[test]
    fn http_bridge_enforces_bearer_origin_host_and_forwards_mcp() {
        let tmp_sock = PathBuf::from(format!("/tmp/ass-http-test-{}.sock", std::process::id()));
        let _ = fs::remove_file(&tmp_sock);
        let ulistener = UnixListener::bind(&tmp_sock).unwrap();
        fs::set_permissions(&tmp_sock, fs::Permissions::from_mode(0o600)).unwrap();

        let mock_handle = thread::spawn(move || {
            let (mut s, _) = ulistener.accept().unwrap();
            let mut r = BufReader::new(s.try_clone().unwrap());
            let mut line = String::new();
            // 1. initialize
            r.read_line(&mut line).unwrap();
            s.write_all(
                b"{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"protocolVersion\":\"2025-11-25\"}}\n",
            )
            .unwrap();
            // 2. notifications/initialized
            line.clear();
            r.read_line(&mut line).unwrap();
            // 3. tools/list
            line.clear();
            r.read_line(&mut line).unwrap();
            s.write_all(b"{\"jsonrpc\":\"2.0\",\"id\":9,\"result\":{\"tools\":[]}}\n")
                .unwrap();
        });

        let token = Arc::new(generate_bearer_token().unwrap());
        let tcp = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = tcp.local_addr().unwrap().port();
        let shared = Arc::new(Mutex::new(PersistentSocket::new(tmp_sock.clone())));

        let tok_srv = Arc::clone(&token);
        let sh_srv = Arc::clone(&shared);
        thread::spawn(move || {
            for incoming in tcp.incoming().take(4) {
                let s = incoming.unwrap();
                handle_client(s, Arc::clone(&tok_srv), port, Arc::clone(&sh_srv));
            }
        });

        let send_http = |raw: &str| -> String {
            let mut c = TcpStream::connect(("127.0.0.1", port)).unwrap();
            c.write_all(raw.as_bytes()).unwrap();
            let mut resp = String::new();
            c.read_to_string(&mut resp).unwrap();
            resp
        };

        // 1. Missing bearer -> 401
        let r1 = send_http(&format!(
            "GET /healthz HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n\r\n"
        ));
        assert!(r1.starts_with("HTTP/1.1 401"), "{r1}");

        // 2. Origin header present -> 403
        let r2 = send_http(&format!(
            "GET /healthz HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nOrigin: https://evil.example\r\nAuthorization: Bearer {token}\r\n\r\n"
        ));
        assert!(r2.starts_with("HTTP/1.1 403"), "{r2}");

        // 3. Non-loopback Host -> 403
        let r3 = send_http(&format!(
            "GET /healthz HTTP/1.1\r\nHost: evil.example:{port}\r\nAuthorization: Bearer {token}\r\n\r\n"
        ));
        assert!(r3.starts_with("HTTP/1.1 403"), "{r3}");

        // 4. Valid POST /mcp -> 200 + JSON-RPC reply
        let body = "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/list\",\"params\":{}}";
        let r4 = send_http(&format!(
            "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nContent-Length: {}\r\n\r\n{body}",
            body.len()
        ));
        assert!(r4.starts_with("HTTP/1.1 200"), "{r4}");
        assert!(r4.contains("\"tools\":[]"), "{r4}");

        let _ = mock_handle.join();
        let _ = fs::remove_file(&tmp_sock);
    }

    #[test]
    fn strict_json_parser_blocks_nested_spoof_and_rejects_malformed() {
        let nested = r#"{"id":7,"method":"DOM.getDocument","params":{"sessionId":"ass-tab-99","method":"initialize","targetId":"tab-99"}}"#;
        let fields = parse_top_level_json_object(nested).unwrap();
        let (ms, me) = fields["method"];
        assert_eq!(
            decode_json_string_value(&nested[ms..me]).as_deref(),
            Some("DOM.getDocument")
        );
        assert!(!fields.contains_key("sessionId"));
        assert!(!fields.contains_key("targetId"));

        // Escaped quotes in id string are parsed properly without truncating.
        let esc_id = r#"{"id":"a\"b","method":"tools/list"}"#;
        let ef = parse_top_level_json_object(esc_id).unwrap();
        let (is, ie) = ef["id"];
        assert_eq!(canonical_rpc_id(&esc_id[is..ie]).unwrap(), r#""a\"b""#);

        // Trailing garbage or duplicate keys must fail closed.
        assert!(validate_strict_json_object(r#"{"a":1}{"b":2}"#).is_err());
        assert!(validate_strict_json_object(r#"{"id":1,"id":2}"#).is_err());
        assert!(validate_strict_json_object("{\"a\":1}\n{\"b\":2}").is_err());
    }

    #[test]
    fn pre_auth_rejects_large_content_length_without_reading_body() {
        let token = Arc::new(generate_bearer_token().unwrap());
        let tcp = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = tcp.local_addr().unwrap().port();
        let shared = Arc::new(Mutex::new(PersistentSocket::new(PathBuf::from(
            "/nonexistent.sock",
        ))));
        let tok_srv = Arc::clone(&token);
        let sh_srv = Arc::clone(&shared);
        let srv = thread::spawn(move || {
            let (s, _) = tcp.accept().unwrap();
            handle_client(s, tok_srv, port, sh_srv);
        });

        let mut c = TcpStream::connect(("127.0.0.1", port)).unwrap();
        c.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        // Claim 500 KiB body without sending any body bytes and without Authorization header.
        // Server must reject immediately with 401 before waiting on body bytes.
        c.write_all(
            format!(
                "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nContent-Length: 524288\r\n\r\n"
            )
            .as_bytes(),
        )
        .unwrap();
        let mut resp = String::new();
        c.read_to_string(&mut resp).unwrap();
        assert!(resp.starts_with("HTTP/1.1 401"), "{resp}");
        let _ = srv.join();
    }

    #[test]
    fn hardens_json_unicode_loopback_ipv6_headers_and_pipelined_ws() {
        // Invalid/non-ASCII UTF-8 bytes after `\u` must return Err rather than panicking.
        let mut bad_hex = b"{\"k\":\"\\u".to_vec();
        bad_hex.extend_from_slice("éa".as_bytes());
        bad_hex.extend_from_slice(b"\"}");
        let bad_str = String::from_utf8(bad_hex).unwrap();
        assert!(parse_top_level_json_object(&bad_str).is_err());

        // Strict IPv6 loopback Host port validation.
        assert!(is_valid_loopback_host("[::1]"));
        assert!(is_valid_loopback_host("[::1]:8787"));
        assert!(!is_valid_loopback_host("[::1]:"));
        assert!(!is_valid_loopback_host("[::1]:abc"));
        assert!(!is_valid_loopback_host("[::1].evil.com"));

        // Duplicate security headers & Transfer-Encoding must fail with 400.
        let token = Arc::new(generate_bearer_token().unwrap());
        let tcp = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = tcp.local_addr().unwrap().port();
        let shared = Arc::new(Mutex::new(PersistentSocket::new(PathBuf::from(
            "/nonexistent.sock",
        ))));
        let tok_srv = Arc::clone(&token);
        let sh_srv = Arc::clone(&shared);
        thread::spawn(move || {
            for s in tcp.incoming().take(3).flatten() {
                handle_client(s, Arc::clone(&tok_srv), port, Arc::clone(&sh_srv));
            }
        });

        let send_raw = |raw: &[u8]| -> Vec<u8> {
            let mut c = TcpStream::connect(("127.0.0.1", port)).unwrap();
            c.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
            c.write_all(raw).unwrap();
            let mut buf = Vec::new();
            let _ = c.read_to_end(&mut buf);
            buf
        };

        let dup_host = format!(
            "GET /healthz HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nHost: evil.example\r\nAuthorization: Bearer {token}\r\n\r\n"
        );
        let r_dup = String::from_utf8_lossy(&send_raw(dup_host.as_bytes())).into_owned();
        assert!(r_dup.starts_with("HTTP/1.1 400"), "{r_dup}");

        let te_req = format!(
            "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"
        );
        let r_te = String::from_utf8_lossy(&send_raw(te_req.as_bytes())).into_owned();
        assert!(r_te.starts_with("HTTP/1.1 400"), "{r_te}");

        // Pipelined WS frame sent immediately after HTTP Upgrade must be drained from BufReader.
        let req_head = format!(
            "GET /cdp/browser HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nAuthorization: Bearer {token}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n"
        );
        let payload = br#"{"id":42,"method":"Browser.getVersion"}"#;
        let mask = [0x12_u8, 0x34, 0x56, 0x78];
        let mut ws_pkt = req_head.into_bytes();
        ws_pkt.push(0x81);
        ws_pkt.push(0x80 | (payload.len() as u8));
        ws_pkt.extend_from_slice(&mask);
        for (i, &b) in payload.iter().enumerate() {
            ws_pkt.push(b ^ mask[i % 4]);
        }
        // Append client Close frame right after so handle_cdp_ws exits cleanly.
        ws_pkt.extend_from_slice(&[0x88, 0x80, 0, 0, 0, 0]);
        let r_ws = send_raw(&ws_pkt);
        let r_ws_str = String::from_utf8_lossy(&r_ws);
        assert!(r_ws_str.starts_with("HTTP/1.1 101"), "{r_ws_str}");
        assert!(r_ws_str.contains("\"id\":42"), "{r_ws_str}");
    }
}
