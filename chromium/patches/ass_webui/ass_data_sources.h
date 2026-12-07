// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_DATA_SOURCES_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_DATA_SOURCES_H_

#include <string_view>

namespace content {
class BrowserContext;
}

namespace ass_webui {

void EnsureAssSourcesRegisteredForHost(content::BrowserContext* context,
                                       std::string_view host);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_DATA_SOURCES_H_
