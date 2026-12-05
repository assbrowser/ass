//! Standalone self-hosted encrypted sync server for ass.
//!
//! Usage:
//!   ASS_SYNC_TOKEN="your-secret" ass_sync_server --bind 127.0.0.1:8787 --data ./ass-vault

use ass_sync::server::SyncServer;
use ass_sync::vault::VaultStore;
use std::env;
use std::io::{Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream, ToSocketAddrs};
use std::path::PathBuf;
use std::process::ExitCode;
use std::time::Duration;

const MAX_HEALTHCHECK_RESPONSE_BYTES: u64 = 4096;

fn run_healthcheck(bind: &str) -> ExitCode {
    let addr: SocketAddr = match bind.to_socket_addrs().ok().and_then(|mut it| it.next()) {
        Some(a) => a,
        None => {
            eprintln!("ass_sync_server: invalid healthcheck address: {bind}");
            return ExitCode::FAILURE;
        }
    };
    let timeout = Duration::from_secs(3);
    let mut stream = match TcpStream::connect_timeout(&addr, timeout) {
        Ok(s) => s,
        Err(err) => {
            eprintln!("ass_sync_server: healthcheck connect failed: {err}");
            return ExitCode::FAILURE;
        }
    };
    let _ = stream.set_read_timeout(Some(timeout));
    let _ = stream.set_write_timeout(Some(timeout));
    if stream
        .write_all(b"GET /healthz HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")
        .is_err()
    {
        return ExitCode::FAILURE;
    }
    let mut resp = String::new();
    if stream
        .take(MAX_HEALTHCHECK_RESPONSE_BYTES + 1)
        .read_to_string(&mut resp)
        .is_err()
    {
        return ExitCode::FAILURE;
    }
    if resp.len() as u64 > MAX_HEALTHCHECK_RESPONSE_BYTES {
        return ExitCode::FAILURE;
    }
    let Some((head, body)) = resp.split_once("\r\n\r\n") else {
        return ExitCode::FAILURE;
    };
    let status_ok = head
        .lines()
        .next()
        .is_some_and(|line| line.starts_with("HTTP/1.1 200"));
    if status_ok && body.contains("\"ok\":true") {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}

fn main() -> ExitCode {
    let mut bind = String::from("127.0.0.1:8787");
    let mut data = PathBuf::from("./ass-vault");
    let token = env::var("ASS_SYNC_TOKEN").unwrap_or_default();
    let mut healthcheck = false;

    let mut args = env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--bind" => {
                let Some(v) = args.next() else {
                    eprintln!("ass_sync_server: missing value for --bind");
                    return ExitCode::FAILURE;
                };
                bind = v;
            }
            "--data" => {
                let Some(v) = args.next() else {
                    eprintln!("ass_sync_server: missing value for --data");
                    return ExitCode::FAILURE;
                };
                data = PathBuf::from(v);
            }
            "--token" => {
                eprintln!(
                    "ass_sync_server: --token is not accepted on the CLI; pass ASS_SYNC_TOKEN via environment variable"
                );
                return ExitCode::FAILURE;
            }
            "--healthcheck" => {
                healthcheck = true;
            }
            other => {
                eprintln!("ass_sync_server: unknown argument: {other}");
                return ExitCode::FAILURE;
            }
        }
    }

    if healthcheck {
        return run_healthcheck(&bind);
    }

    if token.len() < 16 {
        eprintln!("ass_sync_server: provide a token (>=16 chars) via ASS_SYNC_TOKEN");
        return ExitCode::FAILURE;
    }
    if token.contains('\r')
        || token.contains('\n')
        || token.contains('\0')
        || token.chars().any(char::is_whitespace)
    {
        eprintln!(
            "ass_sync_server: ASS_SYNC_TOKEN must not contain whitespace or control characters"
        );
        return ExitCode::FAILURE;
    }

    let store = match VaultStore::new(&data) {
        Ok(s) => s,
        Err(err) => {
            eprintln!("ass_sync_server: failed to open {}: {err}", data.display());
            return ExitCode::FAILURE;
        }
    };
    let listener = match TcpListener::bind(&bind) {
        Ok(l) => l,
        Err(err) => {
            eprintln!("ass_sync_server: failed to bind {bind}: {err}");
            return ExitCode::FAILURE;
        }
    };
    let actual_addr = listener
        .local_addr()
        .map(|a| a.to_string())
        .unwrap_or_else(|_| bind.clone());
    eprintln!(
        "ass_sync_server: listening on http://{actual_addr} (vault: {})",
        data.display()
    );
    let server = SyncServer::new(store, token);
    if let Err(err) = server.serve(listener) {
        eprintln!("ass_sync_server: server error: {err}");
        return ExitCode::FAILURE;
    }
    ExitCode::SUCCESS
}
