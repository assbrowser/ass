//! Multi-connection Unix domain socket MCP server (`agent.sock`, mode `0600`).
//!
//! Works directly with `target/release/ass_mcp` (newline-delimited JSON-RPC 2.0 over
//! AF_UNIX stream socket), enforcing:
//! - Mode `0600` set via `fchmodat(AT_SYMLINK_NOFOLLOW)` before `listen()`.
//! - Up to `MAX_CONNECTIONS` (16) concurrent connections.
//! - Per-connection `initialize` handshake timeout.
//! - Wake-pipe clean shutdown that joins the accept loop and active connection threads.

use crate::{AgentRuntime, BrowserBackend, PermissionScope, ToolReply, audit, protocol};
use std::ffi::{CString, c_int};
use std::fs;
use std::io::{self, Write};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{FileTypeExt, MetadataExt};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, PoisonError};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

/// Default socket filename inside `socket_dir`.
pub const FILE_NAME: &str = "agent.sock";

/// Maximum concurrent client connections served simultaneously.
pub const MAX_CONNECTIONS: usize = 16;

/// Maximum incoming JSON-RPC line size in bytes (excluding trailing `\n`).
pub const MAX_LINE: usize = 1024 * 1024;

const MAX_PATH_BYTES: usize = 103;
const BACKLOG: c_int = 8;
const ACCEPT_PAUSE: Duration = Duration::from_millis(100);
const CHUNK: usize = 8 * 1024;

static NEXT_CONNECTION_ID: AtomicU64 = AtomicU64::new(1);

/// Configuration for [`AgentServer::start`].
#[derive(Clone, Debug)]
pub struct ServerConfig {
    pub socket_dir: PathBuf,
    pub file_name: String,
    pub handshake_timeout: Duration,
    pub write_timeout: Duration,
    pub max_connections: usize,
    /// When true, `initialize` automatically enables the controller and approves the connection.
    /// Production callers should keep this `false` and require explicit user approval.
    pub auto_approve: bool,
    /// Permission scope granted when `auto_approve` is `true` (default: `FullSession`).
    pub auto_approve_scope: PermissionScope,
}

impl ServerConfig {
    pub fn new(socket_dir: impl Into<PathBuf>) -> Self {
        Self {
            socket_dir: socket_dir.into(),
            file_name: FILE_NAME.to_owned(),
            handshake_timeout: Duration::from_secs(10),
            write_timeout: Duration::from_secs(10),
            max_connections: MAX_CONNECTIONS,
            auto_approve: false,
            auto_approve_scope: PermissionScope::FullSession,
        }
    }
}

/// Errors returned when binding `agent.sock`.
#[derive(Debug)]
pub enum BindError {
    TooLong(usize),
    InUse,
    NotASocket,
    Io(io::Error),
}

impl std::fmt::Display for BindError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::TooLong(len) => {
                write!(
                    f,
                    "socket path too long ({len} bytes, max {MAX_PATH_BYTES})"
                )
            }
            Self::InUse => write!(f, "another process is listening on the socket"),
            Self::NotASocket => write!(f, "non-socket exists at the socket path"),
            Self::Io(err) => write!(f, "socket I/O error: {err}"),
        }
    }
}

impl std::error::Error for BindError {}

/// Running Unix domain socket MCP server handle.
pub struct ServerHandle<B: BrowserBackend + Send + 'static> {
    socket_path: PathBuf,
    runtime: Arc<Mutex<AgentRuntime<B>>>,
    wake_write: Option<OwnedFd>,
    accept_thread: Option<JoinHandle<()>>,
    connections: Arc<Mutex<Vec<JoinHandle<()>>>>,
}

impl<B: BrowserBackend + Send + 'static> ServerHandle<B> {
    pub fn socket_path(&self) -> &Path {
        &self.socket_path
    }

    pub fn runtime(&self) -> &Arc<Mutex<AgentRuntime<B>>> {
        &self.runtime
    }

    /// Cleanly stops accepting new connections, wakes and joins all active connections,
    /// and unlinks the socket file if it still matches our bound `(dev, ino)`.
    pub fn stop(mut self) {
        self.shutdown_inner();
    }

    fn shutdown_inner(&mut self) {
        // Closing wake_write signals POLLHUP to both accept_loop and all Lines::wait calls.
        drop(self.wake_write.take());
        if let Some(handle) = self.accept_thread.take() {
            let _ = handle.join();
        }
        let handles: Vec<JoinHandle<()>> = {
            let mut guard = self
                .connections
                .lock()
                .unwrap_or_else(PoisonError::into_inner);
            std::mem::take(&mut *guard)
        };
        for handle in handles {
            let _ = handle.join();
        }
    }
}

impl<B: BrowserBackend + Send + 'static> Drop for ServerHandle<B> {
    fn drop(&mut self) {
        self.shutdown_inner();
    }
}

/// Multi-connection `0600` Unix domain socket MCP server.
pub struct AgentServer;

impl AgentServer {
    /// Binds `<socket_dir>/<file_name>` with mode `0600` and spawns the accept loop.
    pub fn start<B: BrowserBackend + Send + 'static>(
        config: ServerConfig,
        runtime: Arc<Mutex<AgentRuntime<B>>>,
    ) -> Result<ServerHandle<B>, BindError> {
        fs::create_dir_all(&config.socket_dir).map_err(BindError::Io)?;
        let path = config.socket_dir.join(&config.file_name);
        let bytes = path.as_os_str().as_bytes();
        if bytes.len() > MAX_PATH_BYTES {
            return Err(BindError::TooLong(bytes.len()));
        }
        let c_path =
            CString::new(bytes).map_err(|_| BindError::Io(io::ErrorKind::InvalidInput.into()))?;
        clear(&path)?;

        let socket = new_socket().map_err(BindError::Io)?;
        let (wake_read, wake_write) = pipe().map_err(BindError::Io)?;
        bind_to(&socket, bytes).map_err(BindError::Io)?;
        if let Err(err) = chmod_600(&c_path) {
            let _ = fs::remove_file(&path);
            return Err(BindError::Io(err));
        }

        let metadata = match fs::symlink_metadata(&path) {
            Ok(meta) => meta,
            Err(err) => {
                let _ = fs::remove_file(&path);
                return Err(BindError::Io(err));
            }
        };
        if !metadata.file_type().is_socket() {
            return Err(BindError::NotASocket);
        }
        let identity = (metadata.dev(), metadata.ino());
        let listening = if metadata.mode() & 0o7777 != 0o600 {
            Err(io::Error::from(io::ErrorKind::PermissionDenied))
        } else {
            listen(&socket)
        };
        let listener = UnixListener::from(socket);
        if let Err(err) = listening.and_then(|()| listener.set_nonblocking(true)) {
            drop(listener);
            remove_if_unchanged(&path, identity);
            return Err(BindError::Io(err));
        }

        let wake_read = Arc::new(wake_read);
        let connections: Arc<Mutex<Vec<JoinHandle<()>>>> = Arc::new(Mutex::new(Vec::new()));
        let accept_ctx = AcceptCtx {
            listener,
            path: path.clone(),
            identity,
            wake_read,
            config,
            runtime: Arc::clone(&runtime),
            connections: Arc::clone(&connections),
        };

        let accept_thread = thread::Builder::new()
            .name("ass-agent-accept".to_owned())
            .spawn(move || accept_loop(accept_ctx))
            .map_err(|err| {
                remove_if_unchanged(&path, identity);
                BindError::Io(err)
            })?;

        Ok(ServerHandle {
            socket_path: path,
            runtime,
            wake_write: Some(wake_write),
            accept_thread: Some(accept_thread),
            connections,
        })
    }
}

struct AcceptCtx<B: BrowserBackend + Send + 'static> {
    listener: UnixListener,
    path: PathBuf,
    identity: (u64, u64),
    wake_read: Arc<OwnedFd>,
    config: ServerConfig,
    runtime: Arc<Mutex<AgentRuntime<B>>>,
    connections: Arc<Mutex<Vec<JoinHandle<()>>>>,
}

fn accept_loop<B: BrowserBackend + Send + 'static>(ctx: AcceptCtx<B>) {
    let open = Arc::new(AtomicUsize::new(0));
    loop {
        let mut fds = [
            libc::pollfd {
                fd: ctx.listener.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            },
            libc::pollfd {
                fd: ctx.wake_read.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            },
        ];
        // SAFETY: both descriptors are open for the duration of poll.
        if unsafe { libc::poll(fds.as_mut_ptr(), 2, -1) } < 0 {
            let err = io::Error::last_os_error();
            if err.kind() == io::ErrorKind::Interrupted {
                continue;
            }
            break;
        }
        if fds[1].revents != 0 {
            break;
        }
        if fds[0].revents & libc::POLLIN == 0 {
            if fds[0].revents != 0 {
                break;
            }
            continue;
        }
        match ctx.listener.accept() {
            Ok((stream, _)) => admit(stream, &open, &ctx),
            Err(err)
                if matches!(
                    err.kind(),
                    io::ErrorKind::WouldBlock
                        | io::ErrorKind::Interrupted
                        | io::ErrorKind::ConnectionAborted
                ) => {}
            Err(_) => thread::sleep(ACCEPT_PAUSE),
        }
    }
    drop(ctx.listener);
    remove_if_unchanged(&ctx.path, ctx.identity);
}

struct Slot(Arc<AtomicUsize>);

impl Drop for Slot {
    fn drop(&mut self) {
        self.0.fetch_sub(1, Ordering::AcqRel);
    }
}

fn admit<B: BrowserBackend + Send + 'static>(
    stream: UnixStream,
    open: &Arc<AtomicUsize>,
    ctx: &AcceptCtx<B>,
) {
    if !peer_same_uid(&stream) {
        return;
    }
    if open.load(Ordering::Acquire) >= ctx.config.max_connections {
        return;
    }
    if prepare(&stream, ctx.config.write_timeout).is_err() {
        return;
    }
    let agent_id = NEXT_CONNECTION_ID.fetch_add(1, Ordering::Relaxed);
    open.fetch_add(1, Ordering::AcqRel);
    let slot = Slot(Arc::clone(open));
    let runtime = Arc::clone(&ctx.runtime);
    let wake_read = Arc::clone(&ctx.wake_read);
    let handshake_timeout = ctx.config.handshake_timeout;
    let auto_approve = ctx.config.auto_approve;
    let auto_approve_scope = ctx.config.auto_approve_scope;

    if let Ok(handle) = thread::Builder::new()
        .name(format!("ass-agent-{agent_id}"))
        .spawn(move || {
            let _slot = slot;
            serve_connection(
                stream,
                agent_id,
                runtime,
                wake_read,
                handshake_timeout,
                auto_approve,
                auto_approve_scope,
            );
        })
    {
        let mut guard = ctx
            .connections
            .lock()
            .unwrap_or_else(PoisonError::into_inner);
        guard.retain(|h| !h.is_finished());
        guard.push(handle);
    }
}

fn serve_connection<B: BrowserBackend + Send + 'static>(
    stream: UnixStream,
    agent_id: u64,
    runtime: Arc<Mutex<AgentRuntime<B>>>,
    wake_read: Arc<OwnedFd>,
    handshake_timeout: Duration,
    auto_approve: bool,
    auto_approve_scope: PermissionScope,
) {
    if let Some((pid, path)) = peer_process(&stream) {
        let audit_logger = {
            let rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
            rt.audit.clone()
        };
        if let Some(audit) = &audit_logger {
            let procs = [audit::Process {
                pid,
                path: path.as_deref(),
            }];
            let _ = audit.append_connected(agent_id, &procs);
        }
    }

    let mut session = protocol::Session::default();
    let mut lines = Lines::new(
        &stream,
        &wake_read,
        Some(Instant::now() + handshake_timeout),
    );

    while let Ok(Some(line)) = lines.next() {
        let reply = match protocol::step(&mut session, &line) {
            protocol::Step::Nothing => None,
            protocol::Step::Reply(reply) => Some(reply),
            protocol::Step::Initialized { reply, .. } => {
                lines.until = None;
                if auto_approve {
                    let mut rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
                    rt.controller.set_enabled(true);
                    rt.controller
                        .approve_with_scope(agent_id, auto_approve_scope);
                }
                Some(reply)
            }
            protocol::Step::Call { id, tool } => {
                let client = session.client().unwrap_or("").to_owned();
                let result = AgentRuntime::execute_tool_shared(&runtime, agent_id, &client, &tool);
                Some(match result {
                    Ok(ToolReply::Text(value)) => protocol::ok(&id, &value),
                    Ok(ToolReply::Image { data, mime, meta }) => {
                        protocol::ok_image(&id, &data, mime, &meta)
                    }
                    Err(err) => protocol::failed(&id, &err),
                })
            }
            protocol::Step::Refused {
                reply,
                tool,
                tab,
                error,
            } => {
                let client = session.client().unwrap_or("").to_owned();
                let audit_logger = {
                    let rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
                    rt.audit.clone()
                };
                if let Some(audit) = &audit_logger {
                    let entry = audit::Entry {
                        connection: agent_id,
                        client: &client,
                        tool,
                        tab,
                        address: None,
                        element: None,
                        typed: None,
                        submit: None,
                        error: Some(error),
                    };
                    let _ = audit.append(&entry);
                }
                Some(reply)
            }
            protocol::Step::End(maybe_reply) => {
                if let Some(reply) = maybe_reply {
                    let _ = write_line(&stream, &reply);
                }
                break;
            }
        };
        if let Some(reply) = reply
            && write_line(&stream, &reply).is_err()
        {
            break;
        }
    }

    let mut rt = runtime.lock().unwrap_or_else(PoisonError::into_inner);
    rt.controller.stop_agent(agent_id);
    rt.clear_agent_snapshots(agent_id);
}

fn write_line(mut stream: &UnixStream, line: &str) -> io::Result<()> {
    let mut bytes = Vec::with_capacity(line.len() + 1);
    bytes.extend_from_slice(line.as_bytes());
    bytes.push(b'\n');
    stream.write_all(&bytes)
}

/// Buffered newline-delimited line reader bounded by `MAX_LINE`, `until`, and `wake_read`.
struct Lines<'a> {
    stream: &'a UnixStream,
    wake_read: &'a OwnedFd,
    buffer: Vec<u8>,
    start: usize,
    ended: bool,
    pub until: Option<Instant>,
}

impl<'a> Lines<'a> {
    fn new(stream: &'a UnixStream, wake_read: &'a OwnedFd, until: Option<Instant>) -> Self {
        Self {
            stream,
            wake_read,
            buffer: Vec::new(),
            start: 0,
            ended: false,
            until,
        }
    }

    fn next(&mut self) -> io::Result<Option<Vec<u8>>> {
        let mut scanned = 0;
        loop {
            let waiting = &self.buffer[self.start..];
            if let Some(at) = waiting[scanned..].iter().position(|&byte| byte == b'\n') {
                let end = self.start + scanned + at;
                let line = self.buffer[self.start..end].to_vec();
                self.start = end + 1;
                return Ok(Some(line));
            }
            if waiting.len() > MAX_LINE {
                return Err(io::ErrorKind::InvalidData.into());
            }
            if self.ended {
                return Ok(None);
            }
            scanned = waiting.len();
            if !self.wait()? {
                return Ok(None);
            }
        }
    }

    fn wait(&mut self) -> io::Result<bool> {
        loop {
            match self.recv_chunk(libc::MSG_DONTWAIT) {
                Ok(_) => return Ok(true),
                Err(err) if err.kind() == io::ErrorKind::WouldBlock => {}
                Err(err) if err.kind() == io::ErrorKind::Interrupted => continue,
                Err(err) => return Err(err),
            }

            let timeout_ms = match self.until {
                Some(until) => {
                    let left = until.saturating_duration_since(Instant::now());
                    if left.is_zero() {
                        return Err(io::ErrorKind::TimedOut.into());
                    }
                    i32::try_from(left.as_millis().max(1)).unwrap_or(i32::MAX)
                }
                None => -1,
            };

            let mut fds = [
                libc::pollfd {
                    fd: self.stream.as_raw_fd(),
                    events: libc::POLLIN,
                    revents: 0,
                },
                libc::pollfd {
                    fd: self.wake_read.as_raw_fd(),
                    events: libc::POLLIN,
                    revents: 0,
                },
            ];
            // SAFETY: both descriptors are open for the duration of poll.
            let ready = unsafe { libc::poll(fds.as_mut_ptr(), 2, timeout_ms) };
            if ready < 0 {
                let err = io::Error::last_os_error();
                if err.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(err);
            }
            if ready == 0 {
                return Err(io::ErrorKind::TimedOut.into());
            }
            if fds[1].revents != 0 {
                return Ok(false);
            }
            if fds[0].revents != 0 {
                match self.recv_chunk(libc::MSG_DONTWAIT) {
                    Ok(_) => return Ok(true),
                    Err(err) if err.kind() == io::ErrorKind::WouldBlock => continue,
                    Err(err) if err.kind() == io::ErrorKind::Interrupted => continue,
                    Err(err) => return Err(err),
                }
            }
        }
    }

    fn recv_chunk(&mut self, flags: c_int) -> io::Result<usize> {
        if self.start > 0 {
            self.buffer.drain(..self.start);
            self.start = 0;
        }
        let mut chunk = [0_u8; CHUNK];
        let want = (MAX_LINE + 1 - self.buffer.len()).min(CHUNK);
        // SAFETY: stream fd is valid and chunk has `want` writable bytes.
        let got = unsafe {
            libc::recv(
                self.stream.as_raw_fd(),
                chunk.as_mut_ptr().cast::<libc::c_void>(),
                want,
                flags,
            )
        };
        let Ok(got) = usize::try_from(got) else {
            return Err(io::Error::last_os_error());
        };
        self.buffer.extend_from_slice(&chunk[..got]);
        self.ended |= got == 0;
        Ok(got)
    }
}

fn clear(path: &Path) -> Result<(), BindError> {
    match fs::symlink_metadata(path) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(err) => Err(BindError::Io(err)),
        Ok(meta) if !meta.file_type().is_socket() => Err(BindError::NotASocket),
        Ok(_) => match UnixStream::connect(path) {
            Ok(_) => Err(BindError::InUse),
            Err(err) if err.kind() == io::ErrorKind::ConnectionRefused => {
                match fs::remove_file(path) {
                    Err(e) if e.kind() != io::ErrorKind::NotFound => Err(BindError::Io(e)),
                    _ => Ok(()),
                }
            }
            Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
            Err(err) => Err(BindError::Io(err)),
        },
    }
}

fn socket_at(path: &Path) -> Option<(u64, u64)> {
    let meta = fs::symlink_metadata(path).ok()?;
    meta.file_type()
        .is_socket()
        .then(|| (meta.dev(), meta.ino()))
}

fn remove_if_unchanged(path: &Path, identity: (u64, u64)) {
    if socket_at(path) == Some(identity) {
        let _ = fs::remove_file(path);
    }
}

fn cloexec(fd: &OwnedFd) -> io::Result<()> {
    // SAFETY: descriptor is valid for fcntl.
    let flags = unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_GETFD) };
    // SAFETY: descriptor is valid for fcntl.
    if flags == -1
        || unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_SETFD, flags | libc::FD_CLOEXEC) } == -1
    {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn new_socket() -> io::Result<OwnedFd> {
    // SAFETY: creates an AF_UNIX socket descriptor.
    let fd = unsafe { libc::socket(libc::AF_UNIX, libc::SOCK_STREAM, 0) };
    if fd == -1 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: fd was just returned by socket().
    let socket = unsafe { OwnedFd::from_raw_fd(fd) };
    cloexec(&socket)?;
    Ok(socket)
}

fn pipe() -> io::Result<(OwnedFd, OwnedFd)> {
    let mut fds: [c_int; 2] = [-1, -1];
    // SAFETY: fds has space for two c_ints.
    if unsafe { libc::pipe(fds.as_mut_ptr()) } != 0 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: pipe() initialized both fds.
    let (read, write) = unsafe { (OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])) };
    cloexec(&read)?;
    cloexec(&write)?;
    Ok((read, write))
}

fn bind_to(socket: &OwnedFd, path: &[u8]) -> io::Result<()> {
    // SAFETY: zeroed sockaddr_un is valid.
    let mut address: libc::sockaddr_un = unsafe { std::mem::zeroed() };
    address.sun_family = libc::AF_UNIX as libc::sa_family_t;
    for (slot, byte) in address.sun_path.iter_mut().zip(path) {
        *slot = *byte as libc::c_char;
    }
    let length = std::mem::offset_of!(libc::sockaddr_un, sun_path) + path.len() + 1;
    #[cfg(any(
        target_os = "macos",
        target_os = "freebsd",
        target_os = "openbsd",
        target_os = "netbsd",
        target_os = "dragonfly"
    ))]
    {
        address.sun_len = length as u8;
    }
    // SAFETY: socket is valid and address outlives bind().
    let done = unsafe {
        libc::bind(
            socket.as_raw_fd(),
            (&raw const address).cast::<libc::sockaddr>(),
            length as libc::socklen_t,
        )
    };
    if done != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn chmod_600(path: &CString) -> io::Result<()> {
    // SAFETY: path is NUL-terminated for fchmodat.
    let done = unsafe {
        libc::fchmodat(
            libc::AT_FDCWD,
            path.as_ptr(),
            0o600,
            libc::AT_SYMLINK_NOFOLLOW,
        )
    };
    if done != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn listen(socket: &OwnedFd) -> io::Result<()> {
    // SAFETY: socket is bound and open.
    if unsafe { libc::listen(socket.as_raw_fd(), BACKLOG) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn prepare(stream: &UnixStream, write_timeout: Duration) -> io::Result<()> {
    stream.set_nonblocking(false)?;
    stream.set_write_timeout(Some(write_timeout))?;
    #[cfg(any(
        target_os = "macos",
        target_os = "freebsd",
        target_os = "openbsd",
        target_os = "netbsd",
        target_os = "dragonfly"
    ))]
    {
        let on: c_int = 1;
        // SAFETY: stream fd is valid and `on` outlives setsockopt.
        let done = unsafe {
            libc::setsockopt(
                stream.as_raw_fd(),
                libc::SOL_SOCKET,
                libc::SO_NOSIGPIPE,
                (&raw const on).cast::<libc::c_void>(),
                std::mem::size_of::<c_int>() as libc::socklen_t,
            )
        };
        if done != 0 {
            return Err(io::Error::last_os_error());
        }
    }
    Ok(())
}

#[cfg(any(
    target_os = "macos",
    target_os = "freebsd",
    target_os = "openbsd",
    target_os = "netbsd",
    target_os = "dragonfly"
))]
fn peer_same_uid(stream: &UnixStream) -> bool {
    let mut euid: libc::uid_t = 0;
    let mut egid: libc::gid_t = 0;
    // SAFETY: stream fd is valid and euid/egid outlive getpeereid.
    let rc = unsafe { libc::getpeereid(stream.as_raw_fd(), &raw mut euid, &raw mut egid) };
    if rc != 0 {
        return false;
    }
    // SAFETY: geteuid() has no preconditions and always succeeds.
    let my_euid = unsafe { libc::geteuid() };
    euid == my_euid
}

#[cfg(target_os = "linux")]
fn peer_same_uid(stream: &UnixStream) -> bool {
    let mut cred = libc::ucred {
        pid: 0,
        uid: 0,
        gid: 0,
    };
    let mut len = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
    // SAFETY: stream fd is valid and cred/len outlive getsockopt.
    let rc = unsafe {
        libc::getsockopt(
            stream.as_raw_fd(),
            libc::SOL_SOCKET,
            libc::SO_PEERCRED,
            (&raw mut cred).cast::<libc::c_void>(),
            &raw mut len,
        )
    };
    if rc != 0 || len as usize != std::mem::size_of::<libc::ucred>() {
        return false;
    }
    // SAFETY: geteuid() always succeeds.
    let my_euid = unsafe { libc::geteuid() };
    cred.uid == my_euid
}

#[cfg(not(any(
    target_os = "macos",
    target_os = "freebsd",
    target_os = "openbsd",
    target_os = "netbsd",
    target_os = "dragonfly",
    target_os = "linux"
)))]
fn peer_same_uid(_stream: &UnixStream) -> bool {
    false
}

#[cfg(target_os = "macos")]
fn peer_process(stream: &UnixStream) -> Option<(i32, Option<String>)> {
    let mut pid: libc::pid_t = 0;
    let mut size = std::mem::size_of::<libc::pid_t>() as libc::socklen_t;
    // SAFETY: stream fd is valid and pid/size outlive getsockopt.
    let done = unsafe {
        libc::getsockopt(
            stream.as_raw_fd(),
            libc::SOL_LOCAL,
            libc::LOCAL_PEERPID,
            (&raw mut pid).cast::<libc::c_void>(),
            &raw mut size,
        )
    };
    if done != 0 || size as usize != std::mem::size_of::<libc::pid_t>() || pid <= 0 {
        return None;
    }
    let mut buffer = vec![0_u8; libc::PROC_PIDPATHINFO_MAXSIZE as usize];
    // SAFETY: buffer has capacity PROC_PIDPATHINFO_MAXSIZE.
    let len = unsafe {
        libc::proc_pidpath(
            pid,
            buffer.as_mut_ptr().cast::<libc::c_void>(),
            buffer.len() as u32,
        )
    };
    let path = usize::try_from(len)
        .ok()
        .filter(|&n| n > 0 && n <= buffer.len())
        .map(|n| {
            buffer.truncate(n);
            String::from_utf8_lossy(&buffer).into_owned()
        });
    Some((pid, path))
}

#[cfg(not(target_os = "macos"))]
fn peer_process(_stream: &UnixStream) -> Option<(i32, Option<String>)> {
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{
        ActionElement, ClickOutcome, ConsoleEntry, NetworkEntry, SnapshotData, TabInfo,
        TypeOutcome, WaitOutcome, audit, snapshot,
    };
    use serde_json::{Value, json};
    use std::collections::HashMap;
    use std::io::{BufRead, BufReader};
    use std::net::Shutdown;
    use std::process::{Command, Stdio};
    use std::sync::atomic::AtomicU32;

    static SCRATCH_ID: AtomicU32 = AtomicU32::new(0);

    struct Scratch(PathBuf);

    impl Scratch {
        fn new() -> Self {
            let id = SCRATCH_ID.fetch_add(1, Ordering::Relaxed);
            // Keep path short for macOS 103-byte sun_path limit.
            let path = PathBuf::from(format!("/tmp/ass-ag-{}-{id}", std::process::id()));
            let _ = fs::remove_dir_all(&path);
            fs::create_dir_all(&path).unwrap();
            Self(path)
        }
    }

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[derive(Default)]
    struct LoopbackBackend {
        next: u32,
        tabs: HashMap<u32, TabInfo>,
        inputs: HashMap<(u32, i32), String>,
        clicks: Vec<(u32, i32)>,
    }

    impl BrowserBackend for LoopbackBackend {
        fn open_tab(&mut self, _agent_id: u64, url: &str) -> Result<u32, String> {
            self.next += 1;
            let id = self.next;
            self.tabs.insert(
                id,
                TabInfo {
                    id,
                    address: url.to_owned(),
                    title: "Example Page".to_owned(),
                    loading: false,
                    seen_on_screen: true,
                },
            );
            Ok(id)
        }

        fn navigate(&mut self, _agent_id: u64, tab_id: u32, url: &str) -> Result<(), String> {
            self.tabs
                .get_mut(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?
                .address = url.to_owned();
            Ok(())
        }

        fn wait_settled(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            _seconds: f64,
        ) -> Result<WaitOutcome, String> {
            let tab = self
                .tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            Ok(WaitOutcome {
                loading: tab.loading,
            })
        }

        fn list_tabs(&self, _agent_id: u64) -> Vec<TabInfo> {
            self.tabs.values().cloned().collect()
        }

        fn close_tab(&mut self, _agent_id: u64, tab_id: u32) -> Result<(), String> {
            self.tabs
                .remove(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            Ok(())
        }

        fn read_text(&mut self, _agent_id: u64, tab_id: u32) -> Result<String, String> {
            let tab = self
                .tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            Ok(format!("Body for {}", tab.address))
        }

        fn snapshot(&mut self, _agent_id: u64, tab_id: u32) -> Result<SnapshotData, String> {
            let tab = self
                .tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            let ax = json!({
                "nodes": [
                    { "nodeId": "1", "role": { "value": "RootWebArea" }, "childIds": ["2", "3", "4"] },
                    { "nodeId": "2", "role": { "value": "textbox" }, "name": { "value": "Query" }, "backendDOMNodeId": 10 },
                    { "nodeId": "3", "role": { "value": "textbox" }, "name": { "value": "Secret" }, "value": { "value": "topsecret" }, "backendDOMNodeId": 11 },
                    { "nodeId": "4", "role": { "value": "button" }, "name": { "value": "Submit" }, "backendDOMNodeId": 12 }
                ]
            });
            let tree = snapshot::Tree::parse(&ax);
            let mut kinds = HashMap::new();
            kinds.insert(10, snapshot::Field::Plain);
            kinds.insert(11, snapshot::Field::Password);
            kinds.insert(12, snapshot::Field::Plain);
            Ok(SnapshotData::from_tree(
                &tab.address,
                &tab.title,
                &tree,
                &kinds,
            ))
        }

        fn capture_screenshot_jpeg(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            _quality: u8,
        ) -> Result<String, String> {
            self.tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            Ok("/9j/4AAQSkZJRg==".to_owned())
        }

        fn click(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            element_ref: i32,
        ) -> Result<ClickOutcome, String> {
            self.tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            self.clicks.push((tab_id, element_ref));
            Ok(ClickOutcome {
                loading: false,
                refused_new_tab: false,
                element: Some(ActionElement {
                    role: "button".to_owned(),
                    name: "Submit".to_owned(),
                }),
            })
        }

        fn type_text(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
            element_ref: i32,
            text: &str,
            _submit: bool,
        ) -> Result<TypeOutcome, String> {
            self.tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            self.inputs.insert((tab_id, element_ref), text.to_owned());
            Ok(TypeOutcome {
                loading: false,
                element: Some(ActionElement {
                    role: "textbox".to_owned(),
                    name: "Query".to_owned(),
                }),
            })
        }

        fn read_console(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
        ) -> Result<Vec<ConsoleEntry>, String> {
            let tab = self
                .tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            Ok(vec![ConsoleEntry {
                level: "warn".to_owned(),
                message: "Retry with Bearer secret-console-token".to_owned(),
                source: Some(format!("{}?token=console-query-secret&v=1", tab.address)),
                line: Some(9),
                timestamp_ms: 1_700_000_000,
            }])
        }

        fn read_network(
            &mut self,
            _agent_id: u64,
            tab_id: u32,
        ) -> Result<Vec<NetworkEntry>, String> {
            self.tabs
                .get(&tab_id)
                .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
            Ok(vec![NetworkEntry {
                method: "GET".to_owned(),
                url: "https://api.example.com/data?page=1&api_key=net-secret-key".to_owned(),
                status: 200,
                duration_ms: 17,
                resource_type: Some("fetch".to_owned()),
                headers: vec![
                    (
                        "Authorization".to_owned(),
                        "Bearer net-auth-secret".to_owned(),
                    ),
                    ("Cookie".to_owned(), "sid=net-cookie-secret".to_owned()),
                    ("Content-Type".to_owned(), "application/json".to_owned()),
                ],
            }])
        }
    }

    fn send_rpc(writer: &mut UnixStream, reader: &mut BufReader<UnixStream>, msg: Value) -> Value {
        let mut line = msg.to_string();
        line.push('\n');
        writer.write_all(line.as_bytes()).unwrap();
        writer.flush().unwrap();
        let mut resp = String::new();
        let n = reader.read_line(&mut resp).unwrap();
        assert!(n > 0, "unexpected EOF waiting for reply");
        serde_json::from_str(resp.trim_end()).unwrap()
    }

    #[test]
    fn live_unix_socket_loopback_mcp_end_to_end() {
        let dir = Scratch::new();
        let audit_logger = audit::AuditLogger::new(&dir.0);
        let runtime = Arc::new(Mutex::new(
            AgentRuntime::new(LoopbackBackend::default()).with_audit(audit_logger.clone()),
        ));

        let mut cfg = ServerConfig::new(&dir.0);
        cfg.auto_approve = true;
        let server = AgentServer::start(cfg, Arc::clone(&runtime)).unwrap();

        // Socket must be 0600 on Unix.
        let sock_meta = fs::symlink_metadata(server.socket_path()).unwrap();
        assert_eq!(sock_meta.mode() & 0o777, 0o600);

        let mut writer = UnixStream::connect(server.socket_path()).unwrap();
        let mut reader = BufReader::new(writer.try_clone().unwrap());

        // 1. initialize
        let init_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {},
                    "clientInfo": { "name": "LoopbackTest", "version": "1.0" }
                }
            }),
        );
        assert_eq!(init_resp["result"]["protocolVersion"], "2025-11-25");

        // 2. tools/list (all 30 tools)
        let list_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({ "jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {} }),
        );
        assert_eq!(list_resp["result"]["tools"].as_array().unwrap().len(), 30);

        // 3. tab_open
        let open_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "tab_open", "arguments": { "address": "https://example.com" } }
            }),
        );
        assert_eq!(open_resp["result"]["isError"], false);
        let opened_json: Value =
            serde_json::from_str(open_resp["result"]["content"][0]["text"].as_str().unwrap())
                .unwrap();
        let tab_id = opened_json["id"].as_u64().unwrap() as u32;
        assert_eq!(tab_id, 1);

        // 4. tab_snapshot
        let snap_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "tools/call",
                "params": { "name": "tab_snapshot", "arguments": { "id": tab_id } }
            }),
        );
        assert_eq!(snap_resp["result"]["isError"], false);
        let snap_json: Value =
            serde_json::from_str(snap_resp["result"]["content"][0]["text"].as_str().unwrap())
                .unwrap();
        let snap_text = snap_json["snapshot"].as_str().unwrap();
        assert!(snap_text.contains("[ref=10]"));
        assert!(snap_text.contains("[the person fills this]"));
        assert!(!snap_text.contains("topsecret"));

        // 5. tab_screenshot (MCP image block)
        let shot_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": { "name": "tab_screenshot", "arguments": { "id": tab_id, "quality": 90 } }
            }),
        );
        assert_eq!(shot_resp["result"]["isError"], false);
        assert_eq!(shot_resp["result"]["content"][0]["type"], "image");
        assert_eq!(shot_resp["result"]["content"][0]["mimeType"], "image/jpeg");
        assert_eq!(
            shot_resp["result"]["content"][0]["data"],
            "/9j/4AAQSkZJRg=="
        );

        // 6. tab_click
        let click_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 6,
                "method": "tools/call",
                "params": { "name": "tab_click", "arguments": { "id": tab_id, "ref": 12 } }
            }),
        );
        assert_eq!(click_resp["result"]["isError"], false);

        // 7. tab_type (plain succeeds, password ref=11 refused)
        let secret_typing = "super-secret-query-text";
        let type_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 7,
                "method": "tools/call",
                "params": {
                    "name": "tab_type",
                    "arguments": { "id": tab_id, "ref": 10, "text": secret_typing, "submit": true }
                }
            }),
        );
        assert_eq!(type_resp["result"]["isError"], false);
        let type_json: Value =
            serde_json::from_str(type_resp["result"]["content"][0]["text"].as_str().unwrap())
                .unwrap();
        assert_eq!(type_json["typed"], secret_typing.chars().count());

        let pw_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 8,
                "method": "tools/call",
                "params": {
                    "name": "tab_type",
                    "arguments": { "id": tab_id, "ref": 11, "text": "hunter2" }
                }
            }),
        );
        assert_eq!(pw_resp["result"]["isError"], true);
        assert_eq!(pw_resp["result"]["content"][0]["text"], protocol::PASSWORD);

        // 8. Human clicks "Take over" -> subsequent access to tab 1 is refused.
        {
            let mut rt = runtime.lock().unwrap();
            rt.controller.take_over_tab(tab_id);
        }
        let takeover_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 9,
                "method": "tools/call",
                "params": { "name": "tab_read", "arguments": { "id": tab_id } }
            }),
        );
        assert_eq!(takeover_resp["result"]["isError"], true);
        assert_eq!(
            takeover_resp["result"]["content"][0]["text"],
            protocol::TAKEN_OVER
        );

        // 9. Human clicks "Stop agent" -> all subsequent calls fail immediately.
        {
            let mut rt = runtime.lock().unwrap();
            for id in rt.controller.approved_ids() {
                rt.controller.stop_agent(id);
            }
        }
        let stopped_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 10,
                "method": "tools/call",
                "params": { "name": "tab_list", "arguments": {} }
            }),
        );
        assert_eq!(stopped_resp["result"]["isError"], true);
        assert_eq!(
            stopped_resp["result"]["content"][0]["text"],
            protocol::NOT_ALLOWED
        );

        let _ = writer.shutdown(Shutdown::Both);
        drop(reader);
        drop(writer);
        server.stop();

        // Socket file should be cleanly removed after stop().
        assert!(!dir.0.join(FILE_NAME).exists());

        // 10. Verify JSONL audit log: mode 0600, valid JSONL, typed text never logged.
        let log_path = audit_logger.path();
        let log_meta = fs::symlink_metadata(&log_path).unwrap();
        assert_eq!(log_meta.mode() & 0o777, 0o600);
        let raw_log = fs::read_to_string(&log_path).unwrap();
        assert!(!raw_log.contains(secret_typing));
        assert!(!raw_log.contains("hunter2"));
        let records: Vec<Value> = raw_log
            .lines()
            .map(|l| serde_json::from_str(l).unwrap())
            .collect();
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_open" && r["ok"] == true)
        );
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_snapshot" && r["ok"] == true)
        );
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_screenshot" && r["ok"] == true)
        );
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_click" && r["ok"] == true)
        );
        assert!(records.iter().any(|r| {
            r["tool"] == "tab_type"
                && r["ok"] == true
                && r["typed"] == secret_typing.chars().count()
                && r["submit"] == true
        }));
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_type" && r["ok"] == false)
        );
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_read" && r["ok"] == false)
        );
        assert!(
            records
                .iter()
                .any(|r| r["tool"] == "tab_list" && r["ok"] == false)
        );
    }

    #[test]
    fn enforces_max_connections_and_handshake_timeout() {
        let dir = Scratch::new();
        let runtime = Arc::new(Mutex::new(AgentRuntime::new(LoopbackBackend::default())));
        let mut cfg = ServerConfig::new(&dir.0);
        cfg.handshake_timeout = Duration::from_millis(80);
        cfg.max_connections = 16;
        let server = AgentServer::start(cfg, runtime).unwrap();

        // Handshake timeout disconnects an idle client that never sends initialize.
        let mut idle = UnixStream::connect(server.socket_path()).unwrap();
        idle.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        let mut buf = [0u8; 64];
        let n = std::io::Read::read(&mut idle, &mut buf).unwrap();
        assert_eq!(n, 0, "expected server to close idle pre-init client");
        drop(idle);

        // Up to 16 concurrent connections accepted; 17th is closed immediately.
        let mut conns = Vec::new();
        for i in 0..16 {
            let mut s = UnixStream::connect(server.socket_path()).unwrap();
            let init = json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-11-25",
                    "clientInfo": { "name": format!("Client{i}") }
                }
            });
            let mut r = BufReader::new(s.try_clone().unwrap());
            let resp = send_rpc(&mut s, &mut r, init);
            assert_eq!(resp["result"]["protocolVersion"], "2025-11-25");
            conns.push((s, r));
        }

        let mut extra = UnixStream::connect(server.socket_path()).unwrap();
        extra
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();
        let n = std::io::Read::read(&mut extra, &mut buf).unwrap();
        assert_eq!(n, 0, "expected 17th connection to be closed");

        drop(extra);
        drop(conns);
        server.stop();
    }

    #[test]
    fn supports_remaining_tools_200k_read_and_ass_mcp_bridge() {
        let dir = Scratch::new();
        let audit_logger = audit::AuditLogger::new(&dir.0);
        let runtime = Arc::new(Mutex::new(
            AgentRuntime::new(LoopbackBackend::default()).with_audit(audit_logger),
        ));
        let mut cfg = ServerConfig::new(&dir.0);
        cfg.auto_approve = true;
        let server = AgentServer::start(cfg, runtime).unwrap();

        // Direct loopback check for ping, tab_wait, tab_navigate, tab_read (long text), tab_close.
        let mut writer = UnixStream::connect(server.socket_path()).unwrap();
        let mut reader = BufReader::new(writer.try_clone().unwrap());

        let _ = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2024-11-05",
                    "clientInfo": { "name": "FullToolCheck" }
                }
            }),
        );

        let ping = send_rpc(
            &mut writer,
            &mut reader,
            json!({ "jsonrpc": "2.0", "id": 2, "method": "ping", "params": {} }),
        );
        assert_eq!(ping["result"], json!({}));

        let opened = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "tab_open", "arguments": { "address": "https://example.com" } }
            }),
        );
        let tab_id: u32 =
            serde_json::from_str::<Value>(opened["result"]["content"][0]["text"].as_str().unwrap())
                .unwrap()["id"]
                .as_u64()
                .unwrap() as u32;

        let waited = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "tools/call",
                "params": { "name": "tab_wait", "arguments": { "id": tab_id, "seconds": 0.5 } }
            }),
        );
        assert_eq!(waited["result"]["isError"], false);

        // Take snapshot, then navigate -> old snapshot refs must be invalidated.
        let _ = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": { "name": "tab_snapshot", "arguments": { "id": tab_id } }
            }),
        );
        let nav = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 6,
                "method": "tools/call",
                "params": { "name": "tab_navigate", "arguments": { "id": tab_id, "address": "https://example.org/next" } }
            }),
        );
        assert_eq!(nav["result"]["isError"], false);

        let stale_click = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 7,
                "method": "tools/call",
                "params": { "name": "tab_click", "arguments": { "id": tab_id, "ref": 12 } }
            }),
        );
        assert_eq!(stale_click["result"]["isError"], true);
        assert_eq!(
            stale_click["result"]["content"][0]["text"],
            protocol::NO_ELEMENT
        );

        let read_max = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 8,
                "method": "tools/call",
                "params": { "name": "tab_read", "arguments": { "id": tab_id, "max": 200_000 } }
            }),
        );
        assert_eq!(read_max["result"]["isError"], false);

        let closed = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 9,
                "method": "tools/call",
                "params": { "name": "tab_close", "arguments": { "id": tab_id } }
            }),
        );
        assert_eq!(closed["result"]["isError"], false);

        let _ = writer.shutdown(Shutdown::Both);
        drop(reader);
        drop(writer);

        // If the repo's `target/release/ass_mcp` bridge binary is present, verify end-to-end stdio bridge.
        let bridge = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../target/release/ass_mcp");
        if bridge.is_file() {
            let mut child = Command::new(&bridge)
                .arg("--socket")
                .arg(server.socket_path())
                .stdin(Stdio::piped())
                .stdout(Stdio::piped())
                .stderr(Stdio::piped())
                .spawn()
                .unwrap();

            {
                let mut stdin = child.stdin.take().unwrap();
                let msgs = [
                    json!({
                        "jsonrpc": "2.0",
                        "id": 1,
                        "method": "initialize",
                        "params": {
                            "protocolVersion": "2025-11-25",
                            "clientInfo": { "name": "ass_mcp_e2e" }
                        }
                    }),
                    json!({ "jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {} }),
                    json!({
                        "jsonrpc": "2.0",
                        "id": 3,
                        "method": "tools/call",
                        "params": { "name": "tab_list", "arguments": {} }
                    }),
                ];
                for m in msgs {
                    let mut line = m.to_string();
                    line.push('\n');
                    stdin.write_all(line.as_bytes()).unwrap();
                }
                stdin.flush().unwrap();
            }

            let out = child.wait_with_output().unwrap();
            assert!(
                out.status.success(),
                "ass_mcp exited {}: {}",
                out.status,
                String::from_utf8_lossy(&out.stderr)
            );
            let stdout = String::from_utf8(out.stdout).unwrap();
            let lines: Vec<Value> = stdout
                .lines()
                .map(|l| serde_json::from_str(l).unwrap())
                .collect();
            assert_eq!(lines.len(), 3);
            assert_eq!(lines[0]["result"]["protocolVersion"], "2025-11-25");
            assert_eq!(lines[1]["result"]["tools"].as_array().unwrap().len(), 30);
            assert_eq!(lines[2]["result"]["isError"], false);
        }

        server.stop();
    }

    #[test]
    fn live_unix_socket_enforces_localhost_scope_and_devtools_secret_stripping() {
        let dir = Scratch::new();
        let runtime = Arc::new(Mutex::new(AgentRuntime::new(LoopbackBackend::default())));
        let mut cfg = ServerConfig::new(&dir.0);
        cfg.auto_approve = true;
        cfg.auto_approve_scope = PermissionScope::LocalhostOnly;
        let server = AgentServer::start(cfg, runtime).unwrap();

        let mut writer = UnixStream::connect(server.socket_path()).unwrap();
        let mut reader = BufReader::new(writer.try_clone().unwrap());

        let _ = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-11-25",
                    "clientInfo": { "name": "ScopedDevToolsTest" }
                }
            }),
        );

        // External origin blocked under LocalhostOnly.
        let blocked = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": { "name": "tab_open", "arguments": { "address": "https://example.com/" } }
            }),
        );
        assert_eq!(blocked["result"]["isError"], true);
        assert_eq!(
            blocked["result"]["content"][0]["text"],
            protocol::SCOPE_DENIED
        );

        // Loopback origin succeeds.
        let opened = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "tab_open", "arguments": { "address": "http://127.0.0.1:3000/app" } }
            }),
        );
        assert_eq!(opened["result"]["isError"], false);
        let tab_id =
            serde_json::from_str::<Value>(opened["result"]["content"][0]["text"].as_str().unwrap())
                .unwrap()["id"]
                .as_u64()
                .unwrap() as u32;

        // tab_console strips Bearer & query token secrets.
        let console_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "tools/call",
                "params": { "name": "tab_console", "arguments": { "id": tab_id, "level": "warn", "limit": 10 } }
            }),
        );
        assert_eq!(console_resp["result"]["isError"], false);
        let console_text = console_resp["result"]["content"][0]["text"]
            .as_str()
            .unwrap();
        assert!(!console_text.contains("secret-console-token"));
        assert!(!console_text.contains("console-query-secret"));
        assert!(console_text.contains("[redacted]"));

        // tab_network strips Authorization, Cookie, and api_key query secret.
        let net_resp = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": { "name": "tab_network", "arguments": { "id": tab_id, "limit": 10 } }
            }),
        );
        assert_eq!(net_resp["result"]["isError"], false);
        let net_text = net_resp["result"]["content"][0]["text"].as_str().unwrap();
        assert!(!net_text.contains("net-auth-secret"));
        assert!(!net_text.contains("net-cookie-secret"));
        assert!(!net_text.contains("net-secret-key"));
        assert!(net_text.contains("application/json"));
        assert!(net_text.contains("page=1"));

        let _ = writer.shutdown(Shutdown::Both);
        drop(reader);
        drop(writer);
        server.stop();
    }

    #[test]
    fn instant_revocation_not_blocked_during_250ms_wait_and_read() {
        use std::sync::mpsc;

        struct BlockingBackend {
            tabs: HashMap<u32, TabInfo>,
            entered_tx: mpsc::Sender<&'static str>,
            block_duration: Duration,
        }

        impl BrowserBackend for BlockingBackend {
            fn open_tab(&mut self, _agent_id: u64, url: &str) -> Result<u32, String> {
                let id = (self.tabs.len() as u32) + 1;
                self.tabs.insert(
                    id,
                    TabInfo {
                        id,
                        address: url.to_owned(),
                        title: "Blocking".to_owned(),
                        loading: false,
                        seen_on_screen: true,
                    },
                );
                Ok(id)
            }
            fn navigate(&mut self, _agent_id: u64, tab_id: u32, url: &str) -> Result<(), String> {
                self.tabs
                    .get_mut(&tab_id)
                    .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?
                    .address = url.to_owned();
                Ok(())
            }
            fn wait_settled(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _seconds: f64,
            ) -> Result<WaitOutcome, String> {
                let _ = self.entered_tx.send("wait");
                thread::sleep(self.block_duration);
                Ok(WaitOutcome { loading: false })
            }
            fn list_tabs(&self, _agent_id: u64) -> Vec<TabInfo> {
                self.tabs.values().cloned().collect()
            }
            fn close_tab(&mut self, _agent_id: u64, tab_id: u32) -> Result<(), String> {
                self.tabs
                    .remove(&tab_id)
                    .ok_or_else(|| protocol::NO_SUCH_TAB.to_owned())?;
                Ok(())
            }
            fn read_text(&mut self, _agent_id: u64, _tab_id: u32) -> Result<String, String> {
                let _ = self.entered_tx.send("read");
                thread::sleep(self.block_duration);
                Ok("SENSITIVE_PAGE_TEXT_MUST_NOT_LEAK".to_owned())
            }
            fn snapshot(&mut self, _agent_id: u64, _tab_id: u32) -> Result<SnapshotData, String> {
                Ok(SnapshotData::default())
            }
            fn capture_screenshot_jpeg(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _quality: u8,
            ) -> Result<String, String> {
                Ok("AAAA".to_owned())
            }
            fn click(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _element_ref: i32,
            ) -> Result<ClickOutcome, String> {
                Ok(ClickOutcome::default())
            }
            fn type_text(
                &mut self,
                _agent_id: u64,
                _tab_id: u32,
                _element_ref: i32,
                _text: &str,
                _submit: bool,
            ) -> Result<TypeOutcome, String> {
                Ok(TypeOutcome::default())
            }
        }

        let dir = Scratch::new();
        let (entered_tx, entered_rx) = mpsc::channel();
        let backend = BlockingBackend {
            tabs: HashMap::new(),
            entered_tx,
            block_duration: Duration::from_millis(250),
        };
        let runtime = Arc::new(Mutex::new(AgentRuntime::new(backend)));
        let mut cfg = ServerConfig::new(&dir.0);
        cfg.auto_approve = true;
        let server = AgentServer::start(cfg, Arc::clone(&runtime)).unwrap();

        let mut writer = UnixStream::connect(server.socket_path()).unwrap();
        let mut reader = BufReader::new(writer.try_clone().unwrap());

        let _ = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-11-25",
                    "clientInfo": { "name": "RevocationTest" }
                }
            }),
        );
        // Open tab 1 (for tab_wait + take_over_tab) and tab 2 (for tab_read + stop_agent).
        let _ = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": { "name": "tab_open", "arguments": { "address": "https://example.com/1" } }
            }),
        );
        let _ = send_rpc(
            &mut writer,
            &mut reader,
            json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "tab_open", "arguments": { "address": "https://example.com/2" } }
            }),
        );

        // 1. Blocking 250ms tab_wait on tab 1 while host executes take_over_tab(1) immediately.
        let mut w1 = writer.try_clone().unwrap();
        let mut r1 = BufReader::new(writer.try_clone().unwrap());
        let wait_client = thread::spawn(move || {
            send_rpc(
                &mut w1,
                &mut r1,
                json!({
                    "jsonrpc": "2.0",
                    "id": 4,
                    "method": "tools/call",
                    "params": { "name": "tab_wait", "arguments": { "id": 1, "seconds": 5.0 } }
                }),
            )
        });
        assert_eq!(
            entered_rx.recv_timeout(Duration::from_secs(2)).unwrap(),
            "wait"
        );
        let t0 = Instant::now();
        {
            let mut rt = server
                .runtime()
                .try_lock()
                .expect("runtime lock must not be held during blocking wait_settled");
            rt.controller.take_over_tab(1);
        }
        let takeover_elapsed = t0.elapsed();
        assert!(
            takeover_elapsed < Duration::from_millis(20),
            "take_over_tab took too long: {takeover_elapsed:?}"
        );
        let wait_resp = wait_client.join().unwrap();
        assert_eq!(wait_resp["result"]["isError"], true);
        assert_eq!(
            wait_resp["result"]["content"][0]["text"],
            protocol::TAKEN_OVER
        );

        // 2. Blocking 250ms tab_read on tab 2 while host executes stop_agent() immediately.
        let mut w2 = writer.try_clone().unwrap();
        let mut r2 = BufReader::new(writer.try_clone().unwrap());
        let read_client = thread::spawn(move || {
            send_rpc(
                &mut w2,
                &mut r2,
                json!({
                    "jsonrpc": "2.0",
                    "id": 5,
                    "method": "tools/call",
                    "params": { "name": "tab_read", "arguments": { "id": 2 } }
                }),
            )
        });
        assert_eq!(
            entered_rx.recv_timeout(Duration::from_secs(2)).unwrap(),
            "read"
        );
        let t1 = Instant::now();
        {
            let mut rt = server
                .runtime()
                .try_lock()
                .expect("runtime lock must not be held during blocking read_text");
            for id in rt.controller.approved_ids() {
                rt.controller.stop_agent(id);
            }
        }
        let stop_elapsed = t1.elapsed();
        assert!(
            stop_elapsed < Duration::from_millis(20),
            "stop_agent took too long: {stop_elapsed:?}"
        );
        let read_resp = read_client.join().unwrap();
        assert_eq!(read_resp["result"]["isError"], true);
        assert_eq!(
            read_resp["result"]["content"][0]["text"],
            protocol::NOT_ALLOWED
        );
        assert!(
            !read_resp
                .to_string()
                .contains("SENSITIVE_PAGE_TEXT_MUST_NOT_LEAK")
        );

        let _ = writer.shutdown(Shutdown::Both);
        drop(reader);
        drop(writer);
        server.stop();
    }
}
