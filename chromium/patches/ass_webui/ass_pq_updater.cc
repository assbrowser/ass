// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_pq_updater.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/xattr.h>
#endif

#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/lifetime/application_lifetime.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/chrome_paths.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/storage_partition.h"
#include "net/base/features.h"
#include "net/base/load_flags.h"
#include "net/net_buildflags.h"
#include "net/ssl/ssl_cipher_suite_names.h"
#include "net/ssl/ssl_connection_status_flags.h"
#include "net/ssl/ssl_info.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/boringssl/src/include/openssl/sha.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include "base/apple/bundle_locations.h"
#endif

#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
#include "net/cert/internal/trust_store_chrome.h"
#endif

namespace ass_webui {

namespace {

constexpr int64_t kMaxAppReleaseBytes = 700LL * 1024 * 1024;
constexpr size_t kMaxPendingStateBytes = 64 * 1024;
constexpr char kPendingUpdateFileName[] = "pending_update.json";
constexpr char kPendingUpdateTempPrefix[] = ".pending_update.json.tmp.";

constexpr net::NetworkTrafficAnnotationTag kAssUpdaterTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("ass_dual_pq_updater", R"(
      semantics {
        sender: "Ass Dual PQ Updater"
        description:
          "Fetches the dual post-quantum signed (ML-DSA-87 + "
          "SLH-DSA-SHAKE-256f) update manifest and staged bundle from "
          "updates.assbrowser.com only when explicitly triggered by the user."
        trigger: "Explicit user click on Check for updates in ass://settings."
        data: "None (static GET request with no cookies or user identifiers)."
        destination: OTHER
      }
      policy {
        cookies_allowed: NO
        setting: "Manual-only by default; zero startup network requests."
      })");

bool IsTestWindowMode() {
  const char* val = std::getenv("ASS_TEST_WINDOW");
  return val && std::string_view(val) == "invisible";
}

base::FilePath ResolveUpdaterDataDir(const Profile* profile) {
  base::FilePath user_data_dir;
  if (base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir) &&
      !user_data_dir.empty()) {
    return user_data_dir.AppendASCII("Updates");
  }
  if (profile && !profile->GetPath().empty()) {
    return profile->GetPath().DirName().AppendASCII("Updates");
  }
  return base::FilePath();
}

base::FilePath ResolveRunningTargetBundle() {
  if (IsTestWindowMode()) {
    const char* override_app = std::getenv("ASS_UPDATER_TARGET_APP");
    if (override_app && *override_app != '\0') {
      return base::FilePath(override_app);
    }
  }
#if BUILDFLAG(IS_MAC)
  base::FilePath outer = base::apple::OuterBundlePath();
  if (!outer.empty()) {
    return outer;
  }
#endif
  base::FilePath exe_path;
  if (base::PathService::Get(base::FILE_EXE, &exe_path) && !exe_path.empty()) {
    // <App>.app/Contents/MacOS/ass -> <App>.app
    return exe_path.DirName().DirName().DirName();
  }
  return base::FilePath();
}

base::FilePath ResolveBundledHelperBinary(const base::FilePath& target_app) {
  if (!target_app.empty()) {
    base::FilePath helper =
        target_app.AppendASCII("Contents").AppendASCII("Helpers").AppendASCII("ass");
    if (base::PathExists(helper)) {
      return helper;
    }
  }
#if BUILDFLAG(IS_MAC)
  base::FilePath outer = base::apple::OuterBundlePath();
  if (!outer.empty()) {
    base::FilePath helper =
        outer.AppendASCII("Contents").AppendASCII("Helpers").AppendASCII("ass");
    if (base::PathExists(helper)) {
      return helper;
    }
  }
#endif
  return base::FilePath();
}

GURL ResolveFeedUrl(const Profile* profile) {
  if (profile) {
    const Profile* orig = profile->GetOriginalProfile();
    const PrefService* prefs = orig ? orig->GetPrefs() : profile->GetPrefs();
    if (prefs && prefs->FindPreference(kPrefUpdaterFeedUrl)) {
      const std::string custom = prefs->GetString(kPrefUpdaterFeedUrl);
      if (!custom.empty()) {
        GURL candidate(custom);
        if (IsAllowedFeedUrl(candidate, IsTestWindowMode())) {
          return candidate;
        }
      }
    }
  }
  if (IsTestWindowMode()) {
    const char* env_url = std::getenv("ASS_UPDATE_FEED_URL");
    if (env_url && *env_url != '\0') {
      GURL candidate(env_url);
      if (IsAllowedFeedUrl(candidate, /*allow_loopback_http=*/true)) {
        return candidate;
      }
    }
  }
  return GURL(kDefaultUpdateFeedUrl);
}

std::string DescribeUpdaterSsl(const network::mojom::URLResponseHead* head,
                               const GURL& url) {
  if (!url.SchemeIsCryptographic()) {
    return "HTTP (loopback test)";
  }
  if (!head || !head->ssl_info.has_value() || !head->ssl_info->is_valid()) {
    return "TLS";
  }
  const net::SSLInfo& ssl = *head->ssl_info;
  std::string proto = "TLS";
  switch (net::SSLConnectionStatusToVersion(ssl.connection_status)) {
    case net::SSL_CONNECTION_VERSION_QUIC:
      proto = "QUIC (TLS 1.3)";
      break;
    case net::SSL_CONNECTION_VERSION_TLS1_3:
      proto = "TLS 1.3";
      break;
    case net::SSL_CONNECTION_VERSION_TLS1_2:
      proto = "TLS 1.2";
      break;
    default:
      break;
  }
  std::string group;
  if (ssl.key_exchange_group != 0) {
    const char* name = SSL_get_group_name(ssl.key_exchange_group);
    if (name && *name != '\0') {
      group = name;
    }
  }
  const char* cipher = nullptr;
  const char* key_exchange = nullptr;
  const char* mac = nullptr;
  bool is_aead = false;
  bool is_tls13 = false;
  net::SSLCipherSuiteToStrings(
      &key_exchange, &cipher, &mac, &is_aead, &is_tls13,
      net::SSLConnectionStatusToCipherSuite(ssl.connection_status));

  std::string out = proto;
  if (!group.empty()) {
    out += " · " + group;
  }
  if (cipher && *cipher != '\0') {
    out += std::string(" · ") + cipher;
  }
  return out;
}

std::optional<DualPqTrustRoot> LoadActiveTrustRoot(std::string* err_out) {
  if (IsTestWindowMode()) {
    const char* root_path = std::getenv("ASS_UPDATE_TRUST_ROOT_JSON");
    if (root_path && *root_path != '\0') {
      std::string raw;
      if (!base::ReadFileToStringWithMaxSize(base::FilePath(root_path), &raw,
                                             64 * 1024)) {
        if (err_out) {
          *err_out = "Could not read test trust root JSON.";
        }
        return std::nullopt;
      }
      return ParseTrustRootJson(raw, err_out);
    }
  }

  DualPqTrustRoot unprovisioned;
  unprovisioned.key_id = kDefaultRootKeyId;
  unprovisioned.provisioned = false;
  return unprovisioned;
}

std::string SanitizeVersionSegment(std::string_view ver) {
  std::string out;
  out.reserve(ver.size());
  for (char c : ver) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
        (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '_') {
      out.push_back(c);
    }
  }
  if (out.empty() || out == "." || out == "..") {
    return "staged";
  }
  return out;
}

bool EnsurePrivateDir(const base::FilePath& dir) {
  if (dir.empty()) {
    return false;
  }
  if (!base::CreateDirectory(dir)) {
    return false;
  }
  if (base::IsLink(dir)) {
    return false;
  }
  chmod(dir.value().c_str(), 0700);
  return true;
}

bool WritePendingStateAtomically(const base::FilePath& updates_dir,
                                 const base::DictValue& state_dict) {
  if (!EnsurePrivateDir(updates_dir)) {
    return false;
  }
  std::string json;
  if (!base::JSONWriter::WriteWithOptions(
          state_dict, base::JSONWriter::OPTIONS_PRETTY_PRINT, &json)) {
    return false;
  }
  int dir_fd = HANDLE_EINTR(
      open(updates_dir.value().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (dir_fd < 0) {
    return false;
  }
  const std::string tmp_name =
      std::string(kPendingUpdateTempPrefix) +
      base::NumberToString(static_cast<int>(getpid()));
  HANDLE_EINTR(unlinkat(dir_fd, tmp_name.c_str(), 0));
  int fd = HANDLE_EINTR(openat(
      dir_fd, tmp_name.c_str(),
      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  if (fd < 0) {
    IGNORE_EINTR(close(dir_fd));
    return false;
  }
  base::ScopedFD scoped_fd(fd);
  if (!base::WriteFileDescriptor(scoped_fd.get(), json)) {
    scoped_fd.reset();
    HANDLE_EINTR(unlinkat(dir_fd, tmp_name.c_str(), 0));
    IGNORE_EINTR(close(dir_fd));
    return false;
  }
  HANDLE_EINTR(fsync(scoped_fd.get()));
  scoped_fd.reset();
  if (renameat(dir_fd, tmp_name.c_str(), dir_fd, kPendingUpdateFileName) != 0) {
    HANDLE_EINTR(unlinkat(dir_fd, tmp_name.c_str(), 0));
    IGNORE_EINTR(close(dir_fd));
    return false;
  }
  IGNORE_EINTR(close(dir_fd));
  return true;
}

std::optional<base::DictValue> ReadPendingState(
    const base::FilePath& updates_dir) {
  if (updates_dir.empty()) {
    return std::nullopt;
  }
  base::FilePath path = updates_dir.AppendASCII(kPendingUpdateFileName);
  int fd = HANDLE_EINTR(
      open(path.value().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  if (fd < 0) {
    return std::nullopt;
  }
  base::ScopedFD scoped_fd(fd);
  struct stat st {};
  if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_size <= 0 ||
      static_cast<size_t>(st.st_size) > kMaxPendingStateBytes) {
    return std::nullopt;
  }
  std::string buf(static_cast<size_t>(st.st_size), '\0');
  auto rem_span = base::as_writable_byte_span(buf);
  size_t total_read = 0;
  while (!rem_span.empty()) {
    ssize_t n =
        HANDLE_EINTR(read(scoped_fd.get(), rem_span.data(), rem_span.size()));
    if (n <= 0) {
      break;
    }
    const size_t got = static_cast<size_t>(n);
    total_read += got;
    rem_span = rem_span.subspan(got);
  }
  buf.resize(total_read);
  auto parsed = base::JSONReader::Read(buf, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return std::nullopt;
  }
  return std::move(*parsed).TakeDict();
}

bool ComputeFileSha256LowerHex(const base::FilePath& path,
                               int64_t expected_size,
                               std::string* sha_out,
                               std::string* err_out) {
  int fd = HANDLE_EINTR(
      open(path.value().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  if (fd < 0) {
    if (err_out) {
      *err_out = "Staged update archive could not be opened.";
    }
    return false;
  }
  base::ScopedFD scoped_fd(fd);
  struct stat st {};
  if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
    if (err_out) {
      *err_out = "Staged update archive is not a regular file.";
    }
    return false;
  }
  if (expected_size > 0 && static_cast<int64_t>(st.st_size) != expected_size) {
    if (err_out) {
      *err_out = "Downloaded bundle byte size does not match signed manifest.";
    }
    return false;
  }
  SHA256_CTX ctx;
  SHA256_Init(&ctx);
  std::array<uint8_t, 64 * 1024> buf{};
  while (true) {
    ssize_t n = HANDLE_EINTR(read(scoped_fd.get(), buf.data(), buf.size()));
    if (n < 0) {
      if (err_out) {
        *err_out = "Failed reading downloaded update archive.";
      }
      return false;
    }
    if (n == 0) {
      break;
    }
    SHA256_Update(&ctx, buf.data(), static_cast<size_t>(n));
  }
  std::array<uint8_t, SHA256_DIGEST_LENGTH> digest{};
  SHA256_Final(digest.data(), &ctx);
  *sha_out = base::ToLowerASCII(base::HexEncode(digest));
  return true;
}

std::string ExtractTeamIdentifier(const base::FilePath& bundle_path) {
  if (bundle_path.empty() || !base::DirectoryExists(bundle_path)) {
    return std::string();
  }
  base::CommandLine cl(base::FilePath("/usr/bin/codesign"));
  cl.AppendArg("-dv");
  cl.AppendArg("--verbose=2");
  cl.AppendArgPath(bundle_path);
  std::string out;
  base::GetAppOutputAndError(cl, &out);
  for (std::string_view line : base::SplitStringPiece(
           out, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("TeamIdentifier=")) {
      std::string team(line.substr(strlen("TeamIdentifier=")));
      if (team == "not set") {
        return std::string();
      }
      return team;
    }
  }
  return std::string();
}

bool VerifyBundleCodeSignature(const base::FilePath& bundle_path,
                               std::string_view required_team_id,
                               std::string* team_out,
                               std::string* err_out) {
  base::CommandLine cl(base::FilePath("/usr/bin/codesign"));
  cl.AppendArg("--verify");
  cl.AppendArg("--deep");
  cl.AppendArg("--strict");
  cl.AppendArgPath(bundle_path);
  std::string out;
  int exit_code = -1;
  if (!base::GetAppOutputWithExitCode(cl, &out, &exit_code) ||
      exit_code != 0) {
    if (err_out) {
      *err_out = "Staged app failed strict macOS code signature verification.";
    }
    return false;
  }
  std::string actual_team = ExtractTeamIdentifier(bundle_path);
  if (!required_team_id.empty() && actual_team != required_team_id) {
    if (err_out) {
      *err_out = base::StringPrintf(
          "Staged app TeamIdentifier '%s' does not match running app '%s'.",
          actual_team.empty() ? "none" : actual_team.c_str(),
          std::string(required_team_id).c_str());
    }
    return false;
  }
  if (team_out) {
    *team_out = actual_team;
  }
  return true;
}

bool VerifyBundlePlistMetadata(const base::FilePath& bundle_path,
                               std::string* err_out) {
  base::FilePath plist =
      bundle_path.AppendASCII("Contents").AppendASCII("Info.plist");
  if (!base::PathExists(plist) || base::IsLink(plist)) {
    if (err_out) {
      *err_out = "Staged app is missing Contents/Info.plist.";
    }
    return false;
  }
  std::string bundle_id;
  {
    base::CommandLine cl(base::FilePath("/usr/bin/plutil"));
    cl.AppendArg("-extract");
    cl.AppendArg("CFBundleIdentifier");
    cl.AppendArg("raw");
    cl.AppendArgPath(plist);
    if (!base::GetAppOutput(cl, &bundle_id)) {
      if (err_out) {
        *err_out = "Could not read CFBundleIdentifier from staged Info.plist.";
      }
      return false;
    }
    base::TrimWhitespaceASCII(bundle_id, base::TRIM_ALL, &bundle_id);
  }
  if (bundle_id != "dev.ass.browser") {
    if (err_out) {
      *err_out = "Staged app CFBundleIdentifier mismatch: " + bundle_id;
    }
    return false;
  }
  std::string qtn;
  {
    base::CommandLine cl(base::FilePath("/usr/bin/plutil"));
    cl.AppendArg("-extract");
    cl.AppendArg("LSFileQuarantineEnabled");
    cl.AppendArg("raw");
    cl.AppendArgPath(plist);
    if (!base::GetAppOutput(cl, &qtn)) {
      qtn.clear();
    }
    base::TrimWhitespaceASCII(qtn, base::TRIM_ALL, &qtn);
  }
  if (qtn != "true") {
    if (err_out) {
      *err_out = "Staged app does not preserve LSFileQuarantineEnabled.";
    }
    return false;
  }
  return true;
}

struct StageBundleResult {
  bool ok = false;
  std::string code;
  std::string message;
  std::string version;
  std::string sha256;
  std::string team_id;
  base::FilePath staged_app_path;
};

StageBundleResult VerifyAndUnpackStagedZip(const base::FilePath& zip_path,
                                           const base::FilePath& ver_dir,
                                           const base::FilePath& updates_dir,
                                           const base::FilePath& target_app,
                                           const VerifiedArtifact& art,
                                           int epoch) {
  StageBundleResult res;
  res.version = art.version;

  std::string actual_sha;
  std::string err;
  if (!ComputeFileSha256LowerHex(zip_path, art.size_bytes, &actual_sha, &err)) {
    res.code = "artifact_sha256_mismatch";
    res.message = err;
    base::DeleteFile(zip_path);
    return res;
  }
  if (actual_sha != art.sha256) {
    res.code = "artifact_sha256_mismatch";
    res.message = "Downloaded bundle SHA-256 does not match signed manifest.";
    base::DeleteFile(zip_path);
    return res;
  }
  res.sha256 = actual_sha;

  base::FilePath unpacked = ver_dir.AppendASCII("unpacked");
  base::DeletePathRecursively(unpacked);
  if (!EnsurePrivateDir(unpacked)) {
    res.code = "stage_dir_error";
    res.message = "Could not create staged unpack directory.";
    return res;
  }

  base::CommandLine ditto_cl(base::FilePath("/usr/bin/ditto"));
  ditto_cl.AppendArg("-xk");
  ditto_cl.AppendArg("--noqtn");
  ditto_cl.AppendArgPath(zip_path);
  ditto_cl.AppendArgPath(unpacked);
  std::string ditto_out;
  int ditto_rc = -1;
  if (!base::GetAppOutputWithExitCode(ditto_cl, &ditto_out, &ditto_rc) ||
      ditto_rc != 0) {
    base::DeletePathRecursively(unpacked);
    res.code = "unpack_failed";
    res.message = "Could not unpack verified update archive.";
    return res;
  }

  base::FilePath staged_app = unpacked.AppendASCII("ass.app");
  if (!base::DirectoryExists(staged_app)) {
    base::FilePath alt = unpacked.AppendASCII("Ass.app");
    if (base::DirectoryExists(alt)) {
      staged_app = alt;
    }
  }
  base::FilePath exe_in_staged =
      staged_app.AppendASCII("Contents").AppendASCII("MacOS").AppendASCII("ass");
  if (base::IsLink(staged_app) || !base::DirectoryExists(staged_app) ||
      !base::PathExists(exe_in_staged) || base::IsLink(exe_in_staged)) {
    base::DeletePathRecursively(unpacked);
    res.code = "invalid_staged_bundle";
    res.message = "Staged archive does not contain a valid ass.app bundle.";
    return res;
  }

  if (!VerifyBundlePlistMetadata(staged_app, &err)) {
    base::DeletePathRecursively(unpacked);
    res.code = "invalid_bundle_metadata";
    res.message = err;
    return res;
  }

  std::string running_team = ExtractTeamIdentifier(target_app);
  if (!VerifyBundleCodeSignature(staged_app, running_team, &res.team_id,
                                 &err)) {
    base::DeletePathRecursively(unpacked);
    res.code = "codesign_verify_failed";
    res.message = err;
    return res;
  }

#if BUILDFLAG(IS_MAC)
  // After Dual-PQ manifest, SHA-256, Info.plist, and strict codesign +
  // TeamIdentifier verification all pass, clear browser-process-inherited
  // LSFileQuarantineEnabled attributes on the verified staged bundle so
  // offline/relaunch execution never triggers a spurious Gatekeeper block.
  {
    base::CommandLine xattr_cl(base::FilePath("/usr/bin/xattr"));
    xattr_cl.AppendArg("-dr");
    xattr_cl.AppendArg("com.apple.quarantine");
    xattr_cl.AppendArgPath(staged_app);
    std::string xattr_out;
    base::GetAppOutputAndError(xattr_cl, &xattr_out);
  }
#endif

  base::DictValue pending;
  pending.Set("schema", "ass-pending-update-v1");
  pending.Set("state", "staged");
  pending.Set("target_app", target_app.AsUTF8Unsafe());
  pending.Set("staged_app", staged_app.AsUTF8Unsafe());
  pending.Set("updates_dir", updates_dir.AsUTF8Unsafe());
  pending.Set("from_version", CurrentAssAppVersion());
  pending.Set("to_version", art.version);
  pending.Set("epoch", epoch);
  pending.Set("sha256", actual_sha);
  pending.Set("launch_attempts", 0);
  if (!WritePendingStateAtomically(updates_dir, pending)) {
    base::DeletePathRecursively(unpacked);
    res.code = "stage_state_write_failed";
    res.message = "Could not record staged update state.";
    return res;
  }

  base::DeleteFile(zip_path);
  res.ok = true;
  res.code = "staged";
  res.staged_app_path = staged_app;
  res.message = base::StringPrintf(
      "Staged v%s · SHA-256 & codesign verified · ready to install",
      art.version.c_str());
  return res;
}

const VerifiedArtifact* PickAppReleaseArtifact(
    const VerifiedManifest& manifest) {
  for (const auto& art : manifest.artifacts) {
    if (art.name == "app_release_mac_arm64") {
      return &art;
    }
  }
  for (const auto& art : manifest.artifacts) {
    if (art.name == "app_release") {
      return &art;
    }
  }
  return nullptr;
}

class DualPqUpdateCheckJob {
 public:
  DualPqUpdateCheckJob(Profile* profile,
                       DualPqTrustRoot root,
                       GURL feed_url,
                       bool stage_app_release,
                       UpdaterCheckCallback callback)
      : profile_(profile ? profile->GetWeakPtr() : nullptr),
        root_(std::move(root)),
        feed_url_(std::move(feed_url)),
        stage_app_release_(stage_app_release),
        callback_(std::move(callback)) {}

  void Start() {
    if (!profile_ || profile_->IsOffTheRecord() ||
        !profile_->GetDefaultStoragePartition()) {
      FinishError("no_storage_partition",
                  "Network loader is unavailable for this profile.", false,
                  false);
      return;
    }
    factory_ = profile_->GetDefaultStoragePartition()
                   ->GetURLLoaderFactoryForBrowserProcess();
    if (!factory_) {
      FinishError("no_loader_factory", "URLLoaderFactory is unavailable.",
                  false, false);
      return;
    }

    auto request = std::make_unique<network::ResourceRequest>();
    request->url = feed_url_;
    request->method = "GET";
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;

    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kAssUpdaterTrafficAnnotation);
    loader_->SetAllowHttpErrorResults(true);
    loader_->SetTimeoutDuration(base::Seconds(15));
    loader_->SetURLLoaderFactoryOptions(
        network::mojom::kURLLoadOptionSendSSLInfoWithResponse);
    loader_->DownloadToString(
        factory_.get(),
        base::BindOnce(&DualPqUpdateCheckJob::OnManifestFetched,
                       base::Unretained(this)),
        kMaxEnvelopeBytes);
  }

 private:
  PrefService* OriginalProfilePrefs() const {
    if (!profile_) {
      return nullptr;
    }
    Profile* orig = profile_->GetOriginalProfile();
    return orig ? orig->GetPrefs() : profile_->GetPrefs();
  }

  void OnManifestFetched(std::optional<std::string> body) {
    if (!loader_) {
      FinishError("network_error", "Update loader unavailable.", false, false);
      return;
    }
    const int net_err = loader_->NetError();
    int http_status = 0;
    const network::mojom::URLResponseHead* head = loader_->ResponseInfo();
    if (head && head->headers) {
      http_status = head->headers->response_code();
    }
    tls_desc_ = DescribeUpdaterSsl(head, feed_url_);
    loader_.reset();

    if (!profile_) {
      FinishError("profile_unavailable", "Profile closed during update check.",
                  false, false);
      return;
    }
    if (net_err != net::OK || !body) {
      FinishError("network_error",
                  base::StringPrintf("Update feed unreachable (net error %d).",
                                     net_err),
                  false, false);
      return;
    }
    if (http_status != 200) {
      FinishError("http_error",
                  base::StringPrintf("Update feed returned HTTP %d.",
                                     http_status),
                  false, false);
      return;
    }

    const PrefService* prefs = OriginalProfilePrefs();
    const int last_epoch =
        prefs ? prefs->GetInteger(kPrefUpdaterLastEpoch) : 0;
    const std::string cur_ver = CurrentAssAppVersion();
    std::string min_ver = cur_ver;
    if (prefs) {
      const std::string last_ver = prefs->GetString(kPrefUpdaterLastAppVersion);
      if (!last_ver.empty()) {
        auto cmp = CompareAppVersions(last_ver, min_ver);
        if (cmp && *cmp > 0) {
          min_ver = last_ver;
        }
      }
    }

    VerifyResult vr = VerifyDualPqEnvelope(
        *body, root_, last_epoch, min_ver, IsTestWindowMode(),
        base::Time::Now());
    if (!vr.ok || !vr.manifest) {
      FinishError(vr.code, vr.message, vr.mldsa87_verified, vr.slhdsa_verified);
      return;
    }

    manifest_ = std::move(*vr.manifest);

    for (const auto& art : manifest_.artifacts) {
      if ((art.name == "shield_rules" || art.name == "trust_metadata" ||
           art.name == "crlset" || art.name == "ct_log_list") &&
          art.size_bytes <= static_cast<int64_t>(kMaxInlineArtifactBytes)) {
        pending_artifacts_.push_back(art);
      }
    }
    FetchNextArtifact();
  }

  void FetchNextArtifact() {
    if (next_artifact_idx_ >= pending_artifacts_.size()) {
      MaybeStageAppRelease();
      return;
    }
    if (!profile_ || !factory_) {
      FinishError("profile_unavailable",
                  "Profile closed during artifact check.", true, true);
      return;
    }
    const VerifiedArtifact& art = pending_artifacts_[next_artifact_idx_];
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = art.url;
    request->method = "GET";
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;

    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kAssUpdaterTrafficAnnotation);
    loader_->SetAllowHttpErrorResults(true);
    loader_->SetTimeoutDuration(base::Seconds(15));
    loader_->DownloadToString(
        factory_.get(),
        base::BindOnce(&DualPqUpdateCheckJob::OnArtifactFetched,
                       base::Unretained(this)),
        kMaxInlineArtifactBytes + 1024);
  }

  void OnArtifactFetched(std::optional<std::string> body) {
    if (!loader_) {
      FinishError("artifact_fetch_failed", "Update loader unavailable.", true,
                  true);
      return;
    }
    const int net_err = loader_->NetError();
    int http_status = 0;
    const network::mojom::URLResponseHead* head = loader_->ResponseInfo();
    if (head && head->headers) {
      http_status = head->headers->response_code();
    }
    loader_.reset();

    const VerifiedArtifact& art = pending_artifacts_[next_artifact_idx_];
    if (net_err != net::OK || http_status != 200 || !body) {
      FinishError("artifact_fetch_failed",
                  "Failed to download signed artifact '" + art.name + "'.",
                  true, true);
      return;
    }
    if (static_cast<int64_t>(body->size()) != art.size_bytes) {
      FinishError("artifact_size_mismatch",
                  "Artifact '" + art.name +
                      "' byte size does not match signed manifest.",
                  true, true);
      return;
    }
    const std::string actual_sha = ComputeSha256LowerHex(*body);
    if (actual_sha != art.sha256) {
      FinishError("artifact_sha256_mismatch",
                  "Artifact '" + art.name +
                      "' SHA-256 digest does not match signed manifest.",
                  true, true);
      return;
    }
    ++artifacts_sha256_verified_;
    ++next_artifact_idx_;
    FetchNextArtifact();
  }

  void MaybeStageAppRelease() {
    const VerifiedArtifact* rel = PickAppReleaseArtifact(manifest_);
    const std::string cur_ver = CurrentAssAppVersion();
    bool has_newer = false;
    if (rel) {
      auto cmp = CompareAppVersions(rel->version, cur_ver);
      has_newer = cmp && *cmp > 0;
    }

    if (!stage_app_release_) {
      FinishSuccess(rel, has_newer, std::nullopt);
      return;
    }
    if (!rel || !has_newer) {
      FinishError("no_newer_release",
                  "Already running the latest verified release.", true, true);
      return;
    }
    if (rel->size_bytes <= 0 || rel->size_bytes > kMaxAppReleaseBytes) {
      FinishError("artifact_size_invalid",
                  "Update bundle size exceeds allowed safety limit.", true, true);
      return;
    }
    base::FilePath updates_dir = ResolveUpdaterDataDir(profile_.get());
    if (updates_dir.empty()) {
      FinishError("stage_dir_error", "Updates directory is unavailable.", true,
                  true);
      return;
    }
    base::FilePath ver_dir =
        updates_dir.AppendASCII("staged")
            .AppendASCII(SanitizeVersionSegment(rel->version));
    if (!EnsurePrivateDir(updates_dir) ||
        !EnsurePrivateDir(updates_dir.AppendASCII("staged")) ||
        !EnsurePrivateDir(ver_dir)) {
      FinishError("stage_dir_error", "Could not create staged directory.", true,
                  true);
      return;
    }
    base::FilePath zip_path = ver_dir.AppendASCII("update.zip");
    base::DeleteFile(zip_path);

    auto request = std::make_unique<network::ResourceRequest>();
    request->url = rel->url;
    request->method = "GET";
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;

    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kAssUpdaterTrafficAnnotation);
    loader_->SetAllowHttpErrorResults(true);
    loader_->SetTimeoutDuration(base::Minutes(5));
    loader_->DownloadToFile(
        factory_.get(),
        base::BindOnce(&DualPqUpdateCheckJob::OnAppZipDownloaded,
                       base::Unretained(this), *rel, ver_dir, updates_dir),
        zip_path, rel->size_bytes);
  }

  void OnAppZipDownloaded(VerifiedArtifact rel,
                          base::FilePath ver_dir,
                          base::FilePath updates_dir,
                          base::FilePath downloaded_path) {
    if (!loader_) {
      FinishError("download_failed", "Update download loader unavailable.",
                  true, true);
      return;
    }
    const int net_err = loader_->NetError();
    int http_status = 0;
    if (const auto* head = loader_->ResponseInfo(); head && head->headers) {
      http_status = head->headers->response_code();
    }
    loader_.reset();

    if (!profile_) {
      if (!downloaded_path.empty()) {
        base::DeleteFile(downloaded_path);
      }
      FinishError("profile_unavailable", "Profile closed during download.",
                  true, true);
      return;
    }
    if (net_err != net::OK || http_status != 200 || downloaded_path.empty()) {
      if (!downloaded_path.empty()) {
        base::DeleteFile(downloaded_path);
      }
      FinishError("download_failed",
                  base::StringPrintf(
                      "Failed to download v%s bundle (net %d, HTTP %d).",
                      rel.version.c_str(), net_err, http_status),
                  true, true);
      return;
    }

    base::FilePath target_app = ResolveRunningTargetBundle();
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&VerifyAndUnpackStagedZip, downloaded_path, ver_dir,
                       updates_dir, target_app, rel, manifest_.epoch),
        base::BindOnce(&DualPqUpdateCheckJob::OnStagedVerified,
                       base::Unretained(this), rel));
  }

  void OnStagedVerified(VerifiedArtifact rel, StageBundleResult stage_res) {
    if (!stage_res.ok) {
      FinishError(stage_res.code, stage_res.message, true, true);
      return;
    }
    if (PrefService* prefs = OriginalProfilePrefs()) {
      prefs->SetString(kPrefUpdaterStagedStatus, "staged");
      prefs->SetString(kPrefUpdaterStagedVersion, stage_res.version);
      prefs->SetString(kPrefUpdaterRollbackReason, std::string());
    }
    FinishSuccess(&rel, true, std::move(stage_res));
  }

  void FinishSuccess(const VerifiedArtifact* rel,
                     bool update_available,
                     std::optional<StageBundleResult> stage_res) {
    const int64_t now_unix =
        base::Time::Now().InMillisecondsSinceUnixEpoch() / 1000;
    const std::string cur_ver = CurrentAssAppVersion();
    if (PrefService* prefs = OriginalProfilePrefs()) {
      prefs->SetInteger(kPrefUpdaterLastEpoch, manifest_.epoch);
      if (!manifest_.app_version.empty()) {
        prefs->SetString(kPrefUpdaterLastAppVersion, manifest_.app_version);
      }
      prefs->SetInt64(kPrefUpdaterLastCheckedUnix, now_unix);
      prefs->SetString(kPrefUpdaterLastTls, tls_desc_);
      if (rel && update_available) {
        prefs->SetString(kPrefUpdaterAvailableVersion, rel->version);
        prefs->SetString(kPrefUpdaterAvailableSha256, rel->sha256);
        prefs->SetInt64(kPrefUpdaterAvailableSizeBytes, rel->size_bytes);
      } else {
        prefs->SetString(kPrefUpdaterAvailableVersion, std::string());
        prefs->SetString(kPrefUpdaterAvailableSha256, std::string());
        prefs->SetInt64(kPrefUpdaterAvailableSizeBytes, 0);
      }
    }

    base::ListValue art_list;
    for (const auto& art : manifest_.artifacts) {
      base::DictValue item;
      item.Set("name", art.name);
      item.Set("version", art.version);
      item.Set("sha256", art.sha256);
      item.Set("sizeBytes", static_cast<double>(art.size_bytes));
      art_list.Append(std::move(item));
    }

    base::DictValue out;
    out.Set("ok", true);
    out.Set("code", stage_res ? "staged" : "verified");
    out.Set("feedUrl", feed_url_.spec());
    out.Set("keyId", manifest_.key_id);
    out.Set("channel", manifest_.channel);
    out.Set("epoch", manifest_.epoch);
    out.Set("currentVersion", cur_ver);
    out.Set("appVersion", manifest_.app_version);
    out.Set("updateAvailable", update_available);
    if (rel) {
      out.Set("artifactVersion", rel->version);
      out.Set("artifactUrl", rel->url.spec());
      out.Set("artifactSha256", rel->sha256);
      out.Set("artifactSizeBytes", static_cast<double>(rel->size_bytes));
    }
    if (stage_res) {
      out.Set("staged", true);
      out.Set("stagedVersion", stage_res->version);
      out.Set("stagedAppPath", stage_res->staged_app_path.AsUTF8Unsafe());
      out.Set("codesignVerified", true);
      if (!stage_res->team_id.empty()) {
        out.Set("teamId", stage_res->team_id);
      }
    }
    out.Set("publishedAt", manifest_.published_at);
    out.Set("mldsa87Verified", true);
    out.Set("slhdsaVerified", true);
    out.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    out.Set("artifactsCount", static_cast<int>(manifest_.artifacts.size()));
    out.Set("artifactsSha256Verified", artifacts_sha256_verified_);
    out.Set("artifacts", std::move(art_list));
    out.Set("tls", tls_desc_);
    out.Set("checkedUnix", static_cast<double>(now_unix));
    out.Set("mtc", GetMtcTrustStatusDict());
    if (stage_res) {
      out.Set("message", stage_res->message);
    } else if (update_available && rel) {
      out.Set("message",
              base::StringPrintf(
                  "Update v%s ready · epoch %d · ML-DSA-87 + SLH-DSA · %s",
                  rel->version.c_str(), manifest_.epoch, tls_desc_.c_str()));
    } else {
      out.Set("message",
              base::StringPrintf(
                  "Up to date (v%s) · epoch %d · ML-DSA-87 + SLH-DSA · %s",
                  cur_ver.c_str(), manifest_.epoch, tls_desc_.c_str()));
    }

    auto cb = std::move(callback_);
    delete this;
    std::move(cb).Run(std::move(out));
  }

  void FinishError(std::string code,
                   std::string message,
                   bool mldsa_ok,
                   bool slh_ok) {
    base::DictValue out;
    out.Set("ok", false);
    out.Set("code", std::move(code));
    out.Set("message", std::move(message));
    out.Set("feedUrl", feed_url_.spec());
    out.Set("mldsa87Verified", mldsa_ok);
    out.Set("slhdsaVerified", slh_ok);
    out.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    out.Set("tls", tls_desc_);
    out.Set("mtc", GetMtcTrustStatusDict());

    auto cb = std::move(callback_);
    delete this;
    std::move(cb).Run(std::move(out));
  }

  base::WeakPtr<Profile> profile_;
  DualPqTrustRoot root_;
  GURL feed_url_;
  bool stage_app_release_;
  UpdaterCheckCallback callback_;
  scoped_refptr<network::SharedURLLoaderFactory> factory_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  std::string tls_desc_;
  VerifiedManifest manifest_;
  std::vector<VerifiedArtifact> pending_artifacts_;
  size_t next_artifact_idx_ = 0;
  int artifacts_sha256_verified_ = 0;
};

struct ApplyHelperPrep {
  bool ok = false;
  std::string code;
  std::string message;
  base::FilePath helper_copy;
  base::FilePath state_path;
  std::string to_version;
};

ApplyHelperPrep PrepareApplySwap(const base::FilePath& updates_dir,
                                 const base::FilePath& running_target_app) {
  ApplyHelperPrep prep;
  std::optional<base::DictValue> state = ReadPendingState(updates_dir);
  if (!state) {
    prep.code = "no_staged_update";
    prep.message = "No staged update is ready to install.";
    return prep;
  }
  const std::string* st_str = state->FindString("state");
  const std::string* staged_str = state->FindString("staged_app");
  const std::string* target_str = state->FindString("target_app");
  const std::string* to_ver = state->FindString("to_version");
  if (!st_str || *st_str != "staged" || !staged_str || !target_str ||
      !to_ver) {
    prep.code = "invalid_staged_state";
    prep.message = "Staged update state is incomplete or not ready.";
    return prep;
  }
  base::FilePath staged_app(*staged_str);
  base::FilePath target_app(*target_str);
  if (base::IsLink(staged_app) || !base::DirectoryExists(staged_app) ||
      base::IsLink(target_app) || !base::DirectoryExists(target_app)) {
    prep.code = "missing_bundle";
    prep.message = "Staged or target app bundle is missing.";
    return prep;
  }

  std::string err;
  std::string running_team = ExtractTeamIdentifier(running_target_app);
  if (!VerifyBundleCodeSignature(staged_app, running_team, nullptr, &err)) {
    prep.code = "codesign_verify_failed";
    prep.message = err;
    return prep;
  }

  base::FilePath bundled_helper =
      ResolveBundledHelperBinary(running_target_app);
  if (bundled_helper.empty()) {
    prep.code = "missing_updater_helper";
    prep.message = "Bundled ass updater CLI was not found inside the app.";
    return prep;
  }

  base::FilePath helper_copy = updates_dir.AppendASCII("ass-updater");
  base::DeleteFile(helper_copy);
  if (!base::CopyFile(bundled_helper, helper_copy)) {
    prep.code = "helper_copy_failed";
    prep.message = "Could not stage atomic swap helper outside bundle.";
    return prep;
  }
  chmod(helper_copy.value().c_str(), 0700);
#if BUILDFLAG(IS_MAC)
  // The browser sets LSFileQuarantineEnabled=YES for web downloads, so macOS
  // stamps com.apple.quarantine on files created by the browser process — even
  // an internal copy of our own signed Contents/Helpers/ass binary. Strip that
  // inherited quarantine bit so macOS does not SIGKILL our own swap helper.
  removexattr(helper_copy.value().c_str(), "com.apple.quarantine", 0);
#endif

  state->Set("state", "applying");
  state->Set("launch_attempts", 0);
  if (!WritePendingStateAtomically(updates_dir, *state)) {
    prep.code = "state_write_failed";
    prep.message = "Could not update pending swap state.";
    return prep;
  }

  prep.ok = true;
  prep.helper_copy = helper_copy;
  prep.state_path = updates_dir.AppendASCII(kPendingUpdateFileName);
  prep.to_version = *to_ver;
  return prep;
}

struct HealthyMarkResult {
  bool marked = false;
  std::string to_version;
};

HealthyMarkResult MarkUpdaterLaunchHealthyOnPool(
    const base::FilePath& updates_dir) {
  HealthyMarkResult res;
  std::optional<base::DictValue> state = ReadPendingState(updates_dir);
  if (!state) {
    return res;
  }
  const std::string* st = state->FindString("state");
  if (!st || *st != "verifying_launch") {
    return res;
  }
  std::string backup_str;
  if (const std::string* b = state->FindString("backup_app")) {
    backup_str = *b;
  }
  if (const std::string* to_v = state->FindString("to_version")) {
    res.to_version = *to_v;
  }
  state->Set("state", "healthy");
  state->Set("launch_attempts", 0);
  WritePendingStateAtomically(updates_dir, *state);
  if (!backup_str.empty()) {
    base::DeletePathRecursively(base::FilePath(backup_str));
  }
  res.marked = true;
  return res;
}

void OnUpdaterLaunchHealthyMarked(base::WeakPtr<Profile> profile,
                                  HealthyMarkResult res) {
  if (!res.marked || !profile) {
    return;
  }
  Profile* orig = profile->GetOriginalProfile();
  PrefService* prefs = orig ? orig->GetPrefs() : profile->GetPrefs();
  if (prefs) {
    prefs->SetString(kPrefUpdaterStagedStatus, "healthy");
    if (!res.to_version.empty()) {
      prefs->SetString(kPrefUpdaterStagedVersion, res.to_version);
    }
    prefs->SetString(kPrefUpdaterRollbackReason, std::string());
  }
}

void MarkUpdaterLaunchHealthy(const base::FilePath& updates_dir,
                              base::WeakPtr<Profile> profile) {
  if (updates_dir.empty() || !profile) {
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce(&MarkUpdaterLaunchHealthyOnPool, updates_dir),
      base::BindOnce(&OnUpdaterLaunchHealthyMarked, std::move(profile)));
}

void AppendCurrentLaunchArgs(base::CommandLine* cl) {
  if (!cl) {
    return;
  }
  const base::CommandLine* cur = base::CommandLine::ForCurrentProcess();
  if (!cur) {
    return;
  }
  for (const char* sw : {"user-data-dir", "remote-debugging-port"}) {
    if (cur->HasSwitch(sw)) {
      cl->AppendArg("--launch-arg");
      cl->AppendArg("--" + std::string(sw) + "=" +
                    cur->GetSwitchValueASCII(sw));
    }
  }
  for (const char* flag :
       {"use-mock-keychain", "no-first-run", "no-default-browser-check"}) {
    if (cur->HasSwitch(flag)) {
      cl->AppendArg("--launch-arg");
      cl->AppendArg("--" + std::string(flag));
    }
  }
}

struct LaunchCheckResult {
  enum class Action { kNone, kRolledBack, kTriggerRollback, kVerifyLaunch };
  Action action = Action::kNone;
  std::string rollback_reason;
  std::string to_version;
  base::FilePath rollback_helper;
  base::FilePath state_path;
};

LaunchCheckResult InspectUpdaterLaunchOnPool(
    const base::FilePath& updates_dir,
    const base::FilePath& running_target_app) {
  LaunchCheckResult out;
  std::optional<base::DictValue> state = ReadPendingState(updates_dir);
  if (!state) {
    return out;
  }
  const std::string* st = state->FindString("state");
  if (!st) {
    return out;
  }
  if (const std::string* to_v = state->FindString("to_version")) {
    out.to_version = *to_v;
  }
  if (*st == "rolled_back") {
    out.action = LaunchCheckResult::Action::kRolledBack;
    if (const std::string* reason = state->FindString("rollback_reason")) {
      out.rollback_reason = *reason;
    }
    return out;
  }
  if (*st != "verifying_launch") {
    return out;
  }

  const int attempts = state->FindInt("launch_attempts").value_or(0);
  if (attempts >= 1) {
    base::FilePath helper = updates_dir.AppendASCII("ass-updater");
    if (!base::PathExists(helper)) {
      helper = ResolveBundledHelperBinary(running_target_app);
    }
    if (!helper.empty()) {
      out.action = LaunchCheckResult::Action::kTriggerRollback;
      out.rollback_helper = helper;
      out.state_path = updates_dir.AppendASCII(kPendingUpdateFileName);
    }
    return out;
  }

  state->Set("launch_attempts", attempts + 1);
  if (!WritePendingStateAtomically(updates_dir, *state)) {
    return out;
  }
  out.action = LaunchCheckResult::Action::kVerifyLaunch;
  return out;
}

}  // namespace

std::string CurrentAssAppVersion() {
  if (IsTestWindowMode()) {
    const char* ov = std::getenv("ASS_APP_VERSION_OVERRIDE");
    if (ov && *ov != '\0') {
      return std::string(ov);
    }
  }
  return std::string(kAssAppVersion);
}

bool ValidateCustomUpdateFeedUrl(std::string_view raw,
                                 std::string* canonical_out) {
  std::string trimmed(base::TrimWhitespaceASCII(raw, base::TRIM_ALL));
  if (trimmed.empty()) {
    *canonical_out = std::string();
    return true;
  }
  for (unsigned char c : trimmed) {
    if (c <= 0x20 || c == 0x7F) {
      return false;
    }
  }
  GURL parsed(trimmed);
  if (!IsAllowedFeedUrl(parsed, IsTestWindowMode())) {
    return false;
  }
  *canonical_out = parsed.spec();
  return true;
}

base::DictValue GetMtcTrustStatusDict() {
  base::DictValue mtc;
#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
  const bool enabled = base::FeatureList::IsEnabled(net::features::kVerifyMTCs);
  const int64_t crs_version = net::CompiledChromeRootStoreVersion();
  const int anchor_count = static_cast<int>(
      net::TrustStoreChrome::GetTrustedMtcCaIDsFromCompiledInRootStore()
          .size());
  mtc.Set("compiledIn", true);
  mtc.Set("enabled", enabled);
  mtc.Set("crsVersion", static_cast<double>(crs_version));
  mtc.Set("anchorCount", anchor_count);
  if (enabled && anchor_count > 0) {
    mtc.Set("summary",
            base::StringPrintf("Active · %d MTC anchors (CRS v%lld)",
                               anchor_count,
                               static_cast<long long>(crs_version)));
  } else {
    mtc.Set("summary",
            base::StringPrintf(
                "Compiled in (CRS v%lld) · awaiting Q1 2027 public CA anchors",
                static_cast<long long>(crs_version)));
  }
#else
  mtc.Set("compiledIn", false);
  mtc.Set("enabled", false);
  mtc.Set("crsVersion", 0);
  mtc.Set("anchorCount", 0);
  mtc.Set("summary", "Unavailable on this platform");
#endif
  return mtc;
}

base::DictValue GetUpdaterStatusDict(Profile* profile) {
  base::DictValue out;
  Profile* orig = profile ? profile->GetOriginalProfile() : nullptr;
  const PrefService* prefs =
      orig ? orig->GetPrefs() : (profile ? profile->GetPrefs() : nullptr);
  const GURL feed_url = ResolveFeedUrl(profile);
  std::string root_err;
  std::optional<DualPqTrustRoot> root = LoadActiveTrustRoot(&root_err);

  out.Set("updater_current_version", CurrentAssAppVersion());
  out.Set("updater_feed_url", feed_url.spec());
  out.Set("updater_custom_feed_url",
          prefs && prefs->FindPreference(kPrefUpdaterFeedUrl)
              ? prefs->GetString(kPrefUpdaterFeedUrl)
              : std::string());
  out.Set("updater_policy", "Dual PQ required: ML-DSA-87 + SLH-DSA-SHAKE-256f");
  out.Set("updater_root_key_id",
          root ? root->key_id : std::string(kDefaultRootKeyId));
  out.Set("updater_root_provisioned", root ? root->provisioned : false);
  out.Set("updater_last_epoch",
          prefs ? prefs->GetInteger(kPrefUpdaterLastEpoch) : 0);
  out.Set("updater_last_app_version",
          prefs ? prefs->GetString(kPrefUpdaterLastAppVersion) : std::string());
  out.Set("updater_last_checked_unix",
          prefs ? static_cast<double>(
                      prefs->GetInt64(kPrefUpdaterLastCheckedUnix))
                : 0.0);
  out.Set("updater_last_tls",
          prefs ? prefs->GetString(kPrefUpdaterLastTls) : std::string());
  out.Set("updater_available_version",
          prefs && prefs->FindPreference(kPrefUpdaterAvailableVersion)
              ? prefs->GetString(kPrefUpdaterAvailableVersion)
              : std::string());
  out.Set("updater_available_sha256",
          prefs && prefs->FindPreference(kPrefUpdaterAvailableSha256)
              ? prefs->GetString(kPrefUpdaterAvailableSha256)
              : std::string());
  out.Set("updater_available_size_bytes",
          prefs && prefs->FindPreference(kPrefUpdaterAvailableSizeBytes)
              ? static_cast<double>(
                    prefs->GetInt64(kPrefUpdaterAvailableSizeBytes))
              : 0.0);
  out.Set("updater_staged_status",
          prefs && prefs->FindPreference(kPrefUpdaterStagedStatus)
              ? prefs->GetString(kPrefUpdaterStagedStatus)
              : std::string());
  out.Set("updater_staged_version",
          prefs && prefs->FindPreference(kPrefUpdaterStagedVersion)
              ? prefs->GetString(kPrefUpdaterStagedVersion)
              : std::string());
  out.Set("updater_rollback_reason",
          prefs && prefs->FindPreference(kPrefUpdaterRollbackReason)
              ? prefs->GetString(kPrefUpdaterRollbackReason)
              : std::string());
  out.Set("updater_mtc", GetMtcTrustStatusDict());
  return out;
}

void CheckForDualPqUpdates(Profile* profile, UpdaterCheckCallback callback) {
  std::string root_err;
  std::optional<DualPqTrustRoot> root = LoadActiveTrustRoot(&root_err);
  const GURL feed_url = ResolveFeedUrl(profile);
  if (!profile || profile->IsOffTheRecord()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "profile_not_permitted");
    err.Set("message", "Update check requires a regular non-private profile.");
    err.Set("feedUrl", feed_url.spec());
    err.Set("mldsa87Verified", false);
    err.Set("slhdsaVerified", false);
    err.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    err.Set("mtc", GetMtcTrustStatusDict());
    std::move(callback).Run(std::move(err));
    return;
  }
  if (!root) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "trust_root_error");
    err.Set("message", root_err);
    err.Set("feedUrl", feed_url.spec());
    err.Set("mldsa87Verified", false);
    err.Set("slhdsaVerified", false);
    err.Set("signaturePolicy", "ML-DSA-87 + SLH-DSA-SHAKE-256f");
    err.Set("mtc", GetMtcTrustStatusDict());
    std::move(callback).Run(std::move(err));
    return;
  }

  auto* job = new DualPqUpdateCheckJob(profile, std::move(*root), feed_url,
                                       /*stage_app_release=*/false,
                                       std::move(callback));
  job->Start();
}

void StageDualPqUpdate(Profile* profile, UpdaterCheckCallback callback) {
  std::string root_err;
  std::optional<DualPqTrustRoot> root = LoadActiveTrustRoot(&root_err);
  const GURL feed_url = ResolveFeedUrl(profile);
  if (!profile || profile->IsOffTheRecord()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "profile_not_permitted");
    err.Set("message", "Update download requires a regular non-private profile.");
    std::move(callback).Run(std::move(err));
    return;
  }
  if (!root) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "trust_root_error");
    err.Set("message", root_err);
    std::move(callback).Run(std::move(err));
    return;
  }

  auto* job = new DualPqUpdateCheckJob(profile, std::move(*root), feed_url,
                                       /*stage_app_release=*/true,
                                       std::move(callback));
  job->Start();
}

void ApplyStagedUpdateAndRelaunch(Profile* profile,
                                  bool relaunch,
                                  UpdaterCheckCallback callback) {
  if (!profile || profile->IsOffTheRecord()) {
    base::DictValue err;
    err.Set("ok", false);
    err.Set("code", "profile_not_permitted");
    err.Set("message", "Update install requires a regular non-private profile.");
    std::move(callback).Run(std::move(err));
    return;
  }
  base::FilePath updates_dir = ResolveUpdaterDataDir(profile);
  base::FilePath target_app = ResolveRunningTargetBundle();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&PrepareApplySwap, updates_dir, target_app),
      base::BindOnce(
          [](base::WeakPtr<Profile> prof, bool relaunch,
             UpdaterCheckCallback cb, ApplyHelperPrep prep) {
            if (!prep.ok) {
              base::DictValue err;
              err.Set("ok", false);
              err.Set("code", prep.code);
              err.Set("message", prep.message);
              std::move(cb).Run(std::move(err));
              return;
            }
            base::CommandLine cl(prep.helper_copy);
            cl.AppendArg("update-apply");
            cl.AppendArg("--state");
            cl.AppendArgPath(prep.state_path);
            cl.AppendArg("--wait-pid");
            cl.AppendArg(base::NumberToString(static_cast<int>(getpid())));
            if (relaunch) {
              cl.AppendArg("--relaunch");
              cl.AppendArg("--relaunch-on-rollback");
              AppendCurrentLaunchArgs(&cl);
            }
            base::LaunchOptions opts;
            opts.new_process_group = true;
            base::Process child = base::LaunchProcess(cl, opts);
            if (!child.IsValid()) {
              base::DictValue err;
              err.Set("ok", false);
              err.Set("code", "helper_launch_failed");
              err.Set("message", "Could not start atomic update helper.");
              std::move(cb).Run(std::move(err));
              return;
            }
            if (prof) {
              Profile* orig = prof->GetOriginalProfile();
              if (PrefService* prefs =
                      orig ? orig->GetPrefs() : prof->GetPrefs()) {
                prefs->SetString(kPrefUpdaterStagedStatus, "applying");
              }
            }
            base::DictValue res;
            res.Set("ok", true);
            res.Set("code", "applying");
            res.Set("version", prep.to_version);
            res.Set("relaunching", relaunch);
            res.Set("message",
                    relaunch
                        ? base::StringPrintf(
                              "Installing v%s and relaunching…",
                              prep.to_version.c_str())
                        : base::StringPrintf(
                              "Armed v%s for atomic swap on exit.",
                              prep.to_version.c_str()));
            std::move(cb).Run(std::move(res));
            if (relaunch) {
              base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
                  FROM_HERE, base::BindOnce(&chrome::AttemptExit),
                  base::Milliseconds(120));
            }
          },
          profile->GetWeakPtr(), relaunch, std::move(callback)));
}

void NotifyUpdaterLaunchStarted(Profile* profile) {
  if (!profile || profile->IsOffTheRecord()) {
    return;
  }
  base::FilePath updates_dir = ResolveUpdaterDataDir(profile);
  if (updates_dir.empty()) {
    return;
  }
  base::FilePath target_app = ResolveRunningTargetBundle();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&InspectUpdaterLaunchOnPool, updates_dir, target_app),
      base::BindOnce(
          [](base::WeakPtr<Profile> prof, base::FilePath updates_dir,
             LaunchCheckResult res) {
            if (!prof ||
                res.action == LaunchCheckResult::Action::kNone) {
              return;
            }
            Profile* orig = prof->GetOriginalProfile();
            PrefService* prefs = orig ? orig->GetPrefs() : prof->GetPrefs();

            if (res.action == LaunchCheckResult::Action::kRolledBack) {
              if (prefs) {
                prefs->SetString(kPrefUpdaterStagedStatus, "rolled_back");
                if (!res.rollback_reason.empty()) {
                  prefs->SetString(kPrefUpdaterRollbackReason,
                                   res.rollback_reason);
                }
                if (!res.to_version.empty()) {
                  prefs->SetString(kPrefUpdaterStagedVersion, res.to_version);
                }
              }
              return;
            }

            if (res.action == LaunchCheckResult::Action::kTriggerRollback) {
              base::CommandLine cl(res.rollback_helper);
              cl.AppendArg("update-rollback");
              cl.AppendArg("--state");
              cl.AppendArgPath(res.state_path);
              cl.AppendArg("--wait-pid");
              cl.AppendArg(base::NumberToString(static_cast<int>(getpid())));
              cl.AppendArg("--relaunch");
              AppendCurrentLaunchArgs(&cl);
              base::LaunchOptions opts;
              opts.new_process_group = true;
              base::LaunchProcess(cl, opts);
              base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
                  FROM_HERE, base::BindOnce(&chrome::AttemptExit),
                  base::Milliseconds(50));
              return;
            }

            if (prefs) {
              prefs->SetString(kPrefUpdaterStagedStatus, "verifying_launch");
              if (!res.to_version.empty()) {
                prefs->SetString(kPrefUpdaterStagedVersion, res.to_version);
              }
            }
            base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
                FROM_HERE,
                base::BindOnce(&MarkUpdaterLaunchHealthy, updates_dir,
                               prof),
                base::Milliseconds(1500));
          },
          profile->GetWeakPtr(), updates_dir));
}

}  // namespace ass_webui
