// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_agent/ass_agent_service.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>
#include <utility>

#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/environment.h"
#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/string_view_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversion_utils.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ass_agent/ass_agent_bridge.h"
#include "chrome/browser/ass_agent/ass_agent_ffi.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/chrome_paths_internal.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "components/pref_registry/pref_registry_syncable.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/devtools_agent_host.h"
#include "content/public/browser/devtools_agent_host_client.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(IS_MAC)
#include <libproc.h>
#include <sys/ucred.h>
#endif

namespace ass_agent {

namespace {

// Maximum bytes allowed in `sockaddr_un::sun_path` excluding NUL on macOS.
constexpr size_t kMaxSocketPathBytes = 103;
// Fall back to a short path below the 103-byte sun_path limit.
constexpr size_t kSafeSocketPathBytes = 95;
constexpr int kListenBacklog = 8;
constexpr base::TimeDelta kDenyCooldown = base::Seconds(10);
constexpr base::TimeDelta kCdpDefaultTimeout = base::Seconds(10);
constexpr size_t kMaxWriteBufferBytes = 2 * 1024 * 1024;
constexpr size_t kMaxLinesPerReadableTick = 32;
constexpr size_t kMaxUnapprovedRefusals = 8;
constexpr size_t kAuditLogMaxBytes = 1024 * 1024;
constexpr size_t kAuditLogTrimBytes = 512 * 1024;
constexpr size_t kMaxAuditUrlBytes = 1024;

bool IsGenericInterpreterProgram(std::string_view peer_program) {
  if (peer_program.empty()) {
    return true;
  }
  size_t slash = peer_program.find_last_of('/');
  std::string base = base::ToLowerASCII(
      slash == std::string_view::npos ? peer_program
                                      : peer_program.substr(slash + 1));
  if (base.empty()) {
    return true;
  }
  if (base::StartsWith(base, "python")) {
    return true;
  }
  return base == "node" || base == "nodejs" || base == "sh" ||
         base == "bash" || base == "zsh" || base == "dash" || base == "fish" ||
         base == "ruby" || base == "perl" || base == "osascript" ||
         base == "php" || base == "lua" || base == "pwsh";
}
constexpr size_t kMaxPeerProgramBytes = 256;
constexpr size_t kMaxBufferedDevtoolsEntries = 256;
constexpr char kServerVersion[] = "158.0.8127.109";

bool IsUnsafeDisplayCodePoint(base_icu::UChar32 cp) {
  if (cp < 0x20 || cp == 0x7F) {
    return true;
  }
  if (cp >= 0x80 && cp <= 0x9F) {
    return true;
  }
  if (cp == 0x061C || cp == 0xFEFF) {
    return true;
  }
  if ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) ||
      (cp >= 0x2060 && cp <= 0x206F) || (cp >= 0xE0000 && cp <= 0xE007F)) {
    return true;
  }
  return false;
}

std::string SanitizePeerText(std::string_view raw, size_t max_bytes) {
  std::string out;
  out.reserve(std::min(raw.size(), max_bytes));
  for (size_t i = 0; i < raw.size(); ++i) {
    base_icu::UChar32 cp = 0;
    if (!base::ReadUnicodeCharacter(raw, &i, &cp) ||
        !base::IsValidCharacter(cp) || IsUnsafeDisplayCodePoint(cp)) {
      continue;
    }
    std::string encoded;
    base::WriteUnicodeCharacter(cp, &encoded);
    if (out.size() + encoded.size() > max_bytes) {
      break;
    }
    out.append(encoded);
  }
  return out;
}

std::string SanitizeAuditUrl(std::string_view raw) {
  if (raw.empty()) {
    return std::string();
  }
  std::string candidate;
  GURL parsed(raw);
  if (parsed.is_valid()) {
    GURL::Replacements rep;
    rep.ClearUsername();
    rep.ClearPassword();
    rep.ClearQuery();
    rep.ClearRef();
    candidate = parsed.ReplaceComponents(rep).spec();
  } else {
    candidate = std::string(raw);
  }
  std::string clean;
  clean.reserve(std::min(candidate.size(), kMaxAuditUrlBytes));
  for (size_t i = 0; i < candidate.size(); ++i) {
    base_icu::UChar32 cp = 0;
    if (!base::ReadUnicodeCharacter(candidate, &i, &cp) ||
        !base::IsValidCharacter(cp) || IsUnsafeDisplayCodePoint(cp)) {
      continue;
    }
    std::string encoded;
    base::WriteUnicodeCharacter(cp, &encoded);
    if (clean.size() + encoded.size() > kMaxAuditUrlBytes) {
      break;
    }
    clean.append(encoded);
  }
  return clean;
}

std::string FormatTimeIso8601(base::Time now) {
  base::Time::Exploded ex;
  now.UTCExplode(&ex);
  if (!ex.HasValidValues()) {
    return std::string();
  }
  return base::StringPrintf("%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", ex.year,
                            ex.month, ex.day_of_month, ex.hour, ex.minute,
                            ex.second, ex.millisecond);
}

uint64_t Fnv1a64(std::string_view data) {
  uint64_t hash = 14695981039346656037ULL;
  for (unsigned char c : data) {
    hash ^= static_cast<uint64_t>(c);
    hash *= 1099511628211ULL;
  }
  return hash;
}

size_t CountUtf8CodePoints(std::string_view s) {
  size_t count = 0;
  for (unsigned char b : s) {
    if ((b & 0xC0) != 0x80) {
      ++count;
    }
  }
  return count;
}

bool EnsurePrivateDirectory(const base::FilePath& dir) {
  if (dir.empty()) {
    return false;
  }
  if (!base::CreateDirectory(dir)) {
    return false;
  }
  int dir_fd = open(dir.value().c_str(),
                    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir_fd < 0) {
    return false;
  }
  base::ScopedFD scoped_dir(dir_fd);
  struct stat st {};
  if (fstat(scoped_dir.get(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      st.st_uid != geteuid()) {
    return false;
  }
  if ((st.st_mode & 0777) != 0700) {
    if (fchmod(scoped_dir.get(), 0700) != 0) {
      return false;
    }
  }
  return true;
}

std::optional<std::string> ResolveEffectiveHomeDir(base::Environment* env) {
  if (!env) {
    return std::nullopt;
  }
  // Respect CFFIXED_USER_HOME first so isolated macOS test runs never touch the
  // user's real home directory.
  if (auto fixed = env->GetVar("CFFIXED_USER_HOME"); fixed && !fixed->empty()) {
    return fixed;
  }
  if (auto home = env->GetVar("HOME"); home && !home->empty()) {
    return home;
  }
  return std::nullopt;
}

base::FilePath ResolveSocketPathForProfile(const base::FilePath& profile_path) {
  base::FilePath direct = profile_path.AppendASCII(kAgentSocketFileName);
  if (direct.value().size() <= kSafeSocketPathBytes) {
    return direct;
  }
  const std::string tag =
      base::StringPrintf("s-%016llx.sock",
                         static_cast<unsigned long long>(
                             Fnv1a64(profile_path.value())));

  auto env = base::Environment::Create();
  if (auto home = ResolveEffectiveHomeDir(env.get())) {
    base::FilePath cache_dir =
        base::FilePath(*home).AppendASCII(".cache").AppendASCII("ass");
    base::FilePath candidate = cache_dir.AppendASCII(tag);
    if (candidate.value().size() <= kSafeSocketPathBytes &&
        EnsurePrivateDirectory(cache_dir)) {
      return candidate;
    }
  }

#if BUILDFLAG(IS_MAC)
  // On macOS, use the per-user private temporary directory (confstr) rather
  // than a world-writable /tmp directory that another local user could squat.
  char darwin_tmp[PATH_MAX];
  size_t len = confstr(_CS_DARWIN_USER_TEMP_DIR, darwin_tmp, sizeof(darwin_tmp));
  if (len > 0 && len < sizeof(darwin_tmp)) {
    base::FilePath tmp_dir = base::FilePath(darwin_tmp).AppendASCII("ass");
    if (EnsurePrivateDirectory(tmp_dir)) {
      base::FilePath candidate = tmp_dir.AppendASCII(tag);
      if (candidate.value().size() <= kMaxSocketPathBytes) {
        return candidate;
      }
    }
  }
#endif

  if (auto xdg = env->GetVar("XDG_RUNTIME_DIR"); xdg && !xdg->empty()) {
    base::FilePath rt_dir = base::FilePath(*xdg).AppendASCII("ass");
    if (EnsurePrivateDirectory(rt_dir)) {
      base::FilePath candidate = rt_dir.AppendASCII(tag);
      if (candidate.value().size() <= kMaxSocketPathBytes) {
        return candidate;
      }
    }
  }
  return direct;
}

std::optional<base::FilePath> ResolveRuntimeManifestPath() {
  auto env = base::Environment::Create();
  if (auto explicit_path = env->GetVar("ASS_RUNTIME_MANIFEST");
      explicit_path && !explicit_path->empty()) {
    return base::FilePath(*explicit_path);
  }
  // Never mutate the user's real ~/.config/ass/runtime.json from isolated
  // invisible test runs unless explicitly requested via ASS_RUNTIME_MANIFEST.
  if (env->GetVar("ASS_TEST_WINDOW").value_or("") == "invisible") {
    return std::nullopt;
  }
  if (auto home = ResolveEffectiveHomeDir(env.get())) {
    return base::FilePath(*home)
        .AppendASCII(".config")
        .AppendASCII("ass")
        .AppendASCII("runtime.json");
  }
  return std::nullopt;
}

bool IsProcessAlive(int pid) {
  if (pid <= 0) {
    return false;
  }
  if (kill(static_cast<pid_t>(pid), 0) == 0) {
    return true;
  }
  return errno != ESRCH;
}

std::string ReadWholeBoundedFile(int fd, size_t max_bytes) {
  std::string out;
  char chunk[4096];
  while (out.size() < max_bytes) {
    size_t want = std::min(sizeof(chunk), max_bytes - out.size());
    ssize_t n = read(fd, chunk, want);
    if (n > 0) {
      out.append(chunk, static_cast<size_t>(n));
      continue;
    }
    if (n == 0) {
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    break;
  }
  return out;
}

void UpdateRuntimeManifestOnPool(const base::FilePath& manifest_path,
                                 const std::string& profile_name,
                                 const std::string& profile_dir,
                                 const std::string& socket_path,
                                 int pid,
                                 bool register_entry) {
  if (manifest_path.empty() || !EnsurePrivateDirectory(manifest_path.DirName())) {
    return;
  }

  // Serialize concurrent read-modify-write across multiple Ass processes.
  base::FilePath lock_path = manifest_path.DirName().AppendASCII(".runtime.lock");
  int lock_fd = open(lock_path.value().c_str(),
                     O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
  base::ScopedFD scoped_lock(lock_fd);
  if (scoped_lock.is_valid()) {
    fchmod(scoped_lock.get(), 0600);
    while (flock(scoped_lock.get(), LOCK_EX) != 0 && errno == EINTR) {
    }
  }

  base::DictValue root;
  base::DictValue profiles;
  int read_fd = open(manifest_path.value().c_str(),
                     O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (read_fd >= 0) {
    base::ScopedFD scoped_read(read_fd);
    struct stat st {};
    if (fstat(scoped_read.get(), &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_uid == geteuid() && st.st_size > 0 && st.st_size <= 256 * 1024) {
      std::string raw = ReadWholeBoundedFile(scoped_read.get(), 256 * 1024);
      if (!raw.empty()) {
        if (auto parsed = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
            parsed && parsed->is_dict()) {
          if (const base::DictValue* existing =
                  parsed->GetDict().FindDict("profiles")) {
            for (const auto [key, val] : *existing) {
              const base::DictValue* entry = val.GetIfDict();
              if (!entry) {
                continue;
              }
              int entry_pid = entry->FindInt("pid").value_or(0);
              if (IsProcessAlive(entry_pid)) {
                profiles.Set(key, entry->Clone());
              }
            }
          }
        }
      }
    }
  }

  const std::string entry_key = !profile_dir.empty() ? profile_dir : profile_name;
  std::string replays_dir;
  if (register_entry && !profile_dir.empty()) {
    replays_dir = base::FilePath(profile_dir)
                      .AppendASCII("ass-replays")
                      .AsUTF8Unsafe();
  }
  if (register_entry && !socket_path.empty()) {
    base::DictValue entry;
    entry.Set("socket", socket_path);
    entry.Set("profile_name", profile_name);
    entry.Set("profile_dir", profile_dir);
    if (!replays_dir.empty()) {
      entry.Set("replays_dir", replays_dir);
    }
    entry.Set("pid", pid);
    entry.Set("version", kServerVersion);
    entry.Set("updated_at", FormatTimeIso8601(base::Time::Now()));
    profiles.Set(entry_key, std::move(entry));
  } else {
    profiles.Remove(entry_key);
  }

  root.Set("version", 1);
  root.Set("pid", pid);
  if (!replays_dir.empty()) {
    root.Set("replays_dir", replays_dir);
  }
  root.Set("profiles", std::move(profiles));

  std::string encoded;
  if (!base::JSONWriter::WriteWithOptions(
          root, base::JSONWriter::OPTIONS_PRETTY_PRINT, &encoded)) {
    return;
  }
  encoded.push_back('\n');

  static std::atomic<uint64_t> tmp_seq{1};
  const uint64_t seq = tmp_seq.fetch_add(1, std::memory_order_relaxed);
  base::FilePath tmp_path = manifest_path.AddExtensionASCII(
      base::StringPrintf(".%d.%llu.tmp", pid, static_cast<unsigned long long>(seq)));
  int fd = open(tmp_path.value().c_str(),
                O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    return;
  }
  base::ScopedFD scoped_fd(fd);
  if (fchmod(scoped_fd.get(), 0600) != 0) {
    scoped_fd.reset();
    unlink(tmp_path.value().c_str());
    return;
  }
  bool wrote = base::WriteFileDescriptor(scoped_fd.get(), encoded);
  scoped_fd.reset();
  if (!wrote ||
      rename(tmp_path.value().c_str(), manifest_path.value().c_str()) != 0) {
    unlink(tmp_path.value().c_str());
  }
}

bool VerifyPeerUid(int client_fd) {
#if BUILDFLAG(IS_MAC)
  uid_t euid = static_cast<uid_t>(-1);
  gid_t egid = static_cast<gid_t>(-1);
  if (getpeereid(client_fd, &euid, &egid) != 0) {
    return false;
  }
  return euid == geteuid();
#elif BUILDFLAG(IS_LINUX)
  ucred cred{};
  socklen_t len = sizeof(cred);
  if (getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
    return false;
  }
  return cred.uid == geteuid();
#else
  return false;
#endif
}

bool SetCloexecAndNonBlocking(int fd) {
  int flags = fcntl(fd, F_GETFD);
  if (flags == -1 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == -1) {
    return false;
  }
  int status_flags = fcntl(fd, F_GETFL);
  if (status_flags == -1 ||
      fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) == -1) {
    return false;
  }
#if defined(SO_NOSIGPIPE)
  int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
  return true;
}

void RemoveSocketIfUnchanged(const base::FilePath& path,
                             uint64_t dev,
                             uint64_t ino) {
  if (path.empty()) {
    return;
  }
  struct stat st {};
  if (lstat(path.value().c_str(), &st) != 0) {
    return;
  }
  if (!S_ISSOCK(st.st_mode)) {
    return;
  }
  if (static_cast<uint64_t>(st.st_dev) == dev &&
      static_cast<uint64_t>(st.st_ino) == ino) {
    unlink(path.value().c_str());
  }
}

bool PrepareSocketPath(const base::FilePath& path) {
  const std::string& raw = path.value();
  if (raw.size() > kMaxSocketPathBytes) {
    LOG(WARNING) << "AssAgent: socket path exceeds sun_path limit";
    return false;
  }

  struct stat st {};
  if (lstat(raw.c_str(), &st) != 0) {
    return errno == ENOENT;
  }
  if (!S_ISSOCK(st.st_mode)) {
    LOG(WARNING) << "AssAgent: non-socket exists at socket path";
    return false;
  }

  base::ScopedFD probe(socket(AF_UNIX, SOCK_STREAM, 0));
  if (!probe.is_valid()) {
    return false;
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  base::as_writable_byte_span(addr.sun_path)
      .copy_prefix_from(base::as_byte_span(raw));
#if BUILDFLAG(IS_MAC)
  addr.sun_len = static_cast<uint8_t>(offsetof(sockaddr_un, sun_path) +
                                      raw.size() + 1);
#endif
  if (connect(probe.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ==
      0) {
    LOG(WARNING) << "AssAgent: another process is listening on agent.sock";
    return false;
  }
  if (errno != ECONNREFUSED && errno != ENOENT) {
    return false;
  }
  if (unlink(raw.c_str()) != 0 && errno != ENOENT) {
    return false;
  }
  return true;
}

std::pair<int32_t, std::string> InspectPeerProcess(int client_fd) {
#if BUILDFLAG(IS_MAC)
  pid_t pid = 0;
  socklen_t len = sizeof(pid);
  if (getsockopt(client_fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) != 0 ||
      pid <= 0) {
    return {0, std::string()};
  }
  char path_buf[PROC_PIDPATHINFO_MAXSIZE]{};
  int path_len = proc_pidpath(pid, path_buf, sizeof(path_buf));
  if (path_len > 0) {
    std::string_view full_path = base::as_string_view(
        base::span(path_buf).first(static_cast<size_t>(path_len)));
    return {static_cast<int32_t>(pid),
            SanitizePeerText(full_path, kMaxPeerProgramBytes)};
  }
  return {static_cast<int32_t>(pid), std::string()};
#else
  return {0, std::string()};
#endif
}

void WriteAuditLineOnPool(const base::FilePath& log_path,
                          const std::string& line) {
  int fd = open(log_path.value().c_str(),
                O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC |
                    O_NONBLOCK,
                0600);
  if (fd < 0) {
    return;
  }
  base::ScopedFD scoped_fd(fd);
  struct stat st {};
  if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_nlink != 1 || st.st_uid != geteuid() ||
      (st.st_mode & 07777) != 0600) {
    LOG(WARNING) << "AssAgent: refusing audit write to tampered log file";
    return;
  }
  std::string payload = line + "\n";
  base::WriteFileDescriptor(scoped_fd.get(), payload);

  const uint64_t new_size =
      static_cast<uint64_t>(std::max<off_t>(0, st.st_size)) + payload.size();
  if (new_size > kAuditLogMaxBytes) {
    const off_t seek_off = static_cast<off_t>(
        new_size > kAuditLogTrimBytes ? new_size - kAuditLogTrimBytes : 0);
    if (lseek(scoped_fd.get(), seek_off, SEEK_SET) >= 0) {
      std::string tail;
      tail.resize(kAuditLogTrimBytes + payload.size());
      ssize_t n = read(scoped_fd.get(), tail.data(), tail.size());
      if (n > 0) {
        tail.resize(static_cast<size_t>(n));
        if (seek_off > 0) {
          size_t nl = tail.find('\n');
          if (nl != std::string::npos && nl + 1 < tail.size()) {
            tail.erase(0, nl + 1);
          }
        }
        const base::FilePath tmp_path =
            log_path.AddExtensionASCII(".tmp." +
                                       base::NumberToString(base::RandUint64()));
        int tfd = open(tmp_path.value().c_str(),
                       O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                       0600);
        if (tfd >= 0) {
          base::ScopedFD tmp_scoped(tfd);
          if (base::WriteFileDescriptor(tmp_scoped.get(), tail) &&
              fsync(tmp_scoped.get()) == 0) {
            tmp_scoped.reset();
            if (rename(tmp_path.value().c_str(), log_path.value().c_str()) != 0) {
              unlink(tmp_path.value().c_str());
            }
          } else {
            tmp_scoped.reset();
            unlink(tmp_path.value().c_str());
          }
        }
      }
    }
  }
}

struct KeySpec {
  const char* name;
  const char* key;
  const char* code;
  int vk;
  const char* text;
  int modifiers;
};

const KeySpec* LookupKeySpec(std::string_view name) {
  static constexpr KeySpec kSpecs[] = {
      {"Enter", "Enter", "Enter", 13, "\r", 0},
      {"Escape", "Escape", "Escape", 27, "", 0},
      {"Tab", "Tab", "Tab", 9, "", 0},
      {"Shift+Tab", "Tab", "Tab", 9, "", 8},
      {"Backspace", "Backspace", "Backspace", 8, "", 0},
      {"Delete", "Delete", "Delete", 46, "", 0},
      {"Space", " ", "Space", 32, " ", 0},
      {"ArrowUp", "ArrowUp", "ArrowUp", 38, "", 0},
      {"ArrowDown", "ArrowDown", "ArrowDown", 40, "", 0},
      {"ArrowLeft", "ArrowLeft", "ArrowLeft", 37, "", 0},
      {"ArrowRight", "ArrowRight", "ArrowRight", 39, "", 0},
      {"PageUp", "PageUp", "PageUp", 33, "", 0},
      {"PageDown", "PageDown", "PageDown", 34, "", 0},
      {"Home", "Home", "Home", 36, "", 0},
      {"End", "End", "End", 35, "", 0},
  };
  for (const auto& spec : kSpecs) {
    if (name == spec.name) {
      return &spec;
    }
  }
  return nullptr;
}

struct ViewportClickMetrics {
  double width = 1280.0;
  double height = 800.0;
  double doc_offset_x = 0.0;
  double doc_offset_y = 0.0;
};

ViewportClickMetrics ParseViewportMetrics(const std::string& metrics_json) {
  ViewportClickMetrics out;
  auto parsed = base::JSONReader::Read(metrics_json, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return out;
  }
  const base::DictValue& dict = parsed->GetDict();
  for (const char* key :
       {"cssVisualViewport", "cssLayoutViewport", "visualViewport",
        "layoutViewport"}) {
    if (const base::DictValue* vp = dict.FindDict(key)) {
      std::optional<double> w = vp->FindDouble("clientWidth");
      std::optional<double> h = vp->FindDouble("clientHeight");
      if (w && h && *w > 0.0 && *h > 0.0) {
        out.width = *w;
        out.height = *h;
        break;
      }
    }
  }
  if (const base::DictValue* vv = dict.FindDict("cssVisualViewport")) {
    out.doc_offset_x = vv->FindDouble("pageX").value_or(0.0) +
                       vv->FindDouble("offsetX").value_or(0.0);
    out.doc_offset_y = vv->FindDouble("pageY").value_or(0.0) +
                       vv->FindDouble("offsetY").value_or(0.0);
  } else if (const base::DictValue* lv = dict.FindDict("cssLayoutViewport")) {
    out.doc_offset_x = lv->FindDouble("pageX").value_or(0.0);
    out.doc_offset_y = lv->FindDouble("pageY").value_or(0.0);
  }
  return out;
}

std::pair<double, double> ParseViewportDimensions(
    const std::string& metrics_json) {
  const ViewportClickMetrics m = ParseViewportMetrics(metrics_json);
  return {m.width, m.height};
}

// Ref-counted collector for parallel async `DOM.describeNode` security checks
// during `tab_snapshot`.
struct SnapshotDescribeBatch
    : public base::RefCounted<SnapshotDescribeBatch> {
  size_t remaining = 0;
  std::string ax_json;
  base::DictValue described_nodes;
  base::OnceCallback<void(std::string, base::DictValue)> on_complete;

  void OnNodeDescribed(int32_t backend_id, bool ok, std::string result_json) {
    if (ok && !result_json.empty()) {
      if (auto parsed =
              base::JSONReader::Read(result_json, base::JSON_PARSE_RFC);
          parsed && parsed->is_dict()) {
        described_nodes.Set(base::NumberToString(backend_id),
                            std::move(*parsed));
      }
    }
    if (remaining > 0) {
      --remaining;
    }
    if (remaining == 0 && on_complete) {
      std::move(on_complete).Run(std::move(ax_json), std::move(described_nodes));
    }
  }

 private:
  friend class base::RefCounted<SnapshotDescribeBatch>;
  ~SnapshotDescribeBatch() = default;
};

}  // namespace

// -----------------------------------------------------------------------------
// AgentTabTag
// -----------------------------------------------------------------------------

WEB_CONTENTS_USER_DATA_KEY_IMPL(AgentTabTag);

namespace {

AgentSpaceHooks& MutableSpaceHooks() {
  static base::NoDestructor<AgentSpaceHooks> hooks;
  return *hooks;
}

}  // namespace

void SetAgentSpaceHooks(AgentSpaceHooks hooks) {
  MutableSpaceHooks() = std::move(hooks);
}

const AgentSpaceHooks& GetAgentSpaceHooks() {
  return MutableSpaceHooks();
}

AgentTabTag::AgentTabTag(content::WebContents* web_contents,
                         uint32_t tab_id,
                         uint64_t agent_id,
                         const std::string& owner_program,
                         base::RepeatingClosure on_doc_changed)
    : content::WebContentsUserData<AgentTabTag>(*web_contents),
      content::WebContentsObserver(web_contents),
      tab_id_(tab_id),
      agent_id_(agent_id),
      owner_program_(owner_program),
      seen_on_screen_(web_contents->GetVisibility() ==
                      content::Visibility::VISIBLE),
      on_doc_changed_(std::move(on_doc_changed)),
      capturer_handle_(web_contents->IncrementCapturerCount(
          gfx::Size(1280, 800),
          /*stay_hidden=*/false,
          /*stay_awake=*/true,
          /*is_activity=*/false)) {}

AgentTabTag::~AgentTabTag() = default;

// static
void AgentTabTag::TagTab(content::WebContents* web_contents,
                         uint32_t tab_id,
                         uint64_t agent_id,
                         const std::string& owner_program,
                         base::RepeatingClosure on_doc_changed) {
  if (!web_contents) {
    return;
  }
  if (auto* existing = FromWebContents(web_contents)) {
    // Never silently re-tag or clear `taken_over_` on a tab the human took over.
    if (existing->taken_over_) {
      return;
    }
    existing->tab_id_ = tab_id;
    existing->agent_id_ = agent_id;
    if (!owner_program.empty()) {
      existing->owner_program_ = owner_program;
    }
    existing->on_doc_changed_ = std::move(on_doc_changed);
    if (!existing->capturer_handle_) {
      existing->capturer_handle_ = web_contents->IncrementCapturerCount(
          gfx::Size(1280, 800),
          /*stay_hidden=*/false,
          /*stay_awake=*/true,
          /*is_activity=*/false);
    }
    return;
  }
  CreateForWebContents(web_contents, tab_id, agent_id, owner_program,
                       std::move(on_doc_changed));
}

void AgentTabTag::ClearAgent(bool keep_owner_program, bool keep_shared) {
  agent_id_ = 0;
  if (!keep_owner_program) {
    owner_program_.clear();
  }
  if (!keep_shared) {
    explicitly_shared_ = false;
    shared_with_any_agent_ = false;
    space_accessible_ = false;
    pinned_origin_.reset();
  }
  if (!keep_owner_program && !keep_shared) {
    capturer_handle_.RunAndReset();
  }
}

void AgentTabTag::MarkTakenOver() {
  taken_over_ = true;
  agent_id_ = 0;
  owner_program_.clear();
  explicitly_shared_ = false;
  shared_with_any_agent_ = false;
  space_accessible_ = false;
  pinned_origin_.reset();
  capturer_handle_.RunAndReset();
}

// -----------------------------------------------------------------------------
// AssAgentNavigationThrottle (pre-network scope & domain allowlist gate)
// -----------------------------------------------------------------------------

// static
void AssAgentNavigationThrottle::MaybeCreateAndAdd(
    content::NavigationThrottleRegistry& registry) {
  content::NavigationHandle& handle = registry.GetNavigationHandle();
  content::WebContents* wc = handle.GetWebContents();
  if (!wc) {
    return;
  }
  const auto* tag = AgentTabTag::FromWebContents(wc);
  if (!tag || tag->taken_over() ||
      (tag->agent_id() == 0 && tag->owner_program().empty())) {
    return;
  }
  registry.AddThrottle(std::make_unique<AssAgentNavigationThrottle>(registry));
}

AssAgentNavigationThrottle::AssAgentNavigationThrottle(
    content::NavigationThrottleRegistry& registry)
    : content::NavigationThrottle(registry) {}

AssAgentNavigationThrottle::~AssAgentNavigationThrottle() = default;

content::NavigationThrottle::ThrottleCheckResult
AssAgentNavigationThrottle::WillStartRequest() {
  return CheckNavigationUrl();
}

content::NavigationThrottle::ThrottleCheckResult
AssAgentNavigationThrottle::WillRedirectRequest() {
  return CheckNavigationUrl();
}

const char* AssAgentNavigationThrottle::GetNameForLogging() {
  return "AssAgentNavigationThrottle";
}

content::NavigationThrottle::ThrottleCheckResult
AssAgentNavigationThrottle::CheckNavigationUrl() {
  content::NavigationHandle* handle = navigation_handle();
  if (!handle) {
    return PROCEED;
  }
  content::WebContents* wc = handle->GetWebContents();
  if (!wc) {
    return PROCEED;
  }
  const auto* tag = AgentTabTag::FromWebContents(wc);
  if (!tag || tag->taken_over() ||
      (tag->agent_id() == 0 && tag->owner_program().empty())) {
    return PROCEED;
  }
  const GURL& url = handle->GetURL();
  // Allow empty/srcdoc frames so normal page bootstrapping never breaks.
  if (url.IsAboutBlank() || url.IsAboutSrcdoc()) {
    return PROCEED;
  }
  Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
  AssAgentService* service =
      profile ? AssAgentServiceFactory::GetForProfile(profile) : nullptr;
  if (!service) {
    return CANCEL_AND_IGNORE;
  }
  if (!AssAgentService::IsAllowedWebUrl(url)) {
    service->AppendAuditLog(tag->agent_id(), "navigation_blocked",
                            tag->tab_id(), std::string(),
                            "disallowed_scheme");
    return CANCEL_AND_IGNORE;
  }
  // Explicitly shared Personal/private-Space tabs remain strictly pinned to the
  // exact origin the human shared so an agent cannot navigate across the
  // human's Personal StoragePartition to other logged-in sites.
  if (tag->pinned_origin().has_value() && handle->IsInPrimaryMainFrame() &&
      url::Origin::Create(url) != *tag->pinned_origin()) {
    service->AppendAuditLog(tag->agent_id(), "navigation_blocked",
                            tag->tab_id(), url.spec(), "pinned_origin_blocked");
    return CANCEL_AND_IGNORE;
  }
  // Enforce scope + per-client domain allowlist before any bytes hit the wire,
  // including between short-lived one-shot CLI invocations (`agent_id == 0`).
  bool allowed = tag->agent_id() != 0
                     ? service->IsUrlAllowedForAgent(tag->agent_id(), url)
                     : service->IsUrlAllowedForProgram(tag->owner_program(),
                                                       url);
  if (!allowed) {
    service->AppendAuditLog(tag->agent_id(), "navigation_blocked",
                            tag->tab_id(), url.spec(), "blocked_by_policy");
    return CANCEL_AND_IGNORE;
  }
  return PROCEED;
}

void AgentTabTag::OnVisibilityChanged(content::Visibility visibility) {
  if (visibility == content::Visibility::VISIBLE) {
    seen_on_screen_ = true;
  }
}

void AgentTabTag::DidStartNavigation(
    content::NavigationHandle* navigation_handle) {
  if (navigation_handle && navigation_handle->IsInPrimaryMainFrame() &&
      !navigation_handle->IsSameDocument()) {
    seen_on_screen_ =
        web_contents()->GetVisibility() == content::Visibility::VISIBLE;
    // NOTE: Do NOT call ClearAgent() here! DidStartNavigation runs before
    // AssAgentNavigationThrottle::MaybeCreateAndAdd, so clearing the tag here
    // would strip the throttle on disallowed-scheme navigations. Disallowed
    // committed navigations are handled in DidFinishNavigation.
  }
}

void AgentTabTag::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (navigation_handle && navigation_handle->IsInPrimaryMainFrame() &&
      navigation_handle->HasCommitted()) {
    if (!navigation_handle->IsSameDocument()) {
      ++doc_generation_;
      if (on_doc_changed_) {
        on_doc_changed_.Run();
      }
    }
    if (!AssAgentService::IsAllowedWebUrl(navigation_handle->GetURL())) {
      ClearAgent();
    }
  }
}

void AgentTabTag::WebContentsDestroyed() {
  ClearAgent();
}

// -----------------------------------------------------------------------------
// AssAgentService::SocketConnection & Snapshot Cache
// -----------------------------------------------------------------------------

struct AssAgentService::SocketConnection {
  uint64_t agent_id = 0;
  base::ScopedFD fd;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> write_watcher;
  std::unique_ptr<AssAgentSession, SessionDeleter> session;
  std::string read_buffer;
  std::string write_buffer;
  std::string client_name;
  std::string peer_program;
  int32_t peer_pid = 0;
  bool initialized = false;
  bool approved = false;
  bool pending_approval = false;
  bool paused = false;
  bool is_internal_replay = false;
  size_t in_flight_calls = 0;
  size_t unapproved_refusals = 0;
  std::string live_action;
  base::TimeTicks call_started_at;
  AgentCapabilities capabilities;
  base::Time connected_at;
};

struct AssAgentService::InternalReplayJob {
  uint64_t agent_id = 0;
  std::string replay_id;
  std::string title;
  base::ListValue steps;
  size_t next_step = 0;
  uint32_t active_tab_id = 0;
  std::string last_snapshot;
  std::string last_url;
  std::string awaiting_phase;  // "", "open_wait", "step", "auto_snap_then_act"
  int64_t tokens_saved = 0;
  base::TimeTicks started_at;
  base::OnceCallback<void(base::DictValue)> callback;
};

struct AssAgentService::PersistedClientGrant {
  bool approved = false;
  bool paused = false;
  std::string client_name;
  AgentCapabilities capabilities;
};

struct AssAgentService::RecordedAction {
  std::string action;
  std::string url;
  std::string space;
  std::string role;
  std::string name;
  std::string text;
  std::string key;
  std::string direction;
  int32_t amount = 0;
  double seconds = 0.0;
  bool submit = false;
};

struct AssAgentService::PendingHandoffRequest {
  uint64_t handoff_id = 0;
  uint64_t agent_id = 0;
  std::string id_json;
  std::string client_name;
  std::string from_space;
  std::string to_space;
  bool from_private_space = false;
  std::vector<std::string> origins;
};

struct AssAgentService::PendingActionRequest {
  uint64_t action_id = 0;
  uint64_t agent_id = 0;
  uint32_t tab_id = 0;
  std::string id_json;
  std::string client_name;
  std::string reason;
  std::string summary;
  std::string host;
  base::OnceClosure execute_cb;
};

struct AssAgentService::CachedSnapshotElement {
  std::string role;
  std::string name;
  std::string field;
  bool disabled = false;
  bool takes_text = false;
  std::string click_refusal;
  std::string type_refusal;
};

struct AssAgentService::CachedTabSnapshot {
  std::string address;
  std::string title;
  std::string text;
  uint64_t doc_generation = 0;
  bool interactive = false;
  std::unordered_map<int32_t, CachedSnapshotElement> elements;
  std::unordered_map<int32_t, int32_t> aliases;
};

// -----------------------------------------------------------------------------
// AssAgentService::AsyncTabCdpSession
// -----------------------------------------------------------------------------

class AssAgentService::AsyncTabCdpSession final
    : public content::DevToolsAgentHostClient,
      public content::WebContentsObserver {
 public:
  explicit AsyncTabCdpSession(content::WebContents* web_contents)
      : content::WebContentsObserver(web_contents),
        host_(content::DevToolsAgentHost::GetOrCreateFor(web_contents)) {
    if (host_) {
      host_->AttachClient(this);
      attached_ = true;
      SendFireAndForget("Runtime.enable", base::DictValue());
      SendFireAndForget("Log.enable", base::DictValue());
    }
  }

  ~AsyncTabCdpSession() override {
    Detach();
    FailAllPending();
  }

  void EnsureNetworkEnabled() {
    if (network_enabled_ || !attached_ || !host_) {
      return;
    }
    network_enabled_ = true;
    base::DictValue params;
    params.Set("maxTotalBufferSize", 1024 * 1024);
    params.Set("maxResourceBufferSize", 256 * 1024);
    SendFireAndForget("Network.enable", std::move(params));
  }

  void SendCommand(const std::string& method,
                   base::DictValue params,
                   base::TimeDelta timeout,
                   CdpCallback callback) {
    if (!attached_ || !host_) {
      PostFailedCallback(std::move(callback));
      return;
    }
    const int cmd_id = next_cmd_id_++;
    base::DictValue req;
    req.Set("id", cmd_id);
    req.Set("method", method);
    if (!params.empty()) {
      req.Set("params", std::move(params));
    }
    std::string payload;
    if (!base::JSONWriter::Write(req, &payload)) {
      PostFailedCallback(std::move(callback));
      return;
    }

    auto pending = std::make_unique<PendingCommand>();
    pending->callback = std::move(callback);
    pending->timer = std::make_unique<base::OneShotTimer>();
    pending->timer->Start(
        FROM_HERE, timeout.is_positive() ? timeout : kCdpDefaultTimeout,
        base::BindOnce(&AsyncTabCdpSession::OnCommandTimeout,
                       weak_factory_.GetWeakPtr(), cmd_id));
    pending_[cmd_id] = std::move(pending);

    host_->DispatchProtocolMessage(this, base::as_byte_span(payload));
  }

  std::string SerializeConsoleJson() const {
    base::ListValue arr;
    for (const auto& entry : console_entries_) {
      arr.Append(entry.Clone());
    }
    std::string out;
    base::JSONWriter::Write(arr, &out);
    return out;
  }

  std::string SerializeNetworkJson() const {
    base::ListValue arr;
    for (const auto& entry : network_entries_) {
      arr.Append(entry.Clone());
    }
    std::string out;
    base::JSONWriter::Write(arr, &out);
    return out;
  }

  // content::DevToolsAgentHostClient:
  bool MayAttachToURL(const GURL& url, bool is_webui) override {
    if (is_webui) {
      return false;
    }
    return url.is_empty() || url.IsAboutBlank() ||
           AssAgentService::IsAllowedWebUrl(url);
  }

  bool MayReadLocalFiles() override { return false; }
  bool MayWriteLocalFiles() override { return false; }
  bool AllowUnsafeOperations() override { return false; }

  void DispatchProtocolMessage(content::DevToolsAgentHost* agent_host,
                               base::span<const uint8_t> message) override {
    std::string_view raw = base::as_string_view(message);
    auto parsed = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
    if (!parsed || !parsed->is_dict()) {
      return;
    }
    const base::DictValue& dict = parsed->GetDict();

    if (std::optional<int> id = dict.FindInt("id")) {
      auto it = pending_.find(*id);
      if (it == pending_.end()) {
        return;
      }
      std::unique_ptr<PendingCommand> cmd = std::move(it->second);
      pending_.erase(it);
      if (cmd->timer) {
        cmd->timer->Stop();
      }
      if (const base::DictValue* res = dict.FindDict("result")) {
        std::string res_json;
        base::JSONWriter::Write(*res, &res_json);
        std::move(cmd->callback).Run(true, std::move(res_json));
      } else {
        std::move(cmd->callback).Run(false, std::string());
      }
      return;
    }

    const std::string* method = dict.FindString("method");
    const base::DictValue* params = dict.FindDict("params");
    if (!method || !params) {
      return;
    }
    HandleDevToolsEvent(*method, *params);
  }

  void AgentHostClosed(content::DevToolsAgentHost* agent_host) override {
    attached_ = false;
    host_.reset();
    FailAllPending();
  }

  // content::WebContentsObserver:
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override {
    if (navigation_handle && navigation_handle->IsInPrimaryMainFrame() &&
        navigation_handle->HasCommitted() &&
        !navigation_handle->IsSameDocument()) {
      console_entries_.clear();
      network_entries_.clear();
      in_flight_.clear();
    }
  }

  void WebContentsDestroyed() override {
    Detach();
    FailAllPending();
  }

 private:
  struct PendingCommand {
    CdpCallback callback;
    std::unique_ptr<base::OneShotTimer> timer;
  };

  struct InFlightRequest {
    std::string method;
    std::string url;
    std::string resource_type;
    double start_ts_ms = 0.0;
  };

  static void PostFailedCallback(CdpCallback cb) {
    if (!cb) {
      return;
    }
    if (base::SequencedTaskRunner::HasCurrentDefault()) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(std::move(cb), false, std::string()));
    }
  }

  void SendFireAndForget(const std::string& method, base::DictValue params) {
    if (!attached_ || !host_) {
      return;
    }
    base::DictValue req;
    req.Set("id", next_cmd_id_++);
    req.Set("method", method);
    if (!params.empty()) {
      req.Set("params", std::move(params));
    }
    std::string payload;
    if (base::JSONWriter::Write(req, &payload)) {
      host_->DispatchProtocolMessage(this, base::as_byte_span(payload));
    }
  }

  void OnCommandTimeout(int cmd_id) {
    auto it = pending_.find(cmd_id);
    if (it == pending_.end()) {
      return;
    }
    std::unique_ptr<PendingCommand> cmd = std::move(it->second);
    pending_.erase(it);
    std::move(cmd->callback).Run(false, std::string());
  }

  void FailAllPending() {
    auto moved = std::move(pending_);
    pending_.clear();
    for (auto& [id, cmd] : moved) {
      if (cmd->timer) {
        cmd->timer->Stop();
      }
      if (cmd->callback) {
        PostFailedCallback(std::move(cmd->callback));
      }
    }
  }

  void Detach() {
    if (attached_ && host_) {
      attached_ = false;
      host_->DetachClient(this);
    }
    host_.reset();
  }

  void PushConsole(base::DictValue entry) {
    if (console_entries_.size() >= kMaxBufferedDevtoolsEntries) {
      console_entries_.pop_front();
    }
    console_entries_.push_back(std::move(entry));
  }

  void PushNetwork(base::DictValue entry) {
    if (network_entries_.size() >= kMaxBufferedDevtoolsEntries) {
      network_entries_.pop_front();
    }
    network_entries_.push_back(std::move(entry));
  }

  void HandleDevToolsEvent(const std::string& method,
                           const base::DictValue& params) {
    const double now_ms =
        static_cast<double>(base::Time::Now().InMillisecondsSinceUnixEpoch());
    if (method == "Runtime.consoleAPICalled") {
      base::DictValue entry;
      const std::string* type = params.FindString("type");
      entry.Set("level", type ? *type : "log");
      std::string msg;
      if (const base::ListValue* args = params.FindList("args")) {
        for (const base::Value& arg : *args) {
          if (!arg.is_dict()) {
            continue;
          }
          const base::DictValue& d = arg.GetDict();
          std::string piece;
          if (const std::string* val = d.FindString("value")) {
            piece = *val;
          } else if (const std::string* desc = d.FindString("description")) {
            piece = *desc;
          } else if (const base::Value* raw_v = d.Find("value")) {
            base::JSONWriter::Write(*raw_v, &piece);
          }
          if (!piece.empty()) {
            if (!msg.empty()) {
              msg.push_back(' ');
            }
            msg.append(piece);
            if (msg.size() > 4096) {
              base::TruncateUTF8ToByteSize(msg, 4096, &msg);
              break;
            }
          }
        }
      }
      entry.Set("message", std::move(msg));
      if (const base::DictValue* st = params.FindDict("stackTrace")) {
        if (const base::ListValue* frames = st->FindList("callFrames");
            frames && !frames->empty() && (*frames)[0].is_dict()) {
          const base::DictValue& f0 = (*frames)[0].GetDict();
          if (const std::string* url = f0.FindString("url");
              url && !url->empty()) {
            entry.Set("source", *url);
          }
          if (std::optional<int> line = f0.FindInt("lineNumber");
              line && *line >= 0 && *line < INT_MAX) {
            entry.Set("line", *line + 1);
          }
        }
      }
      entry.Set("timestamp_ms", now_ms);
      PushConsole(std::move(entry));
      return;
    }

    if (method == "Log.entryAdded") {
      const base::DictValue* e = params.FindDict("entry");
      if (!e) {
        return;
      }
      base::DictValue entry;
      const std::string* lvl = e->FindString("level");
      const std::string* txt = e->FindString("text");
      entry.Set("level", lvl ? *lvl : "log");
      std::string msg = txt ? *txt : std::string();
      if (msg.size() > 4096) {
        base::TruncateUTF8ToByteSize(msg, 4096, &msg);
      }
      entry.Set("message", std::move(msg));
      if (const std::string* url = e->FindString("url"); url && !url->empty()) {
        entry.Set("source", *url);
      }
      if (std::optional<int> line = e->FindInt("lineNumber");
          line && *line >= 0 && *line < INT_MAX) {
        entry.Set("line", *line + 1);
      }
      entry.Set("timestamp_ms", now_ms);
      PushConsole(std::move(entry));
      return;
    }

    if (method == "Network.requestWillBeSent") {
      const std::string* req_id = params.FindString("requestId");
      const base::DictValue* req = params.FindDict("request");
      if (!req_id || !req) {
        return;
      }
      if (in_flight_.size() > 512) {
        in_flight_.clear();
      }
      InFlightRequest info;
      if (const std::string* m = req->FindString("method")) {
        info.method = *m;
      }
      if (const std::string* u = req->FindString("url")) {
        info.url = *u;
        if (info.url.size() > 2048) {
          base::TruncateUTF8ToByteSize(info.url, 2048, &info.url);
        }
      }
      if (const std::string* t = params.FindString("type")) {
        info.resource_type = *t;
      }
      info.start_ts_ms = now_ms;
      in_flight_[*req_id] = std::move(info);
      return;
    }

    if (method == "Network.responseReceived") {
      const std::string* req_id = params.FindString("requestId");
      const base::DictValue* resp = params.FindDict("response");
      if (!req_id || !resp) {
        return;
      }
      InFlightRequest req;
      if (auto it = in_flight_.find(*req_id); it != in_flight_.end()) {
        req = std::move(it->second);
        in_flight_.erase(it);
      }
      base::DictValue entry;
      entry.Set("method", req.method.empty() ? "GET" : req.method);
      const std::string* resp_url = resp->FindString("url");
      std::string final_url =
          resp_url && !resp_url->empty() ? *resp_url : req.url;
      if (final_url.size() > 2048) {
        base::TruncateUTF8ToByteSize(final_url, 2048, &final_url);
      }
      entry.Set("url", std::move(final_url));
      entry.Set("status", resp->FindInt("status").value_or(0));
      int64_t dur = req.start_ts_ms > 0.0
                        ? std::max<int64_t>(
                              0, static_cast<int64_t>(now_ms - req.start_ts_ms))
                        : 0;
      entry.Set("duration_ms",
                static_cast<int>(std::min<int64_t>(dur, 2'000'000'000)));
      if (!req.resource_type.empty()) {
        entry.Set("resource_type", req.resource_type);
      }
      base::ListValue headers;
      if (const base::DictValue* hdrs = resp->FindDict("headers")) {
        size_t hdr_count = 0;
        for (const auto [k, v] : *hdrs) {
          if (hdr_count >= 64) {
            break;
          }
          if (v.is_string()) {
            std::string hk = k;
            std::string hv = v.GetString();
            if (hk.size() > 256) {
              base::TruncateUTF8ToByteSize(hk, 256, &hk);
            }
            if (hv.size() > 512) {
              base::TruncateUTF8ToByteSize(hv, 512, &hv);
            }
            base::ListValue pair;
            pair.Append(std::move(hk));
            pair.Append(std::move(hv));
            headers.Append(std::move(pair));
            ++hdr_count;
          }
        }
      }
      entry.Set("headers", std::move(headers));
      PushNetwork(std::move(entry));
      return;
    }

    if (method == "Network.loadingFailed") {
      const std::string* req_id = params.FindString("requestId");
      if (!req_id) {
        return;
      }
      auto it = in_flight_.find(*req_id);
      if (it == in_flight_.end()) {
        return;
      }
      InFlightRequest req = std::move(it->second);
      in_flight_.erase(it);
      base::DictValue entry;
      entry.Set("method", req.method.empty() ? "GET" : req.method);
      entry.Set("url", req.url);
      entry.Set("status", 0);
      int64_t dur = req.start_ts_ms > 0.0
                        ? std::max<int64_t>(
                              0, static_cast<int64_t>(now_ms - req.start_ts_ms))
                        : 0;
      entry.Set("duration_ms",
                static_cast<int>(std::min<int64_t>(dur, 2'000'000'000)));
      if (!req.resource_type.empty()) {
        entry.Set("resource_type", req.resource_type);
      }
      entry.Set("headers", base::ListValue());
      PushNetwork(std::move(entry));
    }
  }

  scoped_refptr<content::DevToolsAgentHost> host_;
  bool attached_ = false;
  bool network_enabled_ = false;
  int next_cmd_id_ = 1;
  std::unordered_map<int, std::unique_ptr<PendingCommand>> pending_;
  std::deque<base::DictValue> console_entries_;
  std::deque<base::DictValue> network_entries_;
  std::unordered_map<std::string, InFlightRequest> in_flight_;
  base::WeakPtrFactory<AsyncTabCdpSession> weak_factory_{this};
};

// -----------------------------------------------------------------------------
// AssAgentService::AsyncTabWaiter
// -----------------------------------------------------------------------------

class AssAgentService::AsyncTabWaiter final
    : public content::WebContentsObserver {
 public:
  AsyncTabWaiter(content::WebContents* wc,
                 base::TimeDelta timeout,
                 base::OnceCallback<void(bool destroyed)> on_done)
      : content::WebContentsObserver(wc), on_done_(std::move(on_done)) {
    timer_.Start(FROM_HERE, timeout,
                 base::BindOnce(&AsyncTabWaiter::Complete,
                                weak_factory_.GetWeakPtr(), false));
  }

  ~AsyncTabWaiter() override { timer_.Stop(); }

  void DidStopLoading() override { Complete(false); }
  void WebContentsDestroyed() override {
    timer_.Stop();
    if (on_done_ && base::SequencedTaskRunner::HasCurrentDefault()) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(std::move(on_done_), true));
    } else {
      on_done_.Reset();
    }
  }

 private:
  void Complete(bool destroyed) {
    timer_.Stop();
    if (on_done_) {
      std::move(on_done_).Run(destroyed);
    }
  }

  base::OnceCallback<void(bool)> on_done_;
  base::OneShotTimer timer_;
  base::WeakPtrFactory<AsyncTabWaiter> weak_factory_{this};
};

// -----------------------------------------------------------------------------
// AssAgentService
// -----------------------------------------------------------------------------

AssAgentService::AssAgentService(Profile* profile)
    : profile_(profile),
      log_task_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
           base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN})) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (profile_) {
    if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
      browser_collection_observation_.Observe(collection);
    }
  }
  if (profile_ && profile_->GetPrefs()) {
    pref_registrar_.Init(profile_->GetPrefs());
    pref_registrar_.Add(
        kPrefAgentEnabled,
        base::BindRepeating(&AssAgentService::OnEnabledPrefChanged,
                            weak_factory_.GetWeakPtr()));
    if (profile_->GetPrefs()->FindPreference(kPrefAgentScope)) {
      pref_registrar_.Add(
          kPrefAgentScope,
          base::BindRepeating(&AssAgentService::OnScopePrefChanged,
                              weak_factory_.GetWeakPtr()));
    }
    if (IsEnabled()) {
      StartSocketListener();
    }
  }
}

AssAgentService::~AssAgentService() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  Shutdown();
}

// static
bool AssAgentService::IsAllowedWebUrl(const GURL& url) {
  if (!url.is_valid()) {
    return false;
  }
  const std::string& spec = url.spec();
  return ass_agent_validate_web_url(spec.data(), spec.size(), nullptr, nullptr);
}

// static
bool AssAgentService::IsLoopbackWebUrl(const GURL& url) {
  if (!url.is_valid()) {
    return false;
  }
  const std::string& spec = url.spec();
  return ass_agent_is_loopback_url(spec.data(), spec.size());
}

// static
bool AssAgentService::IsAgentTab(content::WebContents* web_contents) {
  if (!web_contents) {
    return false;
  }
  const auto* tag = AgentTabTag::FromWebContents(web_contents);
  return tag != nullptr && !tag->taken_over() &&
         (tag->agent_id() != 0 || !tag->owner_program().empty());
}

// static
bool AssAgentService::IsSharedTab(content::WebContents* web_contents) {
  if (!web_contents) {
    return false;
  }
  const auto* tag = AgentTabTag::FromWebContents(web_contents);
  return tag != nullptr && !tag->taken_over() && tag->explicitly_shared();
}

// static
std::optional<uint32_t> AssAgentService::GetTabId(
    content::WebContents* web_contents) {
  if (!web_contents) {
    return std::nullopt;
  }
  if (const auto* tag = AgentTabTag::FromWebContents(web_contents)) {
    return tag->tab_id();
  }
  return std::nullopt;
}

void AssAgentService::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void AssAgentService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

bool AssAgentService::IsIsolatedHeadlessWorker() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  if (!cmd || !cmd->HasSwitch("ass-headless") || !cmd->HasSwitch("headless") ||
      !cmd->HasSwitch("user-data-dir") ||
      !cmd->HasSwitch("use-mock-keychain") || !profile_) {
    return false;
  }
  auto env = base::Environment::Create();
  std::optional<std::string> expected_nonce_opt = env->GetVar("ASS_WORKER_NONCE");
  if (!expected_nonce_opt || expected_nonce_opt->size() != 64) {
    return false;
  }
  const std::string& expected_nonce = *expected_nonce_opt;
  const base::FilePath profile_dir = profile_->GetPath();
  const base::FilePath user_data_dir = profile_dir.DirName();
  // Reject symlinks on BOTH user-data-dir and profile directory so an attacker
  // cannot place a symlinked Default/ inside a temp dir pointing at the real
  // desktop profile.
  struct stat ud_lst {};
  struct stat prof_lst {};
  if (lstat(user_data_dir.value().c_str(), &ud_lst) != 0 ||
      S_ISLNK(ud_lst.st_mode) || !S_ISDIR(ud_lst.st_mode) ||
      lstat(profile_dir.value().c_str(), &prof_lst) != 0 ||
      S_ISLNK(prof_lst.st_mode) || !S_ISDIR(prof_lst.st_mode)) {
    return false;
  }
  char resolved_ud[PATH_MAX];
  char resolved_prof[PATH_MAX];
  if (!realpath(user_data_dir.value().c_str(), resolved_ud) ||
      !realpath(profile_dir.value().c_str(), resolved_prof)) {
    return false;
  }
  const std::string ud_lower = base::ToLowerASCII(std::string(resolved_ud));
  const std::string prof_lower = base::ToLowerASCII(std::string(resolved_prof));
  if (!base::StartsWith(prof_lower, ud_lower + "/")) {
    return false;
  }

  auto overlaps_dir = [](const std::string& a, const std::string& b) {
    return a == b || base::StartsWith(a, b + "/") ||
           base::StartsWith(b, a + "/");
  };
  auto check_against_forbidden = [&](const base::FilePath& forbidden) -> bool {
    if (forbidden.empty()) {
      return false;
    }
    char resolved_f[PATH_MAX];
    std::string f_str = realpath(forbidden.value().c_str(), resolved_f)
                            ? std::string(resolved_f)
                            : forbidden.value();
    const std::string f_lower = base::ToLowerASCII(f_str);
    return !overlaps_dir(ud_lower, f_lower) &&
           !overlaps_dir(prof_lower, f_lower);
  };

  // Resolve real OS home directory from passwd (immune to CFFIXED_USER_HOME /
  // HOME overrides) and fail closed if lookup fails.
  struct passwd* pw = getpwuid(getuid());
  if (!pw || !pw->pw_dir || pw->pw_dir[0] != '/') {
    return false;
  }
  const base::FilePath real_home(pw->pw_dir);
  for (const char* sub : {"Library/Application Support/ass",
                          "Library/Application Support/Ass",
                          "Library/Application Support/Chromium"}) {
    if (!check_against_forbidden(real_home.AppendASCII(sub))) {
      return false;
    }
  }
  base::FilePath default_ud;
  if (!chrome::GetDefaultUserDataDirectory(&default_ud) || default_ud.empty() ||
      !check_against_forbidden(default_ud)) {
    return false;
  }

  // Allow-list verification: `<user_data_dir>/.ass-worker-nonce` must be a
  // non-symlink 0600 regular file owned by euid matching `ASS_WORKER_NONCE`.
  const base::FilePath nonce_path =
      base::FilePath(resolved_ud).AppendASCII(".ass-worker-nonce");
  int fd = open(nonce_path.value().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  base::ScopedFD scoped_fd(fd);
  struct stat st {};
  if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_uid != geteuid() || (st.st_mode & 0777) != 0600 ||
      st.st_size != 64) {
    return false;
  }
  std::array<char, 64> disk_nonce{};
  ssize_t n = read(scoped_fd.get(), disk_nonce.data(), disk_nonce.size());
  if (n != 64) {
    return false;
  }
  unsigned char diff = 0;
  for (size_t i = 0; i < disk_nonce.size(); ++i) {
    diff |= static_cast<unsigned char>(disk_nonce[i] ^ expected_nonce[i]);
  }
  return diff == 0;
}

bool AssAgentService::IsEnabled() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (IsIsolatedHeadlessWorker()) {
    return true;
  }
  return profile_ && profile_->GetPrefs() &&
         profile_->GetPrefs()->GetBoolean(kPrefAgentEnabled);
}

void AssAgentService::SetEnabled(bool enabled) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (profile_ && profile_->GetPrefs()) {
    profile_->GetPrefs()->SetBoolean(kPrefAgentEnabled, enabled);
  }
}

AgentScope AssAgentService::GetScope() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const std::string scope =
      (profile_ && profile_->GetPrefs() &&
       profile_->GetPrefs()->FindPreference(kPrefAgentScope))
          ? profile_->GetPrefs()->GetString(kPrefAgentScope)
          : std::string();
  if (scope == "localhost") {
    return AgentScope::kLocalhost;
  }
  if (IsIsolatedHeadlessWorker() || scope == "full_session") {
    return AgentScope::kFullSession;
  }
  return AgentScope::kThisTab;
}

bool AssAgentService::IsUrlAllowedForScope(const GURL& url) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!IsAllowedWebUrl(url)) {
    return false;
  }
  if (GetScope() == AgentScope::kLocalhost) {
    return IsLoopbackWebUrl(url);
  }
  return true;
}

bool AssAgentService::IsUrlAllowedForAgent(uint64_t agent_id,
                                           const GURL& url) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!IsUrlAllowedForScope(url)) {
    return false;
  }
  auto it = connections_.find(agent_id);
  if (it == connections_.end()) {
    // Fail closed on unknown agent IDs.
    return false;
  }
  if (it->second->capabilities.domain_allowlist.empty()) {
    return true;
  }
  const std::string& spec = url.spec();
  const std::string& rules = it->second->capabilities.domain_allowlist;
  return ass_agent_host_matches_allowlist(spec.data(), spec.size(),
                                          rules.data(), rules.size());
}

bool AssAgentService::IsUrlAllowedForTab(uint64_t agent_id,
                                         uint32_t tab_id,
                                         const GURL& url) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!IsUrlAllowedForAgent(agent_id, url)) {
    return false;
  }
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  const auto* tag = wc ? AgentTabTag::FromWebContents(wc) : nullptr;
  if (tag && tag->pinned_origin().has_value() &&
      url::Origin::Create(url) != *tag->pinned_origin()) {
    return false;
  }
  return true;
}

bool AssAgentService::IsUrlAllowedForProgram(const std::string& peer_program,
                                             const GURL& url) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!IsUrlAllowedForScope(url)) {
    return false;
  }
  if (peer_program.empty()) {
    return false;
  }
  auto git = client_grants_.find(peer_program);
  if (git == client_grants_.end()) {
    return false;
  }
  if (git->second.capabilities.domain_allowlist.empty()) {
    return true;
  }
  const std::string& spec = url.spec();
  const std::string& rules = git->second.capabilities.domain_allowlist;
  return ass_agent_host_matches_allowlist(spec.data(), spec.size(),
                                          rules.data(), rules.size());
}

size_t AssAgentService::MaxTabsForScope() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return GetScope() == AgentScope::kThisTab ? 1 : kMaxTabsPerAgent;
}

base::WeakPtr<AssAgentService> AssAgentService::GetWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

bool AssAgentService::HasActiveConnection(uint64_t agent_id) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return agent_id != 0 && connections_.contains(agent_id);
}

bool AssAgentService::CanAgentAccessTab(uint64_t agent_id,
                                        content::WebContents* wc,
                                        const AgentTabTag* tag) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = connections_.find(agent_id);
  if (it == connections_.end() || !it->second->approved || it->second->paused) {
    return false;
  }
  if (!it->second->is_internal_replay && !IsEnabled()) {
    return false;
  }
  if (!wc || !tag || tag->taken_over() ||
      taken_over_tabs_.contains(tag->tab_id())) {
    return false;
  }
  if (tag->agent_id() == agent_id) {
    if (!tag->explicitly_shared() && !IsIsolatedHeadlessWorker()) {
      const auto& hooks = GetAgentSpaceHooks();
      if (profile_ && hooks.get_tab_space_id &&
          hooks.is_space_allowed_for_agents) {
        const std::string sp = hooks.get_tab_space_id.Run(wc);
        if (!sp.empty() && !hooks.is_space_allowed_for_agents.Run(profile_, sp)) {
          return false;
        }
      }
    }
    return true;
  }
  if (tag->agent_id() != 0 && connections_.contains(tag->agent_id())) {
    return false;
  }
  const GURL committed = wc->GetLastCommittedURL();
  const GURL effective =
      (committed.is_valid() && !committed.is_empty()) ? committed
                                                      : wc->GetVisibleURL();
  if (!IsAllowedWebUrl(effective) || !IsUrlAllowedForAgent(agent_id, effective)) {
    return false;
  }
  if (tag->explicitly_shared()) {
    if (tag->pinned_origin().has_value() &&
        url::Origin::Create(effective) != *tag->pinned_origin()) {
      return false;
    }
    return tag->shared_with_any_agent() || tag->owner_program().empty() ||
           tag->owner_program() == it->second->peer_program;
  }
  if (tag->space_accessible() && !IsIsolatedHeadlessWorker()) {
    const auto& hooks = GetAgentSpaceHooks();
    if (profile_ && !profile_->IsOffTheRecord() && hooks.get_tab_space_id &&
        hooks.is_space_allowed_for_agents) {
      const std::string sp = hooks.get_tab_space_id.Run(wc);
      return !sp.empty() && hooks.is_space_allowed_for_agents.Run(profile_, sp);
    }
  }
  return false;
}

bool AssAgentService::CheckAccess(uint64_t agent_id,
                                  std::optional<uint32_t> tab_id) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = connections_.find(agent_id);
  if (it == connections_.end() || !it->second->approved || it->second->paused) {
    return false;
  }
  if (!it->second->is_internal_replay && !IsEnabled()) {
    return false;
  }
  if (tab_id.has_value()) {
    if (taken_over_tabs_.contains(*tab_id)) {
      return false;
    }
    content::WebContents* wc = FindWebContentsByTabId(*tab_id);
    if (!wc) {
      return false;
    }
    const auto* tag = AgentTabTag::FromWebContents(wc);
    return CanAgentAccessTab(agent_id, wc, tag);
  }
  return true;
}

bool AssAgentService::ApproveConnection(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!IsEnabled()) {
    return false;
  }
  auto it = connections_.find(agent_id);
  if (it == connections_.end()) {
    return false;
  }
  it->second->approved = true;
  it->second->pending_approval = false;
  if (!it->second->peer_program.empty() &&
      !IsGenericInterpreterProgram(it->second->peer_program)) {
    PersistedClientGrant& grant = client_grants_[it->second->peer_program];
    grant.approved = true;
    grant.paused = it->second->paused;
    grant.client_name = it->second->client_name;
    grant.capabilities = it->second->capabilities;
    // Never auto-persist elevated knowledge/CDP grants across reconnects.
    grant.capabilities.knowledge = false;
    grant.capabilities.cdp = false;
    ReattachTabsForProgram(agent_id, it->second->peer_program);
  }
  AppendAuditLog(agent_id, "connection_approved", std::nullopt,
                 it->second->client_name, "ok");
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  NotifyTabsChanged();
  return true;
}

void AssAgentService::DenyConnection(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  deny_cooldown_until_ = base::TimeTicks::Now() + kDenyCooldown;
  if (auto it = connections_.find(agent_id);
      it != connections_.end() && !it->second->peer_program.empty()) {
    client_grants_.erase(it->second->peer_program);
  }
  AppendAuditLog(agent_id, "connection_denied", std::nullopt, std::string(),
                 "denied");
  CloseConnection(agent_id, /*keep_tabs=*/false);
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
}

void AssAgentService::StopAgent(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::string prog;
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    prog = it->second->peer_program;
  }
  if (!prog.empty()) {
    client_grants_.erase(prog);
  }
  AppendAuditLog(agent_id, "agent_stopped", std::nullopt, std::string(),
                 "stopped");
  // Propagate stop to all sibling connections sharing `prog` and any
  // disconnected CLI tabs owned by `prog`.
  std::vector<uint64_t> to_close;
  to_close.push_back(agent_id);
  if (!prog.empty()) {
    for (const auto& [cid, conn] : connections_) {
      if (cid != agent_id && conn->peer_program == prog) {
        to_close.push_back(cid);
      }
    }
  }
  for (uint64_t cid : to_close) {
    CloseConnection(cid, /*keep_tabs=*/false);
  }
  if (!prog.empty()) {
    for (auto& [tab_id, weak_wc] : tab_index_) {
      if (!weak_wc) {
        continue;
      }
      if (auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
          tag && tag->owner_program() == prog) {
        DropCdpSessionForTab(tab_id);
        InvalidateSnapshotsForTab(tab_id);
        recorded_actions_.erase(tab_id);
        tag->ClearAgent(/*keep_owner_program=*/false);
      }
    }
    NotifyTabsChanged();
  }
}

void AssAgentService::StopAllAgents() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  client_grants_.clear();
  std::vector<uint64_t> ids;
  ids.reserve(connections_.size());
  for (const auto& [id, _] : connections_) {
    ids.push_back(id);
  }
  for (uint64_t id : ids) {
    StopAgent(id);
  }
  // Clear any remaining persisted tabs from disconnected CLI commands too.
  for (auto& [tab_id, weak_wc] : tab_index_) {
    if (!weak_wc) {
      continue;
    }
    if (auto* tag = AgentTabTag::FromWebContents(weak_wc.get())) {
      DropCdpSessionForTab(tab_id);
      tag->ClearAgent(/*keep_owner_program=*/false);
    }
  }
  snapshots_.clear();
  recorded_actions_.clear();
  pending_actions_.clear();
  pending_handoffs_.clear();
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  NotifyTabsChanged();
}

bool AssAgentService::SetAgentPaused(uint64_t agent_id, bool paused) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = connections_.find(agent_id);
  if (it == connections_.end()) {
    return false;
  }
  // Copy fields BEFORE any SendFailedReply (which can close & erase `it`).
  const std::string client_name = it->second->client_name;
  const std::string prog = it->second->peer_program;

  std::vector<uint64_t> target_ids;
  target_ids.push_back(agent_id);
  if (!prog.empty()) {
    for (const auto& [cid, conn] : connections_) {
      if (cid != agent_id && conn->peer_program == prog) {
        target_ids.push_back(cid);
      }
    }
  }
  for (uint64_t cid : target_ids) {
    if (auto cit = connections_.find(cid); cit != connections_.end()) {
      cit->second->paused = paused;
    }
  }
  if (!prog.empty()) {
    if (auto git = client_grants_.find(prog); git != client_grants_.end()) {
      git->second.paused = paused;
    }
  }
  if (paused) {
    std::unordered_set<uint64_t> target_set(target_ids.begin(),
                                            target_ids.end());
    std::vector<std::pair<uint64_t, std::string>> dropped_actions;
    for (auto pit = pending_actions_.begin(); pit != pending_actions_.end();) {
      if (target_set.contains(pit->second.agent_id)) {
        dropped_actions.emplace_back(pit->second.agent_id, pit->second.id_json);
        pit = pending_actions_.erase(pit);
      } else {
        ++pit;
      }
    }
    std::vector<std::pair<uint64_t, std::string>> dropped_handoffs;
    for (auto hit = pending_handoffs_.begin();
         hit != pending_handoffs_.end();) {
      if (target_set.contains(hit->second.agent_id)) {
        dropped_handoffs.emplace_back(hit->second.agent_id,
                                      hit->second.id_json);
        hit = pending_handoffs_.erase(hit);
      } else {
        ++hit;
      }
    }
    for (const auto& [cid, id_js] : dropped_actions) {
      SendFailedReply(cid, id_js,
                      "action cancelled because the agent was paused");
    }
    for (const auto& [cid, id_js] : dropped_handoffs) {
      SendFailedReply(cid, id_js,
                      "session handoff cancelled because the agent was paused");
    }
    if (!dropped_actions.empty() || !dropped_handoffs.empty()) {
      for (Observer& observer : observers_) {
        observer.OnPendingApprovalChanged();
      }
    }
  }
  AppendAuditLog(agent_id, paused ? "agent_paused" : "agent_resumed",
                 std::nullopt, client_name, "ok");
  NotifyTabsChanged();
  return true;
}

void AssAgentService::PauseAllAgents() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  for (auto& [_, grant] : client_grants_) {
    grant.paused = true;
  }
  std::vector<uint64_t> ids;
  for (const auto& [id, conn] : connections_) {
    if (!conn->is_internal_replay && conn->approved && !conn->paused) {
      ids.push_back(id);
    }
  }
  for (uint64_t id : ids) {
    SetAgentPaused(id, true);
  }
}

void AssAgentService::ResumeAllAgents() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  for (auto& [_, grant] : client_grants_) {
    grant.paused = false;
  }
  std::vector<uint64_t> ids;
  for (const auto& [id, conn] : connections_) {
    if (!conn->is_internal_replay && conn->approved && conn->paused) {
      ids.push_back(id);
    }
  }
  for (uint64_t id : ids) {
    SetAgentPaused(id, false);
  }
}

bool AssAgentService::AreAllAgentsPaused() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  bool any_approved = false;
  for (const auto& [_, conn] : connections_) {
    if (conn->is_internal_replay || !conn->approved) {
      continue;
    }
    any_approved = true;
    if (!conn->paused) {
      return false;
    }
  }
  return any_approved;
}

bool AssAgentService::IsAnyAgentWorking() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  for (const auto& [id, conn] : connections_) {
    if (!conn->approved || conn->paused) {
      continue;
    }
    if (conn->in_flight_calls > 0 || CountAgentTabs(id) > 0) {
      return true;
    }
  }
  return false;
}

bool AssAgentService::SetAgentCapabilities(uint64_t agent_id,
                                           const AgentCapabilities& caps) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = connections_.find(agent_id);
  if (it == connections_.end()) {
    return false;
  }
  it->second->capabilities = caps;
  if (!it->second->peer_program.empty() &&
      !IsGenericInterpreterProgram(it->second->peer_program)) {
    if (auto git = client_grants_.find(it->second->peer_program);
        git != client_grants_.end()) {
      git->second.capabilities = caps;
      git->second.capabilities.knowledge = false;
      git->second.capabilities.cdp = false;
    }
  }
  AppendAuditLog(agent_id, "agent_capabilities_updated", std::nullopt,
                 it->second->client_name,
                 base::StringPrintf("spaces=%d,knowledge=%d,handoff=%d,allowlist=%zu",
                                    caps.spaces ? 1 : 0, caps.knowledge ? 1 : 0,
                                    caps.handoff ? 1 : 0,
                                    caps.domain_allowlist.size()));
  NotifyTabsChanged();
  return true;
}

std::vector<AgentConnectionInfo> AssAgentService::ListConnections() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::vector<AgentConnectionInfo> out;
  out.reserve(connections_.size());
  for (const auto& [id, conn] : connections_) {
    if (conn->is_internal_replay) {
      continue;
    }
    AgentConnectionInfo info;
    info.agent_id = id;
    info.client_name = conn->client_name;
    info.peer_program = conn->peer_program;
    info.peer_pid = conn->peer_pid;
    info.approved = conn->approved;
    info.pending_approval = conn->pending_approval;
    info.paused = conn->paused;
    info.capabilities = conn->capabilities;
    info.connected_at = conn->connected_at;
    out.push_back(std::move(info));
  }
  return out;
}

std::optional<PendingHandoffInfo> AssAgentService::GetPendingHandoff() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (pending_handoffs_.empty()) {
    return std::nullopt;
  }
  const PendingHandoffRequest& req = pending_handoffs_.begin()->second;
  PendingHandoffInfo info;
  info.handoff_id = req.handoff_id;
  info.agent_id = req.agent_id;
  info.client_name = req.client_name;
  info.from_space = req.from_space;
  info.to_space = req.to_space;
  info.from_private_space = req.from_private_space;
  info.origins = req.origins;
  return info;
}

bool AssAgentService::ApproveHandoff(uint64_t handoff_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = pending_handoffs_.find(handoff_id);
  if (it == pending_handoffs_.end()) {
    return false;
  }
  PendingHandoffRequest req = std::move(it->second);
  pending_handoffs_.erase(it);
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  auto conn_it = connections_.find(req.agent_id);
  if (!CheckAccess(req.agent_id, std::nullopt) ||
      conn_it == connections_.end() || conn_it->second->paused ||
      !conn_it->second->capabilities.handoff) {
    AppendAuditLog(req.agent_id, "session_handoff_request", std::nullopt,
                   req.from_space + "->" + req.to_space, "revoked_or_paused");
    SendFailedReply(req.agent_id, req.id_json,
                    "agent handoff access was revoked or paused");
    return false;
  }
  const auto& hooks = GetAgentSpaceHooks();
  if (!profile_ || !hooks.copy_cookies_between_spaces || !hooks.has_space ||
      !hooks.is_space_allowed_for_agents ||
      !hooks.has_space.Run(profile_, req.from_space) ||
      !hooks.has_space.Run(profile_, req.to_space) ||
      !hooks.is_space_allowed_for_agents.Run(profile_, req.to_space)) {
    AppendAuditLog(req.agent_id, "session_handoff_request", std::nullopt,
                   req.from_space + "->" + req.to_space, "space_denied");
    SendFailedReply(req.agent_id, req.id_json,
                    "source or destination Space is invalid or does not allow agents");
    return false;
  }
  for (const std::string& o : req.origins) {
    if (!IsUrlAllowedForAgent(req.agent_id, GURL(o))) {
      AppendAuditLog(req.agent_id, "session_handoff_request", std::nullopt, o,
                     "domain_allowlist_denied");
      SendFailedReply(
          req.agent_id, req.id_json,
          "handoff origin blocked by this agent's current domain allowlist or scope");
      return false;
    }
  }
  hooks.copy_cookies_between_spaces.Run(
      profile_, req.from_space, req.to_space, req.origins,
      base::BindOnce(&AssAgentService::OnHandoffCookiesCopied,
                     weak_factory_.GetWeakPtr(), req.agent_id, req.id_json,
                     req.from_space, req.to_space, req.origins));
  return true;
}

void AssAgentService::DenyHandoff(uint64_t handoff_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = pending_handoffs_.find(handoff_id);
  if (it == pending_handoffs_.end()) {
    return;
  }
  PendingHandoffRequest req = std::move(it->second);
  pending_handoffs_.erase(it);
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  AppendAuditLog(req.agent_id, "session_handoff_request", std::nullopt,
                 req.from_space + "->" + req.to_space, "denied");
  base::DictValue payload;
  payload.Set("approved", false);
  payload.Set("from_space", req.from_space);
  payload.Set("to_space", req.to_space);
  SendOkReply(req.agent_id, req.id_json, payload);
}

std::optional<PendingActionInfo> AssAgentService::GetPendingAction() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (pending_actions_.empty()) {
    return std::nullopt;
  }
  const PendingActionRequest& req = pending_actions_.begin()->second;
  PendingActionInfo info;
  info.action_id = req.action_id;
  info.agent_id = req.agent_id;
  info.tab_id = req.tab_id;
  info.client_name = req.client_name;
  info.reason = req.reason;
  info.summary = req.summary;
  info.host = req.host;
  return info;
}

bool AssAgentService::QueuePendingAction(uint64_t agent_id,
                                         uint32_t tab_id,
                                         const std::string& id_json,
                                         const std::string& reason,
                                         const std::string& summary,
                                         const GURL& url,
                                         base::OnceClosure execute_cb) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  for (const auto& [_, existing] : pending_actions_) {
    if (existing.agent_id == agent_id) {
      SendFailedReply(agent_id, id_json,
                      "this agent already has a pending consequential action approval");
      return false;
    }
  }
  auto it = connections_.find(agent_id);
  std::string client_name =
      (it != connections_.end() && !it->second->client_name.empty())
          ? it->second->client_name
          : "Local agent";
  uint64_t aid = next_action_id_++;
  PendingActionRequest req;
  req.action_id = aid;
  req.agent_id = agent_id;
  req.tab_id = tab_id;
  req.id_json = id_json;
  req.client_name = std::move(client_name);
  req.reason = reason;
  req.summary = summary;
  req.host = url.is_valid() ? url.host() : std::string();
  req.execute_cb = std::move(execute_cb);
  pending_actions_.emplace(aid, std::move(req));
  AppendAuditLog(agent_id, "consequential_action_gate", tab_id, url.spec(),
                 "pending_approval:" + reason, "prompted", 0, summary);
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  return true;
}

bool AssAgentService::ApproveAction(uint64_t action_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = pending_actions_.find(action_id);
  if (it == pending_actions_.end()) {
    return false;
  }
  PendingActionRequest req = std::move(it->second);
  pending_actions_.erase(it);
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  auto conn_it = connections_.find(req.agent_id);
  if (!CheckAccess(req.agent_id, req.tab_id) ||
      conn_it == connections_.end() || conn_it->second->paused) {
    SendFailedReply(req.agent_id, req.id_json,
                    "agent access was revoked or paused");
    return false;
  }
  AppendAuditLog(req.agent_id, "consequential_action_gate", req.tab_id,
                 req.host, "approved", "approved", 0, req.summary);
  if (req.execute_cb) {
    std::move(req.execute_cb).Run();
  }
  return true;
}

void AssAgentService::DenyAction(uint64_t action_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = pending_actions_.find(action_id);
  if (it == pending_actions_.end()) {
    return;
  }
  PendingActionRequest req = std::move(it->second);
  pending_actions_.erase(it);
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
  AppendAuditLog(req.agent_id, "consequential_action_gate", req.tab_id,
                 req.host, "denied", "denied", 0, req.summary);
  SendFailedReply(req.agent_id, req.id_json,
                  "consequential action denied by the person");
}

std::optional<AgentTabBannerInfo> AssAgentService::GetAgentTabBannerInfo(
    content::WebContents* web_contents) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!web_contents) {
    return std::nullopt;
  }
  const auto* tag = AgentTabTag::FromWebContents(web_contents);
  if (!tag || tag->agent_id() == 0 || tag->taken_over()) {
    return std::nullopt;
  }
  auto it = connections_.find(tag->agent_id());
  if (it == connections_.end() || !it->second->approved) {
    return std::nullopt;
  }
  AgentTabBannerInfo info;
  info.agent_id = tag->agent_id();
  info.tab_id = tag->tab_id();
  info.client_name = it->second->client_name.empty() ? "Local agent"
                                                     : it->second->client_name;
  info.live_action = it->second->live_action;
  info.paused = it->second->paused;
  info.is_background = false;
  info.active_tab_count = CountAgentTabs(tag->agent_id());
  return info;
}

std::optional<AgentTabBannerInfo> AssAgentService::GetActiveAgentBannerInfo(
    content::WebContents* active_web_contents) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (auto direct = GetAgentTabBannerInfo(active_web_contents)) {
    return direct;
  }
  // Surface an unobtrusive background Whisper Bar when an approved agent is
  // actively working or owns background tabs so the human always has live
  // provenance and one-click Pause / Stop.
  for (const auto& [id, conn] : connections_) {
    if (!conn->approved) {
      continue;
    }
    const size_t tab_count = CountAgentTabs(id);
    if (conn->in_flight_calls == 0 && tab_count == 0 && !conn->paused) {
      continue;
    }
    AgentTabBannerInfo info;
    info.agent_id = id;
    for (const auto& [tid, weak_wc] : tab_index_) {
      if (!weak_wc) {
        continue;
      }
      if (const auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
          tag && tag->agent_id() == id && !tag->taken_over()) {
        info.tab_id = tid;
        break;
      }
    }
    info.client_name =
        conn->client_name.empty() ? "Local agent" : conn->client_name;
    info.live_action = conn->live_action;
    info.paused = conn->paused;
    info.is_background = true;
    info.active_tab_count = tab_count;
    return info;
  }
  return std::nullopt;
}

void AssAgentService::ReattachTabsForProgram(uint64_t agent_id,
                                             const std::string& peer_program) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (peer_program.empty() || IsGenericInterpreterProgram(peer_program)) {
    return;
  }
  const auto& hooks = GetAgentSpaceHooks();
  bool reattached_any = false;
  for (auto& [tab_id, weak_wc] : tab_index_) {
    if (!weak_wc || taken_over_tabs_.contains(tab_id)) {
      continue;
    }
    auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
    if (!tag || tag->taken_over()) {
      continue;
    }
    const bool matches_prog =
        !tag->owner_program().empty() && tag->owner_program() == peer_program;
    const bool matches_shared =
        tag->explicitly_shared() &&
        (tag->shared_with_any_agent() || matches_prog ||
         tag->owner_program().empty());
    if (!matches_prog && !matches_shared) {
      continue;
    }
    const uint64_t old_agent_id = tag->agent_id();
    // Never steal a tab that is currently owned by a live connection!
    if (old_agent_id != 0 && old_agent_id != agent_id &&
        connections_.contains(old_agent_id)) {
      continue;
    }
    const GURL committed = weak_wc->GetLastCommittedURL();
    const GURL effective =
        (committed.is_valid() && !committed.is_empty())
            ? committed
            : weak_wc->GetVisibleURL();
    if (!effective.is_empty() && !IsUrlAllowedForAgent(agent_id, effective)) {
      continue;
    }
    // Do not re-attach non-explicitly-shared tabs in Spaces that no longer
    // allow agents.
    if (!tag->explicitly_shared() && !IsIsolatedHeadlessWorker() && profile_ &&
        hooks.get_tab_space_id && hooks.is_space_allowed_for_agents) {
      const std::string sp = hooks.get_tab_space_id.Run(weak_wc.get());
      if (!sp.empty() && !hooks.is_space_allowed_for_agents.Run(profile_, sp)) {
        continue;
      }
    }
    tag->RebindAgent(agent_id, peer_program);
    // Re-key cached snapshots from old_agent_id (or 0 when disconnected) to
    // the reconnected agent_id so `@eN` refs survive across CLI commands!
    for (uint64_t prev_key : {old_agent_id, static_cast<uint64_t>(0)}) {
      if (prev_key == agent_id) {
        continue;
      }
      auto sit = snapshots_.find({prev_key, tab_id});
      if (sit != snapshots_.end()) {
        CachedTabSnapshot moved = std::move(sit->second);
        snapshots_.erase(sit);
        snapshots_[{agent_id, tab_id}] = std::move(moved);
      }
    }
    EnsureCdpSessionForTab(tab_id);
    reattached_any = true;
  }
  if (reattached_any) {
    NotifyTabsChanged();
  }
}

uint32_t AssAgentService::TagTabForAgent(content::WebContents* web_contents,
                                         uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!web_contents) {
    return 0;
  }
  if (auto* existing = AgentTabTag::FromWebContents(web_contents);
      existing && existing->taken_over()) {
    return 0;
  }
  std::string owner_prog;
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    owner_prog = it->second->peer_program;
  }
  uint32_t tab_id = next_tab_id_++;
  if (tab_id == 0) {
    tab_id = next_tab_id_++;
  }
  AgentTabTag::TagTab(
      web_contents, tab_id, agent_id, owner_prog,
      base::BindRepeating(&AssAgentService::OnTabDocumentChanged,
                          weak_factory_.GetWeakPtr(), tab_id));
  tab_index_[tab_id] = web_contents->GetWeakPtr();
  NotifyTabsChanged();
  return tab_id;
}

uint32_t AssAgentService::ShareTabWithAgent(content::WebContents* web_contents,
                                            uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!web_contents || !IsEnabled()) {
    return 0;
  }
  if (agent_id != 0 && !CheckAccess(agent_id, std::nullopt)) {
    return 0;
  }
  const GURL committed = web_contents->GetLastCommittedURL();
  const GURL url =
      (committed.is_valid() && !committed.is_empty())
          ? committed
          : web_contents->GetVisibleURL();
  if (!IsAllowedWebUrl(url) ||
      (agent_id != 0 ? !IsUrlAllowedForAgent(agent_id, url)
                     : !IsUrlAllowedForScope(url))) {
    return 0;
  }
  if (agent_id != 0 && CountAgentTabs(agent_id) >= kMaxTabsPerAgent) {
    return 0;
  }
  // Never steal a tab that is already actively owned by another live agent.
  if (auto* existing = AgentTabTag::FromWebContents(web_contents)) {
    if (existing->agent_id() != 0 && !existing->taken_over() &&
        connections_.contains(existing->agent_id()) &&
        existing->agent_id() != agent_id) {
      return 0;
    }
    const uint32_t old_tab_id = existing->tab_id();
    taken_over_tabs_.erase(old_tab_id);
    DropCdpSessionForTab(old_tab_id);
    InvalidateSnapshotsForTab(old_tab_id);
    web_contents->RemoveUserData(AgentTabTag::UserDataKey());
  }
  std::string owner_prog;
  bool share_with_any = false;
  if (agent_id == 0) {
    std::string sole_prog;
    size_t approved_grants = 0;
    for (const auto& [prog, grant] : client_grants_) {
      if (grant.approved && !grant.paused) {
        sole_prog = prog;
        ++approved_grants;
      }
    }
    if (approved_grants == 1) {
      owner_prog = sole_prog;
    }
    // Explicit user share in the tab menu works immediately with transient
    // `ass` CLI commands and future approved MCP clients without waiting on an
    // open socket at click time.
    share_with_any = true;
  }
  uint32_t tab_id = TagTabForAgent(web_contents, agent_id);
  if (tab_id != 0) {
    if (auto* tag = AgentTabTag::FromWebContents(web_contents)) {
      if (!owner_prog.empty()) {
        tag->RebindAgent(agent_id, owner_prog);
      }
      tag->SetSharedWithAnyAgent(share_with_any);
      // If this tab lives in a Space where agents are NOT generally allowed
      // (e.g. Personal Space), pin it strictly to the shared origin so the
      // agent cannot pivot across the human's Personal StoragePartition.
      const auto& hooks = GetAgentSpaceHooks();
      bool space_allows = false;
      if (profile_ && hooks.get_tab_space_id &&
          hooks.is_space_allowed_for_agents) {
        const std::string sp = hooks.get_tab_space_id.Run(web_contents);
        space_allows =
            !sp.empty() && hooks.is_space_allowed_for_agents.Run(profile_, sp);
      }
      tag->SetExplicitlyShared(
          space_allows ? std::nullopt
                       : std::optional<url::Origin>(url::Origin::Create(url)));
    }
    if (agent_id != 0) {
      EnsureCdpSessionForTab(tab_id);
    }
    NotifyTabsChanged();
    AppendAuditLog(agent_id, "share_tab", tab_id, url.spec(), "shared");
  }
  return tab_id;
}

void AssAgentService::UnshareTabWithAgent(content::WebContents* web_contents) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!web_contents) {
    return;
  }
  if (auto tid = GetTabId(web_contents)) {
    TakeOverTab(*tid);
  }
}

uint32_t AssAgentService::EnsureSpaceAccessibleTab(
    content::WebContents* web_contents) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!web_contents || !IsEnabled()) {
    return 0;
  }
  if (auto* existing = AgentTabTag::FromWebContents(web_contents)) {
    if (existing->taken_over() || taken_over_tabs_.contains(existing->tab_id())) {
      return 0;
    }
    existing->SetSpaceAccessible(true);
    tab_index_[existing->tab_id()] = web_contents->GetWeakPtr();
    return existing->tab_id();
  }
  uint32_t tab_id = next_tab_id_++;
  if (tab_id == 0) {
    tab_id = next_tab_id_++;
  }
  AgentTabTag::TagTab(
      web_contents, tab_id, 0, std::string(),
      base::BindRepeating(&AssAgentService::OnTabDocumentChanged,
                          weak_factory_.GetWeakPtr(), tab_id));
  if (auto* tag = AgentTabTag::FromWebContents(web_contents)) {
    tag->SetSpaceAccessible(true);
  }
  tab_index_[tab_id] = web_contents->GetWeakPtr();
  return tab_id;
}

bool AssAgentService::EnsureTabBoundForAgent(uint64_t agent_id,
                                             uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!CheckAccess(agent_id, tab_id)) {
    return false;
  }
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  auto* tag = wc ? AgentTabTag::FromWebContents(wc) : nullptr;
  if (!wc || !tag) {
    return false;
  }
  if (tag->agent_id() != agent_id) {
    const uint64_t old_agent_id = tag->agent_id();
    std::string prog;
    if (auto it = connections_.find(agent_id); it != connections_.end()) {
      prog = it->second->peer_program;
    }
    tag->RebindAgent(agent_id, prog);
    for (uint64_t prev_key : {old_agent_id, static_cast<uint64_t>(0)}) {
      if (prev_key == agent_id) {
        continue;
      }
      auto sit = snapshots_.find({prev_key, tab_id});
      if (sit != snapshots_.end() &&
          !snapshots_.contains({agent_id, tab_id})) {
        CachedTabSnapshot moved = std::move(sit->second);
        snapshots_.erase(sit);
        snapshots_[{agent_id, tab_id}] = std::move(moved);
      }
    }
    EnsureCdpSessionForTab(tab_id);
    NotifyTabsChanged();
  }
  return true;
}

content::WebContents* AssAgentService::FindWebContentsByTabId(
    uint32_t tab_id) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = tab_index_.find(tab_id);
  if (it == tab_index_.end()) {
    return nullptr;
  }
  return it->second.get();
}

size_t AssAgentService::CountAgentTabs(uint64_t agent_id) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  size_t count = 0;
  for (const auto& [tab_id, weak_wc] : tab_index_) {
    if (!weak_wc || taken_over_tabs_.contains(tab_id)) {
      continue;
    }
    const auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
    if (tag && tag->agent_id() == agent_id && !tag->taken_over()) {
      ++count;
    }
  }
  return count;
}

void AssAgentService::TakeOverTab(uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  taken_over_tabs_.insert(tab_id);
  CancelPendingActionsForTab(tab_id, "action cancelled because the person took over this tab");
  recorded_actions_.erase(tab_id);
  DropCdpSessionForTab(tab_id);
  std::erase_if(snapshots_,
                [tab_id](const auto& kv) { return kv.first.second == tab_id; });
  if (content::WebContents* wc = FindWebContentsByTabId(tab_id)) {
    if (auto* tag = AgentTabTag::FromWebContents(wc)) {
      uint64_t prior_agent = tag->agent_id();
      tag->MarkTakenOver();
      AppendAuditLog(prior_agent, "take_over_tab", tab_id,
                     wc->GetVisibleURL().spec(), "taken_over");
    }
  }
  NotifyTabsChanged();
}

void AssAgentService::RevokeTabsInSpace(std::string_view space_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const auto& hooks = GetAgentSpaceHooks();
  if (!hooks.get_tab_space_id || space_id.empty()) {
    return;
  }
  bool revoked_any = false;
  for (auto& [tab_id, weak_wc] : tab_index_) {
    if (!weak_wc) {
      continue;
    }
    auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
    if (!tag || tag->explicitly_shared()) {
      continue;
    }
    if (hooks.get_tab_space_id.Run(weak_wc.get()) != space_id) {
      continue;
    }
    uint64_t prior_agent = tag->agent_id();
    CancelPendingActionsForTab(
        tab_id, "action cancelled because agent access was disabled for this Space");
    DropCdpSessionForTab(tab_id);
    InvalidateSnapshotsForTab(tab_id);
    recorded_actions_.erase(tab_id);
    tag->ClearAgent(/*keep_owner_program=*/false);
    AppendAuditLog(prior_agent, "space_access_revoked", tab_id,
                   std::string(space_id), "revoked");
    revoked_any = true;
  }
  if (revoked_any) {
    NotifyTabsChanged();
  }
}

void AssAgentService::CancelPendingActionsForTab(uint32_t tab_id,
                                                 const std::string& reason) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::vector<std::pair<uint64_t, std::string>> dropped;
  for (auto it = pending_actions_.begin(); it != pending_actions_.end();) {
    if (it->second.tab_id == tab_id) {
      dropped.emplace_back(it->second.agent_id, it->second.id_json);
      it = pending_actions_.erase(it);
    } else {
      ++it;
    }
  }
  if (dropped.empty()) {
    return;
  }
  for (const auto& [aid, id_js] : dropped) {
    SendFailedReply(aid, id_js, reason);
  }
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
}

void AssAgentService::OnTabDocumentChanged(uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  InvalidateSnapshotsForTab(tab_id);
  CancelPendingActionsForTab(
      tab_id, "consequential action cancelled because the page changed");
}

void AssAgentService::InvalidateTabSnapshot(uint64_t agent_id,
                                            uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  snapshots_.erase({agent_id, tab_id});
}

void AssAgentService::InvalidateSnapshotsForTab(uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::erase_if(snapshots_,
                [tab_id](const auto& kv) { return kv.first.second == tab_id; });
}

void AssAgentService::EnsureCdpSessionForTab(uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (cdp_sessions_.contains(tab_id)) {
    return;
  }
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  if (!wc) {
    return;
  }
  cdp_sessions_[tab_id] = std::make_unique<AsyncTabCdpSession>(wc);
}

void AssAgentService::DropCdpSessionForTab(uint32_t tab_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Extract before destruction so teardown never re-enters a mutating map.
  auto node = cdp_sessions_.extract(tab_id);
  (void)node;
}

void AssAgentService::SendCdpCommandAsync(uint32_t tab_id,
                                          const std::string& method,
                                          base::DictValue params,
                                          base::TimeDelta timeout,
                                          CdpCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  EnsureCdpSessionForTab(tab_id);
  auto it = cdp_sessions_.find(tab_id);
  if (it == cdp_sessions_.end()) {
    if (callback && base::SequencedTaskRunner::HasCurrentDefault()) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(std::move(callback), false, std::string()));
    }
    return;
  }
  it->second->SendCommand(method, std::move(params), timeout,
                          std::move(callback));
}

void AssAgentService::AppendAuditLog(uint64_t agent_id,
                                     const std::string& tool,
                                     std::optional<uint32_t> tab_id,
                                     const std::string& url,
                                     const std::string& outcome,
                                     std::string_view hitl,
                                     int64_t tokens_saved,
                                     std::string_view detail) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!profile_ || !log_task_runner_) {
    return;
  }
  const base::Time now = base::Time::Now();
  const std::string iso_time = FormatTimeIso8601(now);
  std::string client_name;
  int64_t latency_ms = 0;
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    client_name = it->second->client_name;
    if (!it->second->call_started_at.is_null()) {
      latency_ms = std::max<int64_t>(
          0,
          (base::TimeTicks::Now() - it->second->call_started_at).InMilliseconds());
    }
  }
  std::string domain;
  if (!url.empty()) {
    GURL parsed(url);
    if (parsed.is_valid() && parsed.has_host()) {
      domain = std::string(parsed.host());
      if (parsed.has_port()) {
        domain.push_back(':');
        domain.append(parsed.port());
      }
    }
  }

  base::DictValue entry;
  entry.Set("time", iso_time);
  entry.Set("ts_ms",
            static_cast<double>(now.InMillisecondsSinceUnixEpoch()));
  entry.Set("agent_id", base::NumberToString(agent_id));
  entry.Set("tool", tool);
  if (!client_name.empty()) {
    entry.Set("client", client_name);
  }
  if (!domain.empty()) {
    entry.Set("domain", domain);
  }
  if (latency_ms > 0) {
    entry.Set("latency_ms", static_cast<double>(latency_ms));
  }
  if (tokens_saved > 0) {
    entry.Set("tokens_saved", static_cast<double>(tokens_saved));
  }
  if (!hitl.empty()) {
    entry.Set("hitl", std::string(hitl));
  }
  if (!detail.empty()) {
    entry.Set("detail", SanitizePeerText(detail, 120));
  }
  if (tab_id.has_value()) {
    entry.Set("tab", base::NumberToString(*tab_id));
    entry.Set("tab_id", static_cast<int>(*tab_id));
  }
  std::string sanitized_url = SanitizeAuditUrl(url);
  if (!sanitized_url.empty()) {
    entry.Set("url", sanitized_url);
  }
  entry.Set("outcome", outcome);
  std::string line;
  if (!base::JSONWriter::Write(entry, &line)) {
    return;
  }
  log_task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WriteAuditLineOnPool,
                     profile_->GetPath().AppendASCII(kAgentAuditLogFileName),
                     std::move(line)));

  base::DictValue ui_entry;
  ui_entry.Set("time", iso_time);
  ui_entry.Set("agent_id", base::NumberToString(agent_id));
  ui_entry.Set("tool", tool);
  if (tab_id.has_value()) {
    ui_entry.Set("tab", base::NumberToString(*tab_id));
  }
  if (!sanitized_url.empty()) {
    ui_entry.Set("address", sanitized_url);
  }
  ui_entry.Set("outcome", outcome);
  if (!client_name.empty()) {
    ui_entry.Set("client", client_name);
  }
  if (!domain.empty()) {
    ui_entry.Set("domain", domain);
  }
  if (latency_ms > 0) {
    ui_entry.Set("latency_ms", static_cast<int>(latency_ms));
  }
  if (tokens_saved > 0) {
    ui_entry.Set("tokens_saved", static_cast<int>(tokens_saved));
  }
  if (!hitl.empty()) {
    ui_entry.Set("hitl", std::string(hitl));
  }
  if (!detail.empty()) {
    ui_entry.Set("detail", SanitizePeerText(detail, 120));
  }
  for (Observer& observer : observers_) {
    observer.OnAgentAuditEvent(ui_entry);
  }
}

void AssAgentService::Shutdown() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Cancel any active in-process replays before tearing down connections.
  std::vector<uint64_t> active_replays;
  active_replays.reserve(internal_replay_jobs_.size());
  for (const auto& [rid, _] : internal_replay_jobs_) {
    active_replays.push_back(rid);
  }
  for (uint64_t rid : active_replays) {
    FinishInternalReplayJob(rid, false, "Browser shutting down");
  }
  // Stop listener and close client connections FIRST so no new RPCs arrive
  // while sessions/waiters are being torn down.
  StopSocketListener();
  browser_collection_observation_.Reset();
  pref_registrar_.RemoveAll();
  auto old_waiters = std::move(waiters_);
  waiters_.clear();
  pending_handoffs_.clear();
  pending_actions_.clear();
  history_task_tracker_.TryCancelAll();
  auto old_cdp = std::move(cdp_sessions_);
  cdp_sessions_.clear();
  snapshots_.clear();
  old_waiters.clear();
  old_cdp.clear();
}

void AssAgentService::OnBrowserCreated(BrowserWindowInterface* browser) {}

void AssAgentService::OnBrowserClosed(BrowserWindowInterface* browser) {
  std::erase_if(tab_index_, [](const auto& pair) { return !pair.second; });
  std::vector<uint32_t> stale_ids;
  for (const auto& [tab_id, session] : cdp_sessions_) {
    if (!tab_index_.contains(tab_id)) {
      stale_ids.push_back(tab_id);
    }
  }
  for (uint32_t id : stale_ids) {
    DropCdpSessionForTab(id);
  }
}

void AssAgentService::OnEnabledPrefChanged() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const bool enabled = IsEnabled();
  if (enabled) {
    if (const auto& hooks = GetAgentSpaceHooks();
        profile_ && hooks.ensure_agent_space) {
      hooks.ensure_agent_space.Run(profile_);
    }
    StartSocketListener();
  } else {
    StopSocketListener();
  }
  for (Observer& observer : observers_) {
    observer.OnAgentAccessChanged(enabled);
  }
}

void AssAgentService::OnScopePrefChanged() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  NotifyTabsChanged();
}

void AssAgentService::UpdateRuntimeManifest(bool register_entry) {
  if (!profile_ || !log_task_runner_) {
    return;
  }
  std::optional<base::FilePath> manifest = ResolveRuntimeManifestPath();
  if (!manifest.has_value()) {
    return;
  }
  const std::string profile_key = profile_->GetBaseName().AsUTF8Unsafe();
  log_task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&UpdateRuntimeManifestOnPool, *manifest,
                     profile_key.empty() ? "Default" : profile_key,
                     profile_->GetPath().AsUTF8Unsafe(),
                     socket_path_.AsUTF8Unsafe(), static_cast<int>(getpid()),
                     register_entry));
}

void AssAgentService::StartSocketListener() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (listen_fd_.is_valid() || !profile_) {
    return;
  }
  base::FilePath path = ResolveSocketPathForProfile(profile_->GetPath());
  if (!PrepareSocketPath(path)) {
    return;
  }

  base::ScopedFD fd(socket(AF_UNIX, SOCK_STREAM, 0));
  if (!fd.is_valid() || !SetCloexecAndNonBlocking(fd.get())) {
    return;
  }

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  const std::string& raw = path.value();
  base::as_writable_byte_span(addr.sun_path)
      .copy_prefix_from(base::as_byte_span(raw));
#if BUILDFLAG(IS_MAC)
  addr.sun_len = static_cast<uint8_t>(offsetof(sockaddr_un, sun_path) +
                                      raw.size() + 1);
#endif
  if (bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    PLOG(WARNING) << "AssAgent: failed to bind agent.sock";
    return;
  }

  // Enforce mode 0600 before calling listen() so no peer can connect first.
  if (fchmodat(AT_FDCWD, raw.c_str(), 0600, AT_SYMLINK_NOFOLLOW) != 0) {
    unlink(raw.c_str());
    return;
  }
  struct stat st {};
  if (lstat(raw.c_str(), &st) != 0 || !S_ISSOCK(st.st_mode) ||
      (st.st_mode & 07777) != 0600) {
    unlink(raw.c_str());
    return;
  }
  if (listen(fd.get(), kListenBacklog) != 0) {
    RemoveSocketIfUnchanged(path, st.st_dev, st.st_ino);
    return;
  }

  socket_path_ = path;
  socket_dev_ = static_cast<uint64_t>(st.st_dev);
  socket_ino_ = static_cast<uint64_t>(st.st_ino);
  listen_fd_ = std::move(fd);
  accept_watcher_ = base::FileDescriptorWatcher::WatchReadable(
      listen_fd_.get(),
      base::BindRepeating(&AssAgentService::OnListenerReadable,
                          weak_factory_.GetWeakPtr()));
  UpdateRuntimeManifest(/*register_entry=*/true);
}

void AssAgentService::StopSocketListener() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const bool had_socket = !socket_path_.empty();
  accept_watcher_.reset();
  listen_fd_.reset();
  RemoveSocketIfUnchanged(socket_path_, socket_dev_, socket_ino_);
  socket_path_.clear();
  socket_dev_ = 0;
  socket_ino_ = 0;
  if (had_socket) {
    UpdateRuntimeManifest(/*register_entry=*/false);
  }
  StopAllAgents();
}

void AssAgentService::OnListenerReadable() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  AcceptPendingConnections();
}

void AssAgentService::AcceptPendingConnections() {
  while (listen_fd_.is_valid()) {
    int raw_client = accept(listen_fd_.get(), nullptr, nullptr);
    if (raw_client < 0) {
      if (errno == EMFILE || errno == ENFILE) {
        LOG(WARNING) << "AssAgent: accept hit transient fd limit";
      }
      break;
    }
    base::ScopedFD client_fd(raw_client);
    if (connections_.size() >= kMaxConnections ||
        !SetCloexecAndNonBlocking(client_fd.get())) {
      continue;
    }
    if (!VerifyPeerUid(client_fd.get())) {
      LOG(WARNING) << "AssAgent: rejected peer with mismatched UID";
      continue;
    }
    auto [pid, prog] = InspectPeerProcess(client_fd.get());
    if (pid <= 0) {
      LOG(WARNING) << "AssAgent: rejected peer with unverifiable PID";
      continue;
    }

    auto conn = std::make_unique<SocketConnection>();
    conn->agent_id = next_agent_id_++;
    conn->peer_pid = pid;
    conn->peer_program = std::move(prog);
    conn->connected_at = base::Time::Now();
    conn->fd = std::move(client_fd);
    conn->session.reset(ass_agent_session_new());
    if (!conn->session) {
      continue;
    }
    bool restored_grant = false;
    if (!conn->peer_program.empty() &&
        !IsGenericInterpreterProgram(conn->peer_program)) {
      if (auto git = client_grants_.find(conn->peer_program);
          git != client_grants_.end() && git->second.approved) {
        conn->approved = true;
        conn->paused = git->second.paused;
        conn->capabilities = git->second.capabilities;
        conn->capabilities.knowledge = false;
        conn->capabilities.cdp = false;
        conn->client_name = git->second.client_name;
        restored_grant = true;
      }
    }
    conn->watcher = base::FileDescriptorWatcher::WatchReadable(
        conn->fd.get(),
        base::BindRepeating(&AssAgentService::OnClientReadable,
                            weak_factory_.GetWeakPtr(), conn->agent_id));
    uint64_t id = conn->agent_id;
    std::string prog_copy = conn->peer_program;
    connections_[id] = std::move(conn);
    if (restored_grant) {
      ReattachTabsForProgram(id, prog_copy);
    }
    AppendAuditLog(id, "connected", std::nullopt, std::string(),
                   "pid=" + base::NumberToString(pid));
  }
}

void AssAgentService::OnClientReadable(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = connections_.find(agent_id);
  if (it == connections_.end()) {
    return;
  }
  SocketConnection* conn = it->second.get();
  char buf[8192];
  bool peer_eof = false;
  for (;;) {
    ssize_t n = recv(conn->fd.get(), buf, sizeof(buf), 0);
    if (n > 0) {
      conn->read_buffer.append(buf, static_cast<size_t>(n));
      if (conn->read_buffer.size() > kMaxLineBytes + 1) {
        CloseConnection(agent_id, /*keep_tabs=*/true);
        return;
      }
      continue;
    }
    if (n == 0) {
      peer_eof = true;
      break;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      break;
    }
    CloseConnection(agent_id, /*keep_tabs=*/true);
    return;
  }

  base::WeakPtr<AssAgentService> weak_self = weak_factory_.GetWeakPtr();
  ProcessBufferedLines(agent_id);
  if (peer_eof && weak_self && connections_.contains(agent_id)) {
    CloseConnection(agent_id, /*keep_tabs=*/true);
  }
}

void AssAgentService::ProcessBufferedLines(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  size_t processed = 0;
  for (; processed < kMaxLinesPerReadableTick; ++processed) {
    auto it = connections_.find(agent_id);
    if (it == connections_.end()) {
      return;
    }
    SocketConnection* conn = it->second.get();
    size_t nl = conn->read_buffer.find('\n');
    if (nl == std::string::npos) {
      return;
    }
    std::string line = conn->read_buffer.substr(0, nl);
    conn->read_buffer.erase(0, nl + 1);
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    base::WeakPtr<AssAgentService> weak_self = weak_factory_.GetWeakPtr();
    HandleRpcLine(agent_id, line);
    if (!weak_self) {
      return;
    }
  }
  if (auto it = connections_.find(agent_id);
      it != connections_.end() &&
      it->second->read_buffer.find('\n') != std::string::npos) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&AssAgentService::ProcessBufferedLines,
                                  weak_factory_.GetWeakPtr(), agent_id));
  }
}

void AssAgentService::HandleRpcLine(uint64_t agent_id,
                                    const std::string& line) {
  auto it = connections_.find(agent_id);
  if (it == connections_.end() || !it->second->session) {
    return;
  }
  SocketConnection* conn = it->second.get();

  ScopedAgentBytes out;
  int32_t rc = ass_agent_session_step(conn->session.get(), line.data(),
                                      line.size(), out.out_ptr(),
                                      out.out_len());
  if (rc != 0 || out.empty()) {
    CloseConnection(agent_id, /*keep_tabs=*/true);
    return;
  }
  auto parsed = base::JSONReader::Read(out.as_string_view(), base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    CloseConnection(agent_id, /*keep_tabs=*/true);
    return;
  }
  const base::DictValue& env = parsed->GetDict();
  const std::string* kind = env.FindString("kind");
  if (!kind || *kind == "nothing") {
    return;
  }
  if (*kind == "reply") {
    if (const std::string* reply = env.FindString("line")) {
      WriteLineToClient(agent_id, *reply);
    }
    return;
  }
  if (*kind == "initialized") {
    conn->initialized = true;
    if (const std::string* name = env.FindString("name")) {
      conn->client_name = SanitizePeerText(*name, kMaxPeerProgramBytes);
    }
    if (const std::string* reply = env.FindString("line")) {
      WriteLineToClient(agent_id, *reply);
    }
    return;
  }
  if (*kind == "refused") {
    const std::string* tool = env.FindString("tool");
    const std::string* err = env.FindString("error");
    std::optional<int> tab = env.FindInt("tab");
    if (conn->approved) {
      AppendAuditLog(
          agent_id, tool ? *tool : "unknown",
          tab && *tab > 0
              ? std::optional<uint32_t>(static_cast<uint32_t>(*tab))
              : std::nullopt,
          std::string(), err ? *err : "refused");
    } else if (++conn->unapproved_refusals > kMaxUnapprovedRefusals) {
      CloseConnection(agent_id, /*keep_tabs=*/false);
      return;
    }
    if (const std::string* reply = env.FindString("line")) {
      WriteLineToClient(agent_id, *reply);
    }
    return;
  }
  if (*kind == "end") {
    if (const std::string* reply = env.FindString("line")) {
      WriteLineToClient(agent_id, *reply);
    }
    CloseConnection(agent_id, /*keep_tabs=*/true);
    return;
  }
  if (*kind != "call") {
    return;
  }

  const base::Value* id_val = env.Find("id");
  const std::string* tool = env.FindString("tool");
  const base::DictValue* args = env.FindDict("args");
  if (!id_val || !tool || !args) {
    return;
  }
  std::string id_json;
  if (!base::JSONWriter::Write(*id_val, &id_json)) {
    return;
  }

  if (!conn->approved && IsIsolatedHeadlessWorker()) {
    conn->approved = true;
    conn->pending_approval = false;
    conn->capabilities.cdp = true;
    if (!conn->peer_program.empty() &&
        !IsGenericInterpreterProgram(conn->peer_program)) {
      PersistedClientGrant& grant = client_grants_[conn->peer_program];
      grant.approved = true;
      grant.paused = false;
      grant.client_name = conn->client_name;
      grant.capabilities = conn->capabilities;
      grant.capabilities.knowledge = false;
      grant.capabilities.cdp = false;
      ReattachTabsForProgram(agent_id, conn->peer_program);
    }
    AppendAuditLog(agent_id, "worker_auto_approved", std::nullopt,
                   conn->client_name, "ok");
  }

  if (!conn->approved) {
    if (base::TimeTicks::Now() >= deny_cooldown_until_ &&
        !conn->pending_approval) {
      conn->pending_approval = true;
      for (Observer& observer : observers_) {
        observer.OnPendingApprovalChanged();
      }
    }
    SendFailedReply(
        agent_id, id_json,
        "the person has not allowed this agent; they answer in the sidebar of ass");
    return;
  }

  if (conn->paused) {
    AppendAuditLog(agent_id, *tool, std::nullopt, std::string(), "paused");
    SendFailedReply(agent_id, id_json,
                    "this agent is paused by the person; wait until resumed");
    return;
  }

  // Track active tool call & human-readable live provenance for Whisper Bar / Agents menu.
  std::string live_label = *tool;
  if (*tool == "tab_open" || *tool == "tab_navigate") {
    if (const std::string* u = args->FindString("address")) {
      GURL g(*u);
      live_label = std::string(*tool == "tab_open" ? "Opening " : "Navigating to ") +
                   std::string(g.is_valid() && !g.host().empty() ? g.host() : "page");
    }
  } else if (*tool == "tab_read") {
    live_label = "Reading page";
  } else if (*tool == "tab_snapshot") {
    live_label = "Scanning controls";
  } else if (*tool == "tab_click") {
    live_label = "Clicking control";
  } else if (*tool == "tab_type") {
    live_label = "Typing into field";
  } else if (*tool == "tab_key") {
    live_label = "Pressing key";
  } else if (*tool == "tab_scroll") {
    live_label = "Scrolling page";
  } else if (*tool == "tab_screenshot") {
    live_label = "Capturing screenshot";
  } else if (*tool == "webmcp_call_tool") {
    if (const std::string* wn = args->FindString("name")) {
      live_label = "Calling " + SanitizePeerText(*wn, 32);
    }
  }
  BeginAgentToolCall(agent_id, live_label);
  DispatchToolCall(agent_id, id_json, *tool, *args);
}

void AssAgentService::DispatchToolCall(uint64_t agent_id,
                                       const std::string& id_json,
                                       const std::string& tool,
                                       const base::DictValue& args) {
  BrowserWindowInterface* browser = nullptr;
  if (profile_) {
    if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
      browser = collection->FindTabbedBrowser(/*match_original_profiles=*/false);
    }
  }
  if (!browser) {
    SendFailedReply(agent_id, id_json, "no window is open");
    return;
  }

  if (tool == "browser_metrics") {
    size_t window_count = 0;
    size_t total_tabs = 0;
    if (profile_) {
      if (auto* collection = ProfileBrowserCollection::GetForProfile(profile_)) {
        collection->ForEach([&](BrowserWindowInterface* b) {
          ++window_count;
          if (b && b->GetTabStripModel()) {
            total_tabs += static_cast<size_t>(b->GetTabStripModel()->count());
          }
          return true;
        });
      }
    }
    size_t space_count = 0;
    std::string active_space;
    if (const auto& hooks = GetAgentSpaceHooks();
        profile_ && hooks.list_spaces) {
      base::ListValue spaces = hooks.list_spaces.Run(profile_, browser);
      space_count = spaces.size();
      for (const base::Value& item : spaces) {
        if (const base::DictValue* sp = item.GetIfDict()) {
          if (sp->FindBool("active").value_or(false)) {
            if (const std::string* sid = sp->FindString("id")) {
              active_space = *sid;
            }
          }
        }
      }
    }
    base::DictValue payload;
    payload.Set("version", "158.0.8127.109");
    payload.Set("windows", static_cast<int>(window_count));
    payload.Set("tabs", static_cast<int>(total_tabs));
    payload.Set("agent_tabs", static_cast<int>(CountAgentTabs(agent_id)));
    payload.Set("spaces", static_cast<int>(space_count));
    if (!active_space.empty()) {
      payload.Set("active_space", active_space);
    }
    payload.Set("connected_agents", static_cast<int>(connections_.size()));
    AppendAuditLog(agent_id, "browser_metrics", std::nullopt, std::string(),
                   "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  auto conn_it = connections_.find(agent_id);
  const AgentCapabilities caps = conn_it != connections_.end()
                                     ? conn_it->second->capabilities
                                     : AgentCapabilities{};

  if (tool == "space_list") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(agent_id, id_json,
                      "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    const auto& hooks = GetAgentSpaceHooks();
    if (!profile_ || !hooks.list_spaces) {
      SendFailedReply(agent_id, id_json, "Spaces are unavailable");
      return;
    }
    base::DictValue payload;
    payload.Set("spaces", hooks.list_spaces.Run(profile_, browser));
    AppendAuditLog(agent_id, tool, std::nullopt, std::string(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "space_create") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(agent_id, id_json,
                      "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    const auto& hooks = GetAgentSpaceHooks();
    if (!profile_ || !hooks.create_space) {
      SendFailedReply(agent_id, id_json, "Spaces are unavailable");
      return;
    }
    std::string err;
    base::DictValue created = hooks.create_space.Run(profile_, args, &err);
    if (!err.empty() || created.empty()) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     err.empty() ? "failed" : err);
      SendFailedReply(agent_id, id_json,
                      err.empty() ? "could not create Space" : err);
      return;
    }
    const std::string* sid = created.FindString("id");
    AppendAuditLog(agent_id, tool, std::nullopt, sid ? *sid : std::string(),
                   "ok");
    SendOkReply(agent_id, id_json, created);
    return;
  }

  if (tool == "space_update") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(agent_id, id_json,
                      "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    const auto& hooks = GetAgentSpaceHooks();
    if (!profile_ || !hooks.update_space) {
      SendFailedReply(agent_id, id_json, "Spaces are unavailable");
      return;
    }
    std::string err;
    base::DictValue updated = hooks.update_space.Run(profile_, args, &err);
    if (!err.empty() || updated.empty()) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     err.empty() ? "failed" : err);
      SendFailedReply(agent_id, id_json,
                      err.empty() ? "could not update Space" : err);
      return;
    }
    const std::string* sid = updated.FindString("id");
    AppendAuditLog(agent_id, tool, std::nullopt, sid ? *sid : std::string(),
                   "ok");
    SendOkReply(agent_id, id_json, updated);
    return;
  }

  if (tool == "space_switch") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(agent_id, id_json,
                      "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    const std::string* space = args.FindString("space");
    const auto& hooks = GetAgentSpaceHooks();
    if (!space || !hooks.switch_space) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    std::string err;
    if (!hooks.switch_space.Run(browser, *space, &err)) {
      AppendAuditLog(agent_id, tool, std::nullopt, *space,
                     err.empty() ? "failed" : err);
      SendFailedReply(agent_id, id_json,
                      err.empty() ? "could not switch Space" : err);
      return;
    }
    base::DictValue payload;
    payload.Set("space", *space);
    payload.Set("switched", true);
    AppendAuditLog(agent_id, tool, std::nullopt, *space, "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "history_query") {
    if (!caps.knowledge) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Knowledge capability is off by default; enable it for this agent in ass://agents");
      return;
    }
    const std::string* query = args.FindString("query");
    size_t limit = static_cast<size_t>(
        std::clamp(args.FindInt("limit").value_or(50), 1, 200));
    const auto& hooks = GetAgentSpaceHooks();
    if (!profile_ || !query || !hooks.query_history) {
      SendFailedReply(agent_id, id_json, "history query is unavailable");
      return;
    }
    hooks.query_history.Run(
        profile_, *query, limit, &history_task_tracker_,
        base::BindOnce(
            [](base::WeakPtr<AssAgentService> self, uint64_t aid,
               std::string id_js, base::ListValue items) {
              if (!self) {
                return;
              }
              if (!self->CheckAccess(aid, std::nullopt)) {
                self->SendFailedReply(aid, id_js, "access_revoked");
                return;
              }
              base::DictValue payload;
              payload.Set("entries", std::move(items));
              self->AppendAuditLog(aid, "history_query", std::nullopt,
                                   std::string(), "ok");
              self->SendOkReply(aid, id_js, payload);
            },
            weak_factory_.GetWeakPtr(), agent_id, id_json));
    return;
  }

  if (tool == "bookmarks_query") {
    if (!caps.knowledge) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Knowledge capability is off by default; enable it for this agent in ass://agents");
      return;
    }
    const std::string* query = args.FindString("query");
    size_t limit = static_cast<size_t>(
        std::clamp(args.FindInt("limit").value_or(50), 1, 200));
    const auto& hooks = GetAgentSpaceHooks();
    if (!profile_ || !hooks.query_bookmarks) {
      SendFailedReply(agent_id, id_json, "bookmarks query is unavailable");
      return;
    }
    base::DictValue payload;
    payload.Set("bookmarks",
                hooks.query_bookmarks.Run(profile_, query ? *query : "", limit));
    AppendAuditLog(agent_id, tool, std::nullopt, std::string(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "downloads_list") {
    if (!caps.knowledge) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Knowledge capability is off by default; enable it for this agent in ass://agents");
      return;
    }
    size_t limit = static_cast<size_t>(
        std::clamp(args.FindInt("limit").value_or(50), 1, 200));
    const auto& hooks = GetAgentSpaceHooks();
    if (!profile_ || !hooks.list_downloads) {
      SendFailedReply(agent_id, id_json, "downloads list is unavailable");
      return;
    }
    base::DictValue payload;
    payload.Set("downloads", hooks.list_downloads.Run(profile_, limit));
    AppendAuditLog(agent_id, tool, std::nullopt, std::string(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "session_handoff_request") {
    if (!caps.handoff) {
      AppendAuditLog(agent_id, tool, std::nullopt, std::string(),
                     "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Session Handoff capability is disabled for this agent in ass://agents");
      return;
    }
    const std::string* from_sp = args.FindString("from_space");
    const std::string* to_sp = args.FindString("to_space");
    const base::ListValue* origins_list = args.FindList("origins");
    if (!from_sp || !to_sp || !origins_list || origins_list->empty()) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    std::vector<std::string> origins;
    for (const base::Value& v : *origins_list) {
      if (v.is_string() && !v.GetString().empty() && origins.size() < 4) {
        origins.push_back(v.GetString());
      }
    }
    if (origins.empty() || origins_list->size() > 4) {
      SendFailedReply(agent_id, id_json,
                      "session_handoff_request accepts between 1 and 4 origins");
      return;
    }
    HandleToolSessionHandoff(agent_id, id_json, *from_sp, *to_sp,
                             std::move(origins));
    return;
  }

  ChromiumAgentBridge bridge(browser);
  if (tool == "tab_list") {
    base::ListValue list;
    for (const TabSnapshot& t : bridge.ListTabs(agent_id)) {
      base::DictValue item;
      item.Set("id", static_cast<int>(t.id));
      item.Set("address", t.address);
      item.Set("title", t.title);
      if (!t.space.empty()) {
        item.Set("space", t.space);
      }
      item.Set("loading", t.loading);
      item.Set("seen_on_screen", t.seen_on_screen);
      list.Append(std::move(item));
    }
    base::DictValue payload;
    payload.Set("tabs", std::move(list));
    AppendAuditLog(agent_id, "tab_list", std::nullopt, std::string(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "tab_open") {
    const std::string* addr = args.FindString("address");
    if (!addr) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    if (!IsUrlAllowedForAgent(agent_id, GURL(*addr))) {
      AppendAuditLog(agent_id, "tab_open", std::nullopt, *addr,
                     "domain_allowlist_denied");
      SendFailedReply(agent_id, id_json,
                      "blocked by this agent's domain allowlist or permission scope");
      return;
    }
    const std::string* req_space = args.FindString("space");
    std::string opened_space;
    std::string open_err;
    uint32_t tab_id = bridge.OpenTab(
        agent_id, *addr, req_space ? *req_space : std::string(), &opened_space,
        &open_err);
    if (tab_id == 0) {
      SendFailedReply(agent_id, id_json,
                      open_err.empty() ? "the tab could not be opened"
                                       : open_err);
      return;
    }
    RecordedAction rec;
    rec.action = "open";
    rec.url = *addr;
    rec.space = opened_space;
    RecordTabAction(tab_id, std::move(rec));
    base::DictValue payload;
    payload.Set("id", static_cast<int>(tab_id));
    if (!opened_space.empty()) {
      payload.Set("space", opened_space);
    }
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  auto has_pending_action_on_tab = [&](uint32_t check_tab_id) {
    for (const auto& [_, pending] : pending_actions_) {
      if (pending.agent_id == agent_id && pending.tab_id == check_tab_id) {
        return true;
      }
    }
    return false;
  };

  if (tool == "tab_navigate") {
    std::optional<int> tid = args.FindInt("id");
    const std::string* addr = args.FindString("address");
    if (!tid || *tid <= 0 || !addr) {
      SendFailedReply(agent_id, id_json, "no such tab");
      return;
    }
    const uint32_t nav_tab_id = static_cast<uint32_t>(*tid);
    if (has_pending_action_on_tab(nav_tab_id)) {
      SendFailedReply(
          agent_id, id_json,
          "a consequential action approval is pending on this tab; wait for the person");
      return;
    }
    if (!IsUrlAllowedForTab(agent_id, nav_tab_id, GURL(*addr))) {
      AppendAuditLog(agent_id, "tab_navigate", nav_tab_id,
                     *addr, "domain_allowlist_denied");
      SendFailedReply(agent_id, id_json,
                      "blocked by this agent's domain allowlist, origin pin, or permission scope");
      return;
    }
    if (!bridge.NavigateTab(agent_id, nav_tab_id, *addr)) {
      SendFailedReply(agent_id, id_json, "no such tab");
      return;
    }
    RecordedAction rec;
    rec.action = "navigate";
    rec.url = *addr;
    RecordTabAction(nav_tab_id, std::move(rec));
    base::DictValue payload;
    payload.Set("id", *tid);
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "tab_close") {
    std::optional<int> tid = args.FindInt("id");
    if (!tid || *tid <= 0) {
      SendFailedReply(agent_id, id_json, "no such tab");
      return;
    }
    const uint32_t close_tab_id = static_cast<uint32_t>(*tid);
    if (has_pending_action_on_tab(close_tab_id)) {
      SendFailedReply(
          agent_id, id_json,
          "a consequential action approval is pending on this tab; wait for the person");
      return;
    }
    if (!bridge.CloseTab(agent_id, close_tab_id)) {
      SendFailedReply(agent_id, id_json, "no such tab");
      return;
    }
    recorded_actions_.erase(close_tab_id);
    base::DictValue payload;
    payload.Set("id", *tid);
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  std::optional<int> tid = args.FindInt("id");
  if (!tid || *tid <= 0) {
    SendFailedReply(agent_id, id_json, "no such tab");
    return;
  }
  const uint32_t tab_id = static_cast<uint32_t>(*tid);
  // Block concurrent mutations on a tab while a consequential action approval
  // is pending on that tab so the agent cannot swap pages underneath the card.
  if (has_pending_action_on_tab(tab_id)) {
    SendFailedReply(
        agent_id, id_json,
        "a consequential action approval is pending on this tab; wait for the person");
    return;
  }
  if (!CheckAccess(agent_id, tab_id) || !EnsureTabBoundForAgent(agent_id, tab_id)) {
    AppendAuditLog(agent_id, tool, tab_id, std::string(), "no_such_tab");
    SendFailedReply(agent_id, id_json, "no such tab");
    return;
  }
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  if (!wc) {
    AppendAuditLog(agent_id, tool, tab_id, std::string(), "no_such_tab");
    SendFailedReply(agent_id, id_json, "no such tab");
    return;
  }

  if (tool == "tab_move_to_space") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, tab_id, std::string(), "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    if (const auto* tag = AgentTabTag::FromWebContents(wc);
        tag && tag->explicitly_shared()) {
      AppendAuditLog(agent_id, tool, tab_id, std::string(),
                     "shared_tab_move_denied");
      SendFailedReply(
          agent_id, id_json,
          "explicitly shared private-Space tabs cannot be moved to another Space");
      return;
    }
    const std::string* space = args.FindString("space");
    const auto& hooks = GetAgentSpaceHooks();
    if (!space || !hooks.move_tab_to_space) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    std::string owner_prog;
    if (auto cit = connections_.find(agent_id); cit != connections_.end()) {
      owner_prog = cit->second->peer_program;
    }
    bool tagged_before_load = false;
    std::string err;
    content::WebContents* moved_wc = hooks.move_tab_to_space.Run(
        browser, wc, *space,
        base::BindOnce(
            [](AssAgentService* svc, uint32_t tid, uint64_t aid,
               std::string prog, bool* tagged_out,
               content::WebContents* fresh_wc) {
              svc->DropCdpSessionForTab(tid);
              svc->InvalidateSnapshotsForTab(tid);
              AgentTabTag::TagTab(
                  fresh_wc, tid, aid, prog,
                  base::BindRepeating(&AssAgentService::OnTabDocumentChanged,
                                      svc->weak_factory_.GetWeakPtr(), tid));
              svc->tab_index_[tid] = fresh_wc->GetWeakPtr();
              *tagged_out = true;
            },
            this, tab_id, agent_id, owner_prog, &tagged_before_load),
        &err);
    if (!moved_wc) {
      AppendAuditLog(agent_id, tool, tab_id, *space,
                     err.empty() ? "failed" : err);
      SendFailedReply(agent_id, id_json,
                      err.empty() ? "could not move tab to Space" : err);
      return;
    }
    if (moved_wc != wc) {
      if (!tagged_before_load) {
        DropCdpSessionForTab(tab_id);
        InvalidateSnapshotsForTab(tab_id);
        AgentTabTag::TagTab(
            moved_wc, tab_id, agent_id, owner_prog,
            base::BindRepeating(&AssAgentService::OnTabDocumentChanged,
                                weak_factory_.GetWeakPtr(), tab_id));
        tab_index_[tab_id] = moved_wc->GetWeakPtr();
      }
      EnsureCdpSessionForTab(tab_id);
      NotifyTabsChanged();
    }
    base::DictValue payload;
    payload.Set("id", static_cast<int>(tab_id));
    payload.Set("space", *space);
    AppendAuditLog(agent_id, tool, tab_id, *space, "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "tab_pin") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, tab_id, std::string(), "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    std::optional<bool> pinned = args.FindBool("pinned");
    const auto& hooks = GetAgentSpaceHooks();
    if (!pinned.has_value() || !hooks.pin_tab) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    std::string err;
    if (!hooks.pin_tab.Run(browser, wc, *pinned, &err)) {
      AppendAuditLog(agent_id, tool, tab_id, std::string(),
                     err.empty() ? "failed" : err);
      SendFailedReply(agent_id, id_json,
                      err.empty() ? "could not update pin state" : err);
      return;
    }
    base::DictValue payload;
    payload.Set("id", static_cast<int>(tab_id));
    payload.Set("pinned", *pinned);
    AppendAuditLog(agent_id, tool, tab_id, std::string(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "tab_split") {
    if (!caps.spaces) {
      AppendAuditLog(agent_id, tool, tab_id, std::string(), "capability_denied");
      SendFailedReply(
          agent_id, id_json,
          "Spaces capability is disabled for this agent in ass://agents");
      return;
    }
    std::optional<int> other_tid = args.FindInt("other_id");
    const auto& hooks = GetAgentSpaceHooks();
    if (!other_tid || *other_tid <= 0 || !hooks.split_tabs) {
      SendFailedReply(agent_id, id_json, "invalid arguments or split view unavailable");
      return;
    }
    const uint32_t other_id = static_cast<uint32_t>(*other_tid);
    if (!CheckAccess(agent_id, other_id)) {
      SendFailedReply(agent_id, id_json, "no such other tab");
      return;
    }
    content::WebContents* other_wc = FindWebContentsByTabId(other_id);
    if (!other_wc) {
      SendFailedReply(agent_id, id_json, "no such other tab");
      return;
    }
    std::string err;
    if (!hooks.split_tabs.Run(browser, wc, other_wc, &err)) {
      AppendAuditLog(agent_id, tool, tab_id, std::string(),
                     err.empty() ? "failed" : err);
      SendFailedReply(agent_id, id_json,
                      err.empty() ? "could not split tabs" : err);
      return;
    }
    base::DictValue payload;
    payload.Set("id", static_cast<int>(tab_id));
    payload.Set("other_id", static_cast<int>(other_id));
    payload.Set("split", true);
    AppendAuditLog(agent_id, tool, tab_id, std::string(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  if (tool == "tab_recorded_actions") {
    bool clear = args.FindBool("clear").value_or(false);
    HandleToolTabRecordedActions(agent_id, id_json, tab_id, clear);
    return;
  }

  if (tool == "tab_wait") {
    double secs = args.FindDouble("seconds").value_or(5.0);
    RecordedAction rec;
    rec.action = "wait";
    rec.seconds = std::clamp(secs, 0.0, 30.0);
    RecordTabAction(tab_id, std::move(rec));
    HandleToolWait(agent_id, id_json, tab_id, std::clamp(secs, 0.0, 30.0));
    return;
  }

  const GURL committed_url = wc->GetLastCommittedURL();
  const GURL visible_url = wc->GetVisibleURL();
  if (!IsAllowedWebUrl(committed_url) || !IsAllowedWebUrl(visible_url)) {
    AppendAuditLog(agent_id, tool, tab_id, committed_url.spec(),
                   "not_web_page");
    SendFailedReply(agent_id, id_json, "that tab is not showing a web page");
    return;
  }
  if (!IsUrlAllowedForAgent(agent_id, committed_url) ||
      !IsUrlAllowedForAgent(agent_id, visible_url)) {
    AppendAuditLog(agent_id, tool, tab_id, committed_url.spec(),
                   "out_of_scope");
    SendFailedReply(agent_id, id_json,
                    "blocked by this agent's domain allowlist or permission scope");
    return;
  }

  if (tool == "tab_read") {
    size_t start = static_cast<size_t>(std::max(0, args.FindInt("start").value_or(0)));
    size_t max_chars = static_cast<size_t>(
        std::clamp(args.FindInt("max").value_or(20000), 1, 200000));
    const std::string* fmt = args.FindString("format");
    HandleToolRead(agent_id, id_json, tab_id, start, max_chars,
                   fmt && !fmt->empty() ? *fmt : "markdown");
    return;
  }

  if (tool == "tab_snapshot") {
    size_t start = static_cast<size_t>(std::max(0, args.FindInt("start").value_or(0)));
    size_t max_chars = static_cast<size_t>(
        std::clamp(args.FindInt("max").value_or(20000), 1, 200000));
    bool interactive = args.FindBool("interactive").value_or(false);
    bool diff = args.FindBool("diff").value_or(false);
    HandleToolSnapshot(agent_id, id_json, tab_id, start, max_chars, interactive,
                       diff);
    return;
  }

  if (tool == "tab_screenshot") {
    uint8_t quality = static_cast<uint8_t>(
        std::clamp(args.FindInt("quality").value_or(80), 1, 100));
    HandleToolScreenshot(agent_id, id_json, tab_id, quality);
    return;
  }

  if (tool == "tab_click") {
    std::optional<int> ref = args.FindInt("ref");
    bool ref_is_alias = args.FindBool("ref_is_alias").value_or(false);
    if (!ref || *ref <= 0) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    HandleToolClick(agent_id, id_json, tab_id, static_cast<int32_t>(*ref),
                    ref_is_alias);
    return;
  }

  if (tool == "tab_type") {
    std::optional<int> ref = args.FindInt("ref");
    bool ref_is_alias = args.FindBool("ref_is_alias").value_or(false);
    const std::string* text = args.FindString("text");
    bool submit = args.FindBool("submit").value_or(false);
    if (!ref || *ref <= 0 || !text) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    HandleToolType(agent_id, id_json, tab_id, static_cast<int32_t>(*ref),
                   ref_is_alias, *text, submit);
    return;
  }

  if (tool == "tab_scroll") {
    const std::string* direction = args.FindString("direction");
    int32_t amount = std::clamp(args.FindInt("amount").value_or(600), 1, 5000);
    std::optional<int> ref = args.FindInt("ref");
    bool ref_is_alias = args.FindBool("ref_is_alias").value_or(false);
    if (!direction) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    HandleToolScroll(agent_id, id_json, tab_id, *direction, amount,
                     ref && *ref > 0 ? std::optional<int32_t>(*ref)
                                     : std::nullopt,
                     ref_is_alias);
    return;
  }

  if (tool == "tab_key") {
    const std::string* key = args.FindString("key");
    if (!key) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    HandleToolKey(agent_id, id_json, tab_id, *key);
    return;
  }

  if (tool == "tab_console") {
    const std::string* level = args.FindString("level");
    size_t limit =
        static_cast<size_t>(std::clamp(args.FindInt("limit").value_or(50), 1, 200));
    HandleToolConsole(agent_id, id_json, tab_id, level ? *level : std::string(),
                      limit);
    return;
  }

  if (tool == "tab_network") {
    size_t limit =
        static_cast<size_t>(std::clamp(args.FindInt("limit").value_or(50), 1, 200));
    bool failed_only = args.FindBool("failed_only").value_or(false);
    HandleToolNetwork(agent_id, id_json, tab_id, limit, failed_only);
    return;
  }

  if (tool == "webmcp_list_tools") {
    HandleToolWebMcpList(agent_id, id_json, tab_id);
    return;
  }

  if (tool == "webmcp_call_tool") {
    const std::string* name = args.FindString("name");
    const base::Value* tool_args = args.Find("arguments");
    if (!name || name->empty()) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    std::string args_str = "{}";
    if (tool_args && tool_args->is_dict()) {
      base::JSONWriter::Write(*tool_args, &args_str);
    }
    HandleToolWebMcpCall(agent_id, id_json, tab_id, *name, args_str,
                         /*hitl_approved=*/false);
    return;
  }

  if (tool == "tab_cdp") {
    const std::string* method = args.FindString("method");
    if (!method || method->empty()) {
      SendFailedReply(agent_id, id_json, "invalid arguments");
      return;
    }
    base::DictValue cdp_params;
    if (const base::DictValue* p = args.FindDict("params")) {
      cdp_params = p->Clone();
    }
    HandleToolTabCdp(agent_id, id_json, tab_id, *method, std::move(cdp_params));
    return;
  }

  SendFailedReply(agent_id, id_json, "unsupported or invalid tool");
}

content::WebContents* AssAgentService::VerifyLivePageForAction(
    uint64_t agent_id,
    uint32_t tab_id,
    std::optional<uint64_t> expected_doc_gen,
    std::optional<std::string_view> expected_url,
    bool require_not_loading,
    std::string* error_out) const {
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  if (!CheckAccess(agent_id, tab_id) || !wc) {
    if (error_out) {
      *error_out = "access to that tab was revoked";
    }
    return nullptr;
  }
  if (require_not_loading && wc->IsLoading()) {
    if (error_out) {
      *error_out = "the page is still loading";
    }
    return nullptr;
  }
  content::RenderFrameHost* rfh = wc->GetPrimaryMainFrame();
  if (!rfh || rfh->IsErrorDocument()) {
    if (error_out) {
      *error_out = "that tab is not showing a web page";
    }
    return nullptr;
  }
  const GURL committed_url = wc->GetLastCommittedURL();
  const GURL visible_url = wc->GetVisibleURL();
  if (!IsAllowedWebUrl(committed_url) || !IsAllowedWebUrl(visible_url)) {
    if (error_out) {
      *error_out = "that tab is not showing a web page";
    }
    return nullptr;
  }
  if (!IsUrlAllowedForAgent(agent_id, committed_url) ||
      !IsUrlAllowedForAgent(agent_id, visible_url)) {
    if (error_out) {
      *error_out =
          "blocked by this agent's domain allowlist or permission scope";
    }
    return nullptr;
  }
  if (expected_doc_gen.has_value()) {
    const auto* tag = AgentTabTag::FromWebContents(wc);
    if (!tag || tag->doc_generation() != *expected_doc_gen) {
      if (error_out) {
        *error_out =
            "the page has changed since the last snapshot; call tab_snapshot again";
      }
      return nullptr;
    }
  }
  if (expected_url.has_value() && committed_url.spec() != *expected_url) {
    if (error_out) {
      *error_out =
          "the page has changed since the last snapshot; call tab_snapshot again";
    }
    return nullptr;
  }
  return wc;
}

bool AssAgentService::HasNonLoopbackSubframe(content::WebContents* wc) const {
  if (!wc || !wc->GetPrimaryMainFrame()) {
    return false;
  }
  content::RenderFrameHost* main_rfh = wc->GetPrimaryMainFrame();
  bool found_foreign = false;
  main_rfh->ForEachRenderFrameHost([&](content::RenderFrameHost* rfh) {
    if (found_foreign || rfh == main_rfh || !rfh->IsRenderFrameLive()) {
      return;
    }
    const GURL sub_url = rfh->GetLastCommittedURL();
    if (!sub_url.is_empty() && !sub_url.IsAboutBlank() &&
        !sub_url.IsAboutSrcdoc() && !IsLoopbackWebUrl(sub_url)) {
      found_foreign = true;
    }
  });
  return found_foreign;
}

void AssAgentService::HandleToolWait(uint64_t agent_id,
                                     const std::string& id_json,
                                     uint32_t tab_id,
                                     double seconds) {
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  if (!wc) {
    SendFailedReply(agent_id, id_json, "no such tab");
    return;
  }
  if (!wc->IsLoading() || seconds <= 0.0) {
    const GURL post_url = wc->GetLastCommittedURL();
    if (!post_url.is_empty() && !IsUrlAllowedForAgent(agent_id, post_url)) {
      AppendAuditLog(agent_id, "tab_wait", tab_id, post_url.spec(),
                     "out_of_scope");
      SendFailedReply(agent_id, id_json,
                      "blocked by this agent's domain allowlist or permission scope");
      return;
    }
    base::DictValue payload;
    payload.Set("id", static_cast<int>(tab_id));
    payload.Set("loading", wc->IsLoading());
    AppendAuditLog(agent_id, "tab_wait", tab_id, post_url.spec(), "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  uint64_t waiter_id = next_waiter_id_++;
  waiters_[waiter_id] = std::make_unique<AsyncTabWaiter>(
      wc, base::Seconds(seconds),
      base::BindOnce(&AssAgentService::FinishWaiter, weak_factory_.GetWeakPtr(),
                     waiter_id, agent_id, id_json, tab_id));
}

void AssAgentService::FinishWaiter(uint64_t waiter_id,
                                   uint64_t agent_id,
                                   const std::string& id_json,
                                   uint32_t tab_id,
                                   bool destroyed) {
  auto node = waiters_.extract(waiter_id);
  (void)node;
  if (destroyed) {
    AppendAuditLog(agent_id, "tab_wait", tab_id, std::string(), "tab_closed");
    SendFailedReply(agent_id, id_json, "tab closed");
    return;
  }
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  if (!CheckAccess(agent_id, tab_id) || !wc) {
    AppendAuditLog(agent_id, "tab_wait", tab_id, std::string(), "revoked");
    SendFailedReply(agent_id, id_json, "access to that tab was revoked");
    return;
  }
  const GURL post_url = wc->GetLastCommittedURL();
  if (auto it = snapshots_.find({agent_id, tab_id});
      it != snapshots_.end() && post_url.spec() != it->second.address) {
    snapshots_.erase(it);
  }
  if (!post_url.is_empty() && !IsUrlAllowedForAgent(agent_id, post_url)) {
    AppendAuditLog(agent_id, "tab_wait", tab_id, post_url.spec(),
                   "out_of_scope");
    SendFailedReply(agent_id, id_json,
                    "blocked by this agent's domain allowlist or permission scope");
    return;
  }
  base::DictValue payload;
  payload.Set("id", static_cast<int>(tab_id));
  payload.Set("loading", wc->IsLoading());
  AppendAuditLog(agent_id, "tab_wait", tab_id, post_url.spec(), "ok");
  SendOkReply(agent_id, id_json, payload);
}

void AssAgentService::HandleToolRead(uint64_t agent_id,
                                     const std::string& id_json,
                                     uint32_t tab_id,
                                     size_t start,
                                     size_t max_chars,
                                     const std::string& format) {
  const bool want_markdown = (format != "text");
  std::string expr;
  if (want_markdown) {
    // Bounded in-page DOM-to-Markdown distiller: skips scripts/styles/hidden
    // elements (including CSS display:none / visibility:hidden / opacity:0) so
    // hidden prompt-injection text cannot leak past what a human sees.
    expr = base::StringPrintf(
        "(() => {"
        " const start = %zu, max = %zu;"
        " const root = document.querySelector('main, article, [role=\"main\"]') || document.body;"
        " if (!root) return JSON.stringify({slice:'',total:0,next:0,more:false});"
        " const skip = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','TEMPLATE','IFRAME','OBJECT','EMBED','INPUT','TEXTAREA','SELECT']);"
        " const out = [];"
        " let len = 0; const hardCap = 400000;"
        " const push = (s) => { if (!s || len >= hardCap) return; out.push(s); len += s.length; };"
        " const walk = (n) => {"
        "   if (!n || len >= hardCap) return;"
        "   if (n.nodeType === 3) { const t = n.nodeValue.replace(/\\s+/g,' '); if (t.trim()) push(t); return; }"
        "   if (n.nodeType !== 1) return;"
        "   if (skip.has(n.tagName) || n.hidden || n.getAttribute('aria-hidden') === 'true') return;"
        "   const cs = window.getComputedStyle ? window.getComputedStyle(n) : null;"
        "   if (cs && (cs.display === 'none' || cs.visibility === 'hidden' || cs.visibility === 'collapse' || cs.opacity === '0')) return;"
        "   const tag = n.tagName;"
        "   if (/^H[1-6]$/.test(tag)) { push('\\n' + '#'.repeat(Number(tag[1])) + ' '); for (const c of n.childNodes) walk(c); push('\\n\\n'); return; }"
        "   if (tag === 'PRE') { const code = (n.innerText || '').trim(); if (code) push('\\n```\\n' + code + '\\n```\\n\\n'); return; }"
        "   if (tag === 'CODE') { const t = (n.textContent || '').trim(); if (t) push('`' + t + '`'); return; }"
        "   if (tag === 'LI') { push('\\n- '); for (const c of n.childNodes) walk(c); return; }"
        "   if (tag === 'BLOCKQUOTE') { push('\\n> '); for (const c of n.childNodes) walk(c); push('\\n\\n'); return; }"
        "   if (tag === 'A' && n.href && /^https?:/i.test(n.href)) {"
        "     const label = (n.innerText || '').trim().replace(/\\s+/g,' ');"
        "     if (label) { push('[' + label + '](' + n.href + ')'); return; }"
        "   }"
        "   if (tag === 'BR') { push('\\n'); return; }"
        "   const block = /^(P|DIV|SECTION|ARTICLE|HEADER|FOOTER|UL|OL|TR|TABLE)$/.test(tag);"
        "   if (block) push('\\n');"
        "   for (const c of n.childNodes) walk(c);"
        "   if (block) push('\\n');"
        " };"
        " walk(root);"
        " const full = out.join('').replace(/[ \\t]+\\n/g,'\\n').replace(/\\n{3,}/g,'\\n\\n').trim();"
        " const total = full.length;"
        " const slice = full.slice(start, start + max);"
        " const next = Math.min(total, start + slice.length);"
        " return JSON.stringify({slice, total, next, more: next < total, truncated: len >= hardCap, rawHtmlLen: document.body ? document.body.innerHTML.length : total});"
        "})()",
        start, max_chars);
  } else {
    expr = base::StringPrintf(
        "(() => {"
        " const start = %zu, max = %zu;"
        " const root = document.body;"
        " if (!root) return JSON.stringify({slice:'',total:0,next:0,more:false});"
        " const skip = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','TEMPLATE','IFRAME','OBJECT','EMBED']);"
        " const out = []; let len = 0; const hardCap = 400000;"
        " const walk = (n) => {"
        "   if (!n || len >= hardCap) return;"
        "   if (n.nodeType === 3) { const t = n.nodeValue; if (t && t.trim()) { out.push(t); len += t.length; } return; }"
        "   if (n.nodeType !== 1) return;"
        "   if (skip.has(n.tagName) || n.hidden || n.getAttribute('aria-hidden') === 'true') return;"
        "   const cs = window.getComputedStyle ? window.getComputedStyle(n) : null;"
        "   if (cs && (cs.display === 'none' || cs.visibility === 'hidden' || cs.visibility === 'collapse' || parseFloat(cs.opacity || '1') === 0 || parseFloat(cs.fontSize || '12') === 0)) return;"
        "   const block = /^(P|DIV|SECTION|ARTICLE|HEADER|FOOTER|UL|OL|LI|TR|TABLE|H[1-6]|BR|PRE)$/.test(n.tagName);"
        "   if (block) { out.push('\\n'); len += 1; }"
        "   for (const c of n.childNodes) walk(c);"
        "   if (block) { out.push('\\n'); len += 1; }"
        " };"
        " walk(root);"
        " const full = out.join('').replace(/[ \\t]+\\n/g,'\\n').replace(/\\n{3,}/g,'\\n\\n').trim();"
        " const total = full.length;"
        " const slice = full.slice(start, start + max);"
        " const next = Math.min(total, start + slice.length);"
        " return JSON.stringify({slice, total, next, more: next < total, rawHtmlLen: document.body ? document.body.innerHTML.length : total});"
        "})()",
        start, max_chars);
  }

  EvaluateInIsolatedWorld(
      tab_id, std::move(expr), /*await_promise=*/false, kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
             std::string id_json, uint32_t tab_id, size_t start,
             std::string format, bool ok, std::string raw_res) {
            if (!self) {
              return;
            }
            content::WebContents* wc = self->FindWebContentsByTabId(tab_id);
            if (!self->CheckAccess(agent_id, tab_id) || !wc) {
              self->AppendAuditLog(agent_id, "tab_read", tab_id, std::string(),
                                   "revoked");
              self->SendFailedReply(agent_id, id_json,
                                    "access to that tab was revoked");
              return;
            }
            const GURL post_url = wc->GetLastCommittedURL();
            if (!IsAllowedWebUrl(post_url) ||
                !self->IsUrlAllowedForAgent(agent_id, post_url)) {
              self->AppendAuditLog(agent_id, "tab_read", tab_id,
                                   post_url.spec(), "out_of_scope_after_cdp");
              self->SendFailedReply(agent_id, id_json,
                                    "blocked by this agent's domain allowlist or permission scope");
              return;
            }
            if (!ok || raw_res.empty()) {
              self->AppendAuditLog(agent_id, "tab_read", tab_id,
                                   post_url.spec(), "cdp_failed");
              self->SendFailedReply(agent_id, id_json,
                                    "the page did not give its text");
              return;
            }
            std::string json_str;
            if (auto parsed =
                    base::JSONReader::Read(raw_res, base::JSON_PARSE_RFC);
                parsed && parsed->is_dict()) {
              if (const base::DictValue* r =
                      parsed->GetDict().FindDict("result")) {
                if (const std::string* val = r->FindString("value")) {
                  json_str = *val;
                }
              }
            }
            auto page_val = !json_str.empty()
                                ? base::JSONReader::Read(json_str,
                                                         base::JSON_PARSE_RFC)
                                : std::nullopt;
            if (!page_val || !page_val->is_dict()) {
              self->SendFailedReply(agent_id, id_json,
                                    "the page did not give its text");
              return;
            }
            const base::DictValue& pd = page_val->GetDict();
            base::DictValue payload;
            payload.Set("id", static_cast<int>(tab_id));
            payload.Set("address", post_url.spec());
            payload.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
            payload.Set("format", format);
            std::string raw_slice =
                pd.FindString("slice") ? *pd.FindString("slice") : std::string();
            ScopedAgentBytes scrubbed;
            if (!raw_slice.empty() &&
                ass_agent_strip_invisible(raw_slice.data(), raw_slice.size(),
                                          scrubbed.out_ptr(),
                                          scrubbed.out_len()) == 0) {
              raw_slice = scrubbed.to_string();
            }
            payload.Set("text", std::move(raw_slice));
            payload.Set("start", static_cast<int>(start));
            payload.Set("total", pd.FindInt("total").value_or(0));
            payload.Set("more", pd.FindBool("more").value_or(false));
            payload.Set("next", pd.FindInt("next").value_or(0));
            const int64_t raw_html_bytes =
                static_cast<int64_t>(pd.FindInt("rawHtmlLen").value_or(0));
            const std::string* out_txt = payload.FindString("text");
            const int64_t out_bytes =
                out_txt ? static_cast<int64_t>(out_txt->size()) : 0;
            const int64_t saved_tokens =
                std::max<int64_t>(0, (raw_html_bytes - out_bytes) / 4);
            self->AppendAuditLog(agent_id, "tab_read", tab_id, post_url.spec(),
                                 "ok", {}, saved_tokens);
            self->SendOkReply(agent_id, id_json, payload);
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, start,
          format));
}

void AssAgentService::HandleToolSnapshot(uint64_t agent_id,
                                         const std::string& id_json,
                                         uint32_t tab_id,
                                         size_t start,
                                         size_t max_chars,
                                         bool interactive,
                                         bool diff) {
  if (start > 0 && !diff) {
    auto it = snapshots_.find({agent_id, tab_id});
    if (it == snapshots_.end()) {
      SendFailedReply(
          agent_id, id_json,
          "this tab has no snapshot to go on in; call tab_snapshot without start");
      return;
    }
    const CachedTabSnapshot& snap = it->second;
    content::WebContents* wc = FindWebContentsByTabId(tab_id);
    const auto* tag = wc ? AgentTabTag::FromWebContents(wc) : nullptr;
    if (!wc || !tag || tag->doc_generation() != snap.doc_generation ||
        wc->GetLastCommittedURL().spec() != snap.address) {
      snapshots_.erase(it);
      SendFailedReply(
          agent_id, id_json,
          "the page has changed since the last snapshot; call tab_snapshot again");
      return;
    }
    if (!IsUrlAllowedForAgent(agent_id, GURL(snap.address))) {
      snapshots_.erase(it);
      SendFailedReply(agent_id, id_json,
                      "blocked by this agent's domain allowlist or permission scope");
      return;
    }
    ScopedAgentBytes page_out;
    int32_t rc = ass_agent_paginate_text(snap.text.data(), snap.text.size(),
                                         start, max_chars, page_out.out_ptr(),
                                         page_out.out_len());
    auto page_val =
        (rc == 0 && !page_out.empty())
            ? base::JSONReader::Read(page_out.as_string_view(),
                                     base::JSON_PARSE_RFC)
            : std::nullopt;
    if (!page_val || !page_val->is_dict()) {
      SendFailedReply(agent_id, id_json, "the page did not give its text");
      return;
    }
    const base::DictValue& pd = page_val->GetDict();
    base::DictValue payload;
    payload.Set("id", static_cast<int>(tab_id));
    payload.Set("address", snap.address);
    payload.Set("title", snap.title);
    payload.Set("interactive", snap.interactive);
    payload.Set("snapshot",
                pd.FindString("slice") ? *pd.FindString("slice") : std::string());
    payload.Set("start", static_cast<int>(start));
    payload.Set("total", pd.FindInt("total").value_or(0));
    payload.Set("more", pd.FindBool("more").value_or(false));
    payload.Set("next", pd.FindInt("next").value_or(0));
    AppendAuditLog(agent_id, "tab_snapshot", tab_id, snap.address, "ok");
    SendOkReply(agent_id, id_json, payload);
    return;
  }

  content::WebContents* pre_wc = FindWebContentsByTabId(tab_id);
  const auto* pre_tag = pre_wc ? AgentTabTag::FromWebContents(pre_wc) : nullptr;
  if (!pre_wc || !pre_tag) {
    SendFailedReply(agent_id, id_json, "no such tab");
    return;
  }
  const uint64_t pre_doc_gen = pre_tag->doc_generation();
  const std::string pre_url = pre_wc->GetLastCommittedURL().spec();

  auto finish_snapshot = base::BindOnce(
      [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
         std::string id_json, uint32_t tab_id, size_t max_chars,
         bool interactive, bool diff, uint64_t pre_doc_gen, std::string pre_url,
         std::string ax_json, base::DictValue described_nodes) {
        if (!self) {
          return;
        }
        content::WebContents* wc = self->FindWebContentsByTabId(tab_id);
        if (!self->CheckAccess(agent_id, tab_id) || !wc) {
          self->AppendAuditLog(agent_id, "tab_snapshot", tab_id, std::string(),
                               "revoked");
          self->SendFailedReply(agent_id, id_json,
                                "access to that tab was revoked");
          return;
        }
        const GURL post_url = wc->GetLastCommittedURL();
        const auto* post_tag = AgentTabTag::FromWebContents(wc);
        if (!post_tag || post_tag->doc_generation() != pre_doc_gen ||
            post_url.spec() != pre_url) {
          self->snapshots_.erase({agent_id, tab_id});
          self->AppendAuditLog(agent_id, "tab_snapshot", tab_id,
                               post_url.spec(), "navigated_during_snapshot");
          self->SendFailedReply(
              agent_id, id_json,
              "the page changed while building the snapshot; call tab_snapshot again");
          return;
        }
        if (!IsAllowedWebUrl(post_url) ||
            !self->IsUrlAllowedForAgent(agent_id, post_url)) {
          self->snapshots_.erase({agent_id, tab_id});
          self->AppendAuditLog(agent_id, "tab_snapshot", tab_id,
                               post_url.spec(), "out_of_scope_after_cdp");
          self->SendFailedReply(agent_id, id_json,
                                "blocked by this agent's domain allowlist or permission scope");
          return;
        }
        const std::string addr = post_url.spec();
        const std::string title = base::UTF16ToUTF8(wc->GetTitle());
        std::string described_json;
        base::JSONWriter::Write(described_nodes, &described_json);

        ScopedAgentBytes snap_out;
        int32_t rc = ass_agent_build_snapshot_ex(
            addr.data(), addr.size(), title.data(), title.size(),
            ax_json.data(), ax_json.size(), described_json.data(),
            described_json.size(), interactive, snap_out.out_ptr(),
            snap_out.out_len());
        auto snap_val =
            (rc == 0 && !snap_out.empty())
                ? base::JSONReader::Read(snap_out.as_string_view(),
                                         base::JSON_PARSE_RFC)
                : std::nullopt;
        if (!snap_val || !snap_val->is_dict()) {
          self->AppendAuditLog(agent_id, "tab_snapshot", tab_id, addr,
                               "snapshot_build_failed");
          self->SendFailedReply(agent_id, id_json,
                                "the page did not give its text");
          return;
        }
        const base::DictValue& sd = snap_val->GetDict();
        CachedTabSnapshot cached;
        cached.address = addr;
        cached.title = title;
        cached.doc_generation = pre_doc_gen;
        cached.interactive = interactive;
        if (const std::string* txt = sd.FindString("text")) {
          cached.text = *txt;
        }
        if (const base::DictValue* els = sd.FindDict("elements")) {
          for (const auto [k, v] : *els) {
            int32_t eid = 0;
            if (!base::StringToInt(k, &eid) || !v.is_dict()) {
              continue;
            }
            const base::DictValue& ed = v.GetDict();
            CachedSnapshotElement el;
            if (const std::string* s = ed.FindString("role")) el.role = *s;
            if (const std::string* s = ed.FindString("name")) el.name = *s;
            if (const std::string* s = ed.FindString("field")) el.field = *s;
            el.disabled = ed.FindBool("disabled").value_or(false);
            el.takes_text = ed.FindBool("takes_text").value_or(false);
            if (const std::string* s = ed.FindString("click_refusal")) {
              el.click_refusal = *s;
            }
            if (const std::string* s = ed.FindString("type_refusal")) {
              el.type_refusal = *s;
            }
            cached.elements[eid] = std::move(el);
          }
        }
        if (const base::DictValue* aliases = sd.FindDict("aliases")) {
          for (const auto [k, v] : *aliases) {
            int32_t alias_num = 0;
            if (base::StringToInt(k, &alias_num) && v.is_int() &&
                v.GetInt() > 0) {
              cached.aliases[alias_num] = v.GetInt();
            }
          }
        }

        std::string text_to_return = cached.text;
        bool is_diff_response = false;
        bool diff_unchanged = false;
        int diff_added = 0;
        int diff_removed = 0;
        if (diff) {
          auto prev_it = self->snapshots_.find({agent_id, tab_id});
          if (prev_it != self->snapshots_.end() &&
              prev_it->second.address == addr &&
              prev_it->second.interactive == interactive) {
            ScopedAgentBytes diff_out;
            int32_t drc = ass_agent_diff_snapshots(
                prev_it->second.text.data(), prev_it->second.text.size(),
                cached.text.data(), cached.text.size(), diff_out.out_ptr(),
                diff_out.out_len());
            if (drc == 0 && !diff_out.empty()) {
              if (auto dv = base::JSONReader::Read(diff_out.as_string_view(),
                                                   base::JSON_PARSE_RFC);
                  dv && dv->is_dict()) {
                const base::DictValue& dd = dv->GetDict();
                is_diff_response = true;
                diff_unchanged = dd.FindBool("unchanged").value_or(false);
                diff_added = dd.FindInt("added").value_or(0);
                diff_removed = dd.FindInt("removed").value_or(0);
                if (const std::string* dt = dd.FindString("text")) {
                  text_to_return = *dt;
                }
              }
            }
          }
        }

        ScopedAgentBytes page_out;
        int32_t prc = ass_agent_paginate_text(
            text_to_return.data(), text_to_return.size(), 0, max_chars,
            page_out.out_ptr(), page_out.out_len());
        auto page_val =
            (prc == 0 && !page_out.empty())
                ? base::JSONReader::Read(page_out.as_string_view(),
                                         base::JSON_PARSE_RFC)
                : std::nullopt;
        if (!page_val || !page_val->is_dict()) {
          self->SendFailedReply(agent_id, id_json,
                                "the page did not give its text");
          return;
        }
        const base::DictValue& pd = page_val->GetDict();
        base::DictValue payload;
        payload.Set("id", static_cast<int>(tab_id));
        payload.Set("address", addr);
        payload.Set("title", title);
        payload.Set("interactive", interactive);
        payload.Set("diff", is_diff_response);
        if (is_diff_response) {
          payload.Set("unchanged", diff_unchanged);
          payload.Set("added", diff_added);
          payload.Set("removed", diff_removed);
        }
        payload.Set(
            "snapshot",
            pd.FindString("slice") ? *pd.FindString("slice") : std::string());
        payload.Set("start", 0);
        payload.Set("total", pd.FindInt("total").value_or(0));
        payload.Set("more", pd.FindBool("more").value_or(false));
        payload.Set("next", pd.FindInt("next").value_or(0));

        const std::string out_snap =
            pd.FindString("slice") ? *pd.FindString("slice") : std::string();
        const int64_t saved_tokens =
            std::max<int64_t>(
                0, (static_cast<int64_t>(ax_json.size()) -
                    static_cast<int64_t>(out_snap.size())) /
                       4);
        self->snapshots_[{agent_id, tab_id}] = std::move(cached);
        self->AppendAuditLog(agent_id, "tab_snapshot", tab_id, addr, "ok", {},
                             saved_tokens);
        self->SendOkReply(agent_id, id_json, payload);
      },
      weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, max_chars,
      interactive, diff, pre_doc_gen, pre_url);

  SendCdpCommandAsync(
      tab_id, "Accessibility.getFullAXTree", base::DictValue(),
      kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
             std::string id_json, uint32_t tab_id,
             base::OnceCallback<void(std::string, base::DictValue)> finish,
             bool ok, std::string ax_json) {
            if (!self) {
              return;
            }
            if (!ok || ax_json.empty()) {
              self->AppendAuditLog(agent_id, "tab_snapshot", tab_id,
                                   std::string(), "cdp_failed");
              self->SendFailedReply(agent_id, id_json,
                                    "the page did not give its text");
              return;
            }
            ScopedAgentBytes ids_out;
            int32_t rc = ass_agent_ax_fields_to_classify(
                ax_json.data(), ax_json.size(), ids_out.out_ptr(),
                ids_out.out_len());
            std::vector<int32_t> field_ids;
            if (rc == 0 && !ids_out.empty()) {
              if (auto parsed = base::JSONReader::Read(
                      ids_out.as_string_view(), base::JSON_PARSE_RFC);
                  parsed && parsed->is_list()) {
                for (const base::Value& item : parsed->GetList()) {
                  if (item.is_int() && item.GetInt() > 0) {
                    field_ids.push_back(item.GetInt());
                  }
                }
              }
            }
            if (field_ids.empty()) {
              std::move(finish).Run(std::move(ax_json), base::DictValue());
              return;
            }
            auto batch = base::MakeRefCounted<SnapshotDescribeBatch>();
            batch->remaining = field_ids.size();
            batch->ax_json = std::move(ax_json);
            batch->on_complete = std::move(finish);
            for (int32_t backend_id : field_ids) {
              base::DictValue params;
              params.Set("backendNodeId", backend_id);
              params.Set("depth", 0);
              self->SendCdpCommandAsync(
                  tab_id, "DOM.describeNode", std::move(params),
                  kCdpDefaultTimeout,
                  base::BindOnce(&SnapshotDescribeBatch::OnNodeDescribed, batch,
                                 backend_id));
            }
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id,
          std::move(finish_snapshot)));
}

void AssAgentService::HandleToolScreenshot(uint64_t agent_id,
                                           const std::string& id_json,
                                           uint32_t tab_id,
                                           uint8_t quality) {
  if (content::WebContents* pre_wc = FindWebContentsByTabId(tab_id);
      pre_wc && GetScope() == AgentScope::kLocalhost &&
      HasNonLoopbackSubframe(pre_wc)) {
    AppendAuditLog(agent_id, "tab_screenshot", tab_id,
                   pre_wc->GetLastCommittedURL().spec(),
                   "foreign_subframe_localhost");
    SendFailedReply(agent_id, id_json,
                    "blocked by this agent's permission scope");
    return;
  }

  base::DictValue params;
  params.Set("format", "jpeg");
  params.Set("quality", static_cast<int>(quality));

  SendCdpCommandAsync(
      tab_id, "Page.captureScreenshot", std::move(params), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
             std::string id_json, uint32_t tab_id, uint8_t quality, bool ok,
             std::string result_json) {
            if (!self) {
              return;
            }
            content::WebContents* wc = self->FindWebContentsByTabId(tab_id);
            if (!self->CheckAccess(agent_id, tab_id) || !wc) {
              self->AppendAuditLog(agent_id, "tab_screenshot", tab_id,
                                   std::string(), "revoked");
              self->SendFailedReply(agent_id, id_json,
                                    "access to that tab was revoked");
              return;
            }
            const GURL post_url = wc->GetLastCommittedURL();
            if (!IsAllowedWebUrl(post_url) ||
                !self->IsUrlAllowedForAgent(agent_id, post_url) ||
                (self->GetScope() == AgentScope::kLocalhost &&
                 self->HasNonLoopbackSubframe(wc))) {
              self->AppendAuditLog(agent_id, "tab_screenshot", tab_id,
                                   post_url.spec(), "out_of_scope_after_cdp");
              self->SendFailedReply(agent_id, id_json,
                                    "blocked by this agent's domain allowlist or permission scope");
              return;
            }
            std::string b64;
            if (ok && !result_json.empty()) {
              if (auto parsed =
                      base::JSONReader::Read(result_json, base::JSON_PARSE_RFC);
                  parsed && parsed->is_dict()) {
                if (const std::string* data =
                        parsed->GetDict().FindString("data")) {
                  b64 = *data;
                }
              }
            }
            if (b64.empty()) {
              self->AppendAuditLog(agent_id, "tab_screenshot", tab_id,
                                   post_url.spec(), "cdp_failed");
              self->SendFailedReply(agent_id, id_json,
                                    "the page could not be captured");
              return;
            }
            base::DictValue meta;
            meta.Set("id", static_cast<int>(tab_id));
            meta.Set("address", post_url.spec());
            meta.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
            meta.Set("format", "jpeg");
            meta.Set("quality", static_cast<int>(quality));
            self->AppendAuditLog(agent_id, "tab_screenshot", tab_id,
                                 post_url.spec(), "ok");
            self->SendImageReply(agent_id, id_json, b64, "image/jpeg", meta);
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, quality));
}

void AssAgentService::HandleToolClick(uint64_t agent_id,
                                      const std::string& id_json,
                                      uint32_t tab_id,
                                      int32_t raw_ref,
                                      bool ref_is_alias,
                                      bool hitl_approved) {
  auto snap_it = snapshots_.find({agent_id, tab_id});
  if (snap_it == snapshots_.end()) {
    SendFailedReply(
        agent_id, id_json,
        "no element with that ref in this tab's last snapshot; call tab_snapshot");
    return;
  }
  const uint64_t snap_doc_gen = snap_it->second.doc_generation;
  const std::string snap_url = snap_it->second.address;
  std::string verify_err;
  content::WebContents* wc = VerifyLivePageForAction(
      agent_id, tab_id, snap_doc_gen, snap_url, /*require_not_loading=*/true,
      &verify_err);
  if (!wc) {
    if (verify_err.find("changed") != std::string::npos) {
      snapshots_.erase(snap_it);
    }
    SendFailedReply(agent_id, id_json, verify_err);
    return;
  }
  int32_t element_ref = raw_ref;
  if (ref_is_alias) {
    // Fail closed: an `@eN` alias MUST match the snapshot's alias table and
    // must never fall back to a raw backendNodeId.
    auto alias_it = snap_it->second.aliases.find(raw_ref);
    if (alias_it == snap_it->second.aliases.end()) {
      SendFailedReply(
          agent_id, id_json,
          "no element with that ref in this tab's last snapshot; call tab_snapshot");
      return;
    }
    element_ref = alias_it->second;
  }
  auto el_it = snap_it->second.elements.find(element_ref);
  if (el_it == snap_it->second.elements.end()) {
    SendFailedReply(
        agent_id, id_json,
        "no element with that ref in this tab's last snapshot; call tab_snapshot");
    return;
  }
  const CachedSnapshotElement& el = el_it->second;
  if (!el.click_refusal.empty()) {
    AppendAuditLog(agent_id, "tab_click", tab_id, snap_url, el.click_refusal);
    SendFailedReply(agent_id, id_json, el.click_refusal);
    return;
  }
  if (el.disabled) {
    AppendAuditLog(agent_id, "tab_click", tab_id, snap_url, "disabled");
    SendFailedReply(agent_id, id_json, "that element is disabled");
    return;
  }
  const std::string click_role = el.role;
  const std::string click_name = el.name;
  SetAgentLiveAction(agent_id,
                     "Clicking \"" + SanitizePeerText(click_name, 36) + "\"");
  if (!hitl_approved) {
    ScopedAgentBytes reason_bytes;
    if (ass_agent_check_consequential(
            click_role.data(), click_role.size(), click_name.data(),
            click_name.size(), snap_url.data(), snap_url.size(),
            reason_bytes.out_ptr(), reason_bytes.out_len())) {
      std::string reason = reason_bytes.to_string();
      if (IsIsolatedHeadlessWorker()) {
        AppendAuditLog(agent_id, "tab_click", tab_id, snap_url,
                       "headless_consequential_blocked");
        SendFailedReply(
            agent_id, id_json,
            "consequential action blocked in unattended headless worker (" +
                reason + ")");
        return;
      }
      std::string safe_name = SanitizePeerText(click_name, 64);
      std::string safe_role =
          SanitizePeerText(click_role.empty() ? "control" : click_role, 24);
      std::string summary =
          "Click " + (safe_role.empty() ? "control" : safe_role) + " \"" +
          safe_name + "\"";
      QueuePendingAction(
          agent_id, tab_id, id_json, reason, summary, GURL(snap_url),
          base::BindOnce(&AssAgentService::HandleToolClick,
                         weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id,
                         element_ref, /*ref_is_alias=*/false,
                         /*hitl_approved=*/true));
      return;
    }
  }

  base::DictValue scroll_params;
  scroll_params.Set("backendNodeId", element_ref);
  SendCdpCommandAsync(
      tab_id, "DOM.scrollIntoViewIfNeeded", std::move(scroll_params),
      kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
             std::string id_json, uint32_t tab_id, int32_t element_ref,
             uint64_t snap_doc_gen, std::string snap_url, bool hitl_approved,
             bool scroll_ok, std::string) {
            if (!self) {
              return;
            }
            std::string err;
            if (!self->VerifyLivePageForAction(agent_id, tab_id, snap_doc_gen,
                                               snap_url, true, &err)) {
              self->SendFailedReply(agent_id, id_json, err);
              return;
            }
            if (!scroll_ok) {
              self->AppendAuditLog(agent_id, "tab_click", tab_id, snap_url,
                                   "not_shown");
              self->SendFailedReply(
                  agent_id, id_json,
                  "that element is not shown where it can be clicked");
              return;
            }
            base::DictValue quad_params;
            quad_params.Set("backendNodeId", element_ref);
            self->SendCdpCommandAsync(
                tab_id, "DOM.getContentQuads", std::move(quad_params),
                kCdpDefaultTimeout,
                base::BindOnce(
                    [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
                       std::string id_json, uint32_t tab_id,
                       int32_t element_ref, uint64_t snap_doc_gen,
                       std::string snap_url, bool hitl_approved, bool quads_ok,
                       std::string quads_json) {
                      if (!self) {
                        return;
                      }
                      std::string err;
                      if (!self->VerifyLivePageForAction(
                              agent_id, tab_id, snap_doc_gen, snap_url, true,
                              &err)) {
                        self->SendFailedReply(agent_id, id_json, err);
                        return;
                      }
                      if (!quads_ok || quads_json.empty()) {
                        self->AppendAuditLog(agent_id, "tab_click", tab_id,
                                             snap_url, "not_shown");
                        self->SendFailedReply(
                            agent_id, id_json,
                            "that element is not shown where it can be clicked");
                        return;
                      }
                      self->SendCdpCommandAsync(
                          tab_id, "Page.getLayoutMetrics", base::DictValue(),
                          kCdpDefaultTimeout,
                          base::BindOnce(
                              [](base::WeakPtr<AssAgentService> self,
                                 uint64_t agent_id, std::string id_json,
                                 uint32_t tab_id, int32_t element_ref,
                                 uint64_t snap_doc_gen, std::string snap_url,
                                 bool hitl_approved, std::string quads_json,
                                 bool m_ok, std::string metrics_json) {
                                if (!self) {
                                  return;
                                }
                                std::string err;
                                if (!self->VerifyLivePageForAction(
                                        agent_id, tab_id, snap_doc_gen,
                                        snap_url, true, &err)) {
                                  self->SendFailedReply(agent_id, id_json, err);
                                  return;
                                }
                                if (!m_ok || metrics_json.empty()) {
                                  self->SendFailedReply(
                                      agent_id, id_json,
                                      "that element is not shown where it can be clicked");
                                  return;
                                }
                                const ViewportClickMetrics metrics =
                                    ParseViewportMetrics(metrics_json);
                                double x = 0.0;
                                double y = 0.0;
                                if (!ass_agent_compute_click_point(
                                        quads_json.data(), quads_json.size(),
                                        metrics.width, metrics.height, &x, &y)) {
                                  self->AppendAuditLog(agent_id, "tab_click",
                                                       tab_id, snap_url,
                                                       "not_shown");
                                  self->SendFailedReply(
                                      agent_id, id_json,
                                      "that element is not shown where it can be clicked");
                                  return;
                                }
                                // `DOM.getContentQuads` and `Input.dispatchMouseEvent`
                                // operate in visual viewport coordinates, whereas
                                // `DOM.getNodeForLocation` expects document coords
                                // (`viewport + scroll/visual offset`).
                                const int click_x =
                                    static_cast<int>(std::lround(x));
                                const int click_y =
                                    static_cast<int>(std::lround(y));
                                const int loc_x = static_cast<int>(std::lround(
                                    x + metrics.doc_offset_x));
                                const int loc_y = static_cast<int>(std::lround(
                                    y + metrics.doc_offset_y));
                                base::DictValue loc_params;
                                loc_params.Set("x", loc_x);
                                loc_params.Set("y", loc_y);
                                loc_params.Set("includeUserAgentShadowDOM",
                                               false);
                                loc_params.Set("ignorePointerEventsNone", true);
                                self->SendCdpCommandAsync(
                                    tab_id, "DOM.getNodeForLocation",
                                    std::move(loc_params), kCdpDefaultTimeout,
                                    base::BindOnce(
                                        [](base::WeakPtr<AssAgentService> self,
                                           uint64_t agent_id,
                                           std::string id_json, uint32_t tab_id,
                                           int32_t element_ref,
                                           uint64_t snap_doc_gen,
                                           std::string snap_url,
                                           bool hitl_approved, int click_x,
                                           int click_y, bool loc_ok,
                                           std::string loc_json) {
                                          if (!self) {
                                            return;
                                          }
                                          std::string err;
                                          content::WebContents* wc =
                                              self->VerifyLivePageForAction(
                                                  agent_id, tab_id,
                                                  snap_doc_gen, snap_url, true,
                                                  &err);
                                          if (!wc) {
                                            self->SendFailedReply(
                                                agent_id, id_json, err);
                                            return;
                                          }
                                          // Fail closed on hit-test errors.
                                          int hit_backend_id = 0;
                                          std::string hit_frame_id;
                                          if (loc_ok && !loc_json.empty()) {
                                            if (auto parsed =
                                                    base::JSONReader::Read(
                                                        loc_json,
                                                        base::JSON_PARSE_RFC);
                                                parsed && parsed->is_dict()) {
                                              const base::DictValue& ld =
                                                  parsed->GetDict();
                                              hit_backend_id =
                                                  ld.FindInt("backendNodeId")
                                                      .value_or(0);
                                              if (const std::string* fid =
                                                      ld.FindString("frameId")) {
                                                hit_frame_id = *fid;
                                              }
                                            }
                                          }
                                          if (!loc_ok || hit_backend_id <= 0) {
                                            self->AppendAuditLog(
                                                agent_id, "tab_click", tab_id,
                                                snap_url, "hit_test_failed");
                                            self->SendFailedReply(
                                                agent_id, id_json,
                                                "that element could not be classified; agents cannot click it");
                                            return;
                                          }
                                          const std::string main_frame_id =
                                              wc->GetPrimaryMainFrame()
                                                  ->GetDevToolsFrameToken()
                                                  .ToString();
                                          if (hit_frame_id.empty() ||
                                              main_frame_id.empty() ||
                                              hit_frame_id != main_frame_id) {
                                            self->AppendAuditLog(
                                                agent_id, "tab_click", tab_id,
                                                snap_url, "frame_refused");
                                            self->SendFailedReply(
                                                agent_id, id_json,
                                                "that element is inside a frame; agents cannot click or type in frames");
                                            return;
                                          }

                                          auto dispatch_click = base::BindOnce(
                                              [](base::WeakPtr<AssAgentService>
                                                     self,
                                                 uint64_t agent_id,
                                                 std::string id_json,
                                                 uint32_t tab_id,
                                                 int32_t element_ref,
                                                 uint64_t snap_doc_gen,
                                                 std::string snap_url,
                                                 int click_x, int click_y) {
                                                if (!self) {
                                                  return;
                                                }
                                                std::string err;
                                                if (!self->VerifyLivePageForAction(
                                                        agent_id, tab_id,
                                                        snap_doc_gen, snap_url,
                                                        true, &err)) {
                                                  self->SendFailedReply(
                                                      agent_id, id_json, err);
                                                  return;
                                                }
                                                const double dx =
                                                    static_cast<double>(
                                                        click_x);
                                                const double dy =
                                                    static_cast<double>(
                                                        click_y);
                                                base::DictValue move;
                                                move.Set("type", "mouseMoved");
                                                move.Set("x", dx);
                                                move.Set("y", dy);
                                                move.Set("button", "none");
                                                move.Set("clickCount", 0);
                                                self->SendCdpCommandAsync(
                                                    tab_id,
                                                    "Input.dispatchMouseEvent",
                                                    std::move(move),
                                                    kCdpDefaultTimeout,
                                                    base::DoNothing());

                                                base::DictValue down;
                                                down.Set("type",
                                                         "mousePressed");
                                                down.Set("x", dx);
                                                down.Set("y", dy);
                                                down.Set("button", "left");
                                                down.Set("clickCount", 1);
                                                self->SendCdpCommandAsync(
                                                    tab_id,
                                                    "Input.dispatchMouseEvent",
                                                    std::move(down),
                                                    kCdpDefaultTimeout,
                                                    base::DoNothing());

                                                base::DictValue up;
                                                up.Set("type", "mouseReleased");
                                                up.Set("x", dx);
                                                up.Set("y", dy);
                                                up.Set("button", "left");
                                                up.Set("clickCount", 1);
                                                self->SendCdpCommandAsync(
                                                    tab_id,
                                                    "Input.dispatchMouseEvent",
                                                    std::move(up),
                                                    kCdpDefaultTimeout,
                                                    base::BindOnce(
                                                        [](base::WeakPtr<
                                                               AssAgentService>
                                                               self,
                                                           uint64_t agent_id,
                                                           std::string id_json,
                                                           uint32_t tab_id,
                                                           int32_t element_ref,
                                                           std::string snap_url,
                                                           bool up_ok,
                                                           std::string) {
                                                          if (!self) {
                                                            return;
                                                          }
                                                          content::WebContents*
                                                              wc =
                                                                  self->FindWebContentsByTabId(
                                                                      tab_id);
                                                          if (!self->CheckAccess(
                                                                  agent_id,
                                                                  tab_id) ||
                                                              !wc) {
                                                            self->SendFailedReply(
                                                                agent_id,
                                                                id_json,
                                                                "access to that tab was revoked");
                                                            return;
                                                          }
                                                          if (auto sit =
                                                                  self->snapshots_
                                                                      .find(
                                                                          {agent_id,
                                                                           tab_id});
                                                              sit !=
                                                              self->snapshots_
                                                                  .end()) {
                                                            if (auto eit =
                                                                    sit->second
                                                                        .elements
                                                                        .find(
                                                                            element_ref);
                                                                eit !=
                                                                sit->second
                                                                    .elements
                                                                    .end()) {
                                                              RecordedAction
                                                                  rec;
                                                              rec.action =
                                                                  "click";
                                                              rec.role =
                                                                  eit->second
                                                                      .role;
                                                              rec.name =
                                                                  eit->second
                                                                      .name;
                                                              self->RecordTabAction(
                                                                  tab_id,
                                                                  std::move(
                                                                      rec));
                                                            }
                                                          }
                                                          const bool loading =
                                                              wc->IsLoading();
                                                          if (loading ||
                                                              wc->GetLastCommittedURL()
                                                                      .spec() !=
                                                                  snap_url) {
                                                            self->InvalidateTabSnapshot(
                                                                agent_id,
                                                                tab_id);
                                                          }
                                                          if (!up_ok) {
                                                            self->AppendAuditLog(
                                                                agent_id,
                                                                "tab_click",
                                                                tab_id,
                                                                snap_url,
                                                                "cdp_failed");
                                                            self->SendFailedReply(
                                                                agent_id,
                                                                id_json,
                                                                "the click could not be sent");
                                                            return;
                                                          }
                                                          bool refused_new_tab =
                                                              false;
                                                          if (wc) {
                                                            if (auto* tag =
                                                                    AgentTabTag::
                                                                        FromWebContents(
                                                                            wc)) {
                                                              refused_new_tab =
                                                                  tag->ConsumeRefusedNewTab();
                                                            }
                                                          }
                                                          base::DictValue
                                                              payload;
                                                          payload.Set(
                                                              "id",
                                                              static_cast<int>(
                                                                  tab_id));
                                                          payload.Set("loading",
                                                                      loading);
                                                          payload.Set(
                                                              "refusedNewTab",
                                                              refused_new_tab);
                                                          self->AppendAuditLog(
                                                              agent_id,
                                                              "tab_click",
                                                              tab_id, snap_url,
                                                              "ok");
                                                          self->SendOkReply(
                                                              agent_id, id_json,
                                                              payload);
                                                        },
                                                        self, agent_id, id_json,
                                                        tab_id, element_ref,
                                                        snap_url));
                                              },
                                              self, agent_id, id_json, tab_id,
                                              element_ref, snap_doc_gen,
                                              snap_url, click_x, click_y);

                                          // Step 1: Describe and classify the
                                          // hit node (fail closed).
                                          base::DictValue desc;
                                          desc.Set("backendNodeId",
                                                   hit_backend_id);
                                          desc.Set("depth", 0);
                                          self->SendCdpCommandAsync(
                                              tab_id, "DOM.describeNode",
                                              std::move(desc),
                                              kCdpDefaultTimeout,
                                              base::BindOnce(
                                                  [](base::WeakPtr<
                                                         AssAgentService> self,
                                                     uint64_t agent_id,
                                                     std::string id_json,
                                                     uint32_t tab_id,
                                                     int32_t element_ref,
                                                     int hit_backend_id,
                                                     uint64_t snap_doc_gen,
                                                     std::string snap_url,
                                                     bool hitl_approved,
                                                     int click_x, int click_y,
                                                     base::OnceClosure proceed,
                                                     bool desc_ok,
                                                     std::string desc_json) {
                                                    if (!self) {
                                                      return;
                                                    }
                                                    std::string err;
                                                    if (!self->VerifyLivePageForAction(
                                                            agent_id, tab_id,
                                                            snap_doc_gen,
                                                            snap_url, true,
                                                            &err)) {
                                                      self->SendFailedReply(
                                                          agent_id, id_json,
                                                          err);
                                                      return;
                                                    }
                                                    if (!desc_ok ||
                                                        desc_json.empty()) {
                                                      self->AppendAuditLog(
                                                          agent_id, "tab_click",
                                                          tab_id, snap_url,
                                                          "describe_failed");
                                                      self->SendFailedReply(
                                                          agent_id, id_json,
                                                          "that element could not be classified; agents cannot click it");
                                                      return;
                                                    }
                                                    bool hit_is_pseudo = false;
                                                    if (auto dp = base::JSONReader::Read(
                                                            desc_json,
                                                            base::JSON_PARSE_RFC);
                                                        dp && dp->is_dict()) {
                                                      if (const auto* n =
                                                              dp->GetDict().FindDict(
                                                                  "node")) {
                                                        hit_is_pseudo =
                                                            n->FindString(
                                                                "pseudoType") !=
                                                            nullptr;
                                                      }
                                                    }
                                                    ScopedAgentBytes refusal;
                                                    if (ass_agent_classify_hit_node(
                                                            desc_json.data(),
                                                            desc_json.size(),
                                                            refusal.out_ptr(),
                                                            refusal.out_len())) {
                                                      std::string reason =
                                                          refusal.to_string();
                                                      self->AppendAuditLog(
                                                          agent_id, "tab_click",
                                                          tab_id, snap_url,
                                                          reason);
                                                      self->SendFailedReply(
                                                          agent_id, id_json,
                                                          reason);
                                                      return;
                                                    }

                                                    // Step 2: Verify target
                                                    // containment (not covered)
                                                    // AND enclosing <label>
                                                    // control safety inside an
                                                    // ISOLATED JS world so page
                                                    // prototypes cannot spoof
                                                    // `contains`/`closest`.
                                                    self->EnsureIsolatedWorldContext(
                                                        tab_id,
                                                        base::BindOnce(
                                                            [](base::WeakPtr<
                                                                   AssAgentService>
                                                                   self,
                                                               uint64_t
                                                                   agent_id,
                                                               std::string
                                                                   id_json,
                                                               uint32_t tab_id,
                                                               int32_t
                                                                   element_ref,
                                                               int hit_backend_id,
                                                               bool hit_is_pseudo,
                                                               int click_x,
                                                               int click_y,
                                                               uint64_t
                                                                   snap_doc_gen,
                                                               std::string
                                                                   snap_url,
                                                               bool hitl_approved,
                                                               base::OnceClosure
                                                                   proceed,
                                                               bool iso_ok,
                                                               int iso_ctx_id) {
                                                              if (!self) {
                                                                return;
                                                              }
                                                              if (!iso_ok ||
                                                                  iso_ctx_id <=
                                                                      0) {
                                                                self->AppendAuditLog(
                                                                    agent_id,
                                                                    "tab_click",
                                                                    tab_id,
                                                                    snap_url,
                                                                    "isolated_world_failed");
                                                                self->SendFailedReply(
                                                                    agent_id,
                                                                    id_json,
                                                                    "could not verify element safely in isolated world");
                                                                return;
                                                              }
                                                              base::DictValue
                                                                  res_target;
                                                              res_target.Set(
                                                                  "backendNodeId",
                                                                  element_ref);
                                                              res_target.Set(
                                                                  "executionContextId",
                                                                  iso_ctx_id);
                                                              self->SendCdpCommandAsync(
                                                                  tab_id,
                                                                  "DOM.resolveNode",
                                                                  std::move(
                                                                      res_target),
                                                                  kCdpDefaultTimeout,
                                                                  base::BindOnce(
                                                                      [](base::WeakPtr<
                                                                             AssAgentService>
                                                                             self,
                                                                         uint64_t
                                                                             agent_id,
                                                                         std::string
                                                                             id_json,
                                                                         uint32_t
                                                                             tab_id,
                                                                         int32_t
                                                                             element_ref,
                                                                         int hit_backend_id,
                                                                         bool hit_is_pseudo,
                                                                         int click_x,
                                                                         int click_y,
                                                                         int iso_ctx_id,
                                                                         uint64_t
                                                                             snap_doc_gen,
                                                                         std::string
                                                                             snap_url,
                                                                         bool hitl_approved,
                                                                         base::OnceClosure
                                                                             proceed,
                                                                         bool t_ok,
                                                                         std::string
                                                                             t_json) {
                                                                        if (!self) {
                                                                          return;
                                                                        }
                                                                        std::string
                                                                            err;
                                                                        if (!self->VerifyLivePageForAction(
                                                                                agent_id,
                                                                                tab_id,
                                                                                snap_doc_gen,
                                                                                snap_url,
                                                                                true,
                                                                                &err)) {
                                                                          self->SendFailedReply(
                                                                              agent_id,
                                                                              id_json,
                                                                              err);
                                                                          return;
                                                                        }
                                                                        std::string
                                                                            target_oid;
                                                                        if (t_ok &&
                                                                            !t_json
                                                                                 .empty()) {
                                                                          if (auto p =
                                                                                  base::JSONReader::
                                                                                      Read(
                                                                                          t_json,
                                                                                          base::
                                                                                              JSON_PARSE_RFC);
                                                                              p &&
                                                                              p->is_dict()) {
                                                                            if (const auto*
                                                                                    obj =
                                                                                        p->GetDict()
                                                                                            .FindDict(
                                                                                                "object")) {
                                                                              if (const auto*
                                                                                      oid =
                                                                                          obj->FindString(
                                                                                              "objectId")) {
                                                                                target_oid =
                                                                                    *oid;
                                                                              }
                                                                            }
                                                                          }
                                                                        }
                                                                        if (target_oid
                                                                                .empty()) {
                                                                          self->SendFailedReply(
                                                                              agent_id,
                                                                              id_json,
                                                                              "another element covers that one");
                                                                          return;
                                                                        }
                                                                        auto verify_with_hit =
                                                                            base::BindOnce(
                                                                                [](base::WeakPtr<
                                                                                       AssAgentService>
                                                                                       self,
                                                                                   uint64_t
                                                                                       agent_id,
                                                                                   std::string
                                                                                       id_json,
                                                                                   uint32_t
                                                                                       tab_id,
                                                                                   uint64_t
                                                                                       snap_doc_gen,
                                                                                   std::string
                                                                                       snap_url,
                                                                                   int32_t element_ref,
                                                                                   bool hitl_approved,
                                                                                   bool hit_is_pseudo,
                                                                                   int click_x,
                                                                                   int click_y,
                                                                                   std::string
                                                                                       target_oid,
                                                                                   base::OnceClosure
                                                                                       proceed,
                                                                                   bool
                                                                                       h_ok,
                                                                                   std::string
                                                                                       h_json) {
                                                                                  if (!self) {
                                                                                    return;
                                                                                  }
                                                                                  std::string
                                                                                      err;
                                                                                  if (!self->VerifyLivePageForAction(
                                                                                          agent_id,
                                                                                          tab_id,
                                                                                          snap_doc_gen,
                                                                                          snap_url,
                                                                                          true,
                                                                                          &err)) {
                                                                                    self->SendFailedReply(
                                                                                        agent_id,
                                                                                        id_json,
                                                                                        err);
                                                                                    return;
                                                                                  }
                                                                                  std::string
                                                                                      hit_oid;
                                                                                  if (h_ok &&
                                                                                      !h_json
                                                                                           .empty()) {
                                                                                    if (auto p =
                                                                                            base::JSONReader::
                                                                                                Read(
                                                                                                    h_json,
                                                                                                    base::
                                                                                                        JSON_PARSE_RFC);
                                                                                        p &&
                                                                                        p->is_dict()) {
                                                                                      if (const auto*
                                                                                              obj =
                                                                                                  p->GetDict()
                                                                                                      .FindDict(
                                                                                                          "object")) {
                                                                                        if (const auto*
                                                                                                oid =
                                                                                                    obj->FindString(
                                                                                                        "objectId")) {
                                                                                          hit_oid =
                                                                                              *oid;
                                                                                        }
                                                                                      }
                                                                                    }
                                                                                  }
                                                                                  if (hit_oid
                                                                                          .empty() &&
                                                                                      !hit_is_pseudo) {
                                                                                    self->SendFailedReply(
                                                                                        agent_id,
                                                                                        id_json,
                                                                                        "another element covers that one");
                                                                                    return;
                                                                                  }
                                                                                  base::DictValue
                                                                                      call_params;
                                                                                  call_params.Set(
                                                                                      "objectId",
                                                                                      target_oid);
                                                                                  base::ListValue
                                                                                      args;
                                                                                  base::DictValue
                                                                                      arg0;
                                                                                  if (!hit_oid.empty()) {
                                                                                    arg0.Set(
                                                                                        "objectId",
                                                                                        hit_oid);
                                                                                  } else {
                                                                                    arg0.Set(
                                                                                        "value",
                                                                                        base::Value());
                                                                                  }
                                                                                  args.Append(
                                                                                      std::move(
                                                                                          arg0));
                                                                                  base::DictValue arg1;
                                                                                  arg1.Set("value", click_x);
                                                                                  args.Append(std::move(arg1));
                                                                                  base::DictValue arg2;
                                                                                  arg2.Set("value", click_y);
                                                                                  args.Append(std::move(arg2));
                                                                                  base::DictValue arg3;
                                                                                  arg3.Set("value", hit_is_pseudo);
                                                                                  args.Append(std::move(arg3));
                                                                                  call_params.Set(
                                                                                      "arguments",
                                                                                      std::move(
                                                                                          args));
                                                                                  call_params.Set(
                                                                                      "returnByValue",
                                                                                      true);
                                                                                  call_params.Set(
                                                                                      "functionDeclaration",
                                                                                      "function(hitArg, cx, cy, allowPseudoFallback) {"
                                                                                      " const containsInTree = (root, node) => {"
                                                                                      "   if (!root || !node) return false;"
                                                                                      "   if (root === node || Node.prototype.contains.call(root, node)) return true;"
                                                                                      "   let cur = node;"
                                                                                      "   while (cur) {"
                                                                                      "     const r = Node.prototype.getRootNode.call(cur);"
                                                                                      "     if (r && r.host) {"
                                                                                      "       cur = r.host;"
                                                                                      "       if (cur === root || Node.prototype.contains.call(root, cur)) return true;"
                                                                                      "     } else { break; }"
                                                                                      "   }"
                                                                                      "   return false;"
                                                                                      " };"
                                                                                      " const isInvisiblePointerNone = (node) => {"
                                                                                      "   if (!node || node.nodeType !== 1) return false;"
                                                                                      "   const cs = getComputedStyle(node);"
                                                                                      "   if (!cs || cs.pointerEvents !== 'none') return false;"
                                                                                      "   if (parseFloat(cs.opacity || '1') === 0 || cs.visibility !== 'visible') return true;"
                                                                                      "   const bg = cs.backgroundColor || '';"
                                                                                      "   const transparentBg = !bg || bg === 'transparent' || /rgba\\(\\s*0\\s*,\\s*0\\s*,\\s*0\\s*,\\s*0(?:\\.0+)?\\s*\\)/.test(bg);"
                                                                                      "   const hasBorder = (parseFloat(cs.borderTopWidth)||0)+(parseFloat(cs.borderRightWidth)||0)+(parseFloat(cs.borderBottomWidth)||0)+(parseFloat(cs.borderLeftWidth)||0) > 0;"
                                                                                      "   const hasContent = (node.innerText || '').trim().length > 0 || Boolean(node.querySelector && node.querySelector('img,svg,canvas,video,input,textarea,select'));"
                                                                                      "   return transparentBg && (!cs.backgroundImage || cs.backgroundImage === 'none') && !hasBorder && !hasContent;"
                                                                                      " };"
                                                                                      " const ptHit = document.elementFromPoint(cx, cy);"
                                                                                      " let hit = hitArg;"
                                                                                      " if (!hit && allowPseudoFallback) hit = ptHit;"
                                                                                      " if (!hit) return JSON.stringify({covered:true});"
                                                                                      " let ok = containsInTree(this, hit);"
                                                                                      " if (!ok && isInvisiblePointerNone(hit) && ptHit && containsInTree(this, ptHit)) {"
                                                                                      "   hit = ptHit;"
                                                                                      "   ok = true;"
                                                                                      " }"
                                                                                      " if (!ok) return JSON.stringify({covered:true});"
                                                                                      " const lbl = (hit.closest ? hit.closest('label') : null) || (this.closest ? this.closest('label') : null);"
                                                                                      " const ctrl = lbl && lbl.control ? lbl.control : null;"
                                                                                      " const sel = 'button, a, [role=\"button\"], [role=\"menuitem\"], [role=\"link\"], input[type=\"submit\"], input[type=\"button\"], input[type=\"image\"]';"
                                                                                      " const eff = ctrl || (hit.closest ? hit.closest(sel) : null) || (this.closest ? this.closest(sel) : null) || hit;"
                                                                                      " let effRole = (eff && eff.getAttribute ? (eff.getAttribute('role') || '').toLowerCase() : '');"
                                                                                      " const effTag = (eff && eff.tagName ? eff.tagName.toUpperCase() : '');"
                                                                                      " if (!effRole) {"
                                                                                      "   if (effTag === 'BUTTON' || (effTag === 'INPUT' && /^(submit|button|image)$/i.test(eff.type || ''))) effRole = 'button';"
                                                                                      "   else if (effTag === 'A') effRole = 'link';"
                                                                                      " }"
                                                                                      " const effName = (eff && eff.getAttribute ? (eff.getAttribute('aria-label') || eff.value || eff.innerText || eff.textContent || '') : '').trim().slice(0, 120);"
                                                                                      " const f = eff && (eff.form || (eff.closest ? eff.closest('form') : null));"
                                                                                      " const effAction = f ? String(f.getAttribute('action') || '').slice(0, 200) : '';"
                                                                                      " const out = {covered:false, effective:{role:effRole, name:effName, action:effAction}};"
                                                                                      " if (ctrl) {"
                                                                                      "   const attrs = [];"
                                                                                      "   for (const a of (ctrl.attributes || [])) { attrs.push(a.name, a.value); }"
                                                                                      "   out.labelControl = {nodeName: ctrl.nodeName, attributes: attrs};"
                                                                                      " }"
                                                                                      " return JSON.stringify(out);"
                                                                                      "}");
                                                                                  self->SendCdpCommandAsync(
                                                                                      tab_id,
                                                                                      "Runtime.callFunctionOn",
                                                                                      std::move(
                                                                                          call_params),
                                                                                      kCdpDefaultTimeout,
                                                                                      base::BindOnce(
                                                                                          [](base::WeakPtr<
                                                                                                 AssAgentService>
                                                                                                 self,
                                                                                             uint64_t
                                                                                                 agent_id,
                                                                                             std::string
                                                                                                 id_json,
                                                                                             uint32_t
                                                                                                 tab_id,
                                                                                             int32_t element_ref,
                                                                                             std::string
                                                                                                 snap_url,
                                                                                             bool hitl_approved,
                                                                                             base::OnceClosure
                                                                                                 proceed,
                                                                                             bool
                                                                                                 c_ok,
                                                                                             std::string
                                                                                                 c_json) {
                                                                                            if (!self) {
                                                                                              return;
                                                                                            }
                                                                                            bool covered =
                                                                                                true;
                                                                                            std::string
                                                                                                label_ctrl_json;
                                                                                            std::string eff_role;
                                                                                            std::string eff_name;
                                                                                            std::string eff_action;
                                                                                            if (c_ok &&
                                                                                                !c_json
                                                                                                     .empty()) {
                                                                                              if (auto p =
                                                                                                      base::JSONReader::
                                                                                                          Read(
                                                                                                              c_json,
                                                                                                              base::
                                                                                                                  JSON_PARSE_RFC);
                                                                                                  p &&
                                                                                                  p->is_dict()) {
                                                                                                if (const auto*
                                                                                                        r =
                                                                                                            p->GetDict()
                                                                                                                .FindDict(
                                                                                                                    "result")) {
                                                                                                  if (const auto*
                                                                                                          s =
                                                                                                              r->FindString(
                                                                                                                  "value")) {
                                                                                                    if (auto inner =
                                                                                                            base::JSONReader::
                                                                                                                Read(
                                                                                                                    *s,
                                                                                                                    base::
                                                                                                                        JSON_PARSE_RFC);
                                                                                                        inner &&
                                                                                                        inner->is_dict()) {
                                                                                                      covered =
                                                                                                          inner->GetDict()
                                                                                                              .FindBool(
                                                                                                                  "covered")
                                                                                                              .value_or(
                                                                                                                  true);
                                                                                                      if (const auto*
                                                                                                              lc =
                                                                                                                  inner->GetDict()
                                                                                                                      .FindDict(
                                                                                                                          "labelControl")) {
                                                                                                        base::JSONWriter::Write(
                                                                                                            *lc,
                                                                                                            &label_ctrl_json);
                                                                                                      }
                                                                                                      if (const auto* eff =
                                                                                                              inner->GetDict().FindDict("effective")) {
                                                                                                        if (const auto* er = eff->FindString("role")) {
                                                                                                          eff_role = *er;
                                                                                                        }
                                                                                                        if (const auto* en = eff->FindString("name")) {
                                                                                                          eff_name = *en;
                                                                                                        }
                                                                                                        if (const auto* ea = eff->FindString("action")) {
                                                                                                          eff_action = *ea;
                                                                                                        }
                                                                                                      }
                                                                                                    }
                                                                                                  }
                                                                                                }
                                                                                              }
                                                                                            }
                                                                                            if (covered) {
                                                                                              self->AppendAuditLog(
                                                                                                  agent_id,
                                                                                                  "tab_click",
                                                                                                  tab_id,
                                                                                                  snap_url,
                                                                                                  "covered");
                                                                                              self->SendFailedReply(
                                                                                                  agent_id,
                                                                                                  id_json,
                                                                                                  "another element covers that one");
                                                                                              return;
                                                                                            }
                                                                                            if (!label_ctrl_json
                                                                                                     .empty()) {
                                                                                              ScopedAgentBytes
                                                                                                  lbl_ref;
                                                                                              if (ass_agent_classify_hit_node(
                                                                                                      label_ctrl_json
                                                                                                          .data(),
                                                                                                      label_ctrl_json
                                                                                                          .size(),
                                                                                                      lbl_ref
                                                                                                          .out_ptr(),
                                                                                                      lbl_ref
                                                                                                          .out_len())) {
                                                                                                std::string
                                                                                                    reason =
                                                                                                        lbl_ref
                                                                                                            .to_string();
                                                                                                self->AppendAuditLog(
                                                                                                    agent_id,
                                                                                                    "tab_click",
                                                                                                    tab_id,
                                                                                                    snap_url,
                                                                                                    reason);
                                                                                                self->SendFailedReply(
                                                                                                    agent_id,
                                                                                                    id_json,
                                                                                                    reason);
                                                                                                return;
                                                                                              }
                                                                                            }
                                                                                            if (!hitl_approved && (!eff_role.empty() || !eff_name.empty())) {
                                                                                              std::string check_url = eff_action.empty()
                                                                                                                          ? snap_url
                                                                                                                          : (snap_url + " " + eff_action);
                                                                                              ScopedAgentBytes eff_reason;
                                                                                              if (ass_agent_check_consequential(
                                                                                                      eff_role.data(), eff_role.size(),
                                                                                                      eff_name.data(), eff_name.size(),
                                                                                                      check_url.data(), check_url.size(),
                                                                                                      eff_reason.out_ptr(), eff_reason.out_len())) {
                                                                                                std::string reason = eff_reason.to_string();
                                                                                                if (self->IsIsolatedHeadlessWorker()) {
                                                                                                  self->AppendAuditLog(agent_id, "tab_click", tab_id, snap_url,
                                                                                                                       "headless_consequential_blocked");
                                                                                                  self->SendFailedReply(
                                                                                                      agent_id, id_json,
                                                                                                      "consequential action blocked in unattended headless worker (" +
                                                                                                          reason + ")");
                                                                                                  return;
                                                                                                }
                                                                                                std::string safe_name = SanitizePeerText(eff_name, 64);
                                                                                                std::string safe_role = SanitizePeerText(
                                                                                                    eff_role.empty() ? "control" : eff_role, 24);
                                                                                                self->QueuePendingAction(
                                                                                                    agent_id, tab_id, id_json, reason,
                                                                                                    "Click " + (safe_role.empty() ? "control" : safe_role) +
                                                                                                        " \"" + safe_name + "\"",
                                                                                                    GURL(snap_url),
                                                                                                    base::BindOnce(&AssAgentService::HandleToolClick,
                                                                                                                   self->weak_factory_.GetWeakPtr(),
                                                                                                                   agent_id, id_json, tab_id,
                                                                                                                   element_ref, /*ref_is_alias=*/false,
                                                                                                                   /*hitl_approved=*/true));
                                                                                                return;
                                                                                              }
                                                                                            }
                                                                                            std::move(
                                                                                                proceed)
                                                                                                .Run();
                                                                                          },
                                                                                          self,
                                                                                          agent_id,
                                                                                          id_json,
                                                                                          tab_id,
                                                                                          element_ref,
                                                                                          snap_url,
                                                                                          hitl_approved,
                                                                                          std::move(
                                                                                              proceed)));
                                                                                },
                                                                                self,
                                                                                agent_id,
                                                                                id_json,
                                                                                tab_id,
                                                                                snap_doc_gen,
                                                                                snap_url,
                                                                                element_ref,
                                                                                hitl_approved,
                                                                                hit_is_pseudo,
                                                                                click_x,
                                                                                click_y,
                                                                                target_oid,
                                                                                std::move(
                                                                                    proceed));

                                                                        if (hit_backend_id ==
                                                                            element_ref) {
                                                                          std::move(
                                                                              verify_with_hit)
                                                                              .Run(true,
                                                                                   t_json);
                                                                          return;
                                                                        }
                                                                        if (hit_is_pseudo) {
                                                                          std::move(
                                                                              verify_with_hit)
                                                                              .Run(false,
                                                                                   std::string());
                                                                          return;
                                                                        }
                                                                        base::DictValue
                                                                            res_hit;
                                                                        res_hit.Set(
                                                                            "backendNodeId",
                                                                            hit_backend_id);
                                                                        res_hit.Set(
                                                                            "executionContextId",
                                                                            iso_ctx_id);
                                                                        self->SendCdpCommandAsync(
                                                                            tab_id,
                                                                            "DOM.resolveNode",
                                                                            std::move(
                                                                                res_hit),
                                                                            kCdpDefaultTimeout,
                                                                            std::move(
                                                                                verify_with_hit));
                                                                      },
                                                                      self,
                                                                      agent_id,
                                                                      id_json,
                                                                      tab_id,
                                                                      element_ref,
                                                                      hit_backend_id,
                                                                      hit_is_pseudo,
                                                                      click_x,
                                                                      click_y,
                                                                      iso_ctx_id,
                                                                      snap_doc_gen,
                                                                      snap_url,
                                                                      hitl_approved,
                                                                      std::move(
                                                                          proceed)));
                                                            },
                                                            self, agent_id,
                                                            id_json, tab_id,
                                                            element_ref,
                                                            hit_backend_id,
                                                            hit_is_pseudo,
                                                            click_x, click_y,
                                                            snap_doc_gen,
                                                            snap_url,
                                                            hitl_approved,
                                                            std::move(
                                                                proceed)));
                                                  },
                                                  self, agent_id, id_json,
                                                  tab_id, element_ref,
                                                  hit_backend_id, snap_doc_gen,
                                                  snap_url, hitl_approved,
                                                  click_x, click_y,
                                                  std::move(dispatch_click)));
                                        },
                                        self, agent_id, id_json, tab_id,
                                        element_ref, snap_doc_gen, snap_url,
                                        hitl_approved, click_x, click_y));
                              },
                              self, agent_id, id_json, tab_id, element_ref,
                              snap_doc_gen, snap_url, hitl_approved,
                              std::move(quads_json)));
                    },
                    self, agent_id, id_json, tab_id, element_ref, snap_doc_gen,
                    snap_url, hitl_approved));
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, element_ref,
          snap_doc_gen, snap_url, hitl_approved));
}

void AssAgentService::HandleToolType(uint64_t agent_id,
                                     const std::string& id_json,
                                     uint32_t tab_id,
                                     int32_t raw_ref,
                                     bool ref_is_alias,
                                     const std::string& text,
                                     bool submit,
                                     bool hitl_approved) {
  auto snap_it = snapshots_.find({agent_id, tab_id});
  if (snap_it == snapshots_.end()) {
    SendFailedReply(
        agent_id, id_json,
        "no element with that ref in this tab's last snapshot; call tab_snapshot");
    return;
  }
  const uint64_t snap_doc_gen = snap_it->second.doc_generation;
  const std::string snap_url = snap_it->second.address;
  std::string verify_err;
  content::WebContents* wc = VerifyLivePageForAction(
      agent_id, tab_id, snap_doc_gen, snap_url, /*require_not_loading=*/true,
      &verify_err);
  if (!wc) {
    if (verify_err.find("changed") != std::string::npos) {
      snapshots_.erase(snap_it);
    }
    SendFailedReply(agent_id, id_json, verify_err);
    return;
  }
  int32_t element_ref = raw_ref;
  if (ref_is_alias) {
    // Fail closed: an `@eN` alias MUST match the snapshot's alias table and
    // must never fall back to a raw backendNodeId.
    auto alias_it = snap_it->second.aliases.find(raw_ref);
    if (alias_it == snap_it->second.aliases.end()) {
      SendFailedReply(
          agent_id, id_json,
          "no element with that ref in this tab's last snapshot; call tab_snapshot");
      return;
    }
    element_ref = alias_it->second;
  }
  auto el_it = snap_it->second.elements.find(element_ref);
  if (el_it == snap_it->second.elements.end()) {
    SendFailedReply(
        agent_id, id_json,
        "no element with that ref in this tab's last snapshot; call tab_snapshot");
    return;
  }
  const CachedSnapshotElement& el = el_it->second;
  if (!el.type_refusal.empty()) {
    AppendAuditLog(agent_id, "tab_type", tab_id, snap_url, el.type_refusal);
    SendFailedReply(agent_id, id_json, el.type_refusal);
    return;
  }
  if (el.disabled) {
    AppendAuditLog(agent_id, "tab_type", tab_id, snap_url, "disabled");
    SendFailedReply(agent_id, id_json, "that element is disabled");
    return;
  }
  if (!el.takes_text) {
    AppendAuditLog(agent_id, "tab_type", tab_id, snap_url, "not_text");
    SendFailedReply(agent_id, id_json, "that element does not take text");
    return;
  }

  const std::string type_role = el.role;
  const std::string type_name = el.name;
  SetAgentLiveAction(agent_id,
                     "Typing in \"" + SanitizePeerText(type_name, 36) + "\"");

  // Gate consequential form submissions (`submit: true`) using the same
  // unified HITL approval gate by inspecting the target field and its form's
  // submit control inside an isolated JS world BEFORE typing or pressing Enter.
  if (submit && !hitl_approved) {
    EnsureIsolatedWorldContext(
        tab_id,
        base::BindOnce(
            [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
               std::string id_json, uint32_t tab_id, int32_t element_ref,
               uint64_t snap_doc_gen, std::string snap_url,
               std::string type_name, std::string text, bool iso_ok,
               int iso_ctx_id) {
              if (!self) {
                return;
              }
              std::string err;
              if (!self->VerifyLivePageForAction(agent_id, tab_id, snap_doc_gen,
                                                 snap_url, true, &err)) {
                self->SendFailedReply(agent_id, id_json, err);
                return;
              }
              if (!iso_ok || iso_ctx_id <= 0) {
                self->SendFailedReply(
                    agent_id, id_json,
                    "could not verify form submission safely in isolated world");
                return;
              }
              base::DictValue res_params;
              res_params.Set("backendNodeId", element_ref);
              res_params.Set("executionContextId", iso_ctx_id);
              self->SendCdpCommandAsync(
                  tab_id, "DOM.resolveNode", std::move(res_params),
                  kCdpDefaultTimeout,
                  base::BindOnce(
                      [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
                         std::string id_json, uint32_t tab_id,
                         int32_t element_ref, uint64_t snap_doc_gen,
                         std::string snap_url, std::string type_name,
                         std::string text, bool ok, std::string r_json) {
                        if (!self) {
                          return;
                        }
                        std::string oid;
                        if (ok && !r_json.empty()) {
                          if (auto p = base::JSONReader::Read(
                                  r_json, base::JSON_PARSE_RFC);
                              p && p->is_dict()) {
                            if (const auto* o = p->GetDict().FindDict("object")) {
                              if (const auto* s = o->FindString("objectId")) {
                                oid = *s;
                              }
                            }
                          }
                        }
                        if (oid.empty()) {
                          // Fail CLOSED: never promote an uninspected form
                          // submit to hitl_approved=true.
                          self->AppendAuditLog(agent_id, "tab_type", tab_id,
                                               snap_url,
                                               "submit_inspect_failed");
                          self->SendFailedReply(
                              agent_id, id_json,
                              "could not verify form submission safely; submit blocked");
                          return;
                        }
                        base::DictValue call_params;
                        call_params.Set("objectId", oid);
                        call_params.Set("returnByValue", true);
                        call_params.Set(
                            "functionDeclaration",
                            "function() {"
                            " const f = this.form || (this.closest ? this.closest('form') : null);"
                            " if (!f) return JSON.stringify({inForm:false, label:'', action:''});"
                            " const sub = f.querySelector('button[type=\"submit\"], input[type=\"submit\"], button:not([type])');"
                            " const lbl = sub ? (sub.getAttribute('aria-label') || sub.value || sub.innerText || sub.textContent || '').trim() : '';"
                            " return JSON.stringify({inForm:true, label: lbl.slice(0, 120), action: String(f.getAttribute('action') || '').slice(0, 200)});"
                            "}");
                        self->SendCdpCommandAsync(
                            tab_id, "Runtime.callFunctionOn",
                            std::move(call_params), kCdpDefaultTimeout,
                            base::BindOnce(
                                [](base::WeakPtr<AssAgentService> self,
                                   uint64_t agent_id, std::string id_json,
                                   uint32_t tab_id, int32_t element_ref,
                                   std::string snap_url, std::string type_name,
                                   std::string text, bool c_ok,
                                   std::string c_json) {
                                  if (!self) {
                                    return;
                                  }
                                  if (!c_ok || c_json.empty()) {
                                    // Fail CLOSED if isolated-world form check fails.
                                    self->AppendAuditLog(
                                        agent_id, "tab_type", tab_id, snap_url,
                                        "submit_inspect_failed");
                                    self->SendFailedReply(
                                        agent_id, id_json,
                                        "could not verify form submission safely; submit blocked");
                                    return;
                                  }
                                  std::string submit_label = type_name;
                                  std::string check_url = snap_url;
                                  if (c_ok && !c_json.empty()) {
                                    if (auto p = base::JSONReader::Read(
                                            c_json, base::JSON_PARSE_RFC);
                                        p && p->is_dict()) {
                                      if (const auto* r =
                                              p->GetDict().FindDict("result")) {
                                        if (const auto* v =
                                                r->FindString("value")) {
                                          if (auto inner =
                                                  base::JSONReader::Read(
                                                      *v,
                                                      base::JSON_PARSE_RFC);
                                              inner && inner->is_dict()) {
                                            if (const auto* l =
                                                    inner->GetDict().FindString(
                                                        "label");
                                                l && !l->empty()) {
                                              submit_label = *l;
                                            }
                                            if (const auto* act =
                                                    inner->GetDict().FindString(
                                                        "action");
                                                act && !act->empty()) {
                                              check_url = snap_url + " " + *act;
                                            }
                                          }
                                        }
                                      }
                                    }
                                  }
                                  ScopedAgentBytes reason_bytes;
                                  const std::string role_str = "form_submit";
                                  if (ass_agent_check_consequential(
                                          role_str.data(), role_str.size(),
                                          submit_label.data(),
                                          submit_label.size(), check_url.data(),
                                          check_url.size(),
                                          reason_bytes.out_ptr(),
                                          reason_bytes.out_len())) {
                                    std::string reason =
                                        reason_bytes.to_string();
                                    if (self->IsIsolatedHeadlessWorker()) {
                                      self->AppendAuditLog(
                                          agent_id, "tab_type", tab_id,
                                          snap_url,
                                          "headless_consequential_blocked");
                                      self->SendFailedReply(
                                          agent_id, id_json,
                                          "consequential form submit blocked in unattended headless worker (" +
                                              reason + ")");
                                      return;
                                    }
                                    std::string safe_lbl =
                                        SanitizePeerText(submit_label, 64);
                                    self->QueuePendingAction(
                                        agent_id, tab_id, id_json, reason,
                                        "Submit form \"" + safe_lbl + "\"",
                                        GURL(snap_url),
                                        base::BindOnce(
                                            &AssAgentService::HandleToolType,
                                            self->weak_factory_.GetWeakPtr(),
                                            agent_id, id_json, tab_id,
                                            element_ref, false, text,
                                            /*submit=*/true,
                                            /*hitl_approved=*/true));
                                    return;
                                  }
                                  self->HandleToolType(agent_id, id_json,
                                                       tab_id, element_ref,
                                                       false, text,
                                                       /*submit=*/true,
                                                       /*hitl_approved=*/true);
                                },
                                self, agent_id, id_json, tab_id, element_ref,
                                snap_url, type_name, text));
                      },
                      self, agent_id, id_json, tab_id, element_ref,
                      snap_doc_gen, snap_url, type_name, text));
            },
            weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, element_ref,
            snap_doc_gen, snap_url, type_name, text));
    return;
  }

  const size_t char_count = CountUtf8CodePoints(text);
  base::DictValue scroll_params;
  scroll_params.Set("backendNodeId", element_ref);
  SendCdpCommandAsync(tab_id, "DOM.scrollIntoViewIfNeeded",
                      std::move(scroll_params), kCdpDefaultTimeout,
                      base::DoNothing());

  base::DictValue desc_params;
  desc_params.Set("backendNodeId", element_ref);
  desc_params.Set("depth", 0);
  SendCdpCommandAsync(
      tab_id, "DOM.describeNode", std::move(desc_params), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
             std::string id_json, uint32_t tab_id, int32_t element_ref,
             uint64_t snap_doc_gen, std::string text, bool submit,
             size_t char_count, std::string snap_url, std::string type_role,
             std::string type_name, bool desc_ok, std::string desc_json) {
            if (!self) {
              return;
            }
            std::string err;
            if (!self->VerifyLivePageForAction(agent_id, tab_id, snap_doc_gen,
                                               snap_url, true, &err)) {
              self->SendFailedReply(agent_id, id_json, err);
              return;
            }
            if (!desc_ok || desc_json.empty()) {
              self->AppendAuditLog(agent_id, "tab_type", tab_id, snap_url,
                                   "describe_failed");
              self->SendFailedReply(
                  agent_id, id_json,
                  "that field could not be classified; agents cannot type into it");
              return;
            }
            ScopedAgentBytes refusal;
            if (ass_agent_classify_hit_node(desc_json.data(), desc_json.size(),
                                            refusal.out_ptr(),
                                            refusal.out_len())) {
              std::string reason = refusal.to_string();
              self->AppendAuditLog(agent_id, "tab_type", tab_id, snap_url,
                                   reason);
              self->SendFailedReply(agent_id, id_json, reason);
              return;
            }
            if (auto parsed =
                    base::JSONReader::Read(desc_json, base::JSON_PARSE_RFC);
                parsed && parsed->is_dict()) {
              const base::DictValue* node = parsed->GetDict().FindDict("node");
              if (!node) {
                node = &parsed->GetDict();
              }
              if (const base::ListValue* attrs = node->FindList("attributes")) {
                for (size_t i = 0; i + 1 < attrs->size(); i += 2) {
                  const std::string* k = (*attrs)[i].GetIfString();
                  const std::string* v = (*attrs)[i + 1].GetIfString();
                  if (!k || !v) {
                    continue;
                  }
                  const std::string lk = base::ToLowerASCII(*k);
                  const std::string lv = base::ToLowerASCII(*v);
                  if ((lk == "type" && lv == "password") ||
                      (lk == "autocomplete" &&
                       (lv.find("password") != std::string::npos ||
                        lv.find("one-time-code") != std::string::npos ||
                        lv.find("cc-") != std::string::npos))) {
                    self->AppendAuditLog(agent_id, "tab_type", tab_id, snap_url,
                                         "live_sensitive_field_refused");
                    self->SendFailedReply(
                        agent_id, id_json,
                        "agents cannot type into password or payment fields");
                    return;
                  }
                }
              }
            }
            base::DictValue focus_params;
            focus_params.Set("backendNodeId", element_ref);
            self->SendCdpCommandAsync(
                tab_id, "DOM.focus", std::move(focus_params),
                kCdpDefaultTimeout,
                base::BindOnce(
                    [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
                       std::string id_json, uint32_t tab_id,
                       int32_t element_ref, uint64_t snap_doc_gen,
                       std::string text, bool submit, size_t char_count,
                       std::string snap_url, std::string type_role,
                       std::string type_name, bool focus_ok, std::string) {
                      if (!self) {
                        return;
                      }
                      std::string err;
                      if (!self->VerifyLivePageForAction(
                              agent_id, tab_id, snap_doc_gen, snap_url, true,
                              &err)) {
                        self->SendFailedReply(agent_id, id_json, err);
                        return;
                      }
                      if (!focus_ok) {
                        self->AppendAuditLog(agent_id, "tab_type", tab_id,
                                             snap_url, "no_keyboard");
                        self->SendFailedReply(
                            agent_id, id_json,
                            "the field did not take the keyboard");
                        return;
                      }
                      // Resolve & focus/verify strictly inside an ISOLATED JS
                      // world so untrusted page prototypes cannot hijack focus.
                      self->EnsureIsolatedWorldContext(
                          tab_id,
                          base::BindOnce(
                              [](base::WeakPtr<AssAgentService> self,
                                 uint64_t agent_id, std::string id_json,
                                 uint32_t tab_id, int32_t element_ref,
                                 uint64_t snap_doc_gen, std::string text,
                                 bool submit, size_t char_count,
                                 std::string snap_url, std::string type_role,
                                 std::string type_name, bool iso_ok,
                                 int iso_ctx_id) {
                                if (!self) {
                                  return;
                                }
                                if (!iso_ok || iso_ctx_id <= 0) {
                                  self->SendFailedReply(
                                      agent_id, id_json,
                                      "could not verify field focus safely in isolated world");
                                  return;
                                }
                                base::DictValue resolve_params;
                                resolve_params.Set("backendNodeId",
                                                   element_ref);
                                resolve_params.Set("executionContextId",
                                                   iso_ctx_id);
                                self->SendCdpCommandAsync(
                                    tab_id, "DOM.resolveNode",
                                    std::move(resolve_params),
                                    kCdpDefaultTimeout,
                                    base::BindOnce(
                                        [](base::WeakPtr<AssAgentService> self,
                                           uint64_t agent_id,
                                           std::string id_json, uint32_t tab_id,
                                           uint64_t snap_doc_gen,
                                           std::string text, bool submit,
                                           size_t char_count,
                                           std::string snap_url,
                                           std::string type_role,
                                           std::string type_name,
                                           bool resolve_ok,
                                           std::string resolve_json) {
                      if (!self) {
                        return;
                      }
                      std::string err;
                      if (!self->VerifyLivePageForAction(
                              agent_id, tab_id, snap_doc_gen, snap_url, true,
                              &err)) {
                        self->SendFailedReply(agent_id, id_json, err);
                        return;
                      }
                      std::string oid;
                      if (resolve_ok && !resolve_json.empty()) {
                        if (auto parsed = base::JSONReader::Read(
                                resolve_json, base::JSON_PARSE_RFC);
                            parsed && parsed->is_dict()) {
                          if (const base::DictValue* obj =
                                  parsed->GetDict().FindDict("object")) {
                            if (const std::string* s =
                                    obj->FindString("objectId")) {
                              oid = *s;
                            }
                          }
                        }
                      }
                      if (oid.empty()) {
                        self->AppendAuditLog(agent_id, "tab_type", tab_id,
                                             snap_url, "resolve_failed");
                        self->SendFailedReply(
                            agent_id, id_json,
                            "the field did not take the keyboard");
                        return;
                      }

                      // Await focus + select + activeElement verification
                      // BEFORE sending any browser-process Input.insertText.
                      base::DictValue call_params;
                      call_params.Set("objectId", oid);
                      call_params.Set("returnByValue", true);
                      call_params.Set(
                          "functionDeclaration",
                          "function() {"
                          " this.focus();"
                          " if (typeof this.select === 'function') { this.select(); }"
                          " else if (this.isContentEditable) {"
                          "   const r = document.createRange();"
                          "   r.selectNodeContents(this);"
                          "   const s = window.getSelection();"
                          "   s.removeAllRanges();"
                          "   s.addRange(r);"
                          " }"
                          " return document.activeElement === this;"
                          "}");
                      self->SendCdpCommandAsync(
                          tab_id, "Runtime.callFunctionOn",
                          std::move(call_params), kCdpDefaultTimeout,
                          base::BindOnce(
                              [](base::WeakPtr<AssAgentService> self,
                                 uint64_t agent_id, std::string id_json,
                                 uint32_t tab_id, uint64_t snap_doc_gen,
                                 std::string text, bool submit,
                                 size_t char_count, std::string snap_url,
                                 std::string type_role, std::string type_name,
                                 bool call_ok, std::string call_json) {
                                if (!self) {
                                  return;
                                }
                                std::string err;
                                if (!self->VerifyLivePageForAction(
                                        agent_id, tab_id, snap_doc_gen,
                                        snap_url, true, &err)) {
                                  self->SendFailedReply(agent_id, id_json, err);
                                  return;
                                }
                                bool has_focus = false;
                                if (call_ok && !call_json.empty()) {
                                  if (auto parsed = base::JSONReader::Read(
                                          call_json, base::JSON_PARSE_RFC);
                                      parsed && parsed->is_dict()) {
                                    if (const base::DictValue* res =
                                            parsed->GetDict().FindDict(
                                                "result")) {
                                      has_focus = res->FindBool("value")
                                                      .value_or(false);
                                    }
                                  }
                                }
                                if (!has_focus) {
                                  self->AppendAuditLog(agent_id, "tab_type",
                                                       tab_id, snap_url,
                                                       "no_keyboard");
                                  self->SendFailedReply(
                                      agent_id, id_json,
                                      "the field did not take the keyboard");
                                  return;
                                }

                                auto finish_type = base::BindOnce(
                                    [](base::WeakPtr<AssAgentService> self,
                                       uint64_t agent_id, std::string id_json,
                                       uint32_t tab_id, size_t char_count,
                                       std::string snap_url,
                                       std::string type_role,
                                       std::string type_name, std::string text,
                                       bool submit, bool ok, std::string) {
                                      if (!self) {
                                        return;
                                      }
                                      content::WebContents* wc =
                                          self->FindWebContentsByTabId(tab_id);
                                      if (!self->CheckAccess(agent_id,
                                                             tab_id) ||
                                          !wc) {
                                        self->SendFailedReply(
                                            agent_id, id_json,
                                            "access to that tab was revoked");
                                        return;
                                      }
                                      const bool loading = wc->IsLoading();
                                      if (loading ||
                                          wc->GetLastCommittedURL().spec() !=
                                              snap_url) {
                                        self->InvalidateTabSnapshot(agent_id,
                                                                    tab_id);
                                      }
                                      if (!ok) {
                                        self->AppendAuditLog(
                                            agent_id, "tab_type", tab_id,
                                            snap_url, "cdp_failed");
                                        self->SendFailedReply(
                                            agent_id, id_json,
                                            "the field did not take the keyboard");
                                        return;
                                      }
                                      {
                                        RecordedAction rec;
                                        rec.action = "type";
                                        rec.role = std::move(type_role);
                                        rec.name = std::move(type_name);
                                        rec.text = std::move(text);
                                        rec.submit = submit;
                                        self->RecordTabAction(tab_id,
                                                              std::move(rec));
                                      }
                                      base::DictValue payload;
                                      payload.Set("id",
                                                  static_cast<int>(tab_id));
                                      payload.Set("loading", loading);
                                      payload.Set("typed",
                                                  static_cast<int>(char_count));
                                      self->AppendAuditLog(agent_id, "tab_type",
                                                           tab_id, snap_url,
                                                           "ok");
                                      self->SendOkReply(agent_id, id_json,
                                                        payload);
                                    },
                                    self, agent_id, id_json, tab_id, char_count,
                                    snap_url, std::move(type_role),
                                    std::move(type_name), text, submit);

                                if (text.empty()) {
                                  base::DictValue bs_down;
                                  bs_down.Set("type", "rawKeyDown");
                                  bs_down.Set("key", "Backspace");
                                  bs_down.Set("code", "Backspace");
                                  bs_down.Set("windowsVirtualKeyCode", 8);
                                  self->SendCdpCommandAsync(
                                      tab_id, "Input.dispatchKeyEvent",
                                      std::move(bs_down), kCdpDefaultTimeout,
                                      base::DoNothing());
                                  base::DictValue bs_up;
                                  bs_up.Set("type", "keyUp");
                                  bs_up.Set("key", "Backspace");
                                  bs_up.Set("code", "Backspace");
                                  bs_up.Set("windowsVirtualKeyCode", 8);
                                  if (!submit) {
                                    self->SendCdpCommandAsync(
                                        tab_id, "Input.dispatchKeyEvent",
                                        std::move(bs_up), kCdpDefaultTimeout,
                                        std::move(finish_type));
                                    return;
                                  }
                                  self->SendCdpCommandAsync(
                                      tab_id, "Input.dispatchKeyEvent",
                                      std::move(bs_up), kCdpDefaultTimeout,
                                      base::DoNothing());
                                } else {
                                  base::DictValue ins;
                                  ins.Set("text", text);
                                  if (!submit) {
                                    self->SendCdpCommandAsync(
                                        tab_id, "Input.insertText",
                                        std::move(ins), kCdpDefaultTimeout,
                                        std::move(finish_type));
                                    return;
                                  }
                                  self->SendCdpCommandAsync(
                                      tab_id, "Input.insertText",
                                      std::move(ins), kCdpDefaultTimeout,
                                      base::DoNothing());
                                }

                                // Submit via Enter key sequence.
                                base::DictValue kd;
                                kd.Set("type", "rawKeyDown");
                                kd.Set("key", "Enter");
                                kd.Set("code", "Enter");
                                kd.Set("windowsVirtualKeyCode", 13);
                                kd.Set("text", "\r");
                                self->SendCdpCommandAsync(
                                    tab_id, "Input.dispatchKeyEvent",
                                    std::move(kd), kCdpDefaultTimeout,
                                    base::DoNothing());
                                base::DictValue ch;
                                ch.Set("type", "char");
                                ch.Set("text", "\r");
                                self->SendCdpCommandAsync(
                                    tab_id, "Input.dispatchKeyEvent",
                                    std::move(ch), kCdpDefaultTimeout,
                                    base::DoNothing());
                                base::DictValue ku;
                                ku.Set("type", "keyUp");
                                ku.Set("key", "Enter");
                                ku.Set("code", "Enter");
                                ku.Set("windowsVirtualKeyCode", 13);
                                self->SendCdpCommandAsync(
                                    tab_id, "Input.dispatchKeyEvent",
                                    std::move(ku), kCdpDefaultTimeout,
                                    std::move(finish_type));
                              },
                              self, agent_id, id_json, tab_id, snap_doc_gen,
                              std::move(text), submit, char_count, snap_url,
                              std::move(type_role), std::move(type_name)));
                                },
                                self, agent_id, id_json, tab_id, snap_doc_gen,
                                std::move(text), submit, char_count, snap_url,
                                std::move(type_role), std::move(type_name)));
                              },
                              self, agent_id, id_json, tab_id, element_ref,
                              snap_doc_gen, std::move(text), submit, char_count,
                              snap_url, std::move(type_role),
                              std::move(type_name)));
                    },
                    self, agent_id, id_json, tab_id, element_ref, snap_doc_gen,
                    std::move(text), submit, char_count, snap_url,
                    std::move(type_role), std::move(type_name)));
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, element_ref,
          snap_doc_gen, text, submit, char_count, snap_url,
          std::move(type_role), std::move(type_name)));
}

void AssAgentService::HandleToolScroll(uint64_t agent_id,
                                       const std::string& id_json,
                                       uint32_t tab_id,
                                       const std::string& direction,
                                       int32_t amount,
                                       std::optional<int32_t> element_ref,
                                       bool ref_is_alias) {
  std::string verify_err;
  content::WebContents* wc = VerifyLivePageForAction(
      agent_id, tab_id, std::nullopt, std::nullopt,
      /*require_not_loading=*/false, &verify_err);
  if (!wc) {
    SendFailedReply(agent_id, id_json, verify_err);
    return;
  }
  const std::string live_url = wc->GetLastCommittedURL().spec();
  const auto* tag = AgentTabTag::FromWebContents(wc);
  const uint64_t cur_doc_gen = tag ? tag->doc_generation() : 0;

  if (element_ref.has_value()) {
    auto snap_it = snapshots_.find({agent_id, tab_id});
    if (snap_it == snapshots_.end() ||
        snap_it->second.doc_generation != cur_doc_gen ||
        snap_it->second.address != live_url) {
      SendFailedReply(
          agent_id, id_json,
          "no element with that ref in this tab's last snapshot; call tab_snapshot");
      return;
    }
    int32_t resolved_ref = *element_ref;
    if (ref_is_alias) {
      auto alias_it = snap_it->second.aliases.find(*element_ref);
      if (alias_it == snap_it->second.aliases.end()) {
        SendFailedReply(
            agent_id, id_json,
            "no element with that ref in this tab's last snapshot; call tab_snapshot");
        return;
      }
      resolved_ref = alias_it->second;
    }
    if (!snap_it->second.elements.contains(resolved_ref)) {
      SendFailedReply(
          agent_id, id_json,
          "no element with that ref in this tab's last snapshot; call tab_snapshot");
      return;
    }
    base::DictValue params;
    params.Set("backendNodeId", resolved_ref);
    SendCdpCommandAsync(
        tab_id, "DOM.scrollIntoViewIfNeeded", std::move(params),
        kCdpDefaultTimeout,
        base::BindOnce(
            [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
               std::string id_json, uint32_t tab_id, std::string direction,
               int32_t amount, std::string live_url, bool ok, std::string) {
              if (!self) {
                return;
              }
              if (!self->CheckAccess(agent_id, tab_id)) {
                self->SendFailedReply(agent_id, id_json,
                                      "access to that tab was revoked");
                return;
              }
              if (!ok) {
                self->AppendAuditLog(agent_id, "tab_scroll", tab_id, live_url,
                                     "cdp_failed");
                self->SendFailedReply(agent_id, id_json,
                                      "that element could not be scrolled");
                return;
              }
              base::DictValue payload;
              payload.Set("id", static_cast<int>(tab_id));
              payload.Set("direction", direction);
              payload.Set("amount", amount);
              self->AppendAuditLog(agent_id, "tab_scroll", tab_id, live_url,
                                   "ok");
              self->SendOkReply(agent_id, id_json, payload);
            },
            weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, direction,
            amount, live_url));
    return;
  }

  SendCdpCommandAsync(
      tab_id, "Page.getLayoutMetrics", base::DictValue(), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
             std::string id_json, uint32_t tab_id, uint64_t cur_doc_gen,
             std::string direction, int32_t amount, std::string live_url,
             bool /*m_ok*/, std::string metrics_json) {
            if (!self) {
              return;
            }
            std::string err;
            if (!self->VerifyLivePageForAction(agent_id, tab_id, cur_doc_gen,
                                               live_url, false, &err)) {
              self->SendFailedReply(agent_id, id_json, err);
              return;
            }
            auto [vp_w, vp_h] = ParseViewportDimensions(metrics_json);
            double dx = 0.0;
            double dy = 0.0;
            if (direction == "down") dy = static_cast<double>(amount);
            else if (direction == "up") dy = -static_cast<double>(amount);
            else if (direction == "right") dx = static_cast<double>(amount);
            else if (direction == "left") dx = -static_cast<double>(amount);

            base::DictValue wheel;
            wheel.Set("type", "mouseWheel");
            wheel.Set("x", vp_w * 0.5);
            wheel.Set("y", vp_h * 0.5);
            wheel.Set("deltaX", dx);
            wheel.Set("deltaY", dy);
            self->SendCdpCommandAsync(
                tab_id, "Input.dispatchMouseEvent", std::move(wheel),
                kCdpDefaultTimeout,
                base::BindOnce(
                    [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
                       std::string id_json, uint32_t tab_id,
                       std::string direction, int32_t amount,
                       std::string live_url, bool ok, std::string) {
                      if (!self) {
                        return;
                      }
                      if (!self->CheckAccess(agent_id, tab_id)) {
                        self->SendFailedReply(agent_id, id_json,
                                              "access to that tab was revoked");
                        return;
                      }
                      if (!ok) {
                        self->AppendAuditLog(agent_id, "tab_scroll", tab_id,
                                             live_url, "cdp_failed");
                        self->SendFailedReply(agent_id, id_json,
                                              "the page could not be scrolled");
                        return;
                      }
                      {
                        RecordedAction rec;
                        rec.action = "scroll";
                        rec.direction = direction;
                        rec.amount = amount;
                        self->RecordTabAction(tab_id, std::move(rec));
                      }
                      base::DictValue payload;
                      payload.Set("id", static_cast<int>(tab_id));
                      payload.Set("direction", direction);
                      payload.Set("amount", amount);
                      self->AppendAuditLog(agent_id, "tab_scroll", tab_id,
                                           live_url, "ok");
                      self->SendOkReply(agent_id, id_json, payload);
                    },
                    self, agent_id, id_json, tab_id, direction, amount,
                    live_url));
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, cur_doc_gen,
          direction, amount, live_url));
}

void AssAgentService::HandleToolKey(
    uint64_t agent_id,
    const std::string& id_json,
    uint32_t tab_id,
    const std::string& key,
    bool hitl_approved,
    std::optional<uint64_t> expected_doc_gen,
    std::optional<std::string> expected_url,
    std::optional<std::string> expected_active_sig) {
  const KeySpec* spec = LookupKeySpec(key);
  if (!spec) {
    SendFailedReply(agent_id, id_json, "invalid arguments");
    return;
  }
  std::string verify_err;
  content::WebContents* wc = VerifyLivePageForAction(
      agent_id, tab_id, expected_doc_gen,
      expected_url ? std::optional<std::string_view>(*expected_url)
                   : std::nullopt,
      /*require_not_loading=*/false, &verify_err);
  if (!wc) {
    SendFailedReply(agent_id, id_json, verify_err);
    return;
  }
  const std::string live_url = wc->GetLastCommittedURL().spec();
  const auto* tag = AgentTabTag::FromWebContents(wc);
  const uint64_t cur_doc_gen = tag ? tag->doc_generation() : 0;

  auto dispatch_key = base::BindOnce(
      [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
         std::string id_json, uint32_t tab_id, uint64_t cur_doc_gen,
         std::string key, std::string live_url) {
        if (!self) {
          return;
        }
        std::string err;
        if (!self->VerifyLivePageForAction(agent_id, tab_id, cur_doc_gen,
                                           live_url, false, &err)) {
          self->SendFailedReply(agent_id, id_json, err);
          return;
        }
        const KeySpec* spec = LookupKeySpec(key);
        if (!spec) {
          self->SendFailedReply(agent_id, id_json, "invalid arguments");
          return;
        }
        base::DictValue down;
        down.Set("type", "rawKeyDown");
        down.Set("key", spec->key);
        down.Set("code", spec->code);
        down.Set("windowsVirtualKeyCode", spec->vk);
        if (spec->modifiers != 0) {
          down.Set("modifiers", spec->modifiers);
        }
        if (spec->text[0] != '\0') {
          down.Set("text", spec->text);
        }
        self->SendCdpCommandAsync(tab_id, "Input.dispatchKeyEvent",
                                  std::move(down), kCdpDefaultTimeout,
                                  base::DoNothing());

        if (spec->text[0] != '\0') {
          base::DictValue ch;
          ch.Set("type", "char");
          ch.Set("text", spec->text);
          if (spec->modifiers != 0) {
            ch.Set("modifiers", spec->modifiers);
          }
          self->SendCdpCommandAsync(tab_id, "Input.dispatchKeyEvent",
                                    std::move(ch), kCdpDefaultTimeout,
                                    base::DoNothing());
        }

        base::DictValue up;
        up.Set("type", "keyUp");
        up.Set("key", spec->key);
        up.Set("code", spec->code);
        up.Set("windowsVirtualKeyCode", spec->vk);
        if (spec->modifiers != 0) {
          up.Set("modifiers", spec->modifiers);
        }
        self->SendCdpCommandAsync(
            tab_id, "Input.dispatchKeyEvent", std::move(up), kCdpDefaultTimeout,
            base::BindOnce(
                [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
                   std::string id_json, uint32_t tab_id, std::string key,
                   std::string live_url, bool ok, std::string) {
                  if (!self) {
                    return;
                  }
                  if (!self->CheckAccess(agent_id, tab_id)) {
                    self->SendFailedReply(agent_id, id_json,
                                          "access to that tab was revoked");
                    return;
                  }
                  if (!ok) {
                    self->AppendAuditLog(agent_id, "tab_key", tab_id, live_url,
                                         "cdp_failed");
                    self->SendFailedReply(agent_id, id_json,
                                          "the key could not be sent");
                    return;
                  }
                  base::DictValue payload;
                  payload.Set("id", static_cast<int>(tab_id));
                  payload.Set("key", key);
                  RecordedAction rec;
                  rec.action = "key";
                  rec.key = key;
                  self->RecordTabAction(tab_id, std::move(rec));
                  self->AppendAuditLog(agent_id, "tab_key", tab_id, live_url,
                                       "ok");
                  self->SendOkReply(agent_id, id_json, payload);
                },
                self, agent_id, id_json, tab_id, key, live_url));
      },
      weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, cur_doc_gen, key,
      live_url);

  // Guard Enter and Space against activating focused file inputs, OS pickers,
  // frames, labels linked to protected controls, AND consequential buttons/forms
  // (evaluated strictly inside an isolated JS world).
  if (key == "Enter" || key == "Space") {
    const std::string expr =
        "(() => {"
        " const el = document.activeElement;"
        " if (!el || el === document.body || el === document.documentElement) return '';"
        " const lbl = el.closest ? el.closest('label') : null;"
        " const target = (lbl && lbl.control) ? lbl.control : el;"
        " const attrs = [];"
        " for (const a of (target.attributes || [])) { attrs.push(a.name, a.value); }"
        " let role = (target.getAttribute('role') || '').toLowerCase();"
        " const tag = (target.tagName || '').toUpperCase();"
        " if (!role) {"
        "   if (tag === 'BUTTON' || (tag === 'INPUT' && /^(submit|button|image)$/i.test(target.type || ''))) role = 'button';"
        "   else if (tag === 'A') role = 'link';"
        "   else if (tag === 'INPUT' || tag === 'TEXTAREA') role = 'textbox';"
        " }"
        " let name = (target.getAttribute('aria-label') || target.value || target.innerText || target.textContent || '').trim();"
        " let actionUrl = '';"
        " const f = target.form || (target.closest ? target.closest('form') : null);"
        " if (f && (role === 'textbox' || role === '')) {"
        "   const sub = f.querySelector('button[type=\"submit\"], input[type=\"submit\"], button:not([type])');"
        "   if (sub) {"
        "     const subLbl = (sub.getAttribute('aria-label') || sub.value || sub.innerText || sub.textContent || '').trim();"
        "     if (subLbl) name = subLbl;"
        "     role = 'form_submit';"
        "   }"
        "   actionUrl = String(f.getAttribute('action') || '').slice(0, 200);"
        " }"
        " return JSON.stringify({nodeName: target.nodeName, attributes: attrs, role, name: name.slice(0, 120), actionUrl});"
        "})()";
    EvaluateInIsolatedWorld(
        tab_id, expr, /*await_promise=*/false, kCdpDefaultTimeout,
        base::BindOnce(
            [](base::WeakPtr<AssAgentService> self, uint64_t agent_id,
               std::string id_json, uint32_t tab_id, uint64_t cur_doc_gen,
               std::string key, std::string live_url, bool hitl_approved,
               std::optional<std::string> expected_active_sig,
               base::OnceClosure proceed, bool ok, std::string raw_res) {
              if (!self) {
                return;
              }
              if (!ok || raw_res.empty()) {
                self->AppendAuditLog(agent_id, "tab_key", tab_id, live_url,
                                     "active_element_check_failed");
                self->SendFailedReply(
                    agent_id, id_json,
                    "that element could not be classified; agents cannot activate it");
                return;
              }
              std::string node_json;
              bool parsed_ok = false;
              if (auto parsed =
                      base::JSONReader::Read(raw_res, base::JSON_PARSE_RFC);
                  parsed && parsed->is_dict()) {
                if (const auto* r = parsed->GetDict().FindDict("result")) {
                  if (const auto* val = r->FindString("value")) {
                    node_json = *val;
                    parsed_ok = true;
                  }
                }
              }
              if (!parsed_ok) {
                self->SendFailedReply(
                    agent_id, id_json,
                    "that element could not be classified; agents cannot activate it");
                return;
              }
              if (hitl_approved && expected_active_sig.has_value() &&
                  node_json.empty()) {
                self->SendFailedReply(
                    agent_id, id_json,
                    "focused element changed before approved key action could run");
                return;
              }
              if (!node_json.empty()) {
                ScopedAgentBytes refusal;
                if (ass_agent_classify_hit_node(
                        node_json.data(), node_json.size(), refusal.out_ptr(),
                        refusal.out_len())) {
                  std::string reason = refusal.to_string();
                  self->AppendAuditLog(agent_id, "tab_key", tab_id, live_url,
                                       reason);
                  self->SendFailedReply(agent_id, id_json, reason);
                  return;
                }
                if (auto info = base::JSONReader::Read(node_json,
                                                       base::JSON_PARSE_RFC);
                    info && info->is_dict()) {
                  const base::DictValue& d = info->GetDict();
                  std::string el_node =
                      d.FindString("nodeName") ? *d.FindString("nodeName") : "";
                  std::string el_role =
                      d.FindString("role") ? *d.FindString("role") : "";
                  if (el_role.empty()) {
                    el_role = "key_activate";
                  }
                  std::string el_name =
                      d.FindString("name") ? *d.FindString("name") : "";
                  std::string el_act =
                      d.FindString("actionUrl") ? *d.FindString("actionUrl") : "";
                  std::string active_sig =
                      el_node + "|" + el_role + "|" + el_name + "|" + el_act;
                  if (hitl_approved && expected_active_sig.has_value() &&
                      active_sig != *expected_active_sig) {
                    self->AppendAuditLog(agent_id, "tab_key", tab_id, live_url,
                                         "active_element_changed_after_approval");
                    self->SendFailedReply(
                        agent_id, id_json,
                        "focused element changed before approved key action could run");
                    return;
                  }
                  if (!hitl_approved) {
                    std::string check_url = live_url;
                    if (!el_act.empty()) {
                      check_url += " " + el_act;
                    }
                    ScopedAgentBytes reason_bytes;
                    if (ass_agent_check_consequential(
                            el_role.data(), el_role.size(), el_name.data(),
                            el_name.size(), check_url.data(), check_url.size(),
                            reason_bytes.out_ptr(), reason_bytes.out_len())) {
                      std::string reason = reason_bytes.to_string();
                      if (self->IsIsolatedHeadlessWorker()) {
                        self->AppendAuditLog(agent_id, "tab_key", tab_id,
                                             live_url,
                                             "headless_consequential_blocked");
                        self->SendFailedReply(
                            agent_id, id_json,
                            "consequential keyboard activation blocked in unattended headless worker (" +
                                reason + ")");
                        return;
                      }
                      std::string safe_lbl = SanitizePeerText(el_name, 64);
                      self->QueuePendingAction(
                          agent_id, tab_id, id_json, reason,
                          "Press " + key + " on \"" + safe_lbl + "\"",
                          GURL(live_url),
                          base::BindOnce(
                              &AssAgentService::HandleToolKey,
                              self->weak_factory_.GetWeakPtr(), agent_id,
                              id_json, tab_id, key, /*hitl_approved=*/true,
                              cur_doc_gen, live_url, active_sig));
                      return;
                    }
                  }
                }
              }
              std::move(proceed).Run();
            },
            weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, cur_doc_gen,
            key, live_url, hitl_approved, std::move(expected_active_sig),
            std::move(dispatch_key)));
    return;
  }

  std::move(dispatch_key).Run();
}

void AssAgentService::HandleToolConsole(uint64_t agent_id,
                                        const std::string& id_json,
                                        uint32_t tab_id,
                                        const std::string& level,
                                        size_t limit) {
  EnsureCdpSessionForTab(tab_id);
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  const std::string live_url = wc ? wc->GetLastCommittedURL().spec() : "";

  std::string raw_json = "[]";
  if (auto it = cdp_sessions_.find(tab_id); it != cdp_sessions_.end()) {
    raw_json = it->second->SerializeConsoleJson();
  }
  ScopedAgentBytes out;
  int32_t rc = ass_agent_sanitize_console(
      raw_json.data(), raw_json.size(), level.data(), level.size(), limit,
      out.out_ptr(), out.out_len());
  auto parsed = (rc == 0 && !out.empty())
                    ? base::JSONReader::Read(out.as_string_view(),
                                             base::JSON_PARSE_RFC)
                    : std::nullopt;
  if (!parsed || !parsed->is_dict()) {
    SendFailedReply(agent_id, id_json, "console entries could not be read");
    return;
  }
  base::DictValue payload = std::move(*parsed).TakeDict();
  payload.Set("id", static_cast<int>(tab_id));
  AppendAuditLog(agent_id, "tab_console", tab_id, live_url, "ok");
  SendOkReply(agent_id, id_json, payload);
}

void AssAgentService::HandleToolNetwork(uint64_t agent_id,
                                        const std::string& id_json,
                                        uint32_t tab_id,
                                        size_t limit,
                                        bool failed_only) {
  EnsureCdpSessionForTab(tab_id);
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  const std::string live_url = wc ? wc->GetLastCommittedURL().spec() : "";

  std::string raw_json = "[]";
  if (auto it = cdp_sessions_.find(tab_id); it != cdp_sessions_.end()) {
    it->second->EnsureNetworkEnabled();
    raw_json = it->second->SerializeNetworkJson();
  }
  ScopedAgentBytes out;
  int32_t rc = ass_agent_sanitize_network(raw_json.data(), raw_json.size(),
                                          limit, failed_only, out.out_ptr(),
                                          out.out_len());
  auto parsed = (rc == 0 && !out.empty())
                    ? base::JSONReader::Read(out.as_string_view(),
                                             base::JSON_PARSE_RFC)
                    : std::nullopt;
  if (!parsed || !parsed->is_dict()) {
    SendFailedReply(agent_id, id_json, "network entries could not be read");
    return;
  }
  base::DictValue payload = std::move(*parsed).TakeDict();
  payload.Set("id", static_cast<int>(tab_id));
  AppendAuditLog(agent_id, "tab_network", tab_id, live_url, "ok");
  SendOkReply(agent_id, id_json, payload);
}

void AssAgentService::SendOkReply(uint64_t agent_id,
                                  const std::string& id_json,
                                  const base::DictValue& payload) {
  EndAgentToolCall(agent_id);
  if (HandleInternalReplayReply(agent_id, /*ok=*/true, &payload,
                                std::string())) {
    return;
  }
  std::string val_json;
  if (!base::JSONWriter::Write(payload, &val_json)) {
    SendFallbackRpcError(agent_id, id_json);
    return;
  }
  ScopedAgentBytes out;
  if (ass_agent_format_ok(id_json.data(), id_json.size(), val_json.data(),
                          val_json.size(), out.out_ptr(), out.out_len()) == 0 &&
      !out.empty()) {
    WriteLineToClient(agent_id, out.to_string());
    return;
  }
  SendFallbackRpcError(agent_id, id_json);
}

void AssAgentService::SendImageReply(uint64_t agent_id,
                                     const std::string& id_json,
                                     const std::string& b64_data,
                                     const std::string& mime,
                                     const base::DictValue& meta) {
  EndAgentToolCall(agent_id);
  std::string meta_json;
  if (!base::JSONWriter::Write(meta, &meta_json)) {
    SendFallbackRpcError(agent_id, id_json);
    return;
  }
  ScopedAgentBytes out;
  if (ass_agent_format_ok_image(id_json.data(), id_json.size(), b64_data.data(),
                                b64_data.size(), mime.data(), mime.size(),
                                meta_json.data(), meta_json.size(),
                                out.out_ptr(), out.out_len()) == 0 &&
      !out.empty()) {
    WriteLineToClient(agent_id, out.to_string());
    return;
  }
  SendFallbackRpcError(agent_id, id_json);
}

void AssAgentService::SendFailedReply(uint64_t agent_id,
                                      const std::string& id_json,
                                      const std::string& message) {
  EndAgentToolCall(agent_id);
  if (HandleInternalReplayReply(agent_id, /*ok=*/false, nullptr, message)) {
    return;
  }
  ScopedAgentBytes out;
  if (ass_agent_format_failed(id_json.data(), id_json.size(), message.data(),
                              message.size(), out.out_ptr(),
                              out.out_len()) == 0 &&
      !out.empty()) {
    WriteLineToClient(agent_id, out.to_string());
    return;
  }
  SendFallbackRpcError(agent_id, id_json);
}

void AssAgentService::SendFallbackRpcError(uint64_t agent_id,
                                           const std::string& id_json) {
  EndAgentToolCall(agent_id);
  const std::string safe_id = id_json.empty() ? "null" : id_json;
  WriteLineToClient(
      agent_id,
      "{\"jsonrpc\":\"2.0\",\"id\":" + safe_id +
          ",\"error\":{\"code\":-32603,\"message\":\"internal reply error\"}}");
}

void AssAgentService::EnsureIsolatedWorldContext(
    uint32_t tab_id,
    base::OnceCallback<void(bool ok, int context_id)> callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  SendCdpCommandAsync(
      tab_id, "Page.getFrameTree", base::DictValue(), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint32_t tab_id,
             base::OnceCallback<void(bool, int)> cb, bool ok,
             std::string raw) {
            if (!self || !ok || raw.empty()) {
              std::move(cb).Run(false, 0);
              return;
            }
            std::string frame_id;
            if (auto parsed =
                    base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
                parsed && parsed->is_dict()) {
              if (const auto* ft = parsed->GetDict().FindDict("frameTree")) {
                if (const auto* f = ft->FindDict("frame")) {
                  if (const auto* fid = f->FindString("id")) {
                    frame_id = *fid;
                  }
                }
              }
            }
            if (frame_id.empty()) {
              std::move(cb).Run(false, 0);
              return;
            }
            base::DictValue params;
            params.Set("frameId", frame_id);
            params.Set("worldName", "ass_agent_isolated");
            params.Set("grantUniveralAccess", false);
            self->SendCdpCommandAsync(
                tab_id, "Page.createIsolatedWorld", std::move(params),
                kCdpDefaultTimeout,
                base::BindOnce(
                    [](base::OnceCallback<void(bool, int)> cb, bool w_ok,
                       std::string w_raw) {
                      int ctx_id = 0;
                      if (w_ok && !w_raw.empty()) {
                        if (auto p = base::JSONReader::Read(
                                w_raw, base::JSON_PARSE_RFC);
                            p && p->is_dict()) {
                          ctx_id = p->GetDict()
                                       .FindInt("executionContextId")
                                       .value_or(0);
                        }
                      }
                      std::move(cb).Run(w_ok && ctx_id > 0, ctx_id);
                    },
                    std::move(cb)));
          },
          weak_factory_.GetWeakPtr(), tab_id, std::move(callback)));
}

void AssAgentService::EvaluateInIsolatedWorld(uint32_t tab_id,
                                              const std::string& expression,
                                              bool await_promise,
                                              base::TimeDelta timeout,
                                              CdpCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  EnsureIsolatedWorldContext(
      tab_id,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint32_t tab_id,
             std::string expr, bool await_p, base::TimeDelta timeout,
             CdpCallback cb, bool ok, int ctx_id) {
            if (!self || !ok || ctx_id <= 0) {
              std::move(cb).Run(false, std::string());
              return;
            }
            base::DictValue params;
            params.Set("expression", std::move(expr));
            params.Set("contextId", ctx_id);
            params.Set("returnByValue", true);
            if (await_p) {
              params.Set("awaitPromise", true);
            }
            self->SendCdpCommandAsync(tab_id, "Runtime.evaluate",
                                      std::move(params), timeout,
                                      std::move(cb));
          },
          weak_factory_.GetWeakPtr(), tab_id, expression, await_promise,
          timeout, std::move(callback)));
}

void AssAgentService::RecordTabAction(uint32_t tab_id, RecordedAction action) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto& vec = recorded_actions_[tab_id];
  if (vec.size() >= 128) {
    vec.erase(vec.begin());
  }
  vec.push_back(std::move(action));
}

void AssAgentService::SetAgentLiveAction(uint64_t agent_id,
                                         const std::string& action_text) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    it->second->live_action = SanitizePeerText(action_text, 72);
    NotifyTabsChanged();
  }
}

void AssAgentService::BeginAgentToolCall(uint64_t agent_id,
                                         const std::string& action_text) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    ++it->second->in_flight_calls;
    it->second->call_started_at = base::TimeTicks::Now();
    it->second->live_action = SanitizePeerText(action_text, 72);
    if (!it->second->is_internal_replay) {
      NotifyTabsChanged();
    }
  }
}

void AssAgentService::EndAgentToolCall(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    if (it->second->in_flight_calls > 0) {
      --it->second->in_flight_calls;
    }
    if (it->second->in_flight_calls == 0 && !it->second->is_internal_replay) {
      NotifyTabsChanged();
    }
  }
}

void AssAgentService::HandleToolTabRecordedActions(uint64_t agent_id,
                                                   const std::string& id_json,
                                                   uint32_t tab_id,
                                                   bool clear) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::ListValue steps;
  if (auto it = recorded_actions_.find(tab_id); it != recorded_actions_.end()) {
    for (const RecordedAction& a : it->second) {
      base::DictValue s;
      s.Set("action", a.action);
      if (!a.url.empty()) {
        s.Set("url", a.url);
      }
      if (!a.space.empty()) {
        s.Set("space", a.space);
      }
      if (!a.role.empty()) {
        s.Set("role", a.role);
      }
      if (!a.name.empty()) {
        s.Set("name", a.name);
      }
      if (!a.text.empty()) {
        s.Set("text", a.text);
      }
      if (!a.key.empty()) {
        s.Set("key", a.key);
      }
      if (!a.direction.empty()) {
        s.Set("direction", a.direction);
      }
      if (a.amount > 0) {
        s.Set("amount", a.amount);
      }
      if (a.seconds > 0.0) {
        s.Set("seconds", a.seconds);
      }
      if (a.submit) {
        s.Set("submit", true);
      }
      steps.Append(std::move(s));
    }
    if (clear) {
      it->second.clear();
    }
  }
  base::DictValue payload;
  payload.Set("id", static_cast<int>(tab_id));
  payload.Set("steps", std::move(steps));
  AppendAuditLog(agent_id, "tab_recorded_actions", tab_id, std::string(), "ok");
  SendOkReply(agent_id, id_json, payload);
}

void AssAgentService::HandleToolTabCdp(uint64_t agent_id,
                                       const std::string& id_json,
                                       uint32_t tab_id,
                                       const std::string& method,
                                       base::DictValue params) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // P0 guard: raw `tab_cdp` is OFF by default on desktop connections (enabled
  // in isolated `--ass-headless` workers or when explicitly granted via
  // `capabilities.cdp`) AND is strictly refused on non-agent Spaces (such as
  // shared Personal/Work tabs) so raw CDP can never bypass desktop guards.
  auto cit = connections_.find(agent_id);
  if (cit == connections_.end() ||
      (!cit->second->capabilities.cdp && !IsIsolatedHeadlessWorker())) {
    AppendAuditLog(agent_id, "tab_cdp", tab_id, method, "capability_denied");
    SendFailedReply(
        agent_id, id_json,
        "raw tab_cdp is disabled on desktop sessions by default; use guarded MCP tools or a headless worker");
    return;
  }
  content::WebContents* wc = FindWebContentsByTabId(tab_id);
  const auto& hooks = GetAgentSpaceHooks();
  if (!wc || !hooks.get_tab_space_id) {
    SendFailedReply(agent_id, id_json, "no such tab");
    return;
  }
  if (!IsIsolatedHeadlessWorker()) {
    const std::string space_id = hooks.get_tab_space_id.Run(wc);
    if (space_id != "agent") {
      AppendAuditLog(agent_id, "tab_cdp", tab_id, method,
                     "non_agent_space_denied");
      SendFailedReply(
          agent_id, id_json,
          "tab_cdp is restricted to isolated Agent Space tabs and headless workers");
      return;
    }
  }
  // Strict safe read/layout/diagnostics allowlist: never expose Runtime.*,
  // Input.*, Network.* cookie/body/header APIs, or Page.createIsolatedWorld /
  // setDocumentContent / addScriptToEvaluateOnNewDocument which would defeat
  // HITL gates, headless consequential blocks, field redaction, or domain allowlists.
  static constexpr std::string_view kAllowedCdpMethods[] = {
      "Page.getLayoutMetrics",
      "Page.getFrameTree",
      "Page.getNavigationHistory",
      "Page.reload",
      "Page.navigate",
      "Page.captureScreenshot",
      "DOM.getDocument",
      "DOM.querySelector",
      "DOM.querySelectorAll",
      "DOM.getBoxModel",
      "DOM.describeNode",
      "CSS.getComputedStyleForNode",
      "CSS.getMatchedStylesForNode",
      "Accessibility.getFullAXTree",
      "Emulation.setDeviceMetricsOverride",
      "Emulation.setEmulatedMedia",
      "Performance.getMetrics",
      "Overlay.highlightNode",
      "Overlay.hideHighlight",
  };
  bool allowed = false;
  for (std::string_view m : kAllowedCdpMethods) {
    if (method == m) {
      allowed = true;
      break;
    }
  }
  const bool blocked =
      (method == "Page.navigate" &&
       (!params.FindString("url") ||
        !IsUrlAllowedForTab(agent_id, tab_id,
                            GURL(*params.FindString("url"))))) ||
      (method == "Page.captureScreenshot" &&
       GetScope() == AgentScope::kLocalhost && HasNonLoopbackSubframe(wc));
  if (!allowed || blocked) {
    AppendAuditLog(agent_id, "tab_cdp", tab_id, method, "method_blocked");
    SendFailedReply(agent_id, id_json,
                    "CDP method blocked by Space-scoped security policy: " +
                        method);
    return;
  }
  SendCdpCommandAsync(
      tab_id, method, std::move(params), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t aid,
             std::string id_js, uint32_t tid, std::string meth, bool ok,
             std::string raw_res) {
            if (!self) {
              return;
            }
            if (!self->CheckAccess(aid, tid)) {
              self->SendFailedReply(aid, id_js, "access to that tab was revoked");
              return;
            }
            if (!ok) {
              self->AppendAuditLog(aid, "tab_cdp", tid, meth, "cdp_failed");
              self->SendFailedReply(aid, id_js,
                                    "CDP command failed: " + meth);
              return;
            }
            base::DictValue payload;
            payload.Set("id", static_cast<int>(tid));
            payload.Set("method", meth);
            if (auto parsed =
                    base::JSONReader::Read(raw_res, base::JSON_PARSE_RFC);
                parsed && parsed->is_dict()) {
              payload.Set("result", std::move(*parsed));
            } else {
              payload.Set("result", base::DictValue());
            }
            self->AppendAuditLog(aid, "tab_cdp", tid, meth, "ok");
            self->SendOkReply(aid, id_js, payload);
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, method));
}

void AssAgentService::HandleToolSessionHandoff(
    uint64_t agent_id,
    const std::string& id_json,
    const std::string& from_space,
    const std::string& to_space,
    std::vector<std::string> origins) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (from_space == to_space) {
    SendFailedReply(agent_id, id_json,
                    "from_space and to_space must be different");
    return;
  }
  const auto& hooks = GetAgentSpaceHooks();
  if (!profile_ || !hooks.has_space || !hooks.is_space_allowed_for_agents ||
      !hooks.copy_cookies_between_spaces) {
    SendFailedReply(agent_id, id_json, "session handoff is unavailable");
    return;
  }
  if (!hooks.has_space.Run(profile_, from_space) ||
      !hooks.has_space.Run(profile_, to_space)) {
    AppendAuditLog(agent_id, "session_handoff_request", std::nullopt,
                   from_space + "->" + to_space, "unknown_space");
    SendFailedReply(agent_id, id_json, "unknown source or destination Space");
    return;
  }
  if (!hooks.is_space_allowed_for_agents.Run(profile_, to_space)) {
    AppendAuditLog(agent_id, "session_handoff_request", std::nullopt,
                   from_space + "->" + to_space, "space_denied");
    SendFailedReply(
        agent_id, id_json,
        "destination Space does not allow agents; enable it in Space settings first");
    return;
  }
  for (const std::string& o : origins) {
    if (!IsUrlAllowedForAgent(agent_id, GURL(o))) {
      AppendAuditLog(agent_id, "session_handoff_request", std::nullopt, o,
                     "domain_allowlist_denied");
      SendFailedReply(
          agent_id, id_json,
          "handoff origin blocked by this agent's domain allowlist or scope");
      return;
    }
  }
  for (const auto& [_, existing] : pending_handoffs_) {
    if (existing.agent_id == agent_id) {
      SendFailedReply(agent_id, id_json,
                      "this agent already has a pending session handoff request");
      return;
    }
  }
  auto it = connections_.find(agent_id);
  std::string client_name = (it != connections_.end() && !it->second->client_name.empty())
                                ? it->second->client_name
                                : "Local agent";
  uint64_t hid = next_handoff_id_++;
  PendingHandoffRequest req;
  req.handoff_id = hid;
  req.agent_id = agent_id;
  req.id_json = id_json;
  req.client_name = std::move(client_name);
  req.from_space = from_space;
  req.to_space = to_space;
  req.from_private_space =
      !hooks.is_space_allowed_for_agents.Run(profile_, from_space);
  req.origins = std::move(origins);
  pending_handoffs_.emplace(hid, std::move(req));
  AppendAuditLog(agent_id, "session_handoff_request", std::nullopt,
                 from_space + "->" + to_space, "pending_approval");
  for (Observer& observer : observers_) {
    observer.OnPendingApprovalChanged();
  }
}

void AssAgentService::OnHandoffCookiesCopied(uint64_t agent_id,
                                             std::string id_json,
                                             std::string from_space,
                                             std::string to_space,
                                             std::vector<std::string> origins,
                                             bool ok,
                                             int copied_count,
                                             std::string error) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!CheckAccess(agent_id, std::nullopt)) {
    SendFailedReply(agent_id, id_json, "access_revoked");
    return;
  }
  if (!ok) {
    AppendAuditLog(agent_id, "session_handoff_request", std::nullopt,
                   from_space + "->" + to_space,
                   error.empty() ? "copy_failed" : error);
    SendFailedReply(agent_id, id_json,
                    error.empty() ? "session handoff failed" : error);
    return;
  }
  base::DictValue payload;
  payload.Set("approved", true);
  payload.Set("from_space", from_space);
  payload.Set("to_space", to_space);
  base::ListValue origin_list;
  for (const std::string& o : origins) {
    origin_list.Append(o);
  }
  payload.Set("origins", std::move(origin_list));
  payload.Set("copied_count", copied_count);
  AppendAuditLog(agent_id, "session_handoff_request", std::nullopt,
                 from_space + "->" + to_space,
                 "approved:" + base::NumberToString(copied_count));
  SendOkReply(agent_id, id_json, payload);
}

void AssAgentService::HandleToolWebMcpList(uint64_t agent_id,
                                           const std::string& id_json,
                                           uint32_t tab_id) {
  std::string verify_err;
  content::WebContents* wc = VerifyLivePageForAction(
      agent_id, tab_id, std::nullopt, std::nullopt, false, &verify_err);
  if (!wc) {
    SendFailedReply(agent_id, id_json, verify_err);
    return;
  }
  const std::string origin_str =
      url::Origin::Create(wc->GetLastCommittedURL()).Serialize();
  // Safe read-only W3C WebMCP inspector: reads navigator.modelContext or
  // document.modelContext tool descriptors without executing page tools.
  const std::string expr =
      "(() => {"
      " const mc = (navigator && navigator.modelContext) || (document && document.modelContext);"
      " if (!mc) return JSON.stringify({supported:false,tools:[]});"
      " const raw = typeof mc.listTools === 'function' ? mc.listTools() : (Array.isArray(mc.tools) ? mc.tools : []);"
      " const list = Array.isArray(raw) ? raw.slice(0, 32) : [];"
      " const tools = list.map((t) => ({"
      "   name: String((t && t.name) || '').slice(0, 64),"
      "   description: String((t && t.description) || '').slice(0, 256),"
      "   consequentialHint: Boolean(t && (t.consequentialHint || (t.annotations && t.annotations.destructiveHint)))"
      " })).filter((t) => t.name.length > 0);"
      " return JSON.stringify({supported:true,tools});"
      "})()";
  base::DictValue params;
  params.Set("expression", expr);
  params.Set("returnByValue", true);
  SendCdpCommandAsync(
      tab_id, "Runtime.evaluate", std::move(params), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t aid,
             std::string id_js, uint32_t tid, std::string origin, bool ok,
             std::string raw_res) {
            if (!self) {
              return;
            }
            std::string err;
            if (!self->VerifyLivePageForAction(aid, tid, std::nullopt,
                                               std::nullopt, false, &err)) {
              self->SendFailedReply(aid, id_js, err);
              return;
            }
            base::DictValue payload;
            payload.Set("id", static_cast<int>(tid));
            payload.Set("origin", origin);
            payload.Set("untrustedContentHint", true);
            payload.Set("supported", false);
            payload.Set("tools", base::ListValue());
            if (ok && !raw_res.empty()) {
              if (auto parsed = base::JSONReader::Read(raw_res, base::JSON_PARSE_RFC);
                  parsed && parsed->is_dict()) {
                if (const base::DictValue* r = parsed->GetDict().FindDict("result")) {
                  if (const std::string* val = r->FindString("value")) {
                    ScopedAgentBytes clean;
                    std::string clean_str = *val;
                    if (ass_agent_strip_invisible(val->data(), val->size(),
                                                  clean.out_ptr(),
                                                  clean.out_len()) == 0) {
                      clean_str = clean.to_string();
                    }
                    if (auto inner = base::JSONReader::Read(clean_str, base::JSON_PARSE_RFC);
                        inner && inner->is_dict()) {
                      payload.Set("supported",
                                  inner->GetDict().FindBool("supported").value_or(false));
                      if (const base::ListValue* tlist = inner->GetDict().FindList("tools")) {
                        payload.Set("tools", tlist->Clone());
                      }
                    }
                  }
                }
              }
            }
            self->AppendAuditLog(aid, "webmcp_list_tools", tid, origin, "ok");
            self->SendOkReply(aid, id_js, payload);
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, origin_str));
}

void AssAgentService::HandleToolWebMcpCall(uint64_t agent_id,
                                           const std::string& id_json,
                                           uint32_t tab_id,
                                           const std::string& tool_name,
                                           const std::string& args_json,
                                           bool hitl_approved,
                                           const std::string& expected_origin) {
  std::string verify_err;
  content::WebContents* wc = VerifyLivePageForAction(
      agent_id, tab_id, std::nullopt, std::nullopt, true, &verify_err);
  if (!wc) {
    SendFailedReply(agent_id, id_json, verify_err);
    return;
  }
  const GURL committed = wc->GetLastCommittedURL();
  const std::string origin_str = url::Origin::Create(committed).Serialize();
  if (hitl_approved && !expected_origin.empty() &&
      origin_str != expected_origin) {
    AppendAuditLog(agent_id, "webmcp_call_tool", tab_id, origin_str,
                   "origin_changed_after_approval");
    SendFailedReply(agent_id, id_json,
                    "page origin changed before approved WebMCP call could run");
    return;
  }
  // Gate EVERY WebMCP tool invocation by default behind the 500ms HITL card
  // (refuse in unattended headless workers).
  if (!hitl_approved) {
    if (IsIsolatedHeadlessWorker()) {
      AppendAuditLog(agent_id, "webmcp_call_tool", tab_id, origin_str,
                     "headless_webmcp_blocked");
      SendFailedReply(
          agent_id, id_json,
          "WebMCP tool invocation requires human approval and is blocked in headless worker");
      return;
    }
    QueuePendingAction(
        agent_id, tab_id, id_json, "WebMCP page tool",
        "WebMCP tool \"" + tool_name + "\" on " + origin_str, committed,
        base::BindOnce(&AssAgentService::HandleToolWebMcpCall,
                       weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id,
                       tool_name, args_json, /*hitl_approved=*/true,
                       origin_str));
    return;
  }
  std::string quoted_name;
  base::JSONWriter::Write(base::Value(tool_name), &quoted_name);
  const std::string expr =
      "(async () => {"
      " const mc = (navigator && navigator.modelContext) || (document && document.modelContext);"
      " if (!mc || typeof mc.callTool !== 'function') return JSON.stringify({error:'WebMCP not supported by this page'});"
      " try {"
      "   const res = await mc.callTool(" + quoted_name + ", " + args_json + ");"
      "   return JSON.stringify({ok:true, result: res === undefined ? null : res}).slice(0, 65536);"
      " } catch (e) {"
      "   return JSON.stringify({error: String(e && e.message ? e.message : e).slice(0, 256)});"
      " }"
      "})()";
  base::DictValue params;
  params.Set("expression", expr);
  params.Set("awaitPromise", true);
  params.Set("returnByValue", true);
  SendCdpCommandAsync(
      tab_id, "Runtime.evaluate", std::move(params), kCdpDefaultTimeout,
      base::BindOnce(
          [](base::WeakPtr<AssAgentService> self, uint64_t aid,
             std::string id_js, uint32_t tid, std::string tname,
             std::string origin, bool ok, std::string raw_res) {
            if (!self) {
              return;
            }
            std::string err;
            if (!self->VerifyLivePageForAction(aid, tid, std::nullopt,
                                               std::nullopt, false, &err)) {
              self->SendFailedReply(aid, id_js, err);
              return;
            }
            if (!ok || raw_res.empty()) {
              self->SendFailedReply(aid, id_js, "WebMCP call failed");
              return;
            }
            std::string val_str;
            if (auto parsed = base::JSONReader::Read(raw_res, base::JSON_PARSE_RFC);
                parsed && parsed->is_dict()) {
              if (const base::DictValue* r = parsed->GetDict().FindDict("result")) {
                if (const std::string* v = r->FindString("value")) {
                  val_str = *v;
                }
              }
            }
            ScopedAgentBytes clean;
            if (!val_str.empty() &&
                ass_agent_strip_invisible(val_str.data(), val_str.size(),
                                          clean.out_ptr(),
                                          clean.out_len()) == 0) {
              val_str = clean.to_string();
            }
            auto inner = base::JSONReader::Read(val_str, base::JSON_PARSE_RFC);
            if (!inner || !inner->is_dict()) {
              self->SendFailedReply(aid, id_js, "WebMCP returned invalid result");
              return;
            }
            if (const std::string* call_err = inner->GetDict().FindString("error")) {
              self->AppendAuditLog(aid, "webmcp_call_tool", tid, origin, *call_err);
              self->SendFailedReply(aid, id_js, *call_err);
              return;
            }
            base::DictValue payload;
            payload.Set("id", static_cast<int>(tid));
            payload.Set("origin", origin);
            payload.Set("tool", tname);
            payload.Set("untrustedContentHint", true);
            if (const base::Value* rval = inner->GetDict().Find("result")) {
              payload.Set("result", rval->Clone());
            }
            self->AppendAuditLog(aid, "webmcp_call_tool", tid, origin, "ok:" + tname);
            self->SendOkReply(aid, id_js, payload);
          },
          weak_factory_.GetWeakPtr(), agent_id, id_json, tab_id, tool_name,
          origin_str));
}

void AssAgentService::CloseConnection(uint64_t agent_id, bool keep_tabs) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (internal_replay_jobs_.contains(agent_id)) {
    FinishInternalReplayJob(agent_id, false, "Replay cancelled");
    return;
  }
  std::string prog;
  bool was_approved = false;
  if (auto it = connections_.find(agent_id); it != connections_.end()) {
    prog = it->second->peer_program;
    was_approved = it->second->approved;
  }
  const bool preserve_session =
      keep_tabs && was_approved && !prog.empty() && client_grants_.contains(prog);

  connections_.erase(agent_id);
  const size_t removed_handoffs = std::erase_if(
      pending_handoffs_,
      [agent_id](const auto& kv) { return kv.second.agent_id == agent_id; });
  const size_t removed_actions = std::erase_if(
      pending_actions_,
      [agent_id](const auto& kv) { return kv.second.agent_id == agent_id; });
  if (preserve_session) {
    // Move snapshots to key `{0, tab_id}` so the next one-shot CLI command
    // from the same approved binary re-attaches them with `@eN` refs.
    std::vector<std::pair<uint32_t, CachedTabSnapshot>> preserved;
    for (auto sit = snapshots_.begin(); sit != snapshots_.end();) {
      if (sit->first.first == agent_id) {
        preserved.emplace_back(sit->first.second, std::move(sit->second));
        sit = snapshots_.erase(sit);
      } else {
        ++sit;
      }
    }
    for (auto& [tid, snap] : preserved) {
      snapshots_[{0, tid}] = std::move(snap);
    }
  } else {
    std::erase_if(snapshots_,
                  [agent_id](const auto& kv) { return kv.first.first == agent_id; });
  }
  for (auto& [tab_id, weak_wc] : tab_index_) {
    if (!weak_wc) {
      continue;
    }
    if (auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
        tag && tag->agent_id() == agent_id) {
      DropCdpSessionForTab(tab_id);
      if (!preserve_session) {
        recorded_actions_.erase(tab_id);
      }
      const bool keep_shared_or_space =
          keep_tabs && (tag->explicitly_shared() || tag->space_accessible());
      tag->ClearAgent(/*keep_owner_program=*/preserve_session,
                      /*keep_shared=*/keep_shared_or_space);
    }
  }
  if (removed_handoffs > 0 || removed_actions > 0) {
    for (Observer& observer : observers_) {
      observer.OnPendingApprovalChanged();
    }
  }
  NotifyTabsChanged();
}

void AssAgentService::OnClientWritable(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = connections_.find(agent_id);
  if (it == connections_.end() || !it->second->fd.is_valid()) {
    return;
  }
  SocketConnection* conn = it->second.get();
  while (!conn->write_buffer.empty()) {
    ssize_t n = write(conn->fd.get(), conn->write_buffer.data(),
                      conn->write_buffer.size());
    if (n > 0) {
      conn->write_buffer.erase(0, static_cast<size_t>(n));
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return;
    }
    CloseConnection(agent_id, /*keep_tabs=*/true);
    return;
  }
  conn->write_watcher.reset();
}

void AssAgentService::WriteLineToClient(uint64_t agent_id,
                                        const std::string& line) {
  auto it = connections_.find(agent_id);
  if (it == connections_.end() || !it->second->fd.is_valid()) {
    return;
  }
  SocketConnection* conn = it->second.get();
  std::string framed = line + "\n";
  if (conn->write_buffer.size() + framed.size() > kMaxWriteBufferBytes) {
    LOG(WARNING) << "AssAgent: client " << agent_id
                 << " write buffer exceeded 2 MiB; closing slow reader";
    CloseConnection(agent_id, /*keep_tabs=*/true);
    return;
  }
  if (conn->write_buffer.empty()) {
    base::span<const uint8_t> remaining = base::as_byte_span(framed);
    while (!remaining.empty()) {
      ssize_t n = write(conn->fd.get(), remaining.data(), remaining.size());
      if (n > 0) {
        remaining = remaining.subspan(static_cast<size_t>(n));
        continue;
      }
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        conn->write_buffer.append(
            reinterpret_cast<const char*>(remaining.data()), remaining.size());
        break;
      }
      CloseConnection(agent_id, /*keep_tabs=*/true);
      return;
    }
  } else {
    conn->write_buffer.append(framed);
  }
  if (!conn->write_buffer.empty() && !conn->write_watcher) {
    conn->write_watcher = base::FileDescriptorWatcher::WatchWritable(
        conn->fd.get(),
        base::BindRepeating(&AssAgentService::OnClientWritable,
                            weak_factory_.GetWeakPtr(), agent_id));
  }
}

void AssAgentService::NotifyTabsChanged() {
  for (Observer& observer : observers_) {
    observer.OnAgentTabsChanged();
  }
}

// -----------------------------------------------------------------------------
// Zero-token recorded recipe storage & in-process execution
// -----------------------------------------------------------------------------

namespace {

constexpr char kReplaysSubdirName[] = "ass-replays";
constexpr size_t kMaxSavedReplayBytes = 128 * 1024;
constexpr size_t kMaxSavedReplayFiles = 64;

std::string SanitizeReplayIdLocal(std::string_view raw) {
  std::string out;
  out.reserve(std::min<size_t>(raw.size(), 48));
  for (unsigned char c : raw) {
    if (out.size() >= 48) {
      break;
    }
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('-');
    }
  }
  while (!out.empty() && out.front() == '-') {
    out.erase(out.begin());
  }
  while (!out.empty() && out.back() == '-') {
    out.pop_back();
  }
  return out.empty() ? std::string("recipe") : out;
}

std::optional<base::DictValue> ParseRecipeJsonViaRust(
    std::string_view raw_json) {
  if (raw_json.empty() || raw_json.size() > kMaxSavedReplayBytes) {
    return std::nullopt;
  }
  ScopedAgentBytes out;
  int32_t rc = ass_agent_parse_recipe(raw_json.data(), raw_json.size(),
                                      out.out_ptr(), out.out_len());
  if (rc != 0 || out.empty()) {
    return std::nullopt;
  }
  auto parsed =
      base::JSONReader::Read(out.as_string_view(), base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return std::nullopt;
  }
  return std::move(*parsed).TakeDict();
}

base::ListValue ListSavedReplaysOnPool(const base::FilePath& dir) {
  base::ListValue list;
  if (dir.empty() || !base::DirectoryExists(dir) || base::IsLink(dir)) {
    return list;
  }
  std::vector<std::pair<int64_t, base::DictValue>> items;
  base::FileEnumerator fe(dir, /*recursive=*/false, base::FileEnumerator::FILES,
                          FILE_PATH_LITERAL("*.json"));
  for (base::FilePath path = fe.Next(); !path.empty(); path = fe.Next()) {
    if (items.size() >= kMaxSavedReplayFiles) {
      break;
    }
    int fd = open(path.value().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    base::ScopedFD scoped_fd(fd);
    struct stat st {};
    if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_uid != geteuid() || st.st_size <= 0 ||
        static_cast<size_t>(st.st_size) > kMaxSavedReplayBytes) {
      continue;
    }
    std::string raw = ReadWholeBoundedFile(scoped_fd.get(), kMaxSavedReplayBytes);
    std::optional<base::DictValue> validated = ParseRecipeJsonViaRust(raw);
    if (!validated) {
      continue;
    }
    std::string stem = path.BaseName().RemoveExtension().AsUTF8Unsafe();
    std::string safe_id = SanitizeReplayIdLocal(stem);
    validated->Set("id", safe_id);
    validated->Set("fileName", path.BaseName().AsUTF8Unsafe());
    validated->Set("rawJson", raw);
    const int64_t mtime_sec = static_cast<int64_t>(st.st_mtime);
    validated->Set("updatedUnix", static_cast<double>(mtime_sec));
    items.emplace_back(mtime_sec, std::move(*validated));
  }
  std::sort(items.begin(), items.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  for (auto& [_, d] : items) {
    list.Append(std::move(d));
  }
  return list;
}

base::DictValue SaveReplayOnPool(const base::FilePath& dir,
                                 std::string safe_id,
                                 std::string raw_json,
                                 base::DictValue validated) {
  base::DictValue res;
  if (dir.empty() || !EnsurePrivateDirectory(dir)) {
    res.Set("ok", false);
    res.Set("error", "Could not initialize private ass-replays directory.");
    return res;
  }
  base::FilePath target = dir.AppendASCII(safe_id + ".json");
  base::FilePath tmp = dir.AppendASCII(
      base::StringPrintf(".%s.tmp.%d", safe_id.c_str(), static_cast<int>(getpid())));
  unlink(tmp.value().c_str());
  int fd = open(tmp.value().c_str(),
                O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    res.Set("ok", false);
    res.Set("error", "Could not stage replay JSON file.");
    return res;
  }
  base::ScopedFD scoped_fd(fd);
  if (fchmod(scoped_fd.get(), 0600) != 0 ||
      !base::WriteFileDescriptor(scoped_fd.get(), raw_json)) {
    scoped_fd.reset();
    unlink(tmp.value().c_str());
    res.Set("ok", false);
    res.Set("error", "Failed writing replay recipe.");
    return res;
  }
  scoped_fd.reset();
  if (rename(tmp.value().c_str(), target.value().c_str()) != 0) {
    unlink(tmp.value().c_str());
    res.Set("ok", false);
    res.Set("error", "Failed committing replay recipe atomically.");
    return res;
  }
  validated.Set("id", safe_id);
  validated.Set("fileName", safe_id + ".json");
  validated.Set("rawJson", raw_json);
  validated.Set("updatedUnix",
                static_cast<double>(
                    base::Time::Now().InMillisecondsSinceUnixEpoch() / 1000));
  res.Set("ok", true);
  res.Set("replay", std::move(validated));
  return res;
}

bool DeleteReplayOnPool(const base::FilePath& dir, std::string safe_id) {
  if (dir.empty()) {
    return false;
  }
  int dir_fd = open(dir.value().c_str(),
                    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir_fd < 0) {
    return false;
  }
  base::ScopedFD scoped_dir(dir_fd);
  std::string fname = safe_id + ".json";
  return unlinkat(scoped_dir.get(), fname.c_str(), 0) == 0;
}

std::optional<base::DictValue> LoadSingleReplayOnPool(
    const base::FilePath& dir,
    std::string safe_id) {
  if (dir.empty()) {
    return std::nullopt;
  }
  base::FilePath path = dir.AppendASCII(safe_id + ".json");
  int fd = open(path.value().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    return std::nullopt;
  }
  base::ScopedFD scoped_fd(fd);
  struct stat st {};
  if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_uid != geteuid() || st.st_size <= 0 ||
      static_cast<size_t>(st.st_size) > kMaxSavedReplayBytes) {
    return std::nullopt;
  }
  std::string raw = ReadWholeBoundedFile(scoped_fd.get(), kMaxSavedReplayBytes);
  std::optional<base::DictValue> validated = ParseRecipeJsonViaRust(raw);
  if (!validated) {
    return std::nullopt;
  }
  validated->Set("id", safe_id);
  return validated;
}

std::optional<std::pair<int32_t, bool>> ParseReplayRefArg(
    std::string_view raw_ref) {
  if (base::StartsWith(raw_ref, "@e")) {
    int32_t alias_id = 0;
    if (base::StringToInt(raw_ref.substr(2), &alias_id) && alias_id > 0) {
      return std::make_pair(alias_id, true);
    }
    return std::nullopt;
  }
  int32_t backend_id = 0;
  if (base::StringToInt(raw_ref, &backend_id) && backend_id > 0) {
    return std::make_pair(backend_id, false);
  }
  return std::nullopt;
}

}  // namespace

base::FilePath AssAgentService::GetReplaysDir() const {
  if (!profile_ || profile_->GetPath().empty()) {
    return base::FilePath();
  }
  return profile_->GetPath().AppendASCII(kReplaysSubdirName);
}

void AssAgentService::ListAgentReplays(
    base::OnceCallback<void(base::DictValue)> callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::ListValue recorded_tabs;
  for (const auto& [tab_id, steps] : recorded_actions_) {
    if (steps.empty()) {
      continue;
    }
    content::WebContents* wc = FindWebContentsByTabId(tab_id);
    std::string title = wc ? base::UTF16ToUTF8(wc->GetTitle()) : std::string();
    std::string url = wc ? wc->GetLastCommittedURL().spec() : std::string();
    if (url.empty()) {
      for (const RecordedAction& act : steps) {
        if (!act.url.empty()) {
          url = act.url;
          break;
        }
      }
    }
    base::DictValue rec;
    rec.Set("tabId", static_cast<int>(tab_id));
    rec.Set("title", SanitizePeerText(title.empty() ? url : title, 72));
    rec.Set("url", SanitizeAuditUrl(url));
    rec.Set("stepCount", static_cast<int>(steps.size()));
    recorded_tabs.Append(std::move(rec));
  }

  base::FilePath dir = GetReplaysDir();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ListSavedReplaysOnPool, dir),
      base::BindOnce(
          [](base::ListValue recorded,
             base::OnceCallback<void(base::DictValue)> cb,
             base::ListValue replays) {
            base::DictValue out;
            out.Set("ok", true);
            out.Set("replays", std::move(replays));
            out.Set("recordedTabs", std::move(recorded));
            std::move(cb).Run(std::move(out));
          },
          std::move(recorded_tabs), std::move(callback)));
}

void AssAgentService::SaveAgentReplay(
    std::string preferred_id,
    std::string raw_json,
    base::OnceCallback<void(base::DictValue)> callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  std::optional<base::DictValue> validated = ParseRecipeJsonViaRust(raw_json);
  if (!validated) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error",
            "Recipe rejected: must be version 1 JSON with 1..64 valid web steps.");
    std::move(callback).Run(std::move(err));
    return;
  }
  const std::string* parsed_id = validated->FindString("id");
  const std::string safe_id = SanitizeReplayIdLocal(
      !preferred_id.empty() ? std::string_view(preferred_id)
                            : (parsed_id ? std::string_view(*parsed_id)
                                         : std::string_view("recipe")));

  // Re-encode pretty normalized recipe JSON preserving user metadata.
  base::DictValue canonical_doc;
  canonical_doc.Set("version", 1);
  canonical_doc.Set("id", safe_id);
  if (const std::string* t = validated->FindString("title")) {
    canonical_doc.Set("title", *t);
  }
  if (const std::string* sp = validated->FindString("space")) {
    canonical_doc.Set("space", *sp);
  }
  if (const base::ListValue* st = validated->FindList("steps")) {
    canonical_doc.Set("steps", st->Clone());
  }
  std::string pretty;
  if (!base::JSONWriter::WriteWithOptions(
          canonical_doc, base::JSONWriter::OPTIONS_PRETTY_PRINT, &pretty)) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "Could not encode normalized recipe JSON.");
    std::move(callback).Run(std::move(err));
    return;
  }
  pretty.push_back('\n');

  base::FilePath dir = GetReplaysDir();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&SaveReplayOnPool, dir, safe_id, std::move(pretty),
                     std::move(*validated)),
      std::move(callback));
}

void AssAgentService::SaveRecordedTabAsReplay(
    uint32_t tab_id,
    std::string title,
    base::OnceCallback<void(base::DictValue)> callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::ListValue steps;
  if (auto it = recorded_actions_.find(tab_id); it != recorded_actions_.end()) {
    for (const RecordedAction& a : it->second) {
      base::DictValue s;
      s.Set("action", a.action);
      if (!a.url.empty()) s.Set("url", a.url);
      if (!a.space.empty()) s.Set("space", a.space);
      if (!a.role.empty()) s.Set("role", a.role);
      if (!a.name.empty()) s.Set("name", a.name);
      if (!a.text.empty()) s.Set("text", a.text);
      if (!a.key.empty()) s.Set("key", a.key);
      if (!a.direction.empty()) s.Set("direction", a.direction);
      if (a.amount > 0) s.Set("amount", a.amount);
      if (a.seconds > 0.0) s.Set("seconds", a.seconds);
      if (a.submit) s.Set("submit", true);
      steps.Append(std::move(s));
    }
  }
  if (steps.empty()) {
    content::WebContents* wc = FindWebContentsByTabId(tab_id);
    if (wc && IsAllowedWebUrl(wc->GetLastCommittedURL())) {
      base::DictValue open_s;
      open_s.Set("action", "open");
      open_s.Set("url", wc->GetLastCommittedURL().spec());
      steps.Append(std::move(open_s));
      base::DictValue snap_s;
      snap_s.Set("action", "snap");
      steps.Append(std::move(snap_s));
    }
  }
  const std::string safe_id =
      SanitizeReplayIdLocal(!title.empty() ? title : base::StringPrintf("tab-%u", tab_id));
  base::DictValue doc;
  doc.Set("version", 1);
  doc.Set("id", safe_id);
  if (!title.empty()) {
    doc.Set("title", SanitizePeerText(title, 72));
  }
  doc.Set("space", "agent");
  doc.Set("steps", std::move(steps));
  std::string raw_json;
  base::JSONWriter::Write(doc, &raw_json);
  SaveAgentReplay(safe_id, std::move(raw_json), std::move(callback));
}

void AssAgentService::DeleteAgentReplay(
    std::string replay_id,
    base::OnceCallback<void(bool)> callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::FilePath dir = GetReplaysDir();
  std::string safe_id = SanitizeReplayIdLocal(replay_id);
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&DeleteReplayOnPool, dir, std::move(safe_id)),
      std::move(callback));
}

void AssAgentService::StartAgentReplay(
    std::string replay_id,
    base::OnceCallback<void(base::DictValue)> callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!internal_replay_jobs_.empty()) {
    base::DictValue busy;
    busy.Set("ok", false);
    busy.Set("error", "Another replay is currently running.");
    std::move(callback).Run(std::move(busy));
    return;
  }
  std::string safe_id = SanitizeReplayIdLocal(replay_id);
  base::FilePath dir = GetReplaysDir();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&LoadSingleReplayOnPool, dir, safe_id),
      base::BindOnce(&AssAgentService::BeginParsedAgentReplay,
                     weak_factory_.GetWeakPtr(), safe_id, std::move(callback)));
}

void AssAgentService::BeginParsedAgentReplay(
    std::string replay_id,
    base::OnceCallback<void(base::DictValue)> callback,
    std::optional<base::DictValue> parsed_recipe) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!parsed_recipe) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "Replay recipe could not be loaded or validated.");
    std::move(callback).Run(std::move(err));
    return;
  }
  const base::ListValue* steps_list = parsed_recipe->FindList("steps");
  if (!steps_list || steps_list->empty()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("error", "Replay recipe contains no executable steps.");
    std::move(callback).Run(std::move(err));
    return;
  }

  const uint64_t aid = next_agent_id_++;
  auto conn = std::make_unique<SocketConnection>();
  conn->agent_id = aid;
  conn->is_internal_replay = true;
  conn->approved = true;
  conn->initialized = true;
  conn->peer_pid = static_cast<int32_t>(getpid());
  const std::string* title_ptr = parsed_recipe->FindString("title");
  const std::string title =
      title_ptr && !title_ptr->empty() ? *title_ptr : replay_id;
  conn->client_name = "Zero-Token Replay · " + SanitizePeerText(title, 48);
  conn->capabilities.spaces = false;
  conn->capabilities.knowledge = false;
  conn->capabilities.handoff = false;
  conn->capabilities.cdp = false;
  conn->connected_at = base::Time::Now();
  connections_.emplace(aid, std::move(conn));

  auto job = std::make_unique<InternalReplayJob>();
  job->agent_id = aid;
  job->replay_id = replay_id;
  job->title = title;
  job->steps = steps_list->Clone();
  job->tokens_saved =
      parsed_recipe->FindInt("estimated_tokens_saved").value_or(0);
  job->started_at = base::TimeTicks::Now();
  job->callback = std::move(callback);
  internal_replay_jobs_.emplace(aid, std::move(job));

  AdvanceInternalReplayJob(aid);
}

void AssAgentService::DispatchReplayToolCall(uint64_t agent_id,
                                             const std::string& tool,
                                             base::DictValue args) {
  BeginAgentToolCall(agent_id, tool);
  DispatchToolCall(agent_id, "\"replay\"", tool, args);
}

void AssAgentService::AdvanceInternalReplayJob(uint64_t agent_id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = internal_replay_jobs_.find(agent_id);
  if (it == internal_replay_jobs_.end()) {
    return;
  }
  InternalReplayJob* job = it->second.get();
  if (job->next_step >= job->steps.size()) {
    FinishInternalReplayJob(agent_id, true, "Replay completed with zero tokens.");
    return;
  }

  const base::DictValue* step = job->steps[job->next_step].GetIfDict();
  const std::string* action_ptr = step ? step->FindString("action") : nullptr;
  if (!step || !action_ptr) {
    FinishInternalReplayJob(agent_id, false, "Malformed replay step.");
    return;
  }
  const std::string& action = *action_ptr;

  base::DictValue progress;
  progress.Set("replayId", job->replay_id);
  progress.Set("status", "running");
  progress.Set("stepIndex", static_cast<int>(job->next_step));
  progress.Set("stepCount", static_cast<int>(job->steps.size()));
  progress.Set("action", action);
  for (Observer& observer : observers_) {
    observer.OnAgentReplayProgress(progress);
  }

  if (action == "open") {
    const std::string* url = step->FindString("url");
    if (!url) {
      FinishInternalReplayJob(agent_id, false, "Open step missing URL.");
      return;
    }
    base::DictValue args;
    args.Set("address", *url);
    args.Set("space", "agent");
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_open", std::move(args));
    return;
  }

  if (job->active_tab_id == 0) {
    FinishInternalReplayJob(agent_id, false,
                            "Replay requires an open or navigated tab first.");
    return;
  }

  if (action == "navigate") {
    const std::string* url = step->FindString("url");
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("address", url ? *url : "");
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_navigate", std::move(args));
    return;
  }

  if (action == "wait") {
    double secs = step->FindDouble("seconds").value_or(1.0);
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("seconds", secs);
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_wait", std::move(args));
    return;
  }

  if (action == "snap") {
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("interactive", true);
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_snapshot", std::move(args));
    return;
  }

  if (action == "read") {
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("format", "markdown");
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_read", std::move(args));
    return;
  }

  if (action == "key") {
    const std::string* key = step->FindString("key");
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("key", key ? *key : "Enter");
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_key", std::move(args));
    return;
  }

  if (action == "scroll") {
    const std::string* dir = step->FindString("direction");
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("direction", dir ? *dir : "down");
    args.Set("amount", step->FindInt("amount").value_or(600));
    job->awaiting_phase = "step";
    DispatchReplayToolCall(agent_id, "tab_scroll", std::move(args));
    return;
  }

  if (action == "click" || action == "type") {
    std::string resolved_ref;
    if (const std::string* raw_ref = step->FindString("ref")) {
      resolved_ref = *raw_ref;
    } else if (const std::string* role = step->FindString("role");
               role && step->FindString("name") && !job->last_snapshot.empty()) {
      const std::string* name = step->FindString("name");
      ScopedAgentBytes ref_bytes;
      if (ass_agent_resolve_semantic_ref(
              job->last_snapshot.data(), job->last_snapshot.size(),
              role->data(), role->size(), name->data(), name->size(),
              ref_bytes.out_ptr(), ref_bytes.out_len()) == 0 &&
          !ref_bytes.empty()) {
        resolved_ref = ref_bytes.to_string();
      }
    }
    if (resolved_ref.empty()) {
      base::DictValue args;
      args.Set("id", static_cast<int>(job->active_tab_id));
      args.Set("interactive", true);
      job->awaiting_phase = "auto_snap_then_act";
      DispatchReplayToolCall(agent_id, "tab_snapshot", std::move(args));
      return;
    }
    std::optional<std::pair<int32_t, bool>> ref_arg =
        ParseReplayRefArg(resolved_ref);
    if (!ref_arg) {
      FinishInternalReplayJob(agent_id, false,
                              "Replay target reference was invalid.");
      return;
    }
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("ref", ref_arg->first);
    args.Set("ref_is_alias", ref_arg->second);
    if (action == "type") {
      const std::string* text = step->FindString("text");
      args.Set("text", text ? *text : "");
      args.Set("submit", step->FindBool("submit").value_or(false));
      job->awaiting_phase = "step";
      DispatchReplayToolCall(agent_id, "tab_type", std::move(args));
    } else {
      job->awaiting_phase = "step";
      DispatchReplayToolCall(agent_id, "tab_click", std::move(args));
    }
    return;
  }

  FinishInternalReplayJob(agent_id, false, "Unsupported replay step: " + action);
}

bool AssAgentService::HandleInternalReplayReply(
    uint64_t agent_id,
    bool ok,
    const base::DictValue* payload,
    const std::string& error_message) {
  auto it = internal_replay_jobs_.find(agent_id);
  if (it == internal_replay_jobs_.end()) {
    return false;
  }
  InternalReplayJob* job = it->second.get();
  if (!ok) {
    FinishInternalReplayJob(
        agent_id, false,
        error_message.empty() ? "Replay step failed." : error_message);
    return true;
  }

  if (payload) {
    if (const std::string* snap = payload->FindString("snapshot")) {
      job->last_snapshot = *snap;
    }
    if (const std::string* addr = payload->FindString("address")) {
      job->last_url = *addr;
    }
  }

  if (job->awaiting_phase == "auto_snap_then_act") {
    const base::DictValue* step = job->steps[job->next_step].GetIfDict();
    const std::string* role = step ? step->FindString("role") : nullptr;
    const std::string* name = step ? step->FindString("name") : nullptr;
    const std::string* action_ptr = step ? step->FindString("action") : nullptr;
    std::string resolved;
    if (role && name && !job->last_snapshot.empty()) {
      ScopedAgentBytes ref_bytes;
      if (ass_agent_resolve_semantic_ref(
              job->last_snapshot.data(), job->last_snapshot.size(),
              role->data(), role->size(), name->data(), name->size(),
              ref_bytes.out_ptr(), ref_bytes.out_len()) == 0 &&
          !ref_bytes.empty()) {
        resolved = ref_bytes.to_string();
      }
    }
    if (resolved.empty() || !action_ptr) {
      FinishInternalReplayJob(
          agent_id, false,
          "Could not resolve target element in live page snapshot.");
      return true;
    }
    std::optional<std::pair<int32_t, bool>> ref_arg =
        ParseReplayRefArg(resolved);
    if (!ref_arg) {
      FinishInternalReplayJob(agent_id, false, "Invalid resolved target ref.");
      return true;
    }
    base::DictValue args;
    args.Set("id", static_cast<int>(job->active_tab_id));
    args.Set("ref", ref_arg->first);
    args.Set("ref_is_alias", ref_arg->second);
    job->awaiting_phase = "step";
    if (*action_ptr == "type") {
      const std::string* text = step->FindString("text");
      args.Set("text", text ? *text : "");
      args.Set("submit", step->FindBool("submit").value_or(false));
      DispatchReplayToolCall(agent_id, "tab_type", std::move(args));
    } else {
      DispatchReplayToolCall(agent_id, "tab_click", std::move(args));
    }
    return true;
  }

  if (job->awaiting_phase == "open_wait") {
    job->awaiting_phase.clear();
    job->next_step++;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&AssAgentService::AdvanceInternalReplayJob,
                                  weak_factory_.GetWeakPtr(), agent_id));
    return true;
  }

  const base::DictValue* cur_step =
      (job->next_step < job->steps.size())
          ? job->steps[job->next_step].GetIfDict()
          : nullptr;
  const std::string* cur_act =
      cur_step ? cur_step->FindString("action") : nullptr;
  if (cur_act && *cur_act == "open" && payload) {
    if (std::optional<int> opened_id = payload->FindInt("id")) {
      job->active_tab_id = static_cast<uint32_t>(*opened_id);
    }
    if (const std::string* url = cur_step->FindString("url")) {
      job->last_url = *url;
    }
  } else if (cur_act && *cur_act == "navigate" && cur_step) {
    if (const std::string* url = cur_step->FindString("url")) {
      job->last_url = *url;
    }
    job->last_snapshot.clear();
  }

  const bool needs_auto_wait =
      cur_act && (*cur_act == "open" || *cur_act == "navigate") &&
      (job->next_step + 1 < job->steps.size()) &&
      job->steps[job->next_step + 1].is_dict() &&
      job->steps[job->next_step + 1].GetDict().FindString("action") &&
      *job->steps[job->next_step + 1].GetDict().FindString("action") != "wait";

  if (needs_auto_wait && job->active_tab_id > 0) {
    job->awaiting_phase = "open_wait";
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<AssAgentService> self, uint64_t aid,
               uint32_t tid) {
              if (!self || !self->internal_replay_jobs_.contains(aid)) {
                return;
              }
              base::DictValue wargs;
              wargs.Set("id", static_cast<int>(tid));
              wargs.Set("seconds", 8.0);
              self->DispatchReplayToolCall(aid, "tab_wait", std::move(wargs));
            },
            weak_factory_.GetWeakPtr(), agent_id, job->active_tab_id),
        base::Milliseconds(40));
    return true;
  }

  job->next_step++;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&AssAgentService::AdvanceInternalReplayJob,
                                weak_factory_.GetWeakPtr(), agent_id));
  return true;
}

void AssAgentService::FinishInternalReplayJob(uint64_t agent_id,
                                              bool ok,
                                              const std::string& message) {
  auto node = internal_replay_jobs_.extract(agent_id);
  if (node.empty()) {
    return;
  }
  std::unique_ptr<InternalReplayJob> job = std::move(node.mapped());
  const int64_t elapsed_ms = std::max<int64_t>(
      0, (base::TimeTicks::Now() - job->started_at).InMilliseconds());
  const int steps_executed = static_cast<int>(
      std::min(job->next_step, job->steps.size()));

  if (auto cit = connections_.find(agent_id); cit != connections_.end()) {
    cit->second->call_started_at = job->started_at;
  }
  AppendAuditLog(
      agent_id, "replay_run",
      job->active_tab_id > 0 ? std::optional<uint32_t>(job->active_tab_id)
                             : std::nullopt,
      job->last_url, ok ? "ok" : "failed", {},
      ok ? job->tokens_saved : 0, job->title);

  // Release internal socket connection cleanly while keeping any opened tab
  // inspectable in Agent Space.
  connections_.erase(agent_id);
  std::erase_if(pending_handoffs_,
                [agent_id](const auto& kv) { return kv.second.agent_id == agent_id; });
  std::erase_if(pending_actions_,
                [agent_id](const auto& kv) { return kv.second.agent_id == agent_id; });
  std::erase_if(snapshots_,
                [agent_id](const auto& kv) { return kv.first.first == agent_id; });
  for (auto& [tab_id, weak_wc] : tab_index_) {
    if (!weak_wc) {
      continue;
    }
    if (auto* tag = AgentTabTag::FromWebContents(weak_wc.get());
        tag && tag->agent_id() == agent_id) {
      tag->ClearAgent(/*keep_owner_program=*/false);
    }
  }

  base::DictValue progress;
  progress.Set("replayId", job->replay_id);
  progress.Set("status", ok ? "completed" : "failed");
  progress.Set("stepIndex", steps_executed);
  progress.Set("stepCount", static_cast<int>(job->steps.size()));
  progress.Set("elapsedMs", static_cast<int>(elapsed_ms));
  progress.Set("tokensSaved", static_cast<int>(ok ? job->tokens_saved : 0));
  progress.Set("finalUrl", SanitizeAuditUrl(job->last_url));
  progress.Set("message", message);
  for (Observer& observer : observers_) {
    observer.OnAgentReplayProgress(progress);
  }

  base::DictValue result = progress.Clone();
  result.Set("ok", ok);
  if (!ok) {
    result.Set("error", message);
  }
  if (job->callback) {
    std::move(job->callback).Run(std::move(result));
  }
}

// -----------------------------------------------------------------------------
// AssAgentServiceFactory
// -----------------------------------------------------------------------------

// static
AssAgentService* AssAgentServiceFactory::GetForProfile(Profile* profile) {
  return static_cast<AssAgentService*>(
      GetInstance()->GetServiceForBrowserContext(profile, true));
}

// static
AssAgentServiceFactory* AssAgentServiceFactory::GetInstance() {
  static base::NoDestructor<AssAgentServiceFactory> instance;
  return instance.get();
}

AssAgentServiceFactory::AssAgentServiceFactory()
    : ProfileKeyedServiceFactory(
          "AssAgentService",
          ProfileSelections::Builder()
              .WithRegular(ProfileSelection::kOriginalOnly)
              .WithGuest(ProfileSelection::kNone)
              .Build()) {}

AssAgentServiceFactory::~AssAgentServiceFactory() = default;

std::unique_ptr<KeyedService>
AssAgentServiceFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* context) const {
  return std::make_unique<AssAgentService>(
      Profile::FromBrowserContext(context));
}

bool AssAgentServiceFactory::ServiceIsCreatedWithBrowserContext() const {
  return true;
}

void AssAgentServiceFactory::RegisterProfilePrefs(
    user_prefs::PrefRegistrySyncable* registry) {
  registry->RegisterBooleanPref(kPrefAgentEnabled, false);
}

}  // namespace ass_agent
