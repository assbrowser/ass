//! Minimal, zero-dependency HTTP/1.1 self-hosted sync server.
//!
//! Endpoints:
//! - `GET  /healthz`   -> 200 `{"ok":true}`
//! - `GET  /v1/vault`  -> 200 vault JSON or 404 `{"error":"empty"}` (requires Bearer token)
//! - `PUT  /v1/vault`  -> 200 stored vault JSON, 409 conflict with `current_revision` (requires Bearer token)

use crate::crypto::sha256;
use crate::vault::{MAX_VAULT_BYTES, PutError, PutRequest, VaultStore};
use serde_json::json;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const MAX_HEADER_BYTES: usize = 16 * 1024;
const MAX_CONCURRENT_CONNS: usize = 16;
const REQUEST_DEADLINE: Duration = Duration::from_secs(10);
const BODY_CHUNK_BYTES: usize = 8 * 1024;

#[derive(Clone)]
pub struct SyncServer {
    store: Arc<Mutex<VaultStore>>,
    token: Arc<String>,
    active_conns: Arc<AtomicUsize>,
}

struct ConnGuard {
    active: Arc<AtomicUsize>,
}

impl Drop for ConnGuard {
    fn drop(&mut self) {
        self.active.fetch_sub(1, Ordering::AcqRel);
    }
}

enum LineRead {
    Eof,
    Line,
    TooLarge,
    Incomplete,
    TimedOut,
}

impl SyncServer {
    pub fn new(store: VaultStore, token: String) -> Self {
        Self {
            store: Arc::new(Mutex::new(store)),
            token: Arc::new(token),
            active_conns: Arc::new(AtomicUsize::new(0)),
        }
    }

    pub fn serve(&self, listener: TcpListener) -> io::Result<()> {
        for stream in listener.incoming() {
            let Ok(mut stream) = stream else { continue };
            if !self.try_acquire_conn() {
                let _ = stream.set_write_timeout(Some(Duration::from_secs(1)));
                let _ = write_json(&mut stream, 503, &json!({ "error": "server busy" }));
                continue;
            }
            let guard = ConnGuard {
                active: Arc::clone(&self.active_conns),
            };
            let worker = self.clone();
            if thread::Builder::new()
                .name("ass-sync-conn".into())
                .spawn(move || {
                    let _guard = guard;
                    let _ = worker.handle(stream);
                })
                .is_err()
            {
                // Thread spawn failure drops `guard`, releasing the connection slot.
                continue;
            }
        }
        Ok(())
    }

    fn try_acquire_conn(&self) -> bool {
        let mut cur = self.active_conns.load(Ordering::Acquire);
        loop {
            if cur >= MAX_CONCURRENT_CONNS {
                return false;
            }
            match self.active_conns.compare_exchange_weak(
                cur,
                cur + 1,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => return true,
                Err(actual) => cur = actual,
            }
        }
    }

    pub fn handle(&self, mut stream: TcpStream) -> io::Result<()> {
        let deadline = Instant::now() + REQUEST_DEADLINE;
        let _ = stream.set_write_timeout(Some(REQUEST_DEADLINE));

        let read_stream = stream.try_clone()?;
        let mut reader = BufReader::new(read_stream);
        let mut remaining_header_budget = MAX_HEADER_BYTES;

        let mut request_line = String::new();
        match read_bounded_line(
            &mut reader,
            &mut request_line,
            &mut remaining_header_budget,
            deadline,
        )? {
            LineRead::Eof => return Ok(()),
            LineRead::TooLarge => {
                return write_json(&mut stream, 431, &json!({ "error": "headers too large" }));
            }
            LineRead::Incomplete => {
                return write_json(&mut stream, 400, &json!({ "error": "malformed request" }));
            }
            LineRead::TimedOut => {
                return write_json(&mut stream, 408, &json!({ "error": "request timeout" }));
            }
            LineRead::Line => {}
        }

        let trimmed_req = strip_crlf(&request_line);
        let mut parts = trimmed_req.split(' ');
        let method = parts.next().unwrap_or("");
        let path = parts.next().unwrap_or("");
        let version = parts.next().unwrap_or("");
        if method.is_empty()
            || path.is_empty()
            || parts.next().is_some()
            || (version != "HTTP/1.1" && version != "HTTP/1.0")
        {
            return write_json(
                &mut stream,
                400,
                &json!({ "error": "malformed request line" }),
            );
        }

        let mut auth_header: Option<String> = None;
        let mut content_length: Option<usize> = None;

        loop {
            let mut line = String::new();
            match read_bounded_line(
                &mut reader,
                &mut line,
                &mut remaining_header_budget,
                deadline,
            )? {
                LineRead::Eof => break,
                LineRead::TooLarge => {
                    return write_json(&mut stream, 431, &json!({ "error": "headers too large" }));
                }
                LineRead::Incomplete => {
                    return write_json(&mut stream, 400, &json!({ "error": "malformed headers" }));
                }
                LineRead::TimedOut => {
                    return write_json(&mut stream, 408, &json!({ "error": "request timeout" }));
                }
                LineRead::Line => {}
            }
            if line == "\r\n" || line == "\n" {
                break;
            }
            let raw_header = strip_crlf(&line);
            let Some((k, v)) = raw_header.split_once(':') else {
                return write_json(&mut stream, 400, &json!({ "error": "malformed header" }));
            };
            // RFC 9112 §5.1: no whitespace allowed before ':' or inside header field name.
            if k.is_empty() || !k.bytes().all(is_http_tchar) {
                return write_json(
                    &mut stream,
                    400,
                    &json!({ "error": "invalid header field name" }),
                );
            }
            let v = v.trim();
            if k.eq_ignore_ascii_case("transfer-encoding") {
                return write_json(
                    &mut stream,
                    501,
                    &json!({ "error": "transfer-encoding not supported" }),
                );
            } else if k.eq_ignore_ascii_case("authorization") {
                if auth_header.is_some() {
                    return write_json(
                        &mut stream,
                        400,
                        &json!({ "error": "duplicate authorization header" }),
                    );
                }
                auth_header = Some(v.to_owned());
            } else if k.eq_ignore_ascii_case("content-length") {
                if content_length.is_some() {
                    return write_json(
                        &mut stream,
                        400,
                        &json!({ "error": "duplicate content-length header" }),
                    );
                }
                if v.is_empty() || !v.bytes().all(|b| b.is_ascii_digit()) {
                    return write_json(
                        &mut stream,
                        400,
                        &json!({ "error": "invalid content-length" }),
                    );
                }
                let Ok(len) = v.parse::<usize>() else {
                    return write_json(&mut stream, 413, &json!({ "error": "payload too large" }));
                };
                content_length = Some(len);
            }
        }

        if method == "GET" && path == "/healthz" {
            return write_json(&mut stream, 200, &json!({ "ok": true }));
        }

        if !self.authorized(auth_header.as_deref()) {
            return write_json(&mut stream, 401, &json!({ "error": "unauthorized" }));
        }

        match (method, path) {
            ("GET", "/v1/vault") => {
                let Ok(guard) = self.store.lock() else {
                    return write_json(
                        &mut stream,
                        500,
                        &json!({ "error": "storage lock poisoned" }),
                    );
                };
                match guard.load() {
                    Ok(Some(env)) => match serde_json::to_value(env) {
                        Ok(val) => write_json(&mut stream, 200, &val),
                        Err(_) => {
                            write_json(&mut stream, 500, &json!({ "error": "serialization error" }))
                        }
                    },
                    Ok(None) => write_json(&mut stream, 404, &json!({ "error": "empty" })),
                    Err(_) => write_json(&mut stream, 500, &json!({ "error": "storage error" })),
                }
            }
            ("PUT", "/v1/vault") => {
                let body_len = content_length.unwrap_or(0);
                if body_len > MAX_VAULT_BYTES {
                    return write_json(&mut stream, 413, &json!({ "error": "payload too large" }));
                }
                let body = match read_exact_with_deadline(&mut reader, body_len, deadline) {
                    Ok(b) => b,
                    Err(e) if is_timeout_error(&e) => {
                        return write_json(
                            &mut stream,
                            408,
                            &json!({ "error": "request timeout" }),
                        );
                    }
                    Err(_) => {
                        return write_json(&mut stream, 400, &json!({ "error": "truncated body" }));
                    }
                };
                let req: PutRequest = match serde_json::from_slice(&body) {
                    Ok(r) => r,
                    Err(_) => {
                        return write_json(&mut stream, 400, &json!({ "error": "invalid json" }));
                    }
                };
                let Ok(guard) = self.store.lock() else {
                    return write_json(
                        &mut stream,
                        500,
                        &json!({ "error": "storage lock poisoned" }),
                    );
                };
                match guard.put(req) {
                    Ok(stored) => match serde_json::to_value(stored) {
                        Ok(val) => write_json(&mut stream, 200, &val),
                        Err(_) => {
                            write_json(&mut stream, 500, &json!({ "error": "serialization error" }))
                        }
                    },
                    Err(PutError::Invalid(msg)) => {
                        write_json(&mut stream, 400, &json!({ "error": msg }))
                    }
                    Err(PutError::Conflict { current_revision }) => write_json(
                        &mut stream,
                        409,
                        &json!({ "error": "conflict", "current_revision": current_revision }),
                    ),
                    Err(PutError::Io(_)) => {
                        write_json(&mut stream, 500, &json!({ "error": "storage error" }))
                    }
                }
            }
            _ => write_json(&mut stream, 404, &json!({ "error": "not found" })),
        }
    }

    fn authorized(&self, header: Option<&str>) -> bool {
        let Some(value) = header else { return false };
        let Some(got) = value.strip_prefix("Bearer ") else {
            return false;
        };
        constant_time_eq(got.as_bytes(), self.token.as_bytes())
    }
}

fn read_bounded_line(
    reader: &mut BufReader<TcpStream>,
    buf: &mut String,
    remaining_budget: &mut usize,
    deadline: Instant,
) -> io::Result<LineRead> {
    let rem_time = deadline.saturating_duration_since(Instant::now());
    if rem_time.is_zero() {
        return Ok(LineRead::TimedOut);
    }
    let _ = reader.get_ref().set_read_timeout(Some(rem_time));

    let max_read = remaining_budget.saturating_add(1) as u64;
    let n = match reader.by_ref().take(max_read).read_line(buf) {
        Ok(n) => n,
        Err(e) if is_timeout_error(&e) => return Ok(LineRead::TimedOut),
        Err(e) => return Err(e),
    };
    if n == 0 {
        return Ok(LineRead::Eof);
    }
    if n > *remaining_budget {
        return Ok(LineRead::TooLarge);
    }
    if !buf.ends_with('\n') {
        return Ok(LineRead::Incomplete);
    }
    *remaining_budget -= n;
    Ok(LineRead::Line)
}

fn read_exact_with_deadline(
    reader: &mut BufReader<TcpStream>,
    len: usize,
    deadline: Instant,
) -> io::Result<Vec<u8>> {
    let mut body = vec![0u8; len];
    let mut offset = 0;
    while offset < len {
        let rem_time = deadline.saturating_duration_since(Instant::now());
        if rem_time.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "request deadline"));
        }
        let _ = reader.get_ref().set_read_timeout(Some(rem_time));
        let end = (offset + BODY_CHUNK_BYTES).min(len);
        let n = reader.read(&mut body[offset..end])?;
        if n == 0 {
            return Err(io::Error::new(
                io::ErrorKind::UnexpectedEof,
                "truncated body",
            ));
        }
        offset += n;
    }
    Ok(body)
}

fn is_timeout_error(err: &io::Error) -> bool {
    matches!(
        err.kind(),
        io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
    )
}

fn strip_crlf(line: &str) -> &str {
    line.strip_suffix("\r\n")
        .or_else(|| line.strip_suffix('\n'))
        .unwrap_or(line)
}

/// RFC 9110 §5.6.2 HTTP token character (`tchar`).
fn is_http_tchar(b: u8) -> bool {
    b.is_ascii_alphanumeric()
        || matches!(
            b,
            b'!' | b'#'
                | b'$'
                | b'%'
                | b'&'
                | b'\''
                | b'*'
                | b'+'
                | b'-'
                | b'.'
                | b'^'
                | b'_'
                | b'`'
                | b'|'
                | b'~'
        )
}

/// Constant-time comparison via SHA-256 digests so token length is never leaked by an early return.
fn constant_time_eq(a: &[u8], b: &[u8]) -> bool {
    let da = sha256(a);
    let db = sha256(b);
    let mut diff = 0u8;
    for (&x, &y) in da.iter().zip(db.iter()) {
        diff |= std::hint::black_box(x ^ y);
    }
    std::hint::black_box(diff) == 0
}

fn status_text(code: u16) -> &'static str {
    match code {
        200 => "OK",
        400 => "Bad Request",
        401 => "Unauthorized",
        404 => "Not Found",
        408 => "Request Timeout",
        409 => "Conflict",
        413 => "Payload Too Large",
        431 => "Request Header Fields Too Large",
        501 => "Not Implemented",
        503 => "Service Unavailable",
        _ => "Internal Server Error",
    }
}

fn write_json(stream: &mut TcpStream, code: u16, body: &serde_json::Value) -> io::Result<()> {
    let payload = body.to_string();
    let header = format!(
        "HTTP/1.1 {} {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
        code,
        status_text(code),
        payload.len()
    );
    stream.write_all(header.as_bytes())?;
    stream.write_all(payload.as_bytes())?;
    stream.flush()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::vault::{VAULT_FORMAT, VaultEnvelope};
    use std::fs;
    use std::thread;

    fn http_call(addr: std::net::SocketAddr, raw_req: &str) -> (u16, String) {
        let mut s = TcpStream::connect(addr).unwrap();
        let _ = s.set_read_timeout(Some(Duration::from_secs(5)));
        let _ = s.write_all(raw_req.as_bytes());
        let mut resp = String::new();
        let _ = s.read_to_string(&mut resp);
        let status: u16 = resp
            .lines()
            .next()
            .unwrap()
            .split_whitespace()
            .nth(1)
            .unwrap()
            .parse()
            .unwrap();
        let body = resp
            .split_once("\r\n\r\n")
            .map(|(_, b)| b)
            .unwrap_or("")
            .to_owned();
        (status, body)
    }

    #[test]
    fn loopback_http_sync_round_trip_and_conflict() {
        let dir = std::env::temp_dir().join(format!("ass-sync-http-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = VaultStore::new(&dir).unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = Arc::new(SyncServer::new(store, "secret-token".into()));
        let srv_clone = Arc::clone(&server);

        let handle = thread::spawn(move || {
            for _ in 0..5 {
                let (stream, _) = listener.accept().unwrap();
                let _ = srv_clone.handle(stream);
            }
        });

        // 1. Health check works without auth.
        let (code, body) = http_call(addr, "GET /healthz HTTP/1.1\r\nHost: localhost\r\n\r\n");
        assert_eq!(code, 200);
        assert!(body.contains("\"ok\":true"));

        // 2. Unauthenticated vault read rejected.
        let (code, _) = http_call(addr, "GET /v1/vault HTTP/1.1\r\nHost: localhost\r\n\r\n");
        assert_eq!(code, 401);

        // 3. Initial PUT succeeds at revision 1.
        let put = PutRequest {
            expected_revision: 0,
            envelope: VaultEnvelope {
                format: VAULT_FORMAT,
                revision: 0,
                updated_ms: 1000,
                device_id: "mac-pro".into(),
                cipher: "chacha20-poly1305-rfc8439".into(),
                salt_b64: None,
                kdf_iterations: None,
                kdf: None,
                kdf_memory_kib: None,
                kdf_parallelism: None,
                wrapped_key_nonce_b64: None,
                wrapped_key_b64: None,
                nonce_b64: "bm9uY2U=".into(),
                ciphertext_b64: "Y2lwaGVydGV4dA==".into(),
            },
        };
        let body_str = serde_json::to_string(&put).unwrap();
        let req = format!(
            "PUT /v1/vault HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer secret-token\r\nContent-Length: {}\r\n\r\n{}",
            body_str.len(),
            body_str
        );
        let (code, resp_body) = http_call(addr, &req);
        assert_eq!(code, 200);
        assert!(resp_body.contains("\"revision\":1"));

        // 4. Stale PUT returns 409 Conflict with current_revision = 1.
        let (code, resp_body) = http_call(addr, &req);
        assert_eq!(code, 409);
        assert!(resp_body.contains("\"current_revision\":1"));

        // 5. Authenticated GET reads back revision 1.
        let (code, resp_body) = http_call(
            addr,
            "GET /v1/vault HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer secret-token\r\n\r\n",
        );
        assert_eq!(code, 200);
        assert!(resp_body.contains("\"ciphertext_b64\":\"Y2lwaGVydGV4dA==\""));

        handle.join().unwrap();
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn oversized_request_line_and_headerless_64k_return_431_without_bypass() {
        let dir = std::env::temp_dir().join(format!("ass-sync-431-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = VaultStore::new(&dir).unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = SyncServer::new(store, "secret-token".into());
        let srv_clone = server.clone();

        let handle = thread::spawn(move || {
            for _ in 0..3 {
                let (stream, _) = listener.accept().unwrap();
                let _ = srv_clone.handle(stream);
            }
        });

        // 1. Oversized 64 KiB request line with headers.
        let payload1 = format!(
            "GET /{} HTTP/1.1\r\nHost: localhost\r\n\r\n",
            "A".repeat(65536)
        );
        let (code, _) = http_call(addr, &payload1);
        assert_eq!(code, 431);

        // 2. Oversized 64 KiB headerless request line (previously bypassed MAX_HEADER_BYTES and returned 200!).
        let payload2 = format!("GET /healthz HTTP/1.1 {}\r\n\r\n", "B".repeat(65536));
        let (code, _) = http_call(addr, &payload2);
        assert_eq!(code, 431);

        // 3. Oversized single header line without newline after 20 KiB.
        let payload3 = format!(
            "GET /healthz HTTP/1.1\r\nX-Big: {}\r\n\r\n",
            "C".repeat(20000)
        );
        let (code, _) = http_call(addr, &payload3);
        assert_eq!(code, 431);

        handle.join().unwrap();
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn strict_http_rejects_duplicate_headers_whitespace_before_colon_and_transfer_encoding() {
        let dir = std::env::temp_dir().join(format!("ass-sync-strict-http-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = VaultStore::new(&dir).unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = SyncServer::new(store, "secret-token".into());
        let srv_clone = server.clone();

        let handle = thread::spawn(move || {
            for _ in 0..4 {
                let (stream, _) = listener.accept().unwrap();
                let _ = srv_clone.handle(stream);
            }
        });

        // 1. Whitespace before ':'
        let (code, _) = http_call(addr, "GET /healthz HTTP/1.1\r\nHost : localhost\r\n\r\n");
        assert_eq!(code, 400);

        // 2. Duplicate Content-Length
        let (code, _) = http_call(
            addr,
            "PUT /v1/vault HTTP/1.1\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n",
        );
        assert_eq!(code, 400);

        // 3. Duplicate Authorization
        let (code, _) = http_call(
            addr,
            "GET /v1/vault HTTP/1.1\r\nAuthorization: Bearer a\r\nAuthorization: Bearer b\r\n\r\n",
        );
        assert_eq!(code, 400);

        // 4. Transfer-Encoding rejected with 501
        let (code, _) = http_call(
            addr,
            "PUT /v1/vault HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n",
        );
        assert_eq!(code, 501);

        handle.join().unwrap();
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn concurrent_healthz_succeeds_while_idle_socket_is_open() {
        let dir = std::env::temp_dir().join(format!("ass-sync-concurrent-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = VaultStore::new(&dir).unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = SyncServer::new(store, "secret-token".into());

        // Spawn serve() in background thread.
        let _srv_thread = thread::spawn(move || {
            let _ = server.serve(listener);
        });

        // Hold an idle unauthenticated socket open sending nothing.
        let _idle = TcpStream::connect(addr).unwrap();

        // /healthz on a second socket must respond immediately (well under 1s, not stalled for 10s!).
        let start = Instant::now();
        let (code, body) = http_call(addr, "GET /healthz HTTP/1.1\r\nHost: localhost\r\n\r\n");
        let elapsed = start.elapsed();
        assert_eq!(code, 200);
        assert!(body.contains("\"ok\":true"));
        assert!(
            elapsed < Duration::from_secs(2),
            "healthz stalled for {elapsed:?} while idle socket was open"
        );

        drop(_idle);
        let _ = fs::remove_dir_all(&dir);
    }
}
