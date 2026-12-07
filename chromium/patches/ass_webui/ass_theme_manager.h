// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_THEME_MANAGER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_THEME_MANAGER_H_

#include <string>
#include <string_view>

#include "base/values.h"

class PrefService;

namespace ass_webui {

bool ResolveThemePresetColors(std::string_view id,
                              std::string* ink_out,
                              std::string* ground_out);
std::string MatchPresetIdForColors(std::string_view ink,
                                   std::string_view ground);
bool ResolveThemeColorsForSpace(const PrefService* prefs,
                                std::string_view space_id,
                                std::string* ink_out,
                                std::string* ground_out,
                                bool is_off_the_record = false,
                                std::string* art_ink_out = nullptr,
                                std::string* button_out = nullptr);
base::DictValue ResolveSpaceStartArt(const PrefService* prefs,
                                     std::string_view space_id);
bool UpdateSpaceStartArt(PrefService* prefs,
                         std::string_view space_id,
                         const base::DictValue& patch);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_THEME_MANAGER_H_
