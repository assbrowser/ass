// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_webui_common.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

#include "base/base64.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversion_utils.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_agent/ass_perf_ffi.h"
#include "chrome/browser/ass_webui/ass_pq_throttle.h"
#include "chrome/browser/ass_webui/ass_shield_throttle.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_pq_updater.h"
#include "chrome/browser/ass_webui/ass_sync_service.h"
#include "chrome/browser/ass_webui/ass_theme_manager.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/shell_integration.h"
#include "chrome/common/pref_names.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_muted_utils.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "components/autofill/core/common/autofill_prefs.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_node.h"
#include "components/bookmarks/browser/bookmark_utils.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/download/public/common/download_item.h"
#include "components/favicon/content/content_favicon_driver.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/common/pref_names.h"
#include "components/language/core/browser/pref_names.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/password_manager/core/common/password_manager_pref_names.h"
#include "components/prefs/pref_service.h"
#include "components/spellcheck/browser/pref_names.h"
#include "content/public/browser/host_zoom_map.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/url_constants.h"
#include "extensions/common/extension.h"
#include "extensions/common/manifest_handlers/icons_handler.h"
#include "net/base/filename_util.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "ui/native_theme/native_theme.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

constexpr size_t kMaxAuditReadBytes = 64 * 1024;
constexpr size_t kMaxAuditScanBytes = 1024 * 1024;
constexpr size_t kMaxAuditEntries = 100;

bool IsLoopbackSyncHost(std::string_view host) {
  return host == "127.0.0.1" || host == "localhost" || host == "[::1]";
}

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
  if ((cp >= 0x200B && cp <= 0x200F && cp != 0x200D) ||
      (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) ||
      (cp >= 0xE0000 && cp <= 0xE007F)) {
    return true;
  }
  return false;
}

std::optional<base::DictValue> ParseAuditLine(std::string_view line) {
  auto val = base::JSONReader::Read(line, base::JSON_PARSE_RFC);
  if (!val || !val->is_dict()) {
    return std::nullopt;
  }
  const base::DictValue &raw = val->GetDict();
  base::DictValue clean;
  if (const std::string *t = raw.FindString("time")) {
    clean.Set("time", *t);
  } else if (std::optional<double> ts_ms = raw.FindDouble("ts_ms")) {
    std::string iso = FormatTimestampMsIso8601(*ts_ms);
    if (!iso.empty()) {
      clean.Set("time", std::move(iso));
    }
  }
  if (const std::string *agent_id = raw.FindString("agent_id")) {
    clean.Set("agent_id", *agent_id);
  }
  if (const std::string *tool = raw.FindString("tool")) {
    clean.Set("tool", *tool);
  }
  if (const std::string *tab_str = raw.FindString("tab")) {
    clean.Set("tab", *tab_str);
  } else if (std::optional<int> tab = raw.FindInt("tab")) {
    clean.Set("tab", base::NumberToString(*tab));
  } else if (std::optional<int> tab_id = raw.FindInt("tab_id")) {
    clean.Set("tab", base::NumberToString(*tab_id));
  } else if (const std::string *tab_id_str = raw.FindString("tab_id")) {
    clean.Set("tab", *tab_id_str);
  }
  if (const std::string *addr = raw.FindString("address")) {
    clean.Set("address", *addr);
  } else if (const std::string *url = raw.FindString("url")) {
    clean.Set("address", *url);
  }
  if (const std::string *err = raw.FindString("error")) {
    clean.Set("outcome", *err);
  } else if (const std::string *out = raw.FindString("outcome")) {
    clean.Set("outcome", *out);
  } else {
    clean.Set("outcome", "ok");
  }
  if (const std::string *client = raw.FindString("client")) {
    clean.Set("client", *client);
  }
  if (const std::string *domain = raw.FindString("domain")) {
    clean.Set("domain", *domain);
  }
  if (const std::string *hitl = raw.FindString("hitl")) {
    clean.Set("hitl", *hitl);
  }
  if (const std::string *detail = raw.FindString("detail")) {
    clean.Set("detail", *detail);
  }
  if (std::optional<double> lat = raw.FindDouble("latency_ms")) {
    clean.Set("latency_ms", static_cast<int>(*lat));
  }
  if (std::optional<double> tok = raw.FindDouble("tokens_saved")) {
    clean.Set("tokens_saved", static_cast<int>(*tok));
  }
  return clean;
}

} // namespace

const void *const kChromeBindingUserDataKey = &kChromeBindingUserDataKey;

ChromeBindingUserData::ChromeBindingUserData(BrowserWindowInterface *b)
    : browser(b) {}
ChromeBindingUserData::~ChromeBindingUserData() = default;

std::unordered_map<BrowserWindowInterface *, OpenModalCallback> &
ModalCallbacks() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, OpenModalCallback>>
      callbacks;
  return *callbacks;
}

std::unordered_map<BrowserWindowInterface *, OpenPopoverCallback> &
PopoverCallbacks() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, OpenPopoverCallback>>
      callbacks;
  return *callbacks;
}

std::unordered_map<BrowserWindowInterface *, OpenPeekCallback> &
PeekCallbacks() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, OpenPeekCallback>>
      callbacks;
  return *callbacks;
}

std::unordered_map<BrowserWindowInterface *, OpenMruCallback> &
MruCallbacks() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, OpenMruCallback>>
      callbacks;
  return *callbacks;
}

std::unordered_map<BrowserWindowInterface *, OpenExtensionCallback> &
OpenExtensionCallbacks() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, OpenExtensionCallback>>
      callbacks;
  return *callbacks;
}

std::unordered_map<BrowserWindowInterface *, OpenExtensionMenuCallback> &
OpenExtensionMenuCallbacks() {
  static base::NoDestructor<
      std::unordered_map<BrowserWindowInterface *, OpenExtensionMenuCallback>>
      callbacks;
  return *callbacks;
}

std::unordered_map<BrowserWindowInterface *, CloseExtensionMenusCallback> &
CloseExtensionMenusCallbacks() {
  static base::NoDestructor<std::unordered_map<BrowserWindowInterface *,
                                               CloseExtensionMenusCallback>>
      callbacks;
  return *callbacks;
}

std::string BestExtensionIconUrl(const extensions::Extension *ext,
                                 int target_size) {
  if (!ext) {
    return std::string();
  }
  const ExtensionIconSet &icons = extensions::IconsInfo::GetIcons(ext);
  int chosen = 0;
  for (const auto &[sz, _] : icons.map()) {
    if (sz >= target_size) {
      chosen = sz;
      break;
    }
    chosen = sz;
  }
  if (chosen > 0) {
    return "chrome://extension-icon/" + ext->id() + "/" +
           base::NumberToString(chosen) + "/0";
  }
  return "chrome://extension-icon/" + ext->id() + "/" +
         base::NumberToString(target_size) + "/1";
}

namespace {

std::optional<std::string> ResolveCustomSearchEngineUrl(
    std::string_view query, const PrefService *prefs) {
  std::string_view trimmed = base::TrimWhitespaceASCII(query, base::TRIM_ALL);
  if (!trimmed.starts_with('@')) {
    return std::nullopt;
  }
  const size_t ws = trimmed.find_first_of(" \t\r\n");
  if (ws == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view token = trimmed.substr(0, ws);
  const std::string_view rest =
      base::TrimWhitespaceASCII(trimmed.substr(ws + 1), base::TRIM_ALL);
  if (token.size() < 2 || rest.empty()) {
    return std::nullopt;
  }

  base::ListValue fallback_engines;
  const base::ListValue *engines = nullptr;
  if (prefs && prefs->FindPreference(kPrefSearchCustomEngines) &&
      !prefs->GetList(kPrefSearchCustomEngines).empty()) {
    engines = &prefs->GetList(kPrefSearchCustomEngines);
  } else {
    fallback_engines = BuildDefaultCustomSearchEngines();
    engines = &fallback_engines;
  }

  for (const base::Value &entry : *engines) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d || !d->FindBool("enabled").value_or(true)) {
      continue;
    }
    const std::string *kw_raw = d->FindString("keyword");
    const std::string *tmpl_raw = d->FindString("url");
    if (!kw_raw || !tmpl_raw) {
      continue;
    }
    std::string kw(base::TrimWhitespaceASCII(*kw_raw, base::TRIM_ALL));
    if (kw.empty()) {
      continue;
    }
    if (!kw.starts_with('@')) {
      kw.insert(kw.begin(), '@');
    }
    if (!base::EqualsCaseInsensitiveASCII(token, kw)) {
      continue;
    }
    std::string tmpl(base::TrimWhitespaceASCII(*tmpl_raw, base::TRIM_ALL));
    if (tmpl.empty() || tmpl.find("%s") == std::string::npos) {
      continue;
    }
    bool has_ctrl = false;
    for (unsigned char c : tmpl) {
      if (c < 0x20 || c == 0x7f) {
        has_ctrl = true;
        break;
      }
    }
    if (has_ctrl) {
      continue;
    }
    GURL tmpl_url(tmpl);
    if (!tmpl_url.is_valid() || !tmpl_url.SchemeIsHTTPOrHTTPS() ||
        !tmpl_url.has_host() || tmpl_url.has_username() ||
        tmpl_url.has_password()) {
      continue;
    }
    const std::string encoded =
        base::EscapeQueryParamValue(rest, /*use_plus=*/false);
    std::string replaced = std::move(tmpl);
    base::ReplaceSubstringsAfterOffset(&replaced, 0, "%s", encoded);
    GURL resolved(replaced);
    if (!resolved.is_valid() || !resolved.SchemeIsHTTPOrHTTPS() ||
        resolved.has_username() || resolved.has_password() ||
        resolved.host() != tmpl_url.host() ||
        resolved.EffectiveIntPort() != tmpl_url.EffectiveIntPort()) {
      continue;
    }
    return resolved.spec();
  }
  return std::nullopt;
}

}  // namespace

bool IsSupportedStartupBehavior(std::string_view s) {
  return s == "restore" || s == "start";
}

bool IsSupportedReaderFont(std::string_view f) {
  return f == "serif" || f == "sans" || f == "mono";
}

bool IsSupportedTabLayout(std::string_view l) {
  return l == "sidebar" || l == "top";
}

bool IsSupportedAutoArchive(std::string_view a) {
  return a == "12h" || a == "24h" || a == "7d" || a == "off" || a == "never";
}

bool IsSupportedShieldLevel(std::string_view s) {
  return s == "standard" || s == "strict" || s == "off";
}

bool IsSupportedSecureDnsMode(std::string_view m) {
  return m == "automatic" || m == "secure" || m == "off";
}

bool IsSupportedSleepPolicy(std::string_view p) {
  return p == "aggressive" || p == "balanced" || p == "conservative";
}

bool IsSupportedAgentScope(std::string_view scope) {
  return scope == "this_tab" || scope == "localhost" || scope == "full_session";
}

bool IsSupportedSearchEngine(std::string_view e) {
  return e == "google" || e == "duckduckgo" || e == "kagi" ||
         e == "startpage" || e == "brave";
}

bool IsSupportedImportSource(std::string_view s) {
  return s == "chrome" || s == "safari" || s == "dia" || s == "arc" ||
         s == "zen" || s == "brave" || s == "edge" || s == "html" ||
         s == "safari_html" || s == "ass_bundle";
}

bool IsSupportedArtStyle(std::string_view s) {
  return s == "mark" || s == "topo" || s == "orbital" || s == "waves" ||
         s == "grid" || s == "constellation" || s == "dunes" || s == "helix" ||
         s == "moire" || s == "prism" || s == "radar" || s == "ripple" ||
         s == "horizon" || s == "lissajous" || s == "spiral" || s == "none" ||
         s == "aurora" || s == "caustics" || s == "eclipse" ||
         s == "pendulum" || s == "vortex" || s == "flock" ||
         s == "quasicrystal" || s == "rings" || s == "turing" || s == "rain" ||
         s == "custom-image" || s == "custom-photo";
}

bool IsSupportedArtMotion(std::string_view s) {
  return s == "gentle" || s == "still";
}

bool IsSupportedSidebarSide(std::string_view s) {
  return s == "left" || s == "right";
}

bool IsSupportedPeekTrigger(std::string_view t) {
  return t == "alt_click" || t == "cmd_shift_click" || t == "middle_click";
}

bool IsSupportedHistoryMode(std::string_view m) {
  return m == "remember" || m == "session" || m == "never";
}

std::optional<int> PermissionContentSettingsTypeForKey(std::string_view key) {
  if (key == "location") return static_cast<int>(ContentSettingsType::GEOLOCATION);
  if (key == "camera") return static_cast<int>(ContentSettingsType::MEDIASTREAM_CAMERA);
  if (key == "microphone") return static_cast<int>(ContentSettingsType::MEDIASTREAM_MIC);
  if (key == "notifications") return static_cast<int>(ContentSettingsType::NOTIFICATIONS);
  if (key == "autoplay") return static_cast<int>(ContentSettingsType::AUTOPLAY);
  if (key == "popups") return static_cast<int>(ContentSettingsType::POPUPS);
  if (key == "sound") return static_cast<int>(ContentSettingsType::SOUND);
  if (key == "clipboard") return static_cast<int>(ContentSettingsType::CLIPBOARD_READ_WRITE);
  if (key == "usb") return static_cast<int>(ContentSettingsType::USB_GUARD);
  return std::nullopt;
}

std::string PermissionSettingToString(int content_setting) {
  switch (static_cast<ContentSetting>(content_setting)) {
    case CONTENT_SETTING_ALLOW:
      return "allow";
    case CONTENT_SETTING_BLOCK:
      return "block";
    default:
      return "ask";
  }
}

std::optional<int> StringToPermissionSetting(std::string_view s) {
  if (s == "allow") return static_cast<int>(CONTENT_SETTING_ALLOW);
  if (s == "block") return static_cast<int>(CONTENT_SETTING_BLOCK);
  if (s == "ask") return static_cast<int>(CONTENT_SETTING_ASK);
  return std::nullopt;
}

base::ListValue BuildDefaultCustomSearchEngines() {
  struct EngineDef {
    const char *id;
    const char *name;
    const char *keyword;
    const char *url;
  };
  static constexpr EngineDef kDefaults[] = {
      {"google", "Google", "@google", "https://www.google.com/search?q=%s"},
      {"ddg", "DuckDuckGo", "@ddg", "https://duckduckgo.com/?q=%s"},
      {"kagi", "Kagi", "@kagi", "https://kagi.com/search?q=%s"},
      {"perplexity", "Perplexity", "@perplexity",
       "https://www.perplexity.ai/search?q=%s"},
      {"wiki", "Wikipedia", "@wiki",
       "https://en.wikipedia.org/wiki/Special:Search?search=%s"},
      {"github", "GitHub", "@gh", "https://github.com/search?q=%s"},
  };
  base::ListValue out;
  for (const auto &d : kDefaults) {
    base::DictValue item;
    item.Set("id", d.id);
    item.Set("name", d.name);
    item.Set("keyword", d.keyword);
    item.Set("url", d.url);
    item.Set("enabled", true);
    out.Append(std::move(item));
  }
  return out;
}

base::ListValue SanitizeCustomSearchEngines(const base::ListValue &raw) {
  base::ListValue out;
  size_t count = 0;
  for (const base::Value &v : raw) {
    if (count >= 24) break;
    const base::DictValue *d = v.GetIfDict();
    if (!d) continue;
    const std::string *id = d->FindString("id");
    const std::string *name = d->FindString("name");
    const std::string *kw = d->FindString("keyword");
    const std::string *url = d->FindString("url");
    if (!name || !kw || !url) continue;
    std::string cname = SanitizeChromeText(*name, 48);
    std::string ckw = SanitizeChromeText(*kw, 24);
    std::string curl(base::TrimWhitespaceASCII(*url, base::TRIM_ALL));
    if (cname.empty() || ckw.empty() || curl.empty() || curl.size() > 512) {
      continue;
    }
    GURL parsed(curl);
    if (!parsed.is_valid() ||
        (!parsed.SchemeIs("https") && !parsed.SchemeIs("http"))) {
      continue;
    }
    base::DictValue item;
    item.Set("id", (id && !id->empty()) ? SanitizeChromeText(*id, 32)
                                        : ("eng-" + base::NumberToString(count)));
    item.Set("name", std::move(cname));
    item.Set("keyword", std::move(ckw));
    item.Set("url", std::move(curl));
    item.Set("enabled", d->FindBool("enabled").value_or(true));
    out.Append(std::move(item));
    ++count;
  }
  return out;
}

bool ValidateSyncServerUrl(std::string_view raw, std::string *canonical_out) {
  for (char c : raw) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (uc < 0x20 || uc == 0x7f) {
      return false;
    }
  }
  GURL parsed(raw);
  if (!parsed.is_valid() || !parsed.has_host() || parsed.has_username() ||
      parsed.has_password()) {
    return false;
  }
  const bool ok_scheme =
      parsed.SchemeIs("https") ||
      (parsed.SchemeIs("http") && IsLoopbackSyncHost(parsed.host()));
  if (!ok_scheme) {
    return false;
  }
  if (canonical_out) {
    *canonical_out = parsed.spec();
  }
  return true;
}

std::string_view StripQueryAndFragment(std::string_view path) {
  const size_t cut = path.find_first_of("?#");
  return cut == std::string_view::npos ? path : path.substr(0, cut);
}

std::string SanitizeChromeText(std::string_view raw, size_t max_chars) {
  std::string out;
  out.reserve(std::min<size_t>(raw.size(), max_chars * 4));
  const size_t max_bytes = max_chars * 4;
  size_t char_count = 0;
  base_icu::UChar32 last_cp = 0;
  for (size_t i = 0; i < raw.size(); ++i) {
    base_icu::UChar32 cp = 0;
    if (!base::ReadUnicodeCharacter(raw, &i, &cp) ||
        !base::IsValidCharacter(cp) || IsUnsafeDisplayCodePoint(cp)) {
      continue;
    }
    if (char_count >= max_chars) {
      break;
    }
    std::string encoded;
    base::WriteUnicodeCharacter(cp, &encoded);
    if (out.size() + encoded.size() > max_bytes) {
      break;
    }
    out.append(encoded);
    ++char_count;
    last_cp = cp;
  }
  while (last_cp == 0x200D && out.size() >= 3 &&
         out.ends_with("\xe2\x80\x8d")) {
    out.resize(out.size() - 3);
    last_cp = 0;
  }
  return out;
}

std::string SanitizeSpaceLabel(std::string_view raw, size_t max_chars) {
  std::u16string utf16;
  std::u16string trimmed;
  if (base::UTF8ToUTF16(raw.data(), raw.size(), &utf16)) {
    base::TrimWhitespace(utf16, base::TRIM_ALL, &trimmed);
    return SanitizeChromeText(base::UTF16ToUTF8(trimmed), max_chars);
  }
  return SanitizeChromeText(base::TrimWhitespaceASCII(raw, base::TRIM_ALL),
                            max_chars);
}

std::string FormatTimestampMsIso8601(double ts_ms) {
  if (!std::isfinite(ts_ms) || ts_ms < 0.0) {
    return std::string();
  }
  base::Time t =
      base::Time::FromMillisecondsSinceUnixEpoch(static_cast<int64_t>(ts_ms));
  base::Time::Exploded ex;
  t.UTCExplode(&ex);
  if (!ex.HasValidValues()) {
    return std::string();
  }
  return base::StringPrintf("%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", ex.year,
                            ex.month, ex.day_of_month, ex.hour, ex.minute,
                            ex.second, ex.millisecond);
}

bool IsAssBlankStartUrl(const GURL &url) {
  if (!url.is_valid()) {
    return false;
  }
  if (url.SchemeIs("chrome")) {
    return url.host() == kChromeStartHost || url.host() == "newtab";
  }
  return url.SchemeIs(kAssScheme) && url.host() == kStartHost;
}

bool IsLockedAssUiUrl(const GURL &url) {
  if (!url.is_valid()) {
    return false;
  }
  if (url.SchemeIs(kAssScheme)) {
    return true;
  }
  if (url.SchemeIs("chrome")) {
    return url.host().starts_with("ass-") || url.host() == "newtab";
  }
  return false;
}

GURL ResolveNavigationUrl(std::string_view raw, Profile *profile) {
  std::string trimmed(base::TrimWhitespaceASCII(raw, base::TRIM_ALL));
  if (trimmed.empty()) {
    return GURL();
  }
  if (trimmed.starts_with("/") || trimmed.starts_with("~/")) {
    std::string path = trimmed;
    if (path.starts_with("~/")) {
      if (const char *home = std::getenv("HOME"); home && *home) {
        path = std::string(home) + path.substr(1);
      }
    }
    return net::FilePathToFileURL(base::FilePath(path));
  }
  if (trimmed.find("://") != std::string::npos ||
      base::StartsWith(trimmed,
                       "about:", base::CompareCase::INSENSITIVE_ASCII)) {
    return GURL(trimmed);
  }
  if (std::optional<std::string> bang_url = ResolveBangWithRust(trimmed)) {
    GURL resolved(*bang_url);
    if (resolved.is_valid() && resolved.SchemeIsHTTPOrHTTPS()) {
      return resolved;
    }
  }
  if (std::optional<std::string> custom_url = ResolveCustomSearchEngineUrl(
          trimmed, profile ? profile->GetPrefs() : nullptr)) {
    GURL resolved(*custom_url);
    if (resolved.is_valid() && resolved.SchemeIsHTTPOrHTTPS()) {
      return resolved;
    }
  }
  if (trimmed.find(' ') == std::string::npos &&
      (trimmed.find('.') != std::string::npos ||
       base::StartsWith(trimmed, "localhost",
                        base::CompareCase::INSENSITIVE_ASCII))) {
    const bool is_local =
        base::StartsWith(trimmed, "localhost",
                         base::CompareCase::INSENSITIVE_ASCII) ||
        base::StartsWith(trimmed, "127.0.0.1",
                         base::CompareCase::INSENSITIVE_ASCII);
    return GURL((is_local ? "http://" : "https://") + trimmed);
  }
  std::string engine = "google";
  if (profile && profile->GetPrefs()) {
    engine = profile->GetPrefs()->GetString(kPrefSearchEngine);
  }
  std::string q = base::EscapeQueryParamValue(trimmed, /*use_plus=*/true);
  if (engine == "duckduckgo") {
    return GURL("https://duckduckgo.com/?q=" + q);
  }
  if (engine == "kagi") {
    return GURL("https://kagi.com/search?q=" + q);
  }
  if (engine == "brave") {
    return GURL("https://search.brave.com/search?q=" + q);
  }
  if (engine == "startpage") {
    return GURL("https://www.startpage.com/do/search?q=" + q);
  }
  return GURL("https://www.google.com/search?q=" + q);
}

std::string CleanTrackingUrl(const GURL &url) {
  if (!url.is_valid() || !url.has_query() || !url.SchemeIsHTTPOrHTTPS()) {
    return url.spec();
  }
  const std::string &spec = url.spec();
  ass_perf::ScopedRustBytes cleaned;
  if (!ass_perf_clean_url(spec.data(), spec.size(), cleaned.out_ptr(),
                          cleaned.out_len()) ||
      cleaned.empty()) {
    return spec;
  }
  return std::string(cleaned.as_string_view());
}

std::optional<std::string> ResolveBangWithRust(std::string_view query) {
  if (query.empty()) {
    return std::nullopt;
  }
  ass_perf::ScopedRustBytes url_bytes;
  if (!ass_perf_resolve_bang(query.data(), query.size(), url_bytes.out_ptr(),
                             url_bytes.out_len()) ||
      url_bytes.empty()) {
    return std::nullopt;
  }
  return std::string(url_bytes.as_string_view());
}

std::vector<AssRankedSearchItem>
RankSearchCandidatesWithRust(std::string_view query,
                             const std::vector<AssSearchCandidate> &candidates,
                             std::string_view active_space, size_t limit) {
  std::vector<AssRankedSearchItem> out;
  if (candidates.empty() || limit == 0) {
    return out;
  }

  base::ListValue cand_list;
  cand_list.reserve(candidates.size());
  std::unordered_map<std::string_view, size_t> id_to_idx;
  id_to_idx.reserve(candidates.size());

  for (size_t i = 0; i < candidates.size(); ++i) {
    const auto &c = candidates[i];
    if (c.id.empty()) {
      continue;
    }
    id_to_idx.emplace(c.id, i);
    base::DictValue item;
    item.Set("id", c.id);
    item.Set("kind", c.kind);
    item.Set("title", c.title);
    item.Set("url", c.url);
    if (!c.space_id.empty()) {
      item.Set("space_id", c.space_id);
    }
    if (c.pinned) {
      item.Set("pinned", true);
    }
    if (c.active) {
      item.Set("active", true);
    }
    if (c.age_secs.has_value()) {
      item.Set("age_secs",
               static_cast<int>(std::min<uint64_t>(
                   *c.age_secs,
                   static_cast<uint64_t>(std::numeric_limits<int>::max()))));
    }
    if (c.visit_count > 0) {
      item.Set("visit_count",
               static_cast<int>(std::min<uint32_t>(
                   c.visit_count,
                   static_cast<uint32_t>(std::numeric_limits<int>::max()))));
    }
    cand_list.Append(std::move(item));
  }

  std::string cands_json;
  if (!base::JSONWriter::Write(cand_list, &cands_json)) {
    return out;
  }

  ass_perf::ScopedRustBytes ranked_json;
  const int32_t rc = ass_perf_search_rank(
      query.data(), query.size(), cands_json.data(), cands_json.size(),
      active_space.data(), active_space.size(), limit, ranked_json.out_ptr(),
      ranked_json.out_len());
  if (rc != 0 || ranked_json.empty()) {
    return out;
  }

  std::optional<base::Value> parsed = base::JSONReader::Read(
      ranked_json.as_string_view(), base::JSON_PARSE_RFC);
  const base::ListValue *ranked_list = parsed ? parsed->GetIfList() : nullptr;
  if (!ranked_list) {
    return out;
  }

  out.reserve(ranked_list->size());
  for (const base::Value &entry : *ranked_list) {
    const base::DictValue *dict = entry.GetIfDict();
    const std::string *id = dict ? dict->FindString("id") : nullptr;
    if (!id) {
      continue;
    }
    auto it = id_to_idx.find(*id);
    if (it == id_to_idx.end()) {
      continue;
    }
    AssRankedSearchItem item;
    item.candidate = candidates[it->second];
    item.score = dict->FindDouble("score").value_or(0.0);
    if (const base::ListValue *ranges = dict->FindList("match_ranges")) {
      for (const base::Value &r : *ranges) {
        const base::ListValue *pair = r.GetIfList();
        if (pair && pair->size() == 2 && (*pair)[0].is_int() &&
            (*pair)[1].is_int()) {
          item.match_ranges.emplace_back((*pair)[0].GetInt(),
                                         (*pair)[1].GetInt());
        }
      }
    }
    out.push_back(std::move(item));
  }
  return out;
}

void GatherSearchCandidatesFromBrowser(
    BrowserWindowInterface *browser, Profile *profile, bool include_all_spaces,
    std::string_view active_space,
    std::vector<AssSearchCandidate> *out_candidates) {
  if (!out_candidates) {
    return;
  }
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const bool is_private = profile && profile->IsOffTheRecord();
  const bool allow_open_tabs =
      !prefs || !prefs->FindPreference(kPrefOmniboxOpenTabs) ||
      prefs->GetBoolean(kPrefOmniboxOpenTabs);
  const bool allow_bookmarks =
      !prefs || !prefs->FindPreference(kPrefOmniboxBookmarks) ||
      prefs->GetBoolean(kPrefOmniboxBookmarks);
  const base::Time now = base::Time::Now();

  std::set<std::string> awake_pin_ids;
  if (allow_open_tabs && browser && browser->GetTabStripModel()) {
    TabStripModel *model = browser->GetTabStripModel();
    const int active_index = model->active_index();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const bool is_pinned = model->IsTabPinned(i);
      const GURL &u = wc->GetVisibleURL();
      if (!is_pinned && IsAssBlankStartUrl(u)) {
        continue;
      }
      const std::string tab_space =
          is_private ? "private" : GetOrAssignTabSpace(wc, active_space);
      if (!include_all_spaces && !is_private && tab_space != active_space) {
        continue;
      }
      if (is_pinned) {
        std::string pid = GetTabPinId(wc);
        if (!pid.empty()) {
          awake_pin_ids.insert(std::move(pid));
        }
      }
      AssSearchCandidate c;
      c.id = "tab:" + base::NumberToString(i);
      c.kind = "tab";
      c.tab_index = i;
      c.pinned = is_pinned;
      c.active = (i == active_index);
      c.space_id = tab_space;
      std::string title =
          SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
      if (title.empty()) {
        title = u.has_host() ? SanitizeChromeText(u.host(), 120) : "New tab";
      }
      c.title = std::move(title);
      c.url = u.is_valid() ? u.spec() : std::string();
      c.host = u.has_host() ? std::string(u.host()) : std::string();
      out_candidates->push_back(std::move(c));
    }
  }

  if (allow_open_tabs && !is_private && prefs) {
    for (const base::Value &entry : LoadPinnedItems(prefs)) {
      const base::DictValue *d = entry.GetIfDict();
      const std::string *pin_id = d ? d->FindString("id") : nullptr;
      const std::string *raw_url = d ? d->FindString("url") : nullptr;
      if (!pin_id || pin_id->empty() || !raw_url ||
          awake_pin_ids.contains(*pin_id)) {
        continue;
      }
      const std::string *raw_space = d->FindString("spaceId");
      const std::string pin_space =
          NormalizeSpaceId(raw_space ? *raw_space : "personal");
      if (!include_all_spaces && pin_space != active_space) {
        continue;
      }
      GURL parsed(*raw_url);
      if (!parsed.is_valid()) {
        continue;
      }
      const std::string *raw_title = d->FindString("title");
      AssSearchCandidate c;
      c.id = "pin:" + *pin_id;
      c.kind = "dormant_pin";
      c.pinned = true;
      c.space_id = pin_space;
      c.url = parsed.spec();
      c.host = parsed.has_host() ? std::string(parsed.host()) : std::string();
      c.title = (raw_title && !raw_title->empty())
                    ? SanitizeChromeText(*raw_title, 120)
                    : c.host;
      out_candidates->push_back(std::move(c));
    }
  }

  if (allow_bookmarks && profile) {
    const std::string active_profile_id =
        (!profile->IsOffTheRecord() && profile->GetPrefs())
            ? ResolveActiveSpaceProfileId(profile->GetPrefs())
            : "personal";
    if (bookmarks::BookmarkModel *bm =
            BookmarkModelFactory::GetForBrowserContext(profile);
        bm && bm->loaded()) {
      constexpr size_t kMaxBookmarkScan = 20000;
      std::vector<const bookmarks::BookmarkNode *> stack;
      stack.push_back(bm->root_node());
      size_t bm_idx = 0;
      while (!stack.empty() && bm_idx < kMaxBookmarkScan) {
        const bookmarks::BookmarkNode *node = stack.back();
        stack.pop_back();
        if (!node) {
          continue;
        }
        if (node->is_url() && node->url().is_valid() &&
            node->url().SchemeIsHTTPOrHTTPS()) {
          if (!profile->IsOffTheRecord() &&
              !IsBookmarkVisibleInProfile(node, active_profile_id)) {
            continue;
          }
          AssSearchCandidate c;
          c.id = "bm:" + base::NumberToString(bm_idx++);
          c.kind = "bookmark";
          c.title =
              SanitizeChromeText(base::UTF16ToUTF8(node->GetTitle()), 120);
          c.url = node->url().spec();
          c.host = std::string(node->url().host());
          if (!node->date_added().is_null() && now >= node->date_added()) {
            c.age_secs =
                static_cast<uint64_t>((now - node->date_added()).InSeconds());
          }
          out_candidates->push_back(std::move(c));
          continue;
        }
        for (size_t k = node->children().size(); k > 0; --k) {
          stack.push_back(node->children()[k - 1].get());
        }
      }
    }
  }
}

base::DictValue
BuildRankedQueryPayload(std::string_view query, std::string_view active_space,
                        std::vector<AssSearchCandidate> candidates,
                        const history::QueryResults *history_results,
                        size_t max_bookmarks, size_t max_history,
                        size_t max_tabs,
                        const ProfileHistoryFilter *history_filter) {
  const base::Time now = base::Time::Now();
  if (history_results) {
    size_t hist_idx = 0;
    for (const auto &row : *history_results) {
      if (!row.url().is_valid() || row.url().SchemeIs("chrome") ||
          row.url().SchemeIs(kAssScheme)) {
        continue;
      }
      if (history_filter && !history_filter->Allows(row.url())) {
        continue;
      }
      AssSearchCandidate c;
      c.id = "hist:" + base::NumberToString(hist_idx++);
      c.kind = "history";
      c.title = SanitizeChromeText(base::UTF16ToUTF8(row.title()), 120);
      c.url = row.url().spec();
      c.host = std::string(row.url().host());
      if (c.title.empty()) {
        c.title = c.host;
      }
      if (!row.visit_time().is_null() && now >= row.visit_time()) {
        c.age_secs =
            static_cast<uint64_t>((now - row.visit_time()).InSeconds());
      }
      if (row.visit_count() > 0) {
        c.visit_count = static_cast<uint32_t>(row.visit_count());
      }
      candidates.push_back(std::move(c));
    }
  }

  const size_t total_limit =
      std::max<size_t>(32, max_bookmarks + max_history + max_tabs + 8);
  std::vector<AssRankedSearchItem> ranked = RankSearchCandidatesWithRust(
      query, candidates, active_space, total_limit);

  base::ListValue tab_list;
  base::ListValue bm_list;
  base::ListValue hist_list;
  base::ListValue unified_list;
  std::set<std::string> seen_urls;

  auto to_range_list = [](const std::vector<std::pair<int, int>> &ranges) {
    base::ListValue list;
    for (const auto &[a, b] : ranges) {
      base::ListValue pair;
      pair.Append(a);
      pair.Append(b);
      list.Append(std::move(pair));
    }
    return list;
  };

  for (const auto &item : ranked) {
    const auto &c = item.candidate;
    base::DictValue unified;
    unified.Set("id", c.id);
    unified.Set("kind", c.kind);
    unified.Set("title", c.title);
    unified.Set("url", c.url);
    unified.Set("host", c.host);
    unified.Set("score", item.score);
    unified.Set("matchRanges", to_range_list(item.match_ranges));
    if (!c.space_id.empty()) {
      unified.Set("spaceId", c.space_id);
    }
    if (c.tab_index >= 0) {
      unified.Set("index", c.tab_index);
    }
    if (unified_list.size() < 24) {
      unified_list.Append(unified.Clone());
    }

    if (c.kind == "tab" && c.tab_index >= 0) {
      if (!c.url.empty()) {
        seen_urls.insert(c.url);
      }
      if (tab_list.size() < max_tabs) {
        base::DictValue tab;
        tab.Set("index", c.tab_index);
        tab.Set("title", c.title);
        tab.Set("url", c.url);
        tab.Set("host", c.host);
        tab.Set("spaceId", c.space_id);
        tab.Set("score", item.score);
        tab.Set("matchRanges", to_range_list(item.match_ranges));
        tab_list.Append(std::move(tab));
      }
      continue;
    }

    if (c.url.empty() || !seen_urls.insert(c.url).second) {
      continue;
    }

    if (c.kind == "bookmark" && bm_list.size() < max_bookmarks) {
      base::DictValue bm;
      bm.Set("title", c.title.empty() ? c.host : c.title);
      bm.Set("url", c.url);
      bm.Set("host", c.host);
      bm.Set("score", item.score);
      bm.Set("matchRanges", to_range_list(item.match_ranges));
      bm_list.Append(std::move(bm));
    } else if (c.kind == "history" && hist_list.size() < max_history) {
      base::DictValue h;
      h.Set("title", c.title.empty() ? c.host : c.title);
      h.Set("url", c.url);
      h.Set("host", c.host);
      h.Set("score", item.score);
      h.Set("matchRanges", to_range_list(item.match_ranges));
      hist_list.Append(std::move(h));
    }
  }

  base::DictValue out;
  out.Set("openTabs", std::move(tab_list));
  out.Set("bookmarks", std::move(bm_list));
  out.Set("history", std::move(hist_list));
  out.Set("results", std::move(unified_list));
  if (std::optional<std::string> bang_url = ResolveBangWithRust(query)) {
    base::DictValue bang;
    bang.Set("url", *bang_url);
    bang.Set("query", std::string(query));
    out.Set("bang", std::move(bang));
  } else if (std::optional<std::string> custom_url =
                 ResolveCustomSearchEngineUrl(query, nullptr)) {
    base::DictValue bang;
    bang.Set("url", *custom_url);
    bang.Set("query", std::string(query));
    out.Set("bang", std::move(bang));
  }
  return out;
}

std::string EncodeFaviconDataUrl(content::WebContents *wc, bool *out_hi_res) {
  if (out_hi_res) {
    *out_hi_res = false;
  }
  if (!wc) {
    return std::string();
  }
  auto *driver = favicon::ContentFaviconDriver::FromWebContents(wc);
  if (!driver || !driver->FaviconIsValid()) {
    return std::string();
  }
  gfx::Image img = driver->GetFavicon();
  if (img.IsEmpty()) {
    return std::string();
  }

  // Realize the 2x representation explicitly (ImageSkia lazily generates 2x
  // reps only when requested) and pick the sharpest representation up to 128px.
  SkBitmap best_bmp;
  int best_width = 0;
  const gfx::ImageSkia skia = img.AsImageSkia();
  const gfx::ImageSkiaRep rep2x = skia.GetRepresentation(2.0f);
  if (!rep2x.is_null()) {
    const SkBitmap &candidate = rep2x.GetBitmap();
    if (!candidate.empty() && !candidate.isNull() && candidate.width() <= 128 &&
        candidate.height() <= 128) {
      best_bmp = candidate;
      best_width = candidate.width();
    }
  }
  for (const gfx::ImageSkiaRep &rep : skia.image_reps()) {
    const SkBitmap &candidate = rep.GetBitmap();
    if (!candidate.empty() && !candidate.isNull() &&
        candidate.width() > best_width && candidate.width() <= 128 &&
        candidate.height() <= 128) {
      best_bmp = candidate;
      best_width = candidate.width();
    }
  }
  if (best_bmp.empty() || best_bmp.isNull()) {
    best_bmp = img.AsBitmap();
    best_width = best_bmp.width();
  }
  if (best_bmp.empty() || best_bmp.isNull() || best_bmp.width() > 128 ||
      best_bmp.height() > 128) {
    return std::string();
  }
  if (out_hi_res) {
    *out_hi_res = (best_width >= 32);
  }
  static base::NoDestructor<std::unordered_map<uint64_t, std::string>> cache;
  const uint64_t key =
      (static_cast<uint64_t>(best_bmp.getGenerationID()) << 16) |
      (static_cast<uint64_t>(best_bmp.width() & 0xff) << 8) |
      static_cast<uint64_t>(best_bmp.height() & 0xff);
  if (auto it = cache->find(key); it != cache->end()) {
    return it->second;
  }
  std::optional<std::vector<uint8_t>> png = gfx::PNGCodec::EncodeBGRASkBitmap(
      best_bmp, /*discard_transparency=*/false);
  if (!png || png->empty()) {
    return std::string();
  }
  std::string encoded = "data:image/png;base64," + base::Base64Encode(*png);
  if (cache->size() >= 256) {
    cache->clear();
  }
  cache->emplace(key, encoded);
  return encoded;
}

std::string BuildFavicon2Url(const Profile *profile, const GURL &page_url) {
  if (!profile || profile->IsOffTheRecord() || !page_url.is_valid() ||
      !page_url.SchemeIsHTTPOrHTTPS()) {
    return std::string();
  }
  return "chrome://favicon2/?size=32&scaleFactor=2x&allowGoogleServerFallback=0"
         "&forceEmptyDefaultFavicon=1&pageUrl=" +
         base::EscapeQueryParamValue(page_url.spec(), /*use_plus=*/false);
}

BrowserWindowInterface *
ResolveOwningBrowserForWebContents(Profile *profile, content::WebContents *wc) {
  if (wc) {
    if (auto *binding = static_cast<ChromeBindingUserData *>(
            wc->GetUserData(kChromeBindingUserDataKey));
        binding && binding->browser) {
      return binding->browser;
    }
  }
  if (profile) {
    if (auto *collection = ProfileBrowserCollection::GetForProfile(profile)) {
      if (wc) {
        if (BrowserWindowInterface *b = collection->FindBrowserWithTab(wc)) {
          return b;
        }
      }
      if (BrowserWindowInterface *active = collection->GetLastActiveBrowser()) {
        return active;
      }
    }
  }
  return nullptr;
}

void DismissModalIfBound(content::WebContents *wc) {
  if (!wc) {
    return;
  }
  if (auto *binding = static_cast<ChromeBindingUserData *>(
          wc->GetUserData(kChromeBindingUserDataKey));
      binding && binding->close_modal_cb) {
    binding->close_modal_cb.Run();
  }
}

base::ListValue ReadAgentAuditTail(const Profile *profile) {
  base::ListValue entries;
  if (!profile) {
    return entries;
  }
  base::FilePath log_path =
      profile->GetPath().AppendASCII(ass_agent::kAgentAuditLogFileName);
  int fd = open(log_path.value().c_str(),
                O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return entries;
  }
  base::ScopedFD scoped_fd(fd);
  struct stat st{};
  if (fstat(scoped_fd.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_size <= 0) {
    return entries;
  }

  const off_t file_size = st.st_size;
  off_t cursor_end = file_size;
  size_t total_scanned = 0;
  bool saw_oversized_line = false;
  std::vector<base::DictValue> newest_first;

  while (cursor_end > 0 && newest_first.size() < kMaxAuditEntries &&
         total_scanned < kMaxAuditScanBytes) {
    const size_t chunk_len = static_cast<size_t>(
        std::min<off_t>(cursor_end, static_cast<off_t>(kMaxAuditReadBytes)));
    const off_t chunk_start = cursor_end - static_cast<off_t>(chunk_len);
    std::string buffer(chunk_len, '\0');
    ssize_t nread =
        pread(scoped_fd.get(), buffer.data(), buffer.size(), chunk_start);
    if (nread <= 0) {
      break;
    }
    buffer.resize(static_cast<size_t>(nread));
    total_scanned += buffer.size();

    std::vector<std::string_view> lines = base::SplitStringPiece(
        buffer, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
    const size_t start_idx = (chunk_start > 0 && !lines.empty()) ? 1 : 0;
    size_t parsed_in_chunk = 0;
    for (size_t i = lines.size(); i > start_idx; --i) {
      if (auto parsed = ParseAuditLine(lines[i - 1])) {
        newest_first.push_back(std::move(*parsed));
        ++parsed_in_chunk;
        if (newest_first.size() >= kMaxAuditEntries) {
          break;
        }
      }
    }
    if (chunk_start > 0 && parsed_in_chunk == 0) {
      saw_oversized_line = true;
    }
    if (chunk_start == 0) {
      break;
    }
    const size_t first_nl = buffer.find('\n');
    if (first_nl != std::string::npos) {
      cursor_end = chunk_start + static_cast<off_t>(first_nl);
    } else {
      cursor_end = chunk_start;
    }
  }

  if (saw_oversized_line) {
    base::DictValue notice;
    notice.Set("time", std::string());
    notice.Set("tool", "audit");
    notice.Set("address", "[oversized audit entry truncated]");
    notice.Set("outcome", "truncated");
    entries.Append(std::move(notice));
  }
  for (auto &item : newest_first) {
    if (entries.size() >= kMaxAuditEntries) {
      break;
    }
    entries.Append(std::move(item));
  }
  return entries;
}

base::DictValue DetectInstalledBrowsers() {
  base::DictValue out;
  const char *home_env = std::getenv("CFFIXED_USER_HOME");
  if (!home_env || !*home_env) {
    home_env = std::getenv("HOME");
  }
  base::FilePath home = home_env ? base::FilePath(home_env) : base::FilePath();
  base::FilePath app_sup =
      home.AppendASCII("Library").AppendASCII("Application Support");
  struct Candidate {
    const char *id;
    const char *app_bundle_a;
    const char *app_bundle_b;
    const char *profile_rel;
  };
  static constexpr Candidate kCandidates[] = {
      {"chrome", "/Applications/Google Chrome.app", nullptr, "Google/Chrome"},
      {"safari", "/Applications/Safari.app", nullptr, "../Safari"},
      {"dia", "/Applications/Dia.app", nullptr, "Dia"},
      {"arc", "/Applications/Arc.app", nullptr, "Arc"},
      {"zen", "/Applications/Zen.app", "/Applications/Zen Browser.app", "zen"},
      {"brave", "/Applications/Brave Browser.app", nullptr,
       "BraveSoftware/Brave-Browser"},
      {"edge", "/Applications/Microsoft Edge.app", nullptr, "Microsoft Edge"},
  };
  for (const auto &c : kCandidates) {
    bool has_app = base::PathExists(base::FilePath(c.app_bundle_a));
    if (!has_app && c.app_bundle_b) {
      has_app = base::PathExists(base::FilePath(c.app_bundle_b));
    }
    const bool has_prof =
        !home.empty() && base::PathExists(app_sup.AppendASCII(c.profile_rel));
    out.Set(c.id, has_app || has_prof);
  }
  const bool has_html =
      !home.empty() &&
      (base::PathExists(
           home.AppendASCII("Downloads").AppendASCII("Bookmarks.html")) ||
       base::PathExists(
           home.AppendASCII("Desktop").AppendASCII("Bookmarks.html")));
  const bool has_safari_html =
      !home.empty() &&
      (base::PathExists(home.AppendASCII("Downloads")
                            .AppendASCII("Safari Bookmarks.html")) ||
       has_html);
  out.Set("html", has_html);
  out.Set("safari_html", has_safari_html);
  return out;
}

base::DictValue BuildSettingsSnapshot(Profile *profile) {
  base::DictValue out;
  out.Set("theme", AssThemeConfig::FromProfile(profile).ToDict());

  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;

  std::string startup =
      prefs ? prefs->GetString(kPrefGeneralStartup) : "restore";
  if (!IsSupportedStartupBehavior(startup)) {
    startup = "restore";
  }
  out.Set("startup_behavior", startup);
  out.Set("copy_clean_url",
          prefs ? prefs->GetBoolean(kPrefGeneralCopyCleanUrl) : true);
  out.Set("copy_markdown",
          prefs ? prefs->GetBoolean(kPrefGeneralCopyMarkdown) : true);
  std::string reader_font =
      prefs ? prefs->GetString(kPrefGeneralReaderFont) : "serif";
  if (!IsSupportedReaderFont(reader_font)) {
    reader_font = "serif";
  }
  out.Set("reader_font", reader_font);
  out.Set("reader_auto_clean",
          prefs ? prefs->GetBoolean(kPrefGeneralReaderAutoClean) : false);
  out.Set("download_drag_autoclear",
          prefs ? prefs->GetBoolean(kPrefGeneralDownloadDragAutoclear) : true);

  std::string tab_layout =
      prefs ? prefs->GetString(kPrefTabsLayout) : "sidebar";
  if (!IsSupportedTabLayout(tab_layout)) {
    tab_layout = "sidebar";
  }
  out.Set("tab_layout", tab_layout);
  out.Set("compact_hover",
          prefs ? prefs->GetBoolean(kPrefTabsCompactHover) : false);
  int sidebar_width = prefs ? prefs->GetInteger(kPrefTabsSidebarWidth) : 260;
  out.Set("sidebar_width", std::clamp(sidebar_width, 200, 400));
  std::string sidebar_side =
      prefs ? prefs->GetString(kPrefTabsSidebarSide) : "left";
  if (!IsSupportedSidebarSide(sidebar_side)) {
    sidebar_side = "left";
  }
  out.Set("sidebar_side", sidebar_side);
  const std::string active_space =
      (prefs && profile && !profile->IsOffTheRecord())
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";
  const base::DictValue space_art = ResolveSpaceStartArt(prefs, active_space);
  const std::string *art_style_ptr = space_art.FindString("style");
  std::string art_style =
      (art_style_ptr && IsSupportedArtStyle(*art_style_ptr)) ? *art_style_ptr
                                                              : "mark";
  out.Set("art_style", art_style);
  const std::string *art_motion_ptr = space_art.FindString("motion");
  std::string art_motion =
      (art_motion_ptr && IsSupportedArtMotion(*art_motion_ptr))
          ? *art_motion_ptr
          : "gentle";
  out.Set("art_motion", art_motion);
  out.Set("start_show_clock",
          prefs ? prefs->GetBoolean(kPrefStartShowClock) : false);
  out.Set("start_show_shortcuts",
          prefs ? prefs->GetBoolean(kPrefStartShowShortcuts) : true);
  std::string auto_archive =
      prefs ? prefs->GetString(kPrefTabsAutoArchive) : "24h";
  if (auto_archive == "never") {
    auto_archive = "off";
  }
  if (!IsSupportedAutoArchive(auto_archive)) {
    auto_archive = "24h";
  }
  out.Set("auto_archive", auto_archive);
  out.Set("split_edge_drag",
          prefs ? prefs->GetBoolean(kPrefTabsSplitEdgeDrag) : true);
  out.Set("duplicate_shield",
          prefs ? prefs->GetBoolean(kPrefTabsDuplicateShield) : true);
  const double swipe_sens =
      prefs && prefs->FindPreference(kPrefTabsSwipeSensitivity)
          ? std::clamp(prefs->GetDouble(kPrefTabsSwipeSensitivity), 0.45, 1.50)
          : 0.72;
  out.Set("swipe_sensitivity", swipe_sens);

  std::string shield_level =
      prefs ? prefs->GetString(kPrefPrivacyShieldLevel) : "standard";
  if (!IsSupportedShieldLevel(shield_level)) {
    shield_level = "standard";
  }
  out.Set("shield_level", shield_level);
  out.Set("strip_tracking_params",
          prefs ? prefs->GetBoolean(kPrefPrivacyStripTracking) : true);
  out.Set("private_strict_shield",
          prefs ? prefs->GetBoolean(kPrefPrivacyPrivateStrict) : true);
  out.Set("shield_rule_count", static_cast<int>(ass_perf_shield_rule_count()));
  const AssShieldProfileStats *shield_stats =
      AssShieldProfileStats::FromProfile(profile);
  out.Set("shield_blocked_total",
          shield_stats ? shield_stats->total_blocked() : 0);

  out.Set("strict_pq_mode",
          prefs ? prefs->GetBoolean(kPrefPrivacyStrictPqMode) : false);
  base::ListValue pq_allowlist;
  if (prefs) {
    for (const base::Value& entry :
         prefs->GetList(kPrefPrivacyStrictPqAllowlist)) {
      if (entry.is_string()) {
        std::string host = NormalizeStrictPqHost(entry.GetString());
        if (!host.empty()) {
          pq_allowlist.Append(std::move(host));
        }
      }
    }
  }
  out.Set("strict_pq_allowlist", std::move(pq_allowlist));
  out.Set("pq_cnsa2_enabled",
          prefs ? prefs->GetBoolean(kPrefPrivacyCnsa2Enabled) : false);

  const PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  std::string secure_dns_mode =
      local_state ? local_state->GetString(prefs::kDnsOverHttpsMode)
                  : "automatic";
  if (!IsSupportedSecureDnsMode(secure_dns_mode)) {
    secure_dns_mode = "automatic";
  }
  out.Set("secure_dns_mode", secure_dns_mode);
  out.Set("secure_dns_templates",
          local_state ? local_state->GetString(prefs::kDnsOverHttpsTemplates)
                      : "");
  out.Set("ech_enabled",
          local_state
              ? local_state->GetBoolean(prefs::kEncryptedClientHelloEnabled)
              : true);

  std::string sleep_policy =
      prefs ? prefs->GetString(kPrefPerfSleepPolicy) : "balanced";
  if (!IsSupportedSleepPolicy(sleep_policy)) {
    sleep_policy = "balanced";
  }
  out.Set("sleep_policy", sleep_policy);
  out.Set("ram_inspector",
          prefs ? prefs->GetBoolean(kPrefPerfRamInspector) : true);

  ass_agent::AssAgentService *agent_service =
      profile ? ass_agent::AssAgentServiceFactory::GetForProfile(profile)
              : nullptr;
  out.Set("agent_enabled", agent_service ? agent_service->IsEnabled() : false);
  std::string agent_scope =
      prefs ? prefs->GetString(kPrefAgentScope) : "this_tab";
  if (!IsSupportedAgentScope(agent_scope)) {
    agent_scope = "this_tab";
  }
  out.Set("agent_scope", agent_scope);

  base::ListValue conns;
  if (agent_service) {
    for (const auto &c : agent_service->ListConnections()) {
      base::DictValue item;
      item.Set("agent_id", base::NumberToString(c.agent_id));
      item.Set("client_name", c.client_name);
      item.Set("peer_program", c.peer_program);
      item.Set("peer_pid", c.peer_pid);
      item.Set("approved", c.approved);
      item.Set("pending_approval", c.pending_approval);
      item.Set("paused", c.paused);
      base::DictValue caps;
      caps.Set("spaces", c.capabilities.spaces);
      caps.Set("knowledge", c.capabilities.knowledge);
      caps.Set("handoff", c.capabilities.handoff);
      caps.Set("domain_allowlist", c.capabilities.domain_allowlist);
      item.Set("capabilities", std::move(caps));
      conns.Append(std::move(item));
    }
  }
  out.Set("connections", std::move(conns));
  out.Set("audit_log", ReadAgentAuditTail(profile));

  out.Set("sync_server_url",
          prefs ? prefs->GetString(kPrefSyncServerUrl) : std::string());
  std::string device_name =
      prefs ? prefs->GetString(kPrefSyncDeviceName) : "macbook-pro";
  out.Set("sync_device_name",
          device_name.empty() ? "macbook-pro" : device_name);
  for (auto [k, v] : GetSyncStatusDict(profile)) {
    out.Set(k, std::move(v));
  }
  for (auto [k, v] : GetUpdaterStatusDict(profile)) {
    out.Set(k, std::move(v));
  }

  std::string search_engine =
      prefs ? prefs->GetString(kPrefSearchEngine) : "google";
  if (!IsSupportedSearchEngine(search_engine)) {
    search_engine = "google";
  }
  out.Set("search_engine", search_engine);
  out.Set("shortcut_sidebar",
          prefs ? prefs->GetBoolean(kPrefShortcutSidebar) : true);
  out.Set("shortcut_command_bar",
          prefs ? prefs->GetBoolean(kPrefShortcutCommandBar) : true);
  out.Set("peek_enabled", prefs ? prefs->GetBoolean(kPrefPeekEnabled) : true);
  std::string peek_trigger =
      prefs ? prefs->GetString(kPrefPeekTrigger) : "alt_click";
  if (!IsSupportedPeekTrigger(peek_trigger)) {
    peek_trigger = "alt_click";
  }
  out.Set("peek_trigger", peek_trigger);
  out.Set("welcome_completed",
          prefs ? prefs->GetBoolean(kPrefWelcomeCompleted) : false);

  std::string def_state = "unknown";
  switch (shell_integration::GetDefaultBrowser()) {
    case shell_integration::IS_DEFAULT:
      def_state = "default";
      break;
    case shell_integration::NOT_DEFAULT:
    case shell_integration::OTHER_MODE_IS_DEFAULT:
      def_state = "not_default";
      break;
    default:
      def_state = "unknown";
      break;
  }
  out.Set("default_browser_state", def_state);

  out.Set("confirm_before_quit",
          local_state && local_state->FindPreference(prefs::kConfirmToQuitEnabled)
              ? local_state->GetBoolean(prefs::kConfirmToQuitEnabled)
              : false);
  out.Set("hardware_acceleration",
          local_state &&
                  local_state->FindPreference(
                      prefs::kHardwareAccelerationModeEnabled)
              ? local_state->GetBoolean(prefs::kHardwareAccelerationModeEnabled)
              : true);
  out.Set("tab_close_mru",
          prefs ? prefs->GetBoolean(kPrefTabsCloseMru) : true);
  out.Set("ctrl_tab_mru",
          prefs ? prefs->GetBoolean(kPrefTabsCtrlTabMru) : true);
  out.Set("pinned_reset_on_close",
          prefs ? prefs->GetBoolean(kPrefTabsPinnedResetOnClose) : false);
  out.Set("open_links_next_to_active",
          prefs ? prefs->GetBoolean(kPrefTabsOpenNextToActive) : true);
  out.Set("pip_auto",
          prefs ? prefs->GetBoolean(kPrefBrowsingPipAuto) : true);
  out.Set("smooth_scroll",
          prefs ? prefs->GetBoolean(kPrefBrowsingSmoothScroll) : true);
  out.Set("allow_mv2_extensions",
          prefs && prefs->FindPreference(kPrefExtensionsAllowMv2)
              ? prefs->GetBoolean(kPrefExtensionsAllowMv2)
              : false);
  out.Set("air_traffic_rules", LoadAirTrafficRules(prefs));
  out.Set("air_traffic_default_target",
          NormalizeAirTrafficDefaultTarget(
              prefs, prefs ? prefs->GetString(kPrefAirTrafficDefaultTarget)
                           : "little_ass"));
  {
    base::ListValue simple_spaces;
    for (const base::Value &entry : LoadSpacesList(prefs)) {
      const base::DictValue *sp = entry.GetIfDict();
      const std::string *sid = sp ? sp->FindString("id") : nullptr;
      if (!sid || sid->empty()) {
        continue;
      }
      base::DictValue item;
      item.Set("id", *sid);
      const std::string *name = sp->FindString("name");
      item.Set("name", (name && !name->empty()) ? *name : *sid);
      const std::string *icon = sp->FindString("icon");
      item.Set("icon", (icon && !icon->empty()) ? *icon : "circle");
      simple_spaces.Append(std::move(item));
    }
    out.Set("spaces", std::move(simple_spaces));
  }

  out.Set("search_suggestions",
          prefs ? prefs->GetBoolean(kPrefSearchSuggestions) : false);
  out.Set("search_suggestions_private",
          prefs ? prefs->GetBoolean(kPrefSearchSuggestionsPrivate) : false);
  out.Set("omnibox_history",
          prefs ? prefs->GetBoolean(kPrefOmniboxHistory) : true);
  out.Set("omnibox_bookmarks",
          prefs ? prefs->GetBoolean(kPrefOmniboxBookmarks) : true);
  out.Set("omnibox_open_tabs",
          prefs ? prefs->GetBoolean(kPrefOmniboxOpenTabs) : true);
  out.Set("omnibox_clipboard",
          prefs ? prefs->GetBoolean(kPrefOmniboxClipboard) : true);
  if (prefs && prefs->FindPreference(kPrefSearchCustomEngines) &&
      !prefs->GetList(kPrefSearchCustomEngines).empty()) {
    out.Set("custom_search_engines",
            SanitizeCustomSearchEngines(
                prefs->GetList(kPrefSearchCustomEngines)));
  } else {
    out.Set("custom_search_engines", BuildDefaultCustomSearchEngines());
  }

  std::string dl_dir = "~/Downloads";
  if (prefs && prefs->FindPreference(prefs::kDownloadDefaultDirectory)) {
    const std::string raw_dir =
        prefs->GetFilePath(prefs::kDownloadDefaultDirectory).AsUTF8Unsafe();
    if (!raw_dir.empty()) {
      dl_dir = raw_dir;
      if (const char *home = std::getenv("HOME"); home && home[0] != '\0') {
        const std::string home_str(home);
        if (dl_dir == home_str) {
          dl_dir = "~";
        } else if (base::StartsWith(dl_dir, home_str + "/")) {
          dl_dir = "~" + dl_dir.substr(home_str.size());
        }
      }
    }
  }
  out.Set("download_dir", dl_dir);
  out.Set("download_ask_where",
          prefs && prefs->FindPreference(prefs::kPromptForDownload)
              ? prefs->GetBoolean(prefs::kPromptForDownload)
              : false);
  out.Set("download_delete_private",
          prefs ? prefs->GetBoolean(kPrefDownloadsDeletePrivate) : true);
  bool pdf_open_externally = false;
  if (prefs && prefs->FindPreference("plugins.always_open_pdf_externally")) {
    pdf_open_externally = prefs->GetBoolean("plugins.always_open_pdf_externally");
  }
  out.Set("pdf_open_in_browser", !pdf_open_externally);

  std::string hist_mode =
      prefs ? prefs->GetString(kPrefPrivacyHistoryMode) : "remember";
  if (prefs &&
      prefs->FindPreference(prefs::kSavingBrowserHistoryDisabled) &&
      prefs->GetBoolean(prefs::kSavingBrowserHistoryDisabled)) {
    hist_mode = "never";
  }
  if (!IsSupportedHistoryMode(hist_mode)) {
    hist_mode = "remember";
  }
  out.Set("history_mode", hist_mode);
  out.Set("gpc_enabled", prefs ? prefs->GetBoolean(kPrefPrivacyGpc) : true);

  HostContentSettingsMap *hcsm =
      profile ? HostContentSettingsMapFactory::GetForProfile(profile) : nullptr;
  bool clear_cookies_on_close = false;
  base::DictValue perms;
  static constexpr const char *kPermKeys[] = {
      "location", "camera", "microphone", "notifications",
      "autoplay", "popups", "sound",      "clipboard",
      "usb",
  };
  if (hcsm) {
    clear_cookies_on_close =
        hcsm->GetDefaultContentSetting(ContentSettingsType::COOKIES, nullptr) ==
        CONTENT_SETTING_SESSION_ONLY;
    for (const char *k : kPermKeys) {
      if (auto t = PermissionContentSettingsTypeForKey(k)) {
        const ContentSetting s = hcsm->GetDefaultContentSetting(
            static_cast<ContentSettingsType>(*t), nullptr);
        perms.Set(k, PermissionSettingToString(static_cast<int>(s)));
      }
    }
  } else {
    for (const char *k : kPermKeys) {
      perms.Set(k, std::string(k) == "popups" ? "block" : "ask");
    }
  }
  out.Set("clear_cookies_on_close", clear_cookies_on_close);
  out.Set("permissions", std::move(perms));

  out.Set("pw_ask_save",
          prefs &&
                  prefs->FindPreference(
                      password_manager::prefs::kCredentialsEnableService)
              ? prefs->GetBoolean(
                    password_manager::prefs::kCredentialsEnableService)
              : true);
  out.Set("pw_auto_signin",
          prefs &&
                  prefs->FindPreference(
                      password_manager::prefs::kCredentialsEnableAutosignin)
              ? prefs->GetBoolean(
                    password_manager::prefs::kCredentialsEnableAutosignin)
              : true);
  out.Set("pw_leak_detection",
          prefs &&
                  prefs->FindPreference(
                      password_manager::prefs::kPasswordLeakDetectionEnabled)
              ? prefs->GetBoolean(
                    password_manager::prefs::kPasswordLeakDetectionEnabled)
              : true);
  out.Set("autofill_payments",
          prefs &&
                  prefs->FindPreference(
                      autofill::prefs::kAutofillCreditCardEnabled)
              ? prefs->GetBoolean(autofill::prefs::kAutofillCreditCardEnabled)
              : true);
  out.Set("autofill_addresses",
          prefs &&
                  prefs->FindPreference(autofill::prefs::kAutofillProfileEnabled)
              ? prefs->GetBoolean(autofill::prefs::kAutofillProfileEnabled)
              : true);

  int default_zoom_pct = 100;
  if (profile) {
    if (content::HostZoomMap *zm =
            content::HostZoomMap::GetDefaultForBrowserContext(profile)) {
      const double factor =
          blink::ZoomLevelToZoomFactor(zm->GetDefaultZoomLevel());
      default_zoom_pct =
          std::clamp(static_cast<int>(std::lround(factor * 100.0)), 50, 200);
    }
  }
  out.Set("default_zoom", default_zoom_pct);
  out.Set("font_size",
          prefs && prefs->FindPreference(prefs::kWebKitDefaultFontSize)
              ? std::clamp(prefs->GetInteger(prefs::kWebKitDefaultFontSize), 10,
                           28)
              : 16);
  out.Set("font_standard",
          prefs && prefs->FindPreference(prefs::kWebKitStandardFontFamily)
              ? prefs->GetString(prefs::kWebKitStandardFontFamily)
              : "Times");
  out.Set("font_serif",
          prefs && prefs->FindPreference(prefs::kWebKitSerifFontFamily)
              ? prefs->GetString(prefs::kWebKitSerifFontFamily)
              : "Times");
  out.Set("font_sans",
          prefs && prefs->FindPreference(prefs::kWebKitSansSerifFontFamily)
              ? prefs->GetString(prefs::kWebKitSansSerifFontFamily)
              : "Helvetica");
  out.Set("font_mono",
          prefs && prefs->FindPreference(prefs::kWebKitFixedFontFamily)
              ? prefs->GetString(prefs::kWebKitFixedFontFamily)
              : "Courier");
  out.Set("caret_browsing",
          prefs && prefs->FindPreference(prefs::kCaretBrowsingEnabled)
              ? prefs->GetBoolean(prefs::kCaretBrowsingEnabled)
              : false);
  const std::string accept_langs_raw =
      prefs && prefs->FindPreference(language::prefs::kAcceptLanguages)
          ? prefs->GetString(language::prefs::kAcceptLanguages)
          : "en-US,en";
  base::ListValue accept_langs;
  for (const std::string &lang :
       base::SplitString(accept_langs_raw, ",", base::TRIM_WHITESPACE,
                         base::SPLIT_WANT_NONEMPTY)) {
    accept_langs.Append(lang);
  }
  out.Set("accept_languages", std::move(accept_langs));
  out.Set("spellcheck_enabled",
          prefs && prefs->FindPreference(spellcheck::prefs::kSpellCheckEnable)
              ? prefs->GetBoolean(spellcheck::prefs::kSpellCheckEnable)
              : true);

  base::DictValue custom_shortcuts;
  if (prefs && prefs->FindPreference(kPrefShortcutsOverrides)) {
    for (const auto [k, v] : prefs->GetDict(kPrefShortcutsOverrides)) {
      if (v.is_string() && !v.GetString().empty() && v.GetString().size() <= 32) {
        custom_shortcuts.Set(k, v.GetString());
      }
    }
  }
  out.Set("custom_shortcuts", std::move(custom_shortcuts));

  base::ListValue agent_spaces;
  if (prefs) {
    for (const base::Value& item : LoadSpacesList(prefs)) {
      if (!item.is_dict()) {
        continue;
      }
      const base::DictValue& d = item.GetDict();
      const std::string* id = d.FindString("id");
      if (!id || id->empty()) {
        continue;
      }
      const bool is_agent =
          *id == kAgentSpaceId || d.FindBool("isAgentSpace").value_or(false);
      base::DictValue entry;
      entry.Set("id", *id);
      entry.Set("name", d.FindString("name") ? *d.FindString("name") : *id);
      entry.Set("icon", d.FindString("icon") ? *d.FindString("icon") : "circle");
      entry.Set("isAgentSpace", is_agent);
      entry.Set("allowAgents",
                is_agent || d.FindBool("allowAgents").value_or(false));
      agent_spaces.Append(std::move(entry));
    }
  }
  out.Set("agent_spaces", std::move(agent_spaces));
  return out;
}

namespace {

struct LiveWebUIListenerEntry {
  uintptr_t profile_key = 0;
  StartBlendCallback blend_cb;
  base::RepeatingClosure start_prefs_cb;
  base::RepeatingClosure spaces_changed_cb;
  base::RepeatingClosure theme_changed_cb;
};

std::unordered_map<void *, LiveWebUIListenerEntry> &LiveListeners() {
  static base::NoDestructor<std::unordered_map<void *, LiveWebUIListenerEntry>>
      map;
  return *map;
}

base::RepeatingClosure &MacSpacesMenuRefreshCallback() {
  static base::NoDestructor<base::RepeatingClosure> cb;
  return *cb;
}

LittleAssCallback &LittleAssCallbackStorage() {
  static base::NoDestructor<LittleAssCallback> cb;
  return *cb;
}

} // namespace

bool IsValidStartPhotoDataUrl(std::string_view url) {
  static constexpr std::string_view kHeads[] = {
      "data:image/webp;base64,",
      "data:image/jpeg;base64,",
      "data:image/png;base64,",
  };
  if (url.size() > kMaxStartPhotoDataUrlChars) {
    return false;
  }
  std::string_view body;
  for (std::string_view head : kHeads) {
    if (url.starts_with(head)) {
      body = url.substr(head.size());
      break;
    }
  }
  if (body.empty() || body.size() % 4 != 0) {
    return false;
  }
  // Base64 alone, with its one or two padding characters at the end.
  size_t padding = 0;
  while (padding < 2 && body[body.size() - 1 - padding] == '=') {
    ++padding;
  }
  for (char ch : body.substr(0, body.size() - padding)) {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '+' || ch == '/';
    if (!ok) {
      return false;
    }
  }
  return true;
}

std::optional<base::DictValue>
SanitizeImageGridDict(const base::DictValue &raw) {
  std::optional<int> cols = raw.FindInt("cols");
  std::optional<int> rows = raw.FindInt("rows");
  const std::string *data = raw.FindString("data");
  if (!cols || !rows || !data || *cols < 16 || *cols > 240 || *rows < 10 ||
      *rows > 160) {
    return std::nullopt;
  }
  const size_t expected =
      static_cast<size_t>(*cols) * static_cast<size_t>(*rows);
  if (data->size() != expected) {
    return std::nullopt;
  }
  std::string lower;
  lower.reserve(expected);
  for (char ch : *data) {
    if (!base::IsHexDigit(ch)) {
      return std::nullopt;
    }
    lower.push_back(base::ToLowerASCII(ch));
  }
  base::DictValue clean;
  clean.Set("cols", *cols);
  clean.Set("rows", *rows);
  clean.Set("data", std::move(lower));
  // How the dots were made and are drawn (webui/dot-art.js). A grid without
  // them is drawn as before.
  if (const std::string *look = raw.FindString("look");
      look && (*look == "halftone" || *look == "stipple" || *look == "grid")) {
    clean.Set("look", *look);
  }
  if (std::optional<int> contrast = raw.FindInt("contrast");
      contrast && *contrast >= 0 && *contrast <= 100) {
    clean.Set("contrast", *contrast);
  }
  if (raw.FindBool("invert").value_or(false)) {
    clean.Set("invert", true);
  }
  if (raw.FindBool("cutout").value_or(false)) {
    clean.Set("cutout", true);
  }
  return clean;
}

base::DictValue SanitizeStartArtDict(const base::DictValue &raw) {
  base::DictValue out;
  const std::string *style = raw.FindString("style");
  std::string clean_style =
      (style && IsSupportedArtStyle(*style)) ? *style : "mark";
  const std::string *motion = raw.FindString("motion");
  std::string clean_motion =
      (motion && IsSupportedArtMotion(*motion)) ? *motion : "gentle";
  bool has_grid = false;
  if (const base::DictValue *ig = raw.FindDict("imageGrid")) {
    if (std::optional<base::DictValue> clean_ig = SanitizeImageGridDict(*ig)) {
      out.Set("imageGrid", std::move(*clean_ig));
      has_grid = true;
    }
  }
  const std::string *photo = raw.FindString("imageDataUrl");
  const bool has_photo = photo && IsValidStartPhotoDataUrl(*photo);
  if (has_photo) {
    out.Set("imageDataUrl", *photo);
  }
  // A picture style without its picture falls back: the photo to its dots,
  // the dots to the mark.
  if (clean_style == "custom-photo" && !has_photo) {
    clean_style = "custom-image";
  }
  if (clean_style == "custom-image" && !has_grid) {
    clean_style = "mark";
  }
  out.Set("style", std::move(clean_style));
  out.Set("motion", std::move(clean_motion));
  return out;
}

void RegisterLiveWebUIListener(void *token, Profile *profile,
                               StartBlendCallback blend_cb,
                               base::RepeatingClosure start_prefs_cb,
                               base::RepeatingClosure spaces_changed_cb,
                               base::RepeatingClosure theme_changed_cb) {
  if (!token || !profile) {
    return;
  }
  LiveListeners()[token] = LiveWebUIListenerEntry{
      reinterpret_cast<uintptr_t>(profile), std::move(blend_cb),
      std::move(start_prefs_cb), std::move(spaces_changed_cb),
      std::move(theme_changed_cb)};
}

void UnregisterLiveWebUIListener(void *token) { LiveListeners().erase(token); }

void NotifyStartBlend(Profile *profile, const base::DictValue &blend) {
  if (!profile) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(profile);
  std::vector<StartBlendCallback> targets;
  for (const auto &[_, entry] : LiveListeners()) {
    if (entry.profile_key == key && entry.blend_cb) {
      targets.push_back(entry.blend_cb);
    }
  }
  for (const auto &cb : targets) {
    cb.Run(blend);
  }
}

void NotifyStartPrefsChanged(Profile *profile) {
  if (!profile) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(profile);
  std::vector<base::RepeatingClosure> targets;
  for (const auto &[_, entry] : LiveListeners()) {
    if (entry.profile_key == key && entry.start_prefs_cb) {
      targets.push_back(entry.start_prefs_cb);
    }
  }
  for (const auto &cb : targets) {
    cb.Run();
  }
}

void NotifySpacesChanged(Profile *profile) {
  if (!profile) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(profile);
  std::vector<base::RepeatingClosure> targets;
  for (const auto &[_, entry] : LiveListeners()) {
    if (entry.profile_key == key && entry.spaces_changed_cb) {
      targets.push_back(entry.spaces_changed_cb);
    }
  }
  for (const auto &cb : targets) {
    cb.Run();
  }
}

void NotifyAssThemeChanged(Profile *profile) {
  if (!profile) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(profile);
  std::vector<base::RepeatingClosure> targets;
  for (const auto &[_, entry] : LiveListeners()) {
    if (entry.profile_key == key && entry.theme_changed_cb) {
      targets.push_back(entry.theme_changed_cb);
    }
  }
  for (const auto &cb : targets) {
    cb.Run();
  }
}

SkColor ResolveActiveSpacePageBackground(Profile *profile) {
  const bool sys_dark =
      ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
      ui::NativeTheme::PreferredColorScheme::kDark;
  SkColor ink = sys_dark ? SK_ColorWHITE : SK_ColorBLACK;
  SkColor ground = sys_dark ? SK_ColorBLACK : SK_ColorWHITE;
  if (profile) {
    const AssThemeConfig cfg = AssThemeConfig::FromProfile(profile);
    if (cfg.ink_hex && cfg.ground_hex) {
      if (auto pi = AssWebUIController::ParseHexColor(*cfg.ink_hex)) {
        ink = *pi;
      }
      if (auto pg = AssWebUIController::ParseHexColor(*cfg.ground_hex)) {
        ground = *pg;
      }
    }
  }
  const bool dark = SkColorGetR(ground) * 299 + SkColorGetG(ground) * 587 +
                        SkColorGetB(ground) * 114 <
                    128000;
  if (!dark) {
    return ground;
  }
  auto mix = [](uint8_t a, uint8_t b, double t) {
    return static_cast<uint8_t>(std::lround(a * t + b * (1.0 - t)));
  };
  return SkColorSetRGB(mix(SkColorGetR(ink), SkColorGetR(ground), 0.06),
                       mix(SkColorGetG(ink), SkColorGetG(ground), 0.06),
                       mix(SkColorGetB(ink), SkColorGetB(ground), 0.06));
}

void SetMacSpacesMenuRefreshCallback(base::RepeatingClosure cb) {
  MacSpacesMenuRefreshCallback() = std::move(cb);
}

void NotifyMacSpacesMenuChanged() {
  if (MacSpacesMenuRefreshCallback()) {
    MacSpacesMenuRefreshCallback().Run();
  }
}

void SetLittleAssCallback(LittleAssCallback cb) {
  LittleAssCallbackStorage() = std::move(cb);
}

void OpenLittleAssForProfile(Profile *profile, const GURL &url) {
  if (LittleAssCallbackStorage()) {
    LittleAssCallbackStorage().Run(profile, url);
  }
}

void ToggleTabAudioMuted(content::WebContents *wc) {
  if (!wc) {
    return;
  }
  const bool next_muted = !wc->IsAudioMuted();
  if (!next_muted) {
    // Clear any persistent site-wide ContentSettingsType::SOUND block so
    // SoundContentSettingObserver cannot immediately re-mute this tab on
    // navigation or across Spaces/restarts.
    if (Profile *profile =
            Profile::FromBrowserContext(wc->GetBrowserContext())) {
      auto clear_for_profile = [&](Profile *target_profile) {
        if (!target_profile) {
          return;
        }
        HostContentSettingsMap *hcsm =
            HostContentSettingsMapFactory::GetForProfile(target_profile);
        if (!hcsm) {
          return;
        }
        const GURL urls[] = {wc->GetLastCommittedURL(), wc->GetVisibleURL()};
        for (const GURL &u : urls) {
          if (!u.is_valid() || u.is_empty() ||
              u.SchemeIs(content::kChromeUIScheme)) {
            continue;
          }
          if (hcsm->GetContentSetting(u, u, ContentSettingsType::SOUND) ==
              CONTENT_SETTING_BLOCK) {
            hcsm->SetContentSettingDefaultScope(
                u, u, ContentSettingsType::SOUND, CONTENT_SETTING_DEFAULT);
            if (hcsm->GetContentSetting(u, u, ContentSettingsType::SOUND) ==
                CONTENT_SETTING_BLOCK) {
              hcsm->SetContentSettingDefaultScope(
                  u, u, ContentSettingsType::SOUND, CONTENT_SETTING_ALLOW);
            }
          }
        }
      };
      clear_for_profile(profile);
      if (profile->IsOffTheRecord() && profile->GetOriginalProfile() &&
          profile->GetOriginalProfile() != profile) {
        clear_for_profile(profile->GetOriginalProfile());
      }
    }
  }
  SetTabAudioMuted(wc, next_muted, TabMutedReason::kAudioIndicator,
                   std::string());
}

std::string DownloadDismissKey(const download::DownloadItem *item) {
  if (!item) {
    return std::string();
  }
  const std::string &guid = item->GetGuid();
  if (!guid.empty()) {
    return "guid:" + guid;
  }
  return "id:" + base::NumberToString(item->GetId()) + ":" +
         base::NumberToString(
             item->GetStartTime().InMillisecondsSinceUnixEpoch());
}

bool IsDownloadDismissed(const PrefService *prefs,
                         const download::DownloadItem *item) {
  if (!prefs || !item || !prefs->FindPreference(kPrefDismissedDownloads)) {
    return false;
  }
  const std::string key = DownloadDismissKey(item);
  if (key.empty()) {
    return false;
  }
  const std::string fallback =
      "id:" + base::NumberToString(item->GetId()) + ":" +
      base::NumberToString(item->GetStartTime().InMillisecondsSinceUnixEpoch());
  for (const base::Value &entry : prefs->GetList(kPrefDismissedDownloads)) {
    if (const std::string *s = entry.GetIfString()) {
      if (*s == key || *s == fallback) {
        return true;
      }
    }
  }
  return false;
}

void MarkDownloadDismissKey(PrefService *prefs, std::string_view key) {
  if (!prefs || key.empty() ||
      !prefs->FindPreference(kPrefDismissedDownloads)) {
    return;
  }
  constexpr size_t kMaxDismissedDownloads = 150;
  ScopedListPrefUpdate update(prefs, kPrefDismissedDownloads);
  base::ListValue &list = update.Get();
  for (auto it = list.begin(); it != list.end();) {
    if (it->is_string() && it->GetString() == key) {
      it = list.erase(it);
    } else {
      ++it;
    }
  }
  list.Insert(list.begin(), base::Value(std::string(key)));
  while (list.size() > kMaxDismissedDownloads) {
    list.erase(list.end() - 1);
  }
}

void MarkDownloadDismissed(PrefService *prefs,
                           const download::DownloadItem *item) {
  if (!prefs || !item) {
    return;
  }
  MarkDownloadDismissKey(prefs, DownloadDismissKey(item));
}

std::string NormalizeAirTrafficDefaultTarget(const PrefService *prefs,
                                             std::string_view raw) {
  const std::string trimmed(
      base::ToLowerASCII(base::TrimWhitespaceASCII(raw, base::TRIM_ALL)));
  if (trimmed.empty() || trimmed == "little_ass") {
    return "little_ass";
  }
  if (trimmed == "active") {
    return "active";
  }
  const std::string sid = NormalizeSpaceId(trimmed);
  if (prefs && HasSpaceId(LoadSpacesList(prefs), sid)) {
    return sid;
  }
  return "little_ass";
}

} // namespace ass_webui
