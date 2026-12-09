// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_spaces_store.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include <libproc.h>
#include <sys/resource.h>
#endif

#include "base/auto_reset.h"
#include "base/barrier_closure.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/memory_pressure_level.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/supports_user_data.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/task/single_thread_task_runner.h"
#include "base/timer/timer.h"
#include "chrome/browser/ass_agent/ass_agent_service.h"
#include "chrome/browser/ass_agent/ass_perf_ffi.h"
#include "chrome/browser/ass_webui/ass_session_snapshot.h"
#include "chrome/browser/ass_webui/ass_theme_manager.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/resource_coordinator/lifecycle_unit_state.mojom.h"
#include "chrome/browser/resource_coordinator/tab_lifecycle_unit_external.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/recently_audible_helper.h"
#include "chrome/browser/ui/tabs/split_tab_metrics.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "ui/base/base_window.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_utils.h"
#include "components/download/public/common/download_item.h"
#include "components/history/core/browser/history_service.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/prefs/pref_service.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/split_tabs/split_tab_visual_data.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/security_principal.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
#include "extensions/browser/disable_reason.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registrar.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/common/extension.h"
#include "extensions/common/extension_set.h"
#include "extensions/common/manifest.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_access_result.h"
#include "net/cookies/cookie_options.h"
#include "net/cookies/cookie_partition_key_collection.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/native_theme/native_theme.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

const void *const kSpaceTabUserDataKey = &kSpaceTabUserDataKey;
const void *const kPinTabUserDataKey = &kPinTabUserDataKey;
const void *const kAtcTabUserDataKey = &kAtcTabUserDataKey;
const void *const kPendingExtSyncUserDataKey = &kPendingExtSyncUserDataKey;
const void *const kAutoArchiveSchedulerKey = &kAutoArchiveSchedulerKey;
const void *const kBackgroundSleepSchedulerKey = &kBackgroundSleepSchedulerKey;
bool g_space_switch_batch_active = false;
constexpr char kProfilePartitionDomain[] = "ass-profile";
constexpr char kAgentPartitionDomain[] = "ass-agent";
constexpr size_t kMaxPinnedNodes = 64;
constexpr int kMaxPinFolderDepth = 5;
constexpr size_t kMaxArchivedTabs = 200;
constexpr size_t kMaxAirTrafficRules = 64;

struct PendingExtensionSyncData : public base::SupportsUserData::Data {
  explicit PendingExtensionSyncData(Profile *profile) : profile(profile) {}
  ~PendingExtensionSyncData() override { timer.Stop(); }

  void OnTimer() { SyncExtensionsForActiveProfile(profile); }

  raw_ptr<Profile> profile;
  base::OneShotTimer timer;
  base::WeakPtrFactory<PendingExtensionSyncData> weak_factory_{this};
};

bool HasPendingExtensionSync(const Profile *profile) {
  if (!profile) {
    return false;
  }
  const auto *data = static_cast<const PendingExtensionSyncData *>(
      profile->GetUserData(kPendingExtSyncUserDataKey));
  return data && data->timer.IsRunning();
}

struct PinTabUserData : public base::SupportsUserData::Data {
  explicit PinTabUserData(std::string id) : pin_id(std::move(id)) {}
  ~PinTabUserData() override = default;
  std::string pin_id;
};

struct SpaceTabUserData : public base::SupportsUserData::Data {
  explicit SpaceTabUserData(std::string id)
      : space_id(std::move(id)), last_active_wall_time(base::Time::Now()) {}
  ~SpaceTabUserData() override = default;
  std::string space_id;
  uint64_t last_active_seq = 0;
  base::Time last_active_wall_time;
};

struct AtcTabUserData : public base::SupportsUserData::Data {
  explicit AtcTabUserData(std::string url) : last_routed_url(std::move(url)) {}
  ~AtcTabUserData() override = default;
  std::string last_routed_url;
};

struct AutoArchiveSchedulerData : public base::SupportsUserData::Data {
  explicit AutoArchiveSchedulerData(Profile *profile) : profile(profile) {}
  ~AutoArchiveSchedulerData() override { timer.Stop(); }

  void OnTick() {
    if (profile) {
      RunAutoArchiveSweep(profile, std::nullopt);
    }
  }

  raw_ptr<Profile> profile;
  base::RepeatingTimer timer;
  base::WeakPtrFactory<AutoArchiveSchedulerData> weak_factory_{this};
};

uint64_t &GlobalTabActiveSeq() {
  static uint64_t seq = 0;
  return seq;
}

bool ShouldUseDefaultPartition(const GURL &url) {
  if (!url.is_valid()) {
    return true;
  }
  return url.SchemeIs("chrome") || url.SchemeIs(kAssScheme) ||
         url.SchemeIs("chrome-extension") || url.SchemeIs("devtools");
}

bool PartitionConfigsMatch(
    const content::StoragePartitionConfig &current,
    const std::optional<content::StoragePartitionConfig> &desired) {
  if (!desired.has_value()) {
    return current.is_default();
  }
  return current == *desired;
}

bool IsProtectedInternalOrActiveUrl(const GURL &url) {
  if (!url.is_valid()) {
    return false;
  }
  return url.SchemeIs("chrome") || url.SchemeIs(kAssScheme) ||
         url.SchemeIs("devtools") || url.SchemeIs("chrome-extension") ||
         IsAssBlankStartUrl(url);
}

bool IsTabAudibleOrCapturing(content::WebContents *wc) {
  if (!wc) {
    return false;
  }
  if (wc->IsCurrentlyAudible() || wc->HasPictureInPictureVideo()) {
    return true;
  }
  if (auto *audible = RecentlyAudibleHelper::FromWebContents(wc)) {
    if (audible->WasRecentlyAudible()) {
      return true;
    }
  }
  return false;
}

bool CanFreezeBackgroundWebContents(TabStripModel *model, int index,
                                    content::WebContents *wc) {
  if (!model || !wc || wc->WasDiscarded() || wc->IsLoading()) {
    return false;
  }
  if (wc->GetVisibility() == content::Visibility::VISIBLE ||
      model->GetActiveWebContents() == wc) {
    return false;
  }
  if (IsProtectedInternalOrActiveUrl(wc->GetVisibleURL()) ||
      IsProtectedInternalOrActiveUrl(wc->GetLastCommittedURL())) {
    return false;
  }
  if (IsTabAudibleOrCapturing(wc) || ass_agent::AssAgentService::IsAgentTab(wc)) {
    return false;
  }
  return true;
}

void FreezeInactiveSpaceTabs(BrowserWindowInterface *b,
                             std::string_view active_space) {
  if (!b || !b->GetTabStripModel()) {
    return;
  }
  TabStripModel *model = b->GetTabStripModel();
  const std::string target = NormalizeSpaceId(active_space);
  for (int i = 0; i < model->count(); ++i) {
    if (model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (!CanFreezeBackgroundWebContents(model, i, wc)) {
      continue;
    }
    if (GetOrAssignTabSpace(wc, target) != target) {
      wc->SetPageFrozen(true);
    }
  }
}

uint8_t ResolveSleepPolicyCode(const PrefService *prefs) {
  const std::string raw =
      prefs ? prefs->GetString(kPrefPerfSleepPolicy) : std::string("balanced");
  if (raw == "aggressive") {
    return 0;
  }
  if (raw == "conservative") {
    return 2;
  }
  return 1;
}

uint64_t ComputeSleepFootprintBudgetMb(uint8_t policy_code,
                                       uint8_t pressure_code) {
  // Target tab phys_footprint ceiling (excluding ~155MB base browser/GPU/UI):
  // keeps 10 tabs hot with 0 discards and constrains 25+ tabs well under 800MB.
  if (pressure_code >= 2) {
    return 1;
  }
  switch (policy_code) {
    case 0:  // Aggressive
      return pressure_code == 1 ? 140ULL : 200ULL;
    case 2:  // Conservative
      return pressure_code == 1 ? 480ULL : 960ULL;
    default:  // Balanced
      return pressure_code == 1 ? 200ULL : 380ULL;
  }
}

base::ProcessId LookupRendererPid(content::WebContents *wc) {
  if (!wc || wc->WasDiscarded()) {
    return base::kNullProcessId;
  }
  content::RenderFrameHost *rfh = wc->GetPrimaryMainFrame();
  content::RenderProcessHost *rph = rfh ? rfh->GetProcess() : nullptr;
  return rph ? rph->GetProcess().Pid() : base::kNullProcessId;
}

uint64_t LookupPidPhysFootprintBytes(base::ProcessId pid) {
  if (pid <= 0) {
    return 0;
  }
#if BUILDFLAG(IS_MAC)
  rusage_info_v4 info{};
  if (proc_pid_rusage(static_cast<int>(pid), RUSAGE_INFO_V4,
                      reinterpret_cast<rusage_info_t *>(&info)) == 0) {
    return info.ri_phys_footprint > 0 ? info.ri_phys_footprint
                                      : info.ri_resident_size;
  }
  struct proc_taskinfo ti{};
  if (proc_pidinfo(static_cast<int>(pid), PROC_PIDTASKINFO, 0, &ti,
                   sizeof(ti)) == static_cast<int>(sizeof(ti))) {
    return ti.pti_resident_size / 3ULL;
  }
#endif
  return 0;
}

class AssSleepSchedulerData : public base::SupportsUserData::Data,
                              public base::MemoryPressureListener {
 public:
  explicit AssSleepSchedulerData(Profile *profile)
      : profile_(profile),
        pressure_registration_(
            FROM_HERE,
            base::MemoryPressureListenerTag::kMemoryPressureListenerPolicy,
            this) {}
  ~AssSleepSchedulerData() override { timer_.Stop(); }

  void Schedule(bool fast) {
    if (!profile_) {
      return;
    }
    // Coalesce burst tab-creation / Space-switch events into one sweep with
    // zero periodic idle timer overhead once settled.
    timer_.Start(FROM_HERE,
                 fast ? base::Milliseconds(350) : base::Milliseconds(1800),
                 base::BindOnce(&AssSleepSchedulerData::OnTimer,
                                weak_factory_.GetWeakPtr()));
  }

  void OnMemoryPressure(base::MemoryPressureLevel level) override {
    if (!profile_) {
      return;
    }
    int pressure_code = 0;
    if (level == base::MEMORY_PRESSURE_LEVEL_MODERATE) {
      pressure_code = 1;
    } else if (level == base::MEMORY_PRESSURE_LEVEL_CRITICAL) {
      pressure_code = 2;
    } else {
      return;
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(
                       [](Profile *p, int code) {
                         RunBackgroundTabSleepSweep(p, code);
                       },
                       profile_.get(), pressure_code));
  }

 private:
  void OnTimer() {
    if (profile_) {
      RunBackgroundTabSleepSweep(profile_, -1);
    }
  }

  raw_ptr<Profile> profile_;
  base::OneShotTimer timer_;
  base::MemoryPressureListenerRegistration pressure_registration_;
  base::WeakPtrFactory<AssSleepSchedulerData> weak_factory_{this};
};

} // namespace

std::string NormalizeSpaceId(std::string_view id) {
  std::string out;
  out.reserve(std::min<size_t>(id.size(), 24));
  for (char c : id) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
        c == '_') {
      out.push_back(c);
    } else if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    }
    if (out.size() >= 24) {
      break;
    }
  }
  return out.empty() ? "personal" : out;
}

std::string NormalizeProfileId(std::string_view label) {
  std::string out;
  out.reserve(std::min<size_t>(label.size(), 32));
  for (char c : label) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
        c == '_') {
      out.push_back(c);
    } else if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else if (c == ' ') {
      out.push_back('-');
    }
    if (out.size() >= 32) {
      break;
    }
  }
  return out.empty() ? "personal" : out;
}

base::ListValue DefaultSpacesList() {
  base::ListValue spaces;
  base::DictValue sp;
  sp.Set("id", "personal");
  sp.Set("name", "Personal");
  sp.Set("icon", "circle");
  sp.Set("profileLabel", "Personal");
  sp.Set("themeId", "inherit");
  sp.Set("allowAgents", false);
  spaces.Append(std::move(sp));
  return spaces;
}

base::ListValue LoadSpacesList(const PrefService *prefs) {
  if (!prefs) {
    return DefaultSpacesList();
  }
  const std::string raw = prefs->GetString(kPrefSpacesJson);
  if (raw.empty()) {
    return DefaultSpacesList();
  }
  auto parsed = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_list() || parsed->GetList().empty()) {
    return DefaultSpacesList();
  }
  base::ListValue out;
  for (const base::Value &item : parsed->GetList()) {
    if (!item.is_dict() || out.size() >= 13) {
      continue;
    }
    const base::DictValue &d = item.GetDict();
    const std::string *id_ptr = d.FindString("id");
    const std::string *name_ptr = d.FindString("name");
    if (!id_ptr || !name_ptr) {
      continue;
    }
    std::string id = NormalizeSpaceId(*id_ptr);
    std::string name = SanitizeSpaceLabel(*name_ptr, 24);
    if (name.empty()) {
      continue;
    }
    base::DictValue clean;
    clean.Set("id", id);
    clean.Set("name", name);
    const std::string *icon = d.FindString("icon");
    clean.Set("icon", icon && !icon->empty() ? SanitizeChromeText(*icon, 20)
                                             : "circle");
    const std::string *prof = d.FindString("profileLabel");
    std::string prof_label =
        prof ? SanitizeSpaceLabel(*prof, 24) : std::string();
    clean.Set("profileLabel", prof_label.empty() ? "Personal" : prof_label);
    const std::string *theme_id = d.FindString("themeId");
    clean.Set("themeId", theme_id && !theme_id->empty()
                             ? SanitizeChromeText(*theme_id, 20)
                             : "inherit");
    if (const std::string *c_ink = d.FindString("customInk");
        c_ink && AssWebUIController::ParseHexColor(*c_ink)) {
      clean.Set("customInk", base::ToLowerASCII(*c_ink));
    }
    if (const std::string *c_ground = d.FindString("customGround");
        c_ground && AssWebUIController::ParseHexColor(*c_ground)) {
      clean.Set("customGround", base::ToLowerASCII(*c_ground));
    }
    if (const std::string *c_art = d.FindString("customArtInk");
        c_art && AssWebUIController::ParseHexColor(*c_art)) {
      clean.Set("customArtInk", base::ToLowerASCII(*c_art));
    }
    if (const std::string *c_btn = d.FindString("customButton");
        c_btn && AssWebUIController::ParseHexColor(*c_btn)) {
      clean.Set("customButton", base::ToLowerASCII(*c_btn));
    }
    if (const base::DictValue *art = d.FindDict("startArt")) {
      clean.Set("startArt", SanitizeStartArtDict(*art));
    }
    const bool is_agent_space =
        (id == kAgentSpaceId) || d.FindBool("isAgentSpace").value_or(false);
    const bool allow_agents =
        is_agent_space ? true : d.FindBool("allowAgents").value_or(false);
    clean.Set("allowAgents", allow_agents);
    if (is_agent_space) {
      clean.Set("isAgentSpace", true);
    }
    if (d.FindBool("agentCreated").value_or(false)) {
      clean.Set("agentCreated", true);
    }
    out.Append(std::move(clean));
  }
  if (out.empty()) {
    return DefaultSpacesList();
  }
  return out;
}

void SaveSpacesList(PrefService *prefs, const base::ListValue &spaces) {
  if (!prefs) {
    return;
  }
  base::ListValue clean;
  for (const base::Value &v : spaces) {
    const base::DictValue *sp = v.GetIfDict();
    if (!sp) {
      continue;
    }
    if (const std::string *sid = sp->FindString("id");
        sid && *sid == kDraftSpaceId) {
      continue;
    }
    if (sp->FindBool("isDraft").value_or(false)) {
      continue;
    }
    clean.Append(sp->Clone());
  }
  std::string encoded;
  if (base::JSONWriter::Write(clean, &encoded)) {
    prefs->SetString(kPrefSpacesJson, encoded);
  }
}

bool HasSpaceId(const base::ListValue &spaces, std::string_view id) {
  for (const base::Value &v : spaces) {
    if (const base::DictValue *d = v.GetIfDict()) {
      if (const std::string *s = d->FindString("id"); s && *s == id) {
        return true;
      }
    }
  }
  return false;
}

void UpdateActiveSpaceThemeColors(
    PrefService *prefs, const std::optional<std::string> &ink_hex,
    const std::optional<std::string> &ground_hex,
    const std::optional<std::string> &art_ink_hex,
    const std::optional<std::string> &button_hex) {
  if (!prefs) {
    return;
  }
  const bool has_extra_roles =
      (art_ink_hex.has_value() && !art_ink_hex->empty() &&
       (!ink_hex || base::ToLowerASCII(*art_ink_hex) !=
                        base::ToLowerASCII(*ink_hex))) ||
      (button_hex.has_value() && !button_hex->empty() &&
       (!ink_hex || base::ToLowerASCII(*button_hex) !=
                        base::ToLowerASCII(*ink_hex)));
  const std::string active_space =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  if (active_space == kDraftSpaceId && HasDraftSpace(prefs)) {
    base::DictValue patch;
    if (ink_hex && ground_hex) {
      std::string matched = has_extra_roles
                                ? "custom"
                                : MatchPresetIdForColors(*ink_hex, *ground_hex);
      patch.Set("themeId", matched);
      if (matched == "custom") {
        patch.Set("customInk", base::ToLowerASCII(*ink_hex));
        patch.Set("customGround", base::ToLowerASCII(*ground_hex));
        if (art_ink_hex && !art_ink_hex->empty()) {
          patch.Set("customArtInk", base::ToLowerASCII(*art_ink_hex));
        }
        if (button_hex && !button_hex->empty()) {
          patch.Set("customButton", base::ToLowerASCII(*button_hex));
        }
      }
    } else {
      patch.Set("themeId", "inherit");
    }
    UpdateDraftSpaceThemeColors(prefs, patch);
    return;
  }
  base::ListValue spaces = LoadSpacesList(prefs);
  bool changed = false;
  for (base::Value &v : spaces) {
    if (base::DictValue *sp = v.GetIfDict()) {
      if (const std::string *sid = sp->FindString("id");
          sid && *sid == active_space) {
        if (ink_hex && ground_hex) {
          std::string matched =
              has_extra_roles ? "custom"
                              : MatchPresetIdForColors(*ink_hex, *ground_hex);
          sp->Set("themeId", matched);
          if (matched == "custom") {
            sp->Set("customInk", base::ToLowerASCII(*ink_hex));
            sp->Set("customGround", base::ToLowerASCII(*ground_hex));
            if (art_ink_hex && !art_ink_hex->empty() &&
                AssWebUIController::ParseHexColor(*art_ink_hex)) {
              sp->Set("customArtInk", base::ToLowerASCII(*art_ink_hex));
            } else {
              sp->Remove("customArtInk");
            }
            if (button_hex && !button_hex->empty() &&
                AssWebUIController::ParseHexColor(*button_hex)) {
              sp->Set("customButton", base::ToLowerASCII(*button_hex));
            } else {
              sp->Remove("customButton");
            }
          } else {
            sp->Remove("customInk");
            sp->Remove("customGround");
            sp->Remove("customArtInk");
            sp->Remove("customButton");
          }
        } else {
          sp->Set("themeId", "inherit");
          sp->Remove("customInk");
          sp->Remove("customGround");
          sp->Remove("customArtInk");
          sp->Remove("customButton");
        }
        changed = true;
        break;
      }
    }
  }
  if (changed) {
    SaveSpacesList(prefs, spaces);
  }
}

base::ListValue LoadProfilesList(const PrefService *prefs) {
  base::ListValue out;
  std::set<std::string> seen;
  auto add = [&](std::string_view raw) {
    std::string label = SanitizeSpaceLabel(raw, 24);
    if (!label.empty() && out.size() < 12 && seen.insert(label).second) {
      out.Append(label);
    }
  };
  if (prefs) {
    const std::string raw = prefs->GetString(kPrefProfilesJson);
    if (!raw.empty()) {
      if (auto parsed = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
          parsed && parsed->is_list()) {
        for (const base::Value &v : parsed->GetList()) {
          if (v.is_string()) {
            add(v.GetString());
          }
        }
      }
    }
    base::ListValue spaces = LoadSpacesList(prefs);
    for (const base::Value &v : spaces) {
      if (const base::DictValue *d = v.GetIfDict()) {
        if (d->FindBool("agentCreated").value_or(false) ||
            d->FindBool("isAgentSpace").value_or(false)) {
          continue;
        }
        if (const std::string *p = d->FindString("profileLabel")) {
          add(*p);
        }
      }
    }
  }
  if (out.empty()) {
    add("Personal");
  }
  return out;
}

void SaveProfilesList(PrefService *prefs, const base::ListValue &profiles) {
  if (!prefs) {
    return;
  }
  std::string encoded;
  if (base::JSONWriter::Write(profiles, &encoded)) {
    prefs->SetString(kPrefProfilesJson, encoded);
  }
}

std::string AddProfileLabel(PrefService *prefs, std::string_view raw_label) {
  std::string label = SanitizeSpaceLabel(raw_label, 24);
  if (!prefs || label.empty()) {
    return std::string();
  }
  base::ListValue profiles = LoadProfilesList(prefs);
  for (const base::Value &v : profiles) {
    if (v.is_string() &&
        base::EqualsCaseInsensitiveASCII(v.GetString(), label)) {
      return v.GetString();
    }
  }
  if (profiles.size() < 12) {
    profiles.Append(label);
    SaveProfilesList(prefs, profiles);
  }
  return label;
}

std::string ResolveSpaceProfileLabel(const PrefService *prefs,
                                     std::string_view space_id) {
  const std::string target = NormalizeSpaceId(space_id);
  const base::ListValue spaces = LoadSpacesListWithDraft(prefs);
  for (const base::Value &item : spaces) {
    const base::DictValue *sp = item.GetIfDict();
    const std::string *sid = sp ? sp->FindString("id") : nullptr;
    if (sid && *sid == target) {
      if (const std::string *prof = sp->FindString("profileLabel");
          prof && !prof->empty()) {
        return *prof;
      }
      break;
    }
  }
  return "Personal";
}

std::optional<content::StoragePartitionConfig>
PartitionConfigForProfileLabel(Profile *profile,
                               std::string_view profile_label) {
  if (!profile || profile->IsOffTheRecord()) {
    return std::nullopt;
  }
  const std::string pid = NormalizeProfileId(profile_label);
  // Keep "Personal" on Chromium's default StoragePartition so standard profile
  // sessions and extensions behave as expected while secondary Ass Profiles get
  // genuine isolated StoragePartitions.
  if (pid.empty() || pid == "personal") {
    return std::nullopt;
  }
  return content::StoragePartitionConfig::Create(
      profile, kProfilePartitionDomain, pid, /*in_memory=*/false);
}

std::optional<content::StoragePartitionConfig>
PartitionConfigForSpace(Profile *profile, std::string_view space_id) {
  if (!profile || profile->IsOffTheRecord()) {
    return std::nullopt;
  }
  const std::string target = NormalizeSpaceId(space_id);
  // Dedicated Agent Space ALWAYS gets its own partition domain (`ass-agent`)
  // so no user Space with profileLabel "Agent" can ever collide with it.
  if (target == kAgentSpaceId) {
    return content::StoragePartitionConfig::Create(
        profile, kAgentPartitionDomain, kAgentSpaceId, /*in_memory=*/false);
  }
  // Any agent-created Space ALWAYS stays in a fresh isolated `ass-agent`
  // partition and can NEVER share the human's Personal/default partition.
  if (PrefService *prefs = profile->GetPrefs()) {
    const base::ListValue spaces = LoadSpacesList(prefs);
    for (const base::Value &v : spaces) {
      const base::DictValue *sp = v.GetIfDict();
      const std::string *sid = sp ? sp->FindString("id") : nullptr;
      if (sid && *sid == target) {
        if (sp->FindBool("agentCreated").value_or(false)) {
          return content::StoragePartitionConfig::Create(
              profile, kAgentPartitionDomain, "space-" + target,
              /*in_memory=*/false);
        }
        break;
      }
    }
  }
  return PartitionConfigForProfileLabel(
      profile, ResolveSpaceProfileLabel(profile->GetPrefs(), space_id));
}

int FindSharedStartTab(TabStripModel *model) {
  if (!model) {
    return -1;
  }
  for (int i = 0; i < model->count(); ++i) {
    if (model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (wc && (IsAssBlankStartUrl(wc->GetVisibleURL()) ||
               IsAssBlankStartUrl(wc->GetLastCommittedURL()))) {
      return i;
    }
  }
  return -1;
}

namespace {
TabSpaceSessionSyncFn g_tab_space_session_sync_fn = nullptr;
}  // namespace

void SetTabSpaceSessionSyncFn(TabSpaceSessionSyncFn fn) {
  g_tab_space_session_sync_fn = fn;
}

std::string GetOrAssignTabSpace(content::WebContents *wc,
                                std::string_view default_space) {
  if (!wc) {
    return NormalizeSpaceId(default_space);
  }
  if (auto *profile = Profile::FromBrowserContext(wc->GetBrowserContext());
      profile && profile->IsOffTheRecord()) {
    return "private";
  }
  if (auto *data = static_cast<SpaceTabUserData *>(
          wc->GetUserData(kSpaceTabUserDataKey))) {
    return data->space_id;
  }
  std::string assigned = NormalizeSpaceId(default_space);
  wc->SetUserData(kSpaceTabUserDataKey,
                  std::make_unique<SpaceTabUserData>(assigned));
  if (g_tab_space_session_sync_fn) {
    g_tab_space_session_sync_fn(wc, assigned);
  }
  return assigned;
}

void SetTabSpace(content::WebContents *wc, std::string_view space_id) {
  if (!wc) {
    return;
  }
  if (auto *profile = Profile::FromBrowserContext(wc->GetBrowserContext());
      profile && profile->IsOffTheRecord()) {
    return;
  }
  std::string normalized = NormalizeSpaceId(space_id);
  const std::string persisted =
      (normalized == kDraftSpaceId) ? std::string("personal") : normalized;
  if (auto *existing = static_cast<SpaceTabUserData *>(
          wc->GetUserData(kSpaceTabUserDataKey))) {
    existing->space_id = std::move(normalized);
  } else {
    wc->SetUserData(kSpaceTabUserDataKey,
                    std::make_unique<SpaceTabUserData>(std::move(normalized)));
  }
  if (g_tab_space_session_sync_fn) {
    g_tab_space_session_sync_fn(wc, persisted);
  }
  NotifyTabSpaceChangedForSnapshot(wc);
}

void TouchTabSpaceActivity(content::WebContents *wc) {
  if (!wc) {
    return;
  }
  if (auto *data = static_cast<SpaceTabUserData *>(
          wc->GetUserData(kSpaceTabUserDataKey))) {
    data->last_active_seq = ++GlobalTabActiveSeq();
    data->last_active_wall_time = base::Time::Now();
  }
}

void SetTabLastActiveTime(content::WebContents *wc, base::Time last_active) {
  if (!wc || last_active.is_null()) {
    return;
  }
  if (auto *data = static_cast<SpaceTabUserData *>(
          wc->GetUserData(kSpaceTabUserDataKey))) {
    data->last_active_wall_time = last_active;
  }
}

base::Time GetTabLastActiveTime(content::WebContents *wc) {
  if (!wc) {
    return base::Time();
  }
  if (const auto *data = static_cast<const SpaceTabUserData *>(
          wc->GetUserData(kSpaceTabUserDataKey))) {
    return data->last_active_wall_time;
  }
  return base::Time();
}

void SetTabAtcLastRoutedUrl(content::WebContents *wc, std::string_view url) {
  if (!wc) {
    return;
  }
  if (url.empty()) {
    wc->RemoveUserData(kAtcTabUserDataKey);
    return;
  }
  wc->SetUserData(kAtcTabUserDataKey,
                  std::make_unique<AtcTabUserData>(std::string(url)));
}

std::string GetTabAtcLastRoutedUrl(content::WebContents *wc) {
  if (!wc) {
    return std::string();
  }
  if (const auto *data = static_cast<const AtcTabUserData *>(
          wc->GetUserData(kAtcTabUserDataKey))) {
    return data->last_routed_url;
  }
  return std::string();
}

void SetTabPinId(content::WebContents *wc, std::string_view pin_id) {
  if (!wc) {
    return;
  }
  if (pin_id.empty()) {
    wc->RemoveUserData(kPinTabUserDataKey);
    return;
  }
  wc->SetUserData(kPinTabUserDataKey,
                  std::make_unique<PinTabUserData>(std::string(pin_id)));
}

std::string GetTabPinId(content::WebContents *wc) {
  if (!wc) {
    return std::string();
  }
  if (auto *data =
          static_cast<PinTabUserData *>(wc->GetUserData(kPinTabUserDataKey))) {
    return data->pin_id;
  }
  return std::string();
}

void TransferAssTabMetadata(content::WebContents *old_wc,
                            content::WebContents *new_wc) {
  if (!old_wc || !new_wc || old_wc == new_wc) {
    return;
  }
  if (const auto *space = static_cast<const SpaceTabUserData *>(
          old_wc->GetUserData(kSpaceTabUserDataKey))) {
    auto copy = std::make_unique<SpaceTabUserData>(space->space_id);
    copy->last_active_seq = space->last_active_seq;
    copy->last_active_wall_time = space->last_active_wall_time;
    new_wc->SetUserData(kSpaceTabUserDataKey, std::move(copy));
  }
  if (const auto *pin = static_cast<const PinTabUserData *>(
          old_wc->GetUserData(kPinTabUserDataKey))) {
    new_wc->SetUserData(kPinTabUserDataKey,
                        std::make_unique<PinTabUserData>(pin->pin_id));
  }
  if (const auto *atc = static_cast<const AtcTabUserData *>(
          old_wc->GetUserData(kAtcTabUserDataKey))) {
    new_wc->SetUserData(kAtcTabUserDataKey,
                        std::make_unique<AtcTabUserData>(atc->last_routed_url));
  }
}

void ScheduleBackgroundSleepSweep(Profile *profile, bool fast) {
  if (!profile || profile->IsOffTheRecord() || !profile->IsRegularProfile()) {
    return;
  }
  auto *sched = static_cast<AssSleepSchedulerData *>(
      profile->GetUserData(kBackgroundSleepSchedulerKey));
  if (!sched) {
    auto created = std::make_unique<AssSleepSchedulerData>(profile);
    sched = created.get();
    profile->SetUserData(kBackgroundSleepSchedulerKey, std::move(created));
  }
  sched->Schedule(fast);
}

int RunBackgroundTabSleepSweep(Profile *profile, int pressure_override) {
  if (!profile || profile->IsOffTheRecord() || !profile->IsRegularProfile()) {
    return 0;
  }
  PrefService *prefs = profile->GetPrefs();
  auto *collection = ProfileBrowserCollection::GetForProfile(profile);
  if (!collection) {
    return 0;
  }

  struct TabEntry {
    uint32_t id = 0;
    raw_ptr<TabStripModel> model = nullptr;
    raw_ptr<content::WebContents> wc = nullptr;
    base::ProcessId pid = base::kNullProcessId;
    uint64_t rss_mb = 0;
    uint64_t last_active_ms = 0;
    bool pinned = false;
    bool active = false;
    bool playing_audio = false;
    bool has_unsaved_form = false;
    bool agent_driven = false;
    bool sleeping = false;
  };

  std::vector<TabEntry> entries;
  std::map<base::ProcessId, size_t> pid_counts;
  uint32_t next_id = 1;
  const uint64_t now_ms = static_cast<uint64_t>(
      std::max<int64_t>(1, base::Time::Now().InMillisecondsSinceUnixEpoch()));

  collection->ForEach([&](BrowserWindowInterface *b) {
    if (!b || b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
        !b->GetTabStripModel()) {
      return true;
    }
    TabStripModel *model = b->GetTabStripModel();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const GURL &url = wc->GetVisibleURL().is_valid()
                            ? wc->GetVisibleURL()
                            : wc->GetLastCommittedURL();
      if (IsProtectedInternalOrActiveUrl(url)) {
        continue;
      }
      TabEntry entry;
      entry.id = next_id++;
      entry.model = model;
      entry.wc = wc;
      entry.pinned = model->IsTabPinned(i);
      entry.active = (model->GetActiveWebContents() == wc) ||
                     (wc->GetVisibility() == content::Visibility::VISIBLE);
      entry.playing_audio = IsTabAudibleOrCapturing(wc);
      entry.has_unsaved_form = wc->NeedToFireBeforeUnloadOrUnloadEvents();
      entry.agent_driven = ass_agent::AssAgentService::IsAgentTab(wc);
      entry.sleeping = wc->WasDiscarded();
      if (!entry.sleeping && wc->IsLoading() && !entry.active) {
        // Protect still-navigating tabs by treating them as unsaved/active-like
        // until navigation settles.
        entry.has_unsaved_form = true;
      }
      if (!entry.sleeping) {
        entry.pid = LookupRendererPid(wc);
        if (entry.pid != base::kNullProcessId) {
          pid_counts[entry.pid]++;
        }
      }
      base::Time last_t = GetTabLastActiveTime(wc);
      if (last_t.is_null()) {
        last_t = wc->GetLastActiveTime();
      }
      entry.last_active_ms = last_t.is_null()
                                 ? now_ms
                                 : static_cast<uint64_t>(std::max<int64_t>(
                                       0, last_t.InMillisecondsSinceUnixEpoch()));
      entries.push_back(std::move(entry));
    }
    return true;
  });

  if (entries.size() <= 1) {
    return 0;
  }

  std::map<base::ProcessId, uint64_t> pid_bytes_cache;
  base::ListValue tabs_json;
  std::unordered_map<uint32_t, TabEntry *> by_id;
  for (TabEntry &e : entries) {
    if (!e.sleeping && e.pid != base::kNullProcessId) {
      auto it = pid_bytes_cache.find(e.pid);
      uint64_t bytes = 0;
      if (it != pid_bytes_cache.end()) {
        bytes = it->second;
      } else {
        bytes = LookupPidPhysFootprintBytes(e.pid);
        pid_bytes_cache[e.pid] = bytes;
      }
      const size_t share = std::max<size_t>(1, pid_counts[e.pid]);
      e.rss_mb = std::max<uint64_t>(1ULL, (bytes / (1024ULL * 1024ULL)) / share);
    } else if (!e.sleeping) {
      e.rss_mb = 24ULL;
    }

    auto *lifecycle =
        resource_coordinator::TabLifecycleUnitExternal::FromWebContents(e.wc);
    const bool auto_discardable = !lifecycle || lifecycle->IsAutoDiscardable();

    base::DictValue item;
    item.Set("id", static_cast<int>(e.id));
    item.Set("lastActiveMs", static_cast<double>(e.last_active_ms));
    item.Set("rssMb", static_cast<int>(std::min<uint64_t>(e.rss_mb, 2147483647ULL)));
    item.Set("pinned", e.pinned);
    item.Set("active", e.active);
    item.Set("playingAudio", e.playing_audio);
    item.Set("hasUnsavedForm", e.has_unsaved_form || !auto_discardable);
    item.Set("agentDriven", e.agent_driven);
    item.Set("sleeping", e.sleeping);
    tabs_json.Append(std::move(item));
    by_id[e.id] = &e;
  }

  std::optional<std::string> payload = base::WriteJson(tabs_json);
  if (!payload) {
    return 0;
  }
  const uint8_t policy_code = ResolveSleepPolicyCode(prefs);
  const uint8_t pressure_code =
      static_cast<uint8_t>(std::clamp(pressure_override, 0, 2));
  const uint64_t target_mb =
      ComputeSleepFootprintBudgetMb(policy_code, pressure_code);

  ass_perf::ScopedRustBytes plan_bytes;
  if (!ass_perf_plan_sleep(payload->data(), payload->size(), now_ms, policy_code,
                           pressure_code, target_mb, plan_bytes.out_ptr(),
                           plan_bytes.out_len())) {
    return 0;
  }
  std::optional<base::Value> parsed = base::JSONReader::Read(
      plan_bytes.as_string_view(), base::JSON_PARSE_RFC);
  const base::DictValue *plan_dict = parsed ? parsed->GetIfDict() : nullptr;
  if (!plan_dict) {
    return 0;
  }

  if (const base::ListValue *freeze_list = plan_dict->FindList("freeze_ids")) {
    for (const base::Value &id_val : *freeze_list) {
      std::optional<int> id_opt = id_val.GetIfInt();
      if (!id_opt || *id_opt <= 0) {
        continue;
      }
      auto it = by_id.find(static_cast<uint32_t>(*id_opt));
      if (it == by_id.end()) {
        continue;
      }
      TabEntry *e = it->second;
      if (e->wc && !e->wc->WasDiscarded() && !e->wc->IsLoading() &&
          e->wc->GetVisibility() != content::Visibility::VISIBLE &&
          !e->playing_audio && !e->agent_driven) {
        e->wc->SetPageFrozen(true);
      }
    }
  }

  int discarded = 0;
  if (const base::ListValue *evict_list = plan_dict->FindList("evict_ids")) {
    for (const base::Value &id_val : *evict_list) {
      std::optional<int> id_opt = id_val.GetIfInt();
      if (!id_opt || *id_opt <= 0) {
        continue;
      }
      auto it = by_id.find(static_cast<uint32_t>(*id_opt));
      if (it == by_id.end()) {
        continue;
      }
      TabEntry *e = it->second;
      if (!e->wc || !e->model || e->wc->WasDiscarded() || e->active ||
          e->wc->GetVisibility() == content::Visibility::VISIBLE ||
          e->model->GetActiveWebContents() == e->wc ||
          e->model->GetIndexOfWebContents(e->wc) == TabStripModel::kNoTab) {
        continue;
      }
      auto *lifecycle =
          resource_coordinator::TabLifecycleUnitExternal::FromWebContents(e->wc);
      if (!lifecycle || !lifecycle->IsAutoDiscardable()) {
        continue;
      }
      const uint64_t rss_kb = e->rss_mb * 1024ULL;
      if (lifecycle->DiscardTab(
              ::mojom::LifecycleUnitDiscardReason::PROACTIVE,
              rss_kb)) {
        discarded++;
      }
    }
  }
  return discarded;
}

namespace {

std::optional<base::DictValue> NormalizePinnedTabDict(
    const base::DictValue &d, std::set<std::string> &seen, size_t &total,
    std::string_view forced_parent, std::string_view forced_space) {
  if (total >= kMaxPinnedNodes) {
    return std::nullopt;
  }
  const std::string *id = d.FindString("id");
  const std::string *url = d.FindString("url");
  if (!id || id->empty() || !url || url->empty() || !seen.insert(*id).second) {
    return std::nullopt;
  }
  ++total;
  base::DictValue item;
  item.Set("id", SanitizeChromeText(*id, 48));
  item.Set("kind", "tab");
  item.Set("url", SanitizeChromeText(*url, 512));
  const std::string *title = d.FindString("title");
  item.Set("title", SanitizeChromeText(title ? *title : "Pinned tab", 120));
  const std::string *sp = d.FindString("spaceId");
  item.Set("spaceId", forced_space.empty()
                          ? NormalizeSpaceId(sp ? *sp : "personal")
                          : NormalizeSpaceId(forced_space));
  std::string parent_id(forced_parent);
  if (parent_id.empty()) {
    if (const std::string *p = d.FindString("parentId");
        p && !p->empty() && *p != *id) {
      parent_id = SanitizeChromeText(*p, 48);
    }
  }
  if (!parent_id.empty()) {
    item.Set("parentId", parent_id);
  }
  if (const std::string *fav = d.FindString("favicon");
      fav && !fav->empty() && fav->size() <= 16384 &&
      base::StartsWith(*fav, "data:image/", base::CompareCase::SENSITIVE)) {
    item.Set("favicon", *fav);
  }
  return item;
}

std::optional<base::DictValue> NormalizePinnedTreeNode(
    const base::DictValue &d, int depth, std::set<std::string> &seen,
    size_t &total, std::string_view forced_parent,
    std::string_view forced_space) {
  if (total >= kMaxPinnedNodes) {
    return std::nullopt;
  }
  const std::string *kind = d.FindString("kind");
  const bool is_folder = (kind && *kind == "folder");
  if (!is_folder) {
    return NormalizePinnedTabDict(d, seen, total, forced_parent, forced_space);
  }
  if (depth > kMaxPinFolderDepth) {
    return std::nullopt;
  }
  const std::string *id = d.FindString("id");
  if (!id || id->empty() || !seen.insert(*id).second) {
    return std::nullopt;
  }
  ++total;
  const std::string *sp = d.FindString("spaceId");
  const std::string norm_sp = forced_space.empty()
                                  ? NormalizeSpaceId(sp ? *sp : "personal")
                                  : NormalizeSpaceId(forced_space);
  const std::string *title = d.FindString("title");
  std::string clean_title = SanitizeChromeText(title ? *title : "Folder", 80);
  if (clean_title.empty()) {
    clean_title = "Folder";
  }
  base::DictValue folder;
  folder.Set("id", SanitizeChromeText(*id, 48));
  folder.Set("kind", "folder");
  folder.Set("title", std::move(clean_title));
  folder.Set("spaceId", norm_sp);
  folder.Set("expanded", d.FindBool("expanded").value_or(true));
  std::string parent_id(forced_parent);
  if (parent_id.empty()) {
    if (const std::string *p = d.FindString("parentId");
        p && !p->empty() && *p != *id) {
      parent_id = SanitizeChromeText(*p, 48);
    }
  }
  if (!parent_id.empty()) {
    folder.Set("parentId", parent_id);
  }
  base::ListValue children_out;
  if (const base::ListValue *ch = d.FindList("children");
      ch && depth < kMaxPinFolderDepth) {
    for (const base::Value &child : *ch) {
      if (const base::DictValue *cd = child.GetIfDict()) {
        if (auto norm = NormalizePinnedTreeNode(*cd, depth + 1, seen, total,
                                                *id, norm_sp)) {
          children_out.Append(std::move(*norm));
        }
      }
    }
  }
  folder.Set("children", std::move(children_out));
  return folder;
}

bool AttachNodeByParentId(base::ListValue &nodes, base::DictValue item,
                          std::string_view target_parent, int depth) {
  if (depth >= kMaxPinFolderDepth) {
    return false;
  }
  for (base::Value &entry : nodes) {
    base::DictValue *fd = entry.GetIfDict();
    const std::string *kind = fd ? fd->FindString("kind") : nullptr;
    const std::string *fid = fd ? fd->FindString("id") : nullptr;
    if (!fd || !kind || *kind != "folder" || !fid) {
      continue;
    }
    if (*fid == target_parent) {
      if (const std::string *fsp = fd->FindString("spaceId")) {
        item.Set("spaceId", *fsp);
      }
      base::ListValue *ch = fd->EnsureList("children");
      ch->Append(std::move(item));
      return true;
    }
    if (base::ListValue *ch = fd->FindList("children")) {
      if (AttachNodeByParentId(*ch, std::move(item), target_parent, depth + 1)) {
        return true;
      }
    }
  }
  return false;
}

void FlattenPinnedTreeTabs(const base::ListValue &nodes,
                           std::string_view parent_id, base::ListValue &out) {
  for (const base::Value &entry : nodes) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *kind = d->FindString("kind");
    if (kind && *kind == "folder") {
      const std::string *fid = d->FindString("id");
      const base::ListValue *ch = d->FindList("children");
      if (fid && ch) {
        FlattenPinnedTreeTabs(*ch, *fid, out);
      }
      continue;
    }
    base::DictValue flat = d->Clone();
    if (!parent_id.empty()) {
      flat.Set("parentId", std::string(parent_id));
    } else {
      flat.Remove("parentId");
    }
    out.Append(std::move(flat));
  }
}

void CollectAllPinnedIds(const base::ListValue &nodes,
                         std::set<std::string> &used) {
  for (const base::Value &entry : nodes) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    if (const std::string *id = d->FindString("id"); id && !id->empty()) {
      used.insert(*id);
    }
    if (const base::ListValue *ch = d->FindList("children")) {
      CollectAllPinnedIds(*ch, used);
    }
  }
}

base::DictValue *FindPinnedNodeMutable(base::ListValue &nodes,
                                       std::string_view node_id,
                                       std::string *parent_id_out = nullptr,
                                       base::ListValue **container_out = nullptr) {
  for (base::Value &entry : nodes) {
    base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *id = d->FindString("id");
    if (id && *id == node_id) {
      if (container_out) {
        *container_out = &nodes;
      }
      return d;
    }
    if (base::ListValue *ch = d->FindList("children")) {
      std::string next_parent = id ? *id : std::string();
      if (base::DictValue *found = FindPinnedNodeMutable(
              *ch, node_id, parent_id_out, container_out)) {
        if (parent_id_out && parent_id_out->empty()) {
          *parent_id_out = next_parent;
        }
        return found;
      }
    }
  }
  return nullptr;
}

bool ContainsPinnedDescendant(const base::DictValue &node,
                              std::string_view target_id) {
  if (const std::string *id = node.FindString("id"); id && *id == target_id) {
    return true;
  }
  if (const base::ListValue *ch = node.FindList("children")) {
    for (const base::Value &child : *ch) {
      if (const base::DictValue *cd = child.GetIfDict()) {
        if (ContainsPinnedDescendant(*cd, target_id)) {
          return true;
        }
      }
    }
  }
  return false;
}

std::optional<base::DictValue> ExtractPinnedNodeRecursive(
    base::ListValue &nodes, std::string_view node_id) {
  for (size_t i = 0; i < nodes.size(); ++i) {
    base::DictValue *d = nodes[i].GetIfDict();
    if (!d) {
      continue;
    }
    if (const std::string *id = d->FindString("id"); id && *id == node_id) {
      base::DictValue extracted = d->Clone();
      nodes.erase(nodes.begin() + static_cast<ptrdiff_t>(i));
      return extracted;
    }
    if (base::ListValue *ch = d->FindList("children")) {
      if (auto extracted = ExtractPinnedNodeRecursive(*ch, node_id)) {
        return extracted;
      }
    }
  }
  return std::nullopt;
}

void RewritePinnedSpaceRecursive(base::DictValue &node,
                                 std::string_view space_id) {
  node.Set("spaceId", NormalizeSpaceId(space_id));
  if (base::ListValue *ch = node.FindList("children")) {
    for (base::Value &child : *ch) {
      if (base::DictValue *cd = child.GetIfDict()) {
        RewritePinnedSpaceRecursive(*cd, space_id);
      }
    }
  }
}

void StampParentIdRecursive(base::ListValue &nodes,
                            std::string_view parent_id) {
  for (base::Value &entry : nodes) {
    base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    if (parent_id.empty()) {
      d->Remove("parentId");
    } else {
      d->Set("parentId", std::string(parent_id));
    }
    const std::string *kind = d->FindString("kind");
    const std::string *id = d->FindString("id");
    if (kind && *kind == "folder" && id) {
      if (base::ListValue *ch = d->FindList("children")) {
        StampParentIdRecursive(*ch, *id);
      }
    }
  }
}

bool ReorderInSpaceList(base::ListValue &container, std::string_view node_id,
                        int to_index, std::string_view target_space) {
  int from_idx = -1;
  for (int i = 0; i < static_cast<int>(container.size()); ++i) {
    const base::DictValue *d = container[i].GetIfDict();
    const std::string *eid = d ? d->FindString("id") : nullptr;
    if (eid && *eid == node_id) {
      from_idx = i;
      break;
    }
  }
  if (from_idx < 0) {
    return false;
  }
  std::vector<int> space_slots;
  for (int i = 0; i < static_cast<int>(container.size()); ++i) {
    const base::DictValue *d = container[i].GetIfDict();
    const std::string *sp = d ? d->FindString("spaceId") : nullptr;
    if (NormalizeSpaceId(sp ? *sp : "personal") == target_space) {
      space_slots.push_back(i);
    }
  }
  if (space_slots.size() <= 1) {
    return true;
  }
  const int local_to =
      std::clamp(to_index, 0, static_cast<int>(space_slots.size()) - 1);
  int local_from = -1;
  for (int i = 0; i < static_cast<int>(space_slots.size()); ++i) {
    if (space_slots[i] == from_idx) {
      local_from = i;
      break;
    }
  }
  if (local_from < 0 || local_from == local_to) {
    return true;
  }
  std::vector<base::Value> vals;
  vals.reserve(space_slots.size());
  for (int slot : space_slots) {
    vals.push_back(container[slot].Clone());
  }
  base::Value moved = std::move(vals[local_from]);
  vals.erase(vals.begin() + local_from);
  vals.insert(vals.begin() + local_to, std::move(moved));
  for (size_t i = 0; i < space_slots.size(); ++i) {
    container[space_slots[i]] = std::move(vals[i]);
  }
  return true;
}

void CollectFolderTabIds(const base::DictValue &folder,
                         std::vector<std::string> &out) {
  if (const base::ListValue *ch = folder.FindList("children")) {
    for (const base::Value &entry : *ch) {
      const base::DictValue *d = entry.GetIfDict();
      if (!d) {
        continue;
      }
      const std::string *kind = d->FindString("kind");
      if (kind && *kind == "folder") {
        CollectFolderTabIds(*d, out);
      } else if (const std::string *id = d->FindString("id");
                 id && !id->empty()) {
        out.push_back(*id);
      }
    }
  }
}

bool DeleteFolderRecursive(base::ListValue &nodes, std::string_view folder_id,
                           bool unpin_children,
                           std::vector<std::string> *removed_ids) {
  for (size_t i = 0; i < nodes.size(); ++i) {
    base::DictValue *d = nodes[i].GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *kind = d->FindString("kind");
    const std::string *id = d->FindString("id");
    if (kind && *kind == "folder" && id && *id == folder_id) {
      if (unpin_children) {
        if (removed_ids) {
          CollectFolderTabIds(*d, *removed_ids);
        }
        nodes.erase(nodes.begin() + static_cast<ptrdiff_t>(i));
      } else {
        base::ListValue promoted;
        if (base::ListValue *ch = d->FindList("children")) {
          promoted = ch->Clone();
        }
        nodes.erase(nodes.begin() + static_cast<ptrdiff_t>(i));
        for (size_t k = 0; k < promoted.size(); ++k) {
          nodes.Insert(nodes.begin() + static_cast<ptrdiff_t>(i + k),
                       std::move(promoted[k]));
        }
      }
      return true;
    }
    if (base::ListValue *ch = d->FindList("children")) {
      if (DeleteFolderRecursive(*ch, folder_id, unpin_children, removed_ids)) {
        return true;
      }
    }
  }
  return false;
}

std::optional<base::TimeDelta> AutoArchiveDuration(const PrefService *prefs) {
  if (!prefs) {
    return std::nullopt;
  }
  const std::string raw = prefs->GetString(kPrefTabsAutoArchive);
  if (raw == "12h") {
    return base::Hours(12);
  }
  if (raw == "24h") {
    return base::Hours(24);
  }
  if (raw == "7d") {
    return base::Days(7);
  }
  return std::nullopt;
}

}  // namespace

base::ListValue LoadPinnedTree(const PrefService *prefs) {
  base::ListValue root;
  if (!prefs) {
    return root;
  }
  const base::ListValue &raw = prefs->GetList(kPrefPinnedItems);
  std::set<std::string> seen;
  size_t total = 0;
  std::vector<base::DictValue> deferred_children;

  for (const base::Value &entry : raw) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    auto norm = NormalizePinnedTreeNode(*d, 0, seen, total, "", "");
    if (!norm) {
      continue;
    }
    const std::string *pid = norm->FindString("parentId");
    if (pid && !pid->empty()) {
      deferred_children.push_back(std::move(*norm));
    } else {
      root.Append(std::move(*norm));
    }
  }

  for (base::DictValue &child : deferred_children) {
    std::string pid;
    if (const std::string *p = child.FindString("parentId")) {
      pid = *p;
    }
    if (pid.empty() || !AttachNodeByParentId(root, child.Clone(), pid, 0)) {
      child.Remove("parentId");
      root.Append(std::move(child));
    }
  }
  StampParentIdRecursive(root, "");
  return root;
}

void SavePinnedTree(PrefService *prefs, const base::ListValue &tree) {
  if (!prefs) {
    return;
  }
  base::ListValue clean = tree.Clone();
  StampParentIdRecursive(clean, "");
  prefs->SetList(kPrefPinnedItems, std::move(clean));
}

base::ListValue LoadPinnedItems(const PrefService *prefs) {
  base::ListValue out;
  base::ListValue tree = LoadPinnedTree(prefs);
  FlattenPinnedTreeTabs(tree, "", out);
  return out;
}

void SavePinnedItems(PrefService *prefs, const base::ListValue &items) {
  if (!prefs) {
    return;
  }
  // Support saving either flat parent-linked items or hierarchical trees cleanly.
  base::ListValue root;
  std::set<std::string> seen;
  size_t total = 0;
  std::vector<base::DictValue> deferred_children;
  for (const base::Value &entry : items) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    auto norm = NormalizePinnedTreeNode(*d, 0, seen, total, "", "");
    if (!norm) {
      continue;
    }
    if (const std::string *pid = norm->FindString("parentId");
        pid && !pid->empty()) {
      deferred_children.push_back(std::move(*norm));
    } else {
      root.Append(std::move(*norm));
    }
  }
  for (base::DictValue &child : deferred_children) {
    std::string pid;
    if (const std::string *p = child.FindString("parentId")) {
      pid = *p;
    }
    if (pid.empty() || !AttachNodeByParentId(root, child.Clone(), pid, 0)) {
      child.Remove("parentId");
      root.Append(std::move(child));
    }
  }
  SavePinnedTree(prefs, root);
}

std::string CreatePinnedFolder(PrefService *prefs, std::string_view title,
                               std::string_view space_id,
                               std::string_view parent_id) {
  if (!prefs) {
    return std::string();
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  std::set<std::string> used;
  CollectAllPinnedIds(tree, used);
  int seq = 1;
  std::string fid;
  do {
    fid = "folder-" + base::NumberToString(seq++);
  } while (used.contains(fid));

  const std::string sp = NormalizeSpaceId(space_id);
  std::string clean_title = SanitizeChromeText(title, 80);
  if (clean_title.empty()) {
    clean_title = "New folder";
  }

  base::DictValue folder;
  folder.Set("id", fid);
  folder.Set("kind", "folder");
  folder.Set("title", std::move(clean_title));
  folder.Set("spaceId", sp);
  folder.Set("expanded", true);
  folder.Set("children", base::ListValue());

  if (!parent_id.empty()) {
    if (AttachNodeByParentId(tree, folder.Clone(), parent_id, 0)) {
      SavePinnedTree(prefs, tree);
      return fid;
    }
  }
  tree.Append(std::move(folder));
  SavePinnedTree(prefs, tree);
  return fid;
}

bool RenamePinnedFolder(PrefService *prefs, std::string_view folder_id,
                        std::string_view title) {
  if (!prefs || folder_id.empty()) {
    return false;
  }
  std::string clean_title = SanitizeChromeText(title, 80);
  if (clean_title.empty()) {
    return false;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  base::DictValue *node = FindPinnedNodeMutable(tree, folder_id);
  const std::string *kind = node ? node->FindString("kind") : nullptr;
  if (!node || !kind || *kind != "folder") {
    return false;
  }
  node->Set("title", std::move(clean_title));
  SavePinnedTree(prefs, tree);
  return true;
}

bool SetPinnedFolderExpanded(PrefService *prefs, std::string_view folder_id,
                             bool expanded) {
  if (!prefs || folder_id.empty()) {
    return false;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  base::DictValue *node = FindPinnedNodeMutable(tree, folder_id);
  const std::string *kind = node ? node->FindString("kind") : nullptr;
  if (!node || !kind || *kind != "folder") {
    return false;
  }
  node->Set("expanded", expanded);
  SavePinnedTree(prefs, tree);
  return true;
}

bool DeletePinnedFolder(PrefService *prefs, std::string_view folder_id,
                        bool unpin_children,
                        std::vector<std::string> *removed_tab_ids) {
  if (!prefs || folder_id.empty()) {
    return false;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  if (!DeleteFolderRecursive(tree, folder_id, unpin_children,
                             removed_tab_ids)) {
    return false;
  }
  SavePinnedTree(prefs, tree);
  return true;
}

bool MovePinnedNode(PrefService *prefs, std::string_view node_id,
                    std::string_view target_parent_id, int to_index,
                    std::string_view space_id_hint) {
  if (!prefs || node_id.empty() || node_id == target_parent_id) {
    return false;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  base::DictValue *existing = FindPinnedNodeMutable(tree, node_id);
  if (!existing) {
    return false;
  }
  if (!target_parent_id.empty() &&
      ContainsPinnedDescendant(*existing, target_parent_id)) {
    return false;
  }
  std::string target_space =
      space_id_hint.empty() ? std::string() : NormalizeSpaceId(space_id_hint);
  if (!target_parent_id.empty()) {
    base::DictValue *parent = FindPinnedNodeMutable(tree, target_parent_id);
    const std::string *pkind = parent ? parent->FindString("kind") : nullptr;
    if (!parent || !pkind || *pkind != "folder") {
      return false;
    }
    if (const std::string *psp = parent->FindString("spaceId")) {
      target_space = NormalizeSpaceId(*psp);
    }
  } else if (target_space.empty()) {
    if (const std::string *sp = existing->FindString("spaceId")) {
      target_space = NormalizeSpaceId(*sp);
    } else {
      target_space = "personal";
    }
  }

  std::optional<base::DictValue> moved =
      ExtractPinnedNodeRecursive(tree, node_id);
  if (!moved) {
    return false;
  }
  RewritePinnedSpaceRecursive(*moved, target_space);

  base::ListValue *dest_list = &tree;
  if (!target_parent_id.empty()) {
    base::DictValue *parent = FindPinnedNodeMutable(tree, target_parent_id);
    if (!parent) {
      return false;
    }
    dest_list = parent->EnsureList("children");
  }
  dest_list->Append(std::move(*moved));
  ReorderInSpaceList(*dest_list, node_id, to_index, target_space);
  SavePinnedTree(prefs, tree);
  return true;
}

std::string UpsertPinnedItemForWebContents(PrefService *prefs,
                                           content::WebContents *wc,
                                           std::string_view space_id,
                                           std::string_view favicon_data_url) {
  if (!prefs || !wc) {
    return std::string();
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  std::string pin_id = GetTabPinId(wc);
  GURL visible = wc->GetVisibleURL();
  GURL ext_url = visible.is_valid() ? visible : GURL("ass://start");
  AssWebUIController::HandleAssURLReverse(&ext_url, nullptr);
  const std::string url_str = SanitizeChromeText(ext_url.spec(), 512);
  std::string title =
      SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
  if (title.empty()) {
    title = ext_url.has_host() ? SanitizeChromeText(ext_url.host(), 120)
                               : "Pinned tab";
  }
  const std::string sp = NormalizeSpaceId(space_id);

  std::set<std::string> used_ids;
  CollectAllPinnedIds(tree, used_ids);
  base::DictValue *existing =
      !pin_id.empty() ? FindPinnedNodeMutable(tree, pin_id) : nullptr;
  if (pin_id.empty()) {
    int seq = 1;
    do {
      pin_id = "pin-" + base::NumberToString(seq++);
    } while (used_ids.contains(pin_id));
  }
  SetTabPinId(wc, pin_id);

  if (existing) {
    existing->Set("kind", "tab");
    existing->Set("url", url_str);
    existing->Set("title", title);
    existing->Set("spaceId", sp);
    if (!favicon_data_url.empty() && favicon_data_url.size() <= 16384 &&
        base::StartsWith(favicon_data_url, "data:image/",
                         base::CompareCase::SENSITIVE)) {
      existing->Set("favicon", favicon_data_url);
    }
  } else {
    base::DictValue item;
    item.Set("id", pin_id);
    item.Set("kind", "tab");
    item.Set("url", url_str);
    item.Set("title", title);
    item.Set("spaceId", sp);
    if (!favicon_data_url.empty() && favicon_data_url.size() <= 16384 &&
        base::StartsWith(favicon_data_url, "data:image/",
                         base::CompareCase::SENSITIVE)) {
      item.Set("favicon", favicon_data_url);
    }
    tree.Append(std::move(item));
  }
  SavePinnedTree(prefs, tree);
  return pin_id;
}

void SyncPinnedItemMetadata(PrefService *prefs, content::WebContents *wc,
                            std::string_view space_id,
                            std::string_view favicon_data_url) {
  if (!prefs || !wc) {
    return;
  }
  const std::string pin_id = GetTabPinId(wc);
  if (pin_id.empty()) {
    return;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  base::DictValue *d = FindPinnedNodeMutable(tree, pin_id);
  if (!d) {
    return;
  }
  GURL visible = wc->GetVisibleURL();
  GURL ext_url = visible.is_valid() ? visible : GURL("ass://start");
  AssWebUIController::HandleAssURLReverse(&ext_url, nullptr);
  const std::string next_url = SanitizeChromeText(ext_url.spec(), 512);
  std::string next_title =
      SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
  if (next_title.empty()) {
    next_title = ext_url.has_host() ? SanitizeChromeText(ext_url.host(), 120)
                                    : "Pinned tab";
  }
  const std::string next_sp = NormalizeSpaceId(space_id);
  const std::string next_fav =
      (!favicon_data_url.empty() && favicon_data_url.size() <= 16384 &&
       base::StartsWith(favicon_data_url, "data:image/",
                        base::CompareCase::SENSITIVE))
          ? std::string(favicon_data_url)
          : std::string();

  bool changed = false;
  auto update_str = [&](const char *key, const std::string &val) {
    const std::string *cur = d->FindString(key);
    if (!cur || *cur != val) {
      d->Set(key, val);
      changed = true;
    }
  };
  update_str("url", next_url);
  update_str("title", next_title);
  update_str("spaceId", next_sp);
  if (!next_fav.empty()) {
    update_str("favicon", next_fav);
  }
  if (changed) {
    SavePinnedTree(prefs, tree);
  }
}

bool RemovePinnedItem(PrefService *prefs, std::string_view pin_id) {
  if (!prefs || pin_id.empty()) {
    return false;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  if (!ExtractPinnedNodeRecursive(tree, pin_id).has_value()) {
    return false;
  }
  SavePinnedTree(prefs, tree);
  return true;
}

bool ReorderPinnedItem(PrefService *prefs, std::string_view pin_id,
                       int to_index) {
  if (!prefs || pin_id.empty()) {
    return false;
  }
  base::ListValue tree = LoadPinnedTree(prefs);
  base::ListValue *container = nullptr;
  base::DictValue *node =
      FindPinnedNodeMutable(tree, pin_id, nullptr, &container);
  if (!node || !container) {
    return false;
  }
  const std::string *sp = node->FindString("spaceId");
  const std::string target_space = NormalizeSpaceId(sp ? *sp : "personal");
  if (!ReorderInSpaceList(*container, pin_id, to_index, target_space)) {
    return false;
  }
  SavePinnedTree(prefs, tree);
  return true;
}

content::WebContents *FindWebContentsForPinId(TabStripModel *model,
                                              std::string_view pin_id) {
  if (!model || pin_id.empty()) {
    return nullptr;
  }
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (wc && GetTabPinId(wc) == pin_id) {
      return wc;
    }
  }
  return nullptr;
}

content::WebContents *ActivateOrOpenPinnedItem(BrowserWindowInterface *browser,
                                               std::string_view pin_id) {
  if (!browser || !browser->GetProfile() ||
      browser->GetProfile()->IsOffTheRecord() || !browser->GetTabStripModel() ||
      pin_id.empty()) {
    return nullptr;
  }
  Profile *profile = browser->GetProfile();
  PrefService *prefs = profile->GetPrefs();
  TabStripModel *model = browser->GetTabStripModel();
  if (!prefs) {
    return nullptr;
  }
  if (content::WebContents *existing = FindWebContentsForPinId(model, pin_id)) {
    const std::string space_id = GetOrAssignTabSpace(existing, "personal");
    if (!space_id.empty()) {
      SwitchBrowserToSpace(browser, space_id);
    }
    const int idx = model->GetIndexOfWebContents(existing);
    if (idx != TabStripModel::kNoTab) {
      model->ActivateTabAt(idx);
    }
    return existing;
  }

  base::ListValue items = LoadPinnedItems(prefs);
  const base::DictValue *found = nullptr;
  for (const base::Value &v : items) {
    const base::DictValue *d = v.GetIfDict();
    const std::string *id = d ? d->FindString("id") : nullptr;
    if (id && *id == pin_id) {
      found = d;
      break;
    }
  }
  if (!found) {
    return nullptr;
  }

  const std::string *raw_url = found->FindString("url");
  const std::string *raw_space = found->FindString("spaceId");
  GURL target = raw_url ? GURL(*raw_url) : GURL("ass://start");
  if (!target.is_valid()) {
    target = GURL("chrome://newtab/");
  }
  GURL internal_url = target;
  AssWebUIController::HandleAssURLRewrite(&internal_url, profile);

  const std::string space_id =
      NormalizeSpaceId(raw_space ? *raw_space : "personal");
  const std::optional<content::StoragePartitionConfig> cfg =
      ShouldUseDefaultPartition(internal_url)
          ? std::nullopt
          : PartitionConfigForSpace(profile, space_id);
  scoped_refptr<content::SiteInstance> si =
      cfg.has_value()
          ? content::SiteInstance::CreateForFixedStoragePartition(
                profile, internal_url, *cfg)
          : content::SiteInstance::CreateForURL(profile, internal_url);

  content::WebContents::CreateParams create_params(profile, si);
  std::unique_ptr<content::WebContents> created =
      content::WebContents::Create(create_params);
  content::WebContents *wc = created.get();
  SetTabSpace(wc, space_id);
  SetTabPinId(wc, pin_id);

  const int insert_at = model->IndexOfFirstNonPinnedTab();
  model->InsertWebContentsAt(insert_at, std::move(created),
                             AddTabTypes::ADD_ACTIVE | AddTabTypes::ADD_PINNED);
  wc->GetController().LoadURL(internal_url, content::Referrer(),
                              ui::PAGE_TRANSITION_AUTO_BOOKMARK, std::string());
  SwitchBrowserToSpace(browser, space_id);
  const int final_idx = model->GetIndexOfWebContents(wc);
  if (final_idx != TabStripModel::kNoTab) {
    model->ActivateTabAt(final_idx);
  }
  return wc;
}

bool ActivateExistingSpaceTab(BrowserWindowInterface *b, const GURL &target) {
  if (!b || !b->GetTabStripModel() || !target.is_valid()) {
    return false;
  }
  Profile *profile = b->GetProfile();
  if (!profile || profile->IsOffTheRecord()) {
    return false;
  }
  PrefService *prefs = profile->GetPrefs();
  if (!prefs || !prefs->GetBoolean(kPrefTabsDuplicateShield)) {
    return false;
  }
  const std::string active_space =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  TabStripModel *model = b->GetTabStripModel();
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (!wc) {
      continue;
    }
    if (GetOrAssignTabSpace(wc, active_space) != active_space) {
      continue;
    }
    const GURL &cur = wc->GetVisibleURL();
    if (cur.is_valid() && cur == target) {
      model->ActivateTabAt(i);
      return true;
    }
  }
  return false;
}

void SwitchBrowserToSpace(BrowserWindowInterface *b, std::string_view space_id,
                          content::WebContents *preferred_active) {
  if (!b || !b->GetProfile() || !b->GetProfile()->GetPrefs() ||
      !b->GetTabStripModel() || b->GetProfile()->IsOffTheRecord()) {
    return;
  }
  PrefService *prefs = b->GetProfile()->GetPrefs();
  std::string target = NormalizeSpaceId(space_id);

  bool valid = false;
  base::ListValue spaces = LoadSpacesListWithDraft(prefs);
  for (const base::Value &item : spaces) {
    if (const base::DictValue *sp = item.GetIfDict()) {
      if (const std::string *id = sp->FindString("id"); id && *id == target) {
        valid = true;
        break;
      }
    }
  }
  if (!valid) {
    std::string fallback;
    for (const base::Value &item : spaces) {
      const base::DictValue *sp = item.GetIfDict();
      const std::string *id = sp ? sp->FindString("id") : nullptr;
      if (!id || id->empty()) {
        continue;
      }
      if (*id == "personal") {
        fallback = "personal";
        break;
      }
      const bool is_agent =
          (*id == kAgentSpaceId) || sp->FindBool("isAgentSpace").value_or(false);
      if (fallback.empty() && !is_agent) {
        fallback = *id;
      }
    }
    if (fallback.empty() && !spaces.empty()) {
      if (const base::DictValue *sp = spaces[0].GetIfDict()) {
        if (const std::string *id = sp->FindString("id"); id && !id->empty()) {
          fallback = *id;
        }
      }
    }
    target = fallback.empty() ? "personal" : fallback;
  }

  auto profile_id_in_spaces = [&](std::string_view sid_raw) -> std::string {
    const std::string norm = NormalizeSpaceId(sid_raw);
    for (const base::Value &item : spaces) {
      const base::DictValue *sp = item.GetIfDict();
      const std::string *sid = sp ? sp->FindString("id") : nullptr;
      if (sid && *sid == norm) {
        if (const std::string *prof = sp->FindString("profileLabel");
            prof && !prof->empty()) {
          std::string id = NormalizeProfileId(*prof);
          return id.empty() ? "personal" : id;
        }
        break;
      }
    }
    return "personal";
  };

  base::AutoReset<bool> batch_guard(&g_space_switch_batch_active, true);
  const std::string raw_prev_space = prefs->GetString(kPrefActiveSpace);
  const std::string prev_profile_id = profile_id_in_spaces(raw_prev_space);
  const bool space_changed = (raw_prev_space != target);
  prefs->SetString(kPrefActiveSpace, target);
  struct SpaceSwitchFinalize {
    BrowserWindowInterface *browser;
    std::string target_space;
    bool changed;
    ~SpaceSwitchFinalize() {
      FreezeInactiveSpaceTabs(browser, target_space);
      if (changed && browser) {
        ScheduleBackgroundSleepSweep(browser->GetProfile(), /*fast=*/true);
      }
    }
  } switch_finalize{b, target, space_changed};
  const std::string next_profile_id = profile_id_in_spaces(target);
  if (prev_profile_id != next_profile_id ||
      HasPendingExtensionSync(b->GetProfile())) {
    ScheduleSyncExtensionsForActiveProfile(b->GetProfile());
  }
  if (space_changed) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&NotifyMacSpacesMenuChanged));
  }

  TabStripModel *model = b->GetTabStripModel();
  if (preferred_active) {
    const int pref_idx = model->GetIndexOfWebContents(preferred_active);
    if (pref_idx != TabStripModel::kNoTab) {
      model->ActivateTabAt(pref_idx);
      return;
    }
  }

  int target_idx = -1;
  int active_idx = model->active_index();
  if (active_idx >= 0 && active_idx < model->count()) {
    content::WebContents *cur = model->GetWebContentsAt(active_idx);
    if (cur && !model->IsTabPinned(active_idx) &&
        !IsAssBlankStartUrl(cur->GetVisibleURL())) {
      TouchTabSpaceActivity(cur);
      const std::string prev_fallback =
          (raw_prev_space.empty() || raw_prev_space == kDraftSpaceId)
              ? std::string("personal")
              : NormalizeSpaceId(raw_prev_space);
      if (GetOrAssignTabSpace(cur, prev_fallback) == target) {
        return;
      }
    }
  }
  uint64_t best_seq = 0;
  for (int i = 0; i < model->count(); ++i) {
    if (model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (wc && !IsAssBlankStartUrl(wc->GetVisibleURL()) &&
        GetOrAssignTabSpace(wc, "personal") == target) {
      auto *data = static_cast<SpaceTabUserData *>(
          wc->GetUserData(kSpaceTabUserDataKey));
      const uint64_t seq = data ? data->last_active_seq : 0;
      if (target_idx < 0 || seq > best_seq) {
        target_idx = i;
        best_seq = seq;
      }
    }
  }
  if (target_idx >= 0) {
    TouchTabSpaceActivity(model->GetWebContentsAt(target_idx));
    model->ActivateTabAt(target_idx);
    return;
  }

  const SkColor page_bg = ResolveActiveSpacePageBackground(b->GetProfile());
  int start_idx = FindSharedStartTab(model);
  if (start_idx >= 0) {
    if (content::WebContents *start_wc = model->GetWebContentsAt(start_idx)) {
      start_wc->SetPageBaseBackgroundColor(page_bg);
      if (content::RenderWidgetHostView *rwhv =
              start_wc->GetRenderWidgetHostView()) {
        rwhv->SetBackgroundColor(page_bg);
      }
      if (content::RenderFrameHost *rfh = start_wc->GetPrimaryMainFrame()) {
        if (content::RenderWidgetHostView *rwhv = rfh->GetView()) {
          rwhv->SetBackgroundColor(page_bg);
        }
      }
    }
    model->ActivateTabAt(start_idx);
    return;
  }

  GURL start_url("chrome://newtab/");
  GURL internal_url = start_url;
  AssWebUIController::HandleAssURLRewrite(&internal_url, b->GetProfile());
  scoped_refptr<content::SiteInstance> si =
      content::SiteInstance::CreateForURL(b->GetProfile(), internal_url);
  content::WebContents::CreateParams create_params(b->GetProfile(), si);
  std::unique_ptr<content::WebContents> created_owned =
      content::WebContents::Create(create_params);
  content::WebContents *created = created_owned.get();
  if (!created) {
    return;
  }
  SetTabSpace(created, target);
  created->SetPageBaseBackgroundColor(page_bg);
  model->InsertWebContentsAt(model->count(), std::move(created_owned),
                             AddTabTypes::ADD_ACTIVE);
  if (content::RenderWidgetHostView *rwhv =
          created->GetRenderWidgetHostView()) {
    rwhv->SetBackgroundColor(page_bg);
  }
  if (content::RenderFrameHost *rfh = created->GetPrimaryMainFrame()) {
    if (content::RenderWidgetHostView *rwhv = rfh->GetView()) {
      rwhv->SetBackgroundColor(page_bg);
    }
  }
  created->GetController().LoadURL(internal_url, content::Referrer(),
                                   ui::PAGE_TRANSITION_TYPED, std::string());
}

scoped_refptr<content::SiteInstance>
ResolveSiteInstanceForAssNavigation(BrowserWindowInterface *browser,
                                    content::WebContents *source_contents,
                                    const GURL &target_url) {
  if (!browser || !browser->GetProfile() ||
      browser->GetProfile()->IsOffTheRecord() ||
      ShouldUseDefaultPartition(target_url)) {
    return nullptr;
  }
  Profile *profile = browser->GetProfile();
  PrefService *prefs = profile->GetPrefs();
  if (!prefs) {
    return nullptr;
  }
  std::string space_id = NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  if (source_contents) {
    space_id = GetOrAssignTabSpace(source_contents, space_id);
  }
  if (target_url.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ResolveAirTrafficSpace(profile, target_url);
        atc_space && !atc_space->empty()) {
      space_id = *atc_space;
    }
  }
  std::optional<content::StoragePartitionConfig> cfg =
      PartitionConfigForSpace(profile, space_id);
  if (!cfg.has_value()) {
    return nullptr;
  }
  return content::SiteInstance::CreateForFixedStoragePartition(
      profile, target_url, *cfg);
}

namespace {

content::WebContents *MoveOrAssignTabToSpaceInternal(
    BrowserWindowInterface *browser,
    int tab_index,
    std::string_view target_space_id,
    const GURL *override_navigate_url,
    bool switch_space,
    base::OnceCallback<void(content::WebContents *)> before_load) {
  if (!browser || !browser->GetTabStripModel() || !browser->GetProfile() ||
      browser->GetProfile()->IsOffTheRecord()) {
    return nullptr;
  }
  Profile *profile = browser->GetProfile();
  TabStripModel *model = browser->GetTabStripModel();
  if (tab_index < 0 || tab_index >= model->count()) {
    return nullptr;
  }

  content::WebContents *wc = model->GetWebContentsAt(tab_index);
  if (!wc) {
    return nullptr;
  }

  const std::string normalized_target = NormalizeSpaceId(target_space_id);
  const std::string prev_space = GetOrAssignTabSpace(wc, normalized_target);

  if (prev_space != normalized_target) {
    if (model->IsTabPinned(tab_index)) {
      model->SetTabPinned(tab_index, false);
      tab_index = model->GetIndexOfWebContents(wc);
      if (tab_index == TabStripModel::kNoTab) {
        return nullptr;
      }
    }
    if (std::optional<split_tabs::SplitTabId> split =
            model->GetSplitForTab(tab_index)) {
      model->RemoveSplit(*split);
      tab_index = model->GetIndexOfWebContents(wc);
      if (tab_index == TabStripModel::kNoTab) {
        return nullptr;
      }
    }
  }

  GURL dest_url =
      override_navigate_url && override_navigate_url->is_valid()
          ? *override_navigate_url
          : (wc->GetVisibleURL().is_valid() ? wc->GetVisibleURL()
                                            : wc->GetLastCommittedURL());

  const std::optional<content::StoragePartitionConfig> target_cfg =
      PartitionConfigForSpace(profile, normalized_target);

  content::WebContents *result_wc = wc;
  if (!ShouldUseDefaultPartition(dest_url) && wc->GetSiteInstance() &&
      !PartitionConfigsMatch(wc->GetSiteInstance()
                                 ->GetSecurityPrincipal()
                                 .GetStoragePartitionConfig(),
                             target_cfg)) {
    scoped_refptr<content::SiteInstance> new_si =
        target_cfg.has_value()
            ? content::SiteInstance::CreateForFixedStoragePartition(
                  profile, dest_url, *target_cfg)
            : content::SiteInstance::CreateForURL(profile, dest_url);
    content::WebContents::CreateParams create_params(profile, new_si);
    std::string existing_pin = GetTabPinId(wc);
    std::unique_ptr<content::WebContents> fresh =
        content::WebContents::Create(create_params);
    content::WebContents *fresh_raw = fresh.get();
    SetTabSpace(fresh_raw, normalized_target);
    if (!existing_pin.empty()) {
      SetTabPinId(fresh_raw, existing_pin);
    }
    const bool was_active = (model->active_index() == tab_index);
    const bool was_pinned = model->IsTabPinned(tab_index);
    const bool keep_active =
        was_active && (switch_space || override_navigate_url != nullptr ||
                       prev_space == normalized_target);
    const int add_flags =
        (keep_active ? AddTabTypes::ADD_ACTIVE : 0) |
        (was_pinned ? AddTabTypes::ADD_PINNED : 0);
    const int inserted_idx =
        model->InsertWebContentsAt(tab_index, std::move(fresh), add_flags);
    // Tag the fresh WebContents strictly BEFORE LoadURL so navigation throttles
    // enforce scope/domain allowlist on the initial request and any redirects.
    if (before_load) {
      std::move(before_load).Run(fresh_raw);
    }
    fresh_raw->GetController().LoadURL(dest_url, content::Referrer(),
                                       override_navigate_url
                                           ? ui::PAGE_TRANSITION_TYPED
                                           : ui::PAGE_TRANSITION_LINK,
                                       std::string());
    // Detach and delete the old WebContents synchronously so cross-profile
    // Space drops never leave an async-unloading duplicate tab behind.
    const int old_idx = model->GetIndexOfWebContents(wc);
    if (old_idx != TabStripModel::kNoTab && old_idx != inserted_idx) {
      model->DetachAndDeleteWebContentsAt(old_idx);
    }
    result_wc = fresh_raw;
  } else {
    SetTabSpace(wc, normalized_target);
    if (override_navigate_url && override_navigate_url->is_valid()) {
      wc->GetController().LoadURL(*override_navigate_url, content::Referrer(),
                                  ui::PAGE_TRANSITION_TYPED, std::string());
    }
  }

  // Close any stray blank Start placeholder tab in the target Space when
  // moving a real tab into it so the Space cleanly holds the moved tab.
  if (result_wc && !IsAssBlankStartUrl(dest_url)) {
    std::vector<content::WebContents *> blank_placeholders;
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *candidate = model->GetWebContentsAt(i);
      if (!candidate || candidate == result_wc || model->IsTabPinned(i)) {
        continue;
      }
      if (IsAssBlankStartUrl(candidate->GetVisibleURL()) &&
          GetOrAssignTabSpace(candidate, "personal") == normalized_target) {
        blank_placeholders.push_back(candidate);
      }
    }
    for (content::WebContents *ph : blank_placeholders) {
      if (model->count() <= 1) {
        break;
      }
      const int ph_idx = model->GetIndexOfWebContents(ph);
      if (ph_idx != TabStripModel::kNoTab) {
        model->CloseWebContentsAt(ph_idx, TabCloseTypes::CLOSE_NONE);
      }
    }
  }

  if (result_wc && dest_url.is_valid() && dest_url.SchemeIsHTTPOrHTTPS()) {
    SetTabAtcLastRoutedUrl(result_wc, dest_url.spec());
  }
  if (switch_space) {
    SwitchBrowserToSpace(browser, normalized_target, result_wc);
  }
  return result_wc;
}

}  // namespace

content::WebContents *MoveOrAssignTabToSpace(BrowserWindowInterface *browser,
                                             int tab_index,
                                             std::string_view target_space_id,
                                             const GURL *override_navigate_url,
                                             bool switch_space) {
  return MoveOrAssignTabToSpaceInternal(browser, tab_index, target_space_id,
                                        override_navigate_url, switch_space,
                                        base::NullCallback());
}

bool SelectSpaceByIndex(BrowserWindowInterface *browser, int zero_based_index) {
  if (!browser || !browser->GetProfile() ||
      !browser->GetProfile()->GetPrefs() || zero_based_index < 0 ||
      browser->GetProfile()->IsOffTheRecord()) {
    return false;
  }
  base::ListValue spaces =
      LoadSpacesListWithDraft(browser->GetProfile()->GetPrefs());
  if (static_cast<size_t>(zero_based_index) >= spaces.size()) {
    return false;
  }
  const base::DictValue *sp = spaces[zero_based_index].GetIfDict();
  const std::string *sid = sp ? sp->FindString("id") : nullptr;
  if (!sid) {
    return false;
  }
  SwitchBrowserToSpace(browser, *sid);
  return true;
}

bool SelectAdjacentSpace(BrowserWindowInterface *browser, bool forward) {
  if (!browser || !browser->GetProfile() ||
      !browser->GetProfile()->GetPrefs() ||
      browser->GetProfile()->IsOffTheRecord()) {
    return false;
  }
  PrefService *prefs = browser->GetProfile()->GetPrefs();
  base::ListValue spaces = LoadSpacesList(prefs);
  if (spaces.size() < 2) {
    return false;
  }
  const std::string active =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  size_t cur = 0;
  for (size_t i = 0; i < spaces.size(); ++i) {
    const base::DictValue *sp = spaces[i].GetIfDict();
    const std::string *sid = sp ? sp->FindString("id") : nullptr;
    if (sid && *sid == active) {
      cur = i;
      break;
    }
  }
  const size_t next_idx = forward ? (cur + 1) % spaces.size()
                                  : (cur + spaces.size() - 1) % spaces.size();
  const base::DictValue *next_sp = spaces[next_idx].GetIfDict();
  const std::string *next_id = next_sp ? next_sp->FindString("id") : nullptr;
  if (!next_id) {
    return false;
  }
  SwitchBrowserToSpace(browser, *next_id);
  return true;
}

namespace {

std::vector<int>
CollectVisibleSpaceTabIndices(BrowserWindowInterface *browser) {
  std::vector<int> indices;
  if (!browser || !browser->GetProfile() || !browser->GetTabStripModel()) {
    return indices;
  }
  TabStripModel *model = browser->GetTabStripModel();
  const bool is_private = browser->GetProfile()->IsOffTheRecord();
  std::string active_space = "personal";
  if (!is_private && browser->GetProfile()->GetPrefs()) {
    active_space = NormalizeSpaceId(
        browser->GetProfile()->GetPrefs()->GetString(kPrefActiveSpace));
  }
  for (int pass = 0; pass < 2; ++pass) {
    const bool want_pinned = (pass == 0);
    for (int i = 0; i < model->count(); ++i) {
      if (model->IsTabPinned(i) != want_pinned) {
        continue;
      }
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc || IsAssBlankStartUrl(wc->GetVisibleURL())) {
        continue;
      }
      if (!is_private && GetOrAssignTabSpace(wc, "personal") != active_space) {
        continue;
      }
      indices.push_back(i);
    }
  }
  return indices;
}

bool CollectOtherClosableTabsInSpace(const BrowserWindowInterface *browser,
                                     int keep_index,
                                     std::vector<int> *out_indices) {
  if (!browser || !browser->GetProfile() || !browser->GetTabStripModel()) {
    return false;
  }
  const TabStripModel *model = browser->GetTabStripModel();
  if (keep_index < 0) {
    keep_index = model->active_index();
  }
  if (keep_index < 0 || keep_index >= model->count()) {
    return false;
  }
  const Profile *profile = browser->GetProfile();
  const bool is_private = profile->IsOffTheRecord();
  std::string target_space = "personal";
  if (!is_private) {
    const std::string active_space =
        profile->GetPrefs()
            ? NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace))
            : "personal";
    content::WebContents *keep_wc = model->GetWebContentsAt(keep_index);
    if (keep_wc && !IsAssBlankStartUrl(keep_wc->GetVisibleURL())) {
      if (const auto *data = static_cast<const SpaceTabUserData *>(
              keep_wc->GetUserData(kSpaceTabUserDataKey))) {
        target_space = data->space_id;
      } else {
        target_space = active_space;
      }
    } else {
      target_space = active_space;
    }
  }
  bool found = false;
  for (int i = model->count() - 1; i >= 0; --i) {
    if (i == keep_index || model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (!wc || IsAssBlankStartUrl(wc->GetVisibleURL())) {
      continue;
    }
    std::string tab_space = target_space;
    if (!is_private) {
      if (const auto *data = static_cast<const SpaceTabUserData *>(
              wc->GetUserData(kSpaceTabUserDataKey))) {
        tab_space = data->space_id;
      }
    }
    if (is_private || tab_space == target_space) {
      found = true;
      if (out_indices) {
        out_indices->push_back(i);
      } else {
        return true;
      }
    }
  }
  return found;
}

} // namespace

bool SelectSpaceTabBySlot(BrowserWindowInterface *browser, int slot,
                          bool last) {
  if (!browser || !browser->GetProfile() || !browser->GetTabStripModel()) {
    return false;
  }
  if (!browser->GetProfile()->IsOffTheRecord() &&
      !browser->GetProfile()->GetPrefs()) {
    return false;
  }
  std::vector<int> indices = CollectVisibleSpaceTabIndices(browser);
  if (indices.empty()) {
    if (browser->GetProfile()->IsOffTheRecord()) {
      return browser->GetTabStripModel()->count() > 0;
    }
    return true;
  }
  if (last) {
    browser->GetTabStripModel()->ActivateTabAt(indices.back());
    return true;
  }
  if (slot >= 0 && static_cast<size_t>(slot) < indices.size()) {
    browser->GetTabStripModel()->ActivateTabAt(indices[slot]);
    return true;
  }
  return true;
}

bool SelectAdjacentSpaceTab(BrowserWindowInterface *browser, bool forward) {
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  std::vector<int> indices = CollectVisibleSpaceTabIndices(browser);
  if (indices.empty()) {
    return false;
  }
  const int active = model->active_index();
  auto it = std::find(indices.begin(), indices.end(), active);
  if (it == indices.end()) {
    model->ActivateTabAt(forward ? indices.front() : indices.back());
    return true;
  }
  if (indices.size() == 1) {
    return true;
  }
  const size_t pos = static_cast<size_t>(it - indices.begin());
  const size_t next_pos = forward ? (pos + 1) % indices.size()
                                  : (pos + indices.size() - 1) % indices.size();
  model->ActivateTabAt(indices[next_pos]);
  return true;
}

bool ToggleTabPinnedAt(BrowserWindowInterface *browser, int tab_index) {
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  if (tab_index < 0 || tab_index >= model->count()) {
    return false;
  }
  content::WebContents *wc = model->GetWebContentsAt(tab_index);
  if (!wc || IsAssBlankStartUrl(wc->GetVisibleURL())) {
    return false;
  }
  const bool pinned = model->IsTabPinned(tab_index);
  Profile *profile = browser->GetProfile();
  if (profile && !profile->IsOffTheRecord() && profile->GetPrefs()) {
    if (!pinned) {
      const std::string sp = GetOrAssignTabSpace(wc, "personal");
      UpsertPinnedItemForWebContents(profile->GetPrefs(), wc, sp,
                                     EncodeFaviconDataUrl(wc));
    } else {
      const std::string pid = GetTabPinId(wc);
      if (!pid.empty()) {
        RemovePinnedItem(profile->GetPrefs(), pid);
      }
      SetTabPinId(wc, "");
    }
  }
  model->SetTabPinned(tab_index, !pinned);
  return true;
}

bool CanCloseOtherTabsInSpace(const BrowserWindowInterface *browser,
                              int keep_index) {
  return CollectOtherClosableTabsInSpace(browser, keep_index, nullptr);
}

bool CloseOtherTabsInSpace(BrowserWindowInterface *browser, int keep_index) {
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  std::vector<int> indices;
  if (!CollectOtherClosableTabsInSpace(browser, keep_index, &indices)) {
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  for (int idx : indices) {
    model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_USER_GESTURE);
  }
  return true;
}

void PrepareCloseActiveTabInSpace(BrowserWindowInterface *browser) {
  if (!browser ||
      browser->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
      !browser->GetProfile() || browser->GetProfile()->IsOffTheRecord() ||
      !browser->GetProfile()->GetPrefs() || !browser->GetTabStripModel()) {
    return;
  }
  TabStripModel *model = browser->GetTabStripModel();
  const int active_idx = model->active_index();
  content::WebContents *active_wc = model->GetWebContentsAt(active_idx);
  if (!active_wc || IsAssBlankStartUrl(active_wc->GetVisibleURL())) {
    return;
  }
  const std::string active_space = NormalizeSpaceId(
      browser->GetProfile()->GetPrefs()->GetString(kPrefActiveSpace));
  int remaining_in_space = 0;
  for (int i = 0; i < model->count(); ++i) {
    if (i == active_idx || model->IsTabPinned(i)) {
      continue;
    }
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (wc && GetOrAssignTabSpace(wc, active_space) == active_space) {
      ++remaining_in_space;
    }
  }
  if (remaining_in_space > 0) {
    return;
  }
  const int shared_start = FindSharedStartTab(model);
  if (shared_start >= 0 && shared_start != active_idx) {
    SetTabSpace(model->GetWebContentsAt(shared_start), active_space);
    return;
  }
  NavigateParams params(browser, GURL("chrome://newtab/"),
                        ui::PAGE_TRANSITION_TYPED);
  params.disposition = WindowOpenDisposition::kNewBackgroundTab;
  Navigate(&params);
  if (content::WebContents *created = params.navigated_or_inserted_contents) {
    SetTabSpace(created, active_space);
  }
}

namespace {

struct DraftSpaceEntry {
  std::string previous_space_id;
  base::DictValue draft;
};

std::unordered_map<const PrefService *, DraftSpaceEntry> &DraftEntries() {
  static base::NoDestructor<
      std::unordered_map<const PrefService *, DraftSpaceEntry>>
      entries;
  return *entries;
}

Profile *FindProfileForPrefs(const PrefService *prefs) {
  // Resolved via owning browser at write entry points; notifications use
  // passed Profile*.
  (void)prefs;
  return nullptr;
}

std::string PickUnusedDraftIcon(const base::ListValue &spaces) {
  static constexpr const char *kIcons[] = {
      "circle", "briefcase", "sparkle", "code",  "book",   "globe",
      "layers", "terminal",  "compass", "flame", "star",   "folder",
      "home",   "heart",     "bolt",    "music", "camera", "pen",
      "shield", "rocket",    "leaf",    "sun",   "moon",   "cloud",
  };
  std::set<std::string> used;
  for (const base::Value &v : spaces) {
    if (const base::DictValue *d = v.GetIfDict()) {
      if (const std::string *ico = d->FindString("icon")) {
        used.insert(*ico);
      }
    }
  }
  for (const char *cand : kIcons) {
    if (!used.contains(cand)) {
      return cand;
    }
  }
  return "sparkle";
}

void ApplyDraftPatch(base::DictValue *draft, const base::DictValue &patch) {
  if (!draft) {
    return;
  }
  if (const std::string *raw_name = patch.FindString("name")) {
    std::string clean_name = SanitizeSpaceLabel(*raw_name, 24);
    if (!clean_name.empty()) {
      draft->Set("name", clean_name);
    }
  }
  if (const std::string *icon = patch.FindString("icon");
      icon && !icon->empty()) {
    draft->Set("icon", SanitizeChromeText(*icon, 20));
  }
  if (const std::string *prof = patch.FindString("profileLabel");
      prof && !prof->empty()) {
    std::string clean_prof = SanitizeSpaceLabel(*prof, 24);
    if (!clean_prof.empty()) {
      draft->Set("profileLabel", clean_prof);
    }
  }
  if (const std::string *tid = patch.FindString("themeId");
      tid && !tid->empty()) {
    std::string clean_tid = SanitizeChromeText(*tid, 20);
    draft->Set("themeId", clean_tid);
    if (clean_tid == "custom") {
      const std::string *ci = patch.FindString("customInk");
      const std::string *cg = patch.FindString("customGround");
      if (ci && cg) {
        auto ink = AssWebUIController::ParseHexColor(*ci);
        auto ground = AssWebUIController::ParseHexColor(*cg);
        if (ink && ground &&
            AssWebUIController::ContrastRatio(*ink, *ground) >=
                kContrastFloor) {
          draft->Set("customInk", base::ToLowerASCII(*ci));
          draft->Set("customGround", base::ToLowerASCII(*cg));
          if (const std::string *ca = patch.FindString("customArtInk");
              ca && AssWebUIController::ParseHexColor(*ca)) {
            draft->Set("customArtInk", base::ToLowerASCII(*ca));
          } else {
            draft->Remove("customArtInk");
          }
          if (const std::string *cb = patch.FindString("customButton");
              cb && AssWebUIController::ParseHexColor(*cb)) {
            draft->Set("customButton", base::ToLowerASCII(*cb));
          } else {
            draft->Remove("customButton");
          }
        }
      }
    } else {
      draft->Remove("customInk");
      draft->Remove("customGround");
      draft->Remove("customArtInk");
      draft->Remove("customButton");
    }
  }
  if (const base::DictValue *start_art = patch.FindDict("startArt")) {
    base::DictValue merged = start_art->Clone();
    if (!merged.Find("imageDataUrl")) {
      if (const base::DictValue *prev_art = draft->FindDict("startArt")) {
        if (const std::string *prev_photo =
                prev_art->FindString("imageDataUrl")) {
          merged.Set("imageDataUrl", *prev_photo);
        }
      }
    }
    draft->Set("startArt", SanitizeStartArtDict(merged));
  }
  if (std::optional<bool> allow_agents = patch.FindBool("allowAgents")) {
    draft->Set("allowAgents", *allow_agents);
  }
}

std::string GetAssignedTabSpace(const content::WebContents *wc) {
  auto *data = wc ? static_cast<const SpaceTabUserData *>(
                        wc->GetUserData(kSpaceTabUserDataKey))
                  : nullptr;
  return data ? data->space_id : std::string();
}

void CleanupDraftTabsInProfile(Profile *profile,
                               std::string_view fallback_space) {
  if (!profile) {
    return;
  }
  auto *collection = ProfileBrowserCollection::GetForProfile(profile);
  if (!collection) {
    return;
  }
  collection->ForEach([&](BrowserWindowInterface *b) {
    TabStripModel *model = b ? b->GetTabStripModel() : nullptr;
    if (!model) {
      return true;
    }
    for (int i = model->count() - 1; i >= 0; --i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      if (GetAssignedTabSpace(wc) == kDraftSpaceId) {
        if (IsAssBlankStartUrl(wc->GetVisibleURL()) && model->count() > 1) {
          model->CloseWebContentsAt(i, TabCloseTypes::CLOSE_USER_GESTURE);
        } else {
          SetTabSpace(wc, fallback_space);
        }
      }
    }
    return true;
  });
}

void ReassignDraftTabsInProfile(Profile *profile, std::string_view target_id) {
  if (!profile) {
    return;
  }
  auto *collection = ProfileBrowserCollection::GetForProfile(profile);
  if (!collection) {
    return;
  }
  collection->ForEach([&](BrowserWindowInterface *b) {
    TabStripModel *model = b ? b->GetTabStripModel() : nullptr;
    if (!model) {
      return true;
    }
    for (int i = 0; i < model->count(); ++i) {
      if (content::WebContents *wc = model->GetWebContentsAt(i)) {
        if (GetAssignedTabSpace(wc) == kDraftSpaceId) {
          SetTabSpace(wc, target_id);
        }
      }
    }
    return true;
  });
}

} // namespace

base::ListValue LoadSpacesListWithDraft(const PrefService *prefs) {
  base::ListValue list = LoadSpacesList(prefs);
  if (auto draft = GetDraftSpace(prefs)) {
    list.Append(std::move(*draft));
  }
  return list;
}

bool ReorderSpaces(PrefService *prefs,
                   const std::vector<std::string> &ordered_ids) {
  if (!prefs) {
    return false;
  }
  base::ListValue existing = LoadSpacesList(prefs);
  if (existing.size() < 2) {
    return false;
  }
  std::unordered_map<std::string, base::DictValue> by_id;
  std::vector<std::string> original_order;
  for (base::Value &v : existing) {
    base::DictValue *sp = v.GetIfDict();
    const std::string *sid = sp ? sp->FindString("id") : nullptr;
    if (!sid || sid->empty() || by_id.contains(*sid)) {
      continue;
    }
    original_order.push_back(*sid);
    by_id.emplace(*sid, sp->Clone());
  }

  base::ListValue reordered;
  std::set<std::string> seen;
  for (const std::string &raw : ordered_ids) {
    std::string norm = NormalizeSpaceId(raw);
    if (norm == kDraftSpaceId || seen.contains(norm)) {
      continue;
    }
    auto it = by_id.find(norm);
    if (it != by_id.end()) {
      reordered.Append(it->second.Clone());
      seen.insert(norm);
    }
  }
  for (const std::string &sid : original_order) {
    if (!seen.contains(sid)) {
      reordered.Append(by_id[sid].Clone());
    }
  }
  if (reordered.empty()) {
    return false;
  }
  SaveSpacesList(prefs, reordered);
  NotifyMacSpacesMenuChanged();
  return true;
}

std::optional<base::DictValue> GetDraftSpace(const PrefService *prefs) {
  if (!prefs) {
    return std::nullopt;
  }
  auto it = DraftEntries().find(prefs);
  if (it == DraftEntries().end()) {
    return std::nullopt;
  }
  return it->second.draft.Clone();
}

bool HasDraftSpace(const PrefService *prefs) {
  return prefs && DraftEntries().contains(prefs);
}

bool BeginDraftSpace(BrowserWindowInterface *browser) {
  Profile *profile = browser ? browser->GetProfile() : nullptr;
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (!profile || profile->IsOffTheRecord() || !prefs) {
    return false;
  }
  if (DraftEntries().contains(prefs)) {
    SwitchBrowserToSpace(browser, kDraftSpaceId);
    return true;
  }
  base::ListValue existing = LoadSpacesList(prefs);
  if (existing.size() >= 12) {
    return false;
  }
  std::string prev_space = NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  if (!HasSpaceId(existing, prev_space)) {
    prev_space = "personal";
  }
  const std::string prof_label = ResolveSpaceProfileLabel(prefs, prev_space);

  base::DictValue draft;
  draft.Set("id", kDraftSpaceId);
  draft.Set("name", "New Space");
  draft.Set("icon", PickUnusedDraftIcon(existing));
  draft.Set("profileLabel", prof_label);
  draft.Set("themeId", "inherit");
  base::DictValue art;
  art.Set("style", "mark");
  art.Set("motion", "gentle");
  draft.Set("startArt", std::move(art));
  draft.Set("isDraft", true);

  DraftEntries()[prefs] = DraftSpaceEntry{prev_space, std::move(draft)};
  SwitchBrowserToSpace(browser, kDraftSpaceId);
  NotifyStartPrefsChanged(profile);
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  (void)&FindProfileForPrefs;
  return true;
}

bool UpdateDraftSpace(Profile *profile, const base::DictValue &patch) {
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (!profile || profile->IsOffTheRecord() || !prefs) {
    return false;
  }
  auto it = DraftEntries().find(prefs);
  if (it == DraftEntries().end()) {
    return false;
  }
  const bool theme_changed = patch.contains("themeId") ||
                             patch.contains("customInk") ||
                             patch.contains("customGround") ||
                             patch.contains("customArtInk") ||
                             patch.contains("customButton");
  const bool art_changed = patch.contains("startArt");
  ApplyDraftPatch(&it->second.draft, patch);
  if (theme_changed &&
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace)) == kDraftSpaceId) {
    AssWebUIController::SyncThemeService(profile,
                                         AssThemeConfig::FromProfile(profile));
  }
  if (art_changed &&
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace)) == kDraftSpaceId) {
    NotifyStartPrefsChanged(profile);
  }
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  return true;
}

bool UpdateDraftSpaceThemeColors(PrefService *prefs,
                                 const base::DictValue &patch) {
  if (!prefs) {
    return false;
  }
  auto it = DraftEntries().find(prefs);
  if (it == DraftEntries().end()) {
    return false;
  }
  ApplyDraftPatch(&it->second.draft, patch);
  return true;
}

bool UpdateDraftSpaceStartArt(PrefService *prefs,
                              const base::DictValue &start_art) {
  if (!prefs) {
    return false;
  }
  auto it = DraftEntries().find(prefs);
  if (it == DraftEntries().end()) {
    return false;
  }
  it->second.draft.Set("startArt", SanitizeStartArtDict(start_art));
  return true;
}

bool CommitDraftSpace(BrowserWindowInterface *browser,
                      const base::DictValue &final_patch,
                      std::string *created_id_out) {
  Profile *profile = browser ? browser->GetProfile() : nullptr;
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (!profile || profile->IsOffTheRecord() || !prefs) {
    return false;
  }
  base::ListValue spaces = LoadSpacesList(prefs);
  if (spaces.size() >= 12) {
    CancelDraftSpace(browser);
    return false;
  }

  base::DictValue candidate;
  auto it = DraftEntries().find(prefs);
  if (it != DraftEntries().end()) {
    candidate = it->second.draft.Clone();
    DraftEntries().erase(it);
  } else {
    candidate.Set("name", "New Space");
    candidate.Set("icon", PickUnusedDraftIcon(spaces));
    candidate.Set("profileLabel", "Personal");
    candidate.Set("themeId", "inherit");
    base::DictValue art;
    art.Set("style", "mark");
    art.Set("motion", "gentle");
    candidate.Set("startArt", std::move(art));
  }

  ApplyDraftPatch(&candidate, final_patch);
  candidate.Remove("isDraft");

  std::string name;
  if (const std::string *s = candidate.FindString("name")) {
    name = SanitizeChromeText(*s, 24);
  }
  if (name.empty()) {
    name = "New Space";
  }
  candidate.Set("name", name);

  std::string base_id = NormalizeSpaceId(name);
  if (base_id == kDraftSpaceId) {
    base_id = "space";
  }
  std::string real_id = base_id;
  int suffix = 2;
  while ((HasSpaceId(spaces, real_id) || real_id == kDraftSpaceId) &&
         suffix < 100) {
    real_id = base_id.substr(0, 20) + "-" + base::NumberToString(suffix++);
  }
  candidate.Set("id", real_id);

  if (const std::string *prof = candidate.FindString("profileLabel");
      prof && !prof->empty()) {
    AddProfileLabel(prefs, *prof);
  } else {
    candidate.Set("profileLabel", "Personal");
  }

  spaces.Append(std::move(candidate));
  SaveSpacesList(prefs, spaces);
  ReassignDraftTabsInProfile(profile, real_id);
  if (created_id_out) {
    *created_id_out = real_id;
  }
  SwitchBrowserToSpace(browser, real_id);
  NotifyStartPrefsChanged(profile);
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  return true;
}

bool CancelDraftSpace(BrowserWindowInterface *browser) {
  Profile *profile = browser ? browser->GetProfile() : nullptr;
  PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  if (!profile || profile->IsOffTheRecord() || !prefs) {
    return false;
  }
  auto it = DraftEntries().find(prefs);
  if (it == DraftEntries().end()) {
    return false;
  }
  std::string prev = it->second.previous_space_id;
  DraftEntries().erase(it);
  base::ListValue existing = LoadSpacesList(prefs);
  if (!HasSpaceId(existing, prev)) {
    prev = "personal";
  }
  const bool was_on_draft =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace)) == kDraftSpaceId;
  if (was_on_draft) {
    SwitchBrowserToSpace(browser, prev);
    NotifyStartPrefsChanged(profile);
  }
  CleanupDraftTabsInProfile(profile, prev);
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  return true;
}

std::string EnsureAgentSpace(Profile *profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return kAgentSpaceId;
  }
  PrefService *prefs = profile->GetPrefs();
  base::ListValue spaces = LoadSpacesList(prefs);
  for (base::Value &item : spaces) {
    if (base::DictValue *sp = item.GetIfDict()) {
      if (const std::string *sid = sp->FindString("id");
          sid && *sid == kAgentSpaceId) {
        if (!sp->FindBool("allowAgents").value_or(false)) {
          sp->Set("allowAgents", true);
          sp->Set("isAgentSpace", true);
          SaveSpacesList(prefs, spaces);
          NotifySpacesChanged(profile);
        }
        return kAgentSpaceId;
      }
    }
  }
  // Reserve slot 13 for the system Agent Space even if the user already has
  // 12 regular Spaces.
  if (spaces.size() < 13) {
    base::DictValue agent_sp;
    agent_sp.Set("id", kAgentSpaceId);
    agent_sp.Set("name", "Agent");
    agent_sp.Set("icon", "spark");
    agent_sp.Set("profileLabel", "Agent");
    agent_sp.Set("themeId", "inherit");
    agent_sp.Set("allowAgents", true);
    agent_sp.Set("isAgentSpace", true);
    spaces.Append(std::move(agent_sp));
    SaveSpacesList(prefs, spaces);
    NotifySpacesChanged(profile);
    NotifyMacSpacesMenuChanged();
    return kAgentSpaceId;
  }
  return std::string();
}

bool IsSpaceAllowedForAgents(const PrefService *prefs,
                             std::string_view space_id) {
  if (!prefs) {
    return false;
  }
  const std::string target = NormalizeSpaceId(space_id);
  const base::ListValue spaces = LoadSpacesList(prefs);
  for (const base::Value &item : spaces) {
    const base::DictValue *sp = item.GetIfDict();
    const std::string *sid = sp ? sp->FindString("id") : nullptr;
    if (sid && *sid == target) {
      if (target == kAgentSpaceId ||
          sp->FindBool("isAgentSpace").value_or(false)) {
        return true;
      }
      return sp->FindBool("allowAgents").value_or(false);
    }
  }
  return false;
}

content::WebContents *OpenBackgroundTabInSpace(
    BrowserWindowInterface *browser,
    const GURL &url,
    std::string_view space_id,
    base::OnceCallback<void(content::WebContents *)> before_load) {
  if (!browser || !browser->GetTabStripModel() || !browser->GetProfile() ||
      !url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return nullptr;
  }
  Profile *profile = browser->GetProfile();
  const std::string norm_space = NormalizeSpaceId(space_id);
  const std::optional<content::StoragePartitionConfig> cfg =
      PartitionConfigForSpace(profile, norm_space);
  // Fail closed for the dedicated Agent Space: it must NEVER open in the
  // default human StoragePartition.
  if (norm_space == kAgentSpaceId && !cfg.has_value()) {
    return nullptr;
  }
  scoped_refptr<content::SiteInstance> si =
      cfg.has_value()
          ? content::SiteInstance::CreateForFixedStoragePartition(profile, url,
                                                                  *cfg)
          : content::SiteInstance::CreateForURL(profile, url);

  content::WebContents::CreateParams create_params(profile, si);
  std::unique_ptr<content::WebContents> created =
      content::WebContents::Create(create_params);
  content::WebContents *wc = created.get();
  if (!wc) {
    return nullptr;
  }
  SetTabSpace(wc, norm_space);
  // Open strictly in the background so agents never steal the user's active
  // tab, Space, or keyboard focus, while giving the WebContents a real
  // 1280x800 layout viewport so background `tab_click` & screenshots succeed.
  browser->GetTabStripModel()->AppendWebContents(std::move(created),
                                                 /*foreground=*/false);
  wc->Resize(gfx::Rect(1280, 800));
  if (content::RenderWidgetHostView *rwhv = wc->GetRenderWidgetHostView()) {
    rwhv->SetSize(gfx::Size(1280, 800));
  }
  // Attach AgentTabTag BEFORE LoadURL so AssAgentNavigationThrottle enforces
  // agent scope & domain allowlist on the very first request and redirects.
  if (before_load) {
    std::move(before_load).Run(wc);
  }
  wc->GetController().LoadURL(url, content::Referrer(),
                              ui::PAGE_TRANSITION_AUTO_TOPLEVEL, std::string());
  return wc;
}

namespace {

std::string StripUrlSensitiveParts(const GURL &url) {
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return std::string();
  }
  GURL::Replacements rep;
  rep.ClearUsername();
  rep.ClearPassword();
  rep.ClearQuery();
  rep.ClearRef();
  return url.ReplaceComponents(rep).spec();
}

base::ListValue ListSpacesForAgent(Profile *profile,
                                   BrowserWindowInterface *browser) {
  base::ListValue out;
  if (!profile || !profile->GetPrefs()) {
    return out;
  }
  PrefService *prefs = profile->GetPrefs();
  const std::string active =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  const base::ListValue spaces = LoadSpacesList(prefs);
  std::unordered_map<std::string, int> tab_counts;
  if (browser && browser->GetTabStripModel()) {
    TabStripModel *model = browser->GetTabStripModel();
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      const std::string sp = GetOrAssignTabSpace(wc, active);
      tab_counts[sp]++;
    }
  }
  for (const base::Value &item : spaces) {
    const base::DictValue *sp = item.GetIfDict();
    if (!sp) {
      continue;
    }
    const std::string *sid = sp->FindString("id");
    if (!sid) {
      continue;
    }
    base::DictValue row;
    row.Set("id", *sid);
    row.Set("name", sp->FindString("name") ? *sp->FindString("name") : *sid);
    row.Set("icon",
            sp->FindString("icon") ? *sp->FindString("icon") : "circle");
    row.Set("profile", sp->FindString("profileLabel")
                           ? *sp->FindString("profileLabel")
                           : "Personal");
    row.Set("themeId", sp->FindString("themeId") ? *sp->FindString("themeId")
                                                 : "inherit");
    if (const std::string *ink = sp->FindString("customInk")) {
      row.Set("ink", *ink);
    }
    if (const std::string *ground = sp->FindString("customGround")) {
      row.Set("ground", *ground);
    }
    row.Set("allowAgents", IsSpaceAllowedForAgents(prefs, *sid));
    row.Set("isAgentSpace",
            *sid == kAgentSpaceId ||
                sp->FindBool("isAgentSpace").value_or(false));
    row.Set("active", *sid == active);
    auto it = tab_counts.find(*sid);
    row.Set("tabCount", it != tab_counts.end() ? it->second : 0);
    out.Append(std::move(row));
  }
  return out;
}

bool ValidateOptionalPalette(const std::string *ink,
                             const std::string *ground,
                             std::string *err) {
  if (!ink && !ground) {
    return true;
  }
  if (!ink || !ground) {
    if (err) {
      *err = "both ink and ground must be specified together";
    }
    return false;
  }
  auto parsed_ink = AssWebUIController::ParseHexColor(*ink);
  auto parsed_ground = AssWebUIController::ParseHexColor(*ground);
  if (!parsed_ink || !parsed_ground) {
    if (err) {
      *err = "ink and ground must be valid #RRGGBB hex colors";
    }
    return false;
  }
  if (AssWebUIController::ContrastRatio(*parsed_ink, *parsed_ground) < 7.5) {
    if (err) {
      *err = "ink/ground contrast must be at least 7.5:1 (AAA monochrome)";
    }
    return false;
  }
  return true;
}

base::DictValue CreateSpaceForAgent(Profile *profile,
                                    const base::DictValue &args,
                                    std::string *err) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    if (err) {
      *err = "Spaces cannot be created in this profile";
    }
    return {};
  }
  PrefService *prefs = profile->GetPrefs();
  base::ListValue spaces = LoadSpacesList(prefs);
  // Keep slot 13 reserved for the dedicated Agent Space.
  size_t regular_count = 0;
  for (const base::Value &v : spaces) {
    if (const base::DictValue *d = v.GetIfDict()) {
      const std::string *sid = d->FindString("id");
      if (!sid || *sid != kAgentSpaceId) {
        ++regular_count;
      }
    }
  }
  if (regular_count >= 12) {
    if (err) {
      *err = "maximum of 12 Spaces reached";
    }
    return {};
  }
  const std::string *raw_name = args.FindString("name");
  std::string name = raw_name ? SanitizeSpaceLabel(*raw_name, 24) : "";
  if (name.empty()) {
    if (err) {
      *err = "invalid Space name";
    }
    return {};
  }
  const std::string *ink = args.FindString("ink");
  const std::string *ground = args.FindString("ground");
  if (!ValidateOptionalPalette(ink, ground, err)) {
    return {};
  }
  std::string base_id = NormalizeSpaceId(name);
  if (base_id == kAgentSpaceId || base_id == kDraftSpaceId) {
    base_id = "space";
  }
  std::string id = base_id;
  for (int suffix = 2; HasSpaceId(spaces, id) && suffix < 100; ++suffix) {
    std::string s = base_id.substr(0, 20) + "-" + base::NumberToString(suffix);
    id = NormalizeSpaceId(s);
  }
  if (HasSpaceId(spaces, id)) {
    if (err) {
      *err = "could not allocate unique Space id";
    }
    return {};
  }
  const std::string *raw_icon = args.FindString("icon");
  const std::string *raw_profile = args.FindString("profile");
  if (raw_profile && !raw_profile->empty()) {
    if (err) {
      *err = "agents cannot bind a Space to an existing user profile; agent-created Spaces always use a fresh isolated partition";
    }
    return {};
  }
  if (args.contains("allow_agents")) {
    if (err) {
      *err = "agents cannot set allow_agents directly; agent-created Spaces are isolated and agent-scoped by default";
    }
    return {};
  }
  const std::string *raw_theme = args.FindString("themeId");
  base::DictValue sp;
  sp.Set("id", id);
  sp.Set("name", name);
  sp.Set("icon",
         raw_icon && !raw_icon->empty() ? SanitizeChromeText(*raw_icon, 20)
                                        : "spark");
  sp.Set("profileLabel", "Agent");
  sp.Set("agentCreated", true);
  if (ink && ground) {
    std::string matched = MatchPresetIdForColors(*ink, *ground);
    sp.Set("themeId", matched);
    if (matched == "custom") {
      sp.Set("customInk", base::ToLowerASCII(*ink));
      sp.Set("customGround", base::ToLowerASCII(*ground));
    }
  } else if (raw_theme && !raw_theme->empty()) {
    sp.Set("themeId", SanitizeChromeText(*raw_theme, 20));
  } else {
    sp.Set("themeId", "inherit");
  }
  sp.Set("allowAgents", true);

  base::DictValue result = sp.Clone();
  spaces.Append(std::move(sp));
  SaveSpacesList(prefs, spaces);
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  return result;
}

base::DictValue UpdateSpaceForAgent(Profile *profile,
                                    const base::DictValue &args,
                                    std::string *err) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    if (err) {
      *err = "Spaces cannot be updated in this profile";
    }
    return {};
  }
  const std::string *raw_space = args.FindString("space");
  if (!raw_space || raw_space->empty()) {
    if (err) {
      *err = "missing space id";
    }
    return {};
  }
  PrefService *prefs = profile->GetPrefs();
  const std::string target = NormalizeSpaceId(*raw_space);
  if (!IsSpaceAllowedForAgents(prefs, target)) {
    if (err) {
      *err = "that Space does not allow agents; enable it in Space settings first";
    }
    return {};
  }
  const std::string *ink = args.FindString("ink");
  const std::string *ground = args.FindString("ground");
  if (!ValidateOptionalPalette(ink, ground, err)) {
    return {};
  }
  base::ListValue spaces = LoadSpacesList(prefs);
  base::DictValue updated;
  for (base::Value &v : spaces) {
    base::DictValue *sp = v.GetIfDict();
    const std::string *sid = sp ? sp->FindString("id") : nullptr;
    if (!sid || *sid != target) {
      continue;
    }
    if (const std::string *name = args.FindString("name")) {
      std::string clean = SanitizeSpaceLabel(*name, 24);
      if (!clean.empty()) {
        sp->Set("name", clean);
      }
    }
    if (const std::string *icon = args.FindString("icon");
        icon && !icon->empty()) {
      sp->Set("icon", SanitizeChromeText(*icon, 20));
    }
    if (ink && ground) {
      std::string matched = MatchPresetIdForColors(*ink, *ground);
      sp->Set("themeId", matched);
      if (matched == "custom") {
        sp->Set("customInk", base::ToLowerASCII(*ink));
        sp->Set("customGround", base::ToLowerASCII(*ground));
      } else {
        sp->Remove("customInk");
        sp->Remove("customGround");
      }
    } else if (const std::string *theme = args.FindString("themeId");
               theme && !theme->empty()) {
      sp->Set("themeId", SanitizeChromeText(*theme, 20));
      sp->Remove("customInk");
      sp->Remove("customGround");
    }
    updated = sp->Clone();
    break;
  }
  if (updated.empty()) {
    if (err) {
      *err = "no such Space";
    }
    return {};
  }
  SaveSpacesList(prefs, spaces);
  if (NormalizeSpaceId(prefs->GetString(kPrefActiveSpace)) == target) {
    AssWebUIController::SyncThemeService(profile,
                                         AssThemeConfig::FromProfile(profile));
  }
  NotifySpacesChanged(profile);
  NotifyMacSpacesMenuChanged();
  return updated;
}

bool SwitchSpaceForAgent(BrowserWindowInterface *browser,
                         std::string_view space_id,
                         std::string *err) {
  if (!browser || !browser->GetProfile() || !browser->GetProfile()->GetPrefs()) {
    if (err) {
      *err = "no window is open";
    }
    return false;
  }
  const std::string target = NormalizeSpaceId(space_id);
  if (!HasSpaceId(LoadSpacesList(browser->GetProfile()->GetPrefs()), target)) {
    if (err) {
      *err = "no such Space";
    }
    return false;
  }
  if (!IsSpaceAllowedForAgents(browser->GetProfile()->GetPrefs(), target)) {
    if (err) {
      *err = "target Space does not allow agents";
    }
    return false;
  }
  SwitchBrowserToSpace(browser, target);
  return true;
}

content::WebContents *MoveTabToSpaceForAgent(
    BrowserWindowInterface *browser,
    content::WebContents *wc,
    std::string_view space_id,
    base::OnceCallback<void(content::WebContents *)> before_load,
    std::string *err) {
  if (!browser || !browser->GetTabStripModel() || !browser->GetProfile() ||
      !browser->GetProfile()->GetPrefs() || !wc) {
    if (err) {
      *err = "no such tab";
    }
    return nullptr;
  }
  const std::string target = NormalizeSpaceId(space_id);
  if (!IsSpaceAllowedForAgents(browser->GetProfile()->GetPrefs(), target)) {
    if (err) {
      *err = "destination Space does not allow agents";
    }
    return nullptr;
  }
  TabStripModel *model = browser->GetTabStripModel();
  const int idx = model->GetIndexOfWebContents(wc);
  if (idx == TabStripModel::kNoTab) {
    if (err) {
      *err = "no such tab";
    }
    return nullptr;
  }
  content::WebContents *result = MoveOrAssignTabToSpaceInternal(
      browser, idx, target,
      /*override_navigate_url=*/nullptr,
      /*switch_space=*/false, std::move(before_load));
  if (!result) {
    if (err) {
      *err = "could not move tab to Space";
    }
    return nullptr;
  }
  NotifySpacesChanged(browser->GetProfile());
  return result;
}

bool PinTabForAgent(BrowserWindowInterface *browser,
                    content::WebContents *wc,
                    bool pinned,
                    std::string *err) {
  if (!browser || !browser->GetTabStripModel() || !wc) {
    if (err) {
      *err = "no such tab";
    }
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  const int idx = model->GetIndexOfWebContents(wc);
  if (idx == TabStripModel::kNoTab) {
    if (err) {
      *err = "no such tab";
    }
    return false;
  }
  model->SetTabPinned(idx, pinned);
  if (Profile *profile = browser->GetProfile()) {
    NotifySpacesChanged(profile);
  }
  return true;
}

void QueryHistoryForAgent(Profile *profile,
                          std::string query,
                          size_t limit,
                          base::CancelableTaskTracker *tracker,
                          base::OnceCallback<void(base::ListValue)> done) {
  if (!profile || profile->IsOffTheRecord() || !tracker) {
    std::move(done).Run(base::ListValue());
    return;
  }
  history::HistoryService *hs = HistoryServiceFactory::GetForProfile(
      profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!hs) {
    std::move(done).Run(base::ListValue());
    return;
  }
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  ProfileHistoryFilter filter =
      ProfileHistoryFilter::Build(profile->GetPrefs(), active_profile_id);
  history::QueryOptions opts;
  const size_t cap = std::clamp<size_t>(limit, 1, 200);
  opts.max_count = static_cast<int>(std::min<size_t>(cap * 4, 800));
  opts.duplicate_policy = history::QueryOptions::REMOVE_DUPLICATES_PER_DAY;
  hs->QueryHistory(
      base::UTF8ToUTF16(query), opts,
      base::BindOnce(
          [](base::OnceCallback<void(base::ListValue)> cb,
             ProfileHistoryFilter history_filter,
             size_t max_items,
             history::QueryResults results) {
            base::ListValue items;
            for (const auto &row : results) {
              if (items.size() >= max_items) {
                break;
              }
              if (!history_filter.Allows(row.url())) {
                continue;
              }
              std::string clean_url = StripUrlSensitiveParts(row.url());
              if (clean_url.empty()) {
                continue;
              }
              base::DictValue entry;
              entry.Set("url", clean_url);
              entry.Set("host", row.url().host());
              entry.Set("title",
                        SanitizeChromeText(base::UTF16ToUTF8(row.title()), 160));
              entry.Set("visit_count", row.visit_count());
              entry.Set("last_visit_ms",
                        static_cast<double>(
                            row.visit_time().InMillisecondsSinceUnixEpoch()));
              items.Append(std::move(entry));
            }
            std::move(cb).Run(std::move(items));
          },
          std::move(done), std::move(filter), cap),
      tracker);
}

base::ListValue QueryBookmarksForAgent(Profile *profile,
                                       std::string_view query,
                                       size_t limit) {
  base::ListValue out;
  if (!profile) {
    return out;
  }
  bookmarks::BookmarkModel *bm =
      BookmarkModelFactory::GetForBrowserContext(profile);
  if (!bm || !bm->loaded()) {
    return out;
  }
  const size_t cap = std::clamp<size_t>(limit, 1, 200);
  const size_t scan_cap = std::min<size_t>(cap * 4, 800);
  const std::string active_profile_id =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  std::vector<const bookmarks::BookmarkNode *> nodes;
  std::string trimmed(base::TrimWhitespaceASCII(query, base::TRIM_ALL));
  if (trimmed.empty()) {
    bookmarks::GetMostRecentlyAddedEntries(bm, scan_cap, &nodes);
  } else {
    bookmarks::QueryFields qf;
    qf.word_phrase_query =
        std::make_unique<std::u16string>(base::UTF8ToUTF16(trimmed));
    nodes = bookmarks::GetBookmarksMatchingProperties(bm, qf, scan_cap);
  }
  for (const bookmarks::BookmarkNode *node : nodes) {
    if (out.size() >= cap) {
      break;
    }
    if (!node || !node->is_url() ||
        !IsBookmarkVisibleInProfile(node, active_profile_id)) {
      continue;
    }
    std::string clean_url = StripUrlSensitiveParts(node->url());
    if (clean_url.empty()) {
      continue;
    }
    base::DictValue row;
    row.Set("title",
            SanitizeChromeText(base::UTF16ToUTF8(node->GetTitle()), 140));
    row.Set("url", clean_url);
    row.Set("host", node->url().host());
    if (node->parent()) {
      row.Set("folder", SanitizeChromeText(
                            base::UTF16ToUTF8(node->parent()->GetTitle()), 48));
    }
    out.Append(std::move(row));
  }
  return out;
}

base::ListValue ListDownloadsForAgent(Profile *profile, size_t limit) {
  base::ListValue out;
  if (!profile) {
    return out;
  }
  content::DownloadManager *dm = profile->GetDownloadManager();
  if (!dm) {
    return out;
  }
  content::DownloadManager::DownloadVector items;
  dm->GetAllDownloads(&items);
  std::sort(items.begin(), items.end(),
            [](download::DownloadItem *a, download::DownloadItem *b) {
              return a->GetStartTime() > b->GetStartTime();
            });
  const size_t cap = std::clamp<size_t>(limit, 1, 200);
  for (download::DownloadItem *item : items) {
    if (!item || out.size() >= cap) {
      break;
    }
    const char *state_str = "unknown";
    switch (item->GetState()) {
      case download::DownloadItem::IN_PROGRESS:
        state_str = "in_progress";
        break;
      case download::DownloadItem::COMPLETE:
        state_str = "complete";
        break;
      case download::DownloadItem::CANCELLED:
        state_str = "cancelled";
        break;
      case download::DownloadItem::INTERRUPTED:
        state_str = "interrupted";
        break;
      default:
        break;
    }
    base::DictValue row;
    // Never expose full local filesystem paths — basename + host only.
    row.Set("filename",
            SanitizeChromeText(
                item->GetFileNameToReportUser().BaseName().AsUTF8Unsafe(), 96));
    row.Set("state", state_str);
    row.Set("received_bytes", static_cast<double>(item->GetReceivedBytes()));
    row.Set("total_bytes", static_cast<double>(item->GetTotalBytes()));
    if (item->GetURL().is_valid() && item->GetURL().SchemeIsHTTPOrHTTPS()) {
      row.Set("host", item->GetURL().host());
    }
    out.Append(std::move(row));
  }
  return out;
}

content::StoragePartition *ResolveStoragePartitionForSpace(
    Profile *profile,
    std::string_view space_id) {
  if (!profile || !profile->GetPrefs()) {
    return nullptr;
  }
  const std::string norm = NormalizeSpaceId(space_id);
  if (!HasSpaceId(LoadSpacesList(profile->GetPrefs()), norm)) {
    return nullptr;
  }
  const std::optional<content::StoragePartitionConfig> cfg =
      PartitionConfigForSpace(profile, norm);
  if (cfg.has_value()) {
    return profile->GetStoragePartition(*cfg, /*can_create=*/true);
  }
  return profile->GetDefaultStoragePartition();
}

struct CookieCopyState : public base::RefCounted<CookieCopyState> {
  int copied_count = 0;
  base::OnceCallback<void(bool ok, int copied_count, std::string error)> done;
  base::WeakPtr<Profile> profile;
  std::string to_space;

 private:
  friend class base::RefCounted<CookieCopyState>;
  ~CookieCopyState() = default;
};

void CopyCookiesBetweenSpaces(
    Profile *profile,
    std::string_view from_space,
    std::string_view to_space,
    std::vector<std::string> origins,
    base::OnceCallback<void(bool ok, int copied_count, std::string error)>
        done) {
  if (!profile || profile->IsOffTheRecord() || origins.empty()) {
    std::move(done).Run(false, 0, "invalid session handoff request");
    return;
  }
  content::StoragePartition *src_sp =
      ResolveStoragePartitionForSpace(profile, from_space);
  content::StoragePartition *dst_sp =
      ResolveStoragePartitionForSpace(profile, to_space);
  if (!src_sp || !dst_sp) {
    std::move(done).Run(false, 0, "could not resolve Space StoragePartition");
    return;
  }
  if (src_sp == dst_sp) {
    std::move(done).Run(true, 0, std::string());
    return;
  }
  network::mojom::CookieManager *src_cm =
      src_sp->GetCookieManagerForBrowserProcess();
  if (!src_cm || !dst_sp->GetCookieManagerForBrowserProcess()) {
    std::move(done).Run(false, 0, "CookieManager unavailable");
    return;
  }

  auto state = base::MakeRefCounted<CookieCopyState>();
  state->done = std::move(done);
  state->profile = profile->GetWeakPtr();
  state->to_space = std::string(to_space);

  // Step 1: Collect ALL unpartitioned cookies matching the requested origins'
  // domain & scheme (including path-scoped cookies like `Path=/app`) from src_cm.
  std::vector<GURL> parsed_origins;
  parsed_origins.reserve(origins.size());
  for (const std::string &origin_str : origins) {
    GURL u(origin_str);
    if (u.is_valid() && u.SchemeIsHTTPOrHTTPS()) {
      parsed_origins.push_back(std::move(u));
    }
  }
  if (parsed_origins.empty()) {
    std::move(state->done).Run(true, 0, std::string());
    return;
  }

  src_cm->GetAllCookies(mojo::WrapCallbackWithDefaultInvokeIfNotRun(
      base::BindOnce(
          [](scoped_refptr<CookieCopyState> st,
             std::vector<GURL> wanted_origins,
             const std::vector<net::CanonicalCookie> &all_cookies) {
            if (!st->profile) {
              if (st->done) {
                std::move(st->done).Run(false, 0, "profile closed");
              }
              return;
            }
            content::StoragePartition *dst = ResolveStoragePartitionForSpace(
                st->profile.get(), st->to_space);
            network::mojom::CookieManager *dst_cm =
                dst ? dst->GetCookieManagerForBrowserProcess() : nullptr;
            if (!dst_cm) {
              if (st->done) {
                std::move(st->done).Run(false, 0, "CookieManager unavailable");
              }
              return;
            }
            std::vector<std::pair<GURL, net::CanonicalCookie>> matched;
            for (const net::CanonicalCookie &cookie : all_cookies) {
              // Copy only unpartitioned first-party cookies.
              if (cookie.IsPartitioned()) {
                continue;
              }
              for (const GURL &origin_url : wanted_origins) {
                if (cookie.IsSecure() && !origin_url.SchemeIsCryptographic()) {
                  continue;
                }
                if (cookie.IsDomainMatch(origin_url.host())) {
                  // Re-scope domain/wildcard cookies strictly as host-only
                  // cookies on the approved origin host so approving a
                  // subdomain never expands session access to parent/sibling hosts.
                  if (cookie.IsDomainCookie()) {
                    auto scoped = net::CanonicalCookie::CreateSanitizedCookie(
                        origin_url, cookie.Name(), cookie.Value(),
                        /*domain=*/std::string(), cookie.Path(),
                        cookie.CreationDate(), cookie.ExpiryDate(),
                        cookie.LastAccessDate(), cookie.SecureAttribute(),
                        cookie.IsHttpOnly(), cookie.SameSite(),
                        cookie.Priority(), /*partition_key=*/std::nullopt,
                        /*status=*/nullptr);
                    if (scoped) {
                      matched.emplace_back(origin_url, *scoped);
                    }
                  } else {
                    matched.emplace_back(origin_url, cookie);
                  }
                  break;
                }
              }
            }
            if (matched.empty()) {
              if (st->done) {
                std::move(st->done).Run(true, 0, std::string());
              }
              return;
            }
            base::RepeatingClosure on_all_written = base::BarrierClosure(
                matched.size(),
                base::BindOnce(
                    [](scoped_refptr<CookieCopyState> final_st) {
                      if (final_st->done) {
                        std::move(final_st->done)
                            .Run(true, final_st->copied_count, std::string());
                      }
                    },
                    st));
            for (const auto &[origin_url, cookie] : matched) {
              dst_cm->SetCanonicalCookie(
                  cookie, origin_url, net::CookieOptions::MakeAllInclusive(),
                  mojo::WrapCallbackWithDefaultInvokeIfNotRun(
                      base::BindOnce(
                          [](scoped_refptr<CookieCopyState> write_st,
                             base::RepeatingClosure barrier,
                             net::CookieAccessResult res) {
                            if (res.status.IsInclude()) {
                              write_st->copied_count++;
                            }
                            barrier.Run();
                          },
                          st, on_all_written),
                      net::CookieAccessResult()));
            }
          },
          state, std::move(parsed_origins)),
      std::vector<net::CanonicalCookie>()));
}

bool SplitTabsForAgent(BrowserWindowInterface *browser,
                       content::WebContents *wc_a,
                       content::WebContents *wc_b,
                       std::string *err) {
  if (!browser || !browser->GetTabStripModel() || !wc_a || !wc_b ||
      wc_a == wc_b) {
    if (err) {
      *err = "two distinct tabs are required for split view";
    }
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  int idx_a = model->GetIndexOfWebContents(wc_a);
  int idx_b = model->GetIndexOfWebContents(wc_b);
  if (idx_a == TabStripModel::kNoTab || idx_b == TabStripModel::kNoTab ||
      idx_a == idx_b) {
    if (err) {
      *err = "tabs not found in active window";
    }
    return false;
  }
  if (model->GetSplitForTab(idx_a).has_value() ||
      model->GetSplitForTab(idx_b).has_value()) {
    if (err) {
      *err = "one of those tabs is already in a split view";
    }
    return false;
  }
  if (model->IsTabPinned(idx_a) != model->IsTabPinned(idx_b)) {
    if (model->IsTabPinned(idx_b)) {
      model->SetTabPinned(idx_b, false);
    } else {
      model->SetTabPinned(idx_a, false);
    }
    idx_a = model->GetIndexOfWebContents(wc_a);
    idx_b = model->GetIndexOfWebContents(wc_b);
  }
  model->AddToNewSplit({idx_a, idx_b},
                       split_tabs::SplitTabVisualData(
                           split_tabs::SplitTabLayout::kSideBySide),
                       split_tabs::SplitTabCreatedSource::kDragAndDropTab);
  return true;
}

}  // namespace

namespace {

bool g_syncing_profile_extensions = false;

base::DictValue LoadProfileExtensionsMap(const PrefService *prefs) {
  if (!prefs || !prefs->FindPreference(kPrefProfileExtensionsJson)) {
    return {};
  }
  const std::string raw = prefs->GetString(kPrefProfileExtensionsJson);
  if (raw.empty()) {
    return {};
  }
  std::optional<base::Value> parsed = base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return {};
  }
  return std::move(*parsed).TakeDict();
}

void SaveProfileExtensionsMap(PrefService *prefs, const base::DictValue &map) {
  if (!prefs || !prefs->FindPreference(kPrefProfileExtensionsJson)) {
    return;
  }
  std::string encoded;
  if (base::JSONWriter::Write(map, &encoded)) {
    prefs->SetString(kPrefProfileExtensionsJson, encoded);
  }
}

base::DictValue &EnsureProfileExtEntry(base::DictValue &map,
                                       const std::string &profile_id) {
  base::DictValue *entry = map.FindDict(profile_id);
  if (!entry) {
    base::DictValue fresh;
    fresh.Set("ids", base::ListValue());
    fresh.Set("disabled", base::ListValue());
    fresh.Set("pinned", base::ListValue());
    map.Set(profile_id, std::move(fresh));
    entry = map.FindDict(profile_id);
  }
  if (!entry->FindList("ids")) {
    entry->Set("ids", base::ListValue());
  }
  if (!entry->FindList("disabled")) {
    entry->Set("disabled", base::ListValue());
  }
  if (!entry->FindList("pinned")) {
    entry->Set("pinned", base::ListValue());
  }
  return *entry;
}

bool ListContainsString(const base::ListValue &list, std::string_view target) {
  for (const base::Value &v : list) {
    if (v.is_string() && v.GetString() == target) {
      return true;
    }
  }
  return false;
}

void EraseStringFromList(base::ListValue &list, std::string_view target) {
  list.EraseIf([target](const base::Value &v) {
    return v.is_string() && v.GetString() == target;
  });
}

}  // namespace

std::string ResolveActiveSpaceProfileLabel(const PrefService *prefs) {
  if (!prefs) {
    return "Personal";
  }
  const std::string active_space =
      prefs->FindPreference(kPrefActiveSpace)
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";
  std::string label = ResolveSpaceProfileLabel(prefs, active_space);
  return label.empty() ? "Personal" : label;
}

std::string ResolveActiveSpaceProfileId(const PrefService *prefs) {
  const std::string label = ResolveActiveSpaceProfileLabel(prefs);
  const std::string id = NormalizeProfileId(label);
  return id.empty() ? "personal" : id;
}

namespace {

constexpr size_t kMaxHistoryUrlsPerProfile = 2000;

base::DictValue LoadProfileHistoryMap(const PrefService *prefs) {
  if (!prefs || !prefs->FindPreference(kPrefProfileHistoryUrls)) {
    return {};
  }
  const std::string raw = prefs->GetString(kPrefProfileHistoryUrls);
  if (raw.empty()) {
    return {};
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return {};
  }
  return std::move(*parsed).TakeDict();
}

void SaveProfileHistoryMap(PrefService *prefs, const base::DictValue &map) {
  if (!prefs || !prefs->FindPreference(kPrefProfileHistoryUrls)) {
    return;
  }
  std::string encoded;
  if (base::JSONWriter::Write(map, &encoded)) {
    prefs->SetString(kPrefProfileHistoryUrls, encoded);
  }
}

std::string MakePasswordScopeKey(std::string_view signon_realm,
                                 std::string_view username) {
  std::string key;
  key.reserve(signon_realm.size() + 1 + username.size());
  key.append(signon_realm);
  key.push_back('\n');
  key.append(username);
  return key;
}

base::DictValue LoadProfilePasswordsMap(const PrefService *prefs) {
  if (!prefs || !prefs->FindPreference(kPrefProfilePasswordsJson)) {
    return {};
  }
  const std::string raw = prefs->GetString(kPrefProfilePasswordsJson);
  if (raw.empty()) {
    return {};
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return {};
  }
  return std::move(*parsed).TakeDict();
}

void SaveProfilePasswordsMap(PrefService *prefs, const base::DictValue &map) {
  if (!prefs || !prefs->FindPreference(kPrefProfilePasswordsJson)) {
    return;
  }
  std::string encoded;
  if (base::JSONWriter::Write(map, &encoded)) {
    prefs->SetString(kPrefProfilePasswordsJson, encoded);
  }
}

}  // namespace

ProfileHistoryFilter::ProfileHistoryFilter() : profile_id_("personal") {}
ProfileHistoryFilter::ProfileHistoryFilter(ProfileHistoryFilter &&) = default;
ProfileHistoryFilter &ProfileHistoryFilter::operator=(ProfileHistoryFilter &&) =
    default;
ProfileHistoryFilter::~ProfileHistoryFilter() = default;

// static
ProfileHistoryFilter ProfileHistoryFilter::Build(const PrefService *prefs,
                                                 std::string_view profile_id) {
  ProfileHistoryFilter f;
  f.profile_id_ = NormalizeProfileId(profile_id);
  if (f.profile_id_.empty()) {
    f.profile_id_ = "personal";
  }
  base::DictValue map = LoadProfileHistoryMap(prefs);
  for (const auto [pid, val] : map) {
    const base::ListValue *urls = val.GetIfList();
    if (!urls) {
      continue;
    }
    const bool is_own = (NormalizeProfileId(pid) == f.profile_id_);
    for (const base::Value &entry : *urls) {
      if (!entry.is_string() || entry.GetString().empty()) {
        continue;
      }
      if (is_own) {
        f.own_urls_.insert(entry.GetString());
      } else {
        f.other_urls_.insert(entry.GetString());
      }
    }
  }
  return f;
}

bool ProfileHistoryFilter::Allows(const GURL &url) const {
  if (!url.is_valid()) {
    return false;
  }
  const std::string &spec = url.spec();
  if (own_urls_.contains(spec)) {
    return true;
  }
  // Legacy unscoped visits (before Wave 1) belong exclusively to "personal",
  // while URLs explicitly recorded only in another profile never bleed into
  // "personal".
  return profile_id_ == "personal" && !other_urls_.contains(spec);
}

void RecordProfileHistoryVisit(PrefService *prefs, std::string_view profile_id,
                               const GURL &url) {
  if (!prefs || !url.is_valid() ||
      (!url.SchemeIsHTTPOrHTTPS() && !url.SchemeIsFile())) {
    return;
  }
  const std::string pid = NormalizeProfileId(profile_id);
  if (pid.empty()) {
    return;
  }
  const std::string &spec = url.spec();
  if (spec.size() > 2048) {
    return;
  }
  base::DictValue map = LoadProfileHistoryMap(prefs);
  base::ListValue *list = map.FindList(pid);
  if (!list) {
    map.Set(pid, base::ListValue());
    list = map.FindList(pid);
  }
  if (!list->empty() && list->back().is_string() &&
      list->back().GetString() == spec) {
    return;
  }
  EraseStringFromList(*list, spec);
  list->Append(spec);
  while (list->size() > kMaxHistoryUrlsPerProfile) {
    list->erase(list->begin());
  }
  SaveProfileHistoryMap(prefs, map);
}

void RecordProfileHistoryVisitsBatch(
    PrefService *prefs, std::string_view profile_id,
    const std::vector<GURL> &urls_oldest_to_newest) {
  if (!prefs || urls_oldest_to_newest.empty()) {
    return;
  }
  const std::string pid = NormalizeProfileId(profile_id);
  if (pid.empty()) {
    return;
  }
  base::DictValue map = LoadProfileHistoryMap(prefs);
  base::ListValue *list = map.FindList(pid);
  if (!list) {
    map.Set(pid, base::ListValue());
    list = map.FindList(pid);
  }

  std::vector<std::string> combined;
  combined.reserve(list->size() + urls_oldest_to_newest.size());
  for (const base::Value &v : *list) {
    if (v.is_string() && v.GetString().size() <= 2048) {
      combined.push_back(v.GetString());
    }
  }
  for (const GURL &url : urls_oldest_to_newest) {
    if (!url.is_valid() ||
        (!url.SchemeIsHTTPOrHTTPS() && !url.SchemeIsFile())) {
      continue;
    }
    const std::string &spec = url.spec();
    if (spec.size() <= 2048) {
      combined.push_back(spec);
    }
  }

  // Scan backwards (newest to oldest) so duplicates move to the newest slot
  // and the newest kMaxHistoryUrlsPerProfile entries are always preserved.
  std::vector<std::string> kept_newest_first;
  kept_newest_first.reserve(
      std::min(combined.size(), kMaxHistoryUrlsPerProfile));
  std::unordered_set<std::string> seen;
  seen.reserve(std::min(combined.size(), kMaxHistoryUrlsPerProfile));
  for (auto it = combined.rbegin(); it != combined.rend(); ++it) {
    if (seen.insert(*it).second) {
      kept_newest_first.push_back(*it);
      if (kept_newest_first.size() >= kMaxHistoryUrlsPerProfile) {
        break;
      }
    }
  }

  base::ListValue next_list;
  for (auto it = kept_newest_first.rbegin(); it != kept_newest_first.rend();
       ++it) {
    next_list.Append(std::move(*it));
  }
  *list = std::move(next_list);
  SaveProfileHistoryMap(prefs, map);
}

void RemoveHistoryUrlFromProfile(PrefService *prefs,
                                 std::string_view profile_id, const GURL &url,
                                 bool *owned_elsewhere_out) {
  if (owned_elsewhere_out) {
    *owned_elsewhere_out = false;
  }
  if (!prefs || !url.is_valid()) {
    return;
  }
  const std::string pid = NormalizeProfileId(profile_id);
  const std::string &spec = url.spec();
  base::DictValue map = LoadProfileHistoryMap(prefs);
  if (base::ListValue *list = map.FindList(pid)) {
    EraseStringFromList(*list, spec);
  }
  bool elsewhere = false;
  for (const auto [other_pid, val] : map) {
    if (NormalizeProfileId(other_pid) == pid) {
      continue;
    }
    if (const base::ListValue *other_list = val.GetIfList();
        other_list && ListContainsString(*other_list, spec)) {
      elsewhere = true;
      break;
    }
  }
  if (owned_elsewhere_out) {
    *owned_elsewhere_out = elsewhere;
  }
  SaveProfileHistoryMap(prefs, map);
}

std::vector<GURL> ClearProfileHistoryIndex(PrefService *prefs,
                                           std::string_view profile_id) {
  std::vector<GURL> exclusive_urls;
  if (!prefs) {
    return exclusive_urls;
  }
  const std::string pid = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileHistoryMap(prefs);
  std::set<std::string> other_urls;
  for (const auto [other_pid, val] : map) {
    if (NormalizeProfileId(other_pid) == pid) {
      continue;
    }
    if (const base::ListValue *other_list = val.GetIfList()) {
      for (const base::Value &v : *other_list) {
        if (v.is_string()) {
          other_urls.insert(v.GetString());
        }
      }
    }
  }
  if (const base::ListValue *own = map.FindList(pid)) {
    for (const base::Value &v : *own) {
      if (v.is_string() && !other_urls.contains(v.GetString())) {
        GURL g(v.GetString());
        if (g.is_valid()) {
          exclusive_urls.push_back(std::move(g));
        }
      }
    }
  }
  map.Remove(pid);
  SaveProfileHistoryMap(prefs, map);
  return exclusive_urls;
}

std::string GetBookmarkNodeProfileId(const bookmarks::BookmarkNode *node) {
  const bookmarks::BookmarkNode *cur = node;
  while (cur) {
    std::string val;
    if (cur->GetMetaInfo(kBookmarkProfileMetaKey, &val) && !val.empty()) {
      std::string norm = NormalizeProfileId(val);
      return norm.empty() ? "personal" : norm;
    }
    cur = cur->parent();
  }
  return "personal";
}

bool IsBookmarkVisibleInProfile(const bookmarks::BookmarkNode *node,
                                std::string_view profile_id) {
  if (!node) {
    return false;
  }
  std::string want = NormalizeProfileId(profile_id);
  if (want.empty()) {
    want = "personal";
  }
  return GetBookmarkNodeProfileId(node) == want;
}

void SetBookmarkNodeProfileId(bookmarks::BookmarkModel *bm,
                              const bookmarks::BookmarkNode *node,
                              std::string_view profile_id) {
  if (!bm || !node || node->is_root() || bm->is_permanent_node(node)) {
    return;
  }
  std::string norm = NormalizeProfileId(profile_id);
  if (norm.empty()) {
    norm = "personal";
  }
  bm->SetNodeMetaInfo(node, kBookmarkProfileMetaKey, norm);
}

const bookmarks::BookmarkNode *FindBookmarkNodeForUrlInProfile(
    bookmarks::BookmarkModel *bm, const GURL &url,
    std::string_view profile_id) {
  if (!bm || !bm->loaded() || !url.is_valid()) {
    return nullptr;
  }
  const auto matches = bm->GetNodesByURL(url);
  const bookmarks::BookmarkNode *best = nullptr;
  for (const bookmarks::BookmarkNode *node : matches) {
    if (!node || !node->is_url() ||
        !IsBookmarkVisibleInProfile(node, profile_id)) {
      continue;
    }
    if (!best || node->date_added() >= best->date_added()) {
      best = node;
    }
  }
  return best;
}

std::string GetPasswordProfileId(const PrefService *prefs,
                                 std::string_view signon_realm,
                                 std::string_view username) {
  base::DictValue map = LoadProfilePasswordsMap(prefs);
  const std::string key = MakePasswordScopeKey(signon_realm, username);
  if (const std::string *pid = map.FindString(key); pid && !pid->empty()) {
    std::string norm = NormalizeProfileId(*pid);
    return norm.empty() ? "personal" : norm;
  }
  return "personal";
}

void SetPasswordProfileId(PrefService *prefs, std::string_view signon_realm,
                          std::string_view username,
                          std::string_view profile_id) {
  if (!prefs || signon_realm.empty()) {
    return;
  }
  std::string norm = NormalizeProfileId(profile_id);
  if (norm.empty()) {
    norm = "personal";
  }
  base::DictValue map = LoadProfilePasswordsMap(prefs);
  map.Set(MakePasswordScopeKey(signon_realm, username), norm);
  SaveProfilePasswordsMap(prefs, map);
}

void RemovePasswordProfileId(PrefService *prefs, std::string_view signon_realm,
                             std::string_view username) {
  if (!prefs || signon_realm.empty()) {
    return;
  }
  base::DictValue map = LoadProfilePasswordsMap(prefs);
  if (map.Remove(MakePasswordScopeKey(signon_realm, username))) {
    SaveProfilePasswordsMap(prefs, map);
  }
}

void EnsureProfileExtensionsMigrated(Profile *profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  PrefService *prefs = profile->GetPrefs();
  if (!prefs->FindPreference(kPrefProfileExtensionsJson)) {
    return;
  }
  base::DictValue map = LoadProfileExtensionsMap(prefs);
  if (!map.empty()) {
    return;
  }
  auto *reg = extensions::ExtensionRegistry::Get(profile);
  if (!reg) {
    return;
  }
  auto *ext_prefs = extensions::ExtensionPrefs::Get(profile);
  std::vector<std::string> ids;
  std::vector<std::string> disabled;
  auto collect = [&](const extensions::ExtensionSet &set, bool is_disabled) {
    for (const auto &ext : set) {
      if (!ext || extensions::Manifest::IsComponentLocation(ext->location())) {
        continue;
      }
      ids.push_back(ext->id());
      if (is_disabled) {
        disabled.push_back(ext->id());
      }
    }
  };
  collect(reg->enabled_extensions(), false);
  collect(reg->disabled_extensions(), true);
  if (ids.empty()) {
    return;
  }
  std::set<std::string> id_set(ids.begin(), ids.end());
  const std::string owner_profile = "personal";
  base::DictValue &entry = EnsureProfileExtEntry(map, owner_profile);
  base::ListValue *id_list = entry.FindList("ids");
  base::ListValue *dis_list = entry.FindList("disabled");
  base::ListValue *pin_list = entry.FindList("pinned");
  for (const auto &id : ids) {
    id_list->Append(id);
  }
  for (const auto &id : disabled) {
    dis_list->Append(id);
  }
  if (ext_prefs) {
    for (const auto &pid : ext_prefs->GetPinnedExtensions()) {
      if (id_set.contains(pid)) {
        pin_list->Append(pid);
      }
    }
  }
  SaveProfileExtensionsMap(prefs, map);
}

std::set<std::string> GetProfileExtensionIds(Profile *profile,
                                             std::string_view profile_id) {
  std::set<std::string> out;
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return out;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  if (const base::DictValue *entry = map.FindDict(key)) {
    if (const base::ListValue *ids = entry->FindList("ids")) {
      for (const base::Value &v : *ids) {
        if (v.is_string() && !v.GetString().empty()) {
          out.insert(v.GetString());
        }
      }
    }
  }
  return out;
}

std::set<std::string> GetProfileDisabledExtensionIds(
    Profile *profile, std::string_view profile_id) {
  std::set<std::string> out;
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return out;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  if (const base::DictValue *entry = map.FindDict(key)) {
    if (const base::ListValue *dis = entry->FindList("disabled")) {
      for (const base::Value &v : *dis) {
        if (v.is_string() && !v.GetString().empty()) {
          out.insert(v.GetString());
        }
      }
    }
  }
  return out;
}

std::vector<std::string> GetProfilePinnedExtensionIds(
    Profile *profile, std::string_view profile_id) {
  std::vector<std::string> out;
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return out;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  if (const base::DictValue *entry = map.FindDict(key)) {
    if (const base::ListValue *pins = entry->FindList("pinned")) {
      std::set<std::string> seen;
      for (const base::Value &v : *pins) {
        if (v.is_string() && !v.GetString().empty() &&
            seen.insert(v.GetString()).second) {
          out.push_back(v.GetString());
        }
      }
    }
  }
  return out;
}

void BindExtensionToProfile(Profile *profile, std::string_view profile_id,
                            std::string_view ext_id) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      ext_id.empty()) {
    return;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  base::DictValue &entry = EnsureProfileExtEntry(map, key);
  base::ListValue *ids = entry.FindList("ids");
  base::ListValue *dis = entry.FindList("disabled");
  if (!ListContainsString(*ids, ext_id)) {
    ids->Append(std::string(ext_id));
  }
  EraseStringFromList(*dis, ext_id);
  SaveProfileExtensionsMap(profile->GetPrefs(), map);
}

void SetProfileExtensionEnabled(Profile *profile, std::string_view profile_id,
                                std::string_view ext_id, bool enabled) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      ext_id.empty()) {
    return;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  base::DictValue &entry = EnsureProfileExtEntry(map, key);
  base::ListValue *ids = entry.FindList("ids");
  base::ListValue *dis = entry.FindList("disabled");
  if (!ListContainsString(*ids, ext_id)) {
    ids->Append(std::string(ext_id));
  }
  EraseStringFromList(*dis, ext_id);
  if (!enabled) {
    dis->Append(std::string(ext_id));
  }
  SaveProfileExtensionsMap(profile->GetPrefs(), map);
  if (key == ResolveActiveSpaceProfileId(profile->GetPrefs())) {
    if (auto *registrar = extensions::ExtensionRegistrar::Get(profile)) {
      if (enabled) {
        registrar->EnableExtension(std::string(ext_id));
      } else {
        registrar->DisableExtension(
            std::string(ext_id), {extensions::disable_reason::DISABLE_USER_ACTION});
      }
    }
  }
}

void SetProfileExtensionPinned(Profile *profile, std::string_view profile_id,
                               std::string_view ext_id, bool pinned) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      ext_id.empty()) {
    return;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  base::DictValue &entry = EnsureProfileExtEntry(map, key);
  base::ListValue *pins = entry.FindList("pinned");
  EraseStringFromList(*pins, ext_id);
  if (pinned) {
    pins->Append(std::string(ext_id));
  }
  SaveProfileExtensionsMap(profile->GetPrefs(), map);
  if (key == ResolveActiveSpaceProfileId(profile->GetPrefs())) {
    if (auto *ext_prefs = extensions::ExtensionPrefs::Get(profile)) {
      extensions::ExtensionIdList next;
      for (const base::Value &v : *pins) {
        if (v.is_string()) {
          next.push_back(v.GetString());
        }
      }
      ext_prefs->SetPinnedExtensions(next);
    }
  }
}

void ReorderProfilePinnedExtensions(
    Profile *profile, std::string_view profile_id,
    const std::vector<std::string> &ordered_ids) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  base::DictValue &entry = EnsureProfileExtEntry(map, key);
  base::ListValue *pins = entry.FindList("pinned");
  std::vector<std::string> current;
  std::set<std::string> current_set;
  for (const base::Value &v : *pins) {
    if (v.is_string() && current_set.insert(v.GetString()).second) {
      current.push_back(v.GetString());
    }
  }
  extensions::ExtensionIdList next;
  std::set<std::string> seen;
  for (const std::string &id : ordered_ids) {
    if (current_set.contains(id) && seen.insert(id).second) {
      next.push_back(id);
    }
  }
  for (const std::string &id : current) {
    if (seen.insert(id).second) {
      next.push_back(id);
    }
  }
  base::ListValue updated;
  for (const std::string &id : next) {
    updated.Append(id);
  }
  entry.Set("pinned", std::move(updated));
  SaveProfileExtensionsMap(profile->GetPrefs(), map);
  if (key == ResolveActiveSpaceProfileId(profile->GetPrefs())) {
    if (auto *ext_prefs = extensions::ExtensionPrefs::Get(profile)) {
      ext_prefs->SetPinnedExtensions(next);
    }
  }
}

void RemoveExtensionFromProfile(Profile *profile, std::string_view profile_id,
                                std::string_view ext_id,
                                bool *still_owned_elsewhere_out) {
  if (still_owned_elsewhere_out) {
    *still_owned_elsewhere_out = false;
  }
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      ext_id.empty()) {
    return;
  }
  EnsureProfileExtensionsMigrated(profile);
  const std::string key = NormalizeProfileId(profile_id);
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  if (base::DictValue *entry = map.FindDict(key)) {
    if (base::ListValue *ids = entry->FindList("ids")) {
      EraseStringFromList(*ids, ext_id);
    }
    if (base::ListValue *dis = entry->FindList("disabled")) {
      EraseStringFromList(*dis, ext_id);
    }
    if (base::ListValue *pins = entry->FindList("pinned")) {
      EraseStringFromList(*pins, ext_id);
    }
  }
  bool elsewhere = false;
  for (const auto [other_key, val] : map) {
    if (other_key == key) {
      continue;
    }
    if (const base::DictValue *other = val.GetIfDict()) {
      if (const base::ListValue *ids = other->FindList("ids");
          ids && ListContainsString(*ids, ext_id)) {
        elsewhere = true;
        break;
      }
    }
  }
  if (still_owned_elsewhere_out) {
    *still_owned_elsewhere_out = elsewhere;
  }
  SaveProfileExtensionsMap(profile->GetPrefs(), map);
}

void PurgeUninstalledExtensionFromAllProfiles(Profile *profile,
                                              std::string_view ext_id) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      ext_id.empty()) {
    return;
  }
  base::DictValue map = LoadProfileExtensionsMap(profile->GetPrefs());
  bool changed = false;
  for (auto [key, val] : map) {
    base::DictValue *entry = val.GetIfDict();
    if (!entry) {
      continue;
    }
    for (const char *field : {"ids", "disabled", "pinned"}) {
      if (base::ListValue *list = entry->FindList(field)) {
        const size_t before = list->size();
        EraseStringFromList(*list, ext_id);
        if (list->size() != before) {
          changed = true;
        }
      }
    }
  }
  if (changed) {
    SaveProfileExtensionsMap(profile->GetPrefs(), map);
  }
}

void SyncExtensionsForActiveProfile(Profile *profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      g_syncing_profile_extensions) {
    return;
  }
  if (auto *pending = static_cast<PendingExtensionSyncData *>(
          profile->GetUserData(kPendingExtSyncUserDataKey))) {
    pending->timer.Stop();
  }
  g_syncing_profile_extensions = true;
  EnsureProfileExtensionsMigrated(profile);
  const std::string active_profile =
      ResolveActiveSpaceProfileId(profile->GetPrefs());
  const std::set<std::string> owned =
      GetProfileExtensionIds(profile, active_profile);
  const std::set<std::string> disabled =
      GetProfileDisabledExtensionIds(profile, active_profile);
  const std::vector<std::string> pinned =
      GetProfilePinnedExtensionIds(profile, active_profile);

  auto *reg = extensions::ExtensionRegistry::Get(profile);
  auto *registrar = extensions::ExtensionRegistrar::Get(profile);
  auto *ext_prefs = extensions::ExtensionPrefs::Get(profile);
  if (reg && registrar) {
    std::vector<std::string> to_enable;
    std::vector<std::string> to_disable;
    for (const auto &ext : reg->disabled_extensions()) {
      if (!ext || extensions::Manifest::IsComponentLocation(ext->location())) {
        continue;
      }
      if (owned.contains(ext->id()) && !disabled.contains(ext->id())) {
        to_enable.push_back(ext->id());
      }
    }
    for (const auto &ext : reg->enabled_extensions()) {
      if (!ext || extensions::Manifest::IsComponentLocation(ext->location())) {
        continue;
      }
      if (!owned.contains(ext->id()) || disabled.contains(ext->id())) {
        to_disable.push_back(ext->id());
      }
    }
    for (const std::string &id : to_enable) {
      registrar->EnableExtension(id);
    }
    for (const std::string &id : to_disable) {
      registrar->DisableExtension(
          id, {extensions::disable_reason::DISABLE_USER_ACTION});
    }
  }
  if (ext_prefs) {
    extensions::ExtensionIdList active_pins;
    for (const std::string &pid : pinned) {
      if (owned.contains(pid) && !disabled.contains(pid)) {
        active_pins.push_back(pid);
      }
    }
    if (ext_prefs->GetPinnedExtensions() != active_pins) {
      ext_prefs->SetPinnedExtensions(active_pins);
    }
  }
  g_syncing_profile_extensions = false;
}

void ScheduleSyncExtensionsForActiveProfile(Profile *profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  auto *data = static_cast<PendingExtensionSyncData *>(
      profile->GetUserData(kPendingExtSyncUserDataKey));
  if (!data) {
    auto created = std::make_unique<PendingExtensionSyncData>(profile);
    data = created.get();
    profile->SetUserData(kPendingExtSyncUserDataKey, std::move(created));
  }
  data->timer.Start(FROM_HERE, base::Milliseconds(220),
                    base::BindOnce(&PendingExtensionSyncData::OnTimer,
                                   data->weak_factory_.GetWeakPtr()));
}

void FlushPendingExtensionSync(Profile *profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  auto *data = static_cast<PendingExtensionSyncData *>(
      profile->GetUserData(kPendingExtSyncUserDataKey));
  if (data && data->timer.IsRunning()) {
    data->timer.Stop();
    SyncExtensionsForActiveProfile(profile);
  }
}

base::ListValue LoadArchivedTabs(const PrefService *prefs) {
  base::ListValue out;
  if (!prefs || !prefs->FindPreference(kPrefArchivedTabs)) {
    return out;
  }
  const base::ListValue &raw = prefs->GetList(kPrefArchivedTabs);
  std::set<std::string> seen;
  for (const base::Value &entry : raw) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *id = d->FindString("id");
    const std::string *url = d->FindString("url");
    if (!id || id->empty() || !url || url->empty() || !seen.insert(*id).second) {
      continue;
    }
    base::DictValue item;
    item.Set("id", SanitizeChromeText(*id, 48));
    item.Set("url", SanitizeChromeText(*url, 512));
    const std::string *title = d->FindString("title");
    item.Set("title", SanitizeChromeText(title ? *title : "Archived tab", 120));
    const std::string *sp = d->FindString("spaceId");
    item.Set("spaceId", NormalizeSpaceId(sp ? *sp : "personal"));
    item.Set("archivedAtMs", d->FindDouble("archivedAtMs").value_or(0.0));
    item.Set("lastActiveMs", d->FindDouble("lastActiveMs").value_or(0.0));
    if (const std::string *fav = d->FindString("favicon");
        fav && !fav->empty() && fav->size() <= 16384 &&
        base::StartsWith(*fav, "data:image/", base::CompareCase::SENSITIVE)) {
      item.Set("favicon", *fav);
    }
    out.Append(std::move(item));
    if (out.size() >= kMaxArchivedTabs) {
      break;
    }
  }
  return out;
}

namespace {

std::string AppendArchivedEntry(PrefService *prefs, content::WebContents *wc,
                                std::string_view space_id) {
  if (!prefs || !wc) {
    return std::string();
  }
  GURL visible = wc->GetVisibleURL();
  GURL ext_url = visible.is_valid() ? visible : wc->GetLastCommittedURL();
  if (!ext_url.is_valid() || IsAssBlankStartUrl(ext_url)) {
    return std::string();
  }
  AssWebUIController::HandleAssURLReverse(&ext_url, nullptr);
  base::ListValue existing = LoadArchivedTabs(prefs);
  std::set<std::string> used;
  for (const base::Value &v : existing) {
    if (const base::DictValue *d = v.GetIfDict()) {
      if (const std::string *id = d->FindString("id")) {
        used.insert(*id);
      }
    }
  }
  int seq = 1;
  std::string aid;
  do {
    aid = "arch-" + base::NumberToString(seq++);
  } while (used.contains(aid));

  base::DictValue entry;
  entry.Set("id", aid);
  entry.Set("url", SanitizeChromeText(ext_url.spec(), 512));
  std::string title =
      SanitizeChromeText(base::UTF16ToUTF8(wc->GetTitle()), 120);
  if (title.empty()) {
    title = ext_url.has_host() ? SanitizeChromeText(ext_url.host(), 120)
                               : "Archived tab";
  }
  entry.Set("title", std::move(title));
  entry.Set("spaceId", NormalizeSpaceId(space_id));
  entry.Set("archivedAtMs", base::Time::Now().InMillisecondsFSinceUnixEpoch());
  const base::Time last_active = GetTabLastActiveTime(wc);
  entry.Set("lastActiveMs",
            last_active.is_null()
                ? base::Time::Now().InMillisecondsFSinceUnixEpoch()
                : last_active.InMillisecondsFSinceUnixEpoch());
  const std::string fav = EncodeFaviconDataUrl(wc);
  if (!fav.empty() && fav.size() <= 16384 &&
      base::StartsWith(fav, "data:image/", base::CompareCase::SENSITIVE)) {
    entry.Set("favicon", fav);
  }
  base::ListValue updated;
  updated.Append(std::move(entry));
  for (const base::Value &v : existing) {
    if (updated.size() >= kMaxArchivedTabs) {
      break;
    }
    updated.Append(v.Clone());
  }
  prefs->SetList(kPrefArchivedTabs, std::move(updated));
  return aid;
}

}  // namespace

int RunAutoArchiveSweep(Profile *profile,
                        std::optional<base::TimeDelta> override_age) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return 0;
  }
  PrefService *prefs = profile->GetPrefs();
  std::optional<base::TimeDelta> threshold =
      override_age.has_value() ? override_age : AutoArchiveDuration(prefs);
  if (!threshold.has_value()) {
    return 0;
  }
  auto *collection = ProfileBrowserCollection::GetForProfile(profile);
  if (!collection) {
    return 0;
  }
  const base::Time now = base::Time::Now();
  const std::string active_space =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));

  int archived_count = 0;
  collection->ForEach([&](BrowserWindowInterface *b) {
    if (!b || b->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
        !b->GetTabStripModel()) {
      return true;
    }
    TabStripModel *model = b->GetTabStripModel();
    const int active_idx = model->active_index();
    std::vector<content::WebContents *> to_close;
    int non_blank_remaining = 0;
    for (int i = 0; i < model->count(); ++i) {
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc) {
        continue;
      }
      if (!IsAssBlankStartUrl(wc->GetVisibleURL())) {
        ++non_blank_remaining;
      }
    }
    for (int i = 0; i < model->count(); ++i) {
      if (model->count() - static_cast<int>(to_close.size()) <= 1 ||
          non_blank_remaining <= 1) {
        break;
      }
      if (i == active_idx || model->IsTabPinned(i) ||
          model->GetSplitForTab(i).has_value()) {
        continue;
      }
      content::WebContents *wc = model->GetWebContentsAt(i);
      if (!wc || wc->IsCurrentlyAudible() ||
          ass_agent::AssAgentService::IsAgentTab(wc)) {
        continue;
      }
      const GURL &u = wc->GetVisibleURL();
      if (!u.is_valid() || IsAssBlankStartUrl(u)) {
        continue;
      }
      const base::Time last_active = GetTabLastActiveTime(wc);
      if (last_active.is_null() || (now - last_active) < *threshold) {
        continue;
      }
      const std::string sp = GetOrAssignTabSpace(wc, active_space);
      if (!AppendArchivedEntry(prefs, wc, sp).empty()) {
        to_close.push_back(wc);
        --non_blank_remaining;
      }
    }
    for (content::WebContents *wc : to_close) {
      const int idx = model->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab && model->count() > 1) {
        model->CloseWebContentsAt(idx, TabCloseTypes::CLOSE_NONE);
        ++archived_count;
      }
    }
    return true;
  });
  if (archived_count > 0) {
    NotifySpacesChanged(profile);
  }
  return archived_count;
}

bool ArchiveTabByIndex(BrowserWindowInterface *browser, int tab_index) {
  if (!browser || !browser->GetProfile() || !browser->GetProfile()->GetPrefs() ||
      browser->GetProfile()->IsOffTheRecord() || !browser->GetTabStripModel()) {
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  if (tab_index < 0 || tab_index >= model->count() || model->IsTabPinned(tab_index)) {
    return false;
  }
  content::WebContents *wc = model->GetWebContentsAt(tab_index);
  if (!wc || ass_agent::AssAgentService::IsAgentTab(wc) ||
      IsAssBlankStartUrl(wc->GetVisibleURL())) {
    return false;
  }
  PrefService *prefs = browser->GetProfile()->GetPrefs();
  const std::string active_space =
      NormalizeSpaceId(prefs->GetString(kPrefActiveSpace));
  const std::string sp = GetOrAssignTabSpace(wc, active_space);
  if (AppendArchivedEntry(prefs, wc, sp).empty()) {
    return false;
  }
  if (model->count() <= 1) {
    // Keep window alive cleanly by opening Start tab before closing last Today tab.
    GURL start_url("chrome://newtab/");
    AssWebUIController::HandleAssURLRewrite(&start_url, browser->GetProfile());
    NavigateParams params(browser, start_url, ui::PAGE_TRANSITION_TYPED);
    params.disposition = WindowOpenDisposition::kNewForegroundTab;
    Navigate(&params);
    if (content::WebContents *created = model->GetActiveWebContents()) {
      SetTabSpace(created, active_space);
    }
  }
  const int cur_idx = model->GetIndexOfWebContents(wc);
  if (cur_idx != TabStripModel::kNoTab && model->count() > 1) {
    model->CloseWebContentsAt(cur_idx, TabCloseTypes::CLOSE_NONE);
  }
  NotifySpacesChanged(browser->GetProfile());
  return true;
}

content::WebContents *RestoreArchivedTab(BrowserWindowInterface *browser,
                                         std::string_view archived_id) {
  if (!browser || !browser->GetProfile() || !browser->GetProfile()->GetPrefs() ||
      browser->GetProfile()->IsOffTheRecord() || !browser->GetTabStripModel() ||
      archived_id.empty()) {
    return nullptr;
  }
  Profile *profile = browser->GetProfile();
  PrefService *prefs = profile->GetPrefs();
  base::ListValue list = LoadArchivedTabs(prefs);
  std::optional<base::DictValue> target;
  base::ListValue kept;
  for (const base::Value &v : list) {
    const base::DictValue *d = v.GetIfDict();
    const std::string *id = d ? d->FindString("id") : nullptr;
    if (id && *id == archived_id && !target.has_value()) {
      target = d->Clone();
      continue;
    }
    kept.Append(v.Clone());
  }
  if (!target) {
    return nullptr;
  }
  prefs->SetList(kPrefArchivedTabs, std::move(kept));

  const std::string *raw_url = target->FindString("url");
  const std::string *raw_sp = target->FindString("spaceId");
  GURL dest = raw_url ? GURL(*raw_url) : GURL("chrome://newtab/");
  if (!dest.is_valid()) {
    dest = GURL("chrome://newtab/");
  }
  AssWebUIController::HandleAssURLRewrite(&dest, profile);
  std::string sp = NormalizeSpaceId(raw_sp ? *raw_sp : "personal");
  if (!HasSpaceId(LoadSpacesList(prefs), sp)) {
    sp = "personal";
  }

  TabStripModel *model = browser->GetTabStripModel();
  const std::optional<content::StoragePartitionConfig> cfg =
      ShouldUseDefaultPartition(dest) ? std::nullopt
                                      : PartitionConfigForSpace(profile, sp);
  scoped_refptr<content::SiteInstance> si =
      cfg.has_value()
          ? content::SiteInstance::CreateForFixedStoragePartition(
                profile, dest, *cfg)
          : content::SiteInstance::CreateForURL(profile, dest);
  content::WebContents::CreateParams create_params(profile, si);
  std::unique_ptr<content::WebContents> created =
      content::WebContents::Create(create_params);
  content::WebContents *wc = created.get();
  SetTabSpace(wc, sp);
  TouchTabSpaceActivity(wc);

  const int active_idx = model->active_index();
  const int first_unpinned = model->IndexOfFirstNonPinnedTab();
  const int insert_at =
      (active_idx != TabStripModel::kNoTab && active_idx >= first_unpinned)
          ? std::min(model->count(), active_idx + 1)
          : model->count();
  model->InsertWebContentsAt(insert_at, std::move(created),
                             AddTabTypes::ADD_ACTIVE);
  wc->GetController().LoadURL(dest, content::Referrer(),
                              ui::PAGE_TRANSITION_AUTO_BOOKMARK, std::string());
  SwitchBrowserToSpace(browser, sp, wc);
  NotifySpacesChanged(profile);
  return wc;
}

int RestoreAllArchivedTabs(BrowserWindowInterface *browser,
                           std::string_view space_id_filter) {
  if (!browser || !browser->GetProfile() || !browser->GetProfile()->GetPrefs() ||
      browser->GetProfile()->IsOffTheRecord()) {
    return 0;
  }
  PrefService *prefs = browser->GetProfile()->GetPrefs();
  base::ListValue list = LoadArchivedTabs(prefs);
  std::vector<std::string> ids;
  const std::string norm_filter =
      space_id_filter.empty() ? std::string() : NormalizeSpaceId(space_id_filter);
  for (const base::Value &v : list) {
    const base::DictValue *d = v.GetIfDict();
    const std::string *id = d ? d->FindString("id") : nullptr;
    const std::string *sp = d ? d->FindString("spaceId") : nullptr;
    if (!id || id->empty()) {
      continue;
    }
    if (!norm_filter.empty() && NormalizeSpaceId(sp ? *sp : "") != norm_filter) {
      continue;
    }
    ids.push_back(*id);
    if (ids.size() >= 25) {
      break;
    }
  }
  int count = 0;
  for (const std::string &id : ids) {
    if (RestoreArchivedTab(browser, id)) {
      ++count;
    }
  }
  return count;
}

bool DismissArchivedTab(PrefService *prefs, std::string_view archived_id) {
  if (!prefs || archived_id.empty()) {
    return false;
  }
  base::ListValue list = LoadArchivedTabs(prefs);
  base::ListValue kept;
  bool removed = false;
  for (const base::Value &v : list) {
    const base::DictValue *d = v.GetIfDict();
    const std::string *id = d ? d->FindString("id") : nullptr;
    if (id && *id == archived_id && !removed) {
      removed = true;
      continue;
    }
    kept.Append(v.Clone());
  }
  if (removed) {
    prefs->SetList(kPrefArchivedTabs, std::move(kept));
  }
  return removed;
}

void ClearArchivedTabs(PrefService *prefs, std::string_view space_id_filter) {
  if (!prefs) {
    return;
  }
  if (space_id_filter.empty()) {
    prefs->SetList(kPrefArchivedTabs, base::ListValue());
    return;
  }
  const std::string norm_filter = NormalizeSpaceId(space_id_filter);
  base::ListValue kept;
  for (const base::Value &v : LoadArchivedTabs(prefs)) {
    const base::DictValue *d = v.GetIfDict();
    const std::string *sp = d ? d->FindString("spaceId") : nullptr;
    if (NormalizeSpaceId(sp ? *sp : "") != norm_filter) {
      kept.Append(v.Clone());
    }
  }
  prefs->SetList(kPrefArchivedTabs, std::move(kept));
}

void EnsureAutoArchiveScheduler(Profile *profile) {
  if (!profile || profile->IsOffTheRecord() || !profile->IsRegularProfile()) {
    return;
  }
  auto *existing = static_cast<AutoArchiveSchedulerData *>(
      profile->GetUserData(kAutoArchiveSchedulerKey));
  if (!existing) {
    auto created = std::make_unique<AutoArchiveSchedulerData>(profile);
    existing = created.get();
    profile->SetUserData(kAutoArchiveSchedulerKey, std::move(created));
  }
  if (!existing->timer.IsRunning()) {
    existing->timer.Start(
        FROM_HERE, base::Minutes(15),
        base::BindRepeating(&AutoArchiveSchedulerData::OnTick,
                            existing->weak_factory_.GetWeakPtr()));
  }
}

base::ListValue LoadAirTrafficRules(const PrefService *prefs) {
  base::ListValue out;
  if (!prefs || !prefs->FindPreference(kPrefAirTrafficRules)) {
    return out;
  }
  const base::ListValue &raw = prefs->GetList(kPrefAirTrafficRules);
  std::set<std::string> seen;
  int seq = 1;
  for (const base::Value &entry : raw) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *raw_pat = d->FindString("pattern");
    const std::string *raw_sp = d->FindString("spaceId");
    if (!raw_pat || !raw_sp) {
      continue;
    }
    std::string pat = SanitizeChromeText(
        base::TrimWhitespaceASCII(*raw_pat, base::TRIM_ALL), 160);
    if (pat.empty()) {
      continue;
    }
    std::string sp = NormalizeSpaceId(*raw_sp);
    const std::string *raw_id = d->FindString("id");
    std::string id =
        (raw_id && !raw_id->empty())
            ? SanitizeChromeText(*raw_id, 48)
            : ("atc-" + base::NumberToString(seq++));
    while (!seen.insert(id).second) {
      id = "atc-" + base::NumberToString(seq++);
    }
    base::DictValue rule;
    rule.Set("id", std::move(id));
    rule.Set("pattern", std::move(pat));
    rule.Set("spaceId", std::move(sp));
    rule.Set("enabled", d->FindBool("enabled").value_or(true));
    out.Append(std::move(rule));
    if (out.size() >= kMaxAirTrafficRules) {
      break;
    }
  }
  return out;
}

void SaveAirTrafficRules(PrefService *prefs, const base::ListValue &rules) {
  if (!prefs) {
    return;
  }
  base::ListValue clean;
  std::set<std::string> seen;
  int seq = 1;
  for (const base::Value &entry : rules) {
    const base::DictValue *d = entry.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string *raw_pat = d->FindString("pattern");
    const std::string *raw_sp = d->FindString("spaceId");
    if (!raw_pat || !raw_sp) {
      continue;
    }
    std::string pat = SanitizeChromeText(
        base::TrimWhitespaceASCII(*raw_pat, base::TRIM_ALL), 160);
    if (pat.empty()) {
      continue;
    }
    std::string sp = NormalizeSpaceId(*raw_sp);
    const std::string *raw_id = d->FindString("id");
    std::string id =
        (raw_id && !raw_id->empty())
            ? SanitizeChromeText(*raw_id, 48)
            : ("atc-" + base::NumberToString(seq++));
    while (!seen.insert(id).second) {
      id = "atc-" + base::NumberToString(seq++);
    }
    base::DictValue rule;
    rule.Set("id", std::move(id));
    rule.Set("pattern", std::move(pat));
    rule.Set("spaceId", std::move(sp));
    rule.Set("enabled", d->FindBool("enabled").value_or(true));
    clean.Append(std::move(rule));
    if (clean.size() >= kMaxAirTrafficRules) {
      break;
    }
  }
  prefs->SetList(kPrefAirTrafficRules, std::move(clean));
}

std::optional<std::string> ResolveAirTrafficSpace(Profile *profile,
                                                  const GURL &url) {
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs() ||
      !url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return std::nullopt;
  }
  const PrefService *prefs = profile->GetPrefs();
  base::ListValue rules = LoadAirTrafficRules(prefs);
  if (rules.empty()) {
    return std::nullopt;
  }
  std::optional<std::string> rules_json = base::WriteJson(rules);
  if (!rules_json || rules_json->empty()) {
    return std::nullopt;
  }
  ass_perf::ScopedRustBytes out;
  const std::string &spec = url.spec();
  if (!ass_perf_route_space(spec.data(), spec.size(), rules_json->data(),
                            rules_json->size(), out.out_ptr(), out.out_len()) ||
      out.empty()) {
    return std::nullopt;
  }
  std::string matched = NormalizeSpaceId(out.as_string_view());
  base::ListValue spaces = LoadSpacesList(prefs);
  if (!HasSpaceId(spaces, matched)) {
    return std::nullopt;
  }
  // Security boundary: do not silently bounce external URLs into Agent Space.
  if (matched == "agent") {
    return std::nullopt;
  }
  return matched;
}

ExternalLinkRoute ResolveExternalLinkRoute(Profile *profile, const GURL &url) {
  ExternalLinkRoute out;
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    out.kind = ExternalLinkRoute::Kind::kActiveSpace;
    return out;
  }
  const PrefService *prefs = profile->GetPrefs();
  if (url.is_valid() && url.SchemeIsHTTPOrHTTPS()) {
    if (std::optional<std::string> atc_space =
            ResolveAirTrafficSpace(profile, url);
        atc_space && !atc_space->empty()) {
      out.kind = ExternalLinkRoute::Kind::kSpace;
      out.space_id = *atc_space;
      return out;
    }
  }
  const std::string def_target =
      prefs->FindPreference(kPrefAirTrafficDefaultTarget)
          ? std::string(base::TrimWhitespaceASCII(
                prefs->GetString(kPrefAirTrafficDefaultTarget), base::TRIM_ALL))
          : std::string("little_ass");
  if (def_target.empty() || def_target == "little_ass") {
    out.kind = prefs->FindPreference(kPrefPeekEnabled) &&
                       prefs->GetBoolean(kPrefPeekEnabled)
                   ? ExternalLinkRoute::Kind::kLittleAss
                   : ExternalLinkRoute::Kind::kActiveSpace;
    return out;
  }
  if (def_target == "active") {
    out.kind = ExternalLinkRoute::Kind::kActiveSpace;
    return out;
  }
  const std::string sp = NormalizeSpaceId(def_target);
  if (sp != "agent" && HasSpaceId(LoadSpacesList(prefs), sp)) {
    out.kind = ExternalLinkRoute::Kind::kSpace;
    out.space_id = sp;
    return out;
  }
  out.kind = ExternalLinkRoute::Kind::kActiveSpace;
  return out;
}

bool OpenExternalUrlInTargetSpace(Profile *profile, const GURL &url,
                                  std::string_view space_id) {
  if (!profile || profile->IsOffTheRecord() || !url.is_valid() ||
      !url.SchemeIsHTTPOrHTTPS()) {
    return false;
  }
  const PrefService *prefs = profile->GetPrefs();
  std::string sp = NormalizeSpaceId(space_id);
  if (prefs && !HasSpaceId(LoadSpacesList(prefs), sp)) {
    return false;
  }
  BrowserWindowInterface *browser =
      ProfileBrowserCollection::GetForProfile(profile)->FindTabbedBrowser();
  if (!browser) {
    browser = CreateBrowserWindow(
        BrowserWindowCreateParams(profile, /*from_user_gesture=*/true));
  }
  if (!browser || !browser->GetTabStripModel()) {
    return false;
  }
  TabStripModel *model = browser->GetTabStripModel();
  if (model->count() == 1 && model->GetWebContentsAt(0) &&
      IsAssBlankStartUrl(model->GetWebContentsAt(0)->GetVisibleURL()) &&
      !model->IsTabPinned(0)) {
    content::WebContents *moved = MoveOrAssignTabToSpace(
        browser, 0, sp, &url, /*switch_space=*/true);
    if (moved) {
      SetTabAtcLastRoutedUrl(moved, url.spec());
    }
    if (browser->GetWindow()) {
      browser->GetWindow()->Activate();
    }
    return moved != nullptr;
  }
  const std::optional<content::StoragePartitionConfig> cfg =
      PartitionConfigForSpace(profile, sp);
  scoped_refptr<content::SiteInstance> si =
      cfg.has_value()
          ? content::SiteInstance::CreateForFixedStoragePartition(profile, url,
                                                                  *cfg)
          : content::SiteInstance::CreateForURL(profile, url);
  content::WebContents::CreateParams create_params(profile, si);
  std::unique_ptr<content::WebContents> created =
      content::WebContents::Create(create_params);
  content::WebContents *wc = created.get();
  SetTabSpace(wc, sp);
  TouchTabSpaceActivity(wc);
  SetTabAtcLastRoutedUrl(wc, url.spec());
  const int active_idx = model->active_index();
  const int first_unpinned = model->IndexOfFirstNonPinnedTab();
  const int insert_at =
      (active_idx != TabStripModel::kNoTab && active_idx >= first_unpinned)
          ? std::min(model->count(), active_idx + 1)
          : model->count();
  model->InsertWebContentsAt(insert_at, std::move(created),
                             AddTabTypes::ADD_ACTIVE);
  wc->GetController().LoadURL(url, content::Referrer(),
                              ui::PAGE_TRANSITION_LINK, std::string());
  SwitchBrowserToSpace(browser, sp, wc);
  NotifySpacesChanged(profile);
  if (browser->GetWindow()) {
    browser->GetWindow()->Activate();
  }
  return true;
}

base::ListValue BuildMruTabsForBrowser(BrowserWindowInterface *browser) {
  base::ListValue out;
  if (!browser || !browser->GetTabStripModel()) {
    return out;
  }
  Profile *profile = browser->GetProfile();
  const bool is_private = profile && profile->IsOffTheRecord();
  const PrefService *prefs = profile ? profile->GetPrefs() : nullptr;
  const std::string active_space =
      (!is_private && prefs)
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "private";

  std::unordered_map<std::string, std::string> space_names;
  if (!is_private && prefs) {
    for (const base::Value &v : LoadSpacesList(prefs)) {
      if (const base::DictValue *sp = v.GetIfDict()) {
        const std::string *id = sp->FindString("id");
        const std::string *nm = sp->FindString("name");
        if (id && !id->empty()) {
          space_names[*id] = (nm && !nm->empty()) ? *nm : *id;
        }
      }
    }
  }

  struct Candidate {
    int index = -1;
    uint64_t seq = 0;
    bool active = false;
    bool same_space = false;
    content::WebContents *wc = nullptr;
    std::string space_id;
  };
  TabStripModel *model = browser->GetTabStripModel();
  const int active_idx = model->active_index();
  std::vector<Candidate> list;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents *wc = model->GetWebContentsAt(i);
    if (!wc) {
      continue;
    }
    const GURL &u = wc->GetVisibleURL();
    if (!model->IsTabPinned(i) && IsAssBlankStartUrl(u)) {
      continue;
    }
    const std::string sp =
        is_private ? "private" : GetOrAssignTabSpace(wc, active_space);
    auto *data =
        static_cast<SpaceTabUserData *>(wc->GetUserData(kSpaceTabUserDataKey));
    const uint64_t seq = data ? data->last_active_seq : 0;
    list.push_back(Candidate{i, seq, i == active_idx, sp == active_space, wc, sp});
  }

  std::sort(list.begin(), list.end(), [](const Candidate &a, const Candidate &b) {
    if (a.active != b.active) {
      return a.active > b.active;
    }
    if (a.seq != b.seq) {
      return a.seq > b.seq;
    }
    if (a.same_space != b.same_space) {
      return a.same_space > b.same_space;
    }
    return a.index < b.index;
  });

  for (const Candidate &c : list) {
    const GURL &u = c.wc->GetVisibleURL();
    std::string title =
        SanitizeChromeText(base::UTF16ToUTF8(c.wc->GetTitle()), 120);
    if (title.empty()) {
      title = u.has_host() ? SanitizeChromeText(u.host(), 120) : "New tab";
    }
    base::DictValue item;
    item.Set("index", c.index);
    item.Set("title", std::move(title));
    item.Set("url", u.is_valid() ? SanitizeChromeText(u.spec(), 256) : "");
    item.Set("host", u.has_host() ? SanitizeChromeText(u.host(), 96) : "");
    item.Set("spaceId", c.space_id);
    if (auto it = space_names.find(c.space_id); it != space_names.end()) {
      item.Set("spaceName", it->second);
    }
    item.Set("active", c.active);
    item.Set("pinned", model->IsTabPinned(c.index));
    const std::string fav = EncodeFaviconDataUrl(c.wc);
    if (!fav.empty()) {
      item.Set("favicon", fav);
    }
    const std::string fav2 = BuildFavicon2Url(profile, u);
    if (!fav2.empty()) {
      item.Set("favicon2", fav2);
    }
    out.Append(std::move(item));
  }
  return out;
}

void RouteNavigationForAirTrafficControl(BrowserWindowInterface *browser,
                                         content::WebContents **io_contents,
                                         const GURL &target_url) {
  if (!browser || !io_contents || !*io_contents ||
      browser->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL ||
      !target_url.is_valid() || !target_url.SchemeIsHTTPOrHTTPS()) {
    return;
  }
  Profile *profile = browser->GetProfile();
  if (!profile || profile->IsOffTheRecord() || !profile->GetPrefs()) {
    return;
  }
  content::WebContents *wc = *io_contents;
  if (ass_agent::AssAgentService::IsAgentTab(wc)) {
    return;
  }
  if (GetTabAtcLastRoutedUrl(wc) == target_url.spec()) {
    return;
  }
  std::optional<std::string> atc_space =
      ResolveAirTrafficSpace(profile, target_url);
  if (!atc_space || atc_space->empty()) {
    return;
  }
  SetTabAtcLastRoutedUrl(wc, target_url.spec());
  TabStripModel *model = browser->GetTabStripModel();
  if (!model) {
    return;
  }
  const int idx = model->GetIndexOfWebContents(wc);
  if (idx == TabStripModel::kNoTab) {
    return;
  }
  const std::string active_space =
      NormalizeSpaceId(profile->GetPrefs()->GetString(kPrefActiveSpace));
  const std::string tab_space = GetOrAssignTabSpace(wc, active_space);
  if (tab_space == *atc_space && active_space == *atc_space) {
    return;
  }
  const std::optional<content::StoragePartitionConfig> target_cfg =
      PartitionConfigForSpace(profile, *atc_space);
  const bool need_partition_reload =
      !ShouldUseDefaultPartition(target_url) && wc->GetSiteInstance() &&
      !PartitionConfigsMatch(wc->GetSiteInstance()
                                 ->GetSecurityPrincipal()
                                 .GetStoragePartitionConfig(),
                             target_cfg);
  content::WebContents *moved = MoveOrAssignTabToSpace(
      browser, idx, *atc_space, need_partition_reload ? &target_url : nullptr,
      /*switch_space=*/true);
  if (moved) {
    *io_contents = moved;
  }
}

bool IsSpaceSwitchBatchActive() { return g_space_switch_batch_active; }

void RegisterAgentSpaceHooks() {
  ass_agent::AgentSpaceHooks hooks;
  hooks.ensure_agent_space = base::BindRepeating(&EnsureAgentSpace);
  hooks.has_space = base::BindRepeating(
      [](Profile *profile, std::string_view space_id) -> bool {
        if (!profile || !profile->GetPrefs()) {
          return false;
        }
        return HasSpaceId(LoadSpacesList(profile->GetPrefs()),
                          NormalizeSpaceId(space_id));
      });
  hooks.is_space_allowed_for_agents = base::BindRepeating(
      [](Profile *profile, std::string_view space_id) -> bool {
        if (!profile || !profile->GetPrefs()) {
          return false;
        }
        return IsSpaceAllowedForAgents(profile->GetPrefs(), space_id);
      });
  hooks.open_background_tab_in_space =
      base::BindRepeating(&OpenBackgroundTabInSpace);
  hooks.get_tab_space_id =
      base::BindRepeating([](content::WebContents *wc) -> std::string {
        return GetAssignedTabSpace(wc);
      });
  hooks.list_spaces = base::BindRepeating(&ListSpacesForAgent);
  hooks.create_space = base::BindRepeating(&CreateSpaceForAgent);
  hooks.update_space = base::BindRepeating(&UpdateSpaceForAgent);
  hooks.switch_space = base::BindRepeating(&SwitchSpaceForAgent);
  hooks.move_tab_to_space = base::BindRepeating(&MoveTabToSpaceForAgent);
  hooks.pin_tab = base::BindRepeating(&PinTabForAgent);
  hooks.split_tabs = base::BindRepeating(&SplitTabsForAgent);
  hooks.query_history = base::BindRepeating(&QueryHistoryForAgent);
  hooks.query_bookmarks = base::BindRepeating(&QueryBookmarksForAgent);
  hooks.list_downloads = base::BindRepeating(&ListDownloadsForAgent);
  hooks.copy_cookies_between_spaces =
      base::BindRepeating(&CopyCookiesBetweenSpaces);
  ass_agent::SetAgentSpaceHooks(std::move(hooks));
}

} // namespace ass_webui
