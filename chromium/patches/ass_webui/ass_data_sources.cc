// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#include "chrome/browser/ass_webui/ass_data_sources.h"

#include <string>
#include <string_view>
#include <unordered_set>

#include "base/functional/bind.h"
#include "base/memory/ref_counted_memory.h"
#include "base/supports_user_data.h"
#include "chrome/browser/ass_webui/ass_webui_assets.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "chrome/browser/ass_webui/ass_webui_controller.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/webui/favicon_source.h"
#include "components/favicon_base/favicon_url_parser.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/url_data_source.h"
#include "content/public/browser/web_ui_data_source.h"
#include "services/network/public/mojom/content_security_policy.mojom.h"

namespace ass_webui {

namespace {

const void* const kAssRegisteredSourcesKey = &kAssRegisteredSourcesKey;

struct AssRegisteredSourcesData : public base::SupportsUserData::Data {
  bool resources_registered = false;
  bool favicon_registered = false;
  std::unordered_set<std::string> registered_hosts;
};

AssRegisteredSourcesData* GetOrCreateRegisteredSourcesData(
    content::BrowserContext* context) {
  auto* existing = static_cast<AssRegisteredSourcesData*>(
      context->GetUserData(kAssRegisteredSourcesKey));
  if (existing) {
    return existing;
  }
  auto created = std::make_unique<AssRegisteredSourcesData>();
  auto* raw = created.get();
  context->SetUserData(kAssRegisteredSourcesKey, std::move(created));
  return raw;
}

void ServeEmbeddedAsset(std::string_view bytes,
                        content::WebUIDataSource::GotDataCallback cb) {
  std::string copy(bytes);
  std::move(cb).Run(base::MakeRefCounted<base::RefCountedString>(std::move(copy)));
}

bool IsSharedResourcePath(std::string_view path) {
  return path == kTokensPath || path == kBorderBeamCssPath ||
         path == kDotArtPath || path == kThinkingOrbJsPath ||
         path == kApplyPath ||
         path == kColorPickerCssPath || path == kColorPickerJsPath ||
         path == kKubaiIconsCssPath || path == kKubaiIconsJsPath ||
         path == kMotionCssPath || path == kMotionJsPath ||
         path == kIconChromePath || path == kIconSafariPath ||
         path == kIconDiaPath || path == kIconArcPath || path == kIconZenPath ||
         path == kIconClaudePath || path == kIconCursorPath ||
         path == kIconOpenaiPath || path == kIconGeminiPath ||
         path == kIconAntigravityPath || path == kIconMcpPath;
}

void ServeSharedResource(std::string_view path,
                         content::WebUIDataSource::GotDataCallback cb) {
  std::string_view bytes;
  if (path == kTokensPath) {
    bytes = assets::kTokensCss;
  } else if (path == kBorderBeamCssPath) {
    bytes = assets::kBorderBeamCss;
  } else if (path == kDotArtPath) {
    bytes = assets::kDotArtJs;
  } else if (path == kThinkingOrbJsPath) {
    bytes = assets::kThinkingOrbJs;
  } else if (path == kColorPickerCssPath) {
    bytes = assets::kColorPickerCss;
  } else if (path == kColorPickerJsPath) {
    bytes = assets::kColorPickerJs;
  } else if (path == kKubaiIconsCssPath) {
    bytes = assets::kKubaiIconsCss;
  } else if (path == kKubaiIconsJsPath) {
    bytes = assets::kKubaiIconsJs;
  } else if (path == kMotionCssPath) {
    bytes = assets::kMotionCss;
  } else if (path == kMotionJsPath) {
    bytes = assets::kMotionJs;
  } else if (path == kIconChromePath) {
    bytes = assets::kIconChromeSvg;
  } else if (path == kIconSafariPath) {
    bytes = assets::kIconSafariSvg;
  } else if (path == kIconDiaPath) {
    bytes = assets::kIconDiaSvg;
  } else if (path == kIconArcPath) {
    bytes = assets::kIconArcSvg;
  } else if (path == kIconZenPath) {
    bytes = assets::kIconZenSvg;
  } else if (path == kIconClaudePath) {
    bytes = assets::kIconClaudeSvg;
  } else if (path == kIconCursorPath) {
    bytes = assets::kIconCursorSvg;
  } else if (path == kIconOpenaiPath) {
    bytes = assets::kIconOpenaiSvg;
  } else if (path == kIconGeminiPath) {
    bytes = assets::kIconGeminiSvg;
  } else if (path == kIconAntigravityPath) {
    bytes = assets::kIconAntigravitySvg;
  } else if (path == kIconMcpPath) {
    bytes = assets::kIconMcpSvg;
  } else {
    bytes = assets::kApplyJs;
  }
  ServeEmbeddedAsset(bytes, std::move(cb));
}

void ApplyStrictCsp(content::WebUIDataSource* source, bool allow_favicons) {
  source->UseStringsJs();
  source->DisableTrustedTypesCSP();
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::DefaultSrc, "default-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ScriptSrc,
      "script-src 'self' chrome://ass-resources;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::StyleSrc,
      "style-src 'self' chrome://ass-resources;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ImgSrc,
      allow_favicons
          ? "img-src 'self' chrome://ass-resources chrome://favicon2 "
            "chrome://extension-icon data:;"
          : "img-src 'self' chrome://ass-resources chrome://extension-icon "
            "data:;");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ConnectSrc, "connect-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::ObjectSrc, "object-src 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::FrameAncestors,
      "frame-ancestors 'none';");
  source->OverrideContentSecurityPolicy(
      network::mojom::CSPDirectiveName::TrustedTypes, "trusted-types 'none';");
}

void CreateAndRegisterResourcesSource(content::BrowserContext* context) {
  content::WebUIDataSource* source =
      content::WebUIDataSource::CreateAndAdd(context, kChromeResourcesHost);
  ApplyStrictCsp(source, /*allow_favicons=*/false);
  source->SetRequestFilter(
      base::BindRepeating([](const std::string& path) {
        return IsSharedResourcePath(StripQueryAndFragment(path));
      }),
      base::BindRepeating([](const std::string& path,
                             content::WebUIDataSource::GotDataCallback cb) {
        ServeSharedResource(StripQueryAndFragment(path), std::move(cb));
      }));
}

struct AssHostAssets {
  const char* host;
  const char* css_name;
  std::string_view css_bytes;
  const char* js_name;
  std::string_view js_bytes;
  std::string_view html_bytes;
  bool allow_favicons;
};

void RegisterHostSource(content::BrowserContext* context,
                        const AssHostAssets& entry) {
  content::WebUIDataSource* source =
      content::WebUIDataSource::CreateAndAdd(context, entry.host);
  ApplyStrictCsp(source, entry.allow_favicons);

  const std::string css_name(entry.css_name);
  const std::string js_name(entry.js_name);
  const std::string_view css_bytes = entry.css_bytes;
  const std::string_view js_bytes = entry.js_bytes;
  const std::string_view html_bytes = entry.html_bytes;

  source->SetRequestFilter(
      base::BindRepeating(
          [](std::string css, std::string js, const std::string& path) {
            const std::string_view p = StripQueryAndFragment(path);
            return p.empty() || p == "index.html" || p == css || p == js ||
                   IsSharedResourcePath(p);
          },
          css_name, js_name),
      base::BindRepeating(
          [](std::string css, std::string_view css_data, std::string js,
             std::string_view js_data, std::string_view html_data,
             const std::string& path,
             content::WebUIDataSource::GotDataCallback cb) {
            const std::string_view p = StripQueryAndFragment(path);
            if (IsSharedResourcePath(p)) {
              ServeSharedResource(p, std::move(cb));
            } else if (p == css) {
              ServeEmbeddedAsset(css_data, std::move(cb));
            } else if (p == js) {
              ServeEmbeddedAsset(js_data, std::move(cb));
            } else {
              ServeEmbeddedAsset(html_data, std::move(cb));
            }
          },
          css_name, css_bytes, js_name, js_bytes, html_bytes));
}

}  // namespace

void EnsureAssSourcesRegisteredForHost(content::BrowserContext* context,
                                       std::string_view host) {
  if (!context) {
    return;
  }

  static constexpr AssHostAssets kRegistry[] = {
      {kChromeChromeHost, "chrome.css", assets::kChromeCss, "chrome.js",
       assets::kChromeJs, assets::kChromeHtml, true},
      {kChromeCmdkHost, "cmdk.css", assets::kCmdkCss, "cmdk.js",
       assets::kCmdkJs, assets::kCmdkHtml, true},
      {kChromePopoverHost, "popover.css", assets::kPopoverCss, "popover.js",
       assets::kPopoverJs, assets::kPopoverHtml, true},
      {kChromeAgentOverlayHost, "agent-overlay.css", assets::kAgentOverlayCss,
       "agent-overlay.js", assets::kAgentOverlayJs, assets::kAgentOverlayHtml,
       false},
      {kChromeStartHost, "start.css", assets::kStartCss, "start.js",
       assets::kStartJs, assets::kStartHtml, true},
      {kChromeThemeHost, "theme.css", assets::kThemeCss, "theme.js",
       assets::kThemeJs, assets::kThemeHtml, false},
      {kChromeSettingsHost, "settings.css", assets::kSettingsCss, "settings.js",
       assets::kSettingsJs, assets::kSettingsHtml, false},
      {kChromeAgentsHost, "agents.css", assets::kAgentsCss, "agents.js",
       assets::kAgentsJs, assets::kAgentsHtml, false},
      {kChromeExtensionsHost, "extensions.css", assets::kExtensionsCss,
       "extensions.js", assets::kExtensionsJs, assets::kExtensionsHtml, false},
      {kChromeHistoryHost, "history.css", assets::kHistoryCss, "history.js",
       assets::kHistoryJs, assets::kHistoryHtml, true},
      {kChromeDownloadsHost, "downloads.css", assets::kDownloadsCss,
       "downloads.js", assets::kDownloadsJs, assets::kDownloadsHtml, false},
      {kChromeLibraryHost, "library.css", assets::kLibraryCss, "library.js",
       assets::kLibraryJs, assets::kLibraryHtml, true},
      {kChromeAboutHost, "about.css", assets::kAboutCss, "about.js",
       assets::kAboutJs, assets::kAboutHtml, true},
      {kChromeWelcomeHost, "welcome.css", assets::kWelcomeCss, "welcome.js",
       assets::kWelcomeJs, assets::kWelcomeHtml, false},
  };

  AssRegisteredSourcesData* reg = GetOrCreateRegisteredSourcesData(context);
  if (!reg->resources_registered) {
    CreateAndRegisterResourcesSource(context);
    reg->resources_registered = true;
  }

  if (!reg->favicon_registered) {
    if (Profile* profile = Profile::FromBrowserContext(context)) {
      content::URLDataSource::Add(
          profile, std::make_unique<FaviconSource>(
                       profile, chrome::FaviconUrlFormat::kFavicon2));
      reg->favicon_registered = true;
    }
  }

  const std::string host_key(host);
  if (reg->registered_hosts.contains(host_key)) {
    return;
  }
  for (const auto& entry : kRegistry) {
    if (host == entry.host) {
      RegisterHostSource(context, entry);
      reg->registered_hosts.insert(host_key);
      return;
    }
  }
}

}  // namespace ass_webui
