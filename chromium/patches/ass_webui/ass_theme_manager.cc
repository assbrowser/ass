// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_theme_manager.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "chrome/browser/ass_webui/ass_spaces_store.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "components/prefs/pref_service.h"

namespace ass_webui {

namespace {

constexpr int kChromeLightPercent = 5;
constexpr int kRaisedDarkPercent = 11;

double ChannelLuminance(uint8_t c) {
  double v = static_cast<double>(c) / 255.0;
  return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

double RelativeLuminance(SkColor c) {
  return 0.2126 * ChannelLuminance(SkColorGetR(c)) +
         0.7152 * ChannelLuminance(SkColorGetG(c)) +
         0.0722 * ChannelLuminance(SkColorGetB(c));
}

double MixLuminance(SkColor ink, SkColor ground, int percent) {
  double s = static_cast<double>(percent) / 100.0;
  auto mix_lin = [s](uint8_t a, uint8_t b) {
    double c = a * s + b * (1.0 - s);
    double v = c / 255.0;
    return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * mix_lin(SkColorGetR(ink), SkColorGetR(ground)) +
         0.7152 * mix_lin(SkColorGetG(ink), SkColorGetG(ground)) +
         0.0722 * mix_lin(SkColorGetB(ink), SkColorGetB(ground));
}

bool IsSupportedPattern(std::string_view p) {
  return p == "honeycomb" || p == "matrix" || p == "spiral";
}

bool IsSupportedShape(std::string_view s) {
  return s == "round" || s == "square";
}

}  // namespace

bool ResolveThemePresetColors(std::string_view id,
                              std::string* ink_out,
                              std::string* ground_out) {
  struct PresetPair {
    const char* id;
    const char* alias;
    const char* ink;
    const char* ground;
  };
  static constexpr PresetPair kPresets[] = {
      {"mono-dark", "ink", "#ffffff", "#000000"},
      {"mono-light", "paper-light", "#000000", "#ffffff"},
      {"blueprint", "", "#eef4ff", "#0a1628"},
      {"signal", "", "#ff8a6a", "#09090b"},
      {"moss", "", "#ddf3e4", "#0d1b14"},
      {"paper", "warm-paper", "#1a1714", "#f5efe6"},
      {"graphite", "", "#f2f2f3", "#141416"},
      {"espresso", "", "#f5e9dc", "#17110d"},
      {"cobalt", "", "#0a1933", "#edf3ff"},
      {"terminal", "", "#7cff9b", "#07110a"},
      {"plum", "", "#f7ebf9", "#180e1c"},
  };
  for (const auto& p : kPresets) {
    if (id == p.id || (p.alias[0] != '\0' && id == p.alias)) {
      if (ink_out) *ink_out = p.ink;
      if (ground_out) *ground_out = p.ground;
      return true;
    }
  }
  return false;
}

std::string MatchPresetIdForColors(std::string_view ink,
                                   std::string_view ground) {
  const std::string li = base::ToLowerASCII(ink);
  const std::string lg = base::ToLowerASCII(ground);
  for (const char* id : {"mono-dark", "mono-light", "blueprint", "signal",
                         "moss", "paper", "graphite", "espresso", "cobalt",
                         "terminal", "plum"}) {
    std::string pi, pg;
    if (ResolveThemePresetColors(id, &pi, &pg) && pi == li && pg == lg) {
      return id;
    }
  }
  return "custom";
}

// static
AssThemeConfig AssThemeConfig::Default() { return AssThemeConfig{}; }

// static
std::optional<AssThemeConfig> AssThemeConfig::FromDict(
    const base::DictValue& dict) {
  AssThemeConfig cfg;

  const base::Value* colors_val = dict.Find("colors");
  if (colors_val && !colors_val->is_none()) {
    const base::DictValue* colors = colors_val->GetIfDict();
    if (!colors) {
      return std::nullopt;
    }
    const std::string* ink_str = colors->FindString("ink");
    const std::string* ground_str = colors->FindString("ground");
    if (!ink_str || !ground_str) {
      return std::nullopt;
    }
    auto ink = AssWebUIController::ParseHexColor(*ink_str);
    auto ground = AssWebUIController::ParseHexColor(*ground_str);
    if (!ink || !ground ||
        AssWebUIController::ContrastRatio(*ink, *ground) < kContrastFloor) {
      return std::nullopt;
    }
    cfg.ink_hex = base::ToLowerASCII(*ink_str);
    cfg.ground_hex = base::ToLowerASCII(*ground_str);
    if (const std::string* art_str = colors->FindString("artInk");
        art_str && AssWebUIController::ParseHexColor(*art_str)) {
      const std::string art_low = base::ToLowerASCII(*art_str);
      if (art_low != *cfg.ink_hex) {
        cfg.art_ink_hex = art_low;
      }
    }
    if (const std::string* btn_str = colors->FindString("button");
        btn_str && AssWebUIController::ParseHexColor(*btn_str)) {
      const std::string btn_low = base::ToLowerASCII(*btn_str);
      if (btn_low != *cfg.ink_hex) {
        cfg.button_hex = btn_low;
      }
    }
    cfg.muted_share = AssWebUIController::ComputeMutedShare(*ink, *ground);
  }

  const std::string* pattern = dict.FindString("pattern");
  const std::string* shape = dict.FindString("shape");
  std::optional<int> density = dict.FindInt("density");
  std::optional<int> radius = dict.FindInt("radius");
  if (!pattern || !IsSupportedPattern(*pattern) || !shape ||
      !IsSupportedShape(*shape) || !density || *density < 5 || *density > 28 ||
      !radius || *radius < 0 || *radius > 16) {
    return std::nullopt;
  }

  cfg.pattern = *pattern;
  cfg.shape = *shape;
  cfg.density = *density;
  cfg.radius = *radius;
  return cfg;
}

bool ResolveEffectiveThemeColorsForSpace(const PrefService* prefs,
                                         std::string_view space_id,
                                         std::string* ink_out,
                                         std::string* ground_out,
                                         bool is_off_the_record,
                                         std::string* art_ink_out,
                                         std::string* button_out) {
  if (art_ink_out) art_ink_out->clear();
  if (button_out) button_out->clear();
  if (!prefs) {
    return false;
  }
  // Private windows never inherit Space-scoped themes.
  if (is_off_the_record) {
    if (prefs->FindPreference(kPrefPrivateThemeInk) &&
        prefs->FindPreference(kPrefPrivateThemeGround)) {
      const std::string ink_str = prefs->GetString(kPrefPrivateThemeInk);
      const std::string ground_str = prefs->GetString(kPrefPrivateThemeGround);
      auto ink = AssWebUIController::ParseHexColor(ink_str);
      auto ground = AssWebUIController::ParseHexColor(ground_str);
      if (ink && ground &&
          AssWebUIController::ContrastRatio(*ink, *ground) >= kContrastFloor) {
        if (ink_out) *ink_out = base::ToLowerASCII(ink_str);
        if (ground_out) *ground_out = base::ToLowerASCII(ground_str);
        if (art_ink_out && prefs->FindPreference(kPrefPrivateThemeArtInk)) {
          const std::string art_str = prefs->GetString(kPrefPrivateThemeArtInk);
          if (AssWebUIController::ParseHexColor(art_str)) {
            *art_ink_out = base::ToLowerASCII(art_str);
          }
        }
        if (button_out && prefs->FindPreference(kPrefPrivateThemeButton)) {
          const std::string btn_str = prefs->GetString(kPrefPrivateThemeButton);
          if (AssWebUIController::ParseHexColor(btn_str)) {
            *button_out = base::ToLowerASCII(btn_str);
          }
        }
        return true;
      }
    }
    // Fixed default Private window palette until the user explicitly changes it.
    if (ink_out) *ink_out = "#ffffff";
    if (ground_out) *ground_out = "#09090b";
    return true;
  }
  if (!space_id.empty()) {
    const std::string target_space = NormalizeSpaceId(space_id);
    if (prefs->FindPreference(kPrefSpacesJson)) {
      const base::ListValue spaces = LoadSpacesListWithDraft(prefs);
      for (const base::Value& v : spaces) {
        const base::DictValue* sp = v.GetIfDict();
        const std::string* sid = sp ? sp->FindString("id") : nullptr;
        if (!sid || *sid != target_space) {
          continue;
        }
        const std::string* tid = sp->FindString("themeId");
        if (tid && !tid->empty() && *tid != "inherit") {
          if (*tid == "custom") {
            const std::string* ci = sp->FindString("customInk");
            const std::string* cg = sp->FindString("customGround");
            if (ci && cg) {
              auto ink = AssWebUIController::ParseHexColor(*ci);
              auto ground = AssWebUIController::ParseHexColor(*cg);
              if (ink && ground &&
                  AssWebUIController::ContrastRatio(*ink, *ground) >=
                      kContrastFloor) {
                if (ink_out) *ink_out = base::ToLowerASCII(*ci);
                if (ground_out) *ground_out = base::ToLowerASCII(*cg);
                if (art_ink_out) {
                  if (const std::string* ca = sp->FindString("customArtInk");
                      ca && AssWebUIController::ParseHexColor(*ca)) {
                    *art_ink_out = base::ToLowerASCII(*ca);
                  }
                }
                if (button_out) {
                  if (const std::string* cb = sp->FindString("customButton");
                      cb && AssWebUIController::ParseHexColor(*cb)) {
                    *button_out = base::ToLowerASCII(*cb);
                  }
                }
                return true;
              }
            }
          } else {
            std::string pi, pg;
            if (ResolveThemePresetColors(*tid, &pi, &pg)) {
              if (ink_out) *ink_out = pi;
              if (ground_out) *ground_out = pg;
              return true;
            }
          }
        }
        break;
      }
    }
  }
  if (!prefs->FindPreference(kPrefThemeInk) ||
      !prefs->FindPreference(kPrefThemeGround)) {
    return false;
  }
  const std::string ink_str = prefs->GetString(kPrefThemeInk);
  const std::string ground_str = prefs->GetString(kPrefThemeGround);
  auto ink = AssWebUIController::ParseHexColor(ink_str);
  auto ground = AssWebUIController::ParseHexColor(ground_str);
  if (ink && ground &&
      AssWebUIController::ContrastRatio(*ink, *ground) >= kContrastFloor) {
    if (ink_out) *ink_out = base::ToLowerASCII(ink_str);
    if (ground_out) *ground_out = base::ToLowerASCII(ground_str);
    if (art_ink_out && prefs->FindPreference(kPrefThemeArtInk)) {
      const std::string art_str = prefs->GetString(kPrefThemeArtInk);
      if (AssWebUIController::ParseHexColor(art_str)) {
        *art_ink_out = base::ToLowerASCII(art_str);
      }
    }
    if (button_out && prefs->FindPreference(kPrefThemeButton)) {
      const std::string btn_str = prefs->GetString(kPrefThemeButton);
      if (AssWebUIController::ParseHexColor(btn_str)) {
        *button_out = base::ToLowerASCII(btn_str);
      }
    }
    return true;
  }
  return false;
}

bool ResolveThemeColorsForSpace(const PrefService* prefs,
                                std::string_view space_id,
                                std::string* ink_out,
                                std::string* ground_out,
                                bool is_off_the_record,
                                std::string* art_ink_out,
                                std::string* button_out) {
  return ResolveEffectiveThemeColorsForSpace(prefs, space_id, ink_out,
                                             ground_out, is_off_the_record,
                                             art_ink_out, button_out);
}

bool ResolveEffectiveThemeColors(const PrefService* prefs,
                                 std::string* ink_out,
                                 std::string* ground_out,
                                 bool is_off_the_record,
                                 std::string* art_ink_out,
                                 std::string* button_out) {
  if (!prefs) {
    return false;
  }
  const std::string active_space =
      prefs->FindPreference(kPrefActiveSpace)
          ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
          : "personal";
  return ResolveEffectiveThemeColorsForSpace(prefs, active_space, ink_out,
                                             ground_out, is_off_the_record,
                                             art_ink_out, button_out);
}

// static
AssThemeConfig AssThemeConfig::FromProfile(const Profile* profile) {
  AssThemeConfig cfg = Default();
  if (!profile || !profile->GetPrefs()) {
    return cfg;
  }
  const PrefService* prefs = profile->GetPrefs();
  std::string ink_str;
  std::string ground_str;
  std::string art_str;
  std::string btn_str;
  if (ResolveEffectiveThemeColors(prefs, &ink_str, &ground_str,
                                  profile->IsOffTheRecord(), &art_str,
                                  &btn_str)) {
    auto ink = AssWebUIController::ParseHexColor(ink_str);
    auto ground = AssWebUIController::ParseHexColor(ground_str);
    if (ink && ground) {
      cfg.ink_hex = std::move(ink_str);
      cfg.ground_hex = std::move(ground_str);
      if (!art_str.empty() && art_str != *cfg.ink_hex) {
        cfg.art_ink_hex = std::move(art_str);
      }
      if (!btn_str.empty() && btn_str != *cfg.ink_hex) {
        cfg.button_hex = std::move(btn_str);
      }
      cfg.muted_share = AssWebUIController::ComputeMutedShare(*ink, *ground);
    }
  }
  std::string pattern = prefs->GetString(kPrefThemePattern);
  if (IsSupportedPattern(pattern)) {
    cfg.pattern = std::move(pattern);
  }
  std::string shape = prefs->GetString(kPrefThemeShape);
  if (IsSupportedShape(shape)) {
    cfg.shape = std::move(shape);
  }
  cfg.density = std::clamp(prefs->GetInteger(kPrefThemeDensity), 5, 28);
  cfg.radius = std::clamp(prefs->GetInteger(kPrefThemeRadius), 0, 16);
  return cfg;
}

base::DictValue AssThemeConfig::ToDict() const {
  base::DictValue dict;
  if (ink_hex.has_value() && ground_hex.has_value()) {
    base::DictValue colors;
    colors.Set("ink", *ink_hex);
    colors.Set("ground", *ground_hex);
    if (art_ink_hex.has_value()) {
      colors.Set("artInk", *art_ink_hex);
    }
    if (button_hex.has_value()) {
      colors.Set("button", *button_hex);
    }
    dict.Set("colors", std::move(colors));
  } else {
    dict.Set("colors", base::Value());
  }
  dict.Set("pattern", pattern);
  dict.Set("shape", shape);
  dict.Set("density", density);
  dict.Set("radius", radius);
  dict.Set("muted", muted_share);
  return dict;
}

// static
std::optional<SkColor> AssWebUIController::ParseHexColor(
    std::string_view hex) {
  if (hex.size() != 7 || hex[0] != '#') {
    return std::nullopt;
  }
  uint32_t rgb = 0;
  if (!base::HexStringToUInt(hex.substr(1), &rgb)) {
    return std::nullopt;
  }
  return SkColorSetRGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

// static
double AssWebUIController::ContrastRatio(SkColor a, SkColor b) {
  double x = RelativeLuminance(a);
  double y = RelativeLuminance(b);
  return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

// static
int AssWebUIController::ComputeMutedShare(SkColor ink, SkColor ground) {
  const int mix_pct =
      RelativeLuminance(ground) > 0.4 ? kChromeLightPercent : kRaisedDarkPercent;
  const double surface = MixLuminance(ink, ground, mix_pct);
  for (int share = 60; share <= 100; ++share) {
    double m = MixLuminance(ink, ground, share);
    double r = (std::max(m, surface) + 0.05) / (std::min(m, surface) + 0.05);
    if (r >= kMutedFloor) {
      return share;
    }
  }
  return 100;
}

// static
void AssWebUIController::SyncThemeService(Profile* profile,
                                          const AssThemeConfig&) {
  if (!profile) {
    return;
  }
  // Ass owns its full chrome, frame, sidebar, and Start Page palette directly
  // via AssThemeConfig + NotifyAssThemeChanged. Calling Chromium's
  // ThemeService::BuildAutogeneratedThemeFromColor / UseDefaultTheme triggers
  // heavyweight BrowserWidget::UserChangedTheme -> FrameTypeChanged ->
  // SetBackgroundColor(kColorToolbar) window flashes across every Space switch
  // and live draft Space preview. Dispatch directly to live Ass views/WebUIs.
  NotifyAssThemeChanged(profile);
}

base::DictValue ResolveSpaceStartArt(const PrefService* prefs,
                                     std::string_view space_id) {
  base::DictValue out;
  std::string style = "mark";
  std::string motion = "gentle";

  if (prefs && !space_id.empty()) {
    const std::string target = NormalizeSpaceId(space_id);
    const base::ListValue spaces = LoadSpacesListWithDraft(prefs);
    for (const base::Value& v : spaces) {
      const base::DictValue* sp = v.GetIfDict();
      const std::string* sid = sp ? sp->FindString("id") : nullptr;
      if (!sid || *sid != target) {
        continue;
      }
      if (const base::DictValue* art = sp->FindDict("startArt")) {
        return SanitizeStartArtDict(*art);
      }
      break;
    }
  }
  out.Set("style", std::move(style));
  out.Set("motion", std::move(motion));
  return out;
}

bool UpdateSpaceStartArt(PrefService* prefs,
                         std::string_view space_id,
                         const base::DictValue& patch) {
  if (!prefs) {
    return false;
  }
  std::string target = space_id.empty()
                           ? NormalizeSpaceId(prefs->GetString(kPrefActiveSpace))
                           : NormalizeSpaceId(space_id);
  base::DictValue cur = ResolveSpaceStartArt(prefs, target);
  if (const std::string* s = patch.FindString("art_style");
      s && IsSupportedArtStyle(*s)) {
    cur.Set("style", *s);
  } else if (const std::string* s2 = patch.FindString("style");
             s2 && IsSupportedArtStyle(*s2)) {
    cur.Set("style", *s2);
  }
  if (const std::string* m = patch.FindString("art_motion");
      m && IsSupportedArtMotion(*m)) {
    cur.Set("motion", *m);
  } else if (const std::string* m2 = patch.FindString("motion");
             m2 && IsSupportedArtMotion(*m2)) {
    cur.Set("motion", *m2);
  }
  if (const base::Value* ig_val = patch.Find("image_grid")) {
    if (ig_val->is_none()) {
      cur.Remove("imageGrid");
    } else if (const base::DictValue* ig = ig_val->GetIfDict()) {
      if (auto clean_ig = SanitizeImageGridDict(*ig)) {
        cur.Set("imageGrid", std::move(*clean_ig));
      }
    }
  } else if (const base::DictValue* ig2 = patch.FindDict("imageGrid")) {
    if (auto clean_ig = SanitizeImageGridDict(*ig2)) {
      cur.Set("imageGrid", std::move(*clean_ig));
    }
  }
  base::DictValue sanitized = SanitizeStartArtDict(cur);

  if (target == kDraftSpaceId && HasDraftSpace(prefs)) {
    return UpdateDraftSpaceStartArt(prefs, sanitized);
  }

  base::ListValue spaces = LoadSpacesList(prefs);
  bool changed = false;
  for (base::Value& v : spaces) {
    if (base::DictValue* sp = v.GetIfDict()) {
      if (const std::string* sid = sp->FindString("id"); sid && *sid == target) {
        sp->Set("startArt", sanitized.Clone());
        changed = true;
        break;
      }
    }
  }
  if (changed) {
    SaveSpacesList(prefs, spaces);
  }
  return changed;
}

}  // namespace ass_webui
