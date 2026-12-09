#!/usr/bin/env python3
"""Idempotent Chromium 158 wiring script for ass.

Wires branding (`ass`, `dev.ass.browser`, `Ass.icns`), `ass://` URL scheme +
WebUI controller/URL rewriter, ProfileKeyedService (`AssAgentServiceFactory`),
profile prefs, and `AssSidebarView` into a checked-out Chromium 158 `src/` tree.

Usage:
  python3 chromium/patches/wire_chromium.py [--dry-run] /path/to/chromium/src
"""

import os
import re
import shutil
import sys

_DRY_RUN = False
_DRY_RUN_CACHE: dict[str, str] = {}
_DRY_RUN_TOUCHED: set[str] = set()


def read_text(path: str) -> str:
    if _DRY_RUN and path in _DRY_RUN_CACHE:
        return _DRY_RUN_CACHE[path]
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def write_text(path: str, content: str) -> None:
    if _DRY_RUN:
        _DRY_RUN_CACHE[path] = content
        _DRY_RUN_TOUCHED.add(path)
        return
    with open(path, "w", encoding="utf-8") as f:
        f.write(content)


def copy_file(src_path: str, dst_path: str) -> None:
    if _DRY_RUN:
        if not os.path.isfile(src_path):
            raise RuntimeError(f"missing source asset: {src_path}")
        if not os.path.isdir(os.path.dirname(dst_path)):
            raise RuntimeError(f"missing destination dir: {os.path.dirname(dst_path)}")
        _DRY_RUN_TOUCHED.add(dst_path)
        return
    shutil.copy2(src_path, dst_path)


def brand_grd_to_ass(path: str) -> None:
    """Replace user-facing `Chromium` brand text in GRD/GRDP message bodies with lowercase `ass`."""
    if not os.path.isfile(path):
        return
    text = read_text(path)
    marker = "<!-- Ass: lowercase ass branding -->"
    if marker in text:
        return
    msg_re = re.compile(r"(<message\b[^>]*>)(.*?)(</message>)", re.DOTALL)

    def _rew_body(body: str) -> str:
        # Preserve ChromiumOS, Chrome/Chromium Authors legal attribution if needed,
        # and Chromedriver; rewrite user-facing product mentions to lowercase `ass`.
        out = re.sub(r"\bChromium\b(?!OS|\s+Authors)", "ass", body)
        return out

    updated = msg_re.sub(lambda m: m.group(1) + _rew_body(m.group(2)) + m.group(3), text)
    if updated.lstrip().startswith("<?xml"):
        idx = updated.find("?>")
        if idx != -1:
            updated = updated[: idx + 2] + "\n" + marker + updated[idx + 2 :]
        else:
            updated = marker + "\n" + updated
    else:
        updated = marker + "\n" + updated
    write_text(path, updated)


def patch_once(path: str, marker: str | tuple[str, ...], target: str, replacement: str) -> None:
    text = read_text(path)
    markers = (marker,) if isinstance(marker, str) else marker
    if any(m in text for m in markers):
        return
    if target not in text:
        raise RuntimeError(f"anchor not found in {path}: {target!r}")
    updated = text.replace(target, replacement, 1)
    write_text(path, updated)


def patch_variants(
    path: str,
    final_marker: str | tuple[str, ...],
    variants: list[tuple[str, str]],
) -> None:
    text = read_text(path)
    markers = (final_marker,) if isinstance(final_marker, str) else final_marker
    if any(m in text for m in markers):
        return
    for target, replacement in variants:
        if target in text:
            updated = text.replace(target, replacement, 1)
            write_text(path, updated)
            return
    raise RuntimeError(f"none of {len(variants)} anchors matched in {path}: {variants[0][0][:120]!r}")


def main() -> None:
    global _DRY_RUN
    dry_run = False
    positional: list[str] = []
    for arg in sys.argv[1:]:
        if arg in ("-n", "--dry-run"):
            dry_run = True
        elif arg in ("-h", "--help"):
            print("Usage: wire_chromium.py [--dry-run] /path/to/chromium/src", file=sys.stderr)
            sys.exit(0)
        elif arg.startswith("-"):
            print(f"wire_chromium.py: unknown option: {arg}", file=sys.stderr)
            sys.exit(2)
        else:
            positional.append(arg)
    if len(positional) != 1:
        print("Usage: wire_chromium.py [--dry-run] /path/to/chromium/src", file=sys.stderr)
        sys.exit(2)

    _DRY_RUN = dry_run
    _DRY_RUN_CACHE.clear()
    _DRY_RUN_TOUCHED.clear()
    src = os.path.abspath(positional[0])
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    if not os.path.isdir(os.path.join(src, "chrome", "browser")):
        raise RuntimeError(f"not a Chromium src checkout: {src}")

    # 1. Branding & App Icon (`ass`, `dev.ass.browser`).
    branding_path = os.path.join(src, "chrome", "app", "theme", "chromium", "BRANDING")
    branding = (
        "COMPANY_FULLNAME=ass\n"
        "COMPANY_SHORTNAME=ass\n"
        "PRODUCT_FULLNAME=ass\n"
        "PRODUCT_SHORTNAME=ass\n"
        "PRODUCT_INSTALLER_FULLNAME=ass\n"
        "PRODUCT_INSTALLER_SHORTNAME=ass\n"
        "COPYRIGHT=Copyright @LASTCHANGE_YEAR@ ass Authors. All rights reserved.\n"
        "MAC_BUNDLE_ID=dev.ass.browser\n"
        "MAC_CREATOR_CODE=AssB\n"
        "MAC_TEAM_ID=GHRAWHF7DJ\n"
    )
    if not os.path.isdir(os.path.dirname(branding_path)):
        raise RuntimeError(f"missing branding directory: {os.path.dirname(branding_path)}")
    write_text(branding_path, branding)

    icns_src = os.path.join(repo_root, "resources", "mac", "Ass.icns")
    icns_dst = os.path.join(src, "chrome", "app", "theme", "chromium", "mac", "app.icns")
    if os.path.isfile(icns_src):
        copy_file(icns_src, icns_dst)

    car_src = os.path.join(repo_root, "resources", "mac", "Assets.car")
    car_dst = os.path.join(src, "chrome", "app", "theme", "chromium", "mac", "Assets.car")
    if os.path.isfile(car_src):
        copy_file(car_src, car_dst)

    # Isolate ass's user data dir to `~/Library/Application Support/ass` instead of
    # unbranded Chromium's default `~/Library/Application Support/Chromium`.
    app_info_plist = os.path.join(src, "chrome", "app", "app-Info.plist")
    if os.path.isfile(app_info_plist):
        patch_once(
            app_info_plist,
            "<key>CrProductDirName</key>",
            "\t<key>CFBundleName</key>\n\t<string>${CHROMIUM_SHORT_NAME}</string>",
            "\t<key>CFBundleName</key>\n\t<string>${CHROMIUM_SHORT_NAME}</string>\n\t<key>CrProductDirName</key>\n\t<string>ass</string>",
        )
        patch_once(
            app_info_plist,
            "<key>CrProductDirName</key>\n\t<string>ass</string>",
            "<key>CrProductDirName</key>\n\t<string>Ass</string>",
            "<key>CrProductDirName</key>\n\t<string>ass</string>",
        )
        for old_str, new_str in (
            ("<string>Chromium Extension</string>", "<string>ass Extension</string>"),
            ("<string>Chromium Shortcut</string>", "<string>ass Shortcut</string>"),
            ("<string>org.chromium.extension</string>", "<string>dev.ass.browser.extension</string>"),
            ("<string>org.chromium.shortcut</string>", "<string>dev.ass.browser.shortcut</string>"),
        ):
            plist_text = read_text(app_info_plist)
            if old_str in plist_text:
                write_text(app_info_plist, plist_text.replace(old_str, new_str))

    # 2. Register `ass` standard + secure URL scheme in ChromeContentClient.
    content_client = os.path.join(src, "chrome", "common", "chrome_content_client.cc")
    patch_once(
        content_client,
        '"ass",',
        "    chrome::kChromeNativeScheme,        chrome::kChromeSearchScheme,",
        '    "ass",                            chrome::kChromeNativeScheme,\n    chrome::kChromeSearchScheme,',
    )
    patch_once(
        content_client,
        'schemes->secure_schemes.push_back("ass");',
        "  schemes->secure_schemes.push_back(chrome::kChromeSearchScheme);",
        '  schemes->secure_schemes.push_back("ass");\n  schemes->secure_schemes.push_back(chrome::kChromeSearchScheme);',
    )
    patch_once(
        content_client,
        'schemes->no_access_schemes.push_back("ass");',
        "  schemes->no_access_schemes.push_back(chrome::kChromeNativeScheme);",
        '  schemes->no_access_schemes.push_back("ass");\n  schemes->no_access_schemes.push_back(chrome::kChromeNativeScheme);',
    )

    # 2b. Mark `ass` as a browser-handled protocol in ProfileIOData so
    # ChildProcessSecurityPolicyImpl::CanRequestURL blocks untrusted web
    # renderers from navigating to or framing `ass://*` URLs (matching `chrome://`).
    profile_io_data = os.path.join(src, "chrome", "browser", "profiles", "profile_io_data.cc")
    patch_once(
        profile_io_data,
        '"ass",',
        "      content::kChromeUIScheme,\n      content::kChromeUIUntrustedScheme,",
        '      "ass",\n      content::kChromeUIScheme,\n      content::kChromeUIUntrustedScheme,',
    )

    # 2c. Strip dangerous release command-line switches at earliest startup in
    # ChromeMainDelegate::BasicStartupComplete before Chromium consumes them,
    # and enforce Ass zero-phone-home / memory / idle wakeup defaults.
    main_delegate = os.path.join(src, "chrome", "app", "chrome_main_delegate.cc")
    patch_once(
        main_delegate,
        "#include <string_view>",
        "#include <string>\n",
        "#include <string>\n#include <string_view>\n",
    )
    patch_once(
        main_delegate,
        '#include "base/environment.h"',
        '#include "base/command_line.h"',
        '#include "base/command_line.h"\n#include "base/environment.h"',
    )
    _ass_wave4_defaults = """    // Ass shipping privacy and Chrome-Stable-parity defaults:
    // - Exclude Chromium's unshipped QA fieldtrial_testing_config.json (just like
    //   Google Chrome Stable & Brave), so all security/memory-safety/V8/UX
    //   defaults (PartitionAlloc UAF quarantine, BackupRefPtr, AdvancedChecks,
    //   HangWatcher, SpareRendererForSitePerProcess, SkiaGraphite, V8) run at
    //   exact Chrome 158 Stable defaults without Canary/QA overrides.
    // - Disable only Google-proprietary services/telemetry and unused stock
    //   Chrome top-toolbar WebUIs replaced by Ass's sidebar.
    for (std::string_view sw : {
             "no-default-browser-check",
             "no-pings",
             "disable-background-networking",
             "disable-component-update",
             "disable-domain-reliability",
             "disable-sync",
             "disable-default-apps",
             "disable-chrome-login-prompt",
             "disable-stack-profiler",
             "disable-field-trial-config",
         }) {
      if (!ass_cmd->HasSwitch(sw)) {
        ass_cmd->AppendSwitch(sw);
      }
    }
    if (!ass_cmd->HasSwitch("allow-browser-signin")) {
      ass_cmd->AppendSwitchASCII("allow-browser-signin", "false");
    }
    std::string ass_disabled = ass_cmd->GetSwitchValueASCII("disable-features");
    for (std::string_view feat : {
             "AimEnabled",
             "AimServerEligibilityEnabled",
             "AimServerRequestOnStartupEnabled",
             "AimEligibilityComponentExtension",
             "PreconnectToSearch",
             "SearchWarmup",
             "NetworkTimeServiceQuerying",
             "OptimizationHints",
             "OptimizationGuideModelDownloading",
             "ContextualTasks",
             "ContextualTasksCookiePrefetch",
             "ApiContextualTasksPrivate",
             "AutofillServerCommunication",
             "LensOverlay",
             "WhatsNewUI",
             "ShoppingList",
             "GlobalMediaControlsCastStartStop",
             "PreloadTopChromeWebUI",
             "WebUIOmniboxPopup",
             "WebUIOmniboxAimPopup",
             "InitialWebUI",
             "WebUIReloadButton",
             "WebUIToolbar",
             "WebUILocationBar",
             "Prewarm",
             "PrewarmServiceWorkerRegistrationForDSE",
             "ApiGlicPrivate",
             "Glic",
             "LensSearchAimM3",
             "LensSearchAimM3EnUs",
             "LensSearchAimM3UseAimEligibility",
             "SegmentationPlatform",
             "SegmentationPlatformUkmEngine",
             "SpareRendererForSitePerProcess",
             "NtpComponentExtension",
         }) {
      if (ass_disabled.empty()) {
        ass_disabled.assign(feat);
      } else {
        bool seen = false;
        size_t start = 0;
        while (start <= ass_disabled.size()) {
          size_t comma = ass_disabled.find(',', start);
          if (comma == std::string::npos) {
            comma = ass_disabled.size();
          }
          std::string_view tok =
              std::string_view(ass_disabled).substr(start, comma - start);
          size_t cut = tok.find_first_of(":<");
          if (tok.substr(0, cut) == feat) {
            seen = true;
            break;
          }
          if (comma == ass_disabled.size()) {
            break;
          }
          start = comma + 1;
        }
        if (!seen) {
          if (ass_disabled.back() != ',') {
            ass_disabled.push_back(',');
          }
          ass_disabled.append(feat);
        }
      }
    }
    if (!ass_disabled.empty()) {
      ass_cmd->RemoveSwitch("disable-features");
      ass_cmd->AppendSwitchASCII("disable-features", ass_disabled);
    }
    std::string ass_enabled = ass_cmd->GetSwitchValueASCII("enable-features");
    for (std::string_view feat : {
             "CertificateTransparencyAskBeforeEnabling",
             "PartitionAllocMemoryReclaimer:interval/60s/mode/only-when-unprovisioning",
             "PartitionAllocSortSmallerSlotSpanFreeLists",
             "PartitionAllocStraightenLargerSlotSpanFreeLists",
         }) {
      const size_t feat_cut = feat.find_first_of(":<");
      const std::string_view feat_name = feat.substr(0, feat_cut);
      if (ass_enabled.empty()) {
        ass_enabled.assign(feat);
      } else {
        bool seen = false;
        size_t start = 0;
        while (start <= ass_enabled.size()) {
          size_t comma = ass_enabled.find(',', start);
          if (comma == std::string::npos) {
            comma = ass_enabled.size();
          }
          std::string_view tok =
              std::string_view(ass_enabled).substr(start, comma - start);
          size_t cut = tok.find_first_of(":<");
          if (tok.substr(0, cut) == feat_name) {
            seen = true;
            break;
          }
          if (comma == ass_enabled.size()) {
            break;
          }
          start = comma + 1;
        }
        if (!seen) {
          if (ass_enabled.back() != ',') {
            ass_enabled.push_back(',');
          }
          ass_enabled.append(feat);
        }
      }
    }
    if (!ass_enabled.empty()) {
      ass_cmd->RemoveSwitch("enable-features");
      ass_cmd->AppendSwitchASCII("enable-features", ass_enabled);
    }"""
    _old_md_end = """    if (!ass_allow_remote_debug) {
      ass_cmd->RemoveSwitch("remote-debugging-port");
      ass_cmd->RemoveSwitch("remote-debugging-pipe");
      ass_cmd->RemoveSwitch("remote-allow-origins");
    }
  }"""
    _new_md_end = """    if (!ass_allow_remote_debug) {
      ass_cmd->RemoveSwitch("remote-debugging-port");
      ass_cmd->RemoveSwitch("remote-debugging-pipe");
      ass_cmd->RemoveSwitch("remote-allow-origins");
    }
    if (ass_cmd->HasSwitch("ass-headless") && !ass_cmd->HasSwitch("headless")) {
      ass_cmd->AppendSwitchASCII("headless", "new");
    }
""" + _ass_wave4_defaults + """
  }"""
    if os.path.exists(main_delegate):
        _md_txt = read_text(main_delegate)
        _changed = False
        if "Ass shipping privacy and Chrome-Stable-parity defaults" not in _md_txt and _old_md_end in _md_txt:
            _md_txt = _md_txt.replace(_old_md_end, _new_md_end, 1)
            _changed = True
        if "ass_disabled.data() + start" in _md_txt:
            _md_txt = _md_txt.replace(
                "          std::string_view tok(ass_disabled.data() + start, comma - start);",
                "          std::string_view tok =\n              std::string_view(ass_disabled).substr(start, comma - start);",
                1,
            )
            _changed = True
        if _changed:
            write_text(main_delegate, _md_txt)
        if "Ass shipping privacy and Chrome-Stable-parity defaults" in _md_txt:
            patch_once(
                main_delegate,
                '"SpareRendererForSitePerProcess",',
                """             "NtpComponentExtension",
         }) {""",
                """             "LensSearchAimM3",
             "LensSearchAimM3EnUs",
             "LensSearchAimM3UseAimEligibility",
             "SegmentationPlatform",
             "SegmentationPlatformUkmEngine",
             "SpareRendererForSitePerProcess",
             "NtpComponentExtension",
         }) {""",
            )
            patch_variants(
                main_delegate,
                "PartitionAllocMemoryReclaimer:interval/60s/",
                [
                    (
                        '"PartitionAllocMemoryReclaimer:interval/30s/mode/only-when-unprovisioning",',
                        '"PartitionAllocMemoryReclaimer:interval/60s/mode/only-when-unprovisioning",',
                    ),
                    (
                        '"PartitionAllocMemoryReclaimer:interval/8s/mode/only-when-unprovisioning",',
                        '"PartitionAllocMemoryReclaimer:interval/60s/mode/only-when-unprovisioning",',
                    ),
                ],
            )
    patch_once(
        main_delegate,
        "Ass shipping privacy and Chrome-Stable-parity defaults",
        """std::optional<int> ChromeMainDelegate::BasicStartupComplete() {
  crash_reporter::InitializeCrashKeys();

#if BUILDFLAG(IS_CHROMEOS)
  ash::BootTimesRecorder::Get()->SaveChromeMainStats();
#endif""",
        """std::optional<int> ChromeMainDelegate::BasicStartupComplete() {
  crash_reporter::InitializeCrashKeys();

#if BUILDFLAG(IS_CHROMEOS)
  ash::BootTimesRecorder::Get()->SaveChromeMainStats();
#endif

  // Ass release switch sanitization: strip dangerous security-weakening flags
  // before Chromium initializes.
  if (auto* ass_cmd = base::CommandLine::ForCurrentProcess()) {
    for (std::string_view sw : {
             "no-sandbox",
             "disable-web-security",
             "disable-site-isolation-trials",
             "allow-running-insecure-content",
             "ignore-certificate-errors",
             "disable-gpu-sandbox",
             "load-extension",
             "disable-extensions-except",
             "js-flags",
             "renderer-cmd-prefix",
             "utility-cmd-prefix",
             "gpu-launcher",
         }) {
      ass_cmd->RemoveSwitch(sw);
    }
    auto ass_env = base::Environment::Create();
    const bool ass_allow_remote_debug =
        ass_env->GetVar("ASS_ALLOW_REMOTE_DEBUG").value_or("") == "1" ||
        ass_env->GetVar("ASS_TEST_WINDOW").value_or("") == "invisible";
    if (!ass_allow_remote_debug) {
      ass_cmd->RemoveSwitch("remote-debugging-port");
      ass_cmd->RemoveSwitch("remote-debugging-pipe");
      ass_cmd->RemoveSwitch("remote-allow-origins");
    }
""" + _ass_wave4_defaults + """
  }""",
    )
    patch_once(
        main_delegate,
        'ass_cmd->HasSwitch("ass-headless")',
        """    if (!ass_allow_remote_debug) {
      ass_cmd->RemoveSwitch("remote-debugging-port");
      ass_cmd->RemoveSwitch("remote-debugging-pipe");
      ass_cmd->RemoveSwitch("remote-allow-origins");
    }""",
        """    if (!ass_allow_remote_debug) {
      ass_cmd->RemoveSwitch("remote-debugging-port");
      ass_cmd->RemoveSwitch("remote-debugging-pipe");
      ass_cmd->RemoveSwitch("remote-allow-origins");
    }
    if (ass_cmd->HasSwitch("ass-headless") && !ass_cmd->HasSwitch("headless")) {
      ass_cmd->AppendSwitchASCII("headless", "new");
    }""",
    )

    # 2d. Suppress internal component updater background/on-demand pings to
    # update.googleapis.com when --disable-component-update is active (leaving
    # explicit user Chrome Web Store installs in WebstoreInstaller untouched).
    comp_cfg = os.path.join(
        src,
        "chrome",
        "browser",
        "component_updater",
        "chrome_component_updater_configurator.cc",
    )
    patch_once(
        comp_cfg,
        '#include "base/command_line.h"',
        '#include "base/check.h"\n',
        '#include "base/check.h"\n#include "base/command_line.h"\n',
    )
    patch_once(
        comp_cfg,
        "Ass: honor --disable-component-update",
        """std::vector<GURL> ChromeConfigurator::UpdateUrl() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return configurator_impl_.UpdateUrl();
}

std::vector<GURL> ChromeConfigurator::PingUrl() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  return configurator_impl_.PingUrl();
}""",
        """std::vector<GURL> ChromeConfigurator::UpdateUrl() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Ass: honor --disable-component-update for on-demand/internal components.
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          "disable-component-update")) {
    return {};
  }
  return configurator_impl_.UpdateUrl();
}

std::vector<GURL> ChromeConfigurator::PingUrl() const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          "disable-component-update")) {
    return {};
  }
  return configurator_impl_.PingUrl();
}""",
    )

    # 2e. Suppress unsolicited background accounts.google.com/ListAccounts calls
    # when browser sign-in (kSigninAllowed) is disabled (web page Google login
    # uses normal Blink/NetworkService HTTP cookies and stays intact).
    gaia_cookie_cc = os.path.join(
        src,
        "components",
        "signin",
        "internal",
        "identity_manager",
        "gaia_cookie_manager_service.cc",
    )
    patch_once(
        gaia_cookie_cc,
        "Ass: skip background /ListAccounts when browser sign-in is disabled",
        """signin::AccountsInCookieJarInfo GaiaCookieManagerService::ListAccounts() {
  if (list_accounts_stale_) {
    // `ListAccounts()` doesn't mean a change has happened that requires adding
    // a new /ListAccounts request even if there is one in-flight.
    // Only trigger a request, if none is ongoing.
    if (!std::ranges::contains(requests_, LIST_ACCOUNTS,
                               &GaiaCookieRequest::request_type)) {
      TriggerListAccounts();
    }
  }

  return CreateAccountsInCookieJarInfo();
}

signin::AccountsInCookieJarInfo
GaiaCookieManagerService::GetCachedListAccounts() {
  return CreateAccountsInCookieJarInfo();
}

void GaiaCookieManagerService::TriggerListAccounts() {""",
        """signin::AccountsInCookieJarInfo GaiaCookieManagerService::ListAccounts() {
  // Ass: skip background /ListAccounts when browser sign-in is disabled.
  if (auto* ass_prefs = signin_client_->GetPrefs();
      ass_prefs && ass_prefs->FindPreference(prefs::kSigninAllowed) &&
      !ass_prefs->GetBoolean(prefs::kSigninAllowed)) {
    return CreateAccountsInCookieJarInfo();
  }
  if (list_accounts_stale_) {
    // `ListAccounts()` doesn't mean a change has happened that requires adding
    // a new /ListAccounts request even if there is one in-flight.
    // Only trigger a request, if none is ongoing.
    if (!std::ranges::contains(requests_, LIST_ACCOUNTS,
                               &GaiaCookieRequest::request_type)) {
      TriggerListAccounts();
    }
  }

  return CreateAccountsInCookieJarInfo();
}

signin::AccountsInCookieJarInfo
GaiaCookieManagerService::GetCachedListAccounts() {
  return CreateAccountsInCookieJarInfo();
}

void GaiaCookieManagerService::TriggerListAccounts() {
  if (auto* ass_prefs = signin_client_->GetPrefs();
      ass_prefs && ass_prefs->FindPreference(prefs::kSigninAllowed) &&
      !ass_prefs->GetBoolean(prefs::kSigninAllowed)) {
    return;
  }""",
    )

    # 2f. Disable unbranded Chromium CQ StackSamplingProfiler by default so it
    # does not burn 10Hz-40Hz idle wakeups and suspend renderer threads during
    # normal use unless --start-stack-profiler is explicitly passed.
    profiler_cfg_cc = os.path.join(
        src,
        "chrome",
        "common",
        "profiler",
        "thread_profiler_configuration.cc",
    )
    patch_once(
        profiler_cfg_cc,
        "Ass: require explicit --start-stack-profiler",
        """  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch(switches::kDisableStackProfiler))
    return {std::nullopt, std::nullopt};""",
        """  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  // Ass: require explicit --start-stack-profiler so unbranded CQ builds do
  // not run 10Hz-40Hz background thread suspension on every launch.
  if (!command_line->HasSwitch(switches::kStartStackProfiler) ||
      command_line->HasSwitch(switches::kDisableStackProfiler))
    return {std::nullopt, std::nullopt};""",
    )

    # 3. GN dependencies (cycle-free modular targets).
    patch_once(
        os.path.join(src, "chrome", "browser", "BUILD.gn"),
        '"//chrome/browser/ass_webui",',
        '    "//chrome/browser/themes",\n',
        '    "//chrome/browser/ass_agent",\n    "//chrome/browser/ass_sidebar",\n    "//chrome/browser/ass_webui",\n    "//chrome/browser/themes",\n',
    )
    patch_once(
        os.path.join(src, "chrome", "browser", "BUILD.gn"),
        '"//chrome/browser/ass_sidebar",',
        '    "//chrome/browser/ass_webui",\n',
        '    "//chrome/browser/ass_sidebar",\n    "//chrome/browser/ass_webui",\n',
    )
    patch_once(
        os.path.join(src, "chrome", "browser", "prefs", "BUILD.gn"),
        '"//chrome/browser/ass_webui",',
        '    "//chrome/browser/accessibility",\n',
        '    "//chrome/browser/accessibility",\n    "//chrome/browser/ass_sidebar",\n    "//chrome/browser/ass_webui",\n',
    )
    patch_once(
        os.path.join(src, "chrome", "browser", "BUILD.gn"),
        "# Ass: browser_tabrestore header dep for core",
        '    "//chrome/browser/ass_webui",\n',
        '    # Ass: browser_tabrestore header dep for core\n    "//chrome/browser/ass_webui",\n    "//chrome/browser/ui:browser_tabrestore",\n',
    )
    patch_once(
        os.path.join(src, "chrome", "browser", "profiles", "BUILD.gn"),
        '"//chrome/browser/ass_agent",',
        '    "//chrome/browser/accessibility",\n',
        '    "//chrome/browser/accessibility",\n    "//chrome/browser/ass_agent",\n',
    )
    patch_once(
        os.path.join(src, "chrome", "browser", "profiles", "BUILD.gn"),
        '"//chrome/browser/ass_webui",',
        '    "//chrome/browser/ass_agent",\n',
        '    "//chrome/browser/ass_agent",\n    "//chrome/browser/ass_webui",\n',
    )
    patch_once(
        os.path.join(src, "chrome", "browser", "ui", "BUILD.gn"),
        '"//chrome/browser/ass_webui",',
        '    "//chrome/browser/themes",\n',
        '    "//chrome/browser/ass_agent",\n    "//chrome/browser/ass_sidebar",\n    "//chrome/browser/ass_webui",\n    "//chrome/browser/themes",\n',
    )

    # 4. Register AssWebUIControllerFactory & Profile StoragePartition resolver
    # in ChromeBrowserMainParts.
    browser_main = os.path.join(src, "chrome", "browser", "chrome_browser_main.cc")
    patch_once(
        browser_main,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ui/webui/chrome_web_ui_controller_factory.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"\n#include "chrome/browser/ui/navigator/browser_navigator.h"\n#include "chrome/browser/ui/webui/chrome_web_ui_controller_factory.h"',
    )
    patch_once(
        browser_main,
        '#include "chrome/browser/sessions/session_service_base.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"\n#include "chrome/browser/sessions/session_service.h"\n#include "chrome/browser/sessions/session_service_base.h"\n#include "chrome/browser/sessions/session_service_factory.h"\n#include "chrome/browser/ui/browser_tabrestore.h"\n#include "components/sessions/content/session_tab_helper.h"',
    )
    patch_once(
        browser_main,
        "ass_webui::AssWebUIControllerFactory::GetInstance()",
        "  content::WebUIControllerFactory::RegisterFactory(\n      ChromeWebUIControllerFactory::GetInstance());",
        "  SetAssNavigationSiteInstanceResolver(\n      &ass_webui::ResolveSiteInstanceForAssNavigation);\n  content::WebUIControllerFactory::RegisterFactory(\n      ass_webui::AssWebUIControllerFactory::GetInstance());\n  content::WebUIControllerFactory::RegisterFactory(\n      ChromeWebUIControllerFactory::GetInstance());",
    )
    patch_once(
        browser_main,
        "chrome::SetAssRestoredTabSpaceHooks(",
        "  SetAssNavigationSiteInstanceResolver(\n      &ass_webui::ResolveSiteInstanceForAssNavigation);",
        """  SetAssNavigationSiteInstanceResolver(
      &ass_webui::ResolveSiteInstanceForAssNavigation);
  SetAssTabSpaceGetter(&ass_webui::GetAssTabSpaceForSession);
  SetAssSpaceStoragePartitionResolver(
      &ass_webui::ResolveAssSpaceStoragePartition);
  ass_webui::SetTabSpaceSessionSyncFn(
      +[](content::WebContents* wc, std::string_view space_id) {
        if (!wc || space_id.empty()) {
          return;
        }
        Profile* p = Profile::FromBrowserContext(wc->GetBrowserContext());
        if (!p || p->IsOffTheRecord()) {
          return;
        }
        SessionService* ss = SessionServiceFactory::GetForProfileIfExisting(p);
        const auto* helper = sessions::SessionTabHelper::FromWebContents(wc);
        if (ss && helper && helper->window_id().is_valid() &&
            helper->session_id().is_valid()) {
          ss->AddTabExtraData(helper->window_id(), helper->session_id(),
                              "ass.space", std::string(space_id));
        }
      });
  chrome::SetAssRestoredTabSpaceHooks(
      &ass_webui::ResolveAssRestoredTabSiteInstance,
      &ass_webui::SetAssRestoredTabSpace);""",
    )
    patch_once(
        browser_main,
        "ass_webui::SetTabSpaceSessionSyncFn(",
        "  chrome::SetAssRestoredTabSpaceHooks(",
        """  ass_webui::SetTabSpaceSessionSyncFn(
      +[](content::WebContents* wc, std::string_view space_id) {
        if (!wc || space_id.empty()) {
          return;
        }
        Profile* p = Profile::FromBrowserContext(wc->GetBrowserContext());
        if (!p || p->IsOffTheRecord()) {
          return;
        }
        SessionService* ss = SessionServiceFactory::GetForProfileIfExisting(p);
        const auto* helper = sessions::SessionTabHelper::FromWebContents(wc);
        if (ss && helper && helper->window_id().is_valid() &&
            helper->session_id().is_valid()) {
          ss->AddTabExtraData(helper->window_id(), helper->session_id(),
                              "ass.space", std::string(space_id));
        }
      });
  chrome::SetAssRestoredTabSpaceHooks(""",
    )
    patch_once(
        browser_main,
        '#include "chrome/browser/sessions/session_service_factory.h"',
        '#include "chrome/browser/sessions/session_service_base.h"',
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"\n#include "chrome/browser/sessions/session_service.h"\n#include "chrome/browser/sessions/session_service_base.h"\n#include "chrome/browser/sessions/session_service_factory.h"\n#include "components/sessions/content/session_tab_helper.h"',
    )
    patch_once(
        browser_main,
        '#include "chrome/browser/ass_webui/ass_session_snapshot.h"',
        '#include "components/sessions/content/session_tab_helper.h"',
        '#include "components/sessions/content/session_tab_helper.h"\n#include "base/strings/utf_string_conversions.h"\n#include "chrome/browser/ass_webui/ass_session_snapshot.h"\n#include "chrome/browser/sessions/exit_type_service.h"\n#include "chrome/browser/ui/startup/startup_browser_creator_impl.h"\n#include "chrome/browser/ui/unload_controller.h"\n#include "components/sessions/core/serialized_navigation_entry.h"\n#include "components/sessions/core/session_types.h"\n#include "ui/base/page_transition_types.h"',
    )
    patch_once(
        browser_main,
        '#include "chrome/browser/ass_webui/ass_pq_updater.h"',
        '#include "chrome/browser/ass_webui/ass_session_snapshot.h"',
        '#include "chrome/browser/ass_webui/ass_pq_updater.h"\n#include "chrome/browser/ass_webui/ass_session_snapshot.h"',
    )
    patch_once(
        browser_main,
        "ass_webui::SetSessionSnapshotHooks(",
        """  chrome::SetAssRestoredTabSpaceHooks(
      &ass_webui::ResolveAssRestoredTabSiteInstance,
      &ass_webui::SetAssRestoredTabSpace);""",
        """  chrome::SetAssRestoredTabSpaceHooks(
      &ass_webui::ResolveAssRestoredTabSiteInstance,
      &ass_webui::SetAssRestoredTabSpace);
  ass_webui::SetSessionSnapshotHooks(
      +[](BrowserWindowInterface* browser,
          const GURL& url,
          const std::string& title,
          const std::string& space_id,
          bool pinned,
          bool select) -> content::WebContents* {
        if (!browser || !url.is_valid() || !browser->GetTabStripModel()) {
          return nullptr;
        }
        TabStripModel* model = browser->GetTabStripModel();
        const int tab_index =
            pinned ? model->IndexOfFirstNonPinnedTab() : model->count();
        sessions::SerializedNavigationEntry nav;
        nav.set_index(0);
        nav.set_virtual_url(url);
        nav.set_original_request_url(url);
        if (!title.empty()) {
          nav.set_title(base::UTF8ToUTF16(title));
        }
        nav.set_transition_type(ui::PAGE_TRANSITION_RELOAD);
        std::vector<sessions::SerializedNavigationEntry> navs;
        navs.push_back(std::move(nav));
        std::map<std::string, std::string> extra_data;
        if (!space_id.empty()) {
          extra_data["ass.space"] = space_id;
        }
        return chrome::AddRestoredTab(
            browser, navs, tab_index, /*selected_navigation=*/0,
            /*extension_app_id=*/std::string(), /*group=*/std::nullopt, select,
            pinned, base::TimeTicks(), base::Time(),
            /*storage_namespace=*/nullptr,
            sessions::SerializedUserAgentOverride(), extra_data,
            /*from_session_restore=*/true, /*is_active_browser=*/true);
      },
      +[](Profile* profile) {
        if (ExitTypeService* ets =
                ExitTypeService::GetInstanceForProfile(profile)) {
          ets->CreateCrashedLock().reset();
        }
      });
  UnloadController::SetAssBrowserClosingHook(
      +[](BrowserWindowInterface* browser) {
        ass_webui::NotifyBrowserClosingForSnapshot(
            browser, browser_shutdown::IsTryingToQuit());
      });
  StartupBrowserCreatorImpl::SetAssStartupSessionReconcileFn(
      &ass_webui::ReconcileStartupSession);""",
    )
    patch_once(
        browser_main,
        "ass_webui::EnsureSessionSnapshotTracker(",
        """  for (auto& chrome_extra_part : chrome_extra_parts_) {
    chrome_extra_part->PostProfileInit(profile, is_initial_profile);
  }""",
        """  for (auto& chrome_extra_part : chrome_extra_parts_) {
    chrome_extra_part->PostProfileInit(profile, is_initial_profile);
  }
  ass_webui::EnsureSessionSnapshotTracker(profile);""",
    )
    patch_once(
        browser_main,
        "ass_webui::NotifyUpdaterLaunchStarted(",
        "  ass_webui::EnsureSessionSnapshotTracker(profile);",
        "  ass_webui::EnsureSessionSnapshotTracker(profile);\n  ass_webui::NotifyUpdaterLaunchStarted(profile);",
    )

    # 4a2. Allow Sec-GPC as a CORS-exempt header so GPC never forces OPTIONS preflights.
    sys_net_mgr = os.path.join(
        src, "chrome", "browser", "net", "system_network_context_manager.cc"
    )
    patch_once(
        sys_net_mgr,
        '#include "net/http/http_request_headers.h"',
        '#include "net/base/features.h"',
        '#include "net/base/features.h"\n#include "net/http/http_request_headers.h"',
    )
    patch_once(
        sys_net_mgr,
        "net::HttpRequestHeaders::kSecGPC",
        "  glic::UpdateCorsExemptHeaders(network_context_params);",
        "  glic::UpdateCorsExemptHeaders(network_context_params);\n  network_context_params->cors_exempt_header_list.push_back(\n      net::HttpRequestHeaders::kSecGPC);",
    )
    cbc_gpc = os.path.join(
        src, "chrome", "browser", "chrome_content_browser_client.cc"
    )
    patch_once(
        cbc_gpc,
        '#include "net/http/http_request_headers.h"',
        '#include "net/base/url_util.h"',
        '#include "net/base/url_util.h"\n#include "net/http/http_request_headers.h"',
    )
    patch_once(
        cbc_gpc,
        "net::HttpRequestHeaders::kSecGPC",
        "  glic::UpdateCorsExemptHeaders(params);\n}",
        "  glic::UpdateCorsExemptHeaders(params);\n  params->cors_exempt_header_list.push_back(\n      net::HttpRequestHeaders::kSecGPC);\n}",
    )

    # 4b. Route new-tab navigations through Ass Space Profile StoragePartition.
    nav_h = os.path.join(src, "chrome", "browser", "ui", "navigator", "browser_navigator.h")
    patch_once(
        nav_h,
        "SetAssNavigationSiteInstanceResolver",
        '#include "base/memory/weak_ptr.h"',
        '#include "base/memory/scoped_refptr.h"\n#include "base/memory/weak_ptr.h"',
    )
    patch_once(
        nav_h,
        "AssNavigationSiteInstanceResolverFn",
        "struct NavigateParams;",
        """class BrowserWindowInterface;
class GURL;
namespace content {
class SiteInstance;
class WebContents;
}

using AssNavigationSiteInstanceResolverFn =
    scoped_refptr<content::SiteInstance> (*)(BrowserWindowInterface*,
                                             content::WebContents*,
                                             const GURL&);
void SetAssNavigationSiteInstanceResolver(
    AssNavigationSiteInstanceResolverFn resolver);

struct NavigateParams;""",
    )
    nav_cc = os.path.join(src, "chrome", "browser", "ui", "navigator", "browser_navigator.cc")
    patch_once(
        nav_cc,
        "g_ass_site_instance_resolver",
        "namespace {",
        """namespace {

AssNavigationSiteInstanceResolverFn g_ass_site_instance_resolver = nullptr;""",
    )
    patch_once(
        nav_cc,
        "void SetAssNavigationSiteInstanceResolver(",
        "base::WeakPtr<content::NavigationHandle> Navigate(NavigateParams* params) {",
        """void SetAssNavigationSiteInstanceResolver(
    AssNavigationSiteInstanceResolverFn resolver) {
  g_ass_site_instance_resolver = resolver;
}

base::WeakPtr<content::NavigationHandle> Navigate(NavigateParams* params) {""",
    )
    patch_once(
        nav_cc,
        "g_ass_site_instance_resolver(",
        """  scoped_refptr<content::SiteInstance> initial_site_instance_for_new_contents =
      params.opener ? params.opener->GetSiteInstance()
                    : tab_util::GetSiteInstanceForNewTab(
                          params.browser->GetProfile(), url);""",
        """  scoped_refptr<content::SiteInstance> initial_site_instance_for_new_contents =
      params.opener ? params.opener->GetSiteInstance() : nullptr;
  if (!initial_site_instance_for_new_contents && g_ass_site_instance_resolver) {
    initial_site_instance_for_new_contents = g_ass_site_instance_resolver(
        params.browser, params.source_contents.get(), url);
  }
  if (!initial_site_instance_for_new_contents) {
    initial_site_instance_for_new_contents =
        tab_util::GetSiteInstanceForNewTab(params.browser->GetProfile(), url);
  }""",
    )

    # 5. Register ass:// <-> chrome://ass-* & chrome://newtab -> ass://start URL handler.
    browser_client = os.path.join(src, "chrome", "browser", "chrome_content_browser_client.cc")
    patch_once(
        browser_client,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/chrome_content_browser_client.h"',
        '#include "chrome/browser/chrome_content_browser_client.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        browser_client,
        '#include "chrome/browser/ass_webui/ass_shield_throttle.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"\n#include "chrome/browser/ass_webui/ass_shield_throttle.h"',
    )
    patch_once(
        browser_client,
        "AssWebUIController::HandleAssURLRewrite",
        "  handler->AddHandlerPair(&HandleNewTabPageLocationOverride,\n                          BrowserURLHandler::null_handler());",
        "  handler->AddHandlerPair(&ass_webui::AssWebUIController::HandleAssURLRewrite,\n                          &ass_webui::AssWebUIController::HandleAssURLReverse);\n  handler->AddHandlerPair(&HandleNewTabPageLocationOverride,\n                          BrowserURLHandler::null_handler());",
    )
    patch_once(
        browser_client,
        "ass_webui::AssShieldThrottle::MaybeCreate(",
        """  if (auto glic_throttle = glic::GlicURLLoaderThrottle::MaybeCreate(
          profile, wc_getter, frame_tree_node_id, request)) {
    result.push_back(std::move(glic_throttle));
  }

  return result;
}""",
        """  if (auto glic_throttle = glic::GlicURLLoaderThrottle::MaybeCreate(
          profile, wc_getter, frame_tree_node_id, request)) {
    result.push_back(std::move(glic_throttle));
  }

  if (auto ass_shield_throttle = ass_webui::AssShieldThrottle::MaybeCreate(
          browser_context, wc_getter, frame_tree_node_id, request)) {
    result.push_back(std::move(ass_shield_throttle));
  }

  return result;
}""",
    )
    patch_once(
        browser_client,
        "ass_webui::AssShieldThrottle::MaybeCreateForKeepAlive(",
        """  if (auto contextual_tasks_throttle =
          contextual_tasks::ContextualTasksURLLoaderThrottle::MaybeCreate(
              profile, /*wc_getter=*/{})) {
    result.push_back(std::move(contextual_tasks_throttle));
  }

  return result;
}""",
        """  if (auto contextual_tasks_throttle =
          contextual_tasks::ContextualTasksURLLoaderThrottle::MaybeCreate(
              profile, /*wc_getter=*/{})) {
    result.push_back(std::move(contextual_tasks_throttle));
  }

  if (auto ass_shield_throttle =
          ass_webui::AssShieldThrottle::MaybeCreateForKeepAlive(
              browser_context, frame_tree_node_id)) {
    result.push_back(std::move(ass_shield_throttle));
  }

  return result;
}""",
    )
    patch_once(
        browser_client,
        "ass_webui::AssShieldProxyingURLLoaderFactory::MaybeProxyRequest(",
        """  if (type == URLLoaderFactoryType::kDocumentSubResource) {
    contextual_tasks::ContextualTasksSubresourceProxyingURLLoaderFactory::
        MaybeProxyRequest(browser_context, isolation_info, factory_builder);
    glic::GlicSubresourceProxyingURLLoaderFactory::MaybeProxyRequest(
        frame, factory_builder);
  }""",
        """  if (type == URLLoaderFactoryType::kDocumentSubResource) {
    contextual_tasks::ContextualTasksSubresourceProxyingURLLoaderFactory::
        MaybeProxyRequest(browser_context, isolation_info, factory_builder);
    glic::GlicSubresourceProxyingURLLoaderFactory::MaybeProxyRequest(
        frame, factory_builder);
  }

  ass_webui::AssShieldProxyingURLLoaderFactory::MaybeProxyRequest(
      browser_context, frame, type, request_initiator, isolation_info,
      factory_builder);""",
    )

    # 6. Register AssSidebarView and AssWebUIController profile prefs.
    browser_prefs = os.path.join(src, "chrome", "browser", "prefs", "browser_prefs.cc")
    patch_once(
        browser_prefs,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/prefs/browser_prefs.h"',
        '#include "chrome/browser/prefs/browser_prefs.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        browser_prefs,
        "ass_webui::AssWebUIController::RegisterProfilePrefs(registry);",
        "  AccessibilityLabelsService::RegisterProfilePrefs(registry);",
        "  AccessibilityLabelsService::RegisterProfilePrefs(registry);\n  ass_sidebar::AssSidebarView::RegisterProfilePrefs(registry);\n  ass_webui::AssWebUIController::RegisterProfilePrefs(registry);",
    )

    # 7. Register AssAgentServiceFactory on profile load.
    extra_profiles = os.path.join(
        src, "chrome", "browser", "profiles", "chrome_browser_main_extra_parts_profiles.cc"
    )
    patch_once(
        extra_profiles,
        '#include "chrome/browser/ass_agent/ass_agent_service.h"',
        '#include "chrome/browser/themes/theme_service_factory.h"',
        '#include "chrome/browser/ass_agent/ass_agent_service.h"\n#include "chrome/browser/themes/theme_service_factory.h"',
    )
    patch_once(
        extra_profiles,
        "ass_agent::AssAgentServiceFactory::GetInstance();",
        "  ThemeServiceFactory::GetInstance();",
        "  ass_agent::AssAgentServiceFactory::GetInstance();\n  ThemeServiceFactory::GetInstance();",
    )

    # 7b. Suppress Chromium's stock First-Run Experience ("Start Chromium") and
    # "Google API keys are missing" infobar; Ass ships its own ass://welcome.
    first_run_cc = os.path.join(
        src, "chrome", "browser", "ui", "startup", "first_run_service.cc"
    )
    patch_once(
        first_run_cc,
        "// Ass uses ass://welcome",
        """bool ShouldOpenFirstRun(Profile* profile) {
  return IsFirstRunEligibleProcess() && IsFirstRunEligibleProfile(profile) &&
         !IsFirstRunMarkedFinishedInPrefs();
}""",
        """bool ShouldOpenFirstRun(Profile* profile) {
  // Ass uses ass://welcome
  (void)profile;
  (void)&IsFirstRunEligibleProcess;
  (void)&IsFirstRunEligibleProfile;
  return false;
}""",
    )

    api_keys_infobar_cc = os.path.join(
        src, "chrome", "browser", "ui", "startup", "google_api_keys_infobar_delegate.cc"
    )
    patch_once(
        api_keys_infobar_cc,
        "// Ass ships without Google API keys",
        """void GoogleApiKeysInfoBarDelegate::Create(
    infobars::ContentInfoBarManager* infobar_manager) {
  infobar_manager->AddInfoBar(
      CreateConfirmInfoBar(std::unique_ptr<ConfirmInfoBarDelegate>(
          new GoogleApiKeysInfoBarDelegate())));
}""",
        """void GoogleApiKeysInfoBarDelegate::Create(
    infobars::ContentInfoBarManager* infobar_manager) {
  // Ass ships without Google API keys
  (void)infobar_manager;
}""",
    )

    default_browser_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "startup",
        "default_browser_prompt",
        "default_browser_prompt_manager.cc",
    )
    patch_once(
        default_browser_cc,
        "// Ass suppresses Chromium default-browser infobar",
        """bool DefaultBrowserPromptManager::MaybeShowPrompt() {
  SetAppMenuItemVisibility(true);

  if (!ShouldShowPrompts()) {
    return false;
  }

#if BUILDFLAG(IS_WIN)
  // If the experiment to separate the default browser prompt and the pin to
  // taskbar prompt is enabled, do not offer to pin to taskbar.
  if (base::FeatureList::IsEnabled(features::kSeparateDefaultAndPinPrompt)) {
    ShowPrompts(/*can_pin_to_taskbar=*/false);
    return true;
  }

  // On Windows, before showing the info bar, determine whether or not to
  // offer to pin to taskbar, and store that result in `this`.
  // base::Unretained is safe because DefaultBrowserInfobarManager is owned by
  // global singleton - DefaultBrowserPromptManager.
  browser_util::ShouldOfferToPin(
      ShellUtil::GetBrowserModelId(InstallUtil::IsPerUserInstall()),
      GetPinToTaskbarChannel(GetPromptSurface()),
      base::BindOnce(&DefaultBrowserPromptManager::OnCanPinToTaskbarResult,
                     base::Unretained(this)));
  return true;
#else
  ShowPrompts(/*can_pin_to_taskbar=*/false);
  return true;
#endif  // BUILDFLAG(IS_WIN)
}""",
        """bool DefaultBrowserPromptManager::MaybeShowPrompt() {
  // Ass suppresses Chromium default-browser infobar
  (void)&ShouldShowPrompts;
  return false;
}""",
    )

    # 8. Attach AssSidebarView inside BrowserView + BrowserViewTabbedLayoutImpl.
    layout_h = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "layout", "browser_view_layout.h"
    )
    patch_once(
        layout_h,
        "raw_ptr<views::View> ass_sidebar_view = nullptr;",
        "  raw_ptr<VerticalTabStripRegionView> vertical_tab_strip_region_view = nullptr;",
        "  raw_ptr<views::View> ass_sidebar_view = nullptr;\n  raw_ptr<VerticalTabStripRegionView> vertical_tab_strip_region_view = nullptr;",
    )

    bv_h = os.path.join(src, "chrome", "browser", "ui", "views", "frame", "browser_view.h")
    patch_once(
        bv_h,
        "namespace ass_sidebar {",
        "class BrowserViewLayout;",
        "namespace ass_sidebar {\nclass AssSidebarView;\n}\n\nclass BrowserViewLayout;",
    )
    patch_once(
        bv_h,
        "ass_sidebar::AssSidebarView* ass_sidebar_view() const",
        "  bool GetIsNormalType() const;",
        "  bool GetIsNormalType() const;\n  ass_sidebar::AssSidebarView* ass_sidebar_view() const { return ass_sidebar_view_; }",
    )
    patch_once(
        bv_h,
        "raw_ptr<ass_sidebar::AssSidebarView> ass_sidebar_view_ = nullptr;",
        "  raw_ptr<VerticalTabStripRegionView> vertical_tab_strip_region_view_ = nullptr;",
        "  raw_ptr<ass_sidebar::AssSidebarView> ass_sidebar_view_ = nullptr;\n  raw_ptr<VerticalTabStripRegionView> vertical_tab_strip_region_view_ = nullptr;",
    )

    bv_cc = os.path.join(src, "chrome", "browser", "ui", "views", "frame", "browser_view.cc")
    patch_once(
        bv_cc,
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
    )
    patch_once(
        bv_cc,
        '#include "chrome/browser/ass_sidebar/ass_extension_bridge.h"',
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"\n#include "chrome/browser/ass_sidebar/ass_extension_bridge.h"',
    )
    frame_gn = os.path.join(src, "chrome", "browser", "ui", "views", "frame", "BUILD.gn")
    patch_once(
        frame_gn,
        '"//chrome/browser/ass_sidebar:ass_extension_bridge",',
        '    "//chrome/browser/extensions",\n',
        '    "//chrome/browser/ass_sidebar:ass_extension_bridge",\n    "//chrome/browser/extensions",\n',
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_ = AddChildView(",
        "  auto* const vertical_tab_strip_state_controller =",
        "  if (GetIsNormalType()) {\n    ass_sidebar_view_ = AddChildView(\n        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));\n    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);\n    ass_sidebar::RegisterExtensionActionHandler(browser_.get());\n  }\n\n  auto* const vertical_tab_strip_state_controller =",
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);",
        "    ass_sidebar_view_ = AddChildView(\n        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));",
        "    ass_sidebar_view_ = AddChildView(\n        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));\n    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);",
    )
    patch_once(
        bv_cc,
        '!base::CommandLine::ForCurrentProcess()->HasSwitch("ass-headless")',
        "  if (GetIsNormalType()) {\n    ass_sidebar_view_ = AddChildView(",
        '  if (GetIsNormalType() &&\n      !base::CommandLine::ForCurrentProcess()->HasSwitch("ass-headless")) {\n    ass_sidebar_view_ = AddChildView(',
    )
    patch_once(
        bv_cc,
        "ass_sidebar::RegisterExtensionActionHandler(browser_.get());",
        "    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);",
        "    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);\n    ass_sidebar::RegisterExtensionActionHandler(browser_.get());",
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_ = nullptr;",
        "  vertical_tab_strip_region_view_ = nullptr;",
        "  ass_sidebar_view_ = nullptr;\n  vertical_tab_strip_region_view_ = nullptr;",
    )
    patch_once(
        bv_cc,
        "layout_views.ass_sidebar_view = ass_sidebar_view_;",
        "  layout_views.vertical_tab_strip_region_view = vertical_tab_strip_region_view_;",
        "  layout_views.ass_sidebar_view = ass_sidebar_view_;\n  layout_views.vertical_tab_strip_region_view = vertical_tab_strip_region_view_;",
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_->RegisterAccelerators(GetFocusManager());",
        """  SetLayoutManager(BrowserViewLayout::CreateLayout(
      std::make_unique<BrowserViewLayoutDelegateImpl>(*this), browser(),
      std::move(layout_views)));

  EnsureFocusOrder();""",
        """  SetLayoutManager(BrowserViewLayout::CreateLayout(
      std::make_unique<BrowserViewLayoutDelegateImpl>(*this), browser(),
      std::move(layout_views)));

  if (ass_sidebar_view_) {
    ass_sidebar_view_->RegisterAccelerators(GetFocusManager());
  }
  EnsureFocusOrder();""",
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_->FocusAddressBar();",
        "void BrowserView::SetFocusToLocationBar(bool is_user_initiated) {",
        "void BrowserView::SetFocusToLocationBar(bool is_user_initiated) {\n  if (ass_sidebar_view_ && ass_sidebar_view_->GetVisible()) {\n    if (is_user_initiated) {\n      ass_sidebar_view_->FocusAddressBar();\n    }\n    return;\n  }",
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_->IsPositionInWindowCaption(test_point)",
        "  if (vertical_tab_strip_region_view_ &&\n      vertical_tab_strip_region_view_->GetVisible()) {",
        """  if (ass_sidebar_view_ && ass_sidebar_view_->GetVisible()) {
    gfx::Point test_point(point);
    if (ConvertedHitTest(parent(), ass_sidebar_view_, &test_point)) {
      if (ass_sidebar_view_->IsPositionInWindowCaption(test_point)) {
        return HTNOWHERE;
      }
      return HTCLIENT;
    }
    const int top_caption_h = ass_sidebar_view_->IsRightSide() ? 38 : 8;
    if (point_in_browser_view_coords.y() < top_caption_h) {
      return HTNOWHERE;
    }
  }

  if (vertical_tab_strip_region_view_ &&
      vertical_tab_strip_region_view_->GetVisible()) {""",
    )
    patch_once(
        bv_cc,
        ("ass_sidebar_view_->palette().chrome", "ass_sidebar_view_->EffectiveChromeColor()"),
        "  GetWidget()->SetBackgroundColor(kColorToolbar);",
        """  GetWidget()->SetBackgroundColor(kColorToolbar);
  if (ass_sidebar_view_) {
    SetBackground(views::CreateSolidBackground(ass_sidebar_view_->EffectiveChromeColor()));
  }""",
    )
    patch_once(
        bv_cc,
        "ass_sidebar_view_->EffectiveChromeColor()",
        "SetBackground(views::CreateSolidBackground(ass_sidebar_view_->palette().chrome));",
        "SetBackground(views::CreateSolidBackground(ass_sidebar_view_->EffectiveChromeColor()));",
    )

    tabbed_layout_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "frame",
        "layout",
        "browser_view_tabbed_layout_impl.cc",
    )
    patch_once(
        tabbed_layout_cc,
        "bool ass_sidebar_active = false;",
        "  // Lay out horizontal tab strip region if present.",
        """  // Lay out native Ass chrome (`chrome://ass-chrome/`) in all 3 modes:
  // - Sidebar mode (`pref.width() > 0`): leading or trailing vertical sidebar.
  // - Collapsed / Top mode (`pref.height() > 0`): sleek top chrome strip/bar.
  // Stock Chromium horizontal tab strip & top toolbar stay suppressed always.
  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > ass_pref.width() + 240) {
      ass_sidebar_active = true;
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - ass_pref.width()
                            : params.visual_client_area.x();
      gfx::Rect ass_bounds(ass_x,
                           params.visual_client_area.y(),
                           ass_pref.width(),
                           params.visual_client_area.height());
      layout.AddChild(views().ass_sidebar_view, ass_bounds, true);
      params.InsetHorizontal(ass_pref.width(), /*leading=*/!ass_sidebar_is_right);
      needs_exclusion = false;
    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 120) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      gfx::Rect ass_bounds(params.visual_client_area.x(),
                           params.visual_client_area.y(),
                           params.visual_client_area.width(),
                           ass_pref.height());
      layout.AddChild(views().ass_sidebar_view, ass_bounds, true);
      params.SetTop(ass_bounds.bottom());
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }

  // Lay out horizontal tab strip region if present.""",
    )
    patch_once(
        tabbed_layout_cc,
        (
            "!ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal",
            "!ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kHorizontal",
        ),
        """  if (IsParentedTo(views().horizontal_tab_strip_region_view,
                   views().browser_view)) {
    gfx::Rect tabstrip_bounds;
    if (layout_data_->tab_strip_type == TabStripType::kHorizontal) {
      const int leading_margin = GetHorizontalTabStripLeadingMargin(params);
      tabstrip_bounds = GetBoundsWithExclusion(
          params, views().horizontal_tab_strip_region_view, leading_margin);
      params.SetTop(tabstrip_bounds.bottom() -
                    GetLayoutConstant(LayoutConstant::kTabstripToolbarOverlap));
      needs_exclusion = false;
    }
    layout.AddChild(views().horizontal_tab_strip_region_view, tabstrip_bounds,
                    layout_data_->tab_strip_type == TabStripType::kHorizontal);""",
        """  if (IsParentedTo(views().horizontal_tab_strip_region_view,
                   views().browser_view)) {
    gfx::Rect tabstrip_bounds;
    if (!ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal) {
      const int leading_margin = GetHorizontalTabStripLeadingMargin(params);
      tabstrip_bounds = GetBoundsWithExclusion(
          params, views().horizontal_tab_strip_region_view, leading_margin);
      params.SetTop(tabstrip_bounds.bottom() -
                    GetLayoutConstant(LayoutConstant::kTabstripToolbarOverlap));
      needs_exclusion = false;
    }
    layout.AddChild(views().horizontal_tab_strip_region_view, tabstrip_bounds,
                    !ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal);""",
    )
    patch_once(
        tabbed_layout_cc,
        (
            "if (ass_sidebar_active && IsParentedTo(views().top_container, views().browser_view))",
            "if (ass_suppress_stock && IsParentedTo(views().top_container, views().browser_view))",
        ),
        "  if (horizontal_layout.force_top_container_to_top &&\n      IsParentedTo(views().top_container, views().browser_view)) {",
        """  if (ass_sidebar_active && IsParentedTo(views().top_container, views().browser_view)) {
    layout.AddChild(views().top_container, gfx::Rect(), false);
  } else if (horizontal_layout.force_top_container_to_top &&
      IsParentedTo(views().top_container, views().browser_view)) {""",
    )
    patch_once(
        tabbed_layout_cc,
        (
            "if (!ass_sidebar_active && !horizontal_layout.force_top_container_to_top &&",
            "if (!ass_suppress_stock && !horizontal_layout.force_top_container_to_top &&",
        ),
        "  if (!horizontal_layout.force_top_container_to_top &&\n      IsParentedTo(views().top_container, views().browser_view)) {",
        "  if (!ass_sidebar_active && !horizontal_layout.force_top_container_to_top &&\n      IsParentedTo(views().top_container, views().browser_view)) {",
    )
    patch_once(
        tabbed_layout_cc,
        "gfx::Rect ass_contents_bounds(",
        """  auto& contents_layout =
      layout.AddChild(views().multi_contents_view,
                      gfx::Rect(content_left, params.visual_client_area.y(),
                                content_right - content_left,
                                params.visual_client_area.height()));""",
        """  gfx::Rect ass_contents_bounds(content_left, params.visual_client_area.y(),
                                content_right - content_left,
                                params.visual_client_area.height());
  if (ass_sidebar_active && !is_fullscreen(layout_data_->window_state)) {
    ass_contents_bounds.Inset(
        ass_chrome_is_top
            ? gfx::Insets::TLBR(0, 8, 8, 8)
            : (ass_sidebar_is_right ? gfx::Insets::TLBR(38, 8, 8, 0)
                                    : gfx::Insets::TLBR(8, 0, 8, 8)));
  }
  auto& contents_layout =
      layout.AddChild(views().multi_contents_view, ass_contents_bounds);""",
    )
    patch_once(
        tabbed_layout_cc,
        "// Ass suppress multi-contents top viewport separator hairline",
        """  const auto& separator_info = layout_data_->separator_info;
  views().multi_contents_view->SetShouldShowTopSeparator(
      separator_info.multi_contents_separator);""",
        """  // Ass suppress multi-contents top viewport separator hairline
  const auto& separator_info = layout_data_->separator_info;
  views().multi_contents_view->SetShouldShowTopSeparator(
      ass_sidebar_active ? false : separator_info.multi_contents_separator);""",
    )
    patch_once(
        tabbed_layout_cc,
        "// Ass rounded inset viewport frame",
        """    views().multi_contents_view->SetBackgroundRadii(content_corners);
  }""",
        """    views().multi_contents_view->SetBackgroundRadii(content_corners);
  }
  // Ass rounded inset viewport frame
  const bool ass_sidebar_active =
      IsParentedTo(views().ass_sidebar_view, views().browser_view) &&
      views().ass_sidebar_view->GetVisible();
  const bool ass_content_fs =
      views().ass_sidebar_view && views().ass_sidebar_view->GetID() == 3;
  if (ass_sidebar_active && !ass_content_fs) {
    views().multi_contents_view->SetBackgroundRadii(gfx::RoundedCornersF(10.0f));
  } else if (!in_glass_mode()) {
    views().multi_contents_view->SetBackgroundRadii(gfx::RoundedCornersF());
  }""",
    )
    _tl_rad = read_text(tabbed_layout_cc)
    _old_rad = """  if (ass_sidebar_active && !is_fullscreen(layout_data_->window_state)) {
    views().multi_contents_view->SetBackgroundRadii(gfx::RoundedCornersF(10.0f));"""
    _new_rad = """  const bool ass_content_fs =
      views().ass_sidebar_view && views().ass_sidebar_view->GetID() == 3;
  if (ass_sidebar_active && !ass_content_fs) {
    views().multi_contents_view->SetBackgroundRadii(gfx::RoundedCornersF(10.0f));"""
    if _old_rad in _tl_rad:
        _tl_rad = _tl_rad.replace(_old_rad, _new_rad, 1)
        write_text(tabbed_layout_cc, _tl_rad)

    # 9. macOS native titlebar transparency, hidden window title, 38px traffic-light
    # centering, and unified Ass chrome frame painting (eliminates bright white
    # native titlebar strip above Ass chrome).
    bnw_mac = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "browser_native_widget_mac.mm"
    )
    patch_once(
        bnw_mac,
        "// Ass: lock 38px native titlebar height",
        """void BrowserNativeWidgetMac::GetWindowFrameTitlebarHeight(
    bool* override_titlebar_height,
    float* titlebar_height) {""",
        """void BrowserNativeWidgetMac::GetWindowFrameTitlebarHeight(
    bool* override_titlebar_height,
    float* titlebar_height) {
  // Ass: lock 38px native titlebar height so macOS traffic lights center
  // cleanly inside Ass's 38px sidebar header, collapsed bar, and top tab strip.
  if (browser_view_ && browser_view_->GetIsNormalType()) {
    *override_titlebar_height = true;
    *titlebar_height = 38.0f;
    return;
  }""",
    )
    patch_once(
        bnw_mac,
        "// Ass: hide native window title on normal browser windows too.",
        """    // Hosted apps draw their own window title.
    if (browser_view_->GetIsWebAppType()) {
      params->window_title_hidden = true;
    }""",
        """    // Ass: hide native window title on normal browser windows too.
    params->window_title_hidden = true;""",
    )
    patch_once(
        bnw_mac,
        "ns_window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;",
        """  NativeWidgetMacNSWindow* ns_window = NativeWidgetMac::CreateNSWindow(params);
  touch_bar_delegate_ = [[BrowserWindowTouchBarViewsDelegate alloc]""",
        """  NativeWidgetMacNSWindow* ns_window = NativeWidgetMac::CreateNSWindow(params);
  if (browser_view_->GetIsNormalType()) {
    ns_window.titlebarAppearsTransparent = YES;
    ns_window.titleVisibility = NSWindowTitleHidden;
    if (@available(macOS 11.0, *)) {
      ns_window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
    }
  }
  touch_bar_delegate_ = [[BrowserWindowTouchBarViewsDelegate alloc]""",
    )

    bfv_mac = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "browser_frame_view_mac.mm"
    )
    patch_once(
        bfv_mac,
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
    )
    patch_variants(
        bfv_mac,
        "host->SetLayerAndCompositorOpaque(false);",
        [
            (
                """  // Ass: paint frame and NSWindow background with active Ass chrome token.
  if (auto* ass_sidebar = GetBrowserView()->ass_sidebar_view()) {
    if (ass_sidebar->SpaceGlass()) {
      canvas->DrawColor(SK_ColorTRANSPARENT, SkBlendMode::kSrc);
      if (GetWidget()) {
        if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
          window.opaque = NO;
          window.backgroundColor = [NSColor clearColor];
          window.titlebarAppearsTransparent = YES;
          window.titleVisibility = NSWindowTitleHidden;
          if (@available(macOS 11.0, *)) {
            window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
          }
        }
      }
      return;
    }
    const SkColor bg = ass_sidebar->EffectiveChromeColor();
    canvas->DrawColor(bg);
    if (GetWidget()) {
      if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
        window.backgroundColor = [NSColor colorWithSRGBRed:SkColorGetR(bg) / 255.0
                                                     green:SkColorGetG(bg) / 255.0
                                                      blue:SkColorGetB(bg) / 255.0
                                                     alpha:1.0];
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
        if (@available(macOS 11.0, *)) {
          window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
        }
      }
    }
    return;
  }""",
                """  // Ass: paint frame and NSWindow background with active Ass chrome token.
  if (auto* ass_sidebar = GetBrowserView()->ass_sidebar_view()) {
    if (ass_sidebar->SpaceGlass()) {
      canvas->DrawColor(SK_ColorTRANSPARENT, SkBlendMode::kSrc);
      if (GetWidget()) {
        if (auto* host = views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(
                GetWidget()->GetNativeWindow())) {
          if (!host->layer() || host->layer()->fills_bounds_opaquely()) {
            host->SetLayerAndCompositorOpaque(false);
          }
        }
        if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
          window.opaque = NO;
          window.backgroundColor = [[NSColor windowBackgroundColor]
              colorWithAlphaComponent:0.001];
          window.titlebarAppearsTransparent = YES;
          window.titleVisibility = NSWindowTitleHidden;
          if (@available(macOS 11.0, *)) {
            window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
          }
        }
      }
      return;
    }
    const SkColor bg = ass_sidebar->EffectiveChromeColor();
    canvas->DrawColor(bg);
    if (GetWidget()) {
      if (auto* host = views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(
              GetWidget()->GetNativeWindow())) {
        if (host->layer() && !host->layer()->fills_bounds_opaquely()) {
          host->SetLayerAndCompositorOpaque(true);
        }
      }
      if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
        window.opaque = YES;
        window.backgroundColor = [NSColor colorWithSRGBRed:SkColorGetR(bg) / 255.0
                                                     green:SkColorGetG(bg) / 255.0
                                                      blue:SkColorGetB(bg) / 255.0
                                                     alpha:1.0];
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
        if (@available(macOS 11.0, *)) {
          window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
        }
      }
    }
    return;
  }""",
            ),
            (
                """void BrowserFrameViewMac::OnPaint(gfx::Canvas* canvas) {
  if (!GetBrowserView()->GetIsNormalType() &&
      !GetBrowserView()->GetIsWebAppType()) {
    return;
  }

  // Ass: paint frame and NSWindow background with active Ass chrome token.
  if (auto* ass_sidebar = GetBrowserView()->ass_sidebar_view()) {
    const SkColor bg = ass_sidebar->palette().chrome;""",
                """void BrowserFrameViewMac::OnPaint(gfx::Canvas* canvas) {
  if (!GetBrowserView()->GetIsNormalType() &&
      !GetBrowserView()->GetIsWebAppType()) {
    return;
  }

  // Ass: paint frame and NSWindow background with active Ass chrome token.
  if (auto* ass_sidebar = GetBrowserView()->ass_sidebar_view()) {
    if (ass_sidebar->SpaceGlass()) {
      canvas->DrawColor(SK_ColorTRANSPARENT, SkBlendMode::kSrc);
      if (GetWidget()) {
        if (auto* host = views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(
                GetWidget()->GetNativeWindow())) {
          if (!host->layer() || host->layer()->fills_bounds_opaquely()) {
            host->SetLayerAndCompositorOpaque(false);
          }
        }
        if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
          window.opaque = NO;
          window.backgroundColor = [[NSColor windowBackgroundColor]
              colorWithAlphaComponent:0.001];
          window.titlebarAppearsTransparent = YES;
          window.titleVisibility = NSWindowTitleHidden;
          if (@available(macOS 11.0, *)) {
            window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
          }
        }
      }
      return;
    }
    const SkColor bg = ass_sidebar->EffectiveChromeColor();""",
            ),
            (
                """void BrowserFrameViewMac::OnPaint(gfx::Canvas* canvas) {
  if (!GetBrowserView()->GetIsNormalType() &&
      !GetBrowserView()->GetIsWebAppType()) {
    return;
  }""",
                """void BrowserFrameViewMac::OnPaint(gfx::Canvas* canvas) {
  if (!GetBrowserView()->GetIsNormalType() &&
      !GetBrowserView()->GetIsWebAppType()) {
    return;
  }

  // Ass: paint frame and NSWindow background with active Ass chrome token.
  if (auto* ass_sidebar = GetBrowserView()->ass_sidebar_view()) {
    if (ass_sidebar->SpaceGlass()) {
      canvas->DrawColor(SK_ColorTRANSPARENT, SkBlendMode::kSrc);
      if (GetWidget()) {
        if (auto* host = views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(
                GetWidget()->GetNativeWindow())) {
          if (!host->layer() || host->layer()->fills_bounds_opaquely()) {
            host->SetLayerAndCompositorOpaque(false);
          }
        }
        if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
          window.opaque = NO;
          window.backgroundColor = [[NSColor windowBackgroundColor]
              colorWithAlphaComponent:0.001];
          window.titlebarAppearsTransparent = YES;
          window.titleVisibility = NSWindowTitleHidden;
          if (@available(macOS 11.0, *)) {
            window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
          }
        }
      }
      return;
    }
    const SkColor bg = ass_sidebar->EffectiveChromeColor();
    canvas->DrawColor(bg);
    if (GetWidget()) {
      if (auto* host = views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(
              GetWidget()->GetNativeWindow())) {
        if (host->layer() && !host->layer()->fills_bounds_opaquely()) {
          host->SetLayerAndCompositorOpaque(true);
        }
      }
      if (NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow()) {
        window.opaque = YES;
        window.backgroundColor = [NSColor colorWithSRGBRed:SkColorGetR(bg) / 255.0
                                                     green:SkColorGetG(bg) / 255.0
                                                      blue:SkColorGetB(bg) / 255.0
                                                     alpha:1.0];
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
        if (@available(macOS 11.0, *)) {
          window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
        }
      }
    }
    return;
  }""",
            ),
        ],
    )

    imm_cocoa = os.path.join(
        src,
        "components",
        "remote_cocoa",
        "app_shim",
        "immersive_mode_controller_cocoa.mm",
    )
    patch_once(
        imm_cocoa,
        "// Ass: keep titlebarSeparatorStyle None after fullscreen exit.",
        "  browser_window_.titlebarSeparatorStyle = NSTitlebarSeparatorStyleAutomatic;",
        "  // Ass: keep titlebarSeparatorStyle None after fullscreen exit.\n  browser_window_.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;",
    )

    # 10. macOS native fullscreen edge-to-edge fix:
    # Disable Chromium's immersive tabbed NSToolbar fullscreen overlay for normal
    # Ass windows (AssSidebarView owns chrome inside BrowserView; keeping stock
    # immersive tabbed mode created a giant ~72px gray NSToolbarFullScreenWindow
    # bar above BrowserView in fullscreen).
    wfc_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "window_feature_controller",
        "window_feature_controller.cc",
    )
    patch_once(
        wfc_cc,
        "// Ass: normal windows own chrome inside BrowserView; skip immersive toolbar overlay.",
        """#if BUILDFLAG(IS_MAC)
bool WindowFeatureController::UsesImmersiveFullscreenMode() const {
  const bool is_pwa = app_controller_ != nullptr;
  const bool is_tabbed_window =
      CanSupportWindowFeature(WindowFeature::kFeatureTabStrip);
  return is_pwa || is_tabbed_window;
}

bool WindowFeatureController::UsesImmersiveFullscreenTabbedMode() const {
  const bool is_pwa = app_controller_ != nullptr;
  const bool is_tabbed_window =
      CanSupportWindowFeature(WindowFeature::kFeatureTabStrip);
  return is_tabbed_window && !is_pwa;
}
#endif""",
        """#if BUILDFLAG(IS_MAC)
bool WindowFeatureController::UsesImmersiveFullscreenMode() const {
  // Ass: normal windows own chrome inside BrowserView; skip immersive toolbar overlay.
  const bool is_pwa = app_controller_ != nullptr;
  return is_pwa;
}

bool WindowFeatureController::UsesImmersiveFullscreenTabbedMode() const {
  return false;
}
#endif""",
    )
    patch_once(
        bfv_mac,
        "// Ass: never show Chromium's empty stock toolbar strip in fullscreen.",
        """    [fullscreen_toolbar_controller_
        setToolbarStyle:GetUserPreferredToolbarStyle(
                            fullscreen_utils::IsAlwaysShowToolbarEnabled(
                                browser_view->browser()))];""",
        """    // Ass: never show Chromium's empty stock toolbar strip in fullscreen.
    [fullscreen_toolbar_controller_
        setToolbarStyle:browser_view->GetIsNormalType()
                            ? FullscreenToolbarStyle::TOOLBAR_NONE
                            : GetUserPreferredToolbarStyle(
                                  fullscreen_utils::IsAlwaysShowToolbarEnabled(
                                      browser_view->browser()))];""",
    )
    patch_once(
        bfv_mac,
        "// Ass: keep fullscreen edge-to-edge with zero top toolbar gap.",
        """  FullscreenToolbarStyle new_style;
  if (fullscreen_utils::IsInContentFullscreen(browser)) {
    new_style = FullscreenToolbarStyle::TOOLBAR_NONE;""",
        """  FullscreenToolbarStyle new_style;
  // Ass: keep fullscreen edge-to-edge with zero top toolbar gap.
  if (GetBrowserView()->ass_sidebar_view() != nullptr ||
      fullscreen_utils::IsInContentFullscreen(browser)) {
    new_style = FullscreenToolbarStyle::TOOLBAR_NONE;""",
    )
    bv_fs_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "browser_view.cc"
    )
    patch_once(
        bv_fs_cc,
        "// Ass: notify sidebar WebUI when fullscreen state changes.",
        """void BrowserView::FullscreenStateChanged() {""",
        """void BrowserView::FullscreenStateChanged() {
  // Ass: notify sidebar WebUI when fullscreen state changes.
  if (ass_sidebar_view_) {
    ass_sidebar_view_->OnFullscreenChanged();
  }""",
    )

    # 11. macOS Menubar native branding (`About ass`, `Hide ass`, `Quit ass`,
    # `ass Help`) and Chromium GRD/GRDP product strings -> lowercase `ass`.
    main_menu_mm = os.path.join(
        src, "chrome", "browser", "ui", "cocoa", "main_menu_builder.mm"
    )
    patch_once(
        main_menu_mm,
        "// Ass: brand macOS main menu items",
        """    auto item = builder(nsapp, app_delegate, product_name, is_pwa, is_rtl);""",
        """    // Ass: brand macOS main menu items with ass instead of Chromium.
    const std::u16string ass_product_name = is_pwa ? product_name : u"ass";
    auto item = builder(nsapp, app_delegate, ass_product_name, is_pwa, is_rtl);""",
    )
    patch_once(
        main_menu_mm,
        'const std::u16string ass_product_name = is_pwa ? product_name : u"ass";',
        """    // Ass: brand macOS main menu items with Ass instead of Chromium.
    const std::u16string ass_product_name = is_pwa ? product_name : u"Ass";
    auto item = builder(nsapp, app_delegate, ass_product_name, is_pwa, is_rtl);""",
        """    // Ass: brand macOS main menu items with ass instead of Chromium.
    const std::u16string ass_product_name = is_pwa ? product_name : u"ass";
    auto item = builder(nsapp, app_delegate, ass_product_name, is_pwa, is_rtl);""",
    )
    for grd_rel in (
        ("chrome", "app", "chromium_strings.grd"),
        ("chrome", "app", "settings_chromium_strings.grdp"),
        ("components", "components_chromium_strings.grd"),
        ("extensions", "strings", "extensions_chromium_strings.grdp"),
    ):
        brand_grd_to_ass(os.path.join(src, *grd_rel))
    patch_once(
        main_menu_mm,
        "// Ass: remove Chromium Profiles menu bar item",
        """NSMenuItem* BuildProfilesMenu(NSApplication* nsapp,
                              id app_delegate,
                              const std::u16string& product_name,
                              bool is_pwa,
                              bool is_rtl) {
  // clang-format off""",
        """NSMenuItem* BuildProfilesMenu(NSApplication* nsapp,
                              id app_delegate,
                              const std::u16string& product_name,
                              bool is_pwa,
                              bool is_rtl) {
  // Ass: remove Chromium Profiles menu bar item (Spaces handle separation).
  return nil;
  // clang-format off""",
    )
    patch_variants(
        main_menu_mm,
        "// Ass: clean View menu (Toggle Sidebar, zoom/reload/devtools; strip Chrome bars/vertical tabs/cast)",
        [
            (
                """              Item(IDS_BOOKMARK_BAR_ALWAYS_SHOW_MAC)
                  .command_id(IDC_SHOW_BOOKMARK_BAR)
                  .remove_if(is_pwa),
              Item(IDS_TOGGLE_FULLSCREEN_TOOLBAR_MAC)
                  .command_id(IDC_TOGGLE_FULLSCREEN_TOOLBAR),
              Item(IDS_CONTEXT_MENU_SHOW_FULL_URLS)
                  .command_id(IDC_SHOW_FULL_URLS),
              // Ass: strip Google Lens and AI Mode menu items
              Item(IDS_CONTEXT_MENU_SHOW_SEARCH_TOOLS)
                  .command_id(IDC_SHOW_SEARCH_TOOLS),
               Item(IDS_SWITCH_TO_VERTICAL_TAB_MAC)
                   .command_id(IDC_TOGGLE_VERTICAL_TABS),
              Item(IDS_VERTICAL_TABS_VIEW_MENU_TOGGLE_COLLAPSE)
                  .command_id(IDC_TOGGLE_VERTICAL_TABS_COLLAPSE)
                  .key_equivalent(@"L", NSEventModifierFlagCommand),
              Item(IDS_CUSTOMIZE_TOUCH_BAR)
                  .tag(IDC_CUSTOMIZE_TOUCH_BAR)
                  .action(@selector(toggleTouchBarCustomizationPalette:))
                  .remove_if(is_pwa),""",
                """              // Ass: clean View menu (Toggle Sidebar, zoom/reload/devtools; strip Chrome bars/vertical tabs/cast)
              Item().custom_title(@"Toggle Sidebar")
                  .command_id(IDC_ASS_TOGGLE_SIDEBAR)
                  .remove_if(is_pwa),""",
            ),
            (
                """              Item(IDS_BOOKMARK_BAR_ALWAYS_SHOW_MAC)
                  .command_id(IDC_SHOW_BOOKMARK_BAR)
                  .remove_if(is_pwa),
              Item(IDS_TOGGLE_FULLSCREEN_TOOLBAR_MAC)
                  .command_id(IDC_TOGGLE_FULLSCREEN_TOOLBAR),
              Item(IDS_CONTEXT_MENU_SHOW_FULL_URLS)
                  .command_id(IDC_SHOW_FULL_URLS),
              Item(IDS_CONTEXT_MENU_SHOW_GOOGLE_LENS_SHORTCUT)
                  .command_id(IDC_SHOW_GOOGLE_LENS_SHORTCUT),
               Item(IDS_AI_MODE_ENTRYPOINT_CONTEXT_MENU_SHOW)
                   .string_format_1(
                       l10n_util::GetStringUTF16(IDS_AI_MODE_ENTRYPOINT_LABEL))
                   .command_id(IDC_SHOW_AI_MODE_OMNIBOX_BUTTON),
              Item(IDS_CONTEXT_MENU_SHOW_SEARCH_TOOLS)
                  .command_id(IDC_SHOW_SEARCH_TOOLS),
               Item(IDS_SWITCH_TO_VERTICAL_TAB_MAC)
                   .command_id(IDC_TOGGLE_VERTICAL_TABS),
              Item(IDS_VERTICAL_TABS_VIEW_MENU_TOGGLE_COLLAPSE)
                  .command_id(IDC_TOGGLE_VERTICAL_TABS_COLLAPSE)
                  .key_equivalent(@"L", NSEventModifierFlagCommand),
              Item(IDS_CUSTOMIZE_TOUCH_BAR)
                  .tag(IDC_CUSTOMIZE_TOUCH_BAR)
                  .action(@selector(toggleTouchBarCustomizationPalette:))
                  .remove_if(is_pwa),""",
                """              // Ass: clean View menu (Toggle Sidebar, zoom/reload/devtools; strip Chrome bars/vertical tabs/cast)
              Item().custom_title(@"Toggle Sidebar")
                  .command_id(IDC_ASS_TOGGLE_SIDEBAR)
                  .remove_if(is_pwa),""",
            ),
        ],
    )

    app_controller_mm = os.path.join(src, "chrome", "browser", "app_controller_mac.mm")
    patch_once(
        app_controller_mm,
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
        '#import "chrome/browser/app_controller_mac.h"',
        '#import "chrome/browser/app_controller_mac.h"\n#include "chrome/browser/ass_sidebar/ass_peek_widget.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        app_controller_mm,
        '#include "chrome/browser/ass_sidebar/ass_peek_mac.h"',
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"\n#include "chrome/browser/ass_sidebar/ass_peek_mac.h"',
    )
    patch_once(
        app_controller_mm,
        "ass_sidebar::InstallFloatingPeekAppKitHooksMac();",
        "  [self updateHandoffManager:activeWebContents];\n  [self openStartupUrls];",
        "  ass_sidebar::InstallFloatingPeekAppKitHooksMac();\n  [self updateHandoffManager:activeWebContents];\n  [self openStartupUrls];",
    )
    patch_once(
        app_controller_mm,
        '#include "chrome/browser/ass_webui/ass_spaces_menu_mac.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_webui/ass_spaces_menu_mac.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        app_controller_mm,
        '#include "chrome/browser/ass_webui/ass_session_snapshot.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_webui/ass_session_snapshot.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        app_controller_mm,
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"',
        '#include "chrome/browser/ass_webui/ass_session_snapshot.h"',
        '#include "chrome/browser/ass_webui/ass_session_snapshot.h"\n#include "chrome/browser/ass_webui/ass_spaces_store.h"',
    )
    patch_once(
        app_controller_mm,
        "ass_webui::FlushAllSessionSnapshotsOnTerminate()",
        """  _isShuttingDown = true;

  // `_historyMenuBridge` has a dependency on `_lastProfile`, so that's why it's
  // deleted first.
  _historyMenuBridge.reset();""",
        """  _isShuttingDown = true;

  ass_webui::FlushAllSessionSnapshotsOnTerminate();

  // `_historyMenuBridge` has a dependency on `_lastProfile`, so that's why it's
  // deleted first.
  _historyMenuBridge.reset();""",
    )
    patch_once(
        app_controller_mm,
        "ass_webui::ReconcileSessionOnReopen(profile, browser);",
        """        base::BindOnce([](Profile* profile) {
          if (!profile) {
            return;
          }
          CreateBrowser(profile);
        }),""",
        """        base::BindOnce([](Profile* profile) {
          if (!profile) {
            return;
          }
          BrowserWindowInterface* browser = CreateBrowser(profile);
          ass_webui::ReconcileSessionOnReopen(profile, browser);
        }),""",
    )
    patch_once(
        app_controller_mm,
        "ass_webui::ReconcileSessionOnReopen(profile->GetOriginalProfile(),",
        """    case IDC_NEW_WINDOW:
      CreateBrowser(profile->GetOriginalProfile());
      break;""",
        """    case IDC_NEW_WINDOW: {
      BrowserWindowInterface* browser =
          CreateBrowser(profile->GetOriginalProfile());
      ass_webui::ReconcileSessionOnReopen(profile->GetOriginalProfile(),
                                          browser);
      break;
    }""",
    )
    patch_once(
        app_controller_mm,
        "case IDC_ASS_NEW_PROFILE_WINDOW:",
        """    case IDC_NEW_WINDOW: {
      BrowserWindowInterface* browser =
          CreateBrowser(profile->GetOriginalProfile());
      ass_webui::ReconcileSessionOnReopen(profile->GetOriginalProfile(),
                                          browser);
      break;
    }""",
        """    case IDC_NEW_WINDOW: {
      BrowserWindowInterface* browser =
          CreateBrowser(profile->GetOriginalProfile());
      ass_webui::ReconcileSessionOnReopen(profile->GetOriginalProfile(),
                                          browser);
      break;
    }
    case IDC_ASS_NEW_PROFILE_WINDOW: {
      if (ProfileManager* pm = g_browser_process->profile_manager()) {
        const std::u16string name =
            pm->GetProfileAttributesStorage().ChooseNameForNewProfile();
        ProfileManager::CreateMultiProfileAsync(
            name, /*icon_index=*/0, /*is_hidden=*/false,
            base::BindOnce([](Profile* new_profile) {
              if (!new_profile) {
                return;
              }
              if (PrefService* prefs = new_profile->GetPrefs()) {
                prefs->SetBoolean(ass_webui::kPrefWelcomeCompleted, true);
              }
              CreateBrowser(new_profile);
            }));
      }
      break;
    }""",
    )
    patch_once(
        app_controller_mm,
        "_menuState->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW, true);",
        "  _menuState->UpdateCommandEnabled(IDC_NEW_INCOGNITO_WINDOW, true);",
        """  _menuState->UpdateCommandEnabled(IDC_NEW_INCOGNITO_WINDOW, true);
  _menuState->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW, true);""",
    )
    patch_once(
        app_controller_mm,
        "case IDC_ASS_NEW_PROFILE_WINDOW:",
        """        case IDC_NEW_WINDOW:
          enable = canOpenNewBrowser;
          break;""",
        """        case IDC_NEW_WINDOW:
        case IDC_ASS_NEW_PROFILE_WINDOW:
          enable = canOpenNewBrowser;
          break;""",
    )
    patch_once(
        app_controller_mm,
        "ass_webui::RefreshSpacesMenu();",
        """  _lastActiveBrowser = browser->GetWeakPtr();
  [self setLastProfile:profile];
}""",
        """  _lastActiveBrowser = browser->GetWeakPtr();
  [self setLastProfile:profile];
  ass_webui::RefreshSpacesMenu();
}""",
    )
    patch_variants(
        app_controller_mm,
        "ass_sidebar::BeginExternalFloatingUrlOpenMac();",
        [
            (
                """  // Ass: route external app HTTP/HTTPS links via Air Traffic Control or default target.
  if (_startupComplete && startupTabs.size() == 1 &&
      startupTabs[0].url.is_valid() &&
      startupTabs[0].url.SchemeIsHTTPOrHTTPS()) {
    Profile* profile = [self safeProfileForNewWindows:[self lastProfile]];
    if (profile && !profile->IsOffTheRecord()) {
      const auto route =
          ass_webui::ResolveExternalLinkRoute(profile, startupTabs[0].url);
      if (route.kind == ass_webui::ExternalLinkRoute::Kind::kLittleAss) {
        if (profile->GetPrefs() &&
            profile->GetPrefs()->GetBoolean(ass_webui::kPrefPeekEnabled)) {
          ass_sidebar::AssPeekWidget::ShowFloatingExternalUrl(
              profile, startupTabs[0].url);
          return;
        }
      } else if (ass_webui::OpenExternalUrlInTargetSpace(
                     profile, startupTabs[0].url, route.space_id)) {
        return;
      }
    }
  }
  if (!startupTabs.empty()) {
    [self openStartupTabsReplacingNTP:std::move(startupTabs)];
  }
}""",
                """  // Ass: route external app HTTP/HTTPS links via Air Traffic Control or default target.
  if (_startupComplete && startupTabs.size() == 1 &&
      startupTabs[0].url.is_valid() &&
      startupTabs[0].url.SchemeIsHTTPOrHTTPS()) {
    Profile* profile = [self safeProfileForNewWindows:[self lastProfile]];
    if (profile && !profile->IsOffTheRecord()) {
      const bool peek_enabled =
          profile->GetPrefs() &&
          profile->GetPrefs()->GetBoolean(ass_webui::kPrefPeekEnabled);
      ass_sidebar::SetFloatingPeekHooksEnabledMac(peek_enabled);
      const auto route =
          ass_webui::ResolveExternalLinkRoute(profile, startupTabs[0].url);
      if (route.kind == ass_webui::ExternalLinkRoute::Kind::kLittleAss) {
        if (peek_enabled) {
          ass_sidebar::BeginExternalFloatingUrlOpenMac();
          ass_sidebar::AssPeekWidget::ShowFloatingExternalUrl(
              profile, startupTabs[0].url);
          return;
        }
      } else {
        ass_sidebar::ClearFloatingExternalOrderingSuppressionMac();
        if (ass_webui::OpenExternalUrlInTargetSpace(
                profile, startupTabs[0].url, route.space_id)) {
          return;
        }
      }
    }
  }
  ass_sidebar::ClearFloatingExternalOrderingSuppressionMac();
  if (!startupTabs.empty()) {
    [self openStartupTabsReplacingNTP:std::move(startupTabs)];
  }
}""",
            ),
            (
                """  // Ass: open external app HTTP/HTTPS links in floating Peek window over active app
  if (_startupComplete && startupTabs.size() == 1 &&
      startupTabs[0].url.is_valid() &&
      startupTabs[0].url.SchemeIsHTTPOrHTTPS()) {
    Profile* profile = [self safeProfileForNewWindows:[self lastProfile]];
    if (profile && !profile->IsOffTheRecord() && profile->GetPrefs() &&
        profile->GetPrefs()->GetBoolean(ass_webui::kPrefPeekEnabled)) {
      ass_sidebar::AssPeekWidget::ShowFloatingExternalUrl(profile,
                                                          startupTabs[0].url);
      return;
    }
  }
  if (!startupTabs.empty()) {
    [self openStartupTabsReplacingNTP:std::move(startupTabs)];
  }
}""",
                """  // Ass: route external app HTTP/HTTPS links via Air Traffic Control or default target.
  if (_startupComplete && startupTabs.size() == 1 &&
      startupTabs[0].url.is_valid() &&
      startupTabs[0].url.SchemeIsHTTPOrHTTPS()) {
    Profile* profile = [self safeProfileForNewWindows:[self lastProfile]];
    if (profile && !profile->IsOffTheRecord()) {
      const bool peek_enabled =
          profile->GetPrefs() &&
          profile->GetPrefs()->GetBoolean(ass_webui::kPrefPeekEnabled);
      ass_sidebar::SetFloatingPeekHooksEnabledMac(peek_enabled);
      const auto route =
          ass_webui::ResolveExternalLinkRoute(profile, startupTabs[0].url);
      if (route.kind == ass_webui::ExternalLinkRoute::Kind::kLittleAss) {
        if (peek_enabled) {
          ass_sidebar::BeginExternalFloatingUrlOpenMac();
          ass_sidebar::AssPeekWidget::ShowFloatingExternalUrl(
              profile, startupTabs[0].url);
          return;
        }
      } else {
        ass_sidebar::ClearFloatingExternalOrderingSuppressionMac();
        if (ass_webui::OpenExternalUrlInTargetSpace(
                profile, startupTabs[0].url, route.space_id)) {
          return;
        }
      }
    }
  }
  ass_sidebar::ClearFloatingExternalOrderingSuppressionMac();
  if (!startupTabs.empty()) {
    [self openStartupTabsReplacingNTP:std::move(startupTabs)];
  }
}""",
            ),
            (
                """  if (!startupTabs.empty()) {
    [self openStartupTabsReplacingNTP:std::move(startupTabs)];
  }
}""",
                """  // Ass: route external app HTTP/HTTPS links via Air Traffic Control or default target.
  if (_startupComplete && startupTabs.size() == 1 &&
      startupTabs[0].url.is_valid() &&
      startupTabs[0].url.SchemeIsHTTPOrHTTPS()) {
    Profile* profile = [self safeProfileForNewWindows:[self lastProfile]];
    if (profile && !profile->IsOffTheRecord()) {
      const bool peek_enabled =
          profile->GetPrefs() &&
          profile->GetPrefs()->GetBoolean(ass_webui::kPrefPeekEnabled);
      ass_sidebar::SetFloatingPeekHooksEnabledMac(peek_enabled);
      const auto route =
          ass_webui::ResolveExternalLinkRoute(profile, startupTabs[0].url);
      if (route.kind == ass_webui::ExternalLinkRoute::Kind::kLittleAss) {
        if (peek_enabled) {
          ass_sidebar::BeginExternalFloatingUrlOpenMac();
          ass_sidebar::AssPeekWidget::ShowFloatingExternalUrl(
              profile, startupTabs[0].url);
          return;
        }
      } else {
        ass_sidebar::ClearFloatingExternalOrderingSuppressionMac();
        if (ass_webui::OpenExternalUrlInTargetSpace(
                profile, startupTabs[0].url, route.space_id)) {
          return;
        }
      }
    }
  }
  ass_sidebar::ClearFloatingExternalOrderingSuppressionMac();
  if (!startupTabs.empty()) {
    [self openStartupTabsReplacingNTP:std::move(startupTabs)];
  }
}""",
            ),
        ],
    )
    patch_once(
        app_controller_mm,
        "// Ass: strip Chromium profile switcher from macOS Dock menu",
        """  BOOL profilesAdded = [_profileMenuController insertItemsIntoMenu:dockMenu
                                                          atOffset:0
                                                          fromDock:YES];""",
        """  // Ass: strip Chromium profile switcher from macOS Dock menu
  BOOL profilesAdded = NO;""",
    )
    patch_once(
        app_controller_mm,
        "// Ass: disable ProfileMenuController init (no Profiles menu)",
        """- (void)initProfileMenu {
  NSMenu* mainMenu = [NSApp mainMenu];
  NSMenuItem* profileMenu = [mainMenu itemWithTag:IDC_PROFILE_MAIN_MENU];

  if (!profiles::IsMultipleProfilesEnabled()) {
    [mainMenu removeItem:profileMenu];
    return;
  }

  // The controller will unhide the menu if necessary.
  [profileMenu setHidden:YES];

  _profileMenuController =
      [[ProfileMenuController alloc] initWithMainMenuItem:profileMenu];
}""",
        """- (void)initProfileMenu {
  // Ass: disable ProfileMenuController init (no Profiles menu).
  NSMenu* mainMenu = [NSApp mainMenu];
  if (NSMenuItem* profileMenu = [mainMenu itemWithTag:IDC_PROFILE_MAIN_MENU]) {
    [mainMenu removeItem:profileMenu];
  }
}""",
    )

    # 12. Route `Ass -> Settings…` (`⌘,`), `ShowSettings`, and `About Ass` to
    # Ass's native `ass://settings/` instead of stock `chrome://settings/`.
    chrome_pages_cc = os.path.join(
        src, "chrome", "browser", "ui", "chrome_pages.cc"
    )
    patch_once(
        chrome_pages_cc,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ui/chrome_pages.h"',
        '#include "chrome/browser/ui/chrome_pages.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route Settings menu and Cmd+, to native ass://settings.",
        """void ShowSettings(BrowserWindowInterface* browser) {
  ShowSettingsSubPage(browser, std::string());
}""",
        """void ShowSettings(BrowserWindowInterface* browser) {
  // Ass: route Settings menu and Cmd+, to native ass://settings.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "settings");
    return;
  }
  ShowSettingsSubPage(browser, std::string());
}""",
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route all ShowSettingsSubPage calls to Ass WebUIs",
        """void ShowSettingsSubPage(BrowserWindowInterface* browser,
                         std::string_view sub_page) {""",
        """void ShowSettingsSubPage(BrowserWindowInterface* browser,
                         std::string_view sub_page) {
  // Ass: route all ShowSettingsSubPage calls to Ass WebUIs
  if (browser) {
    if (sub_page == "help") {
      ass_webui::OpenOrFocusAssPage(browser, "about");
    } else if (sub_page == "clearBrowserData" || sub_page == "privacy" ||
               sub_page == "security" || sub_page == "cookies" ||
               sub_page == "siteData" || sub_page == "content") {
      ass_webui::OpenOrFocusAssPage(browser, "settings", "#privacy");
    } else if (sub_page == "importData") {
      ass_webui::OpenOrFocusAssPage(browser, "settings", "#import");
    } else if (sub_page == "manageProfile" || sub_page == "people" ||
               sub_page == "syncSetup") {
      ass_webui::OpenOrFocusAssPage(browser, "settings", "#profiles");
    } else if (sub_page == "appearance" || sub_page == "fonts") {
      ass_webui::OpenOrFocusAssPage(browser, "settings", "#appearance");
    } else if (sub_page == "performance") {
      ass_webui::OpenOrFocusAssPage(browser, "settings", "#tabs");
    } else {
      ass_webui::OpenOrFocusAssPage(browser, "settings");
    }
    return;
  }""",
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route About Ass to native ass://about instead of chrome://settings/help.",
        """void ShowAboutChrome(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("AboutChrome"));
  ShowSingletonTabIgnorePathOverwriteNTP(browser, GURL(kChromeUIHelpURL));
}""",
        """void ShowAboutChrome(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("AboutChrome"));
  // Ass: route About Ass to native ass://about instead of chrome://settings/help.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "about");
    return;
  }
  ShowSingletonTabIgnorePathOverwriteNTP(browser, GURL(kChromeUIHelpURL));
}""",
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route Bookmark Manager and Import/Clear Data to Ass WebUIs.",
        """void ShowBookmarkManager(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("ShowBookmarkManager"));
  ShowSingletonTabIgnorePathOverwriteNTP(browser, GURL(kChromeUIBookmarksURL));
}

void ShowBookmarkManagerForNode(BrowserWindowInterface* browser,
                                int64_t node_id) {
  base::RecordAction(UserMetricsAction("ShowBookmarkManager"));
  OpenBookmarkManagerForNode(browser, node_id);
}""",
        """void ShowBookmarkManager(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("ShowBookmarkManager"));
  // Ass: route Bookmark Manager and Import/Clear Data to Ass WebUIs.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=bookmarks");
    return;
  }
  ShowSingletonTabIgnorePathOverwriteNTP(browser, GURL(kChromeUIBookmarksURL));
}

void ShowBookmarkManagerForNode(BrowserWindowInterface* browser,
                                int64_t node_id) {
  base::RecordAction(UserMetricsAction("ShowBookmarkManager"));
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=bookmarks");
    return;
  }
  OpenBookmarkManagerForNode(browser, node_id);
}""",
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route Clear Browsing Data directly to ass://settings#privacy",
        """void ShowClearBrowsingDataDialog(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("ClearBrowsingData_ShowDlg"));
  ShowSettingsSubPage(browser, kClearBrowserDataSubPage);
}""",
        """void ShowClearBrowsingDataDialog(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("ClearBrowsingData_ShowDlg"));
  // Ass: route Clear Browsing Data directly to ass://settings#privacy
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "settings", "#privacy");
    return;
  }
  ShowSettingsSubPage(browser, kClearBrowserDataSubPage);
}""",
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route Import Settings directly to ass://settings#import",
        """void ShowImportDialog(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("Import_ShowDlg"));
  ShowSettingsSubPage(browser, kImportDataSubPage);
}""",
        """void ShowImportDialog(BrowserWindowInterface* browser) {
  base::RecordAction(UserMetricsAction("Import_ShowDlg"));
  // Ass: route Import Settings directly to ass://settings#import
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "settings", "#import");
    return;
  }
  ShowSettingsSubPage(browser, kImportDataSubPage);
}""",
    )
    patch_variants(
        chrome_pages_cc,
        "// Ass: route History menu and Cmd+Y to native ass://library/?tab=history.",
        [
            (
                """  // Ass: route History menu and Cmd+Y to native ass://history.
  if (browser && host_name.empty()) {
    ass_webui::OpenOrFocusAssPage(browser, "history");
    return;
  }""",
                """  // Ass: route History menu and Cmd+Y to native ass://library/?tab=history.
  if (browser && host_name.empty()) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=history");
    return;
  }""",
            ),
            (
                """  base::RecordAction(UserMetricsAction("ShowHistory"));
  GURL url = GURL(kChromeUIHistoryURL);""",
                """  base::RecordAction(UserMetricsAction("ShowHistory"));
  // Ass: route History menu and Cmd+Y to native ass://library/?tab=history.
  if (browser && host_name.empty()) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=history");
    return;
  }
  GURL url = GURL(kChromeUIHistoryURL);""",
            ),
        ],
    )
    patch_variants(
        chrome_pages_cc,
        "// Ass: route Downloads menu and Cmd+Shift+J to native ass://library/?tab=downloads.",
        [
            (
                """  // Ass: route Downloads menu and Cmd+Shift+J to native ass://downloads.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "downloads");
    return;
  }""",
                """  // Ass: route Downloads menu and Cmd+Shift+J to native ass://library/?tab=downloads.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=downloads");
    return;
  }""",
            ),
            (
                """  ShowSingletonTabOverwritingNTP(browser, GURL(kChromeUIDownloadsURL));
}""",
                """  // Ass: route Downloads menu and Cmd+Shift+J to native ass://library/?tab=downloads.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=downloads");
    return;
  }
  ShowSingletonTabOverwritingNTP(browser, GURL(kChromeUIDownloadsURL));
}""",
            ),
        ],
    )
    patch_variants(
        chrome_pages_cc,
        "// Ass: route Extensions menu to native ass://library/?tab=extensions.",
        [
            (
                """  // Ass: route Extensions menu to native ass://extensions instead of chrome://extensions.
  if (browser && extension_to_highlight.empty()) {
    ass_webui::OpenOrFocusAssPage(browser, "extensions");
    return;
  }""",
                """  // Ass: route Extensions menu to native ass://library/?tab=extensions.
  if (browser && extension_to_highlight.empty()) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=extensions");
    return;
  }""",
            ),
            (
                """void ShowExtensions(BrowserWindowInterface* browser,
                    const std::string& extension_to_highlight) {
  base::RecordAction(UserMetricsAction("ShowExtensions"));
  GURL url = extensions::util::GetExtensionsPageUrl(extension_to_highlight);
  ShowSingletonTabIgnorePathOverwriteNTP(browser, url);
}""",
                """void ShowExtensions(BrowserWindowInterface* browser,
                    const std::string& extension_to_highlight) {
  base::RecordAction(UserMetricsAction("ShowExtensions"));
  // Ass: route Extensions menu to native ass://library/?tab=extensions.
  if (browser && extension_to_highlight.empty()) {
    ass_webui::OpenOrFocusAssPage(browser, "library", "tab=extensions");
    return;
  }
  GURL url = extensions::util::GetExtensionsPageUrl(extension_to_highlight);
  ShowSingletonTabIgnorePathOverwriteNTP(browser, url);
}""",
            ),
        ],
    )
    patch_once(
        chrome_pages_cc,
        "// Ass: route Help menu and Cmd+Shift+? to native ass://about instead of Google Help.",
        """void ShowHelpImpl(BrowserWindowInterface* browser,
                  Profile* profile,
                  HelpSource source) {
  base::RecordAction(UserMetricsAction("ShowHelpTab"));""",
        """void ShowHelpImpl(BrowserWindowInterface* browser,
                  Profile* profile,
                  HelpSource source) {
  base::RecordAction(UserMetricsAction("ShowHelpTab"));
  // Ass: route Help menu and Cmd+Shift+? to native ass://about instead of Google Help.
  if (browser) {
    ass_webui::OpenOrFocusAssPage(browser, "about");
    return;
  }""",
    )
    patch_once(
        chrome_pages_cc,
        'url = GURL("chrome://ass-about/");',
        """    case HelpSource::kKeyboard:
      url = GURL(kChromeHelpViaKeyboardURL);
      break;
    case HelpSource::kMenu:
      url = GURL(kChromeHelpViaMenuURL);
      break;""",
        """    case HelpSource::kKeyboard:
    case HelpSource::kMenu:
      url = GURL("chrome://ass-about/");
      break;""",
    )

    # 13. Route `⌘T` / `File -> New Tab` (`IDC_NEW_TAB`) to Ass's floating
    # Command Bar (`chrome://ass-cmdk/?mode=new_tab`) when a normal Ass window
    # owns `AssSidebarView`.
    bcc_cc = os.path.join(
        src, "chrome", "browser", "ui", "browser_command_controller.cc"
    )
    patch_once(
        bcc_cc,
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
    )
    patch_once(
        bcc_cc,
        "// Ass: Cmd+T pops up the floating Command Bar in new_tab mode.",
        """    case IDC_NEW_TAB: {
      NewTab(browser_, NewTabTypes::kNewTabCommand);
      break;
    }""",
        """    case IDC_NEW_TAB: {
      // Ass: Cmd+T pops up the floating Command Bar in new_tab mode.
      if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
        if (bv->ass_sidebar_view() && bv->ass_sidebar_view()->GetVisible()) {
          bv->ass_sidebar_view()->OpenCommandBar("new_tab", /*prefill_url=*/false);
          break;
        }
      }
      NewTab(browser_, NewTabTypes::kNewTabCommand);
      break;
    }""",
    )
    patch_once(
        bcc_cc,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        bcc_cc,
        "ass_webui::SelectSpaceTabBySlot",
        """    case IDC_SELECT_TAB_7:
      base::RecordAction(base::UserMetricsAction("Accel_SelectNumberedTab"));
      SelectNumberedTab(
          browser_, id - IDC_SELECT_TAB_0,
          TabStripUserGestureDetails(
              TabStripUserGestureDetails::GestureType::kKeyboard, time_stamp));
      break;
    case IDC_SELECT_LAST_TAB:
      base::RecordAction(base::UserMetricsAction("Accel_SelectNumberedTab"));
      SelectLastTab(
          browser_,
          TabStripUserGestureDetails(
              TabStripUserGestureDetails::GestureType::kKeyboard, time_stamp));
      break;""",
        """    case IDC_SELECT_TAB_7:
      base::RecordAction(base::UserMetricsAction("Accel_SelectNumberedTab"));
      if (ass_webui::SelectSpaceTabBySlot(browser_, id - IDC_SELECT_TAB_0,
                                          /*last=*/false)) {
        break;
      }
      SelectNumberedTab(
          browser_, id - IDC_SELECT_TAB_0,
          TabStripUserGestureDetails(
              TabStripUserGestureDetails::GestureType::kKeyboard, time_stamp));
      break;
    case IDC_SELECT_LAST_TAB:
      base::RecordAction(base::UserMetricsAction("Accel_SelectNumberedTab"));
      if (ass_webui::SelectSpaceTabBySlot(browser_, 0, /*last=*/true)) {
        break;
      }
      SelectLastTab(
          browser_,
          TabStripUserGestureDetails(
              TabStripUserGestureDetails::GestureType::kKeyboard, time_stamp));
      break;""",
    )

    # Wire Space-scoped Cmd+1..9 and AssSidebarView dependencies into browser_command_controller_impl.
    ui_gn = os.path.join(src, "chrome", "browser", "ui", "BUILD.gn")
    patch_once(
        ui_gn,
        '":browser_window_header",\n      "//chrome/browser/ass_sidebar",\n      "//chrome/browser/ass_webui",',
        '      ":browser_window_header",\n      ":browser_window_state",',
        '      ":browser_window_header",\n      "//chrome/browser/ass_sidebar",\n      "//chrome/browser/ass_webui",\n      ":browser_window_state",',
    )
    patch_once(
        ui_gn,
        '":browser_actions",\n      "//chrome/browser/ass_webui",',
        '      ":browser_actions",\n      ":browser_command_controller",',
        '      ":browser_actions",\n      "//chrome/browser/ass_webui",\n      ":browser_command_controller",',
    )

    # Route CommandActionUpdater tab-slot actions (Cmd+1..9) through Space-scoped slots.
    ba_cc = os.path.join(src, "chrome", "browser", "ui", "browser_actions.cc")
    patch_once(
        ba_cc,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ui/browser_actions.h"',
        '#include "chrome/browser/ui/browser_actions.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        ba_cc,
        "ass_webui::SelectSpaceTabBySlot",
        """  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 0);
              },
              bwi))
          .SetActionId(kActionSelectTab0)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 1);
              },
              bwi))
          .SetActionId(kActionSelectTab1)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 2);
              },
              bwi))
          .SetActionId(kActionSelectTab2)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 3);
              },
              bwi))
          .SetActionId(kActionSelectTab3)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 4);
              },
              bwi))
          .SetActionId(kActionSelectTab4)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 5);
              },
              bwi))
          .SetActionId(kActionSelectTab5)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 6);
              },
              bwi))
          .SetActionId(kActionSelectTab6)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectNumberedTab(bwi, 7);
              },
              bwi))
          .SetActionId(kActionSelectTab7)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                chrome::SelectLastTab(bwi);
              },
              bwi))
          .SetActionId(kActionSelectLastTab)
          .Build());""",
        """  constexpr std::pair<actions::ActionId, int> kSpaceTabActions[] = {
      {kActionSelectTab0, 0}, {kActionSelectTab1, 1}, {kActionSelectTab2, 2},
      {kActionSelectTab3, 3}, {kActionSelectTab4, 4}, {kActionSelectTab5, 5},
      {kActionSelectTab6, 6}, {kActionSelectTab7, 7},
  };
  for (const auto& [action_id, slot] : kSpaceTabActions) {
    root_action_item_->AddChild(
        actions::ActionItem::Builder(
            base::BindRepeating(
                [](BrowserWindowInterface* bwi, int target_slot,
                   actions::ActionItem* item,
                   actions::ActionInvocationContext context) {
                  base::RecordAction(
                      base::UserMetricsAction("Accel_SelectNumberedTab"));
                  if (!ass_webui::SelectSpaceTabBySlot(bwi, target_slot,
                                                       /*last=*/false)) {
                    chrome::SelectNumberedTab(bwi, target_slot);
                  }
                },
                bwi, slot))
            .SetActionId(action_id)
            .Build());
  }

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                if (!ass_webui::SelectSpaceTabBySlot(bwi, 0, /*last=*/true)) {
                  chrome::SelectLastTab(bwi);
                }
              },
              bwi))
          .SetActionId(kActionSelectLastTab)
          .Build());""",
    )

    action_id_h = os.path.join(
        src, "chrome", "browser", "ui", "actions", "chrome_action_id.h"
    )
    patch_once(
        action_id_h,
        "kActionAssToggleSidebar",
        "  E(kActionFakePageActionForDebug, IDC_FAKE_PAGE_ACTION_FOR_DEBUG) \\",
        """  E(kActionFakePageActionForDebug, IDC_FAKE_PAGE_ACTION_FOR_DEBUG) \\
  /* Ass browser shell actions (Chromium 158 CommandActionUpdater) */ \\
  E(kActionAssToggleSidebar, IDC_ASS_TOGGLE_SIDEBAR) \\
  E(kActionAssCommandBar, IDC_ASS_COMMAND_BAR) \\
  E(kActionAssCopyCleanUrl, IDC_ASS_COPY_CLEAN_URL) \\
  E(kActionAssCopyForAi, IDC_ASS_COPY_FOR_AI) \\
  E(kActionAssSpaceCreate, IDC_ASS_SPACE_CREATE) \\
  E(kActionAssSpaceTheme, IDC_ASS_SPACE_THEME) \\
  E(kActionAssSpaceRename, IDC_ASS_SPACE_RENAME) \\
  E(kActionAssSpaceIcon, IDC_ASS_SPACE_ICON) \\
  E(kActionAssSpaceNext, IDC_ASS_SPACE_NEXT) \\
  E(kActionAssSpacePrev, IDC_ASS_SPACE_PREV) \\
  E(kActionAssSpaceSelect0, IDC_ASS_SPACE_SELECT_0) \\
  E(kActionAssSpaceSelect1, IDC_ASS_SPACE_SELECT_1) \\
  E(kActionAssSpaceSelect2, IDC_ASS_SPACE_SELECT_2) \\
  E(kActionAssSpaceSelect3, IDC_ASS_SPACE_SELECT_3) \\
  E(kActionAssSpaceSelect4, IDC_ASS_SPACE_SELECT_4) \\
  E(kActionAssSpaceSelect5, IDC_ASS_SPACE_SELECT_5) \\
  E(kActionAssSpaceSelect6, IDC_ASS_SPACE_SELECT_6) \\
  E(kActionAssSpaceSelect7, IDC_ASS_SPACE_SELECT_7) \\
  E(kActionAssSpaceSelect8, IDC_ASS_SPACE_SELECT_8) \\
  E(kActionAssSpaceSelect9, IDC_ASS_SPACE_SELECT_9) \\
  E(kActionAssSpaceSelect10, IDC_ASS_SPACE_SELECT_10) \\
  E(kActionAssSpaceSelect11, IDC_ASS_SPACE_SELECT_11) \\""",
    )
    patch_once(
        action_id_h,
        "kActionAssNewProfileWindow",
        "  E(kActionAssSpaceSelect11, IDC_ASS_SPACE_SELECT_11) \\",
        """  E(kActionAssSpaceSelect11, IDC_ASS_SPACE_SELECT_11) \\
  E(kActionAssNewProfileWindow, IDC_ASS_NEW_PROFILE_WINDOW) \\""",
    )
    patch_once(
        ba_cc,
        "kAssShellActions",
        """              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                if (!ass_webui::SelectSpaceTabBySlot(bwi, 0, /*last=*/true)) {
                  chrome::SelectLastTab(bwi);
                }
              },
              bwi))
          .SetActionId(kActionSelectLastTab)
          .Build());""",
        """              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                base::RecordAction(
                    base::UserMetricsAction("Accel_SelectNumberedTab"));
                if (!ass_webui::SelectSpaceTabBySlot(bwi, 0, /*last=*/true)) {
                  chrome::SelectLastTab(bwi);
                }
              },
              bwi))
          .SetActionId(kActionSelectLastTab)
          .Build());

  constexpr std::pair<actions::ActionId, int> kAssShellActions[] = {
      {kActionAssToggleSidebar, IDC_ASS_TOGGLE_SIDEBAR},
      {kActionAssCommandBar, IDC_ASS_COMMAND_BAR},
      {kActionAssCopyCleanUrl, IDC_ASS_COPY_CLEAN_URL},
      {kActionAssCopyForAi, IDC_ASS_COPY_FOR_AI},
      {kActionAssSpaceCreate, IDC_ASS_SPACE_CREATE},
      {kActionAssSpaceTheme, IDC_ASS_SPACE_THEME},
      {kActionAssSpaceRename, IDC_ASS_SPACE_RENAME},
      {kActionAssSpaceIcon, IDC_ASS_SPACE_ICON},
      {kActionAssSpaceNext, IDC_ASS_SPACE_NEXT},
      {kActionAssSpacePrev, IDC_ASS_SPACE_PREV},
      {kActionAssSpaceSelect0, IDC_ASS_SPACE_SELECT_0},
      {kActionAssSpaceSelect1, IDC_ASS_SPACE_SELECT_1},
      {kActionAssSpaceSelect2, IDC_ASS_SPACE_SELECT_2},
      {kActionAssSpaceSelect3, IDC_ASS_SPACE_SELECT_3},
      {kActionAssSpaceSelect4, IDC_ASS_SPACE_SELECT_4},
      {kActionAssSpaceSelect5, IDC_ASS_SPACE_SELECT_5},
      {kActionAssSpaceSelect6, IDC_ASS_SPACE_SELECT_6},
      {kActionAssSpaceSelect7, IDC_ASS_SPACE_SELECT_7},
      {kActionAssSpaceSelect8, IDC_ASS_SPACE_SELECT_8},
      {kActionAssSpaceSelect9, IDC_ASS_SPACE_SELECT_9},
      {kActionAssSpaceSelect10, IDC_ASS_SPACE_SELECT_10},
      {kActionAssSpaceSelect11, IDC_ASS_SPACE_SELECT_11},
  };
  for (const auto& [action_id, cmd_id] : kAssShellActions) {
    root_action_item_->AddChild(
        actions::ActionItem::Builder(
            base::BindRepeating(
                [](BrowserWindowInterface* bwi, int target_cmd,
                   actions::ActionItem* item,
                   actions::ActionInvocationContext context) {
                  if (auto* ctrl =
                          chrome::BrowserCommandController::From(bwi)) {
                    static_cast<CommandUpdaterDelegate*>(ctrl)
                        ->HandleCommandWithDisposition(
                            target_cmd, WindowOpenDisposition::kCurrentTab,
                            base::TimeTicks::Now());
                  }
                },
                bwi, cmd_id))
            .SetActionId(action_id)
            .Build());
  }""",
    )
    patch_once(
        ba_cc,
        "kActionAssNewProfileWindow",
        "      {kActionAssSpaceSelect11, IDC_ASS_SPACE_SELECT_11},",
        """      {kActionAssSpaceSelect11, IDC_ASS_SPACE_SELECT_11},
      {kActionAssNewProfileWindow, IDC_ASS_NEW_PROFILE_WINDOW},""",
    )

    # Wire Option+Click Link Peek (`AssPeekWidget` + `PeekAltClickTracker`) into
    # BrowserWebContentsDelegate with download suppression for Alt-clicked links.
    bwcd_gn = os.path.join(
        src, "chrome", "browser", "ui", "browser_web_contents_delegate", "BUILD.gn"
    )
    patch_once(
        bwcd_gn,
        '"//chrome/browser/ass_sidebar",',
        '      "//chrome/browser/ui/views/frame:browser_view_header",',
        '      "//chrome/browser/ass_sidebar",\n      "//third_party/blink/public/common:headers",\n      "//chrome/browser/ui/views/frame:browser_view_header",',
    )
    patch_once(
        bwcd_gn,
        '"//third_party/blink/public/common:headers",',
        '      "//chrome/browser/ass_sidebar",',
        '      "//chrome/browser/ass_sidebar",\n      "//third_party/blink/public/common:headers",',
    )
    patch_once(
        bwcd_gn,
        '"//chrome/browser/ass_agent",',
        '      "//chrome/browser/ass_sidebar",',
        '      "//chrome/browser/ass_agent",\n      "//chrome/browser/ass_sidebar",',
    )
    bwcd_h = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "browser_web_contents_delegate",
        "browser_web_contents_delegate.h",
    )
    patch_once(
        bwcd_h,
        "#include <memory>",
        '#include "base/memory/raw_ref.h"',
        '#include <memory>\n\n#include "base/memory/raw_ref.h"',
    )
    patch_once(
        bwcd_h,
        "namespace ass_sidebar {\nclass PeekAltClickTracker;\n}",
        "class BrowserUiController;",
        "namespace ass_sidebar {\nclass PeekAltClickTracker;\n}\n\nclass BrowserUiController;",
    )
    patch_once(
        bwcd_h,
        "void CanDownload(",
        "  void ContentsMouseEvent(content::WebContents* source,",
        "  void CanDownload(const GURL& url,\n                   const std::string& request_method,\n                   base::OnceCallback<void(bool)> callback) override;\n  void ContentsMouseEvent(content::WebContents* source,",
    )
    patch_once(
        bwcd_h,
        "bool PreHandleGestureEvent(",
        "  void CanDownload(const GURL& url,\n                   const std::string& request_method,\n                   base::OnceCallback<void(bool)> callback) override;",
        "  void CanDownload(const GURL& url,\n                   const std::string& request_method,\n                   base::OnceCallback<void(bool)> callback) override;\n  bool PreHandleGestureEvent(content::WebContents* source,\n                             const blink::WebGestureEvent& event) override;",
    )
    patch_once(
        bwcd_h,
        "peek_tracker_;",
        "  ui::ScopedUnownedUserData<BrowserWebContentsDelegate> scoped_data_holder_;",
        "  std::unique_ptr<ass_sidebar::PeekAltClickTracker> peek_tracker_;\n  ui::ScopedUnownedUserData<BrowserWebContentsDelegate> scoped_data_holder_;",
    )
    bwcd_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "browser_web_contents_delegate",
        "browser_web_contents_delegate.cc",
    )
    patch_once(
        bwcd_cc,
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
        '#include "chrome/app/chrome_command_ids.h"',
        '#include "chrome/app/chrome_command_ids.h"\n#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
    )
    patch_once(
        bwcd_cc,
        '#include "chrome/browser/ass_agent/ass_agent_service.h"',
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
        '#include "chrome/browser/ass_agent/ass_agent_service.h"\n#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
    )
    patch_once(
        bwcd_cc,
        "ass_agent::AssAgentService::IsAgentTab(source)",
        """content::WebContents* BrowserWebContentsDelegate::AddNewContents(
    content::WebContents* source,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& target_url,
    WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& window_features,
    bool user_gesture,
    bool* was_blocked) {""",
        """content::WebContents* BrowserWebContentsDelegate::AddNewContents(
    content::WebContents* source,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& target_url,
    WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& window_features,
    bool user_gesture,
    bool* was_blocked) {
  if (ass_agent::AssAgentService::IsAgentTab(source)) {
    if (auto* tag = ass_agent::AgentTabTag::FromWebContents(source)) {
      tag->MarkRefusedNewTab();
    }
    if (was_blocked) {
      *was_blocked = true;
    }
    return nullptr;
  }""",
    )
    patch_once(
        bwcd_cc,
        "listener->FileSelectionCanceled();",
        """void BrowserWebContentsDelegate::RunFileChooser(
    content::RenderFrameHost* render_frame_host,
    scoped_refptr<content::FileSelectListener> listener,
    const blink::mojom::FileChooserParams& params) {
  FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener),
                                   params);
}""",
        """void BrowserWebContentsDelegate::RunFileChooser(
    content::RenderFrameHost* render_frame_host,
    scoped_refptr<content::FileSelectListener> listener,
    const blink::mojom::FileChooserParams& params) {
  content::WebContents* wc =
      render_frame_host
          ? content::WebContents::FromRenderFrameHost(render_frame_host)
          : nullptr;
  if (ass_agent::AssAgentService::IsAgentTab(wc)) {
    if (listener) {
      listener->FileSelectionCanceled();
    }
    return;
  }
  FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener),
                                   params);
}""",
    )
    patch_once(
        bwcd_cc,
        "ass_agent::AssAgentService::IsAgentTab(web_contents)",
        """void BrowserWebContentsDelegate::EnumerateDirectory(
    content::WebContents* web_contents,
    scoped_refptr<content::FileSelectListener> listener,
    const base::FilePath& path) {
  FileSelectHelper::EnumerateDirectory(web_contents, std::move(listener), path);
}""",
        """void BrowserWebContentsDelegate::EnumerateDirectory(
    content::WebContents* web_contents,
    scoped_refptr<content::FileSelectListener> listener,
    const base::FilePath& path) {
  if (ass_agent::AssAgentService::IsAgentTab(web_contents)) {
    if (listener) {
      listener->FileSelectionCanceled();
    }
    return;
  }
  FileSelectHelper::EnumerateDirectory(web_contents, std::move(listener), path);
}""",
    )
    patch_once(
        bwcd_cc,
        "params.disposition != WindowOpenDisposition::kCurrentTab",
        """content::WebContents* BrowserWebContentsDelegate::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)>
        navigation_handle_callback) {
  TRACE_EVENT1("navigation", "BrowserWebContentsDelegate::OpenURLFromTab",
               "source", source);""",
        """content::WebContents* BrowserWebContentsDelegate::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)>
        navigation_handle_callback) {
  TRACE_EVENT1("navigation", "BrowserWebContentsDelegate::OpenURLFromTab",
               "source", source);
  if (ass_agent::AssAgentService::IsAgentTab(source) &&
      params.disposition != WindowOpenDisposition::kCurrentTab) {
    if (auto* tag = ass_agent::AgentTabTag::FromWebContents(source)) {
      tag->MarkRefusedNewTab();
    }
    return nullptr;
  }""",
    )
    patch_once(
        bwcd_cc,
        "peek_tracker_(std::make_unique<ass_sidebar::PeekAltClickTracker>(browser))",
        "      scoped_data_holder_(browser->GetUnownedUserDataHost(), *this) {}",
        "      peek_tracker_(std::make_unique<ass_sidebar::PeekAltClickTracker>(browser)),\n      scoped_data_holder_(browser->GetUnownedUserDataHost(), *this) {}",
    )
    patch_once(
        bwcd_cc,
        "peek_tracker_->OnTargetURLUpdated(source, url);",
        """void BrowserWebContentsDelegate::UpdateTargetURL(content::WebContents* source,
                                                 const GURL& url) {""",
        """void BrowserWebContentsDelegate::CanDownload(
    const GURL& url,
    const std::string& request_method,
    base::OnceCallback<void(bool)> callback) {
  if (peek_tracker_ && peek_tracker_->ShouldInterceptDownload(url)) {
    std::move(callback).Run(false);
    return;
  }
  content::WebContentsDelegate::CanDownload(url, request_method,
                                            std::move(callback));
}

void BrowserWebContentsDelegate::UpdateTargetURL(content::WebContents* source,
                                                 const GURL& url) {
  if (peek_tracker_) {
    peek_tracker_->OnTargetURLUpdated(source, url);
  }""",
    )
    patch_once(
        bwcd_cc,
        "peek_tracker_->ShouldInterceptOpenUrl(source,",
        "  NavigateParams nav_params(&*browser_, params.url, params.transition);",
        """  if (peek_tracker_ &&
      peek_tracker_->ShouldInterceptOpenUrl(source, params.url,
                                            params.disposition,
                                            params.transition)) {
    return nullptr;
  }

  NavigateParams nav_params(&*browser_, params.url, params.transition);""",
    )
    patch_once(
        bwcd_cc,
        "peek_tracker_->MaybeInterceptNewContents",
        """  FullscreenController* fullscreen_controller =
      exclusive_access_manager_->fullscreen_controller();""",
        """  if (peek_tracker_) {
    if (content::WebContents* adopted = peek_tracker_->MaybeInterceptNewContents(
            source, new_contents, target_url, disposition, user_gesture)) {
      return adopted;
    }
  }
  FullscreenController* fullscreen_controller =
      exclusive_access_manager_->fullscreen_controller();""",
    )

    patch_once(
        bwcd_cc,
        '#include "third_party/blink/public/common/input/web_gesture_event.h"',
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"',
        '#include "chrome/browser/ass_sidebar/ass_peek_widget.h"\n#include "third_party/blink/public/common/input/web_gesture_event.h"\n#include "third_party/blink/public/common/input/web_input_event.h"',
    )
    patch_once(
        bwcd_cc,
        "blink::WebInputEvent::IsPinchGestureEventType",
        "void BrowserWebContentsDelegate::CanDownload(",
        """bool BrowserWebContentsDelegate::PreHandleGestureEvent(
    content::WebContents* source,
    const blink::WebGestureEvent& event) {
  if (source && blink::WebInputEvent::IsPinchGestureEventType(event.GetType())) {
    const GURL& u = source->GetVisibleURL();
    if ((u.SchemeIs("chrome") && u.host().starts_with("ass-")) ||
        u.SchemeIs("ass")) {
      return true;
    }
  }
  return content::WebContentsDelegate::PreHandleGestureEvent(source, event);
}

void BrowserWebContentsDelegate::CanDownload(""",
    )

    # 17. Drag sidebar tab onto web viewport edges -> Chromium Split View
    # (`TabStripModel::ass_dragging_tab_index_` +
    #  `MultiContentsViewDropTargetController::OnWebContentsDragUpdate` +
    #  `MultiContentsViewDelegateImpl::HandleLinkDrop`).
    tab_strip_h = os.path.join(src, "chrome", "browser", "ui", "tabs", "tab_strip_model.h")
    patch_once(
        tab_strip_h,
        "int ass_dragging_tab_index() const",
        """  // Returns true if the tabstrip is currently closing all open tabs (via a
  // call to CloseAllTabs). As tabs close, the selection in the tabstrip
  // changes which notifies observers, which can use this as an optimization to
  // avoid doing meaningless or unhelpful work.
  bool closing_all() const { return closing_all_; }""",
        """  // Returns true if the tabstrip is currently closing all open tabs (via a
  // call to CloseAllTabs). As tabs close, the selection in the tabstrip
  // changes which notifies observers, which can use this as an optimization to
  // avoid doing meaningless or unhelpful work.
  bool closing_all() const { return closing_all_; }

  int ass_dragging_tab_index() const { return ass_dragging_tab_index_; }
  void set_ass_dragging_tab_index(int index) { ass_dragging_tab_index_ = index; }""",
    )
    patch_once(
        tab_strip_h,
        "int ass_dragging_tab_index_ = -1;",
        """  // Tracks whether any pinned tabs were present during the current focus mode
  // session.
  bool had_pinned_tabs_in_focus_session_ = false;""",
        """  // Tracks whether any pinned tabs were present during the current focus mode
  // session.
  bool had_pinned_tabs_in_focus_session_ = false;

  int ass_dragging_tab_index_ = -1;""",
    )

    drop_ctrl_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame",
        "multi_contents_view_drop_target_controller.cc"
    )
    patch_once(
        drop_ctrl_cc,
        "const bool is_ass_tab =",
        """  if (data.url_infos.empty() || !data.url_infos.front().url.IsStandard() ||
      is_in_split_view) {
    ResetDropTargetTimers();
    return;
  }

  HandleDragUpdate(point, MultiContentsDropTargetView::DragType::kLink);""",
        """  const int ass_drag_idx = tab_strip_model_observer_.IsObserving()
                               ? tab_strip_model_observer_.GetSource()
                                     ->ass_dragging_tab_index()
                               : -1;
  const bool is_ass_tab =
      ass_drag_idx >= 0 &&
      ass_drag_idx != tab_strip_model_observer_.GetSource()->active_index() &&
      data.custom_data.contains(u"application/x-ass-tab");
  if ((!is_ass_tab &&
       (ass_drag_idx >= 0 || data.url_infos.empty() ||
        !data.url_infos.front().url.IsStandard())) ||
      is_in_split_view) {
    ResetDropTargetTimers();
    return;
  }

  HandleDragUpdate(point, is_ass_tab
                              ? MultiContentsDropTargetView::DragType::kTab
                              : MultiContentsDropTargetView::DragType::kLink);""",
    )

    mv_del_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame",
        "multi_contents_view_delegate.cc"
    )
    patch_once(
        mv_del_cc,
        "const int ass_drag_idx = tab_strip_model_->ass_dragging_tab_index();",
        """void MultiContentsViewDelegateImpl::HandleLinkDrop(
    MultiContentsDropTargetView::DropSide side,
    const ui::DropTargetEvent& event) {
  auto urls = event.data().GetURLs(ui::FilenameToURLPolicy::CONVERT_FILENAMES);
  CHECK(!urls.empty());
  tabs::TabInterface* active_tab = tab_strip_model_->GetActiveTab();
  CHECK(!active_tab->IsSplit());""",
        """void MultiContentsViewDelegateImpl::HandleLinkDrop(
    MultiContentsDropTargetView::DropSide side,
    const ui::DropTargetEvent& event) {
  tabs::TabInterface* active_tab = tab_strip_model_->GetActiveTab();
  CHECK(!active_tab->IsSplit());

  // Ass sidebar tab drag dropped on viewport edge: split with the existing
  // tab directly instead of spawning a duplicate tab from its URL.
  const int ass_drag_idx = tab_strip_model_->ass_dragging_tab_index();
  tab_strip_model_->set_ass_dragging_tab_index(-1);
  if (ass_drag_idx >= 0 && ass_drag_idx < tab_strip_model_->count()) {
    content::WebContents* dragged_wc =
        tab_strip_model_->GetWebContentsAt(ass_drag_idx);
    content::WebContents* active_wc = active_tab->GetContents();
    if (dragged_wc && active_wc && dragged_wc != active_wc) {
      int cur_drag = ass_drag_idx;
      if (std::optional<split_tabs::SplitTabId> existing =
              tab_strip_model_->GetSplitForTab(cur_drag)) {
        tab_strip_model_->RemoveSplit(*existing);
        cur_drag = tab_strip_model_->GetIndexOfWebContents(dragged_wc);
      }
      int cur_active = tab_strip_model_->GetIndexOfWebContents(active_wc);
      if (cur_drag != TabStripModel::kNoTab &&
          cur_active != TabStripModel::kNoTab && cur_drag != cur_active) {
        const bool active_pinned = tab_strip_model_->IsTabPinned(cur_active);
        if (tab_strip_model_->IsTabPinned(cur_drag) != active_pinned) {
          tab_strip_model_->SetTabPinned(cur_drag, active_pinned);
          cur_drag = tab_strip_model_->GetIndexOfWebContents(dragged_wc);
          cur_active = tab_strip_model_->GetIndexOfWebContents(active_wc);
        }
        const int target_idx =
            (cur_drag < cur_active)
                ? (side == MultiContentsDropTargetView::DropSide::START
                       ? cur_active - 1
                       : cur_active)
                : (side == MultiContentsDropTargetView::DropSide::START
                       ? cur_active
                       : cur_active + 1);
        if (cur_drag != target_idx) {
          tab_strip_model_->MoveWebContentsAt(cur_drag, target_idx,
                                              /*select_after_move=*/false);
        }
        const int final_drag =
            tab_strip_model_->GetIndexOfWebContents(dragged_wc);
        if (final_drag != TabStripModel::kNoTab &&
            final_drag != tab_strip_model_->active_index()) {
          const split_tabs::SplitTabVisualData split_data(
              side == MultiContentsDropTargetView::DropSide::BOTTOM
                  ? split_tabs::SplitTabLayout::kStacked
                  : split_tabs::SplitTabLayout::kSideBySide);
          tab_strip_model_->AddToNewSplit(
              {final_drag}, split_data,
              split_tabs::SplitTabCreatedSource::kDragAndDropTab);
          const int act = tab_strip_model_->GetIndexOfWebContents(dragged_wc);
          if (act != TabStripModel::kNoTab) {
            tab_strip_model_->ActivateTabAt(act);
          }
        }
      }
    }
    return;
  }

  auto urls = event.data().GetURLs(ui::FilenameToURLPolicy::CONVERT_FILENAMES);
  CHECK(!urls.empty());""",
    )

    # 17b. Enable Split View Drag-and-Drop on ass://start + generous half-viewport
    # instant split preview for sidebar tab drags (`MultiContentsView*`).
    multi_cv_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "multi_contents_view.cc"
    )
    patch_once(
        multi_cv_cc,
        "// Ass: allow Split View drag-and-drop onto ass://* pages too",
        """         web_contents->GetLastCommittedURL() ==
             chrome::ChromeUINewTabPageURLAsGURL() ||
         !web_contents->GetLastCommittedURL().SchemeIs(
             content::kChromeUIScheme);""",
        """         web_contents->GetLastCommittedURL() ==
             chrome::ChromeUINewTabPageURLAsGURL() ||
         // Ass: allow Split View drag-and-drop onto ass://* pages too.
         web_contents->GetLastCommittedURL().host().starts_with("ass-") ||
         !web_contents->GetLastCommittedURL().SchemeIs(
             content::kChromeUIScheme);""",
    )

    drop_view_h = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame",
        "multi_contents_drop_target_view.h",
    )
    patch_once(
        drop_view_h,
        "kDropTargetTargetSizePercentage = 44;",
        "  static constexpr int kDropTargetMaxSize = 360;\n  static constexpr int kDropTargetTargetSizePercentage = 20;",
        "  static constexpr int kDropTargetMaxSize = 680;\n  static constexpr int kDropTargetTargetSizePercentage = 44;",
    )
    drop_view_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame",
        "multi_contents_drop_target_view.cc",
    )
    patch_once(
        drop_view_cc,
        '#include "ui/color/color_id.h"',
        '#include "ui/views/border.h"',
        '#include "ui/color/color_id.h"\n#include "ui/views/border.h"',
    )
    patch_once(
        drop_view_cc,
        "// Ass: crisp fast split drop preview with neutral monochrome surfaces",
        """constexpr float kInnerCornerRadius = 6;
constexpr int kOuterPadding = 8;
constexpr int kIconSize = 24;
constexpr int kAnimationDurationMs = 450;""",
        """// Ass: crisp fast split drop preview with neutral monochrome surfaces.
constexpr float kInnerCornerRadius = 10;
constexpr int kOuterPadding = 8;
constexpr int kIconSize = 24;
constexpr int kAnimationDurationMs = 150;""",
    )
    patch_once(
        drop_view_cc,
        "ui::kColorMenuBackground",
        """  auto inner_container = std::make_unique<views::View>();
  inner_container->SetBackground(views::CreateLayerBasedRoundedBackground(
      ui::kColorSysSurface3, gfx::RoundedCornersF(kInnerCornerRadius)));""",
        """  auto inner_container = std::make_unique<views::View>();
  inner_container->SetBackground(views::CreateLayerBasedRoundedBackground(
      ui::kColorMenuBackground, gfx::RoundedCornersF(kInnerCornerRadius)));
  inner_container->SetBorder(
      views::CreateRoundedRectBorder(1, kInnerCornerRadius, ui::kColorSeparator));""",
    )
    patch_once(
        drop_view_cc,
        "ui::kColorMenuItemForeground",
        """  icon_view_->SetImage(ui::ImageModel::FromVectorIcon(
      features::IsRoundedIconsEnabled() ? kAddCircleIcon : kAddCircleOldIcon,
      ui::kColorSysPrimary, kIconSize));

  label_ = inner_container->AddChildView(std::make_unique<views::Label>(
      l10n_util::GetStringUTF16(IDS_SPLIT_VIEW_DRAG_ENTRYPOINT_LABEL)));
  label_->SetPaintToLayer(ui::LAYER_TEXTURED);
  label_->layer()->SetFillsBoundsOpaquely(false);
  label_->SetEnabledColor(ui::kColorSysPrimary);""",
        """  icon_view_->SetImage(ui::ImageModel::FromVectorIcon(
      features::IsRoundedIconsEnabled() ? kAddCircleIcon : kAddCircleOldIcon,
      ui::kColorMenuItemForeground, kIconSize));

  label_ = inner_container->AddChildView(std::make_unique<views::Label>(
      l10n_util::GetStringUTF16(IDS_SPLIT_VIEW_DRAG_ENTRYPOINT_LABEL)));
  label_->SetPaintToLayer(ui::LAYER_TEXTURED);
  label_->layer()->SetFillsBoundsOpaquely(false);
  label_->SetEnabledColor(ui::kColorMenuItemForeground);""",
    )

    patch_once(
        drop_ctrl_cc,
        "// Ass: sidebar tab drag uses left/right half zones with instant preview.",
        """  const int drop_entry_point_width =
      can_show_nudge
          ? drop_target_parent_view_->width() * kNudgeShowRatio
          : MultiContentsDropTargetView::GetMaxSize(
                drop_target_parent_view_->width(),
                MultiContentsDropTargetView::DropTargetState::kFull, drag_type);""",
        """  // Ass: sidebar tab drag uses left/right half zones with instant preview.
  const bool ass_tab_drag =
      drag_type == MultiContentsDropTargetView::DragType::kTab &&
      tab_strip_model_observer_.IsObserving() &&
      tab_strip_model_observer_.GetSource()->ass_dragging_tab_index() >= 0;
  const int drop_entry_point_width =
      ass_tab_drag
          ? std::max(1, drop_target_parent_view_->width() / 2)
          : (can_show_nudge
                 ? drop_target_parent_view_->width() * kNudgeShowRatio
                 : MultiContentsDropTargetView::GetMaxSize(
                       drop_target_parent_view_->width(),
                       MultiContentsDropTargetView::DropTargetState::kFull,
                       drag_type));""",
    )
    patch_once(
        drop_ctrl_cc,
        "// Ass: immediate split overlay when dragging an Ass sidebar tab.",
        """  base::TimeDelta show_delay;
  if (base::FeatureList::IsEnabled(features::kSplitViewDragAndDropVelocity)) {""",
        """  // Ass: immediate split overlay when dragging an Ass sidebar tab.
  if (drag_type == MultiContentsDropTargetView::DragType::kTab &&
      tab_strip_model_observer_.IsObserving() &&
      tab_strip_model_observer_.GetSource()->ass_dragging_tab_index() >= 0) {
    show_drop_target_timer_.reset();
    drop_target_view_->Show(drop_side,
                            MultiContentsDropTargetView::DropTargetState::kFull,
                            drag_type);
    return;
  }

  base::TimeDelta show_delay;
  if (base::FeatureList::IsEnabled(features::kSplitViewDragAndDropVelocity)) {""",
    )
    patch_once(
        drop_ctrl_cc,
        "// Ass: accept sidebar tab drag on drop zone regardless of internal URL format.",
        """bool MultiContentsViewDropTargetController::CanDrop(
    const ui::OSExchangeData& data) {
  if (!data.HasURL(ui::FilenameToURLPolicy::CONVERT_FILENAMES)) {
    return false;
  }
  auto urls = data.GetURLs(ui::FilenameToURLPolicy::CONVERT_FILENAMES);
  return !urls.empty();
}""",
        """bool MultiContentsViewDropTargetController::CanDrop(
    const ui::OSExchangeData& data) {
  // Ass: accept sidebar tab drag on drop zone regardless of internal URL format.
  if (tab_strip_model_observer_.IsObserving() &&
      tab_strip_model_observer_.GetSource()->ass_dragging_tab_index() >= 0) {
    return true;
  }
  if (!data.HasURL(ui::FilenameToURLPolicy::CONVERT_FILENAMES)) {
    return false;
  }
  auto urls = data.GetURLs(ui::FilenameToURLPolicy::CONVERT_FILENAMES);
  return !urls.empty();
}""",
    )

    # 18. Fix startup SessionCrashedBubble / AppMenuButton::GetAnchor() CHECK
    # crash loop + harden toolbar-anchored bubbles + suppress all Chromium
    # startup/PDF/default-browser infobars.
    app_menu_btn_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "app_menu_button.cc"
    )
    patch_once(
        app_menu_btn_cc,
        "// Ass: hidden top toolbar must never CHECK-abort on missing fallback anchor.",
        """  auto* const elements = BrowserElementsViews::From(this);
  CHECK(elements);
  auto* const element = elements->GetElement(kFallbackPopupAnchorElementId);
  CHECK(element);
  return views::BubbleAnchor(element);""",
        """  // Ass: hidden top toolbar must never CHECK-abort on missing fallback anchor.
  auto* const elements = BrowserElementsViews::From(this);
  auto* const element =
      elements ? elements->GetElement(kFallbackPopupAnchorElementId) : nullptr;
  return element ? views::BubbleAnchor(element) : views::BubbleAnchor();""",
    )

    crashed_bubble_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "session_crashed_bubble_view.cc"
    )
    patch_once(
        crashed_bubble_cc,
        "// Ass: never show Chromium's AppMenuButton-anchored crash restore bubble.",
        """  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  // TODO(webium): WebUI browser does not use BrowserView. Make an WebUI anchor
  // for the bubble.
  if (!browser_view) {
    return nullptr;
  }

  auto* control = browser_view->toolbar_button_provider()->GetAppMenuControl();
  views::BubbleAnchor anchor =
      control ? control->GetAnchor() : views::BubbleAnchor();""",
        """  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  // TODO(webium): WebUI browser does not use BrowserView. Make an WebUI anchor
  // for the bubble.
  if (!browser_view) {
    return nullptr;
  }

  auto* control = browser_view->toolbar_button_provider()->GetAppMenuControl();
  // Ass: never show Chromium's AppMenuButton-anchored crash restore bubble.
  if (!control || !control->IsDrawn()) {
    return nullptr;
  }
  views::BubbleAnchor anchor = control->GetAnchor();""",
    )

    relaunch_bubble_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "relaunch_notification",
        "relaunch_recommended_bubble_view.cc",
    )
    if os.path.exists(relaunch_bubble_cc):
        _rb_txt = read_text(relaunch_bubble_cc)
        if "RelaunchRecommendedBubbleView::VisibilityChanged" in _rb_txt:
            patch_once(
                relaunch_bubble_cc,
                "// Ass: null anchor view when toolbar is hidden.",
                """void RelaunchRecommendedBubbleView::VisibilityChanged(
    views::View* starting_from,
    bool is_visible) {
  views::InkDrop::Get(GetAnchorView())""",
                """void RelaunchRecommendedBubbleView::VisibilityChanged(
    views::View* starting_from,
    bool is_visible) {
  // Ass: null anchor view when toolbar is hidden.
  if (!GetAnchorView()) {
    return;
  }
  views::InkDrop::Get(GetAnchorView())""",
            )

    sched_restart_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "scheduled_restart",
        "scheduled_restart_bubble_view.cc",
    )
    patch_once(
        sched_restart_cc,
        "// Ass: avoid crash when AppMenuButton anchor is hidden/null.",
        """  auto* control = toolbar_button_provider->GetAppMenuControl();
  if (!control) {
    return nullptr;
  }""",
        """  // Ass: avoid crash when AppMenuButton anchor is hidden/null.
  auto* control = toolbar_button_provider->GetAppMenuControl();
  if (!control || !control->IsDrawn()) {
    return nullptr;
  }""",
    )

    pdf_ctrl_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "pdf",
        "infobar",
        "pdf_infobar_controller.cc",
    )
    patch_once(
        pdf_ctrl_cc,
        "// Ass: never show Chromium's Set Chromium as default PDF viewer infobar.",
        """void PdfInfoBarController::MaybeShowInfoBarAtStartup(
    base::WeakPtr<BrowserWindowInterface> startup_browser,
    bool higher_priority_infobar_shown) {
  higher_priority_infobar_shown_ = higher_priority_infobar_shown;
  if (!startup_browser) {
    return;
  }
  if (!IsAppropriateForInfoBar(startup_browser.get())) {
    return;
  }
  PdfInfoBarController* controller =
      PdfInfoBarController::From(startup_browser.get());
  if (controller) {
    controller->MaybeShowInfoBar();
  }
}""",
        """void PdfInfoBarController::MaybeShowInfoBarAtStartup(
    base::WeakPtr<BrowserWindowInterface> startup_browser,
    bool higher_priority_infobar_shown) {
  // Ass: never show Chromium's Set Chromium as default PDF viewer infobar.
  higher_priority_infobar_shown_ = higher_priority_infobar_shown;
  if (startup_browser) {
    (void)IsAppropriateForInfoBar(startup_browser.get());
  }
  return;
}""",
    )

    default_prompt_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "startup",
        "default_browser_prompt",
        "default_browser_prompt.cc",
    )
    patch_once(
        default_prompt_cc,
        "// Ass: never show Chromium default browser prompt.",
        """void ShowDefaultBrowserPrompt(Profile* profile,
                              base::OnceCallback<void(bool)> done_callback) {
  // Do not check if Chrome is the default browser if there is a policy in
  // control of this setting.
  if (g_browser_process->local_state()->IsManagedPreference(
          prefs::kDefaultBrowserSettingEnabled)) {
    // Handling of the browser.default_browser_setting_enabled policy setting is
    // taken care of in BrowserProcessImpl.
    return;
  }

  default_browser::DefaultBrowserManager::From(g_browser_process)
      ->GetDefaultBrowserState(base::BindOnce(
          &OnCheckIsDefaultBrowserFinished, profile, std::move(done_callback)));
}""",
        """void ShowDefaultBrowserPrompt(Profile* profile,
                              base::OnceCallback<void(bool)> done_callback) {
  // Ass: never show Chromium default browser prompt.
  (void)profile;
  (void)&OnCheckIsDefaultBrowserFinished;
  std::move(done_callback).Run(false);
}""",
    )

    infobar_utils_cc = os.path.join(
        src, "chrome", "browser", "ui", "startup", "infobar_utils.cc"
    )
    iu_text = read_text(infobar_utils_cc)
    iu_marker = "// Ass: suppress Chromium startup crash bubble & startup infobars cleanly."
    if iu_marker not in iu_text:
        iu_start = iu_text.index(
            "  // Web apps should not display the session restore bubble (crbug.com/40800614)"
        )
        iu_tail = "#endif  // !BUILDFLAG(IS_CHROMEOS) && !BUILDFLAG(IS_ANDROID)\n}"
        iu_end = iu_text.index(iu_tail, iu_start)
        iu_replacement = """  // Ass: suppress Chromium startup crash bubble & startup infobars cleanly.
  (void)is_web_app;
  (void)&startup_command_line;
  (void)is_first_run;
  (void)is_post_crash_launch;
  (void)was_restarted;
  (void)&HasPendingUncleanExit;
  (void)&MaybeShowOSCryptAsyncAvailabilityInfoBar;
  base::UmaHistogramBoolean("Startup.CrashBubbleShown", false);
}"""
        iu_text = iu_text[:iu_start] + iu_replacement + iu_text[iu_end + len(iu_tail) :]
        write_text(infobar_utils_cc, iu_text)

    # 16. Full-Browser Library takeover view (AssLibraryView) inside BrowserView.
    patch_once(
        layout_h,
        "raw_ptr<views::View> ass_library_view = nullptr;",
        "  raw_ptr<views::View> ass_sidebar_view = nullptr;",
        "  raw_ptr<views::View> ass_sidebar_view = nullptr;\n  raw_ptr<views::View> ass_library_view = nullptr;",
    )
    patch_once(
        layout_h,
        "raw_ptr<views::View> ass_chrome_backdrop = nullptr;",
        "  raw_ptr<views::View> ass_library_view = nullptr;",
        "  raw_ptr<views::View> ass_library_view = nullptr;\n  raw_ptr<views::View> ass_chrome_backdrop = nullptr;",
    )
    patch_once(
        bv_h,
        "class AssLibraryView;",
        "namespace ass_sidebar {\nclass AssSidebarView;\n}",
        "namespace ass_sidebar {\nclass AssLibraryView;\nclass AssSidebarView;\n}",
    )
    patch_once(
        bv_h,
        "ass_sidebar::AssLibraryView* ass_library_view() const",
        "  ass_sidebar::AssSidebarView* ass_sidebar_view() const { return ass_sidebar_view_; }",
        "  ass_sidebar::AssSidebarView* ass_sidebar_view() const { return ass_sidebar_view_; }\n  ass_sidebar::AssLibraryView* ass_library_view() const { return ass_library_view_; }",
    )
    patch_once(
        bv_h,
        "void SyncAssWebContentsBackgrounds();",
        "  void FrameColorsChanged();",
        "  void FrameColorsChanged();\n  void SyncAssWebContentsBackgrounds();",
    )
    patch_once(
        bv_h,
        "raw_ptr<ass_sidebar::AssLibraryView> ass_library_view_ = nullptr;",
        "  raw_ptr<ass_sidebar::AssSidebarView> ass_sidebar_view_ = nullptr;",
        "  raw_ptr<ass_sidebar::AssSidebarView> ass_sidebar_view_ = nullptr;\n  raw_ptr<ass_sidebar::AssLibraryView> ass_library_view_ = nullptr;",
    )
    patch_once(
        bv_h,
        "raw_ptr<views::View> ass_chrome_backdrop_ = nullptr;",
        "  raw_ptr<ass_sidebar::AssLibraryView> ass_library_view_ = nullptr;",
        "  raw_ptr<ass_sidebar::AssLibraryView> ass_library_view_ = nullptr;\n  raw_ptr<views::View> ass_chrome_backdrop_ = nullptr;",
    )
    patch_once(
        bv_cc,
        '#include "chrome/browser/ass_sidebar/ass_library_view.h"',
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ass_sidebar/ass_library_view.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
    )
    patch_once(
        bv_cc,
        '#include "ui/compositor/layer_solid_color.h"',
        '#include "chrome/browser/ass_sidebar/ass_library_view.h"',
        '#include "chrome/browser/ass_sidebar/ass_library_view.h"\n#include "ui/compositor/layer_solid_color.h"\n#if BUILDFLAG(IS_MAC)\n#include "chrome/browser/ass_sidebar/ass_peek_mac.h"\n#endif',
    )
    patch_variants(
        bv_cc,
        '#include "chrome/browser/ass_sidebar/ass_peek_mac.h"',
        [
            (
                '#include "chrome/browser/ass_sidebar/ass_library_view.h"\n#include "ui/compositor/layer.h"\n#include "ui/compositor/layer_solid_color.h"\n#if BUILDFLAG(IS_MAC)\n#include "ui/views/cocoa/native_widget_mac_ns_window_host.h"\n#endif',
                '#include "chrome/browser/ass_sidebar/ass_library_view.h"\n#include "ui/compositor/layer_solid_color.h"\n#if BUILDFLAG(IS_MAC)\n#include "chrome/browser/ass_sidebar/ass_peek_mac.h"\n#endif',
            ),
            (
                '#include "chrome/browser/ass_sidebar/ass_library_view.h"\n#include "ui/compositor/layer_solid_color.h"',
                '#include "chrome/browser/ass_sidebar/ass_library_view.h"\n#include "ui/compositor/layer_solid_color.h"\n#if BUILDFLAG(IS_MAC)\n#include "chrome/browser/ass_sidebar/ass_peek_mac.h"\n#endif',
            ),
        ],
    )
    patch_variants(
        bv_cc,
        "ass_library_view_ = AddChildView(",
        [
            (
                """  if (GetIsNormalType() &&
      !base::CommandLine::ForCurrentProcess()->HasSwitch("ass-headless")) {
    ass_sidebar_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));
    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);
    ass_sidebar::RegisterExtensionActionHandler(browser_.get());
  }""",
                """  if (GetIsNormalType() &&
      !base::CommandLine::ForCurrentProcess()->HasSwitch("ass-headless")) {
    ass_sidebar_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));
    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);
    ass_sidebar::RegisterExtensionActionHandler(browser_.get());
    ass_library_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssLibraryView>(browser_.get()));
    ass_sidebar_view_->SetLibraryView(ass_library_view_);
  }""",
            ),
            (
                """  if (GetIsNormalType()) {
    ass_sidebar_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));
    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);
  }""",
                """  if (GetIsNormalType()) {
    ass_sidebar_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssSidebarView>(browser_.get()));
    ass_sidebar_view_->SetPeekAnchorView(multi_contents_view_);
    ass_library_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssLibraryView>(browser_.get()));
    ass_sidebar_view_->SetLibraryView(ass_library_view_);
  }""",
            ),
        ],
    )
    patch_once(
        bv_cc,
        "ass_chrome_backdrop_ = AddChildViewAt(",
        """    ass_library_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssLibraryView>(browser_.get()));
    ass_sidebar_view_->SetLibraryView(ass_library_view_);""",
        """    ass_chrome_backdrop_ = AddChildViewAt(std::make_unique<views::View>(), 0);
    ass_chrome_backdrop_->SetCanProcessEventsWithinSubtree(false);
    ass_chrome_backdrop_->SetPaintToLayer(ui::LAYER_SOLID_COLOR);
    ass_sidebar_view_->SetChromeBackdropView(ass_chrome_backdrop_);
    ass_sidebar_view_->SetContentsBackgroundSyncCallback(
        base::BindRepeating(&BrowserView::SyncAssWebContentsBackgrounds,
                            weak_ptr_factory_.GetWeakPtr()));
    ass_library_view_ = AddChildView(
        std::make_unique<ass_sidebar::AssLibraryView>(browser_.get()));
    ass_sidebar_view_->SetLibraryView(ass_library_view_);""",
    )
    patch_once(
        bv_cc,
        "ass_library_view_ = nullptr;",
        "  ass_sidebar_view_ = nullptr;",
        "  ass_library_view_ = nullptr;\n  ass_sidebar_view_ = nullptr;",
    )
    patch_once(
        bv_cc,
        "ass_chrome_backdrop_ = nullptr;",
        "  ass_sidebar_view_ = nullptr;",
        "  ass_chrome_backdrop_ = nullptr;\n  ass_sidebar_view_ = nullptr;",
    )
    patch_once(
        bv_cc,
        "layout_views.ass_library_view = ass_library_view_;",
        "  layout_views.ass_sidebar_view = ass_sidebar_view_;",
        "  layout_views.ass_sidebar_view = ass_sidebar_view_;\n  layout_views.ass_library_view = ass_library_view_;",
    )
    patch_once(
        bv_cc,
        "layout_views.ass_chrome_backdrop = ass_chrome_backdrop_;",
        "  layout_views.ass_library_view = ass_library_view_;",
        "  layout_views.ass_library_view = ass_library_view_;\n  layout_views.ass_chrome_backdrop = ass_chrome_backdrop_;",
    )
    patch_once(
        bv_cc,
        "if (ass_library_view_) {",
        """  if (ass_sidebar_view_) {
    ass_sidebar_view_->RegisterAccelerators(GetFocusManager());
  }""",
        """  if (ass_sidebar_view_) {
    ass_sidebar_view_->RegisterAccelerators(GetFocusManager());
  }
  if (ass_library_view_) {
    ass_library_view_->RegisterAccelerators(GetFocusManager());
  }""",
    )
    patch_once(
        bv_cc,
        "// Ass: Cmd+L in Full-Browser Library closes Library and focuses sidebar.",
        """void BrowserView::SetFocusToLocationBar(bool is_user_initiated) {
  if (ass_sidebar_view_ && ass_sidebar_view_->GetVisible()) {
    if (is_user_initiated) {
      ass_sidebar_view_->FocusAddressBar();
    }
    return;
  }""",
        """void BrowserView::SetFocusToLocationBar(bool is_user_initiated) {
  // Ass: Cmd+L in Full-Browser Library closes Library and focuses sidebar.
  if (ass_library_view_ && ass_library_view_->GetVisible()) {
    if (is_user_initiated) {
      ass_library_view_->CloseImmediate();
      if (ass_sidebar_view_) {
        ass_sidebar_view_->SetVisible(true);
        ass_sidebar_view_->FocusAddressBar();
      }
    }
    return;
  }
  if (ass_sidebar_view_ && ass_sidebar_view_->GetVisible()) {
    if (is_user_initiated) {
      ass_sidebar_view_->FocusAddressBar();
    }
    return;
  }""",
    )
    # Upgrade already-patched SetFocusToLocationBar + NonClientHitTest cleanly.
    _bv_txt = read_text(bv_cc)
    _bv_txt = _bv_txt.replace(
        "      ass_library_view_->Close();\n      if (ass_sidebar_view_) {",
        "      ass_library_view_->CloseImmediate();\n      if (ass_sidebar_view_) {",
    )
    _old_hit = """  // Ass: Full-Browser Library caption hit test.
  if (ass_library_view_ && ass_library_view_->GetVisible()) {
    gfx::Point lib_point(point);
    if (ConvertedHitTest(parent(), ass_library_view_, &lib_point) &&
        ass_library_view_->IsPositionInWindowCaption(lib_point)) {
      return HTNOWHERE;
    }
    return HTCLIENT;
  }"""
    _new_hit = """  // Ass: Full-Browser / Drawer Library caption hit test.
  if (ass_library_view_ && ass_library_view_->GetVisible()) {
    gfx::Point lib_point(point);
    if (ConvertedHitTest(parent(), ass_library_view_, &lib_point)) {
      if (ass_library_view_->IsPositionInWindowCaption(lib_point)) {
        return HTNOWHERE;
      }
      return HTCLIENT;
    }
  }"""
    if _old_hit in _bv_txt:
        _bv_txt = _bv_txt.replace(_old_hit, _new_hit, 1)
    write_text(bv_cc, _bv_txt)
    patch_once(
        bv_cc,
        "// Ass: Full-Browser / Drawer Library caption hit test.",
        """  if (ass_sidebar_view_ && ass_sidebar_view_->GetVisible()) {
    gfx::Point test_point(point);
    if (ConvertedHitTest(parent(), ass_sidebar_view_, &test_point)) {""",
        """  // Ass: Full-Browser / Drawer Library caption hit test.
  if (ass_library_view_ && ass_library_view_->GetVisible()) {
    gfx::Point lib_point(point);
    if (ConvertedHitTest(parent(), ass_library_view_, &lib_point)) {
      if (ass_library_view_->IsPositionInWindowCaption(lib_point)) {
        return HTNOWHERE;
      }
      return HTCLIENT;
    }
  }

  if (ass_sidebar_view_ && ass_sidebar_view_->GetVisible()) {
    gfx::Point test_point(point);
    if (ConvertedHitTest(parent(), ass_sidebar_view_, &test_point)) {""",
    )
    patch_variants(
        bv_cc,
        "ass_library_view_->RefreshPalette();",
        [
            (
                """  if (ass_sidebar_view_) {
    SetBackground(views::CreateSolidBackground(ass_sidebar_view_->EffectiveChromeColor()));
  }""",
                """  if (ass_sidebar_view_) {
    SetBackground(views::CreateSolidBackground(ass_sidebar_view_->EffectiveChromeColor()));
  }
  if (ass_library_view_) {
    ass_library_view_->RefreshPalette();
  }""",
            ),
            (
                """  if (ass_sidebar_view_) {
    SetBackground(views::CreateSolidBackground(ass_sidebar_view_->palette().chrome));
  }""",
                """  if (ass_sidebar_view_) {
    SetBackground(views::CreateSolidBackground(ass_sidebar_view_->EffectiveChromeColor()));
  }
  if (ass_library_view_) {
    ass_library_view_->RefreshPalette();
  }""",
            ),
        ],
    )
    patch_variants(
        bv_cc,
        "ass_sidebar::SyncMainWindowCompositorOpacityMac(",
        [
            (
                """  if (ass_chrome_backdrop_ && ass_sidebar_view_ &&
      ass_chrome_backdrop_->layer() &&
      ass_chrome_backdrop_->layer()->AsSolidColor()) {
    ass_chrome_backdrop_->layer()->AsSolidColor()->SetColor(
        SkColor4f::FromColor(ass_sidebar_view_->EffectiveChromeColor()));
  }
  if (ass_library_view_) {
    ass_library_view_->RefreshPalette();
  }
  SyncAssWebContentsBackgrounds();
}""",
                """  if (ass_chrome_backdrop_ && ass_sidebar_view_ &&
      ass_chrome_backdrop_->layer() &&
      ass_chrome_backdrop_->layer()->AsSolidColor()) {
    ass_chrome_backdrop_->layer()->AsSolidColor()->SetColor(
        SkColor4f::FromColor(ass_sidebar_view_->SpaceGlass()
                                 ? SK_ColorTRANSPARENT
                                 : ass_sidebar_view_->EffectiveChromeColor()));
  }
#if BUILDFLAG(IS_MAC)
  if (ass_sidebar_view_ && GetWidget()) {
    ass_sidebar::SyncMainWindowCompositorOpacityMac(
        GetWidget()->GetNativeWindow(), !ass_sidebar_view_->SpaceGlass());
  }
#endif
  if (ass_library_view_) {
    ass_library_view_->RefreshPalette();
  }
  SyncAssWebContentsBackgrounds();
}""",
            ),
            (
                """  if (ass_library_view_) {
    ass_library_view_->RefreshPalette();
  }
}""",
                """  if (ass_chrome_backdrop_ && ass_sidebar_view_ &&
      ass_chrome_backdrop_->layer() &&
      ass_chrome_backdrop_->layer()->AsSolidColor()) {
    ass_chrome_backdrop_->layer()->AsSolidColor()->SetColor(
        SkColor4f::FromColor(ass_sidebar_view_->SpaceGlass()
                                 ? SK_ColorTRANSPARENT
                                 : ass_sidebar_view_->EffectiveChromeColor()));
  }
#if BUILDFLAG(IS_MAC)
  if (ass_sidebar_view_ && GetWidget()) {
    ass_sidebar::SyncMainWindowCompositorOpacityMac(
        GetWidget()->GetNativeWindow(), !ass_sidebar_view_->SpaceGlass());
  }
#endif
  if (ass_library_view_) {
    ass_library_view_->RefreshPalette();
  }
  SyncAssWebContentsBackgrounds();
}""",
            ),
        ],
    )
    patch_once(
        bv_cc,
        "void BrowserView::SyncAssWebContentsBackgrounds()",
        """  SyncAssWebContentsBackgrounds();
}""",
        """  SyncAssWebContentsBackgrounds();
}

void BrowserView::SyncAssWebContentsBackgrounds() {
  if (!multi_contents_view_) {
    return;
  }
  for (ContentsContainerView* container :
       multi_contents_view_->contents_container_views()) {
    if (container && container->contents_view()) {
      container->contents_view()->SyncAssBackgroundColor();
    }
  }
}""",
    )
    contents_wv_h = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "contents_web_view.h"
    )
    patch_once(
        contents_wv_h,
        "void SyncAssBackgroundColor()",
        """  // WebContentsCloseHandlerDelegate overrides:
  void CloneWebContentsLayer() override;
  void DestroyClonedLayer() override;""",
        """  void SyncAssBackgroundColor() {
    if (GetWidget()) {
      UpdateBackgroundColor();
    }
  }

  // WebContentsCloseHandlerDelegate overrides:
  void CloneWebContentsLayer() override;
  void DestroyClonedLayer() override;""",
    )
    contents_cv_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "contents_container_view.cc"
    )
    patch_once(
        contents_cv_cc,
        "layer->SetMasksToBounds(!corner_radii.IsEmpty()",
        """  contents_view_->SetBackgroundRadii(radii);
  contents_view_->holder()->SetNativeViewCornerRadii(radii);
  contents_scrim_view_->SetRoundedCorners(corner_radii);""",
        """  contents_view_->SetBackgroundRadii(radii);
  contents_view_->holder()->SetNativeViewCornerRadii(radii);
  if (auto* const layer = contents_view_->layer()) {
    layer->SetMasksToBounds(!corner_radii.IsEmpty() ||
                            !contents_clip_rect_.IsEmpty());
  }
  contents_scrim_view_->SetRoundedCorners(corner_radii);""",
    )
    patch_once(
        contents_cv_cc,
        "layer->SetMasksToBounds(!rounded_corner_radii_.IsEmpty()",
        """  if (auto* const layer = contents_view_->layer()) {
    if (layer->clip_rect() != contents_clip_rect_) {
      layer->SetClipRect(contents_clip_rect_);
      changed = true;
    }
  }""",
        """  if (auto* const layer = contents_view_->layer()) {
    layer->SetMasksToBounds(!rounded_corner_radii_.IsEmpty() ||
                            !contents_clip_rect_.IsEmpty());
    if (layer->clip_rect() != contents_clip_rect_) {
      layer->SetClipRect(contents_clip_rect_);
      changed = true;
    }
  }""",
    )

    # Upgrade BrowserViewTabbedLayoutImpl to Push Library + Zero-Reflow Chrome v6:
    # Library slides in from the sidebar edge and pushes `multi_contents_view`
    # at constant width (no overlay, no Blink reflow, 120 Hz Drawer <->
    # Full-width morph), while AssSidebarView mode springs push `multi_contents_view`
    # smoothly at 120 Hz without resizing the live webpage on every tick.
    _lib_layout_v6 = """  // Ass Chrome v6 (Zen Push + Zero-Reflow Springs): Library slides in from the
  // sidebar edge and pushes `multi_contents_view` at constant width, while
  // AssSidebarView mode springs push `multi_contents_view` cleanly at 120 Hz.
  const bool ass_library_active =
      IsParentedToAndVisible(views().ass_library_view, views().browser_view);
  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const gfx::Size ass_lib_min =
      ass_library_active ? views().ass_library_view->GetMinimumSize()
                         : gfx::Size();
  const bool ass_lib_retract_tuck =
      ass_library_active && ass_lib_min.height() == 1;
  const int ass_lib_tuck_px =
      ass_lib_retract_tuck ? std::clamp(ass_lib_min.width() - 100, -16, 16)
                           : 0;
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_width_mix =
      ass_library_active
          ? std::clamp(ass_lib_pref.width() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.05f)
          : 0.0f;
  const bool ass_library_is_drawer =
      ass_library_active && ass_lib_width_mix < 0.999f;
  const bool ass_library_hide_contents =
      ass_library_active && ass_lib_id == 2;

  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  int ass_sidebar_w = 0;
  int ass_bar_anim_h = 0;
  gfx::Rect ass_sidebar_base_bounds;
  if (IsParentedTo(views().ass_chrome_backdrop, views().browser_view)) {
    layout.AddChild(views().ass_chrome_backdrop, params.visual_client_area,
                    true);
  }
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const bool ass_sidebar_content_fs =
        views().ass_sidebar_view->GetID() == 3;
    const gfx::Size ass_pref =
        ass_sidebar_content_fs ? gfx::Size()
                               : views().ass_sidebar_view->GetPreferredSize();
    const gfx::Size ass_min =
        ass_sidebar_content_fs ? gfx::Size()
                               : views().ass_sidebar_view->GetMinimumSize();
    if (!ass_sidebar_content_fs && ass_pref.width() > 0 &&
        params.visual_client_area.width() > 56 + 180) {
      const int max_sidebar_w =
          std::max(56, params.visual_client_area.width() - 180);
      const bool anim_sidebar =
          (ass_min.height() == 1 || ass_min.height() == 2) &&
          ass_min.width() > 0;
      const int full_sidebar_w = std::min(
          anim_sidebar ? ass_min.width() : ass_pref.width(), max_sidebar_w);
      const int vis_sidebar_w =
          std::min(ass_pref.width(), max_sidebar_w + 14);
      ass_sidebar_active = true;
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      if (anim_sidebar) {
        ass_sidebar_w = vis_sidebar_w;
        const int ass_x =
            ass_sidebar_is_right
                ? params.visual_client_area.right() - vis_sidebar_w
                : params.visual_client_area.x() + vis_sidebar_w - full_sidebar_w;
        ass_sidebar_base_bounds = gfx::Rect(ass_x,
                                            params.visual_client_area.y(),
                                            full_sidebar_w,
                                            params.visual_client_area.height());
        params.InsetHorizontal(vis_sidebar_w, /*leading=*/!ass_sidebar_is_right);
      } else {
        ass_sidebar_w = full_sidebar_w;
        const int ass_x =
            ass_sidebar_is_right
                ? params.visual_client_area.right() - full_sidebar_w
                : params.visual_client_area.x();
        ass_sidebar_base_bounds = gfx::Rect(ass_x,
                                            params.visual_client_area.y(),
                                            full_sidebar_w,
                                            params.visual_client_area.height());
        // Always reserve sidebar_w so the webpage keeps its natural width;
        // Library pushes it horizontally via `ass_library_push_x` with zero reflow.
        params.InsetHorizontal(full_sidebar_w, /*leading=*/!ass_sidebar_is_right);
      }
      needs_exclusion = false;
    } else if (!ass_sidebar_content_fs && ass_pref.height() > 0 &&
               params.visual_client_area.height() > ass_pref.height() + 80) {
      const bool anim_bar =
          (ass_min.width() == 1 || ass_min.width() == 2) &&
          ass_min.height() > 0;
      const int full_bar_h = anim_bar ? ass_min.height() : ass_pref.height();
      const int vis_bar_h = ass_pref.height();
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      ass_bar_anim_h = vis_bar_h;
      if (anim_bar) {
        ass_sidebar_base_bounds = gfx::Rect(
            params.visual_client_area.x(),
            params.visual_client_area.y() + vis_bar_h - full_bar_h,
            params.visual_client_area.width(),
            full_bar_h);
      } else {
        ass_sidebar_base_bounds = gfx::Rect(params.visual_client_area.x(),
                                            params.visual_client_area.y(),
                                            params.visual_client_area.width(),
                                            full_bar_h);
      }
      // Continuously reserve visible bar height (sliding & resting) so the
      // webpage resizes in 1:1 lockstep with zero end-of-animation snap.
      params.SetTop(ass_sidebar_base_bounds.bottom());
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }

  int ass_library_push_x = 0;
  bool ass_library_hide_sidebar = false;
  if (IsParentedTo(views().ass_library_view, views().browser_view)) {
    gfx::Rect lib_bounds;
    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int drawer_w = std::min(384, std::max(280, client_w / 2));
      const int lib_w = static_cast<int>(
          std::lround(drawer_w + (client_w - drawer_w) * ass_lib_width_mix));
      if (ass_lib_retract_tuck) {
        const int lib_x =
            ass_sidebar_is_right
                ? browser_params.visual_client_area.right()
                : browser_params.visual_client_area.x() - lib_w;
        lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                               lib_w, browser_params.visual_client_area.height());
        ass_library_push_x = ass_lib_tuck_px;
        ass_library_hide_sidebar = false;
      } else {
        const int lib_vis = std::clamp(
            static_cast<int>(std::lround(lib_w * ass_lib_p)), 1,
            ass_library_is_drawer ? std::min(client_w, lib_w + 18) : client_w);
        const int lib_x =
            ass_sidebar_is_right
                ? browser_params.visual_client_area.right() - lib_vis
                : browser_params.visual_client_area.x() + lib_vis - lib_w;
        lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                               lib_w, browser_params.visual_client_area.height());

        const int base_inset = ass_chrome_is_top ? 0 : ass_sidebar_w;
        const int blend_span =
            (base_inset > 0)
                ? std::max(base_inset + 1,
                           std::min(drawer_w,
                                    static_cast<int>(std::lround(base_inset * 1.35f))))
                : 1;
        const float sidebar_rem_frac =
            (base_inset > 0)
                ? std::clamp(1.0f - static_cast<float>(lib_vis) /
                                        static_cast<float>(blend_span),
                             0.0f, 1.0f)
                : 0.0f;
        const int target_contents_inset =
            lib_vis + static_cast<int>(std::lround(base_inset * sidebar_rem_frac));
        ass_library_push_x = std::max(0, target_contents_inset - base_inset);
        ass_library_hide_sidebar =
            (ass_chrome_is_top ? ass_library_hide_contents
                               : sidebar_rem_frac <= 0.001f);
      }
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  if (ass_sidebar_active &&
      IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    gfx::Rect shifted_sidebar = ass_sidebar_base_bounds;
    if (ass_library_push_x != 0 &&
        (!ass_chrome_is_top || ass_library_push_x > 0)) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }
    // Keep full shifted bounds even when hidden so Top Bar WebUI never resizes
    // to 0x0 and never jitters tabs when returning from Library.
    layout.AddChild(views().ass_sidebar_view, shifted_sidebar,
                    !ass_library_hide_sidebar);
  }

  const bool ass_suppress_stock =
      IsParentedTo(views().ass_sidebar_view, views().browser_view) ||
      ass_library_active;"""
    _lib_layout_v5 = """  // Ass Library layout v5 (Zen Push): Library slides in from the sidebar edge
  // and physically pushes `multi_contents_view` (the live webpage) to the
  // opposite side at constant width (zero Blink reflow, zero overlay).
  const bool ass_library_active =
      IsParentedToAndVisible(views().ass_library_view, views().browser_view);
  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_width_mix =
      ass_library_active
          ? std::clamp(ass_lib_pref.width() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const bool ass_library_is_drawer =
      ass_library_active && ass_lib_width_mix < 0.999f;
  const bool ass_library_hide_contents =
      ass_library_active && ass_lib_id == 2;

  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  int ass_sidebar_w = 0;
  gfx::Rect ass_sidebar_base_bounds;
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const bool ass_sidebar_content_fs =
        views().ass_sidebar_view->GetID() == 3;
    const gfx::Size ass_pref =
        ass_sidebar_content_fs ? gfx::Size()
                               : views().ass_sidebar_view->GetPreferredSize();
    if (!ass_sidebar_content_fs && ass_pref.width() > 0 && params.visual_client_area.width() > 56 + 180) {
      const int clamped_sidebar_w = std::min(
          ass_pref.width(),
          std::max(56, params.visual_client_area.width() - 180));
      ass_sidebar_active = true;
      ass_sidebar_w = clamped_sidebar_w;
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - clamped_sidebar_w
                            : params.visual_client_area.x();
      ass_sidebar_base_bounds = gfx::Rect(ass_x,
                                          params.visual_client_area.y(),
                                          clamped_sidebar_w,
                                          params.visual_client_area.height());
      // Always reserve sidebar_w so the webpage keeps its natural width;
      // Library pushes it horizontally via `ass_library_push_x` with zero reflow.
      params.InsetHorizontal(clamped_sidebar_w, /*leading=*/!ass_sidebar_is_right);
      needs_exclusion = false;
    } else if (!ass_sidebar_content_fs && ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 80) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      ass_sidebar_base_bounds = gfx::Rect(params.visual_client_area.x(),
                                          params.visual_client_area.y(),
                                          params.visual_client_area.width(),
                                          ass_pref.height());
      // Always reserve the Top Bar height so opening/closing Library never
      // jumps the webpage vertically or reflows Top Bar tabs.
      params.SetTop(ass_sidebar_base_bounds.bottom());
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }

  int ass_library_push_x = 0;
  bool ass_library_hide_sidebar = false;
  if (IsParentedTo(views().ass_library_view, views().browser_view)) {
    gfx::Rect lib_bounds;
    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int drawer_w = std::min(384, std::max(280, client_w / 2));
      const int lib_w = static_cast<int>(
          std::lround(drawer_w + (client_w - drawer_w) * ass_lib_width_mix));
      const int lib_vis = std::clamp(
          static_cast<int>(std::lround(lib_w * ass_lib_p)), 1, lib_w);
      const int lib_x = ass_sidebar_is_right
                            ? browser_params.visual_client_area.right() - lib_vis
                            : browser_params.visual_client_area.x() + lib_vis - lib_w;
      lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                             lib_w, browser_params.visual_client_area.height());

      const int base_inset = ass_chrome_is_top ? 0 : ass_sidebar_w;
      const int blend_span =
          (base_inset > 0)
              ? std::max(base_inset + 1,
                         std::min(drawer_w,
                                  static_cast<int>(std::lround(base_inset * 1.35f))))
              : 1;
      const float sidebar_rem_frac =
          (base_inset > 0)
              ? std::clamp(1.0f - static_cast<float>(lib_vis) /
                                      static_cast<float>(blend_span),
                           0.0f, 1.0f)
              : 0.0f;
      const int target_contents_inset =
          lib_vis + static_cast<int>(std::lround(base_inset * sidebar_rem_frac));
      ass_library_push_x = std::max(0, target_contents_inset - base_inset);
      ass_library_hide_sidebar =
          (ass_chrome_is_top ? ass_library_hide_contents
                             : sidebar_rem_frac <= 0.001f);
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  if (ass_sidebar_active &&
      IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    gfx::Rect shifted_sidebar = ass_sidebar_base_bounds;
    if (ass_library_push_x > 0) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }
    // Keep full shifted bounds even when hidden so Top Bar WebUI never resizes
    // to 0x0 and never jitters tabs when returning from Library.
    layout.AddChild(views().ass_sidebar_view, shifted_sidebar,
                    !ass_library_hide_sidebar);
  }

  const bool ass_suppress_stock =
      IsParentedTo(views().ass_sidebar_view, views().browser_view) ||
      ass_library_active;"""
    _lib_layout_v4 = """  // Ass Library layout v4 (Zen Push): Library slides in from the sidebar edge
  // and physically pushes `multi_contents_view` (the live webpage) to the
  // opposite side at constant width (zero Blink reflow, zero overlay).
  const bool ass_library_active =
      IsParentedToAndVisible(views().ass_library_view, views().browser_view);
  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_width_mix =
      ass_library_active
          ? std::clamp(ass_lib_pref.width() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const bool ass_library_is_drawer =
      ass_library_active && ass_lib_width_mix < 0.999f;
  const bool ass_library_hide_contents =
      ass_library_active && ass_lib_id == 2;

  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  int ass_sidebar_w = 0;
  gfx::Rect ass_sidebar_base_bounds;
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > ass_pref.width() + 240) {
      ass_sidebar_active = true;
      ass_sidebar_w = ass_pref.width();
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - ass_pref.width()
                            : params.visual_client_area.x();
      ass_sidebar_base_bounds = gfx::Rect(ass_x,
                                          params.visual_client_area.y(),
                                          ass_pref.width(),
                                          params.visual_client_area.height());
      // Always reserve sidebar_w so the webpage keeps its natural width;
      // Library pushes it horizontally via `ass_library_push_x` with zero reflow.
      params.InsetHorizontal(ass_pref.width(), /*leading=*/!ass_sidebar_is_right);
      needs_exclusion = false;
    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 120) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      ass_sidebar_base_bounds = gfx::Rect(params.visual_client_area.x(),
                                          params.visual_client_area.y(),
                                          params.visual_client_area.width(),
                                          ass_pref.height());
      // Always reserve the Top Bar height so opening/closing Library never
      // jumps the webpage vertically or reflows Top Bar tabs.
      params.SetTop(ass_sidebar_base_bounds.bottom());
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }

  int ass_library_push_x = 0;
  bool ass_library_hide_sidebar = false;
  if (IsParentedTo(views().ass_library_view, views().browser_view)) {
    gfx::Rect lib_bounds;
    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int drawer_w = std::min(384, std::max(320, client_w / 2));
      const int lib_w = static_cast<int>(
          std::lround(drawer_w + (client_w - drawer_w) * ass_lib_width_mix));
      const int lib_vis = std::clamp(
          static_cast<int>(std::lround(lib_w * ass_lib_p)), 1, lib_w);
      const int lib_x = ass_sidebar_is_right
                            ? browser_params.visual_client_area.right() - lib_vis
                            : browser_params.visual_client_area.x() + lib_vis - lib_w;
      lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                             lib_w, browser_params.visual_client_area.height());

      const int base_inset = ass_chrome_is_top ? 0 : ass_sidebar_w;
      const int blend_span =
          (base_inset > 0)
              ? std::max(base_inset + 1,
                         std::min(drawer_w,
                                  static_cast<int>(std::lround(base_inset * 1.35f))))
              : 1;
      const float sidebar_rem_frac =
          (base_inset > 0)
              ? std::clamp(1.0f - static_cast<float>(lib_vis) /
                                      static_cast<float>(blend_span),
                           0.0f, 1.0f)
              : 0.0f;
      const int target_contents_inset =
          lib_vis + static_cast<int>(std::lround(base_inset * sidebar_rem_frac));
      ass_library_push_x = std::max(0, target_contents_inset - base_inset);
      ass_library_hide_sidebar =
          (ass_chrome_is_top ? ass_library_hide_contents
                             : sidebar_rem_frac <= 0.001f);
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  if (ass_sidebar_active &&
      IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    gfx::Rect shifted_sidebar = ass_sidebar_base_bounds;
    if (ass_library_push_x > 0) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }
    // Keep full shifted bounds even when hidden so Top Bar WebUI never resizes
    // to 0x0 and never jitters tabs when returning from Library.
    layout.AddChild(views().ass_sidebar_view, shifted_sidebar,
                    !ass_library_hide_sidebar);
  }

  const bool ass_suppress_stock = ass_sidebar_active || ass_library_active;"""
    _lib_layout_v3 = """  // Ass Library layout v3: supports 120 Hz x-sliding 384px Drawer (live
  // webpage visible on right) and edge-to-edge Full-width Spaces board without
  // ui::Layer transforms (which NativeViewHostMac ignores/clips).
  const bool ass_library_active =
      IsParentedToAndVisible(views().ass_library_view, views().browser_view);
  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const bool ass_library_is_drawer =
      ass_library_active && ass_lib_pref.width() > 0;
  const bool ass_library_hide_contents =
      ass_library_active && ass_lib_id == 2;
  const bool ass_library_hide_sidebar =
      ass_library_active && ass_lib_p >= 0.999f;

  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  int ass_sidebar_w = 0;
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > ass_pref.width() + 240) {
      ass_sidebar_active = true;
      ass_sidebar_w = ass_pref.width();
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - ass_pref.width()
                            : params.visual_client_area.x();
      gfx::Rect ass_bounds(ass_x,
                           params.visual_client_area.y(),
                           ass_pref.width(),
                           params.visual_client_area.height());
      layout.AddChild(views().ass_sidebar_view,
                      ass_library_hide_sidebar ? gfx::Rect() : ass_bounds,
                      !ass_library_hide_sidebar);
      if (!ass_library_active) {
        params.InsetHorizontal(ass_pref.width(), /*leading=*/!ass_sidebar_is_right);
      }
      needs_exclusion = false;
    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 120) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      gfx::Rect ass_bounds(params.visual_client_area.x(),
                           params.visual_client_area.y(),
                           params.visual_client_area.width(),
                           ass_pref.height());
      layout.AddChild(views().ass_sidebar_view,
                      ass_library_hide_sidebar ? gfx::Rect() : ass_bounds,
                      !ass_library_hide_sidebar);
      if (!ass_library_active) {
        params.SetTop(ass_bounds.bottom());
      }
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }

  if (IsParentedTo(views().ass_library_view, views().browser_view)) {
    gfx::Rect lib_bounds;
    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int lib_w = ass_library_is_drawer
                            ? std::min(ass_lib_pref.width(),
                                       std::max(320, client_w / 2))
                            : client_w;
      const int base_x = ass_sidebar_is_right
                             ? browser_params.visual_client_area.right() - lib_w
                             : browser_params.visual_client_area.x();
      const int max_slide = std::max(0, lib_w - 1);
      const int slide_mag = std::min(
          max_slide,
          static_cast<int>(std::lround(lib_w * (1.0f - ass_lib_p))));
      const int lib_x =
          ass_sidebar_is_right ? base_x + slide_mag : base_x - slide_mag;
      lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                             lib_w, browser_params.visual_client_area.height());
      if (ass_library_is_drawer) {
        // Keep the live webpage width stable while sliding (zero 120 Hz Blink
        // reflows); snap cleanly to `lib_w` once settled open.
        const int effective_inset =
            (ass_lib_p >= 0.999f) ? lib_w : ass_sidebar_w;
        params.InsetHorizontal(std::max(0, effective_inset),
                               /*leading=*/!ass_sidebar_is_right);
      } else if (!ass_library_hide_contents && ass_sidebar_w > 0) {
        params.InsetHorizontal(ass_sidebar_w, /*leading=*/!ass_sidebar_is_right);
      }
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  const bool ass_suppress_stock = ass_sidebar_active || ass_library_active;"""
    _lib_layout_v2 = """  // Ass Library layout v2: supports animated 384px Drawer (live webpage visible
  // on right) and edge-to-edge Full-width Spaces board.
  const bool ass_library_active =
      IsParentedToAndVisible(views().ass_library_view, views().browser_view);
  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const bool ass_library_is_drawer =
      ass_library_active && ass_lib_pref.width() > 0;
  const bool ass_library_hide_contents =
      ass_library_active && ass_lib_id == 2;
  const bool ass_library_hide_sidebar =
      ass_library_active && ass_lib_p >= 0.999f;

  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  int ass_sidebar_w = 0;
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > ass_pref.width() + 240) {
      ass_sidebar_active = true;
      ass_sidebar_w = ass_pref.width();
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - ass_pref.width()
                            : params.visual_client_area.x();
      gfx::Rect ass_bounds(ass_x,
                           params.visual_client_area.y(),
                           ass_pref.width(),
                           params.visual_client_area.height());
      layout.AddChild(views().ass_sidebar_view,
                      ass_library_hide_sidebar ? gfx::Rect() : ass_bounds,
                      !ass_library_hide_sidebar);
      if (!ass_library_active) {
        params.InsetHorizontal(ass_pref.width(), /*leading=*/!ass_sidebar_is_right);
      }
      needs_exclusion = false;
    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 120) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      gfx::Rect ass_bounds(params.visual_client_area.x(),
                           params.visual_client_area.y(),
                           params.visual_client_area.width(),
                           ass_pref.height());
      layout.AddChild(views().ass_sidebar_view,
                      ass_library_hide_sidebar ? gfx::Rect() : ass_bounds,
                      !ass_library_hide_sidebar);
      if (!ass_library_active) {
        params.SetTop(ass_bounds.bottom());
      }
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }

  if (IsParentedTo(views().ass_library_view, views().browser_view)) {
    gfx::Rect lib_bounds;
    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int lib_w = ass_library_is_drawer
                            ? std::min(ass_lib_pref.width(),
                                       std::max(320, client_w / 2))
                            : client_w;
      const int lib_x = ass_sidebar_is_right
                            ? browser_params.visual_client_area.right() - lib_w
                            : browser_params.visual_client_area.x();
      lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                             lib_w, browser_params.visual_client_area.height());
      if (ass_library_is_drawer) {
        // Keep the live webpage width stable while sliding (zero 120 Hz Blink
        // reflows); snap cleanly to `lib_w` once settled open.
        const int effective_inset =
            (ass_lib_p >= 0.999f) ? lib_w : ass_sidebar_w;
        params.InsetHorizontal(std::max(0, effective_inset),
                               /*leading=*/!ass_sidebar_is_right);
      } else if (!ass_library_hide_contents && ass_sidebar_w > 0) {
        params.InsetHorizontal(ass_sidebar_w, /*leading=*/!ass_sidebar_is_right);
      }
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  const bool ass_suppress_stock = ass_sidebar_active || ass_library_active;"""
    _lib_layout_v1 = """  const bool ass_library_active =
      IsParentedToAndVisible(views().ass_library_view, views().browser_view);
  if (IsParentedTo(views().ass_library_view, views().browser_view)) {
    layout.AddChild(views().ass_library_view,
                    ass_library_active ? browser_params.visual_client_area
                                       : gfx::Rect(),
                    ass_library_active);
    if (ass_library_active) {
      needs_exclusion = false;
    }
  }

  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  if (!ass_library_active &&
      IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > ass_pref.width() + 240) {
      ass_sidebar_active = true;
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - ass_pref.width()
                            : params.visual_client_area.x();
      gfx::Rect ass_bounds(ass_x,
                           params.visual_client_area.y(),
                           ass_pref.width(),
                           params.visual_client_area.height());
      layout.AddChild(views().ass_sidebar_view, ass_bounds, true);
      params.InsetHorizontal(ass_pref.width(), /*leading=*/!ass_sidebar_is_right);
      needs_exclusion = false;
    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 120) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      gfx::Rect ass_bounds(params.visual_client_area.x(),
                           params.visual_client_area.y(),
                           params.visual_client_area.width(),
                           ass_pref.height());
      layout.AddChild(views().ass_sidebar_view, ass_bounds, true);
      params.SetTop(ass_bounds.bottom());
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  } else if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    // ass_library_hide_sidebar
    layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
  }

  const bool ass_suppress_stock = ass_sidebar_active || ass_library_active;"""
    _lib_layout_fresh = """  bool ass_sidebar_active = false;
  bool ass_chrome_is_top = false;
  bool ass_sidebar_is_right = false;
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > ass_pref.width() + 240) {
      ass_sidebar_active = true;
      ass_sidebar_is_right = views().ass_sidebar_view->GetID() == 2;
      const int ass_x = ass_sidebar_is_right
                            ? params.visual_client_area.right() - ass_pref.width()
                            : params.visual_client_area.x();
      gfx::Rect ass_bounds(ass_x,
                           params.visual_client_area.y(),
                           ass_pref.width(),
                           params.visual_client_area.height());
      layout.AddChild(views().ass_sidebar_view, ass_bounds, true);
      params.InsetHorizontal(ass_pref.width(), /*leading=*/!ass_sidebar_is_right);
      needs_exclusion = false;
    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 120) {
      ass_sidebar_active = true;
      ass_chrome_is_top = true;
      gfx::Rect ass_bounds(params.visual_client_area.x(),
                           params.visual_client_area.y(),
                           params.visual_client_area.width(),
                           ass_pref.height());
      layout.AddChild(views().ass_sidebar_view, ass_bounds, true);
      params.SetTop(ass_bounds.bottom());
      needs_exclusion = false;
    } else {
      layout.AddChild(views().ass_sidebar_view, gfx::Rect(), false);
    }
  }"""
    _lib_layout_v5_patched = _lib_layout_v5.replace(
        "  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {",
        """  if (IsParentedTo(views().ass_chrome_backdrop, views().browser_view)) {
    layout.AddChild(views().ass_chrome_backdrop, params.visual_client_area,
                    true);
  }
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {""",
        1,
    )
    _tl_txt = read_text(tabbed_layout_cc)
    if "// Ass Chrome v6 (Zen Push + Zero-Reflow Springs):" not in _tl_txt:
        if _lib_layout_v5_patched in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_v5_patched, _lib_layout_v6, 1)
        elif _lib_layout_v5 in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_v5, _lib_layout_v6, 1)
        elif _lib_layout_v4 in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_v4, _lib_layout_v6, 1)
        elif _lib_layout_v3 in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_v3, _lib_layout_v6, 1)
        elif _lib_layout_v2 in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_v2, _lib_layout_v6, 1)
        elif _lib_layout_v1 in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_v1, _lib_layout_v6, 1)
        elif _lib_layout_fresh in _tl_txt:
            _tl_txt = _tl_txt.replace(_lib_layout_fresh, _lib_layout_v6, 1)
        else:
            raise RuntimeError(f"Cannot locate ass sidebar/library layout block in {tabbed_layout_cc}")
        if "#include <cmath>" not in _tl_txt:
            _tl_txt = "#include <cmath>\n" + _tl_txt
        write_text(tabbed_layout_cc, _tl_txt)
    # Upgrade existing v5 layout in-place so Top Bar Library never resizes the
    # webpage height or collapses Top Bar WebUI to 0x0 (zero tab jitter).
    if "// Continuously reserve visible bar height" not in read_text(tabbed_layout_cc):
        patch_once(
            tabbed_layout_cc,
            "// Always reserve the Top Bar height so opening/closing Library never",
            """      if (!ass_library_active) {
        params.SetTop(ass_sidebar_base_bounds.bottom());
      }""",
            """      // Always reserve the Top Bar height so opening/closing Library never
      // jumps the webpage vertically or reflows Top Bar tabs.
      params.SetTop(ass_sidebar_base_bounds.bottom());""",
        )
    patch_once(
        tabbed_layout_cc,
        "// Keep full shifted bounds even when hidden so Top Bar WebUI never resizes",
        """      ass_library_hide_sidebar =
          (ass_chrome_is_top ? ass_lib_p >= 0.999f : sidebar_rem_frac <= 0.001f);
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  if (ass_sidebar_active &&
      IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    gfx::Rect shifted_sidebar = ass_sidebar_base_bounds;
    if (!ass_chrome_is_top && ass_library_push_x > 0) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }
    layout.AddChild(views().ass_sidebar_view,
                    ass_library_hide_sidebar ? gfx::Rect() : shifted_sidebar,
                    !ass_library_hide_sidebar);
  }""",
        """      ass_library_hide_sidebar =
          (ass_chrome_is_top ? ass_library_hide_contents
                             : sidebar_rem_frac <= 0.001f);
      needs_exclusion = false;
    }
    layout.AddChild(views().ass_library_view, lib_bounds, ass_library_active);
  }

  if (ass_sidebar_active &&
      IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    gfx::Rect shifted_sidebar = ass_sidebar_base_bounds;
    if (ass_library_push_x > 0) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }
    // Keep full shifted bounds even when hidden so Top Bar WebUI never resizes
    // to 0x0 and never jitters tabs when returning from Library.
    layout.AddChild(views().ass_sidebar_view, shifted_sidebar,
                    !ass_library_hide_sidebar);
  }""",
    )
    patch_once(
        tabbed_layout_cc,
        "IsParentedTo(views().ass_chrome_backdrop, views().browser_view)",
        """  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const bool ass_sidebar_content_fs =""",
        """  if (IsParentedTo(views().ass_chrome_backdrop, views().browser_view)) {
    layout.AddChild(views().ass_chrome_backdrop, params.visual_client_area,
                    true);
  }
  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const bool ass_sidebar_content_fs =""",
    )
    patch_once(
        tabbed_layout_cc,
        "const bool ass_sidebar_content_fs =",
        """  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const gfx::Size ass_pref = views().ass_sidebar_view->GetPreferredSize();
    if (ass_pref.width() > 0 && params.visual_client_area.width() > 56 + 180) {""",
        """  if (IsParentedTo(views().ass_sidebar_view, views().browser_view)) {
    const bool ass_sidebar_content_fs =
        views().ass_sidebar_view->GetID() == 3;
    const gfx::Size ass_pref =
        ass_sidebar_content_fs ? gfx::Size()
                               : views().ass_sidebar_view->GetPreferredSize();
    if (!ass_sidebar_content_fs && ass_pref.width() > 0 && params.visual_client_area.width() > 56 + 180) {""",
    )
    patch_once(
        tabbed_layout_cc,
        "!ass_sidebar_content_fs && ass_pref.height() > 0",
        """    } else if (ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 80) {""",
        """    } else if (!ass_sidebar_content_fs && ass_pref.height() > 0 && params.visual_client_area.height() > ass_pref.height() + 80) {""",
    )
    patch_once(
        tabbed_layout_cc,
        "!ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kHorizontal",
        """    if (!ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal) {""",
        """    if (!ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kHorizontal) {""",
    )
    patch_once(
        tabbed_layout_cc,
        "!ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kHorizontal);",
        """    layout.AddChild(views().horizontal_tab_strip_region_view, tabstrip_bounds,
                    !ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal);""",
        """    layout.AddChild(views().horizontal_tab_strip_region_view, tabstrip_bounds,
                    !ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kHorizontal);""",
    )
    patch_once(
        tabbed_layout_cc,
        "if (ass_suppress_stock && IsParentedTo(views().top_container",
        "  if (ass_sidebar_active && IsParentedTo(views().top_container, views().browser_view)) {",
        "  if (ass_suppress_stock && IsParentedTo(views().top_container, views().browser_view)) {",
    )
    patch_once(
        tabbed_layout_cc,
        "if (!ass_suppress_stock && !horizontal_layout.force_top_container_to_top",
        "  if (!ass_sidebar_active && !horizontal_layout.force_top_container_to_top &&",
        "  if (!ass_suppress_stock && !horizontal_layout.force_top_container_to_top &&",
    )
    patch_once(
        tabbed_layout_cc,
        "ass_suppress_stock ? false : separator_info.multi_contents_separator",
        "      ass_sidebar_active ? false : separator_info.multi_contents_separator);",
        "      ass_suppress_stock ? false : separator_info.multi_contents_separator);",
    )
    patch_variants(
        tabbed_layout_cc,
        "CHECK(IsParentedTo(views().multi_contents_view, views().browser_view));",
        [
            (
                """  CHECK(ass_library_active ||
        IsParentedToAndVisible(views().multi_contents_view,
                               views().browser_view));""",
                """  CHECK(IsParentedTo(views().multi_contents_view, views().browser_view));""",
            ),
            (
                """  CHECK(IsParentedToAndVisible(views().multi_contents_view,
                               views().browser_view));""",
                """  CHECK(IsParentedTo(views().multi_contents_view, views().browser_view));""",
            ),
        ],
    )
    _tl_txt = read_text(tabbed_layout_cc)
    _old_mc_inset = """  if (ass_sidebar_active && !is_fullscreen(layout_data_->window_state)) {
    ass_contents_bounds.Inset(
        ass_chrome_is_top
            ? gfx::Insets::TLBR(0, 8, 8, 8)
            : (ass_sidebar_is_right ? gfx::Insets::TLBR(38, 8, 8, 0)
                                    : gfx::Insets::TLBR(8, 0, 8, 8)));
  }
  auto& contents_layout = layout.AddChild(
      views().multi_contents_view, ass_contents_bounds, !ass_library_active);"""
    _old_mc_fresh = """  if (ass_sidebar_active && !is_fullscreen(layout_data_->window_state)) {
    ass_contents_bounds.Inset(
        ass_chrome_is_top
            ? gfx::Insets::TLBR(0, 8, 8, 8)
            : (ass_sidebar_is_right ? gfx::Insets::TLBR(38, 8, 8, 0)
                                    : gfx::Insets::TLBR(8, 0, 8, 8)));
  }
  auto& contents_layout =
      layout.AddChild(views().multi_contents_view, ass_contents_bounds);"""
    _old_mc_v3 = """  if ((ass_sidebar_active || ass_library_is_drawer) &&
      !is_fullscreen(layout_data_->window_state)) {
    ass_contents_bounds.Inset(
        (ass_chrome_is_top && !ass_library_is_drawer)
            ? gfx::Insets::TLBR(0, 8, 8, 8)
            : (ass_sidebar_is_right ? gfx::Insets::TLBR(38, 8, 8, 0)
                                    : gfx::Insets::TLBR(8, 0, 8, 8)));
  }
  auto& contents_layout = layout.AddChild(
      views().multi_contents_view, ass_contents_bounds, !ass_library_hide_contents);"""
    _old_mc_v4 = """  if ((ass_sidebar_active || ass_library_is_drawer) &&
      !is_fullscreen(layout_data_->window_state)) {
    ass_contents_bounds.Inset(
        (ass_chrome_is_top && !ass_library_is_drawer)
            ? gfx::Insets::TLBR(0, 8, 8, 8)
            : (ass_sidebar_is_right ? gfx::Insets::TLBR(38, 8, 8, 0)
                                    : gfx::Insets::TLBR(8, 0, 8, 8)));
  }
  if (ass_library_push_x > 0 && !ass_library_hide_contents) {
    ass_contents_bounds.Offset(
        ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
  }
  auto& contents_layout = layout.AddChild(
      views().multi_contents_view, ass_contents_bounds, !ass_library_hide_contents);"""
    _old_mc_v5 = """  const bool ass_content_fs =
      views().ass_sidebar_view && views().ass_sidebar_view->GetID() == 3;
  if ((ass_sidebar_active || ass_library_is_drawer) && !ass_content_fs) {
    const bool ass_win_fs = is_fullscreen(layout_data_->window_state);
    ass_contents_bounds.Inset(
        (ass_chrome_is_top && !ass_library_is_drawer)
            ? gfx::Insets::TLBR(0, 8, 8, 8)
            : (ass_sidebar_is_right
                   ? gfx::Insets::TLBR(ass_win_fs ? 8 : 38, 8, 8, 0)
                   : gfx::Insets::TLBR(8, 0, 8, 8)));
  }
  if (ass_library_push_x > 0 && !ass_library_hide_contents) {
    ass_contents_bounds.Offset(
        ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
  }
  auto& contents_layout = layout.AddChild(
      views().multi_contents_view, ass_contents_bounds, !ass_library_hide_contents);"""
    _old_mc_v6 = """  const bool ass_content_fs =
      views().ass_sidebar_view && views().ass_sidebar_view->GetID() == 3;
  if ((ass_sidebar_active || ass_library_is_drawer) && !ass_content_fs) {
    const bool ass_win_fs = is_fullscreen(layout_data_->window_state);
    if (ass_mode_animating && !ass_library_active) {
      const int top_gap =
          (ass_sidebar_is_right && !ass_win_fs && ass_sidebar_anim_w > 0)
              ? 38
              : 8;
      ass_contents_bounds.Inset(gfx::Insets::TLBR(top_gap, 8, 8, 8));
      if (ass_sidebar_anim_w > 0) {
        const int push = std::max(0, ass_sidebar_anim_w - 8);
        ass_contents_bounds.Offset(ass_sidebar_is_right ? -push : push, 0);
      } else if (ass_bar_anim_h > 0) {
        const int push = std::max(0, ass_bar_anim_h - 8);
        ass_contents_bounds.Offset(0, push);
      }
    } else {
      ass_contents_bounds.Inset(
          (ass_chrome_is_top && !ass_library_is_drawer)
              ? gfx::Insets::TLBR(0, 8, 8, 8)
              : (ass_sidebar_is_right
                     ? gfx::Insets::TLBR(ass_win_fs ? 8 : 38, 8, 8, 0)
                     : gfx::Insets::TLBR(8, 0, 8, 8)));
    }
  }
  if (ass_library_push_x != 0 && !ass_library_hide_contents) {
    ass_contents_bounds.Offset(
        ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
  }
  auto& contents_layout = layout.AddChild(
      views().multi_contents_view, ass_contents_bounds, !ass_library_hide_contents);"""
    _new_mc = """  const bool ass_content_fs =
      views().ass_sidebar_view && views().ass_sidebar_view->GetID() == 3;
  if ((ass_sidebar_active || ass_library_is_drawer) && !ass_content_fs) {
    const bool ass_win_fs = is_fullscreen(layout_data_->window_state);
    const int ass_sidebar_lead_gap =
        ass_sidebar_active ? std::max(0, 8 - ass_sidebar_w) : 0;
    const int ass_bar_top_gap =
        ass_chrome_is_top ? std::max(0, 8 - ass_bar_anim_h) : 0;
    ass_contents_bounds.Inset(
        (ass_chrome_is_top && !ass_library_is_drawer)
            ? gfx::Insets::TLBR(ass_bar_top_gap, 8, 8, 8)
            : (ass_sidebar_is_right
                   ? gfx::Insets::TLBR(ass_win_fs ? 8 : 38, 8, 8,
                                       ass_sidebar_lead_gap)
                   : gfx::Insets::TLBR(8, ass_sidebar_lead_gap, 8, 8)));
  }
  if (ass_library_push_x != 0 && !ass_library_hide_contents) {
    ass_contents_bounds.Offset(
        ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
  }
  auto& contents_layout = layout.AddChild(
      views().multi_contents_view, ass_contents_bounds, !ass_library_hide_contents);"""
    if "const int ass_sidebar_lead_gap =" not in _tl_txt:
        if _old_mc_v6 in _tl_txt:
            _tl_txt = _tl_txt.replace(_old_mc_v6, _new_mc, 1)
        elif _old_mc_v5 in _tl_txt:
            _tl_txt = _tl_txt.replace(_old_mc_v5, _new_mc, 1)
        elif _old_mc_v4 in _tl_txt:
            _tl_txt = _tl_txt.replace(_old_mc_v4, _new_mc, 1)
        elif _old_mc_v3 in _tl_txt:
            _tl_txt = _tl_txt.replace(_old_mc_v3, _new_mc, 1)
        elif _old_mc_inset in _tl_txt:
            _tl_txt = _tl_txt.replace(_old_mc_inset, _new_mc, 1)
        elif _old_mc_fresh in _tl_txt:
            _tl_txt = _tl_txt.replace(_old_mc_fresh, _new_mc, 1)
        else:
            raise RuntimeError(f"Cannot locate ass multi_contents_view block in {tabbed_layout_cc}")
        write_text(tabbed_layout_cc, _tl_txt)
    patch_once(
        tabbed_layout_cc,
        "params.InsetHorizontal(vis_sidebar_w,",
        """      if (anim_sidebar) {
        ass_mode_animating = true;
        ass_sidebar_anim_w = vis_sidebar_w;
        ass_sidebar_w = vis_sidebar_w;
        const int ass_x =
            ass_sidebar_is_right
                ? params.visual_client_area.right() - vis_sidebar_w
                : params.visual_client_area.x() + vis_sidebar_w - full_sidebar_w;
        ass_sidebar_base_bounds = gfx::Rect(ass_x,
                                            params.visual_client_area.y(),
                                            full_sidebar_w,
                                            params.visual_client_area.height());
      } else {""",
        """      if (anim_sidebar) {
        ass_sidebar_w = vis_sidebar_w;
        const int ass_x =
            ass_sidebar_is_right
                ? params.visual_client_area.right() - vis_sidebar_w
                : params.visual_client_area.x() + vis_sidebar_w - full_sidebar_w;
        ass_sidebar_base_bounds = gfx::Rect(ass_x,
                                            params.visual_client_area.y(),
                                            full_sidebar_w,
                                            params.visual_client_area.height());
        params.InsetHorizontal(vis_sidebar_w, /*leading=*/!ass_sidebar_is_right);
      } else {""",
    )
    patch_once(
        tabbed_layout_cc,
        "// Continuously reserve visible bar height",
        """      ass_chrome_is_top = true;
      if (anim_bar) {
        ass_mode_animating = true;
        ass_bar_anim_h = vis_bar_h;
        ass_sidebar_base_bounds = gfx::Rect(
            params.visual_client_area.x(),
            params.visual_client_area.y() + vis_bar_h - full_bar_h,
            params.visual_client_area.width(),
            full_bar_h);
      } else {
        ass_sidebar_base_bounds = gfx::Rect(params.visual_client_area.x(),
                                            params.visual_client_area.y(),
                                            params.visual_client_area.width(),
                                            full_bar_h);
        // Always reserve the Top Bar height so opening/closing Library never
        // jumps the webpage vertically or reflows Top Bar tabs.
        params.SetTop(ass_sidebar_base_bounds.bottom());
      }""",
        """      ass_chrome_is_top = true;
      ass_bar_anim_h = vis_bar_h;
      if (anim_bar) {
        ass_sidebar_base_bounds = gfx::Rect(
            params.visual_client_area.x(),
            params.visual_client_area.y() + vis_bar_h - full_bar_h,
            params.visual_client_area.width(),
            full_bar_h);
      } else {
        ass_sidebar_base_bounds = gfx::Rect(params.visual_client_area.x(),
                                            params.visual_client_area.y(),
                                            params.visual_client_area.width(),
                                            full_bar_h);
      }
      // Continuously reserve visible bar height (sliding & resting) so the
      // webpage resizes in 1:1 lockstep with zero end-of-animation snap.
      params.SetTop(ass_sidebar_base_bounds.bottom());""",
    )
    # Strip legacy unused animation locals left on trees patched prior to continuous bounds.
    _tl_clean = read_text(tabbed_layout_cc)
    _tl_cleaned = (
        _tl_clean.replace("  bool ass_mode_animating = false;\n", "")
        .replace("  int ass_sidebar_anim_w = 0;\n", "")
        .replace("        ass_mode_animating = true;\n", "")
        .replace("        ass_sidebar_anim_w = vis_sidebar_w;\n", "")
    )
    if _tl_cleaned != _tl_clean:
        write_text(tabbed_layout_cc, _tl_cleaned)
    patch_once(
        tabbed_layout_cc,
        "const bool ass_lib_retract_tuck =",
        """  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_width_mix =
      ass_library_active
          ? std::clamp(ass_lib_pref.width() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.04f)
          : 0.0f;""",
        """  const gfx::Size ass_lib_pref =
      ass_library_active ? views().ass_library_view->GetPreferredSize()
                         : gfx::Size();
  const gfx::Size ass_lib_min =
      ass_library_active ? views().ass_library_view->GetMinimumSize()
                         : gfx::Size();
  const bool ass_lib_retract_tuck =
      ass_library_active && ass_lib_min.height() == 1;
  const int ass_lib_tuck_px =
      ass_lib_retract_tuck ? std::clamp(ass_lib_min.width() - 100, -16, 16)
                           : 0;
  const int ass_lib_id =
      ass_library_active ? views().ass_library_view->GetID() : 0;
  const float ass_lib_width_mix =
      ass_library_active
          ? std::clamp(ass_lib_pref.width() / 1000.0f, 0.0f, 1.0f)
          : 0.0f;
  const float ass_lib_p =
      ass_library_active
          ? std::clamp(ass_lib_pref.height() / 1000.0f, 0.0f, 1.05f)
          : 0.0f;""",
    )
    patch_once(
        tabbed_layout_cc,
        "if (ass_lib_retract_tuck) {",
        """    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int drawer_w = std::min(384, std::max(280, client_w / 2));
      const int lib_w = static_cast<int>(
          std::lround(drawer_w + (client_w - drawer_w) * ass_lib_width_mix));
      const int lib_vis = std::clamp(
          static_cast<int>(std::lround(lib_w * ass_lib_p)), 1,
          ass_library_is_drawer ? std::min(client_w, lib_w + 14) : client_w);
      const int lib_x = ass_sidebar_is_right
                            ? browser_params.visual_client_area.right() - lib_vis
                            : browser_params.visual_client_area.x() + lib_vis - lib_w;
      lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                             lib_w, browser_params.visual_client_area.height());

      const int base_inset = ass_chrome_is_top ? 0 : ass_sidebar_w;
      const int blend_span =
          (base_inset > 0)
              ? std::max(base_inset + 1,
                         std::min(drawer_w,
                                  static_cast<int>(std::lround(base_inset * 1.35f))))
              : 1;
      const float sidebar_rem_frac =
          (base_inset > 0)
              ? std::clamp(1.0f - static_cast<float>(lib_vis) /
                                      static_cast<float>(blend_span),
                           0.0f, 1.0f)
              : 0.0f;
      const int target_contents_inset =
          lib_vis + static_cast<int>(std::lround(base_inset * sidebar_rem_frac));
      ass_library_push_x = std::max(0, target_contents_inset - base_inset);
      ass_library_hide_sidebar =
          (ass_chrome_is_top ? ass_library_hide_contents
                             : sidebar_rem_frac <= 0.001f);
      needs_exclusion = false;
    }""",
        """    if (ass_library_active) {
      const int client_w = browser_params.visual_client_area.width();
      const int drawer_w = std::min(384, std::max(280, client_w / 2));
      const int lib_w = static_cast<int>(
          std::lround(drawer_w + (client_w - drawer_w) * ass_lib_width_mix));
      if (ass_lib_retract_tuck) {
        const int lib_x =
            ass_sidebar_is_right
                ? browser_params.visual_client_area.right()
                : browser_params.visual_client_area.x() - lib_w;
        lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                               lib_w, browser_params.visual_client_area.height());
        ass_library_push_x = ass_lib_tuck_px;
        ass_library_hide_sidebar = false;
      } else {
        const int lib_vis = std::clamp(
            static_cast<int>(std::lround(lib_w * ass_lib_p)), 1,
            ass_library_is_drawer ? std::min(client_w, lib_w + 18) : client_w);
        const int lib_x =
            ass_sidebar_is_right
                ? browser_params.visual_client_area.right() - lib_vis
                : browser_params.visual_client_area.x() + lib_vis - lib_w;
        lib_bounds = gfx::Rect(lib_x, browser_params.visual_client_area.y(),
                               lib_w, browser_params.visual_client_area.height());

        const int base_inset = ass_chrome_is_top ? 0 : ass_sidebar_w;
        const int blend_span =
            (base_inset > 0)
                ? std::max(base_inset + 1,
                           std::min(drawer_w,
                                    static_cast<int>(std::lround(base_inset * 1.35f))))
                : 1;
        const float sidebar_rem_frac =
            (base_inset > 0)
                ? std::clamp(1.0f - static_cast<float>(lib_vis) /
                                        static_cast<float>(blend_span),
                             0.0f, 1.0f)
                : 0.0f;
        const int target_contents_inset =
            lib_vis + static_cast<int>(std::lround(base_inset * sidebar_rem_frac));
        ass_library_push_x = std::max(0, target_contents_inset - base_inset);
        ass_library_hide_sidebar =
            (ass_chrome_is_top ? ass_library_hide_contents
                               : sidebar_rem_frac <= 0.001f);
      }
      needs_exclusion = false;
    }""",
    )
    patch_once(
        tabbed_layout_cc,
        "(!ass_chrome_is_top || ass_library_push_x > 0)",
        """    if (ass_library_push_x > 0) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }""",
        """    if (ass_library_push_x != 0 &&
        (!ass_chrome_is_top || ass_library_push_x > 0)) {
      shifted_sidebar.Offset(
          ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
    }""",
    )
    patch_once(
        tabbed_layout_cc,
        "if (ass_library_push_x != 0 && !ass_library_hide_contents)",
        """  if (ass_library_push_x > 0 && !ass_library_hide_contents) {
    ass_contents_bounds.Offset(
        ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
  }""",
        """  if (ass_library_push_x != 0 && !ass_library_hide_contents) {
    ass_contents_bounds.Offset(
        ass_sidebar_is_right ? -ass_library_push_x : ass_library_push_x, 0);
  }""",
    )
    patch_once(
        tabbed_layout_cc,
        """  if (IsParentedTo(views().horizontal_tab_strip_region_view,
                   views().top_container)) {
    gfx::Rect tabstrip_bounds;
    if (layout_data_->tab_strip_type == TabStripType::kHorizontal) {""",
        """  if (IsParentedTo(views().horizontal_tab_strip_region_view,
                   views().top_container)) {
    gfx::Rect tabstrip_bounds;
    if (!ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal) {
      const int leading_margin = GetHorizontalTabStripLeadingMargin(params);
      tabstrip_bounds = GetBoundsWithExclusion(
          params, views().horizontal_tab_strip_region_view, leading_margin);
      params.SetTop(tabstrip_bounds.bottom() -
                    GetLayoutConstant(LayoutConstant::kTabstripToolbarOverlap));
      needs_exclusion = false;
    }
    layout.AddChild(views().horizontal_tab_strip_region_view, tabstrip_bounds,
                    !ass_sidebar_active && layout_data_->tab_strip_type == TabStripType::kHorizontal);""",
        """  if (IsParentedTo(views().horizontal_tab_strip_region_view,
                   views().top_container)) {
    gfx::Rect tabstrip_bounds;
    if (layout_data_->tab_strip_type == TabStripType::kHorizontal) {
      const int leading_margin = GetHorizontalTabStripLeadingMargin(params);
      tabstrip_bounds = GetBoundsWithExclusion(
          params, views().horizontal_tab_strip_region_view, leading_margin);
      params.SetTop(tabstrip_bounds.bottom() -
                    GetLayoutConstant(LayoutConstant::kTabstripToolbarOverlap));
      needs_exclusion = false;
    }
    layout.AddChild(views().horizontal_tab_strip_region_view, tabstrip_bounds,
                    layout_data_->tab_strip_type == TabStripType::kHorizontal);""",
    )

    # 17. SessionServiceBase: never restore pinned tabs from Chrome session files
    # (Ass owns persistent dormant pinned tabs via `ass.tabs.pinned`).
    session_base_cc = os.path.join(
        src, "chrome", "browser", "sessions", "session_service_base.cc"
    )
    patch_once(
        session_base_cc,
        "// Ass: pinned tabs are persisted in ass.tabs.pinned, never Chrome SNSS.",
        """void SessionServiceBase::SetPinnedState(SessionID window_id,
                                        SessionID tab_id,
                                        bool is_pinned) {
  if (!ShouldTrackChangesToWindow(window_id)) {
    return;
  }

  ScheduleCommand(sessions::CreatePinnedStateCommand(tab_id, is_pinned));
}""",
        """void SessionServiceBase::SetPinnedState(SessionID window_id,
                                        SessionID tab_id,
                                        bool is_pinned) {
  if (!ShouldTrackChangesToWindow(window_id)) {
    return;
  }

  // Ass: pinned tabs are persisted in ass.tabs.pinned, never Chrome SNSS.
  if (is_pinned) {
    ScheduleCommand(sessions::CreateTabClosedCommand(tab_id));
    return;
  }
  ScheduleCommand(sessions::CreatePinnedStateCommand(tab_id, is_pinned));
}""",
    )
    patch_once(
        session_base_cc,
        "// Ass: adjust selected_tab_index for omitted pinned tabs.",
        """  command_storage_manager()->AppendRebuildCommand(
      sessions::CreateSetSelectedTabInWindowCommand(
          browser->GetSessionID(),
          browser->GetTabStripModel()->active_index()));""",
        """  // Ass: adjust selected_tab_index for omitted pinned tabs.
  TabStripModel* ass_tab_strip = browser->GetTabStripModel();
  const int ass_raw_active = ass_tab_strip->active_index();
  int ass_selected_tab_index = 0;
  if (ass_raw_active >= 0 && ass_raw_active < ass_tab_strip->count() &&
      !ass_tab_strip->IsTabPinned(ass_raw_active)) {
    int ass_pinned_before = 0;
    for (int i = 0; i < ass_raw_active; ++i) {
      if (ass_tab_strip->IsTabPinned(i)) {
        ++ass_pinned_before;
      }
    }
    ass_selected_tab_index = ass_raw_active - ass_pinned_before;
  }
  command_storage_manager()->AppendRebuildCommand(
      sessions::CreateSetSelectedTabInWindowCommand(
          browser->GetSessionID(),
          ass_selected_tab_index));""",
    )
    patch_once(
        session_base_cc,
        "// Ass: omit pinned tabs from session rebuild so they stay dormant on restart.",
        """  int index = 0;
  for (const tabs::TabInterface* tab_interface : *tab_strip) {
    WebContents* tab = tab_interface->GetContents();
    DCHECK(tab);
    const std::optional<tab_groups::TabGroupId> group_id =
        tab_strip->GetTabGroupForTab(index);
    const std::optional<split_tabs::SplitTabId> split_id =
        tab_strip->GetSplitForTab(index);

    BuildCommandsForTab(browser->GetSessionID(), tab, index, group_id, split_id,
                        tab_interface->IsPinned(), tab_to_available_range);

    index++;
  }""",
        """  int index = 0;
  int save_index = 0;
  for (const tabs::TabInterface* tab_interface : *tab_strip) {
    // Ass: omit pinned tabs from session rebuild so they stay dormant on restart.
    if (tab_interface->IsPinned()) {
      index++;
      continue;
    }
    WebContents* tab = tab_interface->GetContents();
    DCHECK(tab);
    const std::optional<tab_groups::TabGroupId> group_id =
        tab_strip->GetTabGroupForTab(index);
    const std::optional<split_tabs::SplitTabId> split_id =
        tab_strip->GetSplitForTab(index);

    BuildCommandsForTab(browser->GetSessionID(), tab, save_index, group_id,
                        split_id, false, tab_to_available_range);

    index++;
    save_index++;
  }""",
    )

    # 17b. Continue where you left off + per-tab Space & StoragePartition
    # persistence across relaunches.
    startup_pref_cc = os.path.join(
        src, "chrome", "browser", "prefs", "session_startup_pref.cc"
    )
    patch_once(
        startup_pref_cc,
        '// Ass: default to "Continue where you left off"',
        """SessionStartupPref::Type SessionStartupPref::GetDefaultStartupType() {
#if BUILDFLAG(IS_CHROMEOS)
  return SessionStartupPref::LAST;
#else
#if BUILDFLAG(IS_WIN) || BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
  if (features::kSetDefaultToContinueSession.Get()) {
    return SessionStartupPref::LAST;
  }
#elif BUILDFLAG(IS_ANDROID)
  // On Android desktop, restoring the last session is the default startup
  // behavior when the restore-on-startup pref is synced.
  if (base::android::device_info::is_desktop() &&
      base::FeatureList::IsEnabled(
          chrome::android::kSyncRestoreOnStartupPref)) {
    return SessionStartupPref::LAST;
  }
#endif
  return SessionStartupPref::DEFAULT;
#endif
}""",
        """SessionStartupPref::Type SessionStartupPref::GetDefaultStartupType() {
  // Ass: default to "Continue where you left off" (matching ass.general.startup).
  return SessionStartupPref::LAST;
}""",
    )

    profile_impl_cc = os.path.join(
        src, "chrome", "browser", "profiles", "profile_impl.cc"
    )
    patch_once(
        profile_impl_cc,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/after_startup_task_utils.h"\n',
        '#include "chrome/browser/after_startup_task_utils.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"\n',
    )
    patch_once(
        profile_impl_cc,
        "ass_webui::AssWebUIController::SyncStartupBehaviorPref(GetPrefs());",
        "  // Migrate obsolete prefs.\n  MigrateObsoleteProfilePrefs(GetPrefs(), GetPath());\n",
        "  // Migrate obsolete prefs.\n  MigrateObsoleteProfilePrefs(GetPrefs(), GetPath());\n  ass_webui::AssWebUIController::SyncStartupBehaviorPref(GetPrefs());\n",
    )

    session_base_h = os.path.join(
        src, "chrome", "browser", "sessions", "session_service_base.h"
    )
    patch_once(
        session_base_h,
        "SetAssTabSpaceGetter",
        "#endif  // CHROME_BROWSER_SESSIONS_SESSION_SERVICE_BASE_H_",
        """class GURL;
namespace content {
class StoragePartition;
}  // namespace content

using AssTabSpaceGetterFn = std::string (*)(content::WebContents*);
void SetAssTabSpaceGetter(AssTabSpaceGetterFn getter);
AssTabSpaceGetterFn GetAssTabSpaceGetter();

using AssSpaceStoragePartitionResolverFn =
    content::StoragePartition* (*)(Profile*,
                                   const std::string&,
                                   const GURL&);
void SetAssSpaceStoragePartitionResolver(
    AssSpaceStoragePartitionResolverFn resolver);
AssSpaceStoragePartitionResolverFn GetAssSpaceStoragePartitionResolver();

#endif  // CHROME_BROWSER_SESSIONS_SESSION_SERVICE_BASE_H_""",
    )

    patch_once(
        session_base_cc,
        '#include "content/public/browser/site_instance.h"',
        '#include "content/public/browser/session_storage_namespace_handle.h"\n',
        '#include "content/public/browser/security_principal.h"\n#include "content/public/browser/session_storage_namespace_handle.h"\n#include "content/public/browser/site_instance.h"\n',
    )
    patch_once(
        session_base_cc,
        "g_ass_tab_space_getter",
        "const void* const kProfileTaskRunnerKeyForApps = &kProfileTaskRunnerKeyForApps;\n",
        """const void* const kProfileTaskRunnerKeyForApps = &kProfileTaskRunnerKeyForApps;

AssTabSpaceGetterFn g_ass_tab_space_getter = nullptr;
AssSpaceStoragePartitionResolverFn g_ass_space_storage_partition_resolver =
    nullptr;

content::SessionStorageNamespaceHandle* GetPrimarySessionStorageNamespace(
    content::WebContents* contents) {
  auto& controller = contents->GetController();
  if (auto* si = contents->GetSiteInstance()) {
    const auto& cfg = si->GetSecurityPrincipal().GetStoragePartitionConfig();
    if (!cfg.is_default()) {
      const auto& map = controller.GetSessionStorageNamespaceMap();
      if (auto it = map.find(cfg); it != map.end() && it->second) {
        return it->second.get();
      }
    }
  }
  return controller.GetDefaultSessionStorageNamespace();
}
""",
    )
    patch_once(
        session_base_cc,
        "void SetAssTabSpaceGetter(",
        "// SessionServiceBase\n// -------------------------------------------------------------\n",
        """void SetAssTabSpaceGetter(AssTabSpaceGetterFn getter) {
  g_ass_tab_space_getter = getter;
}

AssTabSpaceGetterFn GetAssTabSpaceGetter() {
  return g_ass_tab_space_getter;
}

void SetAssSpaceStoragePartitionResolver(
    AssSpaceStoragePartitionResolverFn resolver) {
  g_ass_space_storage_partition_resolver = resolver;
}

AssSpaceStoragePartitionResolverFn GetAssSpaceStoragePartitionResolver() {
  return g_ass_space_storage_partition_resolver;
}

// SessionServiceBase
// -------------------------------------------------------------
""",
    )
    patch_once(
        session_base_cc,
        'sessions::CreateAddTabExtraDataCommand(\n          session_tab_helper->session_id(), "ass.space", ass_space)',
        """  content::SessionStorageNamespaceHandle* session_storage_namespace =
      contents->GetController().GetDefaultSessionStorageNamespace();
  ScheduleCommand(sessions::CreateSessionStorageAssociatedCommand(
      session_tab_helper->session_id(), session_storage_namespace->id()));
  session_storage_namespace->SetShouldPersist(true);""",
        """  content::SessionStorageNamespaceHandle* session_storage_namespace =
      GetPrimarySessionStorageNamespace(contents);
  ScheduleCommand(sessions::CreateSessionStorageAssociatedCommand(
      session_tab_helper->session_id(), session_storage_namespace->id()));
  session_storage_namespace->SetShouldPersist(true);

  if (g_ass_tab_space_getter) {
    const std::string ass_space = g_ass_tab_space_getter(contents);
    if (!ass_space.empty()) {
      ScheduleCommand(sessions::CreateAddTabExtraDataCommand(
          session_tab_helper->session_id(), "ass.space", ass_space));
    }
  }""",
    )
    patch_once(
        session_base_cc,
        "GetSessionStorageNamespaceMap()) {",
        """  if (ShouldDeleteSessionStorageOnTabClosing(session_tab_helper->window_id())) {
    content::SessionStorageNamespaceHandle* session_storage_namespace =
        contents->GetController().GetDefaultSessionStorageNamespace();
    // Allow the associated sessionStorage to get deleted; the tab close is
    // being committed and it won't be needed in session restore.
    session_storage_namespace->SetShouldPersist(false);
  }""",
        """  if (ShouldDeleteSessionStorageOnTabClosing(session_tab_helper->window_id())) {
    content::SessionStorageNamespaceHandle* session_storage_namespace =
        contents->GetController().GetDefaultSessionStorageNamespace();
    // Allow the associated sessionStorage to get deleted; the tab close is
    // being committed and it won't be needed in session restore.
    session_storage_namespace->SetShouldPersist(false);
    for (const auto& entry :
         contents->GetController().GetSessionStorageNamespaceMap()) {
      if (entry.second) {
        entry.second->SetShouldPersist(false);
      }
    }
  }""",
    )
    patch_once(
        session_base_cc,
        "GetPrimarySessionStorageNamespace(tab)",
        """  // Record the association between the sessionStorage namespace and the tab.
  content::SessionStorageNamespaceHandle* session_storage_namespace =
      tab->GetController().GetDefaultSessionStorageNamespace();""",
        """  // Record the association between the sessionStorage namespace and the tab.
  content::SessionStorageNamespaceHandle* session_storage_namespace =
      GetPrimarySessionStorageNamespace(tab);""",
    )

    session_service_cc = os.path.join(
        src, "chrome", "browser", "sessions", "session_service.cc"
    )
    patch_once(
        session_service_cc,
        'sessions::CreateAddTabExtraDataCommand(session_id, "ass.space",\n                                                 ass_space)',
        """  if (split.has_value()) {
    command_storage_manager()->AppendRebuildCommand(
        sessions::CreateSplitTabCommand(session_id, std::move(split)));
  }
}""",
        """  if (split.has_value()) {
    command_storage_manager()->AppendRebuildCommand(
        sessions::CreateSplitTabCommand(session_id, std::move(split)));
  }

  if (auto ass_space_getter = GetAssTabSpaceGetter()) {
    const std::string ass_space = ass_space_getter(tab);
    if (!ass_space.empty()) {
      command_storage_manager()->AppendRebuildCommand(
          sessions::CreateAddTabExtraDataCommand(session_id, "ass.space",
                                                 ass_space));
    }
  }
}""",
    )

    tabrestore_h = os.path.join(
        src, "chrome", "browser", "ui", "browser_tabrestore.h"
    )
    patch_once(
        tabrestore_h,
        '#include "base/memory/scoped_refptr.h"',
        '#include "base/containers/span.h"\n',
        '#include "base/containers/span.h"\n#include "base/memory/scoped_refptr.h"\n',
    )
    patch_once(
        tabrestore_h,
        "SetAssRestoredTabSpaceHooks",
        """class BrowserWindowInterface;

namespace content {
class SessionStorageNamespaceHandle;
class WebContents;
}  // namespace content""",
        """class BrowserWindowInterface;
class GURL;
class Profile;

namespace content {
class SessionStorageNamespaceHandle;
class SiteInstance;
class WebContents;
}  // namespace content""",
    )
    patch_once(
        tabrestore_h,
        "AssRestoredTabSiteInstanceResolverFn",
        "}  // namespace chrome",
        """using AssRestoredTabSiteInstanceResolverFn =
    scoped_refptr<content::SiteInstance> (*)(Profile*,
                                             const std::string&,
                                             const GURL&);
using AssRestoredTabSpaceSetterFn = void (*)(content::WebContents*,
                                             const std::string&);
void SetAssRestoredTabSpaceHooks(
    AssRestoredTabSiteInstanceResolverFn site_instance_resolver,
    AssRestoredTabSpaceSetterFn tab_space_setter);

}  // namespace chrome""",
    )

    tabrestore_cc = os.path.join(
        src, "chrome", "browser", "ui", "browser_tabrestore.cc"
    )
    patch_once(
        tabrestore_cc,
        "#include <algorithm>",
        "#include <map>\n",
        "#include <algorithm>\n#include <map>\n",
    )
    patch_once(
        tabrestore_cc,
        '#include "content/public/browser/security_principal.h"',
        '#include "content/public/browser/session_storage_namespace_handle.h"\n',
        '#include "content/public/browser/security_principal.h"\n#include "content/public/browser/session_storage_namespace_handle.h"\n#include "content/public/browser/site_instance.h"\n#include "content/public/browser/storage_partition_config.h"\n',
    )
    patch_once(
        tabrestore_cc,
        '#include "url/gurl.h"',
        '#include "ui/gfx/range/range.h"\n',
        '#include "ui/gfx/range/range.h"\n#include "url/gurl.h"\n',
    )
    patch_once(
        tabrestore_cc,
        "g_ass_restored_tab_site_instance_resolver",
        "namespace chrome {\n\nnamespace {\n",
        """namespace chrome {

namespace {

AssRestoredTabSiteInstanceResolverFn g_ass_restored_tab_site_instance_resolver =
    nullptr;
AssRestoredTabSpaceSetterFn g_ass_restored_tab_space_setter = nullptr;
""",
    )
    patch_once(
        tabrestore_cc,
        "void SetAssRestoredTabSpaceHooks(",
        "}  // namespace\n\nWebContents* AddRestoredTab(",
        """}  // namespace

void SetAssRestoredTabSpaceHooks(
    AssRestoredTabSiteInstanceResolverFn site_instance_resolver,
    AssRestoredTabSpaceSetterFn tab_space_setter) {
  g_ass_restored_tab_site_instance_resolver = site_instance_resolver;
  g_ass_restored_tab_space_setter = tab_space_setter;
}

WebContents* AddRestoredTab(""",
    )
    patch_once(
        tabrestore_cc,
        "g_ass_restored_tab_space_setter(",
        """  content::SessionStorageNamespaceHandleMap session_storage_namespace_map =
      content::CreateMapWithDefaultSessionStorageNamespace(
          browser->GetProfile(), session_storage_namespace);
  WebContents::CreateParams create_params(browser->GetProfile());
  create_params.initially_hidden = initially_hidden;
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  create_params.last_active_time_ticks = last_active_time_ticks;
  create_params.last_active_time = last_active_time;
  std::unique_ptr<WebContents> web_contents =
      WebContents::CreateWithSessionStorage(create_params,
                                            session_storage_namespace_map);""",
        """  WebContents::CreateParams create_params(browser->GetProfile());
  create_params.initially_hidden = initially_hidden;
  create_params.desired_renderer_state =
      WebContents::CreateParams::kNoRendererProcess;
  create_params.last_active_time_ticks = last_active_time_ticks;
  create_params.last_active_time = last_active_time;
  std::string ass_restored_space;
  if (auto sp_it = extra_data.find("ass.space");
      sp_it != extra_data.end() && !sp_it->second.empty()) {
    ass_restored_space = sp_it->second;
    if (g_ass_restored_tab_site_instance_resolver && !navigations.empty()) {
      const int nav_idx = std::clamp(
          selected_navigation, 0, static_cast<int>(navigations.size()) - 1);
      create_params.site_instance = g_ass_restored_tab_site_instance_resolver(
          browser->GetProfile(), ass_restored_space,
          navigations[nav_idx].virtual_url());
    }
  }
  content::SessionStorageNamespaceHandleMap session_storage_namespace_map;
  if (create_params.site_instance &&
      !create_params.site_instance->GetSecurityPrincipal()
           .GetStoragePartitionConfig()
           .is_default()) {
    if (from_session_restore && session_storage_namespace) {
      session_storage_namespace_map
          [create_params.site_instance->GetSecurityPrincipal()
               .GetStoragePartitionConfig()] = session_storage_namespace;
    }
  } else {
    session_storage_namespace_map =
        content::CreateMapWithDefaultSessionStorageNamespace(
            browser->GetProfile(), session_storage_namespace);
  }
  std::unique_ptr<WebContents> web_contents =
      WebContents::CreateWithSessionStorage(create_params,
                                            session_storage_namespace_map);
  if (!ass_restored_space.empty() && g_ass_restored_tab_space_setter) {
    g_ass_restored_tab_space_setter(web_contents.get(), ass_restored_space);
  }""",
    )

    session_restore_cc = os.path.join(
        src, "chrome", "browser", "sessions", "session_restore.cc"
    )
    patch_once(
        session_restore_cc,
        "GetAssSpaceStoragePartitionResolver()",
        """    // Associate sessionStorage (if any) to the restored tab.
    scoped_refptr<content::SessionStorageNamespaceHandle>
        session_storage_namespace;
    if (!tab.session_storage_persistent_id.empty()) {
      session_storage_namespace =
          profile_->GetDefaultStoragePartition()
              ->GetDOMStorageContext()
              ->RecreateSessionStorage(tab.session_storage_persistent_id);
    }""",
        """    // Associate sessionStorage (if any) to the restored tab.
    scoped_refptr<content::SessionStorageNamespaceHandle>
        session_storage_namespace;
    if (!tab.session_storage_persistent_id.empty()) {
      content::StoragePartition* partition =
          profile_->GetDefaultStoragePartition();
      if (auto sp_it = tab.extra_data.find("ass.space");
          sp_it != tab.extra_data.end() && !sp_it->second.empty()) {
        if (auto resolver = GetAssSpaceStoragePartitionResolver()) {
          const GURL target_url =
              (selected_index >= 0 &&
               selected_index < static_cast<int>(tab.navigations.size()))
                  ? tab.navigations[selected_index].virtual_url()
                  : GURL();
          if (content::StoragePartition* custom_partition =
                  resolver(profile_, sp_it->second, target_url)) {
            partition = custom_partition;
          }
        }
      }
      session_storage_namespace =
          partition->GetDOMStorageContext()->RecreateSessionStorage(
              tab.session_storage_persistent_id);
    }""",
    )

    # 18. PinnedTabCodec: never write or restore Chrome `prefs::kPinnedTabs`
    # (Ass owns persistent dormant pinned tabs via `ass.tabs.pinned`).
    pinned_codec_cc = os.path.join(
        src, "chrome", "browser", "ui", "tabs", "pinned_tab_codec.cc"
    )
    patch_once(
        pinned_codec_cc,
        "// Ass: never persist Chrome kPinnedTabs; Ass owns dormant ass.tabs.pinned.",
        """void PinnedTabCodec::WritePinnedTabs(Profile* profile) {
  PrefService* prefs = profile->GetPrefs();
  if (!prefs) {
    return;
  }

  base::ListValue values;
  ForEachCurrentBrowserWindowInterfaceOrderedByActivation(
      [profile, &values](BrowserWindowInterface* browser) {
        if (browser->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
            browser->GetProfile() == profile) {
          EncodePinnedTabs(browser, values);
        }
        return true;
      });
  prefs->SetList(prefs::kPinnedTabs, std::move(values));
}""",
        """void PinnedTabCodec::WritePinnedTabs(Profile* profile) {
  // Ass: never persist Chrome kPinnedTabs; Ass owns dormant ass.tabs.pinned.
  (void)&EncodePinnedTabs;
  PrefService* prefs = profile->GetPrefs();
  if (!prefs) {
    return;
  }
  prefs->SetList(prefs::kPinnedTabs, base::ListValue());
}""",
    )
    patch_once(
        pinned_codec_cc,
        "// Ass: never auto-open pinned tabs on startup; Ass restores them dormant.",
        """StartupTabs PinnedTabCodec::ReadPinnedTabs(Profile* profile) {
  PrefService* prefs = profile->GetPrefs();
  if (!prefs) {
    return {};
  }

  StartupTabs results;

  for (const auto& serialized_tab : prefs->GetList(prefs::kPinnedTabs)) {
    if (!serialized_tab.is_dict()) {
      continue;
    }
    std::optional<StartupTab> tab = DecodeTab(serialized_tab.GetDict());
    if (tab.has_value()) {
      results.push_back(tab.value());
    }
  }

  return results;
}""",
        """StartupTabs PinnedTabCodec::ReadPinnedTabs(Profile* profile) {
  // Ass: never auto-open pinned tabs on startup; Ass restores them dormant.
  (void)profile;
  (void)&DecodeTab;
  return {};
}""",
    )

    # 19. Eliminate Chromium vertical tabs, macOS menu/shortcut
    # collisions, context-menu bloat, and cross-Space/pin bypasses.
    vts_impl_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "tabs",
        "vertical_tab_strip_state_controller_impl.cc",
    )
    patch_once(
        vts_impl_cc,
        "// Ass: kill Chromium native vertical tab strip permanently.",
        """  is_vertical_tabs_enabled_ =
      pref_service_->GetBoolean(prefs::kVerticalTabsEnabled);""",
        """  // Ass: kill Chromium native vertical tab strip permanently.
  if (pref_service_->GetBoolean(prefs::kVerticalTabsEnabled)) {
    pref_service_->SetBoolean(prefs::kVerticalTabsEnabled, false);
  }
  is_vertical_tabs_enabled_ = false;""",
    )
    patch_once(
        vts_impl_cc,
        "// Ass: native vertical tabs stay permanently disabled.",
        """bool VerticalTabStripStateControllerImpl::ShouldDisplayVerticalTabs() const {
  return is_vertical_tabs_enabled_;
}

void VerticalTabStripStateControllerImpl::SetVerticalTabsEnabled(bool enabled) {
  // If the user already has a pending mode switch, but tries to change tab
  // strip mode again, ensure the toast is displayed.
  if (enable_state_lock_count_ > 0 && enabled != is_vertical_tabs_enabled_ &&
      pref_service_->GetBoolean(prefs::kVerticalTabsEnabled) == enabled) {
    MaybeShowDelayedToast(enabled);
    return;
  }
  NotifyModeWillChange();
  pref_service_->SetBoolean(prefs::kVerticalTabsEnabled, enabled);
}""",
        """bool VerticalTabStripStateControllerImpl::ShouldDisplayVerticalTabs() const {
  // Ass: native vertical tabs stay permanently disabled.
  return false;
}

void VerticalTabStripStateControllerImpl::SetVerticalTabsEnabled(bool enabled) {
  (void)enabled;
  if (pref_service_->GetBoolean(prefs::kVerticalTabsEnabled)) {
    pref_service_->SetBoolean(prefs::kVerticalTabsEnabled, false);
  }
}""",
    )
    patch_once(
        vts_impl_cc,
        "// Ass: ignore kVerticalTabsEnabled pref changes from old profiles.",
        """void VerticalTabStripStateControllerImpl::OnModeChanged() {
  const bool new_enabled =
      pref_service_->GetBoolean(prefs::kVerticalTabsEnabled);
  if (new_enabled &&
      !pref_service_->GetBoolean(prefs::kVerticalTabsEnabledFirstTime)) {
    base::RecordAction(
        base::UserMetricsAction("VerticalTabs_EnabledFirstTime"));
    pref_service_->SetBoolean(prefs::kVerticalTabsEnabledFirstTime, true);
  }
  if (enable_state_lock_count_ > 0) {
    if (new_enabled != is_vertical_tabs_enabled_) {
      MaybeShowDelayedToast(new_enabled);
    }
    return;
  }

  is_vertical_tabs_enabled_ = new_enabled;

  NotifyModeChanged();
  UpdateCollapseActionItem();
}""",
        """void VerticalTabStripStateControllerImpl::OnModeChanged() {
  // Ass: ignore kVerticalTabsEnabled pref changes from old profiles.
  if (pref_service_->GetBoolean(prefs::kVerticalTabsEnabled)) {
    pref_service_->SetBoolean(prefs::kVerticalTabsEnabled, false);
  }
  if (is_vertical_tabs_enabled_) {
    is_vertical_tabs_enabled_ = false;
    NotifyModeChanged();
    UpdateCollapseActionItem();
  }
}""",
    )
    patch_once(
        vts_impl_cc,
        "// Ass: keep vertical tabs off when lock is released.",
        """  if (enable_state_lock_count_ == 0) {
    bool new_state = pref_service_->GetBoolean(prefs::kVerticalTabsEnabled);
    if (new_state != is_vertical_tabs_enabled_) {
      is_vertical_tabs_enabled_ = new_state;
      NotifyModeChanged();
      UpdateCollapseActionItem();
    }
  }""",
        """  if (enable_state_lock_count_ == 0) {
    // Ass: keep vertical tabs off when lock is released.
    if (pref_service_->GetBoolean(prefs::kVerticalTabsEnabled)) {
      pref_service_->SetBoolean(prefs::kVerticalTabsEnabled, false);
    }
    is_vertical_tabs_enabled_ = false;
  }""",
    )

    patch_once(
        tabbed_layout_cc,
        "// Ass: suppress Chromium native vertical tab strip when Ass chrome is active.",
        """  if (IsParentedTo(views().vertical_tab_strip_region_view,
                   views().browser_view)) {
    if (layout_data_->tab_strip_type == TabStripType::kVertical) {""",
        """  // Ass: suppress Chromium native vertical tab strip when Ass chrome is active.
  if (IsParentedTo(views().vertical_tab_strip_region_view,
                   views().browser_view)) {
    if (!ass_suppress_stock &&
        layout_data_->tab_strip_type == TabStripType::kVertical) {""",
    )
    patch_once(
        tabbed_layout_cc,
        "!ass_suppress_stock &&\n            in_glass_mode()",
        """    layout.AddChild(views().vertical_tab_strip_region_view,
                    vertical_tab_strip_bounds,
                    layout_data_->tab_strip_type == TabStripType::kVertical);
  }

  if (IsParentedTo(views().vertical_tab_strip_background_blur_backdrop,
                   views().browser_view)) {
    layout.AddChild(
        views().vertical_tab_strip_background_blur_backdrop,
        vertical_tab_strip_bounds,
        in_glass_mode() && features::kGlassExpandOnHoverEnabled.Get() &&""",
        """    layout.AddChild(views().vertical_tab_strip_region_view,
                    vertical_tab_strip_bounds,
                    !ass_suppress_stock &&
                        layout_data_->tab_strip_type == TabStripType::kVertical);
  }

  if (IsParentedTo(views().vertical_tab_strip_background_blur_backdrop,
                   views().browser_view)) {
    layout.AddChild(
        views().vertical_tab_strip_background_blur_backdrop,
        vertical_tab_strip_bounds,
        !ass_suppress_stock &&
            in_glass_mode() && features::kGlassExpandOnHoverEnabled.Get() &&""",
    )
    patch_once(
        tabbed_layout_cc,
        "!ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kVertical &&\n        top_corner > 0.0;",
        """    const bool top_corner_visible =
        layout_data_->tab_strip_type == TabStripType::kVertical &&
        top_corner > 0.0;""",
        """    const bool top_corner_visible =
        !ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kVertical &&
        top_corner > 0.0;""",
    )
    patch_once(
        tabbed_layout_cc,
        "!ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kVertical &&\n        bottom_corner > 0.0;",
        """    const bool bottom_corner_visible =
        layout_data_->tab_strip_type == TabStripType::kVertical &&
        bottom_corner > 0.0;""",
        """    const bool bottom_corner_visible =
        !ass_suppress_stock && layout_data_->tab_strip_type == TabStripType::kVertical &&
        bottom_corner > 0.0;""",
    )

    patch_once(
        app_controller_mm,
        "// Ass: disable vertical tab strip menu switching (Tab-to-Right items removed).",
        """    if (auto* vertical_tab_strip_state_controller =
            tabs::VerticalTabStripStateController::From(browser)) {
      _verticalTabSubscription =
          vertical_tab_strip_state_controller->RegisterOnModeChanged(
              base::BindRepeating(
                  [](AppController* controller,
                     tabs::VerticalTabStripStateController* state_controller) {
                    [controller onVerticalTabStripModeChanged:state_controller];
                  },
                  self));
      // If the browser begins in VT mode, we want to ensure that we have the
      // correct text.
      [self onVerticalTabStripModeChanged:vertical_tab_strip_state_controller];
    }""",
        """    // Ass: disable vertical tab strip menu switching (Tab-to-Right items removed).""",
    )
    patch_once(
        app_controller_mm,
        "// Ass: no-op — Chromium vertical tab strip and stock Tab-to-Right items removed.",
        """- (void)onVerticalTabStripModeChanged:
    (tabs::VerticalTabStripStateController*)stateController {
  if (!_tabMenuBridge) {
    return;
  }

  NSMenu* tabSubmenu = [[[NSApp mainMenu] itemWithTag:IDC_TAB_MENU] submenu];
  if (!tabSubmenu) {
    return;
  }

  bool enabled = stateController->ShouldDisplayVerticalTabs();

  auto updateMenuState = ^(NSInteger tag, bool enableVerticalTabs) {
    NSMutableArray<NSMenuItem*>* matchingItems = [NSMutableArray array];
    for (NSMenuItem* item in [tabSubmenu itemArray]) {
      if (item.tag == tag) {
        [matchingItems addObject:item];
      }
    }

    // There are 2 copies of "New Tab to Right" and "Close Tabs to Right"
    // for horizontal and vertical tab modes.
    CHECK_EQ(matchingItems.count, 2u);

    NSMenuItem* horizontalItem = matchingItems[0];
    NSMenuItem* verticalItem = matchingItems[1];

    NSMenuItem* activeItem =
        horizontalItem.hidden ? verticalItem : horizontalItem;
    NSMenuItem* incomingItem =
        enableVerticalTabs ? verticalItem : horizontalItem;

    if (activeItem != incomingItem) {
      incomingItem.keyEquivalent = activeItem.keyEquivalent;
      incomingItem.keyEquivalentModifierMask =
          activeItem.keyEquivalentModifierMask;

      horizontalItem.hidden = enableVerticalTabs;
      verticalItem.hidden = !enableVerticalTabs;
    }
  };

  // Process "New Tab to the Right" / "New Tab Below" items.
  updateMenuState(IDC_NEW_TAB_TO_RIGHT, enabled);

  // Process "Close Tabs to the Right" / "Close Tabs Below" items.
  updateMenuState(IDC_WINDOW_CLOSE_TABS_TO_RIGHT, enabled);
}""",
        """- (void)onVerticalTabStripModeChanged:
    (tabs::VerticalTabStripStateController*)stateController {
  // Ass: no-op — Chromium vertical tab strip and stock Tab-to-Right items removed.
  (void)stateController;
}""",
    )

    cmd_ids_h = os.path.join(src, "chrome", "app", "chrome_command_ids.h")
    patch_once(
        cmd_ids_h,
        "IDC_ASS_TOGGLE_SIDEBAR",
        "#define IDC_SHOW_TTC_MENU 40306",
        """#define IDC_SHOW_TTC_MENU 40306

// Ass browser shell commands
#define IDC_ASS_TOGGLE_SIDEBAR 40307
#define IDC_ASS_COMMAND_BAR 40308
#define IDC_ASS_COPY_CLEAN_URL 40309
#define IDC_ASS_COPY_FOR_AI 40310""",
    )
    patch_once(
        cmd_ids_h,
        "IDC_ASS_SPACE_CREATE",
        "#define IDC_ASS_COPY_FOR_AI 40310",
        """#define IDC_ASS_COPY_FOR_AI 40310
#define IDC_ASS_SPACES_MENU 40311
#define IDC_ASS_SPACE_CREATE 40312
#define IDC_ASS_SPACE_THEME 40313
#define IDC_ASS_SPACE_RENAME 40314
#define IDC_ASS_SPACE_ICON 40315
#define IDC_ASS_SPACE_NEXT 40316
#define IDC_ASS_SPACE_PREV 40317
#define IDC_ASS_SPACE_SELECT_0 40320
#define IDC_ASS_SPACE_SELECT_1 40321
#define IDC_ASS_SPACE_SELECT_2 40322
#define IDC_ASS_SPACE_SELECT_3 40323
#define IDC_ASS_SPACE_SELECT_4 40324
#define IDC_ASS_SPACE_SELECT_5 40325
#define IDC_ASS_SPACE_SELECT_6 40326
#define IDC_ASS_SPACE_SELECT_7 40327
#define IDC_ASS_SPACE_SELECT_8 40328
#define IDC_ASS_SPACE_SELECT_9 40329
#define IDC_ASS_SPACE_SELECT_10 40330
#define IDC_ASS_SPACE_SELECT_11 40331""",
    )
    patch_once(
        cmd_ids_h,
        "IDC_ASS_NEW_PROFILE_WINDOW",
        "#define IDC_ASS_SPACE_SELECT_11 40331",
        """#define IDC_ASS_SPACE_SELECT_11 40331
#define IDC_ASS_NEW_PROFILE_WINDOW 40332""",
    )

    accel_cocoa_mm = os.path.join(
        src, "chrome", "browser", "ui", "cocoa", "accelerators_cocoa.mm"
    )
    patch_once(
        accel_cocoa_mm,
        "IDC_ASS_TOGGLE_SIDEBAR",
        """    {IDC_RESTORE_TAB, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN, ui::VKEY_T},
    {IDC_SAVE_PAGE, ui::EF_COMMAND_DOWN, ui::VKEY_S},
    {IDC_SHOW_BOOKMARK_BAR, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_B},""",
        """    {IDC_RESTORE_TAB, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN, ui::VKEY_T},
    // Ass: Cmd+S owns sidebar toggle; Bookmark Bar shortcut stripped.""",
    )
    patch_once(
        accel_cocoa_mm,
        "// Ass: strip FocusSearch (Cmd+Opt+F)",
        """    {IDC_FOCUS_SEARCH, ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN, ui::VKEY_F},""",
        """    // Ass: strip FocusSearch (Cmd+Opt+F) — hidden omnibox collision.""",
    )
    patch_once(
        accel_cocoa_mm,
        "// Ass: strip IDC_HOME (Cmd+Shift+H)",
        """    {IDC_HOME, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN, ui::VKEY_H},""",
        """    // Ass: strip IDC_HOME (Cmd+Shift+H)""",
    )
    patch_once(
        accel_cocoa_mm,
        "IDC_ASS_COPY_FOR_AI",
        """    {IDC_TOGGLE_FULLSCREEN_TOOLBAR, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_F},
#if BUILDFLAG(GOOGLE_CHROME_BRANDING)
    {IDC_FEEDBACK, ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_I},
#endif  // BUILDFLAG(GOOGLE_CHROME_BRANDING)
    {IDC_TAB_SEARCH, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN, ui::VKEY_A},
    {IDC_TOGGLE_VERTICAL_TABS_COLLAPSE, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_L},
    {IDC_NEW_SPLIT_TAB, ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN, ui::VKEY_N},
};""",
        """#if BUILDFLAG(GOOGLE_CHROME_BRANDING)
    {IDC_FEEDBACK, ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_I},
#endif  // BUILDFLAG(GOOGLE_CHROME_BRANDING)
    // Ass: native macOS menu shortcuts owned by Ass shell.
    {IDC_ASS_TOGGLE_SIDEBAR, ui::EF_COMMAND_DOWN, ui::VKEY_S},
    {IDC_ASS_COMMAND_BAR, ui::EF_COMMAND_DOWN, ui::VKEY_K},
    {IDC_ASS_COPY_CLEAN_URL, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_C},
    {IDC_ASS_COPY_FOR_AI, ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN,
     ui::VKEY_A},
};""",
    )

    global_keys_mm = os.path.join(
        src, "chrome", "browser", "global_keyboard_shortcuts_mac.mm"
    )
    patch_once(
        global_keys_mm,
        "// Ass: stripped Avatar/Inspect(Cmd+Shift+C)/ReadingMode/TabGroup shortcut collisions.",
        """      {true,  true,  false, false, kVK_ANSI_M,            IDC_SHOW_AVATAR_MENU},
      {true,  false, false, true,  kVK_ANSI_L,            IDC_SHOW_DOWNLOADS},
      {true,  true,  false, false, kVK_ANSI_C,            IDC_DEV_TOOLS_INSPECT},
      {true,  false, false, true,  kVK_ANSI_C,            IDC_DEV_TOOLS_INSPECT},
      {true,  false, false, true,  kVK_DownArrow,         IDC_FOCUS_NEXT_PANE},
      {true,  false, false, true,  kVK_UpArrow,           IDC_FOCUS_PREVIOUS_PANE},
      {true,  true,  false, true,  kVK_ANSI_A,            IDC_FOCUS_INACTIVE_POPUP_FOR_ACCESSIBILITY},
      {true,  false, false, true,  kVK_ANSI_R,            IDC_SHOW_READING_MODE_KEYBOARD},
    });
    // clang-format on

    // Tab Group Shortcuts
    keys.push_back(
        {true, false, true, false, kVK_ANSI_C, IDC_ADD_NEW_TAB_TO_GROUP});
    keys.push_back(
        {true, false, true, false, kVK_ANSI_P, IDC_CREATE_NEW_TAB_GROUP});
    keys.push_back({true, false, true, false, kVK_ANSI_W, IDC_CLOSE_TAB_GROUP});
    keys.push_back(
        {true, false, true, false, kVK_ANSI_X, IDC_FOCUS_NEXT_TAB_GROUP});
    keys.push_back(
        {true, false, true, false, kVK_ANSI_Z, IDC_FOCUS_PREV_TAB_GROUP});""",
        """      // Ass: stripped Avatar/Inspect(Cmd+Shift+C)/ReadingMode/TabGroup shortcut collisions.
      {true,  false, false, true,  kVK_ANSI_L,            IDC_SHOW_DOWNLOADS},
      {true,  false, false, true,  kVK_ANSI_C,            IDC_DEV_TOOLS_INSPECT},
      {true,  false, false, true,  kVK_DownArrow,         IDC_FOCUS_NEXT_PANE},
      {true,  false, false, true,  kVK_UpArrow,           IDC_FOCUS_PREVIOUS_PANE},
      {true,  true,  false, true,  kVK_ANSI_A,            IDC_FOCUS_INACTIVE_POPUP_FOR_ACCESSIBILITY},
    });
    // clang-format on""",
    )
    patch_once(
        global_keys_mm,
        "// Ass: Opt+Cmd+Right/Left reserved for Spaces navigation",
        """      {true,  false, false, true,  kVK_RightArrow,        IDC_SELECT_NEXT_TAB},
      {true,  false, false, true,  kVK_LeftArrow,         IDC_SELECT_PREVIOUS_TAB},""",
        """      // Ass: Opt+Cmd+Right/Left reserved for Spaces navigation""",
    )

    main_menu_h = os.path.join(
        src, "chrome", "browser", "ui", "cocoa", "main_menu_builder.h"
    )
    patch_once(
        main_menu_h,
        "custom_title(NSString* title)",
        """  // Specifies the string to substitute for the $1 found in the string for
  // |string_id_|.
  MenuItemBuilder& string_format_1(const std::u16string& arg) {
    string_arg1_ = arg;
    return *this;
  }""",
        """  // Specifies the string to substitute for the $1 found in the string for
  // |string_id_|.
  MenuItemBuilder& string_format_1(const std::u16string& arg) {
    string_arg1_ = arg;
    return *this;
  }

  MenuItemBuilder& custom_title(NSString* title) {
    custom_title_ = title;
    return *this;
  }""",
    )
    patch_once(
        main_menu_h,
        "NSString* __strong custom_title_;",
        """  int string_id_ = 0;
  std::u16string string_arg1_;""",
        """  int string_id_ = 0;
  std::u16string string_arg1_;
  NSString* __strong custom_title_;""",
    )

    patch_once(
        main_menu_mm,
        "if (custom_title_) {",
        """  NSString* title;
  if (!string_arg1_.empty()) {""",
        """  NSString* title;
  if (custom_title_) {
    title = custom_title_;
  } else if (!string_arg1_.empty()) {""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: clean File menu (strip Isolated Window and broken Share placeholder).",
        """              Item(IDS_NEW_INCOGNITO_WINDOW_MAC)
                  .command_id(IDC_NEW_INCOGNITO_WINDOW)
                  .remove_if(is_pwa),
              Item(IDS_NEW_ISOLATED_WINDOW_MAC)
                  .command_id(IDC_NEW_ISOLATED_WINDOW)
                  .remove_if(is_pwa),""",
        """              // Ass: clean File menu (strip Isolated Window and broken Share placeholder).
              Item(IDS_NEW_INCOGNITO_WINDOW_MAC)
                  .command_id(IDC_NEW_INCOGNITO_WINDOW)
                  .remove_if(is_pwa),""",
    )
    patch_once(
        main_menu_mm,
        "IDC_ASS_NEW_PROFILE_WINDOW",
        """              // Ass: clean File menu (strip Isolated Window and broken Share placeholder).
              Item(IDS_NEW_INCOGNITO_WINDOW_MAC)
                  .command_id(IDC_NEW_INCOGNITO_WINDOW)
                  .remove_if(is_pwa),""",
        """              // Ass: clean File menu (strip Isolated Window and broken Share placeholder).
              Item(IDS_NEW_INCOGNITO_WINDOW_MAC)
                  .command_id(IDC_NEW_INCOGNITO_WINDOW)
                  .remove_if(is_pwa),
              Item().custom_title(@"New Profile Window")
                  .command_id(IDC_ASS_NEW_PROFILE_WINDOW)
                  .remove_if(is_pwa),""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: Share submenu stripped from File menu.",
        """              Item(IDS_SAVE_PAGE_MAC)
                  .command_id(IDC_SAVE_PAGE),
              Item().is_separator()
                  .remove_if(is_pwa),
              Item(IDS_SHARE_MAC)
                  .remove_if(is_pwa),""",
        """              Item(IDS_SAVE_PAGE_MAC)
                  .command_id(IDC_SAVE_PAGE),
              // Ass: Share submenu stripped from File menu.""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: expose Copy Clean URL (Cmd+Shift+C) & Copy Page for AI (Cmd+Shift+A) cleanly.",
        """              Item(IDS_COPY_MAC)
                  .tag(IDC_CONTENT_CONTEXT_COPY)
                  .action(@selector(copy:)),""",
        """              Item(IDS_COPY_MAC)
                  .tag(IDC_CONTENT_CONTEXT_COPY)
                  .action(@selector(copy:)),
              // Ass: expose Copy Clean URL (Cmd+Shift+C) & Copy Page for AI (Cmd+Shift+A) cleanly.
              Item().custom_title(@"Copy Clean URL")
                  .command_id(IDC_ASS_COPY_CLEAN_URL)
                  .remove_if(is_pwa),
              Item().custom_title(@"Copy Page for AI")
                  .command_id(IDC_ASS_COPY_FOR_AI)
                  .remove_if(is_pwa),""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: strip IDC_FOCUS_SEARCH (hidden omnibox search).",
        """                      Item(IDS_EDIT_SEARCH_WEB_MAC)
                          .command_id(IDC_FOCUS_SEARCH),
                      Item().is_separator(),""",
        """                      // Ass: strip IDC_FOCUS_SEARCH (hidden omnibox search).""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: Cast (IDC_ROUTE_MEDIA) stripped from View menu.",
        """              Item(IDS_TEXT_SMALLER_MAC)
                  .command_id(IDC_ZOOM_MINUS),
              Item().is_separator(),
              Item(IDS_MEDIA_ROUTER_MENU_ITEM_TITLE)
                  .command_id(IDC_ROUTE_MEDIA),""",
        """              Item(IDS_TEXT_SMALLER_MAC)
                  .command_id(IDC_ZOOM_MINUS),
              // Ass: Cast (IDC_ROUTE_MEDIA) stripped from View menu.""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: IDC_HOME stripped from History menu.",
        """              Item(IDS_HISTORY_HOME_MAC)
                  .command_id(IDC_HOME)
                  .remove_if(is_pwa),""",
        """              // Ass: IDC_HOME stripped from History menu.""",
    )
    patch_once(
        main_menu_mm,
        "// Ass: Show as Tab and Name Window stripped from Window menu.",
        """              Item().is_separator(),
              Item(IDS_SHOW_AS_TAB)
                  .command_id(IDC_SHOW_AS_TAB)
                  .remove_if(is_pwa),
               Item(IDS_NAME_WINDOW_MAC)
                   .command_id(IDC_NAME_WINDOW)
                   .remove_if(is_pwa),
              Item().is_separator()
                  .remove_if(is_pwa),""",
        """              // Ass: Show as Tab and Name Window stripped from Window menu.
              Item().is_separator(),""",
    )
    patch_variants(
        main_menu_mm,
        "// Ass: clean Tab menu (Space-scoped cycling/pin/close + Command Bar v2).",
        [
            (
                """              // Ass: clean Tab menu (Space-scoped cycling/pin/close + Command Bar).
              Item(IDS_NEXT_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_NEXT_TAB),
              Item(IDS_PREV_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_PREV_TAB),
              Item(IDS_DUPLICATE_TAB_MAC)
                  .command_id(IDC_DUPLICATE_TAB),
              Item(IDS_MUTE_SITE_MAC)
                  .command_id(IDC_WINDOW_MUTE_SITE),
              Item(IDS_PIN_TAB_MAC)
                  .command_id(IDC_WINDOW_PIN_TAB),
              Item(IDS_TAB_CXMENU_CLOSEOTHERTABS)
                  .command_id(IDC_WINDOW_CLOSE_OTHER_TABS),
              Item(IDS_MOVE_TAB_TO_NEW_WINDOW)
                  .command_id(IDC_MOVE_TAB_TO_NEW_WINDOW),
              Item().custom_title(@"Command Bar...")
                  .command_id(IDC_ASS_COMMAND_BAR),""",
                """              // Ass: clean Tab menu (Space-scoped cycling/pin/close + Command Bar v2).
              Item(IDS_NEXT_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_NEXT_TAB),
              Item(IDS_PREV_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_PREV_TAB),
              Item(IDS_DUPLICATE_TAB_MAC)
                  .command_id(IDC_DUPLICATE_TAB),
              Item(IDS_MUTE_SITE_MAC)
                  .command_id(IDC_WINDOW_MUTE_SITE),
              Item(IDS_PIN_TAB_MAC)
                  .command_id(IDC_WINDOW_PIN_TAB),
              Item(IDS_TAB_CXMENU_CLOSEOTHERTABS)
                  .command_id(IDC_WINDOW_CLOSE_OTHER_TABS),
              Item(IDS_MOVE_TAB_TO_NEW_WINDOW)
                  .command_id(IDC_MOVE_TAB_TO_NEW_WINDOW),
              Item().custom_title(@"Command Bar\u2026")
                  .command_id(IDC_ASS_COMMAND_BAR),""",
            ),
            (
                """              Item(is_rtl ? IDS_TAB_CXMENU_NEWTABTOLEFT
                          : IDS_TAB_CXMENU_NEWTABTORIGHT)
                  .command_id(IDC_NEW_TAB_TO_RIGHT),
              Item(IDS_TAB_CXMENU_NEWTABBELOW)
                  .command_id(IDC_NEW_TAB_TO_RIGHT)
                  .set_hidden(true),
              Item(IDS_NEXT_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_NEXT_TAB),
              Item(IDS_PREV_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_PREV_TAB),
              Item(IDS_DUPLICATE_TAB_MAC)
                  .command_id(IDC_DUPLICATE_TAB),
              Item(IDS_DUPLICATE_TARGET_TAB_MAC)
                  .command_id(IDC_DUPLICATE_TARGET_TAB)
                  .is_alternate()
                  .key_equivalent(@"", NSEventModifierFlagOption),
              Item(IDS_MUTE_SITE_MAC)
                  .command_id(IDC_WINDOW_MUTE_SITE),
              Item(IDS_MUTE_TARGET_SITE_MAC)
                  .command_id(IDC_MUTE_TARGET_SITE)
                  .is_alternate()
                  .key_equivalent(@"", NSEventModifierFlagOption),
              Item(IDS_PIN_TAB_MAC)
                  .command_id(IDC_WINDOW_PIN_TAB),
              Item(IDS_PIN_TARGET_TAB_MAC)
                  .command_id(IDC_PIN_TARGET_TAB)
                  .is_alternate()
                  .key_equivalent(@"", NSEventModifierFlagOption),
              Item(IDS_GROUP_TAB_MAC)
                  .command_id(IDC_WINDOW_GROUP_TAB),
              Item(IDS_GROUP_TARGET_TAB_MAC)
                  .command_id(IDC_GROUP_TARGET_TAB)
                  .is_alternate()
                  .key_equivalent(@"", NSEventModifierFlagOption),
              Item(IDS_TAB_CXMENU_CLOSEOTHERTABS)
                  .command_id(IDC_WINDOW_CLOSE_OTHER_TABS),
              Item(is_rtl ? IDS_TAB_CXMENU_CLOSETABSTOLEFT
                          : IDS_TAB_CXMENU_CLOSETABSTORIGHT)
                  .command_id(IDC_WINDOW_CLOSE_TABS_TO_RIGHT),
              Item(IDS_TAB_CXMENU_CLOSETABSBELOW)
                  .command_id(IDC_WINDOW_CLOSE_TABS_TO_RIGHT)
                  .set_hidden(true),
              Item(IDS_MOVE_TAB_TO_NEW_WINDOW)
                  .command_id(IDC_MOVE_TAB_TO_NEW_WINDOW),
              Item(IDS_TAB_CXMENU_ADD_TAB_TO_NEW_SPLIT)
                  .command_id(IDC_NEW_SPLIT_TAB),
              Item(IDS_SEARCH_TABS)
                  .command_id(IDC_TAB_SEARCH),""",
                """              // Ass: clean Tab menu (Space-scoped cycling/pin/close + Command Bar v2).
              Item(IDS_NEXT_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_NEXT_TAB),
              Item(IDS_PREV_TAB_MAC)
                  .command_id(IDC_CYCLE_TO_PREV_TAB),
              Item(IDS_DUPLICATE_TAB_MAC)
                  .command_id(IDC_DUPLICATE_TAB),
              Item(IDS_MUTE_SITE_MAC)
                  .command_id(IDC_WINDOW_MUTE_SITE),
              Item(IDS_PIN_TAB_MAC)
                  .command_id(IDC_WINDOW_PIN_TAB),
              Item(IDS_TAB_CXMENU_CLOSEOTHERTABS)
                  .command_id(IDC_WINDOW_CLOSE_OTHER_TABS),
              Item(IDS_MOVE_TAB_TO_NEW_WINDOW)
                  .command_id(IDC_MOVE_TAB_TO_NEW_WINDOW),
              Item().custom_title(@"Command Bar\u2026")
                  .command_id(IDC_ASS_COMMAND_BAR),""",
            ),
        ],
    )
    patch_once(
        main_menu_mm,
        "// Ass: clean Help menu (strip Chromium Feedback / Report Unsafe Site).",
        """  std::vector<Item> items = {};
#if BUILDFLAG(GOOGLE_CHROME_BRANDING)
  items.push_back(Item(IDS_FEEDBACK_MAC).command_id(IDC_FEEDBACK));
  bool is_profile_loaded =
      g_browser_process && g_browser_process->profile_manager() &&
      g_browser_process->profile_manager()->GetLastUsedProfileIfLoaded();
  if (is_profile_loaded && feedback::ReportUnsafeSiteDialog::IsEnabled(
                               *(g_browser_process->profile_manager()
                                     ->GetLastUsedProfileIfLoaded()))) {
    items.push_back(Item(IDS_REPORT_UNSAFE_SITE)
                        .command_id(IDC_REPORT_UNSAFE_SITE));
  }
#endif
  items.push_back(Item(IDS_HELP_MAC)""",
        """  // Ass: clean Help menu (strip Chromium Feedback / Report Unsafe Site).
  std::vector<Item> items = {};
  items.push_back(Item(IDS_HELP_MAC)""",
    )
    patch_once(
        main_menu_mm,
        '#include "chrome/browser/ass_webui/ass_spaces_menu_mac.h"',
        '#include "chrome/app/chrome_command_ids.h"',
        '#include "chrome/app/chrome_command_ids.h"\n#include "chrome/browser/ass_webui/ass_spaces_menu_mac.h"',
    )
    patch_once(
        main_menu_mm,
        "&BuildAssSpacesMenu,",
        """  nsapp.helpMenu = item.submenu;
  return item;
}

}  // namespace

NSMenu* BuildMainMenu(NSApplication* nsapp,
                      id<NSApplicationDelegate> app_delegate,
                      const std::u16string& product_name,
                      bool is_pwa,
                      bool is_rtl) {
  AcceleratorsCocoa::CreateForPWA(is_pwa);

  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@""];
  for (auto* builder : {
           &BuildAppMenu,
           &BuildFileMenu,
           &BuildEditMenu,
           &BuildViewMenu,
           &BuildHistoryMenu,""",
        """  nsapp.helpMenu = item.submenu;
  return item;
}

NSMenuItem* BuildAssSpacesMenu(NSApplication*,
                               id,
                               const std::u16string&,
                               bool is_pwa,
                               bool) {
  return ass_webui::BuildSpacesMenuItem(is_pwa);
}

}  // namespace

NSMenu* BuildMainMenu(NSApplication* nsapp,
                      id<NSApplicationDelegate> app_delegate,
                      const std::u16string& product_name,
                      bool is_pwa,
                      bool is_rtl) {
  AcceleratorsCocoa::CreateForPWA(is_pwa);

  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@""];
  for (auto* builder : {
           &BuildAppMenu,
           &BuildFileMenu,
           &BuildEditMenu,
           &BuildViewMenu,
           &BuildAssSpacesMenu,
           &BuildHistoryMenu,""",
    )
    patch_once(
        main_menu_mm,
        "&BuildAssAgentsMenu,",
        """NSMenuItem* BuildAssSpacesMenu(NSApplication*,
                               id,
                               const std::u16string&,
                               bool is_pwa,
                               bool) {
  return ass_webui::BuildSpacesMenuItem(is_pwa);
}

}  // namespace

NSMenu* BuildMainMenu(NSApplication* nsapp,
                      id<NSApplicationDelegate> app_delegate,
                      const std::u16string& product_name,
                      bool is_pwa,
                      bool is_rtl) {
  AcceleratorsCocoa::CreateForPWA(is_pwa);

  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@""];
  for (auto* builder : {
           &BuildAppMenu,
           &BuildFileMenu,
           &BuildEditMenu,
           &BuildViewMenu,
           &BuildAssSpacesMenu,
           &BuildHistoryMenu,""",
        """NSMenuItem* BuildAssSpacesMenu(NSApplication*,
                               id,
                               const std::u16string&,
                               bool is_pwa,
                               bool) {
  return ass_webui::BuildSpacesMenuItem(is_pwa);
}

NSMenuItem* BuildAssAgentsMenu(NSApplication*,
                               id,
                               const std::u16string&,
                               bool is_pwa,
                               bool) {
  return ass_webui::BuildAgentsMenuItem(is_pwa);
}

}  // namespace

NSMenu* BuildMainMenu(NSApplication* nsapp,
                      id<NSApplicationDelegate> app_delegate,
                      const std::u16string& product_name,
                      bool is_pwa,
                      bool is_rtl) {
  AcceleratorsCocoa::CreateForPWA(is_pwa);

  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@""];
  for (auto* builder : {
           &BuildAppMenu,
           &BuildFileMenu,
           &BuildEditMenu,
           &BuildViewMenu,
           &BuildAssSpacesMenu,
           &BuildAssAgentsMenu,
           &BuildHistoryMenu,""",
    )

    browser_cmds_cc = os.path.join(
        src, "chrome", "browser", "ui", "browser_commands.cc"
    )
    patch_once(
        browser_cmds_cc,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        browser_cmds_cc,
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"\n#include "chrome/browser/ass_webui/ass_webui_common.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_once(
        browser_cmds_cc,
        "// Ass: scope Cmd+D bookmarks strictly to active Ass Profile.",
        """  bool was_bookmarked_by_user = bookmarks::IsBookmarkedByUser(model, url);
  bookmarks::AddIfNotBookmarked(model, url, title);
  bool is_bookmarked_by_user = bookmarks::IsBookmarkedByUser(model, url);""",
        """  // Ass: scope Cmd+D bookmarks strictly to active Ass Profile.
  Profile* bm_profile = browser->GetProfile();
  bool was_bookmarked_by_user = false;
  bool is_bookmarked_by_user = false;
  if (bm_profile && !bm_profile->IsOffTheRecord() && bm_profile->GetPrefs() &&
      model && model->loaded()) {
    const std::string active_profile_id =
        ass_webui::ResolveActiveSpaceProfileId(bm_profile->GetPrefs());
    const bookmarks::BookmarkNode* existing =
        ass_webui::FindBookmarkNodeForUrlInProfile(model, url,
                                                   active_profile_id);
    was_bookmarked_by_user = (existing != nullptr);
    if (!existing) {
      const bookmarks::BookmarkNode* parent = model->other_node();
      const bookmarks::BookmarkNode* added =
          model->AddNewURL(parent, parent->children().size(), title, url);
      ass_webui::SetBookmarkNodeProfileId(model, added, active_profile_id);
      is_bookmarked_by_user = (added != nullptr);
    } else {
      is_bookmarked_by_user = true;
    }
  } else {
    was_bookmarked_by_user = bookmarks::IsBookmarkedByUser(model, url);
    bookmarks::AddIfNotBookmarked(model, url, title);
    is_bookmarked_by_user = bookmarks::IsBookmarkedByUser(model, url);
  }""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::ToggleTabAudioMuted(",
        """void MuteSite(BrowserWindowInterface* browser) {
  browser->GetTabStripModel()->ExecuteContextMenuCommand(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::ContextMenuCommand::CommandToggleSiteMuted);
}

void MuteSiteForKeyboardFocusedTab(BrowserWindowInterface* browser) {
  if (!HasKeyboardFocusedTab(browser)) {
    return;
  }
  browser->GetTabStripModel()->ExecuteContextMenuCommand(
      *GetKeyboardFocusedTabIndex(browser),
      TabStripModel::ContextMenuCommand::CommandToggleSiteMuted);
}""",
        """void MuteSite(BrowserWindowInterface* browser) {
  if (!browser || !browser->GetTabStripModel()) {
    return;
  }
  if (content::WebContents* active =
          browser->GetTabStripModel()->GetActiveWebContents()) {
    ass_webui::ToggleTabAudioMuted(active);
  }
}

void MuteSiteForKeyboardFocusedTab(BrowserWindowInterface* browser) {
  if (!HasKeyboardFocusedTab(browser) || !browser->GetTabStripModel()) {
    return;
  }
  if (content::WebContents* wc = browser->GetTabStripModel()->GetWebContentsAt(
          *GetKeyboardFocusedTabIndex(browser))) {
    ass_webui::ToggleTabAudioMuted(wc);
  }
}""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::SelectAdjacentSpaceTab(browser, /*forward=*/true);",
        """void SelectNextTab(BrowserWindowInterface* browser,
                   TabStripUserGestureDetails gesture_detail) {
  base::RecordAction(UserMetricsAction("SelectNextTab"));
  browser->GetTabStripModel()->SelectNextTab(gesture_detail);
}

void SelectPreviousTab(BrowserWindowInterface* browser,
                       TabStripUserGestureDetails gesture_detail) {
  base::RecordAction(UserMetricsAction("SelectPrevTab"));
  browser->GetTabStripModel()->SelectPreviousTab(gesture_detail);
}

bool IsCtrlTabMruEnabled(BrowserWindowInterface* browser) {
  return base::FeatureList::IsEnabled(features::kCtrlTabMru) &&
         browser->GetProfile()->GetPrefs()->GetBoolean(prefs::kCtrlTabMru);
}""",
        """void SelectNextTab(BrowserWindowInterface* browser,
                   TabStripUserGestureDetails gesture_detail) {
  base::RecordAction(UserMetricsAction("SelectNextTab"));
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    ass_webui::SelectAdjacentSpaceTab(browser, /*forward=*/true);
    return;
  }
  browser->GetTabStripModel()->SelectNextTab(gesture_detail);
}

void SelectPreviousTab(BrowserWindowInterface* browser,
                       TabStripUserGestureDetails gesture_detail) {
  base::RecordAction(UserMetricsAction("SelectPrevTab"));
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    ass_webui::SelectAdjacentSpaceTab(browser, /*forward=*/false);
    return;
  }
  browser->GetTabStripModel()->SelectPreviousTab(gesture_detail);
}

bool IsCtrlTabMruEnabled(BrowserWindowInterface* browser) {
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    return false;
  }
  return base::FeatureList::IsEnabled(features::kCtrlTabMru) &&
         browser->GetProfile()->GetPrefs()->GetBoolean(prefs::kCtrlTabMru);
}""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::SelectSpaceTabBySlot(browser, index, /*last=*/false)",
        """void SelectNumberedTab(BrowserWindowInterface* browser,
                       int index,
                       TabStripUserGestureDetails gesture_detail) {
  TabStripModel* model = browser->GetTabStripModel();""",
        """void SelectNumberedTab(BrowserWindowInterface* browser,
                       int index,
                       TabStripUserGestureDetails gesture_detail) {
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
      ass_webui::SelectSpaceTabBySlot(browser, index, /*last=*/false)) {
    base::RecordAction(UserMetricsAction("SelectNumberedTab"));
    return;
  }
  TabStripModel* model = browser->GetTabStripModel();""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::SelectSpaceTabBySlot(browser, 0, /*last=*/true)",
        """void SelectLastTab(BrowserWindowInterface* browser,
                   TabStripUserGestureDetails gesture_detail) {
  TabStripModel* model = browser->GetTabStripModel();""",
        """void SelectLastTab(BrowserWindowInterface* browser,
                   TabStripUserGestureDetails gesture_detail) {
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
      ass_webui::SelectSpaceTabBySlot(browser, 0, /*last=*/true)) {
    base::RecordAction(UserMetricsAction("SelectLastTab"));
    return;
  }
  TabStripModel* model = browser->GetTabStripModel();""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::PrepareCloseActiveTabInSpace(browser);",
        """  if (only_active_split_tab_selected) {
    RecordTabCloseCount(1);
    active_tab->GetContents()->Close();
    return;
  }

#if !BUILDFLAG(IS_ANDROID)
  if (base::FeatureList::IsEnabled(
          contextual_tasks::kContextualTasksCloseTabExpandsSidePanel)) {
    ContextualTasksCloseButtonController* const close_button_controller =
        ContextualTasksCloseButtonController::From(browser);
    if (close_button_controller &&
        close_button_controller->ShouldShowCloseButton()) {
      close_button_controller->MaybeCloseTabExpandSidePanel();
      return;
    }
  }
#endif

  ToastController* toast_controller = ToastController::From(browser);
  if (!toast_controller) {
    CloseSelectedTabAndRecordTabCountMetric(browser);
    return;
  }

  const auto& selected_tabs =
      browser->GetTabStripModel()->selection_model().selected_tabs();
  bool all_selected_tabs_pinned = !selected_tabs.empty();
  for (const tabs::TabInterface* tab : selected_tabs) {
    if (!tab->IsPinned()) {
      all_selected_tabs_pinned = false;
      break;
    }
  }

  // If all selected tabs are pinned, show a confirmation toast if one isn't
  // already shown.
  if (all_selected_tabs_pinned &&
      toast_controller->GetCurrentToastId() != ToastId::kClosePinnedTab) {
    BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
    CHECK(browser_view);
    ui::Accelerator accelerator;
    CHECK(
        browser_view->GetAcceleratorForCommandId(IDC_CLOSE_TAB, &accelerator));

    ToastParams params(ToastId::kClosePinnedTab);
    params.body_string_replacement_params.emplace_back(
        accelerator.GetShortcutText());
    params.body_string_cardinality_param = selected_tabs.size();
    toast_controller->MaybeShowToast(std::move(params));
  } else {
    CloseSelectedTabAndRecordTabCountMetric(browser);
    if (all_selected_tabs_pinned) {""",
        """  if (only_active_split_tab_selected) {
    ass_webui::PrepareCloseActiveTabInSpace(browser);
    RecordTabCloseCount(1);
    active_tab->GetContents()->Close();
    return;
  }

#if !BUILDFLAG(IS_ANDROID)
  if (base::FeatureList::IsEnabled(
          contextual_tasks::kContextualTasksCloseTabExpandsSidePanel)) {
    ContextualTasksCloseButtonController* const close_button_controller =
        ContextualTasksCloseButtonController::From(browser);
    if (close_button_controller &&
        close_button_controller->ShouldShowCloseButton()) {
      close_button_controller->MaybeCloseTabExpandSidePanel();
      return;
    }
  }
#endif

  ToastController* toast_controller = ToastController::From(browser);
  if (!toast_controller) {
    ass_webui::PrepareCloseActiveTabInSpace(browser);
    CloseSelectedTabAndRecordTabCountMetric(browser);
    return;
  }

  const auto& selected_tabs =
      browser->GetTabStripModel()->selection_model().selected_tabs();
  bool all_selected_tabs_pinned = !selected_tabs.empty();
  for (const tabs::TabInterface* tab : selected_tabs) {
    if (!tab->IsPinned()) {
      all_selected_tabs_pinned = false;
      break;
    }
  }

  // If all selected tabs are pinned, show a confirmation toast if one isn't
  // already shown.
  if (all_selected_tabs_pinned &&
      toast_controller->GetCurrentToastId() != ToastId::kClosePinnedTab) {
    BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
    CHECK(browser_view);
    ui::Accelerator accelerator;
    CHECK(
        browser_view->GetAcceleratorForCommandId(IDC_CLOSE_TAB, &accelerator));

    ToastParams params(ToastId::kClosePinnedTab);
    params.body_string_replacement_params.emplace_back(
        accelerator.GetShortcutText());
    params.body_string_cardinality_param = selected_tabs.size();
    toast_controller->MaybeShowToast(std::move(params));
  } else {
    ass_webui::PrepareCloseActiveTabInSpace(browser);
    CloseSelectedTabAndRecordTabCountMetric(browser);
    if (all_selected_tabs_pinned) {""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::CanCloseOtherTabsInSpace(browser);",
        """bool CanCloseOtherTabs(const BrowserWindowInterface* browser) {
  return browser->GetTabStripModel()->IsContextMenuCommandEnabled(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::CommandCloseOtherTabs);
}""",
        """bool CanCloseOtherTabs(const BrowserWindowInterface* browser) {
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    return ass_webui::CanCloseOtherTabsInSpace(browser);
  }
  return browser->GetTabStripModel()->IsContextMenuCommandEnabled(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::CommandCloseOtherTabs);
}""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::ToggleTabPinnedAt(",
        """void PinTab(BrowserWindowInterface* browser) {
  browser->GetTabStripModel()->ExecuteContextMenuCommand(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::ContextMenuCommand::CommandTogglePinned);
}""",
        """void PinTab(BrowserWindowInterface* browser) {
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    ass_webui::ToggleTabPinnedAt(
        browser, browser->GetTabStripModel()->active_index());
    return;
  }
  browser->GetTabStripModel()->ExecuteContextMenuCommand(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::ContextMenuCommand::CommandTogglePinned);
}""",
    )
    patch_once(
        browser_cmds_cc,
        "ass_webui::CloseOtherTabsInSpace(browser);",
        """void CloseOtherTabs(BrowserWindowInterface* browser) {
  browser->GetTabStripModel()->ExecuteContextMenuCommand(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::CommandCloseOtherTabs);
}""",
        """void CloseOtherTabs(BrowserWindowInterface* browser) {
  if (browser &&
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL) {
    ass_webui::CloseOtherTabsInSpace(browser);
    return;
  }
  browser->GetTabStripModel()->ExecuteContextMenuCommand(
      browser->GetTabStripModel()->active_index(),
      TabStripModel::CommandCloseOtherTabs);
}""",
    )
    patch_once(
        browser_cmds_cc,
        "// Ass: ShowTabSearch opens Ass Command Bar.",
        """void ShowTabSearch(BrowserWindowInterface* browser) {
  if (organizer_panel::IsOrganizerPanelFeatureEnabled()) {""",
        """void ShowTabSearch(BrowserWindowInterface* browser) {
  // Ass: ShowTabSearch opens Ass Command Bar.
  if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser)) {
    if (bv->ass_sidebar_view()) {
      bv->ass_sidebar_view()->OpenCommandBar("navigate",
                                             /*prefill_url=*/false);
      return;
    }
  }
  if (organizer_panel::IsOrganizerPanelFeatureEnabled()) {""",
    )
    patch_once(
        browser_cmds_cc,
        "// Ass: vertical tab strip commands permanently disabled.",
        """void ToggleVerticalTabs(BrowserWindowInterface* browser) {
  tabs::VerticalTabStripStateController* controller =
      tabs::VerticalTabStripStateController::From(browser);
  if (!controller) {
    return;
  }
  controller->SetVerticalTabsEnabled(!controller->ShouldDisplayVerticalTabs());
}

void ToggleVerticalTabsExpandOnHover(BrowserWindowInterface* browser) {
  tabs::VerticalTabStripStateController* controller =
      tabs::VerticalTabStripStateController::From(browser);
  if (!controller) {
    return;
  }
  controller->SetExpandOnHoverEnabled(!controller->IsExpandOnHoverEnabled());
}

void ToggleCollapseVerticalTabs(BrowserWindowInterface* browser) {
  tabs::VerticalTabStripStateController* controller =
      tabs::VerticalTabStripStateController::From(browser);
  if (!controller) {
    return;
  }
  bool collapse = controller->GetCollapseState() ==
                  tabs::VerticalTabStripCollapseState::kExpanded;
  controller->RequestCollapse(collapse);
}""",
        """void ToggleVerticalTabs(BrowserWindowInterface* browser) {
  // Ass: vertical tab strip commands permanently disabled.
  (void)browser;
}

void ToggleVerticalTabsExpandOnHover(BrowserWindowInterface* browser) {
  (void)browser;
}

void ToggleCollapseVerticalTabs(BrowserWindowInterface* browser) {
  (void)browser;
}""",
    )
    patch_once(
        browser_cmds_cc,
        "// Ass: redirect FocusSearch away from hidden LocationBar.",
        """void FocusSearch(BrowserWindowInterface* browser) {
  // TODO(beng): replace this with FocusLocationBar
  base::RecordAction(UserMetricsAction("FocusSearch"));
  BrowserWindow::FromBrowser(browser)->GetLocationBar()->FocusSearch();
  ActivateWindowAfterFocusCommand(browser);
}""",
        """void FocusSearch(BrowserWindowInterface* browser) {
  // Ass: redirect FocusSearch away from hidden LocationBar.
  if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser)) {
    if (bv->ass_sidebar_view()) {
      bv->ass_sidebar_view()->FocusAddressBar();
      return;
    }
  }
}""",
    )

    patch_once(
        bcc_cc,
        "case IDC_ASS_TOGGLE_SIDEBAR:",
        """    case IDC_NEW_TAB: {
      // Ass: Cmd+T pops up the floating Command Bar in new_tab mode.""",
        """    case IDC_ASS_TOGGLE_SIDEBAR: {
      if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
        if (bv->ass_sidebar_view()) {
          bv->ass_sidebar_view()->ToggleCollapsed();
        }
      }
      break;
    }
    case IDC_ASS_COMMAND_BAR: {
      if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
        if (bv->ass_sidebar_view()) {
          bv->ass_sidebar_view()->OpenCommandBar("navigate",
                                                 /*prefill_url=*/false);
        }
      }
      break;
    }
    case IDC_ASS_COPY_CLEAN_URL: {
      if (ass_webui::CopyActiveTabCleanUrl(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->ShowToast("Clean URL copied");
          }
        }
      }
      break;
    }
    case IDC_ASS_COPY_FOR_AI: {
      if (ass_webui::CopyActiveTabForAi(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->ShowToast("Copied page for AI");
          }
        }
      }
      break;
    }
    case IDC_NEW_TAB: {
      // Ass: Cmd+T pops up the floating Command Bar in new_tab mode.""",
    )
    patch_once(
        bcc_cc,
        "case IDC_ASS_NEW_PROFILE_WINDOW:",
        """    case IDC_ASS_COPY_FOR_AI: {
      if (ass_webui::CopyActiveTabForAi(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->ShowToast("Copied page for AI");
          }
        }
      }
      break;
    }""",
        """    case IDC_ASS_COPY_FOR_AI: {
      if (ass_webui::CopyActiveTabForAi(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->ShowToast("Copied page for AI");
          }
        }
      }
      break;
    }
    case IDC_ASS_NEW_PROFILE_WINDOW: {
      if (ProfileManager* pm = g_browser_process->profile_manager()) {
        const std::u16string name =
            pm->GetProfileAttributesStorage().ChooseNameForNewProfile();
        ProfileManager::CreateMultiProfileAsync(
            name, /*icon_index=*/0, /*is_hidden=*/false,
            base::BindOnce([](Profile* new_profile) {
              if (!new_profile) {
                return;
              }
              if (PrefService* prefs = new_profile->GetPrefs()) {
                prefs->SetBoolean(ass_webui::kPrefWelcomeCompleted, true);
              }
              profiles::OpenBrowserWindowForProfile(
                  base::DoNothing(), /*always_create=*/true,
                  /*is_new_profile=*/false, /*open_command_line_urls=*/false,
                  new_profile);
            }));
      }
      break;
    }""",
    )
    patch_once(
        bcc_cc,
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/ass_webui/ass_spaces_store.h"\n#include "chrome/browser/ass_webui/ass_webui_common.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"',
    )
    patch_variants(
        bcc_cc,
        "// Ass: live draft Space preview on IDC_ASS_SPACE_CREATE.",
        [
            (
                """    case IDC_ASS_SPACE_CREATE: {
      // Ass: open Create Space studio without yanking the active tab or theme.
      if (profile() && !profile()->IsOffTheRecord() && profile()->GetPrefs() &&
          ass_webui::LoadSpacesList(profile()->GetPrefs()).size() < 12) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio("space-new", std::string());
          }
        }
      }
      break;
    }""",
                """    case IDC_ASS_SPACE_CREATE: {
      // Ass: live draft Space preview on IDC_ASS_SPACE_CREATE.
      if (ass_webui::BeginDraftSpace(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                    ass_webui::kDraftSpaceId);
          }
        }
      }
      break;
    }""",
            ),
            (
                """    case IDC_ASS_SPACE_CREATE: {
      // Ass: guard BeginDraftSpace and draft rename/icon.
      if (ass_webui::BeginDraftSpace(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                    ass_webui::kDraftSpaceId);
          }
        }
      }
      break;
    }""",
                """    case IDC_ASS_SPACE_CREATE: {
      // Ass: live draft Space preview on IDC_ASS_SPACE_CREATE.
      if (ass_webui::BeginDraftSpace(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                    ass_webui::kDraftSpaceId);
          }
        }
      }
      break;
    }""",
            ),
            (
                """    case IDC_ASS_SPACE_CREATE: {
      ass_webui::BeginDraftSpace(browser_);
      if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
        if (bv->ass_sidebar_view()) {
          bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                  ass_webui::kDraftSpaceId);
        }
      }
      break;
    }
    case IDC_ASS_SPACE_THEME: {
      ass_webui::OpenOrFocusAssPage(browser_, "theme");
      break;
    }
    case IDC_ASS_SPACE_RENAME:
    case IDC_ASS_SPACE_ICON: {
      if (profile() && !profile()->IsOffTheRecord() && profile()->GetPrefs()) {
        std::string active = ass_webui::NormalizeSpaceId(
            profile()->GetPrefs()->GetString(ass_webui::kPrefActiveSpace));
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio(
                "space-edit",
                active + (id == IDC_ASS_SPACE_RENAME ? "|focus=name"
                                                     : "|focus=icon"));
          }
        }
      }
      break;
    }""",
                """    case IDC_ASS_SPACE_CREATE: {
      // Ass: live draft Space preview on IDC_ASS_SPACE_CREATE.
      if (ass_webui::BeginDraftSpace(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                    ass_webui::kDraftSpaceId);
          }
        }
      }
      break;
    }
    case IDC_ASS_SPACE_THEME: {
      ass_webui::OpenOrFocusAssPage(browser_, "theme");
      break;
    }
    case IDC_ASS_SPACE_RENAME:
    case IDC_ASS_SPACE_ICON: {
      if (profile() && !profile()->IsOffTheRecord() && profile()->GetPrefs()) {
        std::string active = ass_webui::NormalizeSpaceId(
            profile()->GetPrefs()->GetString(ass_webui::kPrefActiveSpace));
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            if (active == ass_webui::kDraftSpaceId) {
              bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                      ass_webui::kDraftSpaceId);
            } else {
              bv->ass_sidebar_view()->OpenSpaceStudio(
                  "space-edit",
                  active + (id == IDC_ASS_SPACE_RENAME ? "|focus=name"
                                                       : "|focus=icon"));
            }
          }
        }
      }
      break;
    }""",
            ),
            (
                """    case IDC_ASS_COPY_FOR_AI: {
      if (ass_webui::CopyActiveTabForAi(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->ShowToast("Copied page for AI");
          }
        }
      }
      break;
    }""",
                """    case IDC_ASS_COPY_FOR_AI: {
      if (ass_webui::CopyActiveTabForAi(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->ShowToast("Copied page for AI");
          }
        }
      }
      break;
    }
    case IDC_ASS_SPACE_CREATE: {
      // Ass: live draft Space preview on IDC_ASS_SPACE_CREATE.
      if (ass_webui::BeginDraftSpace(browser_)) {
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                    ass_webui::kDraftSpaceId);
          }
        }
      }
      break;
    }
    case IDC_ASS_SPACE_THEME: {
      ass_webui::OpenOrFocusAssPage(browser_, "theme");
      break;
    }
    case IDC_ASS_SPACE_RENAME:
    case IDC_ASS_SPACE_ICON: {
      if (profile() && !profile()->IsOffTheRecord() && profile()->GetPrefs()) {
        std::string active = ass_webui::NormalizeSpaceId(
            profile()->GetPrefs()->GetString(ass_webui::kPrefActiveSpace));
        if (BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser_)) {
          if (bv->ass_sidebar_view()) {
            if (active == ass_webui::kDraftSpaceId) {
              bv->ass_sidebar_view()->OpenSpaceStudio("space-new",
                                                      ass_webui::kDraftSpaceId);
            } else {
              bv->ass_sidebar_view()->OpenSpaceStudio(
                  "space-edit",
                  active + (id == IDC_ASS_SPACE_RENAME ? "|focus=name"
                                                       : "|focus=icon"));
            }
          }
        }
      }
      break;
    }
    case IDC_ASS_SPACE_NEXT: {
      ass_webui::SelectAdjacentSpace(browser_, /*forward=*/true);
      break;
    }
    case IDC_ASS_SPACE_PREV: {
      ass_webui::SelectAdjacentSpace(browser_, /*forward=*/false);
      break;
    }
    case IDC_ASS_SPACE_SELECT_0:
    case IDC_ASS_SPACE_SELECT_1:
    case IDC_ASS_SPACE_SELECT_2:
    case IDC_ASS_SPACE_SELECT_3:
    case IDC_ASS_SPACE_SELECT_4:
    case IDC_ASS_SPACE_SELECT_5:
    case IDC_ASS_SPACE_SELECT_6:
    case IDC_ASS_SPACE_SELECT_7:
    case IDC_ASS_SPACE_SELECT_8:
    case IDC_ASS_SPACE_SELECT_9:
    case IDC_ASS_SPACE_SELECT_10:
    case IDC_ASS_SPACE_SELECT_11: {
      ass_webui::SelectSpaceByIndex(browser_, id - IDC_ASS_SPACE_SELECT_0);
      break;
    }""",
            ),
        ],
    )
    patch_once(
        bcc_cc,
        "// Ass: colliding Chromium commands disabled safely.",
        """    case IDC_HOME:
      Home(browser_, disposition);
      break;""",
        """    case IDC_HOME:
      // Ass: colliding Chromium commands disabled safely.
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_TOGGLE_VERTICAL_TABS:
      break;""",
        """    case IDC_TOGGLE_VERTICAL_TABS:
      ToggleVerticalTabs(browser_);
      break;
    case IDC_TOGGLE_VERTICAL_TABS_COLLAPSE:
#if !BUILDFLAG(IS_MAC)
      // On Mac, the logging for both the keyboard shortcut and the view menu
      // is handled in BrowserNativeWidgetMac::ExecuteCommand to correctly
      // distinguish between the two trigger sources.
      if (auto* controller =
              tabs::VerticalTabStripStateController::From(browser_)) {
        if (controller->IsCollapsed()) {
          base::RecordAction(base::UserMetricsAction(
              "VerticalTabs_TabStrip_KeyboardShortcutToggleUncollapsed"));
        } else {
          base::RecordAction(base::UserMetricsAction(
              "VerticalTabs_TabStrip_KeyboardShortcutToggleCollapsed"));
        }
      }
#endif  // !BUILDFLAG(IS_MAC)
      ToggleCollapseVerticalTabs(browser_);
      break;
    case IDC_VERTICAL_TABS_SEND_FEEDBACK:
      chrome::ShowFeedbackPage(browser_, feedback::kFeedbackSourceVerticalTabs,
                               /*description_template=*/"",
                               /*description_placeholder_text=*/"",
                               /*category_tag=*/"vertical_tabs",
                               /*extra_diagnostics=*/"");
      break;
    case IDC_TOGGLE_VERTICAL_TABS_EXPAND_ON_HOVER:
      ToggleVerticalTabsExpandOnHover(browser_);
      break;""",
        """    case IDC_TOGGLE_VERTICAL_TABS:
      break;
    case IDC_TOGGLE_VERTICAL_TABS_COLLAPSE:
    case IDC_VERTICAL_TABS_SEND_FEEDBACK:
    case IDC_TOGGLE_VERTICAL_TABS_EXPAND_ON_HOVER:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_NEW_ISOLATED_WINDOW:
      break;""",
        """    case IDC_NEW_ISOLATED_WINDOW:
      NewIncognitoWindow(profile());
      break;""",
        """    case IDC_NEW_ISOLATED_WINDOW:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_NEW_TAB_TO_RIGHT:
      break;""",
        """    case IDC_NEW_TAB_TO_RIGHT: {
      NewTabToRight(browser_);
      break;
    }""",
        """    case IDC_NEW_TAB_TO_RIGHT:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_SHOW_AS_TAB:
      break;""",
        """    case IDC_SHOW_AS_TAB:
      ConvertPopupToTabbedBrowser(browser_);
      break;""",
        """    case IDC_SHOW_AS_TAB:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_NEW_SPLIT_TAB:
      break;""",
        """    case IDC_NEW_SPLIT_TAB:
      if (!browser_->tab_strip_model()->GetActiveTab()->IsSplit()) {
        NewSplitTab(browser_, split_tabs::SplitTabLayout::kSideBySide,
                    split_tabs::SplitTabCreatedSource::kKeyboardShortcut);
      }
      break;
    case IDC_NAME_WINDOW:
      PromptToNameWindow(browser_);
      break;""",
        """    case IDC_NEW_SPLIT_TAB:
      break;
    case IDC_NAME_WINDOW:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_TOGGLE_FULLSCREEN_TOOLBAR:
      break;""",
        """    case IDC_TOGGLE_FULLSCREEN_TOOLBAR:
      chrome::ToggleAlwaysShowToolbarInFullscreen(browser_);
      break;""",
        """    case IDC_TOGGLE_FULLSCREEN_TOOLBAR:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_FOCUS_SEARCH:
      break;""",
        """    case IDC_FOCUS_SEARCH:
      base::RecordAction(base::UserMetricsAction("Accel_Focus_Search"));
      FocusSearch(browser_);
      break;""",
        """    case IDC_FOCUS_SEARCH:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_SHOW_BOOKMARK_BAR:
      break;""",
        """    case IDC_SHOW_BOOKMARK_BAR:
      ToggleBookmarkBar(browser_);
      break;
    case IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW:
      base::RecordAction(base::UserMetricsAction(
          "WrenchMenu_Bookmarks_AlwaysShowBookmarkBar"));
      SetBookmarkBarVisibilityState(
          browser_, bookmarks::BookmarkBarVisibilityState::kAlwaysShow);
      break;
    case IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_HIDE:
      base::RecordAction(base::UserMetricsAction(
          "WrenchMenu_Bookmarks_AlwaysHideBookmarkBar"));
      SetBookmarkBarVisibilityState(
          browser_, bookmarks::BookmarkBarVisibilityState::kAlwaysHide);
      break;
    case IDC_BOOKMARK_BAR_SUBMENU_ONLY_ON_NTP:
      base::RecordAction(base::UserMetricsAction(
          "WrenchMenu_Bookmarks_OnlyShowBookmarkBarOnNtp"));
      SetBookmarkBarVisibilityState(
          browser_, bookmarks::BookmarkBarVisibilityState::kOnlyShowOnNtp);
      break;
    case IDC_SHOW_FULL_URLS:
      ToggleShowFullURLs(browser_);
      break;
    case IDC_SHOW_GOOGLE_LENS_SHORTCUT:
      ToggleShowGoogleLensShortcut(browser_);
      break;
    case IDC_SHOW_AI_MODE_OMNIBOX_BUTTON:
      ToggleShowAiModeOmniboxButton(browser_);
      break;
    case IDC_SHOW_SEARCH_TOOLS:
      ToggleShowSearchTools(browser_);
      break;""",
        """    case IDC_SHOW_BOOKMARK_BAR:
      break;
    case IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW:
    case IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_HIDE:
    case IDC_BOOKMARK_BAR_SUBMENU_ONLY_ON_NTP:
    case IDC_SHOW_FULL_URLS:
    case IDC_SHOW_GOOGLE_LENS_SHORTCUT:
    case IDC_SHOW_AI_MODE_OMNIBOX_BUTTON:
    case IDC_SHOW_SEARCH_TOOLS:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_SHOW_AVATAR_MENU:
      break;""",
        """    case IDC_SHOW_AVATAR_MENU:
      ShowAvatarMenu(browser_);
      break;""",
        """    case IDC_SHOW_AVATAR_MENU:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_ROUTE_MEDIA:
      break;""",
        """    case IDC_ROUTE_MEDIA:
      RouteMediaInvokedFromAppMenu(browser_);
      break;""",
        """    case IDC_ROUTE_MEDIA:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_WINDOW_GROUP_TAB:
      break;""",
        """    case IDC_WINDOW_GROUP_TAB:
      GroupTab(browser_);
      break;

    // Tab group commands.
    case IDC_FOCUS_NEXT_TAB_GROUP:
      if (base::i18n::IsRTL()) {
        FocusPreviousTabGroup(browser_);
      } else {
        FocusNextTabGroup(browser_);
      }
      base::UmaHistogramEnumeration("TabGroups.Shortcuts",
                                    TabGroupShortcut::kFocusNextTabGroup);
      break;
    case IDC_FOCUS_PREV_TAB_GROUP:
      if (base::i18n::IsRTL()) {
        FocusNextTabGroup(browser_);
      } else {
        FocusPreviousTabGroup(browser_);
      }
      base::UmaHistogramEnumeration("TabGroups.Shortcuts",
                                    TabGroupShortcut::kFocusPrevTabGroup);
      break;
    case IDC_CLOSE_TAB_GROUP:
      CloseTabGroup(browser_);
      base::UmaHistogramEnumeration("TabGroups.Shortcuts",
                                    TabGroupShortcut::kCloseTabGroup);
      break;
    case IDC_CREATE_NEW_TAB_GROUP:
      CreateNewTabGroup(browser_);
      base::UmaHistogramEnumeration("TabGroups.Shortcuts",
                                    TabGroupShortcut::kCreateNewTabGroup);
      break;
    case IDC_ADD_NEW_TAB_TO_GROUP:
      AddNewTabToGroup(browser_);
      base::UmaHistogramEnumeration("TabGroups.Shortcuts",
                                    TabGroupShortcut::kAddNewTabToGroup);
      break;
    case IDC_GROUP_UNGROUPED_TABS:
      GroupAllUngroupedTabs(browser_);
      base::RecordAction(
          base::UserMetricsAction("TabGroups_GroupAllUngroupedTabs"));
      break;
    case IDC_ADD_NEW_TAB_RECENT_GROUP:
      AddNewTabToRecentGroup(browser_);
      break;
    case IDC_WINDOW_CLOSE_TABS_TO_RIGHT:
      CloseTabsToRight(browser_);
      break;""",
        """    case IDC_WINDOW_GROUP_TAB:
      break;
    case IDC_FOCUS_NEXT_TAB_GROUP:
    case IDC_FOCUS_PREV_TAB_GROUP:
    case IDC_CLOSE_TAB_GROUP:
    case IDC_CREATE_NEW_TAB_GROUP:
    case IDC_ADD_NEW_TAB_TO_GROUP:
    case IDC_GROUP_UNGROUPED_TABS:
    case IDC_ADD_NEW_TAB_RECENT_GROUP:
    case IDC_WINDOW_CLOSE_TABS_TO_RIGHT:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_PIN_TARGET_TAB:
      break;""",
        """    case IDC_PIN_TARGET_TAB:
      PinKeyboardFocusedTab(browser_);
      break;""",
        """    case IDC_PIN_TARGET_TAB:
      break;""",
    )
    patch_once(
        bcc_cc,
        """    case IDC_SHOW_READING_MODE:
      break;""",
        """    case IDC_SHOW_READING_MODE: {
      // Yes. This is a separate feature from the reading list.
      read_anything::ReadAnythingEntryPointController::ShowUI(
          browser_, read_anything::mojom::ReadAnythingOpenTrigger::kAppMenu);
      break;
    }

    case IDC_SHOW_READING_MODE_KEYBOARD: {
      read_anything::ReadAnythingEntryPointController::ToggleUI(
          browser_,
          read_anything::mojom::ReadAnythingOpenTrigger::kKeyboardShortcut);
      break;
    }

    case IDC_SHOW_CUSTOMIZE_CHROME_SIDE_PANEL: {
      ShowCustomizeChromeSidePanel(SidePanelOpenTrigger::kAppMenu,
                                   CustomizeChromeSection::kAppearance);
      break;
    }

    case IDC_SHOW_CUSTOMIZE_CHROME_TOOLBAR: {
      ShowCustomizeChromeSidePanel(SidePanelOpenTrigger::kAppMenu,
                                   CustomizeChromeSection::kToolbar);
      break;
    }""",
        """    case IDC_SHOW_READING_MODE:
      break;
    case IDC_SHOW_READING_MODE_KEYBOARD:
    case IDC_SHOW_CUSTOMIZE_CHROME_SIDE_PANEL:
    case IDC_SHOW_CUSTOMIZE_CHROME_TOOLBAR:
      break;""",
    )
    patch_once(
        bcc_cc,
        "// Ass: disable tab-group and omnibox-chrome commands in InitCommandState.",
        """  // Tab group commands
  command_updater_->UpdateCommandEnabled(IDC_ADD_NEW_TAB_TO_GROUP, true);
  command_updater_->UpdateCommandEnabled(IDC_CREATE_NEW_TAB_GROUP, true);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_NEXT_TAB_GROUP, true);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_PREV_TAB_GROUP, true);
  command_updater_->UpdateCommandEnabled(IDC_CLOSE_TAB_GROUP, true);
  command_updater_->UpdateCommandEnabled(IDC_GROUP_UNGROUPED_TABS, true);
  command_updater_->UpdateCommandEnabled(IDC_ADD_NEW_TAB_RECENT_GROUP, true);

  // Omnibox commands
  command_updater_->UpdateCommandEnabled(IDC_SHOW_FULL_URLS, true);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_GOOGLE_LENS_SHORTCUT, true);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_SEARCH_TOOLS, true);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_AI_MODE_OMNIBOX_BUTTON, true);""",
        """  // Ass: disable tab-group and omnibox-chrome commands in InitCommandState.
  command_updater_->UpdateCommandEnabled(IDC_ADD_NEW_TAB_TO_GROUP, false);
  command_updater_->UpdateCommandEnabled(IDC_CREATE_NEW_TAB_GROUP, false);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_NEXT_TAB_GROUP, false);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_PREV_TAB_GROUP, false);
  command_updater_->UpdateCommandEnabled(IDC_CLOSE_TAB_GROUP, false);
  command_updater_->UpdateCommandEnabled(IDC_GROUP_UNGROUPED_TABS, false);
  command_updater_->UpdateCommandEnabled(IDC_ADD_NEW_TAB_RECENT_GROUP, false);

  // Omnibox commands
  command_updater_->UpdateCommandEnabled(IDC_SHOW_FULL_URLS, false);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_GOOGLE_LENS_SHORTCUT, false);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_SEARCH_TOOLS, false);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_AI_MODE_OMNIBOX_BUTTON, false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_TOGGLE_VERTICAL_TABS, false);",
        """  command_updater_->UpdateCommandEnabled(IDC_NAME_WINDOW, true);
  command_updater_->UpdateCommandEnabled(IDC_TOGGLE_VERTICAL_TABS, true);
  command_updater_->UpdateCommandEnabled(IDC_VERTICAL_TABS_SEND_FEEDBACK, true);
  command_updater_->UpdateCommandEnabled(
      IDC_TOGGLE_VERTICAL_TABS_EXPAND_ON_HOVER, true);
  command_updater_->UpdateCommandEnabled(IDC_TOGGLE_VERTICAL_TABS_COLLAPSE,
                                         true);""",
        """  command_updater_->UpdateCommandEnabled(IDC_NAME_WINDOW, false);
  command_updater_->UpdateCommandEnabled(IDC_TOGGLE_VERTICAL_TABS, false);
  command_updater_->UpdateCommandEnabled(IDC_VERTICAL_TABS_SEND_FEEDBACK, false);
  command_updater_->UpdateCommandEnabled(
      IDC_TOGGLE_VERTICAL_TABS_EXPAND_ON_HOVER, false);
  command_updater_->UpdateCommandEnabled(IDC_TOGGLE_VERTICAL_TABS_COLLAPSE,
                                         false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_SHOW_READING_MODE_KEYBOARD, false);",
        """  command_updater_->UpdateCommandEnabled(IDC_SHOW_READING_MODE, true);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_READING_MODE_KEYBOARD, true);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_CUSTOMIZE_CHROME_SIDE_PANEL,
                                         true);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_CUSTOMIZE_CHROME_TOOLBAR,
                                         true);""",
        """  command_updater_->UpdateCommandEnabled(IDC_SHOW_READING_MODE, false);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_READING_MODE_KEYBOARD, false);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_CUSTOMIZE_CHROME_SIDE_PANEL,
                                         false);
  command_updater_->UpdateCommandEnabled(IDC_SHOW_CUSTOMIZE_CHROME_TOOLBAR,
                                         false);""",
    )
    patch_once(
        bcc_cc,
        "// Ass: disable Avatar menu and Home commands.",
        """#if BUILDFLAG(IS_CHROMEOS)
  command_updater_->UpdateCommandEnabled(IDC_TAKE_SCREENSHOT, true);
  // Chrome OS uses the system tray menu to handle multi-profiles. Avatar menu
  // is only required in incognito mode.
  command_updater_->UpdateCommandEnabled(
      IDC_SHOW_AVATAR_MENU, /*state=*/profile()->IsIncognitoProfile());
#else
  command_updater_->UpdateCommandEnabled(IDC_SHOW_AVATAR_MENU,
                                         /*state=*/normal_window);
#endif
  command_updater_->UpdateCommandEnabled(IDC_CARET_BROWSING_TOGGLE, true);
  // Navigation commands
  command_updater_->UpdateCommandEnabled(
      IDC_HOME,
      normal_window ||
          browser_->GetType() == BrowserWindowInterface::Type::TYPE_APP ||
          browser_->GetType() == BrowserWindowInterface::Type::TYPE_APP_POPUP);""",
        """#if BUILDFLAG(IS_CHROMEOS)
  command_updater_->UpdateCommandEnabled(IDC_TAKE_SCREENSHOT, true);
#endif
  // Ass: disable Avatar menu and Home commands.
  command_updater_->UpdateCommandEnabled(IDC_SHOW_AVATAR_MENU, false);
  command_updater_->UpdateCommandEnabled(IDC_CARET_BROWSING_TOGGLE, true);
  command_updater_->UpdateCommandEnabled(IDC_HOME, false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_ASS_TOGGLE_SIDEBAR, normal_window);",
        """  command_updater_->UpdateCommandEnabled(IDC_NEW_TAB_TO_RIGHT, supports_tabs);""",
        """  command_updater_->UpdateCommandEnabled(IDC_NEW_TAB_TO_RIGHT, false);
  command_updater_->UpdateCommandEnabled(IDC_ASS_TOGGLE_SIDEBAR, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_ASS_COMMAND_BAR, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_CLEAN_URL, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_FOR_AI, normal_window);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_CREATE,",
        "  command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_FOR_AI, normal_window);",
        """  command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_FOR_AI, normal_window);
  const bool space_cmds_enabled =
      normal_window && !profile()->IsOffTheRecord();
  command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_CREATE,
                                         space_cmds_enabled);
  command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_THEME,
                                         space_cmds_enabled);
  command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_RENAME,
                                         space_cmds_enabled);
  command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_ICON,
                                         space_cmds_enabled);
  command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_NEXT,
                                         space_cmds_enabled);
  command_updater_->UpdateCommandEnabled(IDC_ASS_SPACE_PREV,
                                         space_cmds_enabled);
  for (int sid = IDC_ASS_SPACE_SELECT_0; sid <= IDC_ASS_SPACE_SELECT_11;
       ++sid) {
    command_updater_->UpdateCommandEnabled(sid, space_cmds_enabled);
  }""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW,",
        """  for (int sid = IDC_ASS_SPACE_SELECT_0; sid <= IDC_ASS_SPACE_SELECT_11;
       ++sid) {
    command_updater_->UpdateCommandEnabled(sid, space_cmds_enabled);
  }""",
        """  for (int sid = IDC_ASS_SPACE_SELECT_0; sid <= IDC_ASS_SPACE_SELECT_11;
       ++sid) {
    command_updater_->UpdateCommandEnabled(sid, space_cmds_enabled);
  }
  command_updater_->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW,
                                         normal_window);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_TABS_TO_RIGHT, false);",
        """  command_updater_->UpdateCommandEnabled(IDC_WINDOW_MUTE_SITE, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_PIN_TAB, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_GROUP_TAB, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_TABS_TO_RIGHT,
                                         normal_window);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_OTHER_TABS,
                                         normal_window);""",
        """  command_updater_->UpdateCommandEnabled(IDC_WINDOW_MUTE_SITE, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_PIN_TAB, normal_window);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_GROUP_TAB, false);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_TABS_TO_RIGHT, false);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_OTHER_TABS,
                                         normal_window);""",
    )
    patch_once(
        bcc_cc,
        "command_updater->UpdateCommandEnabled(IDC_NEW_ISOLATED_WINDOW, false);",
        """  command_updater->UpdateCommandEnabled(
      IDC_NEW_ISOLATED_WINDOW,
      IncognitoModePrefs::IsIncognitoTypeAllowed(
          profile, IncognitoModePrefs::IncognitoModeType::kEnterprise));""",
        """  command_updater->UpdateCommandEnabled(IDC_NEW_ISOLATED_WINDOW, false);""",
    )
    patch_variants(
        bcc_cc,
        "// Ass: disable copy/pin commands on blank ass://start and Incognito.",
        [
            (
                """  command_updater_->UpdateCommandEnabled(IDC_WINDOW_PIN_TAB, is_normal);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_GROUP_TAB, false);""",
                """  // Ass: disable copy/pin commands on blank ass://start and Incognito.
  const bool ass_on_blank_start =
      current_web_contents &&
      ass_webui::IsAssBlankStartUrl(current_web_contents->GetVisibleURL());
  command_updater_->UpdateCommandEnabled(
      IDC_WINDOW_PIN_TAB,
      is_normal && !profile()->IsOffTheRecord() && !ass_on_blank_start);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_GROUP_TAB, false);
  if (is_normal) {
    const GURL& active_url = current_web_contents->GetVisibleURL();
    const bool has_copyable_url =
        !ass_on_blank_start && active_url.is_valid() && !active_url.is_empty();
    command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_CLEAN_URL,
                                           has_copyable_url);
    command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_FOR_AI,
                                           has_copyable_url);
  }""",
            ),
            (
                """  command_updater_->UpdateCommandEnabled(IDC_WINDOW_PIN_TAB, is_normal);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_GROUP_TAB, is_normal);""",
                """  // Ass: disable copy/pin commands on blank ass://start and Incognito.
  const bool ass_on_blank_start =
      current_web_contents &&
      ass_webui::IsAssBlankStartUrl(current_web_contents->GetVisibleURL());
  command_updater_->UpdateCommandEnabled(
      IDC_WINDOW_PIN_TAB,
      is_normal && !profile()->IsOffTheRecord() && !ass_on_blank_start);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_GROUP_TAB, false);
  if (is_normal) {
    const GURL& active_url = current_web_contents->GetVisibleURL();
    const bool has_copyable_url =
        !ass_on_blank_start && active_url.is_valid() && !active_url.is_empty();
    command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_CLEAN_URL,
                                           has_copyable_url);
    command_updater_->UpdateCommandEnabled(IDC_ASS_COPY_FOR_AI,
                                           has_copyable_url);
  }""",
            ),
        ],
    )
    patch_once(
        bcc_cc,
        "// Ass: keep Bookmark Bar disabled.",
        """  command_updater_->UpdateCommandEnabled(
      IDC_SHOW_BOOKMARK_BAR,
      common_enabled && !profile()->GetPrefs()->IsManagedPreference(
                            bookmarks::prefs::kShowBookmarkBar));
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU,
                                         common_enabled);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW,
                                         visibility_commands_enabled);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_HIDE,
                                         visibility_commands_enabled);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU_ONLY_ON_NTP,
                                         visibility_commands_enabled);""",
        """  // Ass: keep Bookmark Bar disabled.
  (void)common_enabled;
  (void)visibility_commands_enabled;
  command_updater_->UpdateCommandEnabled(IDC_SHOW_BOOKMARK_BAR, false);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU, false);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW,
                                         false);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_HIDE,
                                         false);
  command_updater_->UpdateCommandEnabled(IDC_BOOKMARK_BAR_SUBMENU_ONLY_ON_NTP,
                                         false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_SHOW_AS_TAB, false);",
        """  command_updater_->UpdateCommandEnabled(
      IDC_SHOW_AS_TAB,
      browser_->GetType() != BrowserWindowInterface::Type::TYPE_NORMAL &&
          !is_fullscreen &&
          browser_->GetType() != BrowserWindowInterface::Type::TYPE_DEVTOOLS &&
          browser_->GetType() != BrowserWindowInterface::Type::TYPE_FLOATING);

  // Focus various bits of UI
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_TOOLBAR, show_main_ui);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_LOCATION, show_location_bar);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_SEARCH, show_main_ui);""",
        """  command_updater_->UpdateCommandEnabled(IDC_SHOW_AS_TAB, false);

  // Focus various bits of UI
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_TOOLBAR, show_main_ui);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_LOCATION, show_location_bar);
  command_updater_->UpdateCommandEnabled(IDC_FOCUS_SEARCH, false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_TOGGLE_FULLSCREEN_TOOLBAR, false);",
        """  command_updater_->UpdateCommandEnabled(IDC_TOGGLE_FULLSCREEN_TOOLBAR,
                                         fullscreen_enabled);""",
        """  command_updater_->UpdateCommandEnabled(IDC_TOGGLE_FULLSCREEN_TOOLBAR, false);""",
    )
    patch_once(
        bcc_cc,
        "UpdateCommandAndActionEnabled(IDC_ROUTE_MEDIA, kActionRouteMedia, false);",
        """  UpdateCommandAndActionEnabled(IDC_ROUTE_MEDIA, kActionRouteMedia,
                                CanRouteMedia(browser_));""",
        """  UpdateCommandAndActionEnabled(IDC_ROUTE_MEDIA, kActionRouteMedia, false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_PIN_TARGET_TAB, false);",
        """  command_updater_->UpdateCommandEnabled(
      IDC_PIN_TARGET_TAB, normal_window && target_index.has_value());
  command_updater_->UpdateCommandEnabled(
      IDC_GROUP_TARGET_TAB, normal_window && target_index.has_value());""",
        """  command_updater_->UpdateCommandEnabled(IDC_PIN_TARGET_TAB, false);
  command_updater_->UpdateCommandEnabled(IDC_GROUP_TARGET_TAB, false);""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_NEW_SPLIT_TAB, false);",
        """  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_TABS_TO_RIGHT,
                                         CanCloseTabsToRight(browser_));
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_OTHER_TABS,
                                         CanCloseOtherTabs(browser_));
  command_updater_->UpdateCommandEnabled(IDC_MOVE_TAB_TO_NEW_WINDOW,
                                         CanMoveActiveTabToNewWindow(browser_));
  command_updater_->UpdateCommandEnabled(
      IDC_NEW_SPLIT_TAB,
      browser_->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL);
  command_updater_->UpdateCommandEnabled(IDC_GROUP_UNGROUPED_TABS,
                                         CanGroupAllUngroupedTabs(browser_));""",
        """  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_TABS_TO_RIGHT, false);
  command_updater_->UpdateCommandEnabled(IDC_WINDOW_CLOSE_OTHER_TABS,
                                         CanCloseOtherTabs(browser_));
  command_updater_->UpdateCommandEnabled(IDC_MOVE_TAB_TO_NEW_WINDOW,
                                         CanMoveActiveTabToNewWindow(browser_));
  command_updater_->UpdateCommandEnabled(IDC_NEW_SPLIT_TAB, false);
  command_updater_->UpdateCommandEnabled(IDC_GROUP_UNGROUPED_TABS, false);""",
    )

    patch_variants(
        bnw_mac,
        '#include "chrome/browser/ass_webui/ass_webui_common.h"',
        [
            (
                '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
                '#include "chrome/browser/ass_webui/ass_webui_common.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"\n#include "content/public/browser/web_contents.h"',
            ),
            (
                '#include "chrome/app/chrome_command_ids.h"',
                '#include "chrome/app/chrome_command_ids.h"\n#include "chrome/browser/ass_webui/ass_webui_common.h"\n#include "chrome/browser/ass_webui/ass_webui_controller.h"\n#include "content/public/browser/web_contents.h"',
            ),
        ],
    )
    patch_variants(
        bnw_mac,
        "// Ass: per-tab & OTR command validation.",
        [
            (
                """    case IDC_ASS_COPY_CLEAN_URL:
    case IDC_ASS_COPY_FOR_AI:
    case IDC_ASS_SPACE_CREATE:
    case IDC_ASS_SPACE_THEME:
    case IDC_ASS_SPACE_RENAME:
    case IDC_ASS_SPACE_ICON:
    case IDC_ASS_SPACE_NEXT:
    case IDC_ASS_SPACE_PREV:
    case IDC_ASS_SPACE_SELECT_0:
    case IDC_ASS_SPACE_SELECT_1:
    case IDC_ASS_SPACE_SELECT_2:
    case IDC_ASS_SPACE_SELECT_3:
    case IDC_ASS_SPACE_SELECT_4:
    case IDC_ASS_SPACE_SELECT_5:
    case IDC_ASS_SPACE_SELECT_6:
    case IDC_ASS_SPACE_SELECT_7:
    case IDC_ASS_SPACE_SELECT_8:
    case IDC_ASS_SPACE_SELECT_9:
    case IDC_ASS_SPACE_SELECT_10:
    case IDC_ASS_SPACE_SELECT_11:
    case IDC_WINDOW_MUTE_SITE:
    case IDC_WINDOW_PIN_TAB: {""",
                """    case IDC_ASS_COPY_CLEAN_URL:
    case IDC_ASS_COPY_FOR_AI: {
      // Ass: per-tab & OTR command validation.
      content::WebContents* active =
          browser->GetTabStripModel()
              ? browser->GetTabStripModel()->GetActiveWebContents()
              : nullptr;
      if (!active || ass_webui::IsAssBlankStartUrl(active->GetVisibleURL())) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }
    case IDC_ASS_SPACE_CREATE:
    case IDC_ASS_SPACE_THEME:
    case IDC_ASS_SPACE_RENAME:
    case IDC_ASS_SPACE_ICON:
    case IDC_ASS_SPACE_NEXT:
    case IDC_ASS_SPACE_PREV:
    case IDC_ASS_SPACE_SELECT_0:
    case IDC_ASS_SPACE_SELECT_1:
    case IDC_ASS_SPACE_SELECT_2:
    case IDC_ASS_SPACE_SELECT_3:
    case IDC_ASS_SPACE_SELECT_4:
    case IDC_ASS_SPACE_SELECT_5:
    case IDC_ASS_SPACE_SELECT_6:
    case IDC_ASS_SPACE_SELECT_7:
    case IDC_ASS_SPACE_SELECT_8:
    case IDC_ASS_SPACE_SELECT_9:
    case IDC_ASS_SPACE_SELECT_10:
    case IDC_ASS_SPACE_SELECT_11: {
      if (browser->GetProfile()->IsOffTheRecord()) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }
    case IDC_WINDOW_PIN_TAB: {
      content::WebContents* active =
          browser->GetTabStripModel()
              ? browser->GetTabStripModel()->GetActiveWebContents()
              : nullptr;
      if (browser->GetProfile()->IsOffTheRecord() || !active ||
          ass_webui::IsAssBlankStartUrl(active->GetVisibleURL())) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }
    case IDC_WINDOW_MUTE_SITE: {""",
            ),
            (
                """    case IDC_WINDOW_MUTE_SITE:
    case IDC_WINDOW_PIN_TAB: {""",
                """    case IDC_ASS_COPY_CLEAN_URL:
    case IDC_ASS_COPY_FOR_AI: {
      // Ass: per-tab & OTR command validation.
      content::WebContents* active =
          browser->GetTabStripModel()
              ? browser->GetTabStripModel()->GetActiveWebContents()
              : nullptr;
      if (!active || ass_webui::IsAssBlankStartUrl(active->GetVisibleURL())) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }
    case IDC_ASS_SPACE_CREATE:
    case IDC_ASS_SPACE_THEME:
    case IDC_ASS_SPACE_RENAME:
    case IDC_ASS_SPACE_ICON:
    case IDC_ASS_SPACE_NEXT:
    case IDC_ASS_SPACE_PREV:
    case IDC_ASS_SPACE_SELECT_0:
    case IDC_ASS_SPACE_SELECT_1:
    case IDC_ASS_SPACE_SELECT_2:
    case IDC_ASS_SPACE_SELECT_3:
    case IDC_ASS_SPACE_SELECT_4:
    case IDC_ASS_SPACE_SELECT_5:
    case IDC_ASS_SPACE_SELECT_6:
    case IDC_ASS_SPACE_SELECT_7:
    case IDC_ASS_SPACE_SELECT_8:
    case IDC_ASS_SPACE_SELECT_9:
    case IDC_ASS_SPACE_SELECT_10:
    case IDC_ASS_SPACE_SELECT_11: {
      if (browser->GetProfile()->IsOffTheRecord()) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }
    case IDC_WINDOW_PIN_TAB: {
      content::WebContents* active =
          browser->GetTabStripModel()
              ? browser->GetTabStripModel()->GetActiveWebContents()
              : nullptr;
      if (browser->GetProfile()->IsOffTheRecord() || !active ||
          ass_webui::IsAssBlankStartUrl(active->GetVisibleURL())) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }
    case IDC_WINDOW_MUTE_SITE: {""",
            ),
        ],
    )
    patch_once(
        bnw_mac,
        "case IDC_ASS_TOGGLE_SIDEBAR:",
        """  switch (tag) {""",
        """  switch (tag) {
    case IDC_ASS_TOGGLE_SIDEBAR:
    case IDC_ASS_COMMAND_BAR: {
      PrefService* prefs = browser->GetProfile()->GetPrefs();
      const bool is_key = NSApp.currentEvent &&
                          NSApp.currentEvent.type == NSEventTypeKeyDown;
      const char* key = (tag == IDC_ASS_TOGGLE_SIDEBAR)
                            ? ass_webui::kPrefShortcutSidebar
                            : ass_webui::kPrefShortcutCommandBar;
      if (is_key && prefs && prefs->FindPreference(key) &&
          !prefs->GetBoolean(key)) {
        result->enable = false;
      } else {
        result->enable &= ![AppController.sharedController keyWindowIsModal];
      }
      break;
    }""",
    )
    patch_once(
        bnw_mac,
        "// Ass: ignore vertical tabs & stock NewSplitTab in BrowserNativeWidgetMac.",
        """  if (command == IDC_TOGGLE_VERTICAL_TABS) {
    if (auto* controller =
            tabs::VerticalTabStripStateController::From(browser)) {
      const bool is_vertical = !controller->ShouldDisplayVerticalTabs();
      tabs::RecordVerticalTabStripModeChanged(
          is_vertical, tabs::VerticalTabStripEntryPoint::kMacViewMenu);
    }
  } else if (command == IDC_TOGGLE_VERTICAL_TABS_COLLAPSE) {
    if (auto* controller =
            tabs::VerticalTabStripStateController::From(browser)) {
      const bool is_view_menu = IsCommandTriggeredFromMacMenu(
          IDC_VIEW_MENU, IDC_TOGGLE_VERTICAL_TABS_COLLAPSE);

      if (is_view_menu) {
        if (controller->IsCollapsed()) {
          base::RecordAction(base::UserMetricsAction(
              "VerticalTabs_TabStrip_ViewMenuToggleUncollapsed"));
        } else {
          base::RecordAction(base::UserMetricsAction(
              "VerticalTabs_TabStrip_ViewMenuToggleCollapsed"));
        }
      } else {
        if (controller->IsCollapsed()) {
          base::RecordAction(base::UserMetricsAction(
              "VerticalTabs_TabStrip_KeyboardShortcutToggleUncollapsed"));
        } else {
          base::RecordAction(base::UserMetricsAction(
              "VerticalTabs_TabStrip_KeyboardShortcutToggleCollapsed"));
        }
      }
    }
  } else if (command == IDC_NEW_SPLIT_TAB) {
    const bool is_tab_menu =
        IsCommandTriggeredFromMacMenu(IDC_TAB_MENU, IDC_NEW_SPLIT_TAB);

    split_tabs::SplitTabCreatedSource source =
        is_tab_menu ? split_tabs::SplitTabCreatedSource::kMacMenuBar
                    : split_tabs::SplitTabCreatedSource::kKeyboardShortcut;

    if (!browser->tab_strip_model()->GetActiveTab()->IsSplit()) {
      chrome::NewSplitTab(browser, split_tabs::SplitTabLayout::kSideBySide,
                          source);
      return true;
    }
  } else if (command == IDC_CLEAR_BROWSING_DATA) {""",
        """  // Ass: ignore vertical tabs & stock NewSplitTab in BrowserNativeWidgetMac.
  if (command == IDC_TOGGLE_VERTICAL_TABS ||
      command == IDC_TOGGLE_VERTICAL_TABS_COLLAPSE ||
      command == IDC_NEW_SPLIT_TAB) {
    (void)&IsCommandTriggeredFromMacMenu;
    return false;
  } else if (command == IDC_CLEAR_BROWSING_DATA) {""",
    )

    patch_once(
        ba_cc,
        "// Ass: TabSearch calls ShowTabSearch -> Ass Command Bar; vertical tab actions disabled.",
        """  root_action_item_->AddChild(
      ChromeMenuAction(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                chrome::ShowTabSearch(bwi);
              },
              bwi),
          kActionTabSearch, IDS_TAB_SEARCH_MENU, IDS_TAB_SEARCH_MENU,
          organizer_panel::IsOrganizerPanelFeatureEnabled()
              ? (features::IsRoundedIconsEnabled() ? kManageSearchIcon
                                                   : kTabSearchTabStripOldIcon)
              : (features::IsRoundedIconsEnabled()
                     ? vector_icons::kKeyboardArrowDownIcon
                     : vector_icons::kExpandMoreOldIcon))
          .SetProperty(
              actions::kActionItemPinnableKey,
              static_cast<std::underlying_type_t<actions::ActionPinnableState>>(
                  actions::ActionPinnableState::kNotPinnable))
          .SetAccelerator(GetAcceleratorForCommandId(IDC_TAB_SEARCH))
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                if (context.GetProperty(chrome::kActionInvocationSourceKey) ==
                    chrome::ActionInvocationSource::kAppMenu) {
                  tabs::RecordVerticalTabStripModeChanged(
                      !tabs::VerticalTabStripStateController::From(bwi)
                           ->ShouldDisplayVerticalTabs(),
                      tabs::VerticalTabStripEntryPoint::kAppMenu);
                }
                chrome::ToggleVerticalTabs(bwi);
              },
              bwi))
          .SetActionId(kActionToggleVerticalTabs)
          .SetText(l10n_util::GetStringUTF16(IDS_SWITCH_TO_VERTICAL_TAB))
          .SetTooltipText(l10n_util::GetStringUTF16(IDS_SWITCH_TO_VERTICAL_TAB))
          .SetImage(ui::ImageModel::FromVectorIcon(
              features::IsRoundedIconsEnabled() ? kDockToRightIcon
                                                : kDockToLeftOldIcon))
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                chrome::ToggleVerticalTabsExpandOnHover(bwi);
              },
              bwi))
          .SetActionId(kActionToggleVerticalTabsExpandOnHover)
          .SetText(l10n_util::GetStringUTF16(
              IDS_VERTICAL_TABS_ENABLE_EXPAND_ON_HOVER))
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                auto* controller =
                    tabs::VerticalTabStripStateController::From(bwi);
                if (!controller) {
                  // The controller is only instantiated for normal browsers.
                  return;
                }
                bool collapse = controller->GetCollapseState() ==
                                tabs::VerticalTabStripCollapseState::kExpanded;
                controller->RequestCollapse(collapse);
                if (context.GetProperty(chrome::kActionInvocationSourceKey) ==
                    chrome::ActionInvocationSource::kKeyboardShortcut) {
                  base::RecordAction(base::UserMetricsAction(
                      collapse ? "VerticalTabs_TabStrip_"
                                 "KeyboardShortcutToggleCollapsed"
                               : "VerticalTabs_TabStrip_"
                                 "KeyboardShortcutToggleUncollapsed"));
                } else {
                  base::RecordAction(base::UserMetricsAction(
                      collapse
                          ? "VerticalTabs_TabStrip_ButtonToggleCollapsed"
                          : "VerticalTabs_TabStrip_ButtonToggleUncollapsed"));
                }
              },
              bwi))
          .SetActionId(kActionToggleCollapseVertical)
          .SetAccelerator(ui::Accelerator(
              ui::VKEY_L, ui::EF_SHIFT_DOWN | ui::EF_PLATFORM_ACCELERATOR))
          .SetEnabled(false)
          .Build());

  root_action_item_->AddChild(
      actions::ActionItem::Builder(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                chrome::ShowFeedbackPage(bwi,
                                         feedback::kFeedbackSourceVerticalTabs,
                                         /*description_template=*/"",
                                         /*description_placeholder_text=*/"",
                                         /*category_tag=*/"vertical_tabs",
                                         /*extra_diagnostics=*/"");
              },
              bwi))
          .SetActionId(kActionVerticalTabsSendFeedback)
          .SetText(l10n_util::GetStringUTF16(IDS_VERTICAL_TABS_SEND_FEEDBACK))
          .SetImage(ui::ImageModel::FromVectorIcon(
              features::IsRoundedIconsEnabled()
                  ? vector_icons::kFeedbackIcon
                  : vector_icons::kFeedbackOldIcon,
              ui::kColorIcon))
          .Build());""",
        """  // Ass: TabSearch calls ShowTabSearch -> Ass Command Bar; vertical tab actions disabled.
  root_action_item_->AddChild(
      ChromeMenuAction(
          base::BindRepeating(
              [](BrowserWindowInterface* bwi, actions::ActionItem* item,
                 actions::ActionInvocationContext context) {
                chrome::ShowTabSearch(bwi);
              },
              bwi),
          kActionTabSearch, IDS_TAB_SEARCH_MENU, IDS_TAB_SEARCH_MENU,
          features::IsRoundedIconsEnabled()
              ? vector_icons::kKeyboardArrowDownIcon
              : vector_icons::kExpandMoreOldIcon)
          .SetProperty(
              actions::kActionItemPinnableKey,
              static_cast<std::underlying_type_t<actions::ActionPinnableState>>(
                  actions::ActionPinnableState::kNotPinnable))
          .Build());

  for (actions::ActionId disabled_vt_id : {
           kActionToggleVerticalTabs,
           kActionToggleVerticalTabsExpandOnHover,
           kActionToggleCollapseVertical,
           kActionVerticalTabsSendFeedback,
       }) {
    root_action_item_->AddChild(actions::ActionItem::Builder()
                                    .SetActionId(disabled_vt_id)
                                    .SetEnabled(false)
                                    .Build());
  }""",
    )

    rvcm_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "renderer_context_menu",
        "render_view_context_menu.cc",
    )
    patch_once(
        rvcm_cc,
        "// Ass: Lens image search stripped from context menu.",
        """void RenderViewContextMenu::AppendSearchWebForImageItems() {
  if (!params_.has_image_contents) {
    return;
  }

  if (!IsSearchAllowedByPolicy()) {
    return;
  }

  const auto* provider = GetImageSearchProvider();
  if (!provider) {
    return;
  }

  const int search_for_image_idc = GetSearchForImageIdc();
  auto* entry_point_controller =
      GetBrowser() ? lens::LensOverlayEntryPointController::From(GetBrowser())
                   : nullptr;
  ui::ImageModel icon = GetLensContextMenuIcon();
  if (entry_point_controller && entry_point_controller->IsEnabled() &&
      lens::features::UseLensOverlayForImageSearch()) {
    // If the entrypoint is ephermally hidden, don't add the item.
    if (!entry_point_controller->AreVisible()) {
      return;
    }
    menu_model_.AddItemWithStringIdAndIcon(
        search_for_image_idc, IDS_LENS_OVERLAY_IMAGE_ENTRYPOINT_LABEL_ALT3,
        icon);
  } else {
    menu_model_.AddItemWithIcon(
        search_for_image_idc,
        l10n_util::GetStringFUTF16(IDS_CONTENT_CONTEXT_SEARCHLENSFORIMAGE,
                                   provider->short_name()),
        icon);
  }
  const int command_index =
      menu_model_.GetIndexOfCommandId(search_for_image_idc).value();
  menu_model_.SetElementIdentifierAt(command_index, kSearchForImageItem);

  MaybePrepareForLensQuery();
}""",
        """void RenderViewContextMenu::AppendSearchWebForImageItems() {
  // Ass: Lens image search stripped from context menu.
}""",
    )
    patch_once(
        rvcm_cc,
        "// Ass: Cast & Lens video frame search stripped from video context menu.",
        """    if (media_router::MediaRouterEnabled(browser_context_)) {
      menu_model_.AddItemWithStringIdAndIcon(
          IDC_ROUTE_MEDIA, IDS_MEDIA_ROUTER_MENU_ITEM_TITLE,
          ui::ImageModel::FromVectorIcon(features::IsRoundedIconsEnabled()
                                             ? kCastIcon
                                             : kCastChromeRefreshOldIcon,
                                         ui::kColorMenuIcon, kTabMenuIconSize));
    }""",
        """    // Ass: Cast & Lens video frame search stripped from video context menu.""",
    )
    patch_once(
        rvcm_cc,
        "// Ass: video frame Lens search stripped.",
        """  // Search for video frame menu item.
  if (base::FeatureList::IsEnabled(media::kContextMenuSearchForVideoFrame) &&
      IsSearchAllowedByPolicy()) {
    const int search_for_video_frame_idc = GetSearchForVideoFrameIdc();
    auto* entry_point_controller =
        GetBrowser() ? lens::LensOverlayEntryPointController::From(GetBrowser())
                     : nullptr;
    bool item_added = false;
    ui::ImageModel icon = GetLensContextMenuIcon();

    if (entry_point_controller && entry_point_controller->IsEnabled() &&
        lens::features::UseLensOverlayForVideoFrameSearch()) {
      // Add the item only if the entrypoint is visible.
      if (entry_point_controller->AreVisible()) {
        target_model->AddItemWithStringIdAndIcon(
            search_for_video_frame_idc,
            IDS_LENS_OVERLAY_VIDEO_ENTRYPOINT_LABEL_ALT3, icon);
        item_added = true;
      }
    } else {
      const auto* provider = GetImageSearchProvider();
      if (provider) {
        target_model->AddItemWithIcon(
            search_for_video_frame_idc,
            l10n_util::GetStringFUTF16(IDS_CONTENT_CONTEXT_SEARCHFORVIDEOFRAME,
                                       GetImageSearchProviderName(provider)),
            icon);
        item_added = true;
      }
    }

    if (item_added) {
      // Used for interactive tests. See LensOverlayControllerCUJTest.
      target_model->SetElementIdentifierAt(target_model->GetItemCount() - 1,
                                           kSearchForVideoFrameItem);

      MaybePrepareForLensQuery();
    }
  }""",
        """  // Ass: video frame Lens search stripped.""",
    )
    patch_once(
        rvcm_cc,
        "// Ass: Cast & Reading Mode stripped from page/media context menus.",
        """void RenderViewContextMenu::AppendMediaRouterItem() {
  if (media_router::MediaRouterEnabled(browser_context_)) {
    AddItemWithOptionalIcon(IDC_ROUTE_MEDIA, IDS_MEDIA_ROUTER_MENU_ITEM_TITLE,
                            features::IsRoundedIconsEnabled()
                                ? kCastIcon
                                : kCastChromeRefreshOldIcon);
  }
}

void RenderViewContextMenu::AppendReadAnythingItem() {
  if (menu_model_.GetIndexOfCommandId(IDC_CONTENT_CONTEXT_OPEN_IN_READING_MODE)
          .has_value()) {
    return;
  }

  const bool is_menu_simplification_enabled =
      features::IsMenuSimplificationEnabled();
  if (is_menu_simplification_enabled && params_.is_editable) {
    return;
  }

  // Show Read Anything option if it's not already open.
  if (IsNormalBrowser() &&
      !read_anything::ReadAnythingEntryPointController::IsUIShowing(
          GetBrowser())) {
    menu_model_.AddItemWithStringId(IDC_CONTENT_CONTEXT_OPEN_IN_READING_MODE,
                                    IDS_CONTENT_CONTEXT_READING_MODE);

    if (is_menu_simplification_enabled) {
      menu_model_.SetIconForCommandId(
          IDC_CONTENT_CONTEXT_OPEN_IN_READING_MODE,
          ui::ImageModel::FromVectorIcon(features::IsRoundedIconsEnabled()
                                             ? kMenuBookIcon
                                             : kMenuBookChromeRefreshOldIcon,
                                         ui::kColorMenuIcon, kTabMenuIconSize));
    }

    if (features::IsReadAnythingImprovedUiEnabled()) {
      menu_model_.AddItemWithStringId(IDC_CONTENT_CONTEXT_LISTEN_TO_THIS_PAGE,
                                      IDS_CONTENT_CONTEXT_LISTEN_TO_THIS_PAGE);
      if (is_menu_simplification_enabled) {
        menu_model_.SetIconForCommandId(
            IDC_CONTENT_CONTEXT_LISTEN_TO_THIS_PAGE,
            ui::ImageModel::FromVectorIcon(kPlayCircleIcon, ui::kColorMenuIcon,
                                           kTabMenuIconSize));
      }
    }
  }
}""",
        """void RenderViewContextMenu::AppendMediaRouterItem() {
  // Ass: Cast & Reading Mode stripped from page/media context menus.
}

void RenderViewContextMenu::AppendReadAnythingItem() {}""",
    )
    patch_once(
        rvcm_cc,
        "// Ass: Lens region search & Ask Google stripped from context menu.",
        """void RenderViewContextMenu::AppendRegionSearchItem() {
  auto* entry_point_controller =
      GetBrowser() ? lens::LensOverlayEntryPointController::From(GetBrowser())
                   : nullptr;
  ui::ImageModel icon = GetLensContextMenuIcon();

  if (entry_point_controller && entry_point_controller->IsEnabled()) {
    // If the entrypoint is ephermally hidden, exit early so the item is not
    // added.
    if (!entry_point_controller->AreVisible()) {
      return;
    }

    Profile* const profile = GetProfile();
    const bool show_ask_google =
        contextual_tasks::ShouldShowAskGoogleContextMenu(profile);
    const bool use_submenu =
        contextual_tasks::ShouldUseContextualTasksContextMenuSubmenu(profile);
    ui::SimpleMenuModel* target_model =
        use_submenu ? &contextual_tasks_submenu_model_ : &menu_model_;

    const ui::ImageModel ask_google_icon = ui::ImageModel::FromVectorIcon(
        features::IsRoundedIconsEnabled() ? omnibox::kSearchSparkIcon
                                          : omnibox::kSearchSparkOldIcon,
        ui::kColorMenuIcon, kTabMenuIconSize);

    if (show_ask_google) {
      target_model->AddItemWithStringIdAndIcon(
          IDC_CONTENT_CONTEXT_ASK_GOOGLE_ABOUT_THIS_PAGE,
          IDS_CONTEXTUAL_SEARCH_ASK_GOOGLE_ABOUT_THIS_PAGE, ask_google_icon);
      const int ask_google_command_index =
          target_model
              ->GetIndexOfCommandId(
                  IDC_CONTENT_CONTEXT_ASK_GOOGLE_ABOUT_THIS_PAGE)
              .value();
      target_model->SetElementIdentifierAt(ask_google_command_index,
                                           kAskGoogleAboutThisPageItem);
      target_model->SetIsNewFeatureAt(
          ask_google_command_index,
          UserEducationService::MaybeShowNewBadge(
              GetBrowserContext(),
              contextual_tasks::kContextualTasksUpdatedEntryPoints));
    }

    target_model->AddItemWithStringIdAndIcon(
        IDC_CONTENT_CONTEXT_LENS_REGION_SEARCH,
        lens::GetLensOverlayEntrypointLabelAltIds(/*is_context_menu=*/true),
        icon);
    const int command_index =
        target_model
            ->GetIndexOfCommandId(IDC_CONTENT_CONTEXT_LENS_REGION_SEARCH)
            .value();
    target_model->SetElementIdentifierAt(command_index, kRegionSearchItem);

    // If using the submenu, attach it to the parent menu model.
    if (use_submenu) {
      menu_model_.AddSubMenuWithStringIdAndIcon(
          IDC_CONTENT_CONTEXT_CONTEXTUAL_TASKS_SUBMENU,
          IDS_CONTEXTUAL_SEARCH_SEARCH_WITH_GOOGLE,
          &contextual_tasks_submenu_model_, ask_google_icon);
      const int submenu_index =
          menu_model_
              .GetIndexOfCommandId(IDC_CONTENT_CONTEXT_CONTEXTUAL_TASKS_SUBMENU)
              .value();
      menu_model_.SetElementIdentifierAt(submenu_index,
                                         kContextualTasksSubmenuItem);
    }

    return;
  }

  // GetImageSearchProvider can return null in unit tests or when the default
  // search provider is disabled by policy. In these cases, we align with the
  // search web for image menu item by not adding the region search menu item.
  const TemplateURL* provider = GetImageSearchProvider();
  if (provider) {
    const int region_search_idc = GetRegionSearchIdc();
    const int resource_id = IDS_CONTENT_CONTEXT_LENS_REGION_SEARCH;

    ui::ImageModel fallback_icon = icon;
    if (!search::DefaultSearchProviderIsGoogle(GetProfile())) {
      fallback_icon = ui::ImageModel();
    }

    menu_model_.AddItemWithIcon(
        region_search_idc,
        l10n_util::GetStringFUTF16(resource_id,
                                   GetImageSearchProviderName(provider)),
        fallback_icon);

    menu_model_.SetElementIdentifierAt(
        menu_model_.GetIndexOfCommandId(region_search_idc).value(),
        kRegionSearchItem);

    MaybePrepareForLensQuery();
  }
}""",
        """void RenderViewContextMenu::AppendRegionSearchItem() {
  // Ass: Lens region search & Ask Google stripped from context menu.
  (void)&GetLensContextMenuIcon;
}""",
    )
    patch_once(
        rvcm_cc,
        "// Ass: Lens region search query disabled.",
        """bool RenderViewContextMenu::CanAppendRegionSearchItem() const {
  if (!IsRegionSearchEnabled()) {
    return false;
  }

  auto* entry_point_controller =
      GetBrowser() ? lens::LensOverlayEntryPointController::From(GetBrowser())
                   : nullptr;

  if (entry_point_controller && entry_point_controller->IsEnabled()) {
    return entry_point_controller->AreVisible();
  }

  return GetImageSearchProvider() != nullptr;
}""",
        """bool RenderViewContextMenu::CanAppendRegionSearchItem() const {
  // Ass: Lens region search query disabled.
  return false;
}""",
    )

    # 31. Strip stock Chromium Zoom bubble & Bookmark added bubble -> route to
    # Ass native Liquid Glass Zoom HUD (top-right of webpage) and Ass Bookmark
    # popover.
    loc_bar_gn = os.path.join(
        src, "chrome", "browser", "ui", "views", "location_bar", "BUILD.gn"
    )
    patch_once(
        loc_bar_gn,
        '"//chrome/browser/ass_sidebar",',
        '      "//chrome/browser/themes",\n',
        '      "//chrome/browser/ass_sidebar",\n      "//chrome/browser/themes",\n',
    )
    zoom_coord_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "location_bar",
        "zoom_bubble_coordinator.cc",
    )
    patch_once(
        zoom_coord_cc,
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ui/views/location_bar/zoom_bubble_coordinator.h"',
        '#include "chrome/browser/ui/views/location_bar/zoom_bubble_coordinator.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
    )
    patch_once(
        zoom_coord_cc,
        "// Ass: route zoom bubble to Ass Liquid Glass Zoom HUD.",
        """void ZoomBubbleCoordinator::Show(
    content::WebContents* contents,
    LocationBarBubbleDelegateView::DisplayReason reason) {
  if (!browser_->GetActiveTabInterface()) {
    return;
  }""",
        """void ZoomBubbleCoordinator::Show(
    content::WebContents* contents,
    LocationBarBubbleDelegateView::DisplayReason reason) {
  if (!browser_->GetActiveTabInterface()) {
    return;
  }
  // Ass: route zoom bubble to Ass Liquid Glass Zoom HUD.
  if (auto* sidebar =
          ass_sidebar::AssSidebarView::FromBrowser(base::to_address(browser_))) {
    sidebar->ShowZoomHud(contents);
    return;
  }""",
    )
    patch_once(
        zoom_coord_cc,
        "// Ass: hide Ass Zoom HUD on coordinator Hide().",
        """void ZoomBubbleCoordinator::Hide() {
  // Do not gate this on IsShowing(): that also requires the widget to be""",
        """void ZoomBubbleCoordinator::Hide() {
  // Ass: hide Ass Zoom HUD on coordinator Hide().
  if (auto* sidebar =
          ass_sidebar::AssSidebarView::FromBrowser(base::to_address(browser_))) {
    sidebar->HideZoomHud();
  }
  // Do not gate this on IsShowing(): that also requires the widget to be""",
    )

    bm_views_gn = os.path.join(
        src, "chrome", "browser", "ui", "views", "bookmarks", "BUILD.gn"
    )
    patch_once(
        bm_views_gn,
        '"//chrome/browser/ass_sidebar",',
        '    "//chrome/browser/bookmarks",\n',
        '    "//chrome/browser/ass_sidebar",\n    "//chrome/browser/bookmarks",\n',
    )
    bm_bubble_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "bookmarks",
        "bookmark_bubble_view.cc",
    )
    patch_once(
        bm_bubble_cc,
        '#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
        '#include "chrome/browser/ui/views/bookmarks/bookmark_bubble_view.h"',
        '#include "chrome/browser/ui/views/bookmarks/bookmark_bubble_view.h"\n#include "chrome/browser/ass_sidebar/ass_sidebar_view.h"',
    )
    patch_once(
        bm_bubble_cc,
        "// Ass: route Bookmark added bubble to Ass Bookmark popover.",
        """void BookmarkBubbleView::ShowBubble(
    views::BubbleAnchor bubble_anchor,
    content::WebContents* web_contents,
    page_actions::PageActionViewInterface* highlighted_button,
    BrowserWindowInterface* browser,
    const GURL& url,
    bool already_bookmarked) {
  if (bookmark_bubble_) {
    return;
  }""",
        """void BookmarkBubbleView::ShowBubble(
    views::BubbleAnchor bubble_anchor,
    content::WebContents* web_contents,
    page_actions::PageActionViewInterface* highlighted_button,
    BrowserWindowInterface* browser,
    const GURL& url,
    bool already_bookmarked) {
  // Ass: route Bookmark added bubble to Ass Bookmark popover.
  if (auto* sidebar = ass_sidebar::AssSidebarView::FromBrowser(browser)) {
    sidebar->OpenBookmarkPopover(url, already_bookmarked);
    return;
  }
  if (bookmark_bubble_) {
    return;
  }""",
    )

    # 29b. Suppress Chromium's native Download Bubble popup & top-left started animation
    #      (Ass renders active/recent downloads directly in the sidebar download card).
    dl_toolbar_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "download",
        "bubble",
        "download_toolbar_ui_controller.cc",
    )
    patch_once(
        dl_toolbar_cc,
        "// Ass: downloads appear in Ass's sidebar download card, never a stock bubble.",
        """void DownloadToolbarUIController::ShowDetails() {
  if (bubble_delegate_ || pending_bubble_) {
    return;
  }
  base::TimeDelta delay = GetAutoCloseDelay();
  if (use_auto_close_bubble_timer_ && !delay.is_max()) {
    auto_close_bubble_timer_.Start(
        FROM_HERE, delay,
        base::BindRepeating(&DownloadToolbarUIController::AutoClosePartialView,
                            base::Unretained(this)));
  }
  ShowBubble(DownloadBubbleMode::kPartial);
}""",
        """void DownloadToolbarUIController::ShowDetails() {
  // Ass: downloads appear in Ass's sidebar download card, never a stock bubble.
}""",
    )
    patch_once(
        dl_toolbar_cc,
        "// Ass: open Ass Downloads view instead of the stock toolbar download bubble.",
        """void DownloadToolbarUIController::InvokeUI() {
  if (!bubble_delegate_ && !bubble_controller_->GetMainView().empty()) {
    button_click_time_ = base::TimeTicks::Now();
    ShowBubble(DownloadBubbleMode::kComplete);
  } else {
    chrome::ShowDownloads(browser_view_->browser());
  }
  controller_->OnButtonPressed();
}""",
        """void DownloadToolbarUIController::InvokeUI() {
  // Ass: open Ass Downloads view instead of the stock toolbar download bubble.
  chrome::ShowDownloads(browser_view_->browser());
  controller_->OnButtonPressed();
}""",
    )
    patch_once(
        dl_toolbar_cc,
        "// Ass: suppress Chromium's native top-left download-started animation.",
        """void DownloadToolbarUIController::ShowPendingDownloadStartedAnimation() {
  if (!has_pending_download_started_animation_) {
    return;
  }
  CHECK(show_download_started_animation_);
  has_pending_download_started_animation_ = false;
  if (!gfx::Animation::ShouldRenderRichAnimation()) {
    return;
  }
  tabs::TabInterface* const tab =
      browser_view_->browser()->GetActiveTabInterface();
  content::WebContents* const web_contents = tab ? tab->GetContents() : nullptr;
  if (!web_contents ||
      !platform_util::IsVisible(web_contents->GetNativeView())) {
    return;
  }
  // Animation cleans itself up after it's done.
  if (auto* button = GetDownloadsButton(browser_view_)) {
    new DownloadBubbleStartedAnimationViews(
        web_contents, button->GetBoundsInScreen(),
        button->GetColor(kColorDownloadToolbarButtonAnimationForeground),
        button->GetColor(kColorDownloadToolbarButtonAnimationBackground));
  }
}""",
        """void DownloadToolbarUIController::ShowPendingDownloadStartedAnimation() {
  // Ass: suppress Chromium's native top-left download-started animation.
  has_pending_download_started_animation_ = false;
}""",
    )
    patch_once(
        dl_toolbar_cc,
        "// Ass: suppress Chromium's native partial/complete download bubble popup.",
        """void DownloadToolbarUIController::ShowBubble(
    DownloadBubbleMode mode,
    std::optional<ContentId> content_id) {
  // Requests for a complete (i.e. non-partial) window override requests for a
  // partial window.
  if (!pending_bubble_ || mode == DownloadBubbleMode::kComplete) {
    primary_view_mode_ = mode;
  }
  // Requests that show some security content override requests that don't.
  if (!pending_bubble_ || content_id.has_value()) {
    pending_security_content_ = content_id;
  }
  if (pending_bubble_) {
    return;
  }

  auto* container = GetPinnedToolbarActions(browser_view_);
  if (!container) {
    return;
  }

  pending_bubble_ = true;
  container->GetBubbleAnchorAsync(
      kActionShowDownloads,
      base::BindOnce(&DownloadToolbarUIController::OnBubbleAnchorAssembled,
                     weak_factory_.GetWeakPtr()));
}""",
        """void DownloadToolbarUIController::ShowBubble(
    DownloadBubbleMode mode,
    std::optional<ContentId> content_id) {
  // Ass: suppress Chromium's native partial/complete download bubble popup.
  pending_bubble_ = false;
}""",
    )

    # 30. Opt-in Strict Post-Quantum Mode (post-handshake,
    #     pre-HTTP-request enforcement + monochrome interstitial) and user-
    #     controlled CNSA 2.0 preference. Uses unused net::ERR_SSL_OBSOLETE_CIPHER
    #     so net/base/net_error_list.h stays completely untouched.
    ssl_config_mojom = os.path.join(
        src, "services", "network", "public", "mojom", "ssl_config.mojom"
    )
    patch_once(
        ssl_config_mojom,
        "bool strict_post_quantum_kex = false;",
        "  TimeBoundTrustAnchorIDs? time_bound_trust_anchor_ids;\n\n"
        "  // TLS Trust Anchor IDs that are configured as trusted, encoded in the TLS\n"
        "  // list binary representation.\n"
        "  array<uint8> trust_anchor_ids;\n"
        "};",
        "  TimeBoundTrustAnchorIDs? time_bound_trust_anchor_ids;\n\n"
        "  // TLS Trust Anchor IDs that are configured as trusted, encoded in the TLS\n"
        "  // list binary representation.\n"
        "  array<uint8> trust_anchor_ids;\n\n"
        "  // Ass: Opt-in Strict Post-Quantum Mode (enforced post-handshake before\n"
        "  // sending HTTP request bytes, without altering the TLS ClientHello).\n"
        "  bool strict_post_quantum_kex = false;\n"
        "  array<string> strict_pq_allowed_hosts;\n"
        "};",
    )

    ssl_config_service_h = os.path.join(src, "net", "ssl", "ssl_config_service.h")
    patch_once(
        ssl_config_service_h,
        "bool strict_post_quantum_kex = false;",
        "  // TLS Trust Anchor IDs that are configured as trusted, in TLS encoded form.\n"
        "  // This should be used if `time_bound_trust_anchor_ids` is not present or if\n"
        "  // the system time is after `time_bound_trust_anchor_ids->max_usable_time`.\n"
        "  std::vector<uint8_t> trust_anchor_ids;\n"
        "};",
        "  // TLS Trust Anchor IDs that are configured as trusted, in TLS encoded form.\n"
        "  // This should be used if `time_bound_trust_anchor_ids` is not present or if\n"
        "  // the system time is after `time_bound_trust_anchor_ids->max_usable_time`.\n"
        "  std::vector<uint8_t> trust_anchor_ids;\n\n"
        "  // Ass: Opt-in Strict Post-Quantum Mode (post-handshake, pre-request).\n"
        "  bool strict_post_quantum_kex = false;\n"
        "  std::vector<std::string> strict_pq_allowed_hosts;\n"
        "};",
    )

    ssl_config_converter_cc = os.path.join(
        src, "services", "network", "ssl_config_type_converter.cc"
    )
    patch_once(
        ssl_config_converter_cc,
        "net_config.strict_post_quantum_kex = mojo_config->strict_post_quantum_kex;",
        "  net_config.trust_anchor_ids = mojo_config->trust_anchor_ids;\n\n"
        "  return net_config;",
        "  net_config.trust_anchor_ids = mojo_config->trust_anchor_ids;\n"
        "  net_config.strict_post_quantum_kex = mojo_config->strict_post_quantum_kex;\n"
        "  net_config.strict_pq_allowed_hosts = mojo_config->strict_pq_allowed_hosts;\n\n"
        "  return net_config;",
    )

    http_network_txn_cc = os.path.join(
        src, "net", "http", "http_network_transaction.cc"
    )
    patch_once(
        http_network_txn_cc,
        "// Ass: Strict Post-Quantum Mode post-handshake check",
        """  if (connected_callback_.is_null()) {
    return OK;
  }

  // Fire off notification that we have successfully connected.
  TransportType type = TransportType::kDirect;
  if (!proxy_info_.is_direct()) {
    type = TransportType::kProxied;
  }

  bool is_issued_by_known_root = false;
  if (IsSecureRequest()) {
    SSLInfo ssl_info;
    CHECK(stream_);
    stream_->GetSSLInfo(&ssl_info);
    is_issued_by_known_root = ssl_info.is_issued_by_known_root;
  }""",
        """  bool is_issued_by_known_root = false;
  if (IsSecureRequest()) {
    SSLInfo ssl_info;
    CHECK(stream_);
    stream_->GetSSLInfo(&ssl_info);
    is_issued_by_known_root = ssl_info.is_issued_by_known_root;
    // Ass: Strict Post-Quantum Mode post-handshake check (before sending any
    // HTTP request bytes, while keeping the TLS ClientHello identical to Chrome).
    const SSLContextConfig& ssl_ctx_cfg =
        session_->ssl_config_service()->GetSSLContextConfig();
    if (ssl_ctx_cfg.strict_post_quantum_kex &&
        ssl_info.key_exchange_group != 0x11ec &&
        ssl_info.key_exchange_group != 0x0202) {
      std::string host_lower = base::ToLowerASCII(request_->url.GetHost());
      bool allowed = false;
      for (const std::string& h : ssl_ctx_cfg.strict_pq_allowed_hosts) {
        if (h == host_lower) {
          allowed = true;
          break;
        }
      }
      if (!allowed) {
        response_.ssl_info = ssl_info;
        stream_->Close(/*not_reusable=*/true);
        return ERR_SSL_OBSOLETE_CIPHER;
      }
    }
  }

  if (connected_callback_.is_null()) {
    return OK;
  }

  // Fire off notification that we have successfully connected.
  TransportType type = TransportType::kDirect;
  if (!proxy_info_.is_direct()) {
    type = TransportType::kProxied;
  }""",
    )

    url_loader_cc = os.path.join(src, "services", "network", "url_loader.cc")
    patch_once(
        url_loader_cc,
        "error_code == net::ERR_SSL_OBSOLETE_CIPHER",
        """    if ((options_ & mojom::kURLLoadOptionSendSSLInfoForCertificateError) &&
        net::IsCertStatusError(url_request_->ssl_info().cert_status)) {
      status.ssl_info = url_request_->ssl_info();
    }""",
        """    if (((options_ & mojom::kURLLoadOptionSendSSLInfoForCertificateError) &&
         net::IsCertStatusError(url_request_->ssl_info().cert_status)) ||
        error_code == net::ERR_SSL_OBSOLETE_CIPHER) {
      status.ssl_info = url_request_->ssl_info();
    }""",
    )

    ssl_config_mgr_cc = os.path.join(
        src, "chrome", "browser", "ssl", "ssl_config_service_manager.cc"
    )
    patch_once(
        ssl_config_mgr_cc,
        "// Ass: honor user-selected CNSA 2.0 preference",
        """  if (key_exchange_compliance_pref.IsManaged()) {
    config->named_groups_preset =
        key_exchange_compliance_pref.GetValue() == kPrefStringValueCnsa2
            ? network::mojom::SSLNamedGroupsPreset::kCnsa2
            : network::mojom::SSLNamedGroupsPreset::kDefault;
  }

  if (tls13_cipher_compliance_pref.IsManaged()) {
    config->tls13_cipher_prefer_aes_256 =
        tls13_cipher_compliance_pref.GetValue() == kPrefStringValueCnsa;
  }""",
        """  // Ass: honor user-selected CNSA 2.0 preference alongside managed policy.
  if (key_exchange_compliance_pref.IsManaged() ||
      key_exchange_compliance_pref.GetValue() == kPrefStringValueCnsa2) {
    config->named_groups_preset =
        key_exchange_compliance_pref.GetValue() == kPrefStringValueCnsa2
            ? network::mojom::SSLNamedGroupsPreset::kCnsa2
            : network::mojom::SSLNamedGroupsPreset::kDefault;
  }

  if (tls13_cipher_compliance_pref.IsManaged() ||
      tls13_cipher_compliance_pref.GetValue() == kPrefStringValueCnsa) {
    config->tls13_cipher_prefer_aes_256 =
        tls13_cipher_compliance_pref.GetValue() == kPrefStringValueCnsa;
  }""",
    )

    profile_net_ctx_cc = os.path.join(
        src, "chrome", "browser", "net", "profile_network_context_service.cc"
    )
    patch_once(
        profile_net_ctx_cc,
        '"ass.privacy.strict_pq_mode"',
        """  pref_change_registrar_.Init(profile_prefs);""",
        """  pref_change_registrar_.Init(profile_prefs);
  // Ass: observe opt-in Strict Post-Quantum Mode and per-site allowlist.
  if (profile_prefs->FindPreference("ass.privacy.strict_pq_mode")) {
    pref_change_registrar_.Add("ass.privacy.strict_pq_mode",
                               ssl_compliance_changed_callback);
  }
  if (profile_prefs->FindPreference("ass.privacy.strict_pq_allowlist")) {
    pref_change_registrar_.Add("ass.privacy.strict_pq_allowlist",
                               ssl_compliance_changed_callback);
  }""",
    )
    patch_once(
        profile_net_ctx_cc,
        "config->strict_post_quantum_kex",
        """void ProfileNetworkContextService::ConfigureSSLComplianceSettings(
    network::mojom::SSLConfig* config) const {
  SSLConfigServiceManager::ConfigureSSLComplianceSettings(
      profile_key_exchange_compliance_, profile_tls13_cipher_compliance_,
      config);
}""",
        """void ProfileNetworkContextService::ConfigureSSLComplianceSettings(
    network::mojom::SSLConfig* config) const {
  SSLConfigServiceManager::ConfigureSSLComplianceSettings(
      profile_key_exchange_compliance_, profile_tls13_cipher_compliance_,
      config);
  const PrefService* prefs = profile_ ? profile_->GetPrefs() : nullptr;
  if (prefs && prefs->FindPreference("ass.privacy.strict_pq_mode")) {
    config->strict_post_quantum_kex =
        prefs->GetBoolean("ass.privacy.strict_pq_mode");
  }
  if (prefs && prefs->FindPreference("ass.privacy.strict_pq_allowlist")) {
    config->strict_pq_allowed_hosts.clear();
    for (const base::Value& entry :
         prefs->GetList("ass.privacy.strict_pq_allowlist")) {
      if (entry.is_string() && !entry.GetString().empty()) {
        config->strict_pq_allowed_hosts.push_back(
            base::ToLowerASCII(entry.GetString()));
      }
    }
  }
}""",
    )

    nav_throttles_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "chrome_content_browser_client_navigation_throttles.cc",
    )
    patch_once(
        nav_throttles_cc,
        '#include "chrome/browser/ass_webui/ass_pq_throttle.h"',
        '#include "chrome/browser/actor/actor_navigation_throttle.h"',
        '#include "chrome/browser/actor/actor_navigation_throttle.h"\n'
        '#include "chrome/browser/ass_webui/ass_pq_throttle.h"',
    )
    patch_once(
        nav_throttles_cc,
        '#include "chrome/browser/ass_agent/ass_agent_service.h"',
        '#include "chrome/browser/ass_webui/ass_pq_throttle.h"',
        '#include "chrome/browser/ass_webui/ass_pq_throttle.h"\n'
        '#include "chrome/browser/ass_agent/ass_agent_service.h"',
    )
    patch_once(
        nav_throttles_cc,
        "ass_webui::AssStrictPqNavigationThrottle::MaybeCreateAndAdd(registry);",
        """  registry.AddThrottle(std::make_unique<SSLErrorNavigationThrottle>(
      registry, base::BindOnce(&HandleSSLErrorWrapper),
      base::BindOnce(&IsInWebApp),
      base::BindOnce(
          &ShouldIgnoreSslInterstitialBecauseNavigationDefaultedToHttps)));""",
        """  registry.AddThrottle(std::make_unique<SSLErrorNavigationThrottle>(
      registry, base::BindOnce(&HandleSSLErrorWrapper),
      base::BindOnce(&IsInWebApp),
      base::BindOnce(
          &ShouldIgnoreSslInterstitialBecauseNavigationDefaultedToHttps)));
  ass_webui::AssStrictPqNavigationThrottle::MaybeCreateAndAdd(registry);""",
    )
    patch_once(
        nav_throttles_cc,
        "ass_agent::AssAgentNavigationThrottle::MaybeCreateAndAdd(registry);",
        "  ass_webui::AssStrictPqNavigationThrottle::MaybeCreateAndAdd(registry);",
        "  ass_webui::AssStrictPqNavigationThrottle::MaybeCreateAndAdd(registry);\n"
        "  ass_agent::AssAgentNavigationThrottle::MaybeCreateAndAdd(registry);",
    )

    # Replace Chromium's default Material-Blue HTTPS-Only Mode interstitial
    # (`http://neverssl.com`, etc.) with Ass's monochrome consumer warning page.
    blocking_factory_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ssl",
        "chrome_security_blocking_page_factory.cc",
    )
    patch_once(
        blocking_factory_cc,
        '#include "chrome/browser/ass_webui/ass_pq_throttle.h"',
        '#include "chrome/browser/ssl/https_only_mode_controller_client.h"',
        '#include "chrome/browser/ass_webui/ass_pq_throttle.h"\n'
        '#include "chrome/browser/ssl/https_only_mode_controller_client.h"',
    )
    patch_once(
        blocking_factory_cc,
        "ass_webui::CreateAssHttpsOnlyModeBlockingPage(",
        """  auto page =
      std::make_unique<security_interstitials::HttpsOnlyModeBlockingPage>(
          web_contents, request_url, std::move(client), interstitial_state,
          metrics_callback);""",
        """  auto page = ass_webui::CreateAssHttpsOnlyModeBlockingPage(
      web_contents, request_url, std::move(client), interstitial_state,
      metrics_callback);""",
    )

    # 39. Global Ass Monochrome & Active-Space ColorMixer + Native Bubble/Button
    # Strip. Eliminates ALL Chrome Material 3 blue buttons/rings/focus accents,
    # pill capsules, borderless bubbles, wrong-polarity prompts, and
    # sidebar-overlapping permission anchors everywhere in Chromium Views.
    color_mixers_h = os.path.join(
        src, "chrome", "browser", "ui", "color", "chrome_color_mixers.h"
    )
    patch_once(
        color_mixers_h,
        "GetAssSpaceThemeSupplier(",
        """// Adds all chrome/-side color mixers to `provider`.
void AddChromeColorMixers(ui::ColorProvider* provider,
                          const ui::ColorProviderKey& key);""",
        """#include "base/memory/scoped_refptr.h"
#include "third_party/skia/include/core/SkColor.h"

// Adds all chrome/-side color mixers to `provider`.
void AddChromeColorMixers(ui::ColorProvider* provider,
                          const ui::ColorProviderKey& key);

// Returns a cached ThemeInitializerSupplier that themes all Chromium Views
// bubbles, dialogs, permission prompts, menus, and buttons with Ass's active
// Space 2-color palette (ink + ground).
scoped_refptr<ui::ColorProviderKey::ThemeInitializerSupplier>
GetAssSpaceThemeSupplier(SkColor ink, SkColor ground);

// True when `c` has light relative luminance (> 0.4, matching tokens.css).
bool IsAssLightColor(SkColor c);""",
    )

    color_mixers_cc = os.path.join(
        src, "chrome", "browser", "ui", "color", "chrome_color_mixers.cc"
    )
    patch_once(
        color_mixers_cc,
        '#include "ui/color/color_mixer.h"',
        '#include "ui/color/color_provider_utils.h"',
        """#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include "base/synchronization/lock.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/color/color_id.h"
#include "ui/color/color_mixer.h"
#include "ui/color/color_provider.h"
#include "ui/color/color_provider_utils.h"
#include "ui/color/color_recipe.h"
#include "ui/color/color_transform.h"
#include "ui/gfx/color_utils.h" """,
    )
    patch_once(
        color_mixers_cc,
        "void ApplyAssPaletteToColorProvider(",
        """void AddChromeColorMixers(ui::ColorProvider* provider,
                          const ui::ColorProviderKey& key) {""",
        """namespace {

double AssChannelLum(uint8_t c) {
  const double v = static_cast<double>(c) / 255.0;
  return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

SkColor AssMix(SkColor a, SkColor b, int pct_a) {
  const int p = std::clamp(pct_a, 0, 100);
  const int q = 100 - p;
  return SkColorSetARGB(
      0xFF,
      static_cast<uint8_t>((SkColorGetR(a) * p + SkColorGetR(b) * q + 50) / 100),
      static_cast<uint8_t>((SkColorGetG(a) * p + SkColorGetG(b) * q + 50) / 100),
      static_cast<uint8_t>((SkColorGetB(a) * p + SkColorGetB(b) * q + 50) / 100));
}

void ApplyAssPaletteToColorProvider(ui::ColorProvider* provider,
                                    SkColor ink,
                                    SkColor ground) {
  ui::ColorMixer& mixer = provider->AddMixer();
  const bool light = IsAssLightColor(ground);
  const SkColor surface = light ? ground : AssMix(ink, ground, 7);
  const SkColor raised = light ? ground : AssMix(ink, ground, 11);
  const SkColor subtle_bg = AssMix(ink, ground, light ? 5 : 9);
  const SkColor tonal_bg = AssMix(ink, ground, light ? 7 : 12);
  const SkColor tonal_focus = AssMix(ink, ground, light ? 12 : 18);
  const SkColor footer_bg = AssMix(ink, ground, light ? 4 : 6);
  const SkColor muted = AssMix(ink, ground, 64);
  const SkColor line = AssMix(ink, ground, light ? 13 : 16);
  const SkColor line_strong = AssMix(ink, ground, light ? 22 : 26);
  const SkColor hover_subtle = SkColorSetA(ink, light ? 0x12 : 0x16);
  const SkColor pressed_subtle = SkColorSetA(ink, light ? 0x1E : 0x24);
  const SkColor hover_prominent = SkColorSetA(ground, 0x1E);
  const SkColor focus_ring = AssMix(ink, ground, 52);
  const SkColor selection = SkColorSetA(ink, light ? 0x22 : 0x2E);

  // Kill all Google Chrome Blue / Material 3 Sys primary & tonal colors.
  mixer[ui::kColorAccent] = {ink};
  mixer[ui::kColorAccentWithGuaranteedContrastAtopPrimaryBackground] = {ink};
  mixer[ui::kColorSysPrimary] = {ink};
  mixer[ui::kColorSysOnPrimary] = {ground};
  mixer[ui::kColorSysPrimaryContainer] = {tonal_bg};
  mixer[ui::kColorSysOnPrimaryContainer] = {ink};
  mixer[ui::kColorSysSecondary] = {ink};
  mixer[ui::kColorSysOnSecondary] = {ground};
  mixer[ui::kColorSysSecondaryContainer] = {tonal_bg};
  mixer[ui::kColorSysOnSecondaryContainer] = {ink};
  mixer[ui::kColorSysTonalContainer] = {tonal_bg};
  mixer[ui::kColorSysOnTonalContainer] = {ink};
  mixer[ui::kColorSysTonalOutline] = {line_strong};

  // Surfaces & borders.
  mixer[ui::kColorSysSurface] = {surface};
  mixer[ui::kColorSysSurface5] = {raised};
  mixer[ui::kColorSysSurfaceVariant] = {subtle_bg};
  mixer[ui::kColorSysBase] = {surface};
  mixer[ui::kColorSysBaseContainer] = {subtle_bg};
  mixer[ui::kColorSysBaseContainerElevated] = {raised};
  mixer[ui::kColorSysNeutralContainer] = {footer_bg};
  mixer[ui::kColorSysOnSurface] = {ink};
  mixer[ui::kColorSysOnSurfacePrimary] = {ink};
  mixer[ui::kColorSysOnSurfaceSubtle] = {muted};
  mixer[ui::kColorSysOnSurfaceVariant] = {muted};
  mixer[ui::kColorSysOnSurfaceSecondary] = {muted};
  mixer[ui::kColorSysDivider] = {line};
  mixer[ui::kColorSysOutline] = {line_strong};
  mixer[ui::kColorSysNeutralOutline] = {line_strong};
  mixer[ui::kColorSysStateHoverOnSubtle] = {hover_subtle};
  mixer[ui::kColorSysStateHoverOnProminent] = {hover_prominent};
  mixer[ui::kColorSysStatePressed] = {pressed_subtle};
  mixer[ui::kColorSysStateFocus] = {hover_subtle};
  mixer[ui::kColorSysStateFocusRing] = {focus_ring};
  mixer[ui::kColorSysStateRippleNeutralOnSubtle] = {pressed_subtle};

  // Bubbles & Dialogs (permissions, passwords, JS alerts, autofill, etc.).
  const SkColor glass_footer = SkColorSetA(ink, light ? 0x0A : 0x0E);
  const SkColor glass_footer_border = SkColorSetA(ink, light ? 0x16 : 0x1E);
  const SkColor glass_field = SkColorSetA(ink, light ? 0x0B : 0x12);
  const SkColor glass_border = SkColorSetA(ink, light ? 0x20 : 0x2A);
  const SkColor glass_btn = SkColorSetA(ink, light ? 0x0B : 0x14);
  const SkColor glass_btn_tonal = SkColorSetA(ink, light ? 0x0F : 0x18);
  mixer[ui::kColorBubbleBackground] = {surface};
  mixer[ui::kColorBubbleBorder] = {line_strong};
  mixer[ui::kColorBubbleFooterBackground] = {glass_footer};
  mixer[ui::kColorBubbleFooterBorder] = {glass_footer_border};
  mixer[ui::kColorDialogBackground] = {surface};
  mixer[ui::kColorDialogForeground] = {ink};
  mixer[ui::kColorPrimaryBackground] = {surface};
  mixer[ui::kColorPrimaryForeground] = {ink};
  mixer[ui::kColorSecondaryForeground] = {muted};
  mixer[ui::kColorIcon] = {muted};
  mixer[ui::kColorSeparator] = {line};
  mixer[ui::kColorFocusableBorderFocused] = {focus_ring};
  mixer[ui::kColorFocusableBorderUnfocused] = {glass_border};

  // Buttons: crisp monochrome solid primary + frosted glass secondary.
  mixer[ui::kColorButtonBackground] = {glass_btn};
  mixer[ui::kColorButtonBackgroundPressed] = {tonal_focus};
  mixer[ui::kColorButtonBackgroundProminent] = {ink};
  mixer[ui::kColorButtonBackgroundProminentFocused] = {AssMix(ink, ground, 88)};
  mixer[ui::kColorButtonBackgroundTonal] = {glass_btn_tonal};
  mixer[ui::kColorButtonBackgroundTonalFocused] = {tonal_focus};
  mixer[ui::kColorButtonBorder] = {glass_border};
  mixer[ui::kColorButtonForeground] = {ink};
  mixer[ui::kColorButtonForegroundProminent] = {ground};
  mixer[ui::kColorButtonForegroundTonal] = {ink};
  mixer[ui::kColorButtonFeatureAttentionHighlight] = {hover_subtle};

  // Links, inputs, controls, menus, chips, tooltips.
  mixer[ui::kColorLinkForeground] = {ink};
  mixer[ui::kColorLinkForegroundDefault] = {ink};
  mixer[ui::kColorLinkForegroundPressed] = {muted};
  mixer[ui::kColorLinkForegroundPressedDefault] = {muted};
  mixer[ui::kColorLinkForegroundOnBubbleFooter] = {ink};
  mixer[ui::kColorLinkForegroundPressedOnBubbleFooter] = {muted};
  mixer[ui::kColorCheckboxCheck] = {ground};
  mixer[ui::kColorCheckboxContainer] = {ink};
  mixer[ui::kColorCheckboxOutline] = {line_strong};
  mixer[ui::kColorRadioButtonForegroundChecked] = {ink};
  mixer[ui::kColorRadioButtonForegroundUnchecked] = {line_strong};
  mixer[ui::kColorToggleButtonThumbOn] = {ground};
  mixer[ui::kColorToggleButtonTrackOn] = {ink};
  mixer[ui::kColorToggleButtonThumbOff] = {muted};
  mixer[ui::kColorToggleButtonTrackOff] = {subtle_bg};
  mixer[ui::kColorMenuBackground] = {surface};
  mixer[ui::kColorMenuBorder] = {line_strong};
  mixer[ui::kColorMenuItemForeground] = {ink};
  mixer[ui::kColorMenuItemForegroundSecondary] = {muted};
  mixer[ui::kColorMenuItemForegroundSelected] = {ink};
  mixer[ui::kColorMenuItemBackgroundSelected] = {tonal_bg};
  mixer[ui::kColorMenuSelectionBackground] = {tonal_bg};
  mixer[ui::kColorMenuSeparator] = {line};
  mixer[ui::kColorMenuIcon] = {muted};
  mixer[ui::kColorTextfieldBackground] = {glass_field};
  mixer[ui::kColorTextfieldForeground] = {ink};
  mixer[ui::kColorTextfieldOutline] = {glass_border};
  mixer[ui::kColorTableBackground] = {SK_ColorTRANSPARENT};
  mixer[ui::kColorTableBackgroundAlternate] = {SkColorSetA(ink, light ? 0x06 : 0x09)};
  mixer[ui::kColorTableForeground] = {ink};
  mixer[ui::kColorTextSelectionBackground] = {selection};
  mixer[ui::kColorTextfieldSelectionBackground] = {selection};
  mixer[ui::kColorThrobber] = {ink};
  mixer[ui::kColorProgressBar] = {ink};
  mixer[ui::kColorSliderThumb] = {ink};
  mixer[ui::kColorBadgeBackground] = {tonal_bg};
  mixer[ui::kColorBadgeForeground] = {ink};
  mixer[ui::kColorChipBackgroundSelected] = {tonal_bg};
  mixer[ui::kColorChipForegroundSelected] = {ink};
  mixer[ui::kColorChipBorder] = {line_strong};
  mixer[ui::kColorChipIcon] = {ink};
  mixer[ui::kColorChipIconSelected] = {ink};
  mixer[ui::kColorTooltipBackground] = {raised};
  mixer[ui::kColorTooltipForeground] = {ink};

  // Chrome-level UI (Toolbar, Permission prompts, Status bubble, Infobars, Page Info).
  const SkColor ass_page =
      SkColorSetA(AssMix(ink, ground, light ? 2 : 5), SK_AlphaOPAQUE);
  mixer[kColorNewTabPageBackground] = {ass_page};
  mixer[kColorNewTabPageBackgroundOverride] = {ass_page};
  mixer[kColorWebContentsBackground] = {ass_page};
  mixer[kColorWebContentsBackgroundLetterboxing] = {
      SkColorSetA(surface, SK_AlphaOPAQUE)};
  mixer[kColorToolbar] = {AssMix(ink, ground, light ? 4 : 7)};
  mixer[kColorPermissionPromptRequestText] = {muted};
  mixer[kColorStatusBubbleBackgroundFrameActive] = {raised};
  mixer[kColorStatusBubbleBackgroundFrameInactive] = {raised};
  mixer[kColorStatusBubbleForegroundFrameActive] = {ink};
  mixer[kColorStatusBubbleForegroundFrameInactive] = {muted};
  mixer[kColorInfoBarBackground] = {surface};
  mixer[kColorInfoBarForeground] = {ink};
  mixer[kColorInfoBarButtonIcon] = {muted};
  mixer[kColorInfoBarContentAreaSeparator] = {line};
  mixer[kColorPageInfoForeground] = {ink};
  mixer[kColorPageInfoSubtitleForeground] = {muted};
  mixer[kColorPageInfoPermissionUsedIcon] = {ink};
}

class AssSpaceThemeSupplier
    : public ui::ColorProviderKey::ThemeInitializerSupplier {
 public:
  AssSpaceThemeSupplier(SkColor ink, SkColor ground)
      : ui::ColorProviderKey::ThemeInitializerSupplier(
            ThemeType::kAutogenerated),
        ink_(ink),
        ground_(ground) {}

  void AddColorMixers(ui::ColorProvider* provider,
                      const ui::ColorProviderKey& key) const override {
    ApplyAssPaletteToColorProvider(provider, ink_, ground_);
  }

  bool GetColor(int id, SkColor* color) const override { return false; }
  bool GetTint(int id, color_utils::HSL* hsl) const override { return false; }
  bool GetDisplayProperty(int id, int* result) const override { return false; }
  bool HasCustomImage(int id) const override { return false; }

 private:
  ~AssSpaceThemeSupplier() override = default;
  const SkColor ink_;
  const SkColor ground_;
};

}  // namespace

bool IsAssLightColor(SkColor c) {
  const double lum = 0.2126 * AssChannelLum(SkColorGetR(c)) +
                     0.7152 * AssChannelLum(SkColorGetG(c)) +
                     0.0722 * AssChannelLum(SkColorGetB(c));
  return lum > 0.4;
}

scoped_refptr<ui::ColorProviderKey::ThemeInitializerSupplier>
GetAssSpaceThemeSupplier(SkColor ink, SkColor ground) {
  static base::NoDestructor<base::Lock> lock;
  static base::NoDestructor<
      std::map<std::pair<SkColor, SkColor>,
               scoped_refptr<ui::ColorProviderKey::ThemeInitializerSupplier>>>
      cache;
  base::AutoLock auto_lock(*lock);
  const auto key = std::make_pair(ink, ground);
  auto it = cache->find(key);
  if (it != cache->end()) {
    return it->second;
  }
  if (cache->size() >= 64) {
    cache->clear();
  }
  auto supplier = base::MakeRefCounted<AssSpaceThemeSupplier>(ink, ground);
  (*cache)[key] = supplier;
  return supplier;
}

void AddChromeColorMixers(ui::ColorProvider* provider,
                          const ui::ColorProviderKey& key) {""",
    )
    patch_once(
        color_mixers_cc,
        "// Ass: monochrome baseline before active-Space theme supplier.",
        """  // Must be the last one in order to override other mixer colors.
  AddNativeChromeColorMixer(provider, key);

  if (key.custom_theme) {
    key.custom_theme->AddColorMixers(provider, key);
  }""",
        """  // Must be the last one in order to override other mixer colors.
  AddNativeChromeColorMixer(provider, key);

  // Ass: monochrome baseline before active-Space theme supplier.
  const bool ass_dark =
      key.color_mode == ui::ColorProviderKey::ColorMode::kDark;
  ApplyAssPaletteToColorProvider(
      provider,
      ass_dark ? SkColorSetRGB(0xFF, 0xFF, 0xFF)
               : SkColorSetRGB(0x00, 0x00, 0x00),
      ass_dark ? SkColorSetRGB(0x00, 0x00, 0x00)
               : SkColorSetRGB(0xFF, 0xFF, 0xFF));

  if (key.custom_theme) {
    key.custom_theme->AddColorMixers(provider, key);
  }""",
    )
    patch_once(
        color_mixers_cc,
        "mixer[kColorToolbar] = {AssMix(ink, ground, light ? 4 : 7)};",
        "  // Chrome-level UI (Permission prompts, Status bubble, Infobars, Page Info).\n  mixer[kColorPermissionPromptRequestText] = {muted};",
        "  // Chrome-level UI (Toolbar, Permission prompts, Status bubble, Infobars, Page Info).\n  mixer[kColorToolbar] = {AssMix(ink, ground, light ? 4 : 7)};\n  mixer[kColorPermissionPromptRequestText] = {muted};",
    )

    # Wire BrowserWidget::GetColorProviderKey() to active Space polarity + palette.
    frame_build_gn = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "BUILD.gn"
    )
    patch_once(
        frame_build_gn,
        '# Ass: active-Space color mixer deps for browser_widget_impl',
        """    "//chrome/browser/themes",
    "//chrome/browser/ui:browser_init_state",""",
        """    # Ass: active-Space color mixer deps for browser_widget_impl
    "//chrome/browser/ass_webui",
    "//chrome/browser/ui/color:mixers",
    "//chrome/browser/themes",
    "//chrome/browser/ui:browser_init_state",""",
    )

    browser_widget_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "frame", "browser_widget.cc"
    )
    patch_once(
        browser_widget_cc,
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"',
        '#include "chrome/browser/themes/theme_service_factory.h"',
        '#include "chrome/browser/ass_webui/ass_webui_controller.h"\n'
        '#include "chrome/browser/themes/theme_service_factory.h"\n'
        '#include "chrome/browser/ui/color/chrome_color_mixers.h"',
    )
    patch_once(
        browser_widget_cc,
        "// Ass: align native Views bubbles/dialogs with active Space theme.",
        """  key = theme_service->GetColorProviderKey(key, profile);
  key.custom_theme = GetCustomTheme();""",
        """  key = theme_service->GetColorProviderKey(key, profile);
  key.custom_theme = GetCustomTheme();

  // Ass: align native Views bubbles/dialogs with active Space theme.
  if (profile) {
    std::optional<SkColor> ass_ink;
    std::optional<SkColor> ass_ground;
    const ass_webui::AssThemeConfig ass_cfg =
        ass_webui::AssThemeConfig::FromProfile(profile);
    if (ass_cfg.ink_hex.has_value() && ass_cfg.ground_hex.has_value()) {
      ass_ink =
          ass_webui::AssWebUIController::ParseHexColor(*ass_cfg.ink_hex);
      ass_ground =
          ass_webui::AssWebUIController::ParseHexColor(*ass_cfg.ground_hex);
    }
    if (ass_ink && ass_ground) {
      key.color_mode = IsAssLightColor(*ass_ground)
                           ? ui::ColorProviderKey::ColorMode::kLight
                           : ui::ColorProviderKey::ColorMode::kDark;
      key.custom_theme = GetAssSpaceThemeSupplier(*ass_ink, *ass_ground);
    } else {
      const bool ass_dark =
          color_mode_override().value_or(key.color_mode) ==
          ui::ColorProviderKey::ColorMode::kDark;
      key.custom_theme = GetAssSpaceThemeSupplier(
          ass_dark ? SkColorSetRGB(0xFF, 0xFF, 0xFF)
                   : SkColorSetRGB(0x0A, 0x0A, 0x0A),
          ass_dark ? SkColorSetRGB(0x12, 0x12, 0x12)
                   : SkColorSetRGB(0xFB, 0xFA, 0xF7));
    }
  }""",
    )
    patch_once(
        browser_widget_cc,
        "SkColorSetRGB(0xFB, 0xFA, 0xF7)",
        """  // Ass: align native Views bubbles/dialogs with active Space theme.
  if (profile) {
    const ass_webui::AssThemeConfig ass_cfg =
        ass_webui::AssThemeConfig::FromProfile(profile);
    if (ass_cfg.ink_hex.has_value() && ass_cfg.ground_hex.has_value()) {
      const auto ass_ink =
          ass_webui::AssWebUIController::ParseHexColor(*ass_cfg.ink_hex);
      const auto ass_ground =
          ass_webui::AssWebUIController::ParseHexColor(*ass_cfg.ground_hex);
      if (ass_ink && ass_ground) {
        key.color_mode = IsAssLightColor(*ass_ground)
                             ? ui::ColorProviderKey::ColorMode::kLight
                             : ui::ColorProviderKey::ColorMode::kDark;
        key.custom_theme = GetAssSpaceThemeSupplier(*ass_ink, *ass_ground);
      }
    }
  }""",
        """  // Ass: align native Views bubbles/dialogs with active Space theme.
  if (profile) {
    std::optional<SkColor> ass_ink;
    std::optional<SkColor> ass_ground;
    const ass_webui::AssThemeConfig ass_cfg =
        ass_webui::AssThemeConfig::FromProfile(profile);
    if (ass_cfg.ink_hex.has_value() && ass_cfg.ground_hex.has_value()) {
      ass_ink =
          ass_webui::AssWebUIController::ParseHexColor(*ass_cfg.ink_hex);
      ass_ground =
          ass_webui::AssWebUIController::ParseHexColor(*ass_cfg.ground_hex);
    }
    if (ass_ink && ass_ground) {
      key.color_mode = IsAssLightColor(*ass_ground)
                           ? ui::ColorProviderKey::ColorMode::kLight
                           : ui::ColorProviderKey::ColorMode::kDark;
      key.custom_theme = GetAssSpaceThemeSupplier(*ass_ink, *ass_ground);
    } else {
      const bool ass_dark =
          color_mode_override().value_or(key.color_mode) ==
          ui::ColorProviderKey::ColorMode::kDark;
      key.custom_theme = GetAssSpaceThemeSupplier(
          ass_dark ? SkColorSetRGB(0xFF, 0xFF, 0xFF)
                   : SkColorSetRGB(0x0A, 0x0A, 0x0A),
          ass_dark ? SkColorSetRGB(0x12, 0x12, 0x12)
                   : SkColorSetRGB(0xFB, 0xFA, 0xF7));
    }
  }""",
    )

    # Replace Chrome's pill capsule button radius with crisp 8px editorial corners.
    layout_provider_cc = os.path.join(
        src, "ui", "views", "layout", "layout_provider.cc"
    )
    patch_once(
        layout_provider_cc,
        "// Ass: crisp 8px button radius instead of Chrome capsule pills.",
        """          {ShapeContextTokens::kButtonRadius, ShapeSysTokens::kFull},""",
        """          // Ass: crisp 8px button radius instead of Chrome capsule pills.
          {ShapeContextTokens::kButtonRadius, ShapeSysTokens::kSmall},""",
    )

    # Give tonal buttons a crisp 1px hairline border and keep kText buttons truly transparent.
    md_text_button_cc = os.path.join(
        src, "ui", "views", "controls", "button", "md_text_button.cc"
    )
    patch_once(
        md_text_button_cc,
        "// Ass: keep kText buttons truly transparent until hovered.",
        """    if (is_disabled) {
      bg_color =
          color_provider->GetColor(ui::kColorButtonBackgroundTonalDisabled);
    }
  }""",
        """    if (is_disabled) {
      bg_color =
          color_provider->GetColor(ui::kColorButtonBackgroundTonalDisabled);
    }
  } else if (style_ == ui::ButtonStyle::kText) {
    // Ass: keep kText buttons truly transparent until hovered.
    bg_color = SK_ColorTRANSPARENT;
  }""",
    )
    patch_once(
        md_text_button_cc,
        "// Ass: keep 1px hairline border on tonal buttons.",
        """  } else if (style_ == ui::ButtonStyle::kProminent ||
             style_ == ui::ButtonStyle::kText ||
             style_ == ui::ButtonStyle::kTonal) {
    stroke_color = SK_ColorTRANSPARENT;""",
        """  // Ass: keep 1px hairline border on tonal buttons.
  } else if (style_ == ui::ButtonStyle::kProminent ||
             style_ == ui::ButtonStyle::kText) {
    stroke_color = SK_ColorTRANSPARENT;""",
    )

    # Always draw crisp 1px hairline border + decoupled elevation shadow +
    # Liquid Glass veil on macOS native bubbles.
    bubble_border_cc = os.path.join(
        src, "ui", "views", "bubble", "bubble_border.cc"
    )
    patch_once(
        bubble_border_cc,
        "// Ass: macOS Liquid Glass transparency check.",
        '#include "ui/wm/core/shadow_controller.h"',
        """#include "ui/wm/core/shadow_controller.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
// Ass: macOS Liquid Glass transparency check.
namespace views {
bool AssMacReduceTransparencyEnabled();
}
#endif""",
    )
    patch_once(
        bubble_border_cc,
        "// Ass: always draw 1px hairline border on non-shadowless bubbles.",
        """  return draw_border_stroke.value_or(!elevation.has_value() &&
                                     shadow_type != BubbleBorder::NO_SHADOW);""",
        """  // Ass: always draw 1px hairline border on non-shadowless bubbles.
  return draw_border_stroke.value_or(shadow_type != BubbleBorder::NO_SHADOW);""",
    )
    patch_once(
        bubble_border_cc,
        "// Ass: decouple elevation shadow from translucent Liquid Glass rim stroke.",
        """void BubbleBorder::Paint(const views::View& view, gfx::Canvas* canvas) {
  if (shadow_ == NO_SHADOW) {
    PaintNoShadow(view, canvas);
    return;
  }

  gfx::ScopedCanvas scoped(canvas);
  SkRRect r_rect = GetClientRect(view);
  canvas->sk_canvas()->clipRRect(r_rect, SkClipOp::kDifference,
                                 true /*doAntiAlias*/);
  DrawBorderAndShadowImpl(r_rect, &cc::PaintCanvas::drawRRect, canvas,
                          view.GetColorProvider(), ShouldDrawStroke(),
                          md_shadow_elevation_, shadow_);

  if (visible_arrow_) {
    PaintVisibleArrow(view, canvas);
  }
}""",
        """void BubbleBorder::Paint(const views::View& view, gfx::Canvas* canvas) {
  if (shadow_ == NO_SHADOW) {
    PaintNoShadow(view, canvas);
    return;
  }

  gfx::ScopedCanvas scoped(canvas);
  SkRRect r_rect = GetClientRect(view);
  canvas->sk_canvas()->clipRRect(r_rect, SkClipOp::kDifference,
                                 true /*doAntiAlias*/);
#if BUILDFLAG(IS_MAC)
  // Ass: decouple elevation shadow from translucent Liquid Glass rim stroke.
  const ui::ColorProvider* cp = view.GetColorProvider();
  if (cp) {
    // 1. Cast pure soft elevation shadow outside r_rect (full shadow strength).
    cc::PaintFlags shadow_flags;
    shadow_flags.setAntiAlias(true);
    shadow_flags.setColor(SK_ColorWHITE);
    shadow_flags.setLooper(gfx::CreateShadowDrawLooper(
        GetShadowValues(cp, md_shadow_elevation_, shadow_)));
    canvas->sk_canvas()->drawRRect(r_rect, shadow_flags);

    // 2. Draw crisp 1px specular/hairline rim around r_rect.
    if (ShouldDrawStroke()) {
      SkRRect rim_rect = r_rect;
      const SkScalar one_px = SkFloatToScalar(1.0f / canvas->image_scale());
      rim_rect.outset(one_px, one_px);
      cc::PaintFlags rim_flags;
      rim_flags.setAntiAlias(true);
      const SkColor bg = color().ResolveToSkColor(cp);
      const bool dark =
          (SkColorGetR(bg) * 299 + SkColorGetG(bg) * 587 + SkColorGetB(bg) * 114) <
          128000;
      const SkColor rim_color =
          AssMacReduceTransparencyEnabled()
              ? cp->GetColor(ui::kColorBubbleBorder)
              : (dark ? SkColorSetARGB(0x2A, 0xFF, 0xFF, 0xFF)
                      : SkColorSetARGB(0x1C, 0x00, 0x00, 0x00));
      rim_flags.setColor(rim_color);
      canvas->sk_canvas()->drawRRect(rim_rect, rim_flags);
    }
  }
#else
  DrawBorderAndShadowImpl(r_rect, &cc::PaintCanvas::drawRRect, canvas,
                          view.GetColorProvider(), ShouldDrawStroke(),
                          md_shadow_elevation_, shadow_);
#endif

  if (visible_arrow_) {
    PaintVisibleArrow(view, canvas);
  }
}""",
    )
    patch_variants(
        bubble_border_cc,
        "fill = SkColorSetA(fill, dark ? 0xAE : 0xBC);",
        [
            (
                """void BubbleBackground::Paint(gfx::Canvas* canvas, views::View* view) const {
  // Fill the contents with a round-rect region to match the border images.
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  flags.setColor(border_->color().ResolveToSkColor(view->GetColorProvider()));
  gfx::RectF bounds(view->GetLocalBounds());
  bounds.Inset(gfx::InsetsF(border_->GetInsets()));

  canvas->sk_canvas()->drawRRect(
      SkRRect(gfx::RRectF(bounds, border_->rounded_corners())), flags);
}""",
                """void BubbleBackground::Paint(gfx::Canvas* canvas, views::View* view) const {
  // Fill the contents with a round-rect region to match the border images.
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  SkColor fill = border_->color().ResolveToSkColor(view->GetColorProvider());
#if BUILDFLAG(IS_MAC)
  // Ass: frosted high-contrast Liquid Glass surface veil over NSGlassEffectView.
  if (border_->shadow() == BubbleBorder::STANDARD_SHADOW &&
      !AssMacReduceTransparencyEnabled() && SkColorGetA(fill) == 0xFF) {
    const bool dark =
        (SkColorGetR(fill) * 299 + SkColorGetG(fill) * 587 +
         SkColorGetB(fill) * 114) < 128000;
    fill = SkColorSetA(fill, dark ? 0xAE : 0xBC);
  }
#endif
  flags.setColor(fill);
  gfx::RectF bounds(view->GetLocalBounds());
  bounds.Inset(gfx::InsetsF(border_->GetInsets()));

  canvas->sk_canvas()->drawRRect(
      SkRRect(gfx::RRectF(bounds, border_->rounded_corners())), flags);
}""",
            ),
            (
                """void BubbleBackground::Paint(gfx::Canvas* canvas, views::View* view) const {
  // Fill the contents with a round-rect region to match the border images.
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  SkColor fill = border_->color().ResolveToSkColor(view->GetColorProvider());
#if BUILDFLAG(IS_MAC)
  // Ass: translucent Liquid Glass surface veil over NSGlassEffectView.
  if (border_->shadow() == BubbleBorder::STANDARD_SHADOW &&
      !AssMacReduceTransparencyEnabled() && SkColorGetA(fill) == 0xFF) {
    const bool dark =
        (SkColorGetR(fill) * 299 + SkColorGetG(fill) * 587 +
         SkColorGetB(fill) * 114) < 128000;
    fill = SkColorSetA(fill, dark ? 0x26 : 0x58);
  }
#endif
  flags.setColor(fill);
  gfx::RectF bounds(view->GetLocalBounds());
  bounds.Inset(gfx::InsetsF(border_->GetInsets()));

  canvas->sk_canvas()->drawRRect(
      SkRRect(gfx::RRectF(bounds, border_->rounded_corners())), flags);
}""",
                """void BubbleBackground::Paint(gfx::Canvas* canvas, views::View* view) const {
  // Fill the contents with a round-rect region to match the border images.
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  SkColor fill = border_->color().ResolveToSkColor(view->GetColorProvider());
#if BUILDFLAG(IS_MAC)
  // Ass: frosted high-contrast Liquid Glass surface veil over NSGlassEffectView.
  if (border_->shadow() == BubbleBorder::STANDARD_SHADOW &&
      !AssMacReduceTransparencyEnabled() && SkColorGetA(fill) == 0xFF) {
    const bool dark =
        (SkColorGetR(fill) * 299 + SkColorGetG(fill) * 587 +
         SkColorGetB(fill) * 114) < 128000;
    fill = SkColorSetA(fill, dark ? 0xAE : 0xBC);
  }
#endif
  flags.setColor(fill);
  gfx::RectF bounds(view->GetLocalBounds());
  bounds.Inset(gfx::InsetsF(border_->GetInsets()));

  canvas->sk_canvas()->drawRRect(
      SkRRect(gfx::RRectF(bounds, border_->rounded_corners())), flags);
}""",
            ),
        ],
    )

    # Permission prompt buttons: crisp Ass hierarchy (Allow = solid ink primary,
    # Block / Allow this time = hairline secondary) instead of blue tonal pills.
    perm_bubble_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "permissions",
        "permission_prompt_bubble_base_view.cc",
    )
    patch_once(
        perm_bubble_cc,
        "// Ass: monochrome button hierarchy for one-time permission prompts.",
        """    allow_once_button->SetStyle(ui::ButtonStyle::kTonal);
    allow_always_button->SetStyle(ui::ButtonStyle::kTonal);
    block_button->SetStyle(ui::ButtonStyle::kTonal);""",
        """    // Ass: monochrome button hierarchy for one-time permission prompts.
    allow_once_button->SetStyle(ui::ButtonStyle::kDefault);
    allow_always_button->SetStyle(ui::ButtonStyle::kProminent);
    block_button->SetStyle(ui::ButtonStyle::kDefault);""",
    )
    patch_once(
        perm_bubble_cc,
        "// Ass: monochrome button hierarchy for binary permission prompts.",
        """    SetButtonStyle(ui::mojom::DialogButton::kOk, ui::ButtonStyle::kTonal);
    SetButtonStyle(ui::mojom::DialogButton::kCancel, ui::ButtonStyle::kTonal);""",
        """    // Ass: monochrome button hierarchy for binary permission prompts.
    SetButtonStyle(ui::mojom::DialogButton::kOk, ui::ButtonStyle::kProminent);
    SetButtonStyle(ui::mojom::DialogButton::kCancel, ui::ButtonStyle::kDefault);""",
    )

    # Anchor toolbar-less bubbles cleanly inside top-left of contents_container
    # (never overlapping Ass's sidebar or macOS traffic lights).
    bubble_anchor_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "bubble_anchor_util_views.cc"
    )
    patch_once(
        bubble_anchor_cc,
        "// Ass: anchor bubbles cleanly inside active web content viewport.",
        """  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  // Get position in view (taking RTL UI into account).""",
        """  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  // Ass: anchor bubbles cleanly inside active web content viewport.
  if (browser_view && browser_view->contents_container() &&
      browser_view->contents_container()->IsDrawn()) {
    gfx::Point content_origin =
        browser_view->contents_container()->GetBoundsInScreen().origin();
    content_origin += gfx::Vector2d(14, 14);
    return gfx::Rect(content_origin, gfx::Size());
  }
  // Get position in view (taking RTL UI into account).""",
    )

    # Strip Google/Chrome branding & blue Lottie artwork from WebAuthn Passkeys
    # and Autofill Passkey popups so every auth dialog matches Ass monochrome UI.
    webauthn_sheet_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "webauthn",
        "authenticator_request_sheet_view.cc",
    )
    patch_once(
        webauthn_sheet_cc,
        '#include "components/vector_icons/vector_icons.h"',
        '#include "ui/views/border.h"',
        '#include "components/vector_icons/vector_icons.h"\n#include "ui/views/background.h"\n#include "ui/views/border.h"',
    )
    patch_variants(
        webauthn_sheet_cc,
        "constexpr int kBadgeSize = 40;",
        [
            (
                """  constexpr int kImageHeight = 112;
  constexpr int kHeaderHeight =
      kImageHeight + kImageMarginTop + kImageMarginBottom;
  const int dialog_width = ChromeLayoutProvider::Get()->GetDistanceMetric(
      views::DISTANCE_MODAL_DIALOG_PREFERRED_WIDTH);
  const gfx::Size header_size(dialog_width, kHeaderHeight);

  // The actual illustration image is set in `UpdateIconImageFromModel`, below,
  // because it's not until that point that we know whether the light or dark
  // illustration should be used.
  std::unique_ptr<View> illustration;
  if (model()->lottie_illustrations()) {
    auto animation = std::make_unique<views::AnimatedImageView>();
    // `AnimatedImageView` will horizontally center if the width is larger than
    // the size from the Lottie file, but the height is just used to truncate
    // the image, so that is disabled with a very large value.
    animation->SetPreferredSize(gfx::Size(dialog_width, 9999));
    ConfigureHeaderIllustration(animation.get(), header_size);
    child_views_.step_illustration_animation_ = animation.get();
    illustration = std::move(animation);
  } else if (model()->vector_illustrations()) {
    auto image_view = std::make_unique<NonAccessibleImageView>();
    ConfigureHeaderIllustration(image_view.get(), header_size);
    child_views_.step_illustration_image_ = image_view.get();
    illustration = std::move(image_view);
  } else {
    return std::make_unique<views::View>();
  }

  // The container view has no layout, so its preferred size is hardcoded to
  // match the size of the header, and all overlays are absolutely positioned.
  auto header_view = std::make_unique<views::View>();
  header_view->SetPreferredSize(header_size);
  header_view->AddChildView(std::move(illustration));

  if (GetWidget()) {
    UpdateIconImageFromModel();
  }

  return header_view;""",
                """  // Ass: refined circular monochrome passkey emblem instead of Google blue Lottie.
  if (!model()->lottie_illustrations() && !model()->vector_illustrations()) {
    return std::make_unique<views::View>();
  }
  const int dialog_width = ChromeLayoutProvider::Get()->GetDistanceMetric(
      views::DISTANCE_MODAL_DIALOG_PREFERRED_WIDTH);
  constexpr int kAssHeaderH = 60;
  constexpr int kBadgeSize = 40;
  auto header_view = std::make_unique<views::View>();
  header_view->SetPreferredSize(gfx::Size(dialog_width, kAssHeaderH));
  auto* box = header_view->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kHorizontal));
  box->set_main_axis_alignment(views::BoxLayout::MainAxisAlignment::kCenter);
  box->set_cross_axis_alignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  auto badge = std::make_unique<views::View>();
  badge->SetPreferredSize(gfx::Size(kBadgeSize, kBadgeSize));
  badge->SetBackground(views::CreateRoundedRectBackground(
      ui::kColorButtonBackground, kBadgeSize / 2));
  badge->SetBorder(views::CreateRoundedRectBorder(1, kBadgeSize / 2,
                                                  ui::kColorSeparator));
  auto* badge_layout =
      badge->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kHorizontal));
  badge_layout->set_main_axis_alignment(
      views::BoxLayout::MainAxisAlignment::kCenter);
  badge_layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  auto icon = std::make_unique<NonAccessibleImageView>();
  icon->SetImage(ui::ImageModel::FromVectorIcon(
      vector_icons::kPasskeyIcon, ui::kColorDialogForeground, 20));
  badge->AddChildView(std::move(icon));
  header_view->AddChildView(std::move(badge));
  return header_view;""",
            ),
            (
                """  // Ass: monochrome passkey emblem instead of Google blue Lottie.
  if (!model()->lottie_illustrations() && !model()->vector_illustrations()) {
    return std::make_unique<views::View>();
  }
  const int dialog_width = ChromeLayoutProvider::Get()->GetDistanceMetric(
      views::DISTANCE_MODAL_DIALOG_PREFERRED_WIDTH);
  constexpr int kAssHeaderH = 68;
  constexpr int kBadgeSize = 48;
  auto header_view = std::make_unique<views::View>();
  header_view->SetPreferredSize(gfx::Size(dialog_width, kAssHeaderH));
  auto* box = header_view->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kHorizontal));
  box->set_main_axis_alignment(views::BoxLayout::MainAxisAlignment::kCenter);
  box->set_cross_axis_alignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  auto badge = std::make_unique<views::View>();
  badge->SetPreferredSize(gfx::Size(kBadgeSize, kBadgeSize));
  badge->SetBackground(
      views::CreateRoundedRectBackground(ui::kColorButtonBackgroundTonal, 12));
  badge->SetBorder(
      views::CreateRoundedRectBorder(1, 12, ui::kColorSeparator));
  auto* badge_layout =
      badge->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kHorizontal));
  badge_layout->set_main_axis_alignment(
      views::BoxLayout::MainAxisAlignment::kCenter);
  badge_layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  auto icon = std::make_unique<NonAccessibleImageView>();
  icon->SetImage(ui::ImageModel::FromVectorIcon(
      vector_icons::kPasskeyIcon, ui::kColorDialogForeground, 24));
  badge->AddChildView(std::move(icon));
  header_view->AddChildView(std::move(badge));
  return header_view;""",
                """  // Ass: refined circular monochrome passkey emblem instead of Google blue Lottie.
  if (!model()->lottie_illustrations() && !model()->vector_illustrations()) {
    return std::make_unique<views::View>();
  }
  const int dialog_width = ChromeLayoutProvider::Get()->GetDistanceMetric(
      views::DISTANCE_MODAL_DIALOG_PREFERRED_WIDTH);
  constexpr int kAssHeaderH = 60;
  constexpr int kBadgeSize = 40;
  auto header_view = std::make_unique<views::View>();
  header_view->SetPreferredSize(gfx::Size(dialog_width, kAssHeaderH));
  auto* box = header_view->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kHorizontal));
  box->set_main_axis_alignment(views::BoxLayout::MainAxisAlignment::kCenter);
  box->set_cross_axis_alignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  auto badge = std::make_unique<views::View>();
  badge->SetPreferredSize(gfx::Size(kBadgeSize, kBadgeSize));
  badge->SetBackground(views::CreateRoundedRectBackground(
      ui::kColorButtonBackground, kBadgeSize / 2));
  badge->SetBorder(views::CreateRoundedRectBorder(1, kBadgeSize / 2,
                                                  ui::kColorSeparator));
  auto* badge_layout =
      badge->SetLayoutManager(std::make_unique<views::BoxLayout>(
          views::BoxLayout::Orientation::kHorizontal));
  badge_layout->set_main_axis_alignment(
      views::BoxLayout::MainAxisAlignment::kCenter);
  badge_layout->set_cross_axis_alignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  auto icon = std::make_unique<NonAccessibleImageView>();
  icon->SetImage(ui::ImageModel::FromVectorIcon(
      vector_icons::kPasskeyIcon, ui::kColorDialogForeground, 20));
  badge->AddChildView(std::move(icon));
  header_view->AddChildView(std::move(badge));
  return header_view;""",
            ),
        ],
    )

    webauthn_ctrl_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "webauthn",
        "authenticator_request_dialog_controller.cc",
    )
    patch_once(
        webauthn_ctrl_cc,
        "// Ass: monochrome passkey icon instead of blue Chrome logo.",
        """                case AuthenticatorType::kTouchID:
                  return vector_icons::kProductRefreshIcon;""",
        """                case AuthenticatorType::kTouchID:
                  // Ass: monochrome passkey icon instead of blue Chrome logo.
                  return vector_icons::kPasskeyIcon;""",
    )

    autofill_popup_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "autofill",
        "popup",
        "popup_cell_utils.cc",
    )
    patch_once(
        autofill_popup_cc,
        "// Ass: monochrome settings gear instead of Chrome wheel.",
        """    case Suggestion::Icon::kSettings:
      return ImageModelFromVectorIcon(::features::IsRoundedIconsEnabled()
                                          ? omnibox::kChromeProductIcon
                                          : omnibox::kProductOldIcon,
                                      kIconSize);""",
        """    case Suggestion::Icon::kSettings:
      // Ass: monochrome settings gear instead of Chrome wheel.
      return ImageModelFromVectorIcon(vector_icons::kSettingsIcon, kIconSize);""",
    )

    # De-Chrome WebAuthn & Password Manager strings (`Your Chrome profile` -> `Your ass profile`).
    for rel_grd, replacements in [
        (
            os.path.join("chrome", "app", "generated_resources.grd"),
            [("Your Chrome profile", "Your ass profile")],
        ),
        (
            os.path.join("components", "password_manager_strings.grdp"),
            [
                ("Passkey • your Chrome Profile", "Passkey • your ass profile"),
                (">\n    Chrome Passwords\n", ">\n    ass Passwords\n"),
            ],
        ),
    ]:
        grd_path = os.path.join(src, rel_grd)
        if os.path.isfile(grd_path):
            raw = read_text(grd_path)
            updated = raw
            for old_s, new_s in replacements:
                updated = updated.replace(old_s, new_s)
            if updated != raw:
                write_text(grd_path, updated)

    # Allow Ass floating chrome/popover WebUIs (`chrome://ass-chrome`,
    # `chrome://ass-popover`) to receive hover/mousemove, tooltips, and
    # click-through first mouse events while their popup NSWindow is inactive.
    rwhv_mac_delegate_mm = os.path.join(
        src,
        "chrome",
        "browser",
        "renderer_host",
        "chrome_render_widget_host_view_mac_delegate.mm",
    )
    patch_once(
        rwhv_mac_delegate_mm,
        "IsAssChromeWebUIURL(",
        """  // For Top Chrome WebUIs, allows inactive windows to accept
  // mouse events as long as the application is active. This
  // mimics the behavior of views UI.
  if (IsTopChromeWebUIURL(webContents->GetVisibleURL()) ||
      IsTopChromeUntrustedWebUIURL(webContents->GetVisibleURL())) {
    return AcceptMouseEvents::kWhenInActiveApp;
  }""",
        """  // For Top Chrome WebUIs and Ass floating chrome/popover overlays, allow
  // inactive windows to accept hover and first-click mouse events as long as
  // the application is active.
  auto IsAssChromeWebUIURL = [](const GURL& url) {
    return url.SchemeIs("chrome") &&
           (url.host() == "ass-chrome" || url.host() == "ass-popover");
  };
  if (IsTopChromeWebUIURL(webContents->GetVisibleURL()) ||
      IsTopChromeUntrustedWebUIURL(webContents->GetVisibleURL()) ||
      IsAssChromeWebUIURL(webContents->GetVisibleURL())) {
    return AcceptMouseEvents::kWhenInActiveApp;
  }""",
    )
    patch_once(
        rwhv_mac_delegate_mm,
        'webContents->GetVisibleURL().host() == "ass-chrome"',
        """  // For Top Chrome WebUIs, allows non-key windows to accept
  // tooltip events.
  if (IsTopChromeWebUIURL(webContents->GetVisibleURL()) ||
      IsTopChromeUntrustedWebUIURL(webContents->GetVisibleURL())) {
    return AcceptTooltipEvents::kWhenInActiveApp;
  }""",
        """  // For Top Chrome WebUIs and Ass chrome overlays, allow non-key windows to
  // accept tooltip events.
  if (IsTopChromeWebUIURL(webContents->GetVisibleURL()) ||
      IsTopChromeUntrustedWebUIURL(webContents->GetVisibleURL()) ||
      (webContents->GetVisibleURL().SchemeIs("chrome") &&
       (webContents->GetVisibleURL().host() == "ass-chrome" ||
        webContents->GetVisibleURL().host() == "ass-popover"))) {
    return AcceptTooltipEvents::kWhenInActiveApp;
  }""",
    )
    patch_once(
        rwhv_mac_delegate_mm,
        "// Ass: allow right click on inactive chrome overlay to focus.",
        """  // For Top Chrome WebUIs, allow right click to make the view first responder.
  if (IsTopChromeWebUIURL(webContents->GetVisibleURL()) ||
      IsTopChromeUntrustedWebUIURL(webContents->GetVisibleURL())) {
    return YES;
  }""",
        """  // For Top Chrome WebUIs, allow right click to make the view first responder.
  // Ass: allow right click on inactive chrome overlay to focus.
  if (IsTopChromeWebUIURL(webContents->GetVisibleURL()) ||
      IsTopChromeUntrustedWebUIURL(webContents->GetVisibleURL()) ||
      (webContents->GetVisibleURL().SchemeIs("chrome") &&
       (webContents->GetVisibleURL().host() == "ass-chrome" ||
        webContents->GetVisibleURL().host() == "ass-popover"))) {
    return YES;
  }""",
    )

    # 4b. UnloadController & StartupBrowserCreatorImpl session snapshot hooks.
    unload_h = os.path.join(src, "chrome", "browser", "ui", "unload_controller.h")
    patch_once(
        unload_h,
        "SetAssBrowserClosingHook",
        "  base::WeakPtr<UnloadController> GetWeakPtr();",
        """  using AssBrowserClosingHook = void (*)(BrowserWindowInterface*);
  static void SetAssBrowserClosingHook(AssBrowserClosingHook hook);

  base::WeakPtr<UnloadController> GetWeakPtr();""",
    )
    unload_cc = os.path.join(src, "chrome", "browser", "ui", "unload_controller.cc")
    patch_once(
        unload_cc,
        "g_ass_browser_closing_hook",
        """}  // namespace

////////////////////////////////////////////////////////////////////////////////
// UnloadController, public:""",
        """UnloadController::AssBrowserClosingHook g_ass_browser_closing_hook = nullptr;

}  // namespace

// static
void UnloadController::SetAssBrowserClosingHook(AssBrowserClosingHook hook) {
  g_ass_browser_closing_hook = hook;
}

////////////////////////////////////////////////////////////////////////////////
// UnloadController, public:""",
    )
    patch_once(
        unload_cc,
        "g_ass_browser_closing_hook(",
        """  if (!HandleBeforeClose()) {
    return;
  }""",
        """  if (!HandleBeforeClose()) {
    return;
  }

  if (g_ass_browser_closing_hook) {
    g_ass_browser_closing_hook(browser_);
  }""",
    )

    startup_impl_h = os.path.join(
        src, "chrome", "browser", "ui", "startup", "startup_browser_creator_impl.h"
    )
    patch_once(
        startup_impl_h,
        "SetAssStartupSessionReconcileFn",
        "  static void MaybeToggleFullscreen(BrowserWindowInterface* browser);",
        """  using AssStartupSessionReconcileFn = void (*)(Profile*,
                                                BrowserWindowInterface*,
                                                bool,
                                                bool);
  static void SetAssStartupSessionReconcileFn(AssStartupSessionReconcileFn fn);

  static void MaybeToggleFullscreen(BrowserWindowInterface* browser);""",
    )
    startup_impl_cc = os.path.join(
        src, "chrome", "browser", "ui", "startup", "startup_browser_creator_impl.cc"
    )
    patch_once(
        startup_impl_cc,
        "SetAssStartupSessionReconcileFn(",
        """// static
void StartupBrowserCreatorImpl::MaybeToggleFullscreen(""",
        """namespace {
StartupBrowserCreatorImpl::AssStartupSessionReconcileFn
    g_ass_startup_session_reconcile_fn = nullptr;
}  // namespace

// static
void StartupBrowserCreatorImpl::SetAssStartupSessionReconcileFn(
    AssStartupSessionReconcileFn fn) {
  g_ass_startup_session_reconcile_fn = fn;
}

// static
void StartupBrowserCreatorImpl::MaybeToggleFullscreen(""",
    )
    patch_once(
        startup_impl_cc,
        "g_ass_startup_session_reconcile_fn(",
        """  BrowserWindowInterface* browser = RestoreOrCreateBrowser(
      tabs, behavior, restore_options, process_startup, is_post_crash_launch);""",
        """  BrowserWindowInterface* browser = RestoreOrCreateBrowser(
      tabs, behavior, restore_options, process_startup, is_post_crash_launch);
  if (g_ass_startup_session_reconcile_fn &&
      result.launch_result != LaunchResult::kWithGivenUrls) {
    g_ass_startup_session_reconcile_fn(
        profile_, browser,
        process_startup == chrome::startup::IsProcessStartup::kYes,
        is_post_crash_launch);
  }""",
    )

    # 37. Systemic Ass Native Bubble Overhaul:
    # - Anchor all LocationBarBubbleDelegateView bubbles (30+: Passwords,
    #   Biometric Screen Lock, Autofill Address/Card/IBAN/Reauth, Translate,
    #   File System Access, Choosers, Sharing, Intent Picker) cleanly inside
    #   the top-right corner of the active web viewport (`contents_container`,
    #   16px x 14px inset) across all 4 layouts (Left/Right Sidebar, Top Bar,
    #   Compact Hover) instead of Chromium's hidden 0x0 top_container at (0,0).
    # - Strip all hardcoded Google blue/green/red PNG & Lottie header cartoons
    #   globally at LocationBarBubbleDelegateView + PasswordBubbleViewBase.
    # - Apply unified Ass card craft (14px radius, 1px monochrome hairline
    #   border, balanced margins) across all DIALOG_SHADOW bubbles and clean
    #   up Password Manager branding to "Ass Passwords".
    lbdv_h = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "location_bar",
        "location_bar_bubble_delegate_view.h",
    )
    patch_once(
        lbdv_h,
        "gfx::Rect GetAnchorRect() const override;",
        """  // views::BubbleDialogDelegateView:
  gfx::Rect GetAnchorBoundsInScreen() const override;""",
        """  // views::BubbleDialogDelegateView:
  gfx::Rect GetAnchorRect() const override;
  gfx::Rect GetAnchorBoundsInScreen() const override;""",
    )

    lbdv_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "location_bar",
        "location_bar_bubble_delegate_view.cc",
    )
    patch_once(
        lbdv_cc,
        '#include "chrome/browser/ui/views/frame/top_container_view.h"',
        '#include "chrome/browser/ui/views/frame/browser_view.h"',
        """#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/top_container_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#include "ui/gfx/geometry/rounded_corners_f.h\"""",
    )
    patch_once(
        lbdv_cc,
        "// Ass: unified compact monochrome card geometry for all location-bar bubbles.",
        """  SetAccessibleWindowRole(GetAccessibleRoleForReason(display_reason_));
}""",
        """  SetAccessibleWindowRole(GetAccessibleRoleForReason(display_reason_));
  // Ass: unified compact monochrome card geometry for all location-bar bubbles.
  set_corner_radius(14);
  set_frame_margins({.contents = gfx::Insets::TLBR(8, 14, 12, 14),
                     .title = gfx::Insets::TLBR(12, 14, 4, 14),
                     .footnote = gfx::Insets::TLBR(8, 14, 9, 14)});
}""",
    )
    patch_once(
        lbdv_cc,
        "// Ass: strip Google cartoons, enforce 1px hairline border, and snap anchor.",
        """  set_adjust_if_offscreen(true);
  GetBubbleFrameView()->SetPreferredArrowAdjustment(
      views::BubbleFrameView::PreferredArrowAdjustment::kOffset);
  SizeToContents();""",
        """  set_adjust_if_offscreen(true);
  // Ass: strip Google cartoons, enforce 1px hairline border, and snap anchor.
  if (auto* bf = GetBubbleFrameView()) {
    bf->SetHeaderView(nullptr);
    bf->SetPreferredArrowAdjustment(
        views::BubbleFrameView::PreferredArrowAdjustment::kOffset);
    if (auto* border = bf->bubble_border()) {
      border->set_draw_border_stroke(true);
      border->set_rounded_corners(gfx::RoundedCornersF(14));
    }
  }
  OnAnchorBoundsChanged();
  SizeToContents();""",
    )
    patch_once(
        lbdv_cc,
        "gfx::Rect LocationBarBubbleDelegateView::GetAnchorRect() const {",
        """gfx::Rect LocationBarBubbleDelegateView::GetAnchorBoundsInScreen() const {""",
        """gfx::Rect LocationBarBubbleDelegateView::GetAnchorRect() const {
  BrowserView* browser_view = nullptr;
  if (web_contents()) {
    if (tabs::TabInterface* tab =
            tabs::TabInterface::MaybeGetFromContents(web_contents())) {
      if (BrowserWindowInterface* browser = tab->GetBrowserWindowInterface()) {
        browser_view = BrowserView::GetBrowserViewForBrowser(browser);
      }
    }
  }
  if (!browser_view && anchor_widget()) {
    browser_view = BrowserView::GetBrowserViewForNativeWindow(
        anchor_widget()->GetNativeWindow());
  }
  if (browser_view && browser_view->contents_container() &&
      browser_view->contents_container()->IsDrawn()) {
    views::View* anchor_view = GetAnchorView();
    const bool use_ass_viewport_anchor =
        !anchor_view || !anchor_view->IsDrawn() ||
        anchor_view == browser_view->top_container() ||
        anchor_view == browser_view->GetLocationBarView() ||
        anchor_view->height() <= 4;
    if (use_ass_viewport_anchor) {
      const gfx::Rect vp =
          browser_view->contents_container()->GetBoundsInScreen();
      if (!vp.IsEmpty()) {
        const int x = base::i18n::IsRTL() ? (vp.x() + 16) : (vp.right() - 16);
        return gfx::Rect(x, vp.y() + 14, 0, 0);
      }
    }
  }
  return views::BubbleDialogDelegateView::GetAnchorRect();
}

gfx::Rect LocationBarBubbleDelegateView::GetAnchorBoundsInScreen() const {""",
    )

    native_widget_mac_mm = os.path.join(
        src, "ui", "views", "widget", "native_widget_mac.mm"
    )
    patch_once(
        native_widget_mac_mm,
        "#import <QuartzCore/QuartzCore.h>",
        "#import <Cocoa/Cocoa.h>",
        "#import <Cocoa/Cocoa.h>\n#import <QuartzCore/QuartzCore.h>",
    )
    patch_variants(
        native_widget_mac_mm,
        "AssBubbleGlassView",
        [
            (
                """}  // namespace internal
}  // namespace views""",
                """}  // namespace internal
}  // namespace views

API_AVAILABLE(macos(26.0))
@interface AssBubbleGlassView : NSGlassEffectView
@end

@implementation AssBubbleGlassView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

@interface AssBubbleVisualEffectView : NSVisualEffectView
@end

@implementation AssBubbleVisualEffectView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

namespace views {

// Ass: Native macOS Liquid Glass + 120Hz --ease-out motion for all Chromium
// BubbleDialogDelegate & DialogDelegate bubbles/modals (Passwords, Biometric,
// WebAuthn, Permissions, Autofill, Extensions, Translate, Choosers, etc.).
namespace {
NSString* const kAssBubbleGlassId = @"dev.ass.browser.BubbleLiquidGlass";
}  // namespace

bool AssMacReduceTransparencyEnabled() {
  @autoreleasepool {
    return [[NSWorkspace sharedWorkspace]
        accessibilityDisplayShouldReduceTransparency];
  }
}

void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark,
                                    uint32_t bg_color) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw || [nsw isSheet]) {
      return;
    }
    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [nsw setOpaque:NO];
    [nsw setBackgroundColor:[[NSColor windowBackgroundColor]
                                colorWithAlphaComponent:0.001]];
    [nsw setHasShadow:NO];
    [content setWantsLayer:YES];
    if (CALayer* content_layer = [content layer]) {
      content_layer.opaque = NO;
    }

    if (AssMacReduceTransparencyEnabled()) {
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
          [sub removeFromSuperview];
        }
      }
      [CATransaction commit];
      [nsw invalidateShadow];
      return;
    }

    const NSRect content_bounds = [content bounds];
    if (content_bounds.size.width <= 0 || content_bounds.size.height <= 0) {
      [CATransaction commit];
      return;
    }

    NSRect target_frame = content_bounds;
    if (dip_rect_in_window.width() > 0 && dip_rect_in_window.height() > 0) {
      const CGFloat x = static_cast<CGFloat>(dip_rect_in_window.x());
      const CGFloat w = static_cast<CGFloat>(dip_rect_in_window.width());
      const CGFloat h = static_cast<CGFloat>(dip_rect_in_window.height());
      const CGFloat y = [content isFlipped]
                            ? static_cast<CGFloat>(dip_rect_in_window.y())
                            : (content_bounds.size.height -
                               static_cast<CGFloat>(dip_rect_in_window.y()) -
                               h);
      NSRect clamped =
          NSIntersectionRect(NSMakeRect(x, y, w, h), content_bounds);
      if (!NSIsEmptyRect(clamped)) {
        target_frame = clamped;
      }
    }

    if (@available(macOS 26.0, *)) {
      AssBubbleGlassView* glass = nil;
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
          if ([sub isKindOfClass:[AssBubbleGlassView class]]) {
            glass = static_cast<AssBubbleGlassView*>(sub);
          } else {
            [sub removeFromSuperview];
          }
        }
      }
      const BOOL created = (glass == nil);
      if (created) {
        glass = [[AssBubbleGlassView alloc] initWithFrame:target_frame];
        glass.identifier = kAssBubbleGlassId;
        glass.wantsLayer = YES;
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      } else if ([[content subviews] firstObject] != glass) {
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      }
      const BOOL frame_changed = created || !NSEqualRects(glass.frame, target_frame);
      glass.wantsLayer = YES;
      glass.frame = target_frame;
      glass.autoresizingMask = NSViewNotSizable;
      glass.style = NSGlassEffectViewStyleRegular;
      glass.cornerRadius = static_cast<CGFloat>(corner_radius);
      glass.appearance = [NSAppearance
          appearanceNamed:(dark ? NSAppearanceNameDarkAqua
                                : NSAppearanceNameAqua)];
      glass.tintColor = [NSColor
          colorWithSRGBRed:static_cast<CGFloat>((bg_color >> 16) & 0xFF) / 255.0
                     green:static_cast<CGFloat>((bg_color >> 8) & 0xFF) / 255.0
                      blue:static_cast<CGFloat>(bg_color & 0xFF) / 255.0
                     alpha:(dark ? 0.42 : 0.48)];
      if (@available(macOS 27.0, *)) {
        glass.effectIsInteractive = NO;
      }
      if (frame_changed) {
        [glass setNeedsLayout:YES];
        [glass layoutSubtreeIfNeeded];
        [glass setNeedsDisplay:YES];
      }
      [CATransaction commit];
      if (created || frame_changed) {
        [nsw invalidateShadow];
      }
      return;
    }

    AssBubbleVisualEffectView* glass = nil;
    for (NSView* sub in [[content subviews] copy]) {
      if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
        if ([sub isKindOfClass:[AssBubbleVisualEffectView class]]) {
          glass = static_cast<AssBubbleVisualEffectView*>(sub);
        } else {
          [sub removeFromSuperview];
        }
      }
    }
    const BOOL created = (glass == nil);
    if (created) {
      glass = [[AssBubbleVisualEffectView alloc] initWithFrame:target_frame];
      glass.identifier = kAssBubbleGlassId;
      glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      glass.state = NSVisualEffectStateActive;
      glass.wantsLayer = YES;
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    } else if ([[content subviews] firstObject] != glass) {
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    }
    const BOOL frame_changed = created || !NSEqualRects(glass.frame, target_frame);
    glass.wantsLayer = YES;
    glass.frame = target_frame;
    glass.autoresizingMask = NSViewNotSizable;
    glass.material =
        dark ? NSVisualEffectMaterialHUDWindow : NSVisualEffectMaterialPopover;
    glass.appearance = [NSAppearance
        appearanceNamed:(dark ? NSAppearanceNameVibrantDark
                              : NSAppearanceNameVibrantLight)];
    glass.state = NSVisualEffectStateActive;
    glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    if (CALayer* layer = glass.layer) {
      layer.cornerRadius = static_cast<CGFloat>(corner_radius);
      layer.masksToBounds = YES;
    }
    if (frame_changed) {
      [glass setNeedsLayout:YES];
      [glass layoutSubtreeIfNeeded];
      [glass setNeedsDisplay:YES];
    }
    [CATransaction commit];
    if (created || frame_changed) {
      [nsw invalidateShadow];
    }
  }
}

void AssAnimateBubbleEnterMac(gfx::NativeWindow window, bool anchor_right) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setAnimationBehavior:NSWindowAnimationBehaviorNone];
    const BOOL reduce_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    CAMediaTimingFunction* ease_out =
        [CAMediaTimingFunction functionWithControlPoints:0.23f :1.0f :0.32f :1.0f];

    [nsw setAlphaValue:0.0];
    [NSAnimationContext
        runAnimationGroup:^(NSAnimationContext* ctx) {
          ctx.duration = reduce_motion ? 0.10 : 0.17;
          ctx.timingFunction = ease_out;
          [[nsw animator] setAlphaValue:1.0];
        }
        completionHandler:nil];

    if (reduce_motion) {
      return;
    }

    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    content.wantsLayer = YES;
    CALayer* layer = content.layer;
    if (!layer) {
      return;
    }
    const CGRect lb = layer.bounds;
    if (lb.size.width <= 0 || lb.size.height <= 0) {
      return;
    }
    const BOOL flipped = [layer isGeometryFlipped];
    const CGFloat top_y = flipped ? CGRectGetMinY(lb) : CGRectGetMaxY(lb);
    const CGFloat dy = flipped ? -6.0 : 6.0;
    const CGFloat px =
        CGRectGetMinX(lb) + lb.size.width * (anchor_right ? 0.85 : 0.15);
    const CGFloat ox = px - lb.size.width * layer.anchorPoint.x;
    const CGFloat oy = top_y - lb.size.height * layer.anchorPoint.y;

    CATransform3D start = CATransform3DIdentity;
    start = CATransform3DTranslate(start, ox, oy + dy, 0.0);
    start = CATransform3DScale(start, 0.96, 0.96, 1.0);
    start = CATransform3DTranslate(start, -ox, -oy, 0.0);

    CABasicAnimation* anim = [CABasicAnimation animationWithKeyPath:@"transform"];
    anim.fromValue = [NSValue valueWithCATransform3D:start];
    anim.toValue = [NSValue valueWithCATransform3D:CATransform3DIdentity];
    anim.duration = 0.17;
    anim.timingFunction = ease_out;
    anim.fillMode = kCAFillModeBackwards;
    anim.removedOnCompletion = YES;
    [layer removeAnimationForKey:@"assBubbleEnter"];
    [layer addAnimation:anim forKey:@"assBubbleEnter"];
  }
}

void AssPrepareBubbleExitMac(gfx::NativeWindow window) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    const BOOL reduce_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    [nsw setAnimationBehavior:reduce_motion
                                  ? NSWindowAnimationBehaviorNone
                                  : NSWindowAnimationBehaviorUtilityWindow];
  }
}

}  // namespace views""",
            ),
            (
                """}  // namespace internal

// Ass: Native macOS Liquid Glass + 120Hz --ease-out motion for all Chromium
// BubbleDialogDelegate bubbles (Passwords, Biometric, Permissions, Autofill,
// Translate, Choosers, etc.).
namespace {
NSString* const kAssBubbleGlassId = @"dev.ass.browser.BubbleLiquidGlass";
}  // namespace

bool AssMacReduceTransparencyEnabled() {
  @autoreleasepool {
    return [[NSWorkspace sharedWorkspace]
        accessibilityDisplayShouldReduceTransparency];
  }
}

void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    [nsw setOpaque:NO];
    [nsw setBackgroundColor:[NSColor clearColor]];
    [nsw setHasShadow:NO];

    if (AssMacReduceTransparencyEnabled()) {
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
          [sub removeFromSuperview];
        }
      }
      return;
    }

    const NSRect content_bounds = [content bounds];
    CGFloat x = static_cast<CGFloat>(dip_rect_in_window.x());
    CGFloat w = static_cast<CGFloat>(dip_rect_in_window.width());
    CGFloat h = static_cast<CGFloat>(dip_rect_in_window.height());
    CGFloat y = [content isFlipped]
                    ? static_cast<CGFloat>(dip_rect_in_window.y())
                    : (content_bounds.size.height -
                       static_cast<CGFloat>(dip_rect_in_window.y()) - h);
    NSRect target_frame = (w > 0 && h > 0) ? NSMakeRect(x, y, w, h) : content_bounds;

    if (@available(macOS 26.0, *)) {
      NSGlassEffectView* glass = nil;
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
          if ([sub isKindOfClass:[NSGlassEffectView class]]) {
            glass = static_cast<NSGlassEffectView*>(sub);
          } else {
            [sub removeFromSuperview];
          }
        }
      }
      if (!glass) {
        glass = [[NSGlassEffectView alloc] initWithFrame:target_frame];
        glass.identifier = kAssBubbleGlassId;
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      }
      glass.frame = target_frame;
      glass.autoresizingMask = NSViewNotSizable;
      glass.style = NSGlassEffectViewStyleRegular;
      glass.cornerRadius = static_cast<CGFloat>(corner_radius);
      glass.appearance = [NSAppearance
          appearanceNamed:(dark ? NSAppearanceNameDarkAqua
                                : NSAppearanceNameAqua)];
      glass.tintColor = nil;
      if (@available(macOS 27.0, *)) {
        glass.effectIsInteractive = NO;
      }
      return;
    }

    NSVisualEffectView* glass = nil;
    for (NSView* sub in [content subviews]) {
      if ([sub isKindOfClass:[NSVisualEffectView class]] &&
          [sub.identifier isEqualToString:kAssBubbleGlassId]) {
        glass = static_cast<NSVisualEffectView*>(sub);
        break;
      }
    }
    if (!glass) {
      glass = [[NSVisualEffectView alloc] initWithFrame:target_frame];
      glass.identifier = kAssBubbleGlassId;
      glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      glass.state = NSVisualEffectStateActive;
      glass.wantsLayer = YES;
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    }
    glass.frame = target_frame;
    glass.autoresizingMask = NSViewNotSizable;
    glass.material =
        dark ? NSVisualEffectMaterialHUDWindow : NSVisualEffectMaterialPopover;
    glass.appearance = [NSAppearance
        appearanceNamed:(dark ? NSAppearanceNameVibrantDark
                              : NSAppearanceNameVibrantLight)];
    glass.state = NSVisualEffectStateActive;
    glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    glass.wantsLayer = YES;
    if (CALayer* layer = glass.layer) {
      layer.cornerRadius = static_cast<CGFloat>(corner_radius);
      layer.masksToBounds = YES;
    }
  }
}

void AssAnimateBubbleEnterMac(gfx::NativeWindow window, bool anchor_right) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setAnimationBehavior:NSWindowAnimationBehaviorNone];
    const BOOL reduce_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    CAMediaTimingFunction* ease_out =
        [CAMediaTimingFunction functionWithControlPoints:0.23f :1.0f :0.32f :1.0f];

    [nsw setAlphaValue:0.0];
    [NSAnimationContext
        runAnimationGroup:^(NSAnimationContext* ctx) {
          ctx.duration = reduce_motion ? 0.10 : 0.17;
          ctx.timingFunction = ease_out;
          [[nsw animator] setAlphaValue:1.0];
        }
        completionHandler:nil];

    if (reduce_motion) {
      return;
    }

    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    content.wantsLayer = YES;
    CALayer* layer = content.layer;
    if (!layer) {
      return;
    }
    const CGRect lb = layer.bounds;
    if (lb.size.width <= 0 || lb.size.height <= 0) {
      return;
    }
    const BOOL flipped = [layer isGeometryFlipped];
    const CGFloat top_y = flipped ? CGRectGetMinY(lb) : CGRectGetMaxY(lb);
    const CGFloat dy = flipped ? -6.0 : 6.0;
    const CGFloat px =
        CGRectGetMinX(lb) + lb.size.width * (anchor_right ? 0.85 : 0.15);
    const CGFloat ox = px - lb.size.width * layer.anchorPoint.x;
    const CGFloat oy = top_y - lb.size.height * layer.anchorPoint.y;

    CATransform3D start = CATransform3DIdentity;
    start = CATransform3DTranslate(start, ox, oy + dy, 0.0);
    start = CATransform3DScale(start, 0.96, 0.96, 1.0);
    start = CATransform3DTranslate(start, -ox, -oy, 0.0);

    CABasicAnimation* anim = [CABasicAnimation animationWithKeyPath:@"transform"];
    anim.fromValue = [NSValue valueWithCATransform3D:start];
    anim.toValue = [NSValue valueWithCATransform3D:CATransform3DIdentity];
    anim.duration = 0.17;
    anim.timingFunction = ease_out;
    anim.fillMode = kCAFillModeBackwards;
    anim.removedOnCompletion = YES;
    [layer removeAnimationForKey:@"assBubbleEnter"];
    [layer addAnimation:anim forKey:@"assBubbleEnter"];
  }
}

void AssPrepareBubbleExitMac(gfx::NativeWindow window) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    const BOOL reduce_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    [nsw setAnimationBehavior:reduce_motion
                                  ? NSWindowAnimationBehaviorNone
                                  : NSWindowAnimationBehaviorUtilityWindow];
  }
}

}  // namespace views""",
                """}  // namespace internal
}  // namespace views

API_AVAILABLE(macos(26.0))
@interface AssBubbleGlassView : NSGlassEffectView
@end

@implementation AssBubbleGlassView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

@interface AssBubbleVisualEffectView : NSVisualEffectView
@end

@implementation AssBubbleVisualEffectView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

namespace views {

// Ass: Native macOS Liquid Glass + 120Hz --ease-out motion for all Chromium
// BubbleDialogDelegate & DialogDelegate bubbles/modals (Passwords, Biometric,
// WebAuthn, Permissions, Autofill, Extensions, Translate, Choosers, etc.).
namespace {
NSString* const kAssBubbleGlassId = @"dev.ass.browser.BubbleLiquidGlass";
}  // namespace

bool AssMacReduceTransparencyEnabled() {
  @autoreleasepool {
    return [[NSWorkspace sharedWorkspace]
        accessibilityDisplayShouldReduceTransparency];
  }
}

void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark,
                                    uint32_t bg_color) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw || [nsw isSheet]) {
      return;
    }
    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [nsw setOpaque:NO];
    [nsw setBackgroundColor:[[NSColor windowBackgroundColor]
                                colorWithAlphaComponent:0.001]];
    [nsw setHasShadow:NO];
    [content setWantsLayer:YES];
    if (CALayer* content_layer = [content layer]) {
      content_layer.opaque = NO;
    }

    if (AssMacReduceTransparencyEnabled()) {
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
          [sub removeFromSuperview];
        }
      }
      [CATransaction commit];
      [nsw invalidateShadow];
      return;
    }

    const NSRect content_bounds = [content bounds];
    if (content_bounds.size.width <= 0 || content_bounds.size.height <= 0) {
      [CATransaction commit];
      return;
    }

    NSRect target_frame = content_bounds;
    if (dip_rect_in_window.width() > 0 && dip_rect_in_window.height() > 0) {
      const CGFloat x = static_cast<CGFloat>(dip_rect_in_window.x());
      const CGFloat w = static_cast<CGFloat>(dip_rect_in_window.width());
      const CGFloat h = static_cast<CGFloat>(dip_rect_in_window.height());
      const CGFloat y = [content isFlipped]
                            ? static_cast<CGFloat>(dip_rect_in_window.y())
                            : (content_bounds.size.height -
                               static_cast<CGFloat>(dip_rect_in_window.y()) -
                               h);
      NSRect clamped =
          NSIntersectionRect(NSMakeRect(x, y, w, h), content_bounds);
      if (!NSIsEmptyRect(clamped)) {
        target_frame = clamped;
      }
    }

    if (@available(macOS 26.0, *)) {
      AssBubbleGlassView* glass = nil;
      for (NSView* sub in [[content subviews] copy]) {
        if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
          if ([sub isKindOfClass:[AssBubbleGlassView class]]) {
            glass = static_cast<AssBubbleGlassView*>(sub);
          } else {
            [sub removeFromSuperview];
          }
        }
      }
      const BOOL created = (glass == nil);
      if (created) {
        glass = [[AssBubbleGlassView alloc] initWithFrame:target_frame];
        glass.identifier = kAssBubbleGlassId;
        glass.wantsLayer = YES;
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      } else if ([[content subviews] firstObject] != glass) {
        [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
      }
      const BOOL frame_changed = created || !NSEqualRects(glass.frame, target_frame);
      glass.wantsLayer = YES;
      glass.frame = target_frame;
      glass.autoresizingMask = NSViewNotSizable;
      glass.style = NSGlassEffectViewStyleRegular;
      glass.cornerRadius = static_cast<CGFloat>(corner_radius);
      glass.appearance = [NSAppearance
          appearanceNamed:(dark ? NSAppearanceNameDarkAqua
                                : NSAppearanceNameAqua)];
      glass.tintColor = [NSColor
          colorWithSRGBRed:static_cast<CGFloat>((bg_color >> 16) & 0xFF) / 255.0
                     green:static_cast<CGFloat>((bg_color >> 8) & 0xFF) / 255.0
                      blue:static_cast<CGFloat>(bg_color & 0xFF) / 255.0
                     alpha:(dark ? 0.42 : 0.48)];
      if (@available(macOS 27.0, *)) {
        glass.effectIsInteractive = NO;
      }
      if (frame_changed) {
        [glass setNeedsLayout:YES];
        [glass layoutSubtreeIfNeeded];
        [glass setNeedsDisplay:YES];
      }
      [CATransaction commit];
      if (created || frame_changed) {
        [nsw invalidateShadow];
      }
      return;
    }

    AssBubbleVisualEffectView* glass = nil;
    for (NSView* sub in [[content subviews] copy]) {
      if ([sub.identifier isEqualToString:kAssBubbleGlassId]) {
        if ([sub isKindOfClass:[AssBubbleVisualEffectView class]]) {
          glass = static_cast<AssBubbleVisualEffectView*>(sub);
        } else {
          [sub removeFromSuperview];
        }
      }
    }
    const BOOL created = (glass == nil);
    if (created) {
      glass = [[AssBubbleVisualEffectView alloc] initWithFrame:target_frame];
      glass.identifier = kAssBubbleGlassId;
      glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      glass.state = NSVisualEffectStateActive;
      glass.wantsLayer = YES;
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    } else if ([[content subviews] firstObject] != glass) {
      [content addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    }
    const BOOL frame_changed = created || !NSEqualRects(glass.frame, target_frame);
    glass.wantsLayer = YES;
    glass.frame = target_frame;
    glass.autoresizingMask = NSViewNotSizable;
    glass.material =
        dark ? NSVisualEffectMaterialHUDWindow : NSVisualEffectMaterialPopover;
    glass.appearance = [NSAppearance
        appearanceNamed:(dark ? NSAppearanceNameVibrantDark
                              : NSAppearanceNameVibrantLight)];
    glass.state = NSVisualEffectStateActive;
    glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    if (CALayer* layer = glass.layer) {
      layer.cornerRadius = static_cast<CGFloat>(corner_radius);
      layer.masksToBounds = YES;
    }
    if (frame_changed) {
      [glass setNeedsLayout:YES];
      [glass layoutSubtreeIfNeeded];
      [glass setNeedsDisplay:YES];
    }
    [CATransaction commit];
    if (created || frame_changed) {
      [nsw invalidateShadow];
    }
  }
}

void AssAnimateBubbleEnterMac(gfx::NativeWindow window, bool anchor_right) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    [nsw setAnimationBehavior:NSWindowAnimationBehaviorNone];
    const BOOL reduce_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    CAMediaTimingFunction* ease_out =
        [CAMediaTimingFunction functionWithControlPoints:0.23f :1.0f :0.32f :1.0f];

    [nsw setAlphaValue:0.0];
    [NSAnimationContext
        runAnimationGroup:^(NSAnimationContext* ctx) {
          ctx.duration = reduce_motion ? 0.10 : 0.17;
          ctx.timingFunction = ease_out;
          [[nsw animator] setAlphaValue:1.0];
        }
        completionHandler:nil];

    if (reduce_motion) {
      return;
    }

    NSView* content = [nsw contentView];
    if (!content) {
      return;
    }
    content.wantsLayer = YES;
    CALayer* layer = content.layer;
    if (!layer) {
      return;
    }
    const CGRect lb = layer.bounds;
    if (lb.size.width <= 0 || lb.size.height <= 0) {
      return;
    }
    const BOOL flipped = [layer isGeometryFlipped];
    const CGFloat top_y = flipped ? CGRectGetMinY(lb) : CGRectGetMaxY(lb);
    const CGFloat dy = flipped ? -6.0 : 6.0;
    const CGFloat px =
        CGRectGetMinX(lb) + lb.size.width * (anchor_right ? 0.85 : 0.15);
    const CGFloat ox = px - lb.size.width * layer.anchorPoint.x;
    const CGFloat oy = top_y - lb.size.height * layer.anchorPoint.y;

    CATransform3D start = CATransform3DIdentity;
    start = CATransform3DTranslate(start, ox, oy + dy, 0.0);
    start = CATransform3DScale(start, 0.96, 0.96, 1.0);
    start = CATransform3DTranslate(start, -ox, -oy, 0.0);

    CABasicAnimation* anim = [CABasicAnimation animationWithKeyPath:@"transform"];
    anim.fromValue = [NSValue valueWithCATransform3D:start];
    anim.toValue = [NSValue valueWithCATransform3D:CATransform3DIdentity];
    anim.duration = 0.17;
    anim.timingFunction = ease_out;
    anim.fillMode = kCAFillModeBackwards;
    anim.removedOnCompletion = YES;
    [layer removeAnimationForKey:@"assBubbleEnter"];
    [layer addAnimation:anim forKey:@"assBubbleEnter"];
  }
}

void AssPrepareBubbleExitMac(gfx::NativeWindow window) {
  @autoreleasepool {
    NSWindow* nsw = window.GetNativeNSWindow();
    if (!nsw) {
      return;
    }
    const BOOL reduce_motion =
        [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
    [nsw setAnimationBehavior:reduce_motion
                                  ? NSWindowAnimationBehaviorNone
                                  : NSWindowAnimationBehaviorUtilityWindow];
  }
}

}  // namespace views""",
            ),
        ],
    )

    bddv_h = os.path.join(
        src, "ui", "views", "bubble", "bubble_dialog_delegate_view.h"
    )
    patch_once(
        bddv_h,
        "void AssSyncBubbleLiquidGlass();",
        """  void OnDeactivate();
  void UpdateFrameColor();""",
        """  void OnDeactivate();
  void UpdateFrameColor();
  void OnBubbleWidgetBoundsChanged();
  void AssSyncBubbleLiquidGlass();""",
    )
    patch_once(
        bddv_h,
        "bool ass_enter_animated_ = false;",
        "  bool autosize_ = false;",
        "  bool autosize_ = false;\n  bool ass_enter_animated_ = false;",
    )

    bfv_h = os.path.join(src, "ui", "views", "bubble", "bubble_frame_view.h")
    patch_once(
        bfv_h,
        '#include "build/build_config.h"',
        '#include "ui/views/window/frame_view.h"',
        '#include "ui/views/window/frame_view.h"\n#include "build/build_config.h"',
    )
    patch_once(
        bfv_h,
        "void AssSyncLiquidGlass();",
        """  void OnThemeChanged() override;
  void ViewHierarchyChanged(
      const ViewHierarchyChangedDetails& details) override;
  void VisibilityChanged(View* starting_from, bool is_visible) override;""",
        """  void OnThemeChanged() override;
  void ViewHierarchyChanged(
      const ViewHierarchyChangedDetails& details) override;
  void VisibilityChanged(View* starting_from, bool is_visible) override;
#if BUILDFLAG(IS_MAC)
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
#endif""",
    )
    patch_once(
        bfv_h,
        "ass_widget_observer_;",
        """  InputEventActivationProtector input_protector_;
};""",
        """  InputEventActivationProtector input_protector_;
#if BUILDFLAG(IS_MAC)
  void AssSyncLiquidGlass();
  class AssGlassWidgetObserver;
  std::unique_ptr<AssGlassWidgetObserver> ass_widget_observer_;
#endif
};""",
    )

    bfv_cc = os.path.join(
        src, "ui", "views", "bubble", "bubble_frame_view.cc"
    )
    patch_variants(
        bfv_cc,
        "uint32_t bg_color);",
        [
            (
                '#include "ui/views/bubble/bubble_dialog_delegate_view.h"',
                """#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include "base/scoped_observation.h"
#include "ui/base/mojom/ui_base_types.mojom.h"
#include "ui/views/widget/widget_observer.h"
// Ass: keep layer-backed client_view transparent & synced over macOS Liquid Glass.
namespace views {
bool AssMacReduceTransparencyEnabled();
void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark,
                                    uint32_t bg_color);
}
#endif""",
            ),
            (
                """#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
// Ass: keep layer-backed client_view transparent over macOS Liquid Glass.
namespace views {
bool AssMacReduceTransparencyEnabled();
void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark);
}
#endif""",
                """#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include "base/scoped_observation.h"
#include "ui/base/mojom/ui_base_types.mojom.h"
#include "ui/views/widget/widget_observer.h"
// Ass: keep layer-backed client_view transparent & synced over macOS Liquid Glass.
namespace views {
bool AssMacReduceTransparencyEnabled();
void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark,
                                    uint32_t bg_color);
}
#endif""",
            ),
        ],
    )
    patch_once(
        bfv_cc,
        "class BubbleFrameView::AssGlassWidgetObserver",
        """// The height of the progress indicator shown at the top of the bubble frame
// view.
constexpr int kProgressIndicatorHeight = 4;

}  // namespace""",
        """// The height of the progress indicator shown at the top of the bubble frame
// view.
constexpr int kProgressIndicatorHeight = 4;

}  // namespace

#if BUILDFLAG(IS_MAC)
// Ass: keep NSGlassEffectView sized to final dialog bounds across async
// resizes (e.g. WebAuthn OnStepTransition, ModalDialogHost repositioning).
class BubbleFrameView::AssGlassWidgetObserver : public WidgetObserver {
 public:
  AssGlassWidgetObserver(BubbleFrameView* owner, Widget* widget)
      : owner_(owner) {
    if (widget) {
      observation_.Observe(widget);
    }
  }
  AssGlassWidgetObserver(const AssGlassWidgetObserver&) = delete;
  AssGlassWidgetObserver& operator=(const AssGlassWidgetObserver&) = delete;
  ~AssGlassWidgetObserver() override = default;

  void OnWidgetBoundsChanged(Widget* widget,
                             const gfx::Rect& new_bounds) override {
    owner_->AssSyncLiquidGlass();
  }

  void OnWidgetVisibilityChanged(Widget* widget, bool visible) override {
    if (visible) {
      owner_->AssSyncLiquidGlass();
    }
  }

 private:
  raw_ptr<BubbleFrameView> owner_;
  base::ScopedObservation<Widget, WidgetObserver> observation_{this};
};
#endif""",
    )
    patch_variants(
        bfv_cc,
        "void BubbleFrameView::AssSyncLiquidGlass()",
        [
            (
                """  // Lay out the client view.
  LayoutSuperclass<FrameView>(this);
}""",
                """  // Lay out the client view.
  LayoutSuperclass<FrameView>(this);
#if BUILDFLAG(IS_MAC)
  AssSyncLiquidGlass();
#endif
}""",
            ),
            (
                """  // Lay out the client view.
  LayoutSuperclass<FrameView>(this);
#if BUILDFLAG(IS_MAC)
  // Ass: sync macOS Liquid Glass backdrop on ALL BubbleFrameView bubbles & dialogs.
  if (bubble_border_ && bubble_border_->shadow() == BubbleBorder::STANDARD_SHADOW &&
      GetWidget() && !GetWidget()->IsClosed()) {
    const gfx::Rect card = GetContentsBounds();
    if (!card.IsEmpty()) {
      const ui::ColorProvider* cp = GetWidget()->GetColorProvider();
      const SkColor bg = cp ? background_color().ResolveToSkColor(cp) : SK_ColorWHITE;
      const bool dark =
          (SkColorGetR(bg) * 299 + SkColorGetG(bg) * 587 + SkColorGetB(bg) * 114) <
          128000;
      const float radius = std::max(14.0f, bubble_border_->rounded_corners().upper_left());
      AssInstallBubbleLiquidGlassMac(GetWidget()->GetNativeWindow(), card, radius, dark);
    }
  }
#endif
}""",
                """  // Lay out the client view.
  LayoutSuperclass<FrameView>(this);
#if BUILDFLAG(IS_MAC)
  AssSyncLiquidGlass();
#endif
}""",
            ),
        ],
    )
    patch_once(
        bfv_cc,
        "AssGlassWidgetObserver>(this, widget)",
        """  UpdateMainImage();
  UpdateClientViewBackground();
  SchedulePaint();
}""",
        """  UpdateMainImage();
  UpdateClientViewBackground();
  SchedulePaint();
#if BUILDFLAG(IS_MAC)
  AssSyncLiquidGlass();
#endif
}

#if BUILDFLAG(IS_MAC)
void BubbleFrameView::AddedToWidget() {
  FrameView::AddedToWidget();
  Widget* widget = GetWidget();
  ass_widget_observer_ =
      widget ? std::make_unique<AssGlassWidgetObserver>(this, widget) : nullptr;
  AssSyncLiquidGlass();
}

void BubbleFrameView::RemovedFromWidget() {
  ass_widget_observer_.reset();
  FrameView::RemovedFromWidget();
}

void BubbleFrameView::OnBoundsChanged(const gfx::Rect& previous_bounds) {
  FrameView::OnBoundsChanged(previous_bounds);
  AssSyncLiquidGlass();
}

void BubbleFrameView::AssSyncLiquidGlass() {
  if (!bubble_border_ || bubble_border_->shadow() != BubbleBorder::STANDARD_SHADOW ||
      !GetWidget() || GetWidget()->IsClosed()) {
    return;
  }
  if (WidgetDelegate* wd = GetWidget()->widget_delegate()) {
    if (const DialogDelegate* dd = wd->AsDialogDelegate();
        dd && dd->GetModalType() == ui::mojom::ModalType::kWindow) {
      return;
    }
  }
  const gfx::Rect card = GetContentsBounds();
  if (card.IsEmpty()) {
    return;
  }
  const ui::ColorProvider* cp = GetWidget()->GetColorProvider();
  const SkColor bg = cp ? background_color().ResolveToSkColor(cp) : SK_ColorWHITE;
  const bool dark =
      (SkColorGetR(bg) * 299 + SkColorGetG(bg) * 587 + SkColorGetB(bg) * 114) <
      128000;
  const float radius =
      std::max(14.0f, bubble_border_->rounded_corners().upper_left());
  AssInstallBubbleLiquidGlassMac(GetWidget()->GetNativeWindow(), card, radius,
                                 dark, static_cast<uint32_t>(bg));
}
#endif""",
    )
    patch_once(
        bfv_cc,
        "// Ass: re-sync macOS Liquid Glass when BubbleFrameView becomes visible.",
        """void BubbleFrameView::VisibilityChanged(View* starting_from, bool is_visible) {
  FrameView::VisibilityChanged(starting_from, is_visible);
  input_protector_.VisibilityChanged(is_visible);
}""",
        """void BubbleFrameView::VisibilityChanged(View* starting_from, bool is_visible) {
  FrameView::VisibilityChanged(starting_from, is_visible);
  input_protector_.VisibilityChanged(is_visible);
#if BUILDFLAG(IS_MAC)
  // Ass: re-sync macOS Liquid Glass when BubbleFrameView becomes visible.
  if (is_visible) {
    AssSyncLiquidGlass();
  }
#endif
}""",
    )
    patch_once(
        bfv_cc,
        "// Ass: never paint an opaque solid client_view background over macOS Liquid Glass.",
        """  if (client_view->layer()) {
    const SkColor color =
        background_color().ResolveToSkColor(GetWidget()->GetColorProvider());
    const bool is_opaque = SkColor4f::FromColor(color).isOpaque();""",
        """  if (client_view->layer()) {
    const SkColor color =
        background_color().ResolveToSkColor(GetWidget()->GetColorProvider());
    // Ass: never paint an opaque solid client_view background over macOS Liquid Glass.
    const bool is_opaque =
        SkColor4f::FromColor(color).isOpaque()
#if BUILDFLAG(IS_MAC)
        && !(bubble_border_ &&
             bubble_border_->shadow() == BubbleBorder::STANDARD_SHADOW &&
             !AssMacReduceTransparencyEnabled())
#endif
        ;""",
    )

    dialog_del_cc = os.path.join(
        src, "ui", "views", "window", "dialog_delegate.cc"
    )
    patch_once(
        dialog_del_cc,
        '#include "ui/compositor/layer.h"',
        '#include "ui/views/window/dialog_observer.h"',
        """#include "ui/views/window/dialog_observer.h"
#if BUILDFLAG(IS_MAC)
#include "ui/compositor/layer.h"
#endif""",
    )
    patch_variants(
        dialog_del_cc,
        "dialog->GetModalType() != ui::mojom::ModalType::kWindow",
        [
            (
                """  if (!dialog || dialog->use_custom_frame()) {
    params.opacity = Widget::InitParams::WindowOpacity::kTranslucent;
    params.remove_standard_frame = true;
#if !BUILDFLAG(IS_MAC)
    // Except on Mac, the bubble frame includes its own shadow; remove any
    // native shadowing. On Mac, the window server provides the shadow.
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#endif
  }""",
                """  if (!dialog || dialog->use_custom_frame()) {
    params.opacity = Widget::InitParams::WindowOpacity::kTranslucent;
    params.remove_standard_frame = true;
#if BUILDFLAG(IS_MAC)
    // Ass: disable square native AppKit shadow on non-sheet dialogs so Liquid Glass + elevation-3 shadow render cleanly.
    if (!dialog || dialog->GetModalType() != ui::mojom::ModalType::kWindow) {
      params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
    }
#else
    // Except on Mac, the bubble frame includes its own shadow; remove any
    // native shadowing. On Mac, the window server provides the shadow.
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#endif
  }""",
            ),
            (
                """  if (!dialog || dialog->use_custom_frame()) {
    params.opacity = Widget::InitParams::WindowOpacity::kTranslucent;
    params.remove_standard_frame = true;
    // Ass: disable square native AppKit shadow so Liquid Glass + elevation-3 shadow render cleanly.
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  }""",
                """  if (!dialog || dialog->use_custom_frame()) {
    params.opacity = Widget::InitParams::WindowOpacity::kTranslucent;
    params.remove_standard_frame = true;
#if BUILDFLAG(IS_MAC)
    // Ass: disable square native AppKit shadow on non-sheet dialogs so Liquid Glass + elevation-3 shadow render cleanly.
    if (!dialog || dialog->GetModalType() != ui::mojom::ModalType::kWindow) {
      params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
    }
#else
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#endif
  }""",
            ),
        ],
    )
    patch_once(
        dialog_del_cc,
        "// Ass: transparent 14px-rounded client_view layer over macOS Liquid Glass.",
        """ClientView* DialogDelegate::CreateClientView(Widget* widget) {
  return new DialogClientView(widget, TransferOwnershipOfContentsView());
}""",
        """ClientView* DialogDelegate::CreateClientView(Widget* widget) {
  auto* client_view =
      new DialogClientView(widget, TransferOwnershipOfContentsView());
#if BUILDFLAG(IS_MAC)
  // Ass: transparent 14px-rounded client_view layer over macOS Liquid Glass.
  if (use_custom_frame() && GetModalType() != ui::mojom::ModalType::kWindow &&
      GetParams().round_corners) {
    if (!corner_radius().has_value()) {
      set_corner_radius(14);
    }
    client_view->SetPaintToLayer();
    client_view->layer()->SetFillsBoundsOpaquely(false);
    client_view->layer()->SetRoundedCornerRadius(
        gfx::RoundedCornersF(GetCornerRadius()));
    client_view->layer()->SetIsFastRoundedCorner(true);
  }
#endif
  return client_view;
}""",
    )
    patch_variants(
        dialog_del_cc,
        "const bool ass_is_sheet =",
        [
            (
                """std::unique_ptr<FrameView> DialogDelegate::CreateDialogFrameView(
    Widget* widget) {
  const BubbleBorder::Shadow kShadow = BubbleBorder::DIALOG_SHADOW;
  std::unique_ptr<BubbleBorder> border =
      std::make_unique<BubbleBorder>(BubbleBorder::FLOAT, kShadow);

  DialogDelegate* delegate = widget->widget_delegate()->AsDialogDelegate();
  std::unique_ptr<views::BubbleFrameView> frame;

  if (delegate) {
    const FrameMargins& margins = delegate->frame_margins();
    frame = std::make_unique<BubbleFrameView>(margins.title, gfx::Insets());
    if (delegate->GetParams().round_corners) {
      border->set_rounded_corners(
          gfx::RoundedCornersF(delegate->GetCornerRadius()));
    }""",
                """std::unique_ptr<FrameView> DialogDelegate::CreateDialogFrameView(
    Widget* widget) {
  DialogDelegate* delegate = widget->widget_delegate()->AsDialogDelegate();
#if BUILDFLAG(IS_MAC)
  // Ass: keep AppKit window-modal sheets on DIALOG_SHADOW; give all non-sheet
  // dialogs real Liquid Glass + elevation-3 shadow + 14px corners.
  const bool ass_is_sheet =
      delegate && delegate->GetModalType() == ui::mojom::ModalType::kWindow;
  const BubbleBorder::Shadow kShadow =
      ass_is_sheet ? BubbleBorder::DIALOG_SHADOW : BubbleBorder::STANDARD_SHADOW;
#else
  const BubbleBorder::Shadow kShadow = BubbleBorder::DIALOG_SHADOW;
#endif
  std::unique_ptr<BubbleBorder> border =
      std::make_unique<BubbleBorder>(BubbleBorder::FLOAT, kShadow);
#if BUILDFLAG(IS_MAC)
  if (!ass_is_sheet) {
    border->set_md_shadow_elevation(3);
    border->set_draw_border_stroke(true);
  }
#endif

  std::unique_ptr<views::BubbleFrameView> frame;

  if (delegate) {
    const FrameMargins& margins = delegate->frame_margins();
    frame = std::make_unique<BubbleFrameView>(margins.title, gfx::Insets());
    if (delegate->GetParams().round_corners) {
#if BUILDFLAG(IS_MAC)
      if (!ass_is_sheet && !delegate->corner_radius().has_value()) {
        delegate->set_corner_radius(14);
      }
#endif
      border->set_rounded_corners(
          gfx::RoundedCornersF(delegate->GetCornerRadius()));
    }""",
            ),
            (
                """std::unique_ptr<FrameView> DialogDelegate::CreateDialogFrameView(
    Widget* widget) {
#if BUILDFLAG(IS_MAC)
  // Ass: real macOS Liquid Glass + elevation-3 shadow + 14px corners on all DialogDelegate sheets (JS alert/confirm/prompt, auth, etc.).
  const BubbleBorder::Shadow kShadow = BubbleBorder::STANDARD_SHADOW;
#else
  const BubbleBorder::Shadow kShadow = BubbleBorder::DIALOG_SHADOW;
#endif
  std::unique_ptr<BubbleBorder> border =
      std::make_unique<BubbleBorder>(BubbleBorder::FLOAT, kShadow);
#if BUILDFLAG(IS_MAC)
  border->set_md_shadow_elevation(3);
  border->set_draw_border_stroke(true);
#endif

  DialogDelegate* delegate = widget->widget_delegate()->AsDialogDelegate();
  std::unique_ptr<views::BubbleFrameView> frame;

  if (delegate) {
    const FrameMargins& margins = delegate->frame_margins();
    frame = std::make_unique<BubbleFrameView>(margins.title, gfx::Insets());
    if (delegate->GetParams().round_corners) {
#if BUILDFLAG(IS_MAC)
      if (!delegate->corner_radius().has_value()) {
        delegate->set_corner_radius(14);
      }
#endif
      border->set_rounded_corners(
          gfx::RoundedCornersF(delegate->GetCornerRadius()));
    }""",
                """std::unique_ptr<FrameView> DialogDelegate::CreateDialogFrameView(
    Widget* widget) {
  DialogDelegate* delegate = widget->widget_delegate()->AsDialogDelegate();
#if BUILDFLAG(IS_MAC)
  // Ass: keep AppKit window-modal sheets on DIALOG_SHADOW; give all non-sheet
  // dialogs real Liquid Glass + elevation-3 shadow + 14px corners.
  const bool ass_is_sheet =
      delegate && delegate->GetModalType() == ui::mojom::ModalType::kWindow;
  const BubbleBorder::Shadow kShadow =
      ass_is_sheet ? BubbleBorder::DIALOG_SHADOW : BubbleBorder::STANDARD_SHADOW;
#else
  const BubbleBorder::Shadow kShadow = BubbleBorder::DIALOG_SHADOW;
#endif
  std::unique_ptr<BubbleBorder> border =
      std::make_unique<BubbleBorder>(BubbleBorder::FLOAT, kShadow);
#if BUILDFLAG(IS_MAC)
  if (!ass_is_sheet) {
    border->set_md_shadow_elevation(3);
    border->set_draw_border_stroke(true);
  }
#endif

  std::unique_ptr<views::BubbleFrameView> frame;

  if (delegate) {
    const FrameMargins& margins = delegate->frame_margins();
    frame = std::make_unique<BubbleFrameView>(margins.title, gfx::Insets());
    if (delegate->GetParams().round_corners) {
#if BUILDFLAG(IS_MAC)
      if (!ass_is_sheet && !delegate->corner_radius().has_value()) {
        delegate->set_corner_radius(14);
      }
#endif
      border->set_rounded_corners(
          gfx::RoundedCornersF(delegate->GetCornerRadius()));
    }""",
            ),
        ],
    )

    ext_popup_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "extensions", "extension_popup.cc"
    )
    patch_once(
        ext_popup_cc,
        "// Ass: concentric 14px Liquid Glass card on macOS extension popups.",
        """  SetButtons(static_cast<int>(ui::mojom::DialogButton::kNone));
  set_use_round_corners(false);""",
        """  SetButtons(static_cast<int>(ui::mojom::DialogButton::kNone));
#if BUILDFLAG(IS_MAC)
  // Ass: concentric 14px Liquid Glass card on macOS extension popups.
  set_use_round_corners(true);
  set_corner_radius(14);
#else
  set_use_round_corners(false);
#endif""",
    )

    chooser_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "device_chooser_content_view.cc"
    )
    patch_once(
        chooser_cc,
        "// Ass: compact sleek hardware device chooser over Liquid Glass (no bare white slab).",
        """  SetPreferredSize(gfx::Size(402, 320));""",
        """  // Ass: compact sleek hardware device chooser over Liquid Glass (no bare white slab).
  SetPreferredSize(gfx::Size(272, 148));""",
    )
    patch_once(
        chooser_cc,
        "table_parent_->SetBackgroundColor(std::nullopt);",
        """  table_parent_ = AddChildView(
      views::TableView::CreateScrollViewWithTable(std::move(table_view)));
  if (chooser_controller_->ShouldShowSelectAllCheckbox()) {
    // This will be using the BoxLayout manager.
    // Set min and max height, otherwise CalculatePreferredSize() will be
    // called, returning 0, 0 always.
    table_parent_->ClipHeightTo(320, 320);
  }""",
        """  table_parent_ = AddChildView(
      views::TableView::CreateScrollViewWithTable(std::move(table_view)));
  table_parent_->SetBackgroundColor(std::nullopt);
  table_parent_->SetDrawOverflowIndicator(false);
  if (chooser_controller_->ShouldShowSelectAllCheckbox()) {
    table_parent_->ClipHeightTo(148, 148);
  }""",
    )

    chooser_ui_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "permissions",
        "chooser_bubble_ui.cc",
    )
    patch_once(
        chooser_ui_cc,
        "// Ass: compact 320px width for USB/Bluetooth/Serial/HID chooser bubbles.",
        """  SetLayoutManager(std::make_unique<views::FillLayout>());
  device_chooser_content_view_ =""",
        """  // Ass: compact 320px width for USB/Bluetooth/Serial/HID chooser bubbles.
  set_fixed_width(320);
  SetLayoutManager(std::make_unique<views::FillLayout>());
  device_chooser_content_view_ =""",
    )
    patch_once(
        chooser_ui_cc,
        "// Ass: wrap long origin titles so chooser stays 320px compact.",
        """void ChooserBubbleUiViewDelegate::AddedToWidget() {
  GetBubbleFrameView()->SetTitleView(CreateTitleOriginLabel(GetWindowTitle()));
}""",
        """void ChooserBubbleUiViewDelegate::AddedToWidget() {
  auto title = CreateTitleOriginLabel(GetWindowTitle());
  // Ass: wrap long origin titles so chooser stays 320px compact.
  title->SetMultiLine(true);
  title->SetAllowCharacterBreak(true);
  title->SetMaximumWidth(288);
  GetBubbleFrameView()->SetTitleView(std::move(title));
}""",
    )

    msg_box_cc = os.path.join(
        src, "ui", "views", "controls", "message_box_view.cc"
    )
    patch_once(
        msg_box_cc,
        ".SetBackgroundColor(std::nullopt)",
        """          Builder<ScrollView>()
              .CopyAddressTo(&scroll_view_)
              .ClipHeightTo(0, provider->GetDistanceMetric(
                                   DISTANCE_DIALOG_SCROLLABLE_AREA_MAX_HEIGHT))
              .SetContents(std::move(message_contents)),""",
        """          Builder<ScrollView>()
              .CopyAddressTo(&scroll_view_)
              .SetBackgroundColor(std::nullopt)
              .ClipHeightTo(0, provider->GetDistanceMetric(
                                   DISTANCE_DIALOG_SCROLLABLE_AREA_MAX_HEIGHT))
              .SetContents(std::move(message_contents)),""",
    )

    js_modal_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "javascript_tab_modal_dialog_view_views.cc",
    )
    patch_once(
        js_modal_cc,
        "// Ass: compact 320px Liquid Glass tab-modal alert/confirm/prompt sheet.",
        """  SetModalType(ui::mojom::ModalType::kChild);""",
        """  // Ass: compact 320px Liquid Glass tab-modal alert/confirm/prompt sheet.
  set_fixed_width(320);
  SetModalType(ui::mojom::ModalType::kChild);""",
    )

    bddv_cc = os.path.join(
        src, "ui", "views", "bubble", "bubble_dialog_delegate_view.cc"
    )
    patch_variants(
        bddv_cc,
        "uint32_t bg_color);",
        [
            (
                "namespace views {",
                """namespace views {
#if BUILDFLAG(IS_MAC)
void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark,
                                    uint32_t bg_color);
void AssAnimateBubbleEnterMac(gfx::NativeWindow window, bool anchor_right);
void AssPrepareBubbleExitMac(gfx::NativeWindow window);
#endif""",
            ),
            (
                """namespace views {
#if BUILDFLAG(IS_MAC)
void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark);
void AssAnimateBubbleEnterMac(gfx::NativeWindow window, bool anchor_right);
void AssPrepareBubbleExitMac(gfx::NativeWindow window);
#endif""",
                """namespace views {
#if BUILDFLAG(IS_MAC)
void AssInstallBubbleLiquidGlassMac(gfx::NativeWindow window,
                                    const gfx::Rect& dip_rect_in_window,
                                    float corner_radius,
                                    bool dark,
                                    uint32_t bg_color);
void AssAnimateBubbleEnterMac(gfx::NativeWindow window, bool anchor_right);
void AssPrepareBubbleExitMac(gfx::NativeWindow window);
#endif""",
            ),
        ],
    )
    patch_once(
        bddv_cc,
        "owner_->OnBubbleWidgetBoundsChanged();",
        """  void OnWidgetBoundsChanged(Widget* widget, const gfx::Rect& bounds) override {
    owner_->OnWidgetBoundsChanged(widget, bounds);
  }""",
        """  void OnWidgetBoundsChanged(Widget* widget, const gfx::Rect& bounds) override {
    owner_->OnBubbleWidgetBoundsChanged();
    owner_->OnWidgetBoundsChanged(widget, bounds);
  }""",
    )
    patch_once(
        bddv_cc,
        "// Ass: crisp Liquid Glass elevation-3 shadow, 1px rim, and 14px radius on all dialog bubbles.",
        """  border->set_draw_border_stroke(border_style_.draw_border_stroke);

  if (GetParams().round_corners) {
    border->set_rounded_corners(gfx::RoundedCornersF(GetCornerRadius()));
  }""",
        """  // Ass: crisp Liquid Glass elevation-3 shadow, 1px rim, and 14px radius on all dialog bubbles.
  if (GetShadow() == BubbleBorder::STANDARD_SHADOW) {
    if (!shadow_config_.elevation.has_value()) {
      border->set_md_shadow_elevation(3);
    }
    border->set_draw_border_stroke(
        border_style_.draw_border_stroke.value_or(true));
  } else {
    border->set_draw_border_stroke(border_style_.draw_border_stroke);
  }

  if (GetParams().round_corners) {
    if (GetShadow() == BubbleBorder::STANDARD_SHADOW &&
        !corner_radius().has_value()) {
      set_corner_radius(14);
    }
    border->set_rounded_corners(gfx::RoundedCornersF(GetCornerRadius()));
  }""",
    )
    patch_once(
        bddv_cc,
        "client_view->layer()->SetFillsBoundsOpaquely(false);",
        """  client_view->SetPaintToLayer(layer_type());
  client_view->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(GetCornerRadius()));
  client_view->layer()->SetIsFastRoundedCorner(true);""",
        """  client_view->SetPaintToLayer(layer_type());
  client_view->layer()->SetFillsBoundsOpaquely(false);
  client_view->layer()->SetRoundedCornerRadius(
      gfx::RoundedCornersF(GetCornerRadius()));
  client_view->layer()->SetIsFastRoundedCorner(true);""",
    )
    patch_once(
        bddv_cc,
        "AssPrepareBubbleExitMac(GetWidget()->GetNativeWindow());",
        """void BubbleDialogDelegate::OnBubbleWidgetClosing() {""",
        """void BubbleDialogDelegate::OnBubbleWidgetClosing() {
#if BUILDFLAG(IS_MAC)
  if (GetWidget() && GetShadow() == BubbleBorder::STANDARD_SHADOW) {
    AssPrepareBubbleExitMac(GetWidget()->GetNativeWindow());
  }
#endif""",
    )
    patch_once(
        bddv_cc,
        "// Ass: upgrade macOS dialog bubbles to STANDARD_SHADOW so Liquid Glass + soft elevation-3 shadow breathe cleanly.",
        """BubbleBorder::Shadow BubbleDialogDelegate::GetShadow() const {
  if (!Widget::IsWindowCompositingSupported()) {
    return BubbleBorder::Shadow::NO_SHADOW;
  }
  return shadow_config_.shadow_type;
}""",
        """BubbleBorder::Shadow BubbleDialogDelegate::GetShadow() const {
  if (!Widget::IsWindowCompositingSupported()) {
    return BubbleBorder::Shadow::NO_SHADOW;
  }
#if BUILDFLAG(IS_MAC)
  // Ass: upgrade macOS dialog bubbles to STANDARD_SHADOW so Liquid Glass + soft elevation-3 shadow breathe cleanly.
  if (shadow_config_.shadow_type == BubbleBorder::DIALOG_SHADOW &&
      GetParams().round_corners) {
    return BubbleBorder::STANDARD_SHADOW;
  }
#endif
  return shadow_config_.shadow_type;
}""",
    )
    patch_variants(
        bddv_cc,
        "static_cast<uint32_t>(bg));",
        [
            (
                """  if (contents_layer_opaque) {
    CHECK(contents_view->background())
        << "If contents paint to an opaque layer, the bubble border background "
           "won't show through, so explicitly paint a background color";
  }
}""",
                """  if (contents_layer_opaque) {
    CHECK(contents_view->background())
        << "If contents paint to an opaque layer, the bubble border background "
           "won't show through, so explicitly paint a background color";
  }
  AssSyncBubbleLiquidGlass();
}

void BubbleDialogDelegate::OnBubbleWidgetBoundsChanged() {
  AssSyncBubbleLiquidGlass();
}

void BubbleDialogDelegate::AssSyncBubbleLiquidGlass() {
#if BUILDFLAG(IS_MAC)
  if (GetShadow() != BubbleBorder::STANDARD_SHADOW) {
    return;
  }
  Widget* widget = GetWidget();
  BubbleFrameView* frame_view = GetBubbleFrameView();
  if (!widget || widget->IsClosed() || !frame_view) {
    return;
  }
  const gfx::Rect card_bounds = frame_view->GetContentsBounds();
  if (card_bounds.IsEmpty()) {
    return;
  }
  const ui::ColorProvider* cp = widget->GetColorProvider();
  const SkColor bg = cp ? background_color().ResolveToSkColor(cp) : SK_ColorWHITE;
  const bool dark =
      (SkColorGetR(bg) * 299 + SkColorGetG(bg) * 587 + SkColorGetB(bg) * 114) <
      128000;
  AssInstallBubbleLiquidGlassMac(widget->GetNativeWindow(), card_bounds,
                                 static_cast<float>(GetCornerRadius()), dark,
                                 static_cast<uint32_t>(bg));
#endif
}""",
            ),
            (
                """  AssInstallBubbleLiquidGlassMac(widget->GetNativeWindow(), card_bounds,
                                 static_cast<float>(GetCornerRadius()), dark);
#endif
}""",
                """  AssInstallBubbleLiquidGlassMac(widget->GetNativeWindow(), card_bounds,
                                 static_cast<float>(GetCornerRadius()), dark,
                                 static_cast<uint32_t>(bg));
#endif
}""",
            ),
        ],
    )
    patch_once(
        bddv_cc,
        "AssAnimateBubbleEnterMac(GetWidget()->GetNativeWindow(),",
        """    bubble_shown_time_ = base::TimeTicks::Now();
  } else {
    if (bubble_shown_time_.has_value()) {
      bubble_shown_duration_ += base::TimeTicks::Now() - *bubble_shown_time_;
      bubble_shown_time_.reset();
    }
  }""",
        """    bubble_shown_time_ = base::TimeTicks::Now();
#if BUILDFLAG(IS_MAC)
    AssSyncBubbleLiquidGlass();
    if (!ass_enter_animated_ && GetShadow() == BubbleBorder::STANDARD_SHADOW) {
      ass_enter_animated_ = true;
      const bool anchor_right =
          (static_cast<int>(arrow()) & BubbleBorder::ArrowMask::RIGHT) != 0;
      AssAnimateBubbleEnterMac(GetWidget()->GetNativeWindow(), anchor_right);
    }
#endif
  } else {
    ass_enter_animated_ = false;
    if (bubble_shown_time_.has_value()) {
      bubble_shown_duration_ += base::TimeTicks::Now() - *bubble_shown_time_;
      bubble_shown_time_.reset();
    }
  }""",
    )

    pw_base_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "passwords",
        "password_bubble_view_base.cc",
    )
    patch_once(
        pw_base_cc,
        "// Ass: never render Google multi-color password/biometric header cartoons.",
        """void PasswordBubbleViewBase::SetBubbleHeader(int light_image_id,
                                             int dark_image_id) {
  ui::ResourceBundle& bundle = ui::ResourceBundle::GetSharedInstance();
  auto image_view = std::make_unique<ThemeTrackingNonAccessibleImageView>(
      *bundle.GetImageSkiaNamed(light_image_id),
      *bundle.GetImageSkiaNamed(dark_image_id),
      base::BindRepeating(&views::BubbleDialogDelegate::background_color,
                          base::Unretained(this)));

  gfx::Size preferred_size = image_view->GetPreferredSize();
  if (preferred_size.width()) {
    const float scale =
        static_cast<float>(ChromeLayoutProvider::Get()->GetDistanceMetric(
            views::DISTANCE_BUBBLE_PREFERRED_WIDTH)) /
        preferred_size.width();
    preferred_size = gfx::ScaleToRoundedSize(preferred_size, scale);
    image_view->SetImageSize(preferred_size);
  }
  GetBubbleFrameView()->SetHeaderView(std::move(image_view));
}

void PasswordBubbleViewBase::SetBubbleHeaderLottie(int lottie_image_id) {
  ui::ResourceBundle& bundle = ui::ResourceBundle::GetSharedInstance();
  auto image_view = std::make_unique<views::ImageView>(
      bundle.GetThemedLottieImageNamed(lottie_image_id));
  image_view->GetViewAccessibility().SetIsInvisible(true);

  gfx::Size preferred_size = image_view->GetPreferredSize();
  if (preferred_size.width()) {
    const float scale =
        static_cast<float>(ChromeLayoutProvider::Get()->GetDistanceMetric(
            views::DISTANCE_BUBBLE_PREFERRED_WIDTH)) /
        preferred_size.width();
    preferred_size = gfx::ScaleToRoundedSize(preferred_size, scale);
    image_view->SetImageSize(preferred_size);
  }
  GetBubbleFrameView()->SetHeaderView(std::move(image_view));
}""",
        """void PasswordBubbleViewBase::SetBubbleHeader(int /*light_image_id*/,
                                             int /*dark_image_id*/) {
  // Ass: never render Google multi-color password/biometric header cartoons.
}

void PasswordBubbleViewBase::SetBubbleHeaderLottie(int /*lottie_image_id*/) {
  // Ass: never render Google multi-color password Lottie cartoons.
}""",
    )

    # Sleek macOS-scale native bubble proportions (288-296px width, 28-30px
    # controls, tight 12-14px margins instead of Chrome's bloated 448px slabs).
    layout_prov_cc = os.path.join(
        src, "ui", "views", "layout", "layout_provider.cc"
    )
    patch_once(
        layout_prov_cc,
        "// Ass: sleek compact macOS bubble & control proportions.",
        """    case DISTANCE_BUBBLE_PREFERRED_WIDTH:
      return kSmallDialogWidth;
    case DISTANCE_BUTTON_HORIZONTAL_PADDING:
      return 16;
    case DISTANCE_BUTTON_MAX_LINKABLE_WIDTH:
      return 112;
    case DISTANCE_CLOSE_BUTTON_MARGIN:
      return 20;
    case DISTANCE_CONTROL_LIST_VERTICAL:
      return 12;
    case DISTANCE_CONTROL_VERTICAL_TEXT_PADDING:
      return 10;
    case DISTANCE_TABLE_VERTICAL_TEXT_PADDING:
      return 6;
    case DISTANCE_DIALOG_BUTTON_MINIMUM_WIDTH:
      // Minimum label size plus padding.
      return 32 + 2 * GetDistanceMetric(DISTANCE_BUTTON_HORIZONTAL_PADDING);
    case DISTANCE_DIALOG_CONTENT_MARGIN_BOTTOM_CONTROL:
      return 24;
    case DISTANCE_DIALOG_CONTENT_MARGIN_BOTTOM_TEXT:
      // This is reduced so there is about the same amount of visible
      // whitespace, compensating for the text's internal leading.
      return GetDistanceMetric(DISTANCE_DIALOG_CONTENT_MARGIN_BOTTOM_CONTROL) -
             8;
    case DISTANCE_DIALOG_CONTENT_MARGIN_TOP_CONTROL:
      return 16;""",
        """    // Ass: sleek compact macOS bubble & control proportions.
    case DISTANCE_BUBBLE_PREFERRED_WIDTH:
      return 288;
    case DISTANCE_BUTTON_HORIZONTAL_PADDING:
      return 12;
    case DISTANCE_BUTTON_MAX_LINKABLE_WIDTH:
      return 112;
    case DISTANCE_CLOSE_BUTTON_MARGIN:
      return 14;
    case DISTANCE_CONTROL_LIST_VERTICAL:
      return 8;
    case DISTANCE_CONTROL_VERTICAL_TEXT_PADDING:
      return 6;
    case DISTANCE_TABLE_VERTICAL_TEXT_PADDING:
      return 6;
    case DISTANCE_DIALOG_BUTTON_MINIMUM_WIDTH:
      // Minimum label size plus padding.
      return 28 + 2 * GetDistanceMetric(DISTANCE_BUTTON_HORIZONTAL_PADDING);
    case DISTANCE_DIALOG_CONTENT_MARGIN_BOTTOM_CONTROL:
      return 14;
    case DISTANCE_DIALOG_CONTENT_MARGIN_BOTTOM_TEXT:
      return GetDistanceMetric(DISTANCE_DIALOG_CONTENT_MARGIN_BOTTOM_CONTROL) -
             6;
    case DISTANCE_DIALOG_CONTENT_MARGIN_TOP_CONTROL:
      return 10;""",
    )

    chrome_layout_prov_cc = os.path.join(
        src, "chrome", "browser", "ui", "views", "chrome_layout_provider.cc"
    )
    patch_once(
        chrome_layout_prov_cc,
        "// Ass: compact dialog insets for sleek Liquid Glass bubbles.",
        """    case views::INSETS_DIALOG:
    case views::INSETS_DIALOG_SUBSECTION: {
      return gfx::Insets::VH(20, 20);
    }
    case views::INSETS_DIALOG_FOOTNOTE: {
      return gfx::Insets::TLBR(10, 20, 15, 20);
    }""",
        """    // Ass: compact dialog insets for sleek Liquid Glass bubbles.
    case views::INSETS_DIALOG:
    case views::INSETS_DIALOG_SUBSECTION: {
      return gfx::Insets::VH(14, 14);
    }
    case views::INSETS_DIALOG_FOOTNOTE: {
      return gfx::Insets::TLBR(8, 14, 9, 14);
    }""",
    )

    pw_save_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "passwords",
        "password_save_update_view.cc",
    )
    patch_once(
        pw_save_cc,
        "// Ass: compact 296px popover width and quiet left text action for Never.",
        """      // Use "Medium" dialog width, per UX preference for wider dialogs.
      set_fixed_width(views::LayoutProvider::Get()->GetDistanceMetric(
          views::DISTANCE_MODAL_DIALOG_PREFERRED_WIDTH));
      // 3-button save dialog variant.
      extra_view_ = SetExtraView(std::make_unique<views::MdTextButton>());
      extra_view_->SetProperty(views::kElementIdentifierKey,
                               kExtraButtonElementId);
      extra_view_->SetCallback(
          base::BindOnce(button_clicked, base::Unretained(this),
                         &Controller::OnNeverForThisSiteClicked));
      extra_view_->SetStyle(
          GetDialogButtonStyle(ui::mojom::DialogButton::kCancel));""",
        """      // Ass: compact 296px popover width and quiet left text action for Never.
      set_fixed_width(296);
      // 3-button save dialog variant.
      extra_view_ = SetExtraView(std::make_unique<views::MdTextButton>());
      extra_view_->SetProperty(views::kElementIdentifierKey,
                               kExtraButtonElementId);
      extra_view_->SetCallback(
          base::BindOnce(button_clicked, base::Unretained(this),
                         &Controller::OnNeverForThisSiteClicked));
      extra_view_->SetStyle(ui::ButtonStyle::kText);
      extra_view_->SetMinSize(gfx::Size(0, 0));""",
    )
    patch_once(
        pw_save_cc,
        "// Ass: pure monochrome title without stock Chrome grey key icon.",
        """  SetShowIcon(true);
  SetFootnoteView(CreateFooterView());""",
        """  // Ass: pure monochrome title without stock Chrome grey key icon.
  SetShowIcon(false);
  SetFootnoteView(CreateFooterView());""",
    )
    patch_once(
        pw_save_cc,
        "// Ass: clean local-storage footer copy without Google Password Manager chrome.",
        """  return CreateGooglePasswordManagerLabel(
      /*text_message_id=*/
      IDS_PASSWORD_BUBBLES_FOOTER_SAVING_ON_DEVICE,
      /*link_message_id=*/
      IDS_PASSWORD_MANAGER_BRAND_NAME, open_password_manager_closure);""",
        """  // Ass: clean local-storage footer copy without Google Password Manager chrome.
  auto label = std::make_unique<views::StyledLabel>();
  const std::u16string prefix = u"Saved locally in ";
  const std::u16string link = u"Ass Passwords";
  label->SetText(prefix + link + u".");
  label->SetTextContext(views::style::CONTEXT_BUBBLE_FOOTER);
  label->SetDefaultTextStyle(views::style::STYLE_SECONDARY);
  label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  label->AddStyleRange(
      gfx::Range(prefix.length(), prefix.length() + link.length()),
      views::StyledLabel::RangeStyleInfo::CreateForLink(
          open_password_manager_closure));
  return label;""",
    )

    pw_utils_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "ui",
        "views",
        "passwords",
        "views_utils.cc",
    )
    patch_once(
        pw_utils_cc,
        "// Ass: rebrand Google Password Manager link text to Ass Passwords.",
        """  const std::u16string link = l10n_util::GetStringUTF16(link_message_id);

  size_t link_offset;""",
        """  // Ass: rebrand Google Password Manager link text to Ass Passwords.
  std::u16string link = l10n_util::GetStringUTF16(link_message_id);
  if (link.find(u"Password Manager") != std::u16string::npos) {
    link = u"Ass Passwords";
  }

  size_t link_offset;""",
    )

    # ---- Wave 3: Little Ass window, Air Traffic Control router, Ctrl+Tab MRU,
    #              Auto-PiP pref & playback, Liquid Glass History Swipe, opt-in MV2 ----

    # W3-1. IDC_ASS_LITTLE_WINDOW (Cmd+Opt+N, File menu, BrowserCommandController, AppControllerMac)
    patch_once(
        cmd_ids_h,
        "IDC_ASS_LITTLE_WINDOW",
        "#define IDC_ASS_NEW_PROFILE_WINDOW 40332",
        """#define IDC_ASS_NEW_PROFILE_WINDOW 40332
#define IDC_ASS_LITTLE_WINDOW 40333""",
    )
    patch_once(
        action_id_h,
        "kActionAssLittleWindow",
        "  E(kActionAssNewProfileWindow, IDC_ASS_NEW_PROFILE_WINDOW) \\",
        """  E(kActionAssNewProfileWindow, IDC_ASS_NEW_PROFILE_WINDOW) \\
  E(kActionAssLittleWindow, IDC_ASS_LITTLE_WINDOW) \\""",
    )
    patch_once(
        ba_cc,
        "kActionAssLittleWindow",
        "      {kActionAssNewProfileWindow, IDC_ASS_NEW_PROFILE_WINDOW},",
        """      {kActionAssNewProfileWindow, IDC_ASS_NEW_PROFILE_WINDOW},
      {kActionAssLittleWindow, IDC_ASS_LITTLE_WINDOW},""",
    )
    patch_once(
        accel_cocoa_mm,
        "IDC_ASS_LITTLE_WINDOW",
        "    {IDC_ASS_TOGGLE_SIDEBAR, ui::EF_COMMAND_DOWN, ui::VKEY_S},",
        """    {IDC_ASS_LITTLE_WINDOW, ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN, ui::VKEY_N},
    {IDC_ASS_TOGGLE_SIDEBAR, ui::EF_COMMAND_DOWN, ui::VKEY_S},""",
    )
    patch_once(
        main_menu_mm,
        "IDC_ASS_LITTLE_WINDOW",
        """              Item().custom_title(@"New Profile Window")
                  .command_id(IDC_ASS_NEW_PROFILE_WINDOW)
                  .remove_if(is_pwa),""",
        """              Item().custom_title(@"New Profile Window")
                  .command_id(IDC_ASS_NEW_PROFILE_WINDOW)
                  .remove_if(is_pwa),
              Item().custom_title(@"New Little Window")
                  .command_id(IDC_ASS_LITTLE_WINDOW)
                  .remove_if(is_pwa),""",
    )
    patch_once(
        app_controller_mm,
        "case IDC_ASS_LITTLE_WINDOW:",
        """              CreateBrowser(new_profile);
            }));
      }
      break;
    }""",
        """              CreateBrowser(new_profile);
            }));
      }
      break;
    }
    case IDC_ASS_LITTLE_WINDOW: {
      ass_sidebar::AssPeekWidget::ShowLittleAss(
          profile->GetOriginalProfile(), GURL("chrome://newtab/"));
      break;
    }""",
    )
    patch_once(
        app_controller_mm,
        "_menuState->UpdateCommandEnabled(IDC_ASS_LITTLE_WINDOW, true);",
        "  _menuState->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW, true);",
        """  _menuState->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW, true);
  _menuState->UpdateCommandEnabled(IDC_ASS_LITTLE_WINDOW, true);""",
    )
    patch_once(
        app_controller_mm,
        "case IDC_ASS_LITTLE_WINDOW:\n          enable = canOpenNewBrowser;",
        """        case IDC_NEW_WINDOW:
        case IDC_ASS_NEW_PROFILE_WINDOW:
          enable = canOpenNewBrowser;
          break;""",
        """        case IDC_NEW_WINDOW:
        case IDC_ASS_NEW_PROFILE_WINDOW:
        case IDC_ASS_LITTLE_WINDOW:
          enable = canOpenNewBrowser;
          break;""",
    )
    patch_once(
        bcc_cc,
        "case IDC_ASS_LITTLE_WINDOW:",
        """              profiles::OpenBrowserWindowForProfile(
                  base::DoNothing(), /*always_create=*/true,
                  /*is_new_profile=*/false, /*open_command_line_urls=*/false,
                  new_profile);
            }));
      }
      break;
    }""",
        """              profiles::OpenBrowserWindowForProfile(
                  base::DoNothing(), /*always_create=*/true,
                  /*is_new_profile=*/false, /*open_command_line_urls=*/false,
                  new_profile);
            }));
      }
      break;
    }
    case IDC_ASS_LITTLE_WINDOW: {
      ass_webui::OpenLittleAssForProfile(profile(), GURL("chrome://newtab/"));
      break;
    }""",
    )
    patch_once(
        bcc_cc,
        "command_updater_->UpdateCommandEnabled(IDC_ASS_LITTLE_WINDOW,",
        """  command_updater_->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW,
                                         normal_window);""",
        """  command_updater_->UpdateCommandEnabled(IDC_ASS_NEW_PROFILE_WINDOW,
                                         normal_window);
  command_updater_->UpdateCommandEnabled(IDC_ASS_LITTLE_WINDOW, normal_window);""",
    )

    # W3-2. Ctrl+Tab Visual MRU Switcher (gated by ass.tabs.ctrl_tab_mru)
    patch_once(
        bcc_cc,
        "ass_webui::OpenMruSwitcherForBrowser",
        """    case IDC_CYCLE_TO_NEXT_TAB:
      if (IsCtrlTabMruEnabled(browser_)) {
        base::RecordAction(base::UserMetricsAction("Accel_CycleToNextTab"));
        CycleToMruTab(browser_,
                      TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      } else {
        base::RecordAction(base::UserMetricsAction("Accel_SelectNextTab"));
        SelectNextTab(browser_,
                      TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      }
      break;
    case IDC_CYCLE_TO_PREV_TAB:
      if (IsCtrlTabMruEnabled(browser_)) {
        base::RecordAction(base::UserMetricsAction("Accel_CycleToPrevTab"));
        CycleToMruTab(browser_,
                      TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      } else {
        base::RecordAction(base::UserMetricsAction("Accel_SelectPreviousTab"));
        SelectPreviousTab(
            browser_, TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      }
      break;""",
        """    case IDC_CYCLE_TO_NEXT_TAB:
      if (browser_->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
          profile() && profile()->GetPrefs() &&
          profile()->GetPrefs()->GetBoolean(ass_webui::kPrefTabsCtrlTabMru)) {
        ass_webui::OpenMruSwitcherForBrowser(browser_, /*backward=*/false);
      } else if (IsCtrlTabMruEnabled(browser_)) {
        base::RecordAction(base::UserMetricsAction("Accel_CycleToNextTab"));
        CycleToMruTab(browser_,
                      TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      } else {
        base::RecordAction(base::UserMetricsAction("Accel_SelectNextTab"));
        SelectNextTab(browser_,
                      TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      }
      break;
    case IDC_CYCLE_TO_PREV_TAB:
      if (browser_->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
          profile() && profile()->GetPrefs() &&
          profile()->GetPrefs()->GetBoolean(ass_webui::kPrefTabsCtrlTabMru)) {
        ass_webui::OpenMruSwitcherForBrowser(browser_, /*backward=*/true);
      } else if (IsCtrlTabMruEnabled(browser_)) {
        base::RecordAction(base::UserMetricsAction("Accel_CycleToPrevTab"));
        CycleToMruTab(browser_,
                      TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      } else {
        base::RecordAction(base::UserMetricsAction("Accel_SelectPreviousTab"));
        SelectPreviousTab(
            browser_, TabStripUserGestureDetails(
                          TabStripUserGestureDetails::GestureType::kKeyboard,
                          time_stamp));
      }
      break;""",
    )

    # W3-3. Air Traffic Control Space Routing in browser_navigator + chrome_browser_main
    patch_once(
        nav_h,
        "SetAssNavigationAirTrafficRouter",
        """void SetAssNavigationSiteInstanceResolver(
    AssNavigationSiteInstanceResolverFn resolver);""",
        """void SetAssNavigationSiteInstanceResolver(
    AssNavigationSiteInstanceResolverFn resolver);

using AssNavigationAirTrafficRouteFn = void (*)(BrowserWindowInterface*,
                                                content::WebContents**,
                                                const GURL&);
void SetAssNavigationAirTrafficRouter(AssNavigationAirTrafficRouteFn router);""",
    )
    patch_once(
        nav_cc,
        "g_ass_air_traffic_router =",
        "AssNavigationSiteInstanceResolverFn g_ass_site_instance_resolver = nullptr;",
        """AssNavigationSiteInstanceResolverFn g_ass_site_instance_resolver = nullptr;
AssNavigationAirTrafficRouteFn g_ass_air_traffic_router = nullptr;""",
    )
    patch_once(
        nav_cc,
        "void SetAssNavigationAirTrafficRouter(",
        """void SetAssNavigationSiteInstanceResolver(
    AssNavigationSiteInstanceResolverFn resolver) {
  g_ass_site_instance_resolver = resolver;
}""",
        """void SetAssNavigationSiteInstanceResolver(
    AssNavigationSiteInstanceResolverFn resolver) {
  g_ass_site_instance_resolver = resolver;
}

void SetAssNavigationAirTrafficRouter(AssNavigationAirTrafficRouteFn router) {
  g_ass_air_traffic_router = router;
}""",
    )
    patch_once(
        nav_cc,
        "g_ass_air_traffic_router(",
        "  params->navigated_or_inserted_contents = contents_to_navigate_or_insert;",
        """  params->navigated_or_inserted_contents = contents_to_navigate_or_insert;
  if (g_ass_air_traffic_router && singleton_index == -1 &&
      !additional_params.tab_modal_popup && params->browser &&
      params->browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
      !ui::PageTransitionCoreTypeIs(params->transition,
                                    ui::PAGE_TRANSITION_RELOAD)) {
    content::WebContents* ass_routed_contents =
        params->navigated_or_inserted_contents.get();
    g_ass_air_traffic_router(params->browser,
                             &ass_routed_contents,
                             params->url);
    params->navigated_or_inserted_contents = ass_routed_contents;
  }""",
    )
    patch_once(
        browser_main,
        "SetAssNavigationAirTrafficRouter(",
        """  SetAssNavigationSiteInstanceResolver(
      &ass_webui::ResolveSiteInstanceForAssNavigation);""",
        """  SetAssNavigationSiteInstanceResolver(
      &ass_webui::ResolveSiteInstanceForAssNavigation);
  SetAssNavigationAirTrafficRouter(
      &ass_webui::RouteNavigationForAirTrafficControl);""",
    )

    # W3-4. Opt-in Manifest V2 extension toggle (`extensions/browser/manifest_v2_handler.*`)
    mv2_h = os.path.join(src, "extensions", "browser", "manifest_v2_handler.h")
    mv2_cc = os.path.join(src, "extensions", "browser", "manifest_v2_handler.cc")
    patch_once(
        mv2_h,
        "SetAssAllowMv2ForContextFn",
        """  // See ScopedTestMV2Enabler for details.
  static base::AutoReset<bool> AllowMV2ExtensionsForTesting(
      base::PassKey<ScopedTestMV2Enabler> pass_key);""",
        """  using AssAllowMv2ForContextFn = bool (*)(content::BrowserContext*);
  static void SetAssAllowMv2ForContextFn(AssAllowMv2ForContextFn fn);
  static void SyncMv2StateForContext(content::BrowserContext* browser_context);

  // See ScopedTestMV2Enabler for details.
  static base::AutoReset<bool> AllowMV2ExtensionsForTesting(
      base::PassKey<ScopedTestMV2Enabler> pass_key);""",
    )
    patch_once(
        mv2_cc,
        "g_ass_allow_mv2_fn",
        """// Whether to override the MV2 deprecation for testing purposes.
bool g_allow_mv2_for_testing = false;""",
        """// Whether to override the MV2 deprecation for testing purposes.
bool g_allow_mv2_for_testing = false;
ManifestV2Handler::AssAllowMv2ForContextFn g_ass_allow_mv2_fn = nullptr;""",
    )
    patch_once(
        mv2_cc,
        "bool ShouldDisableLegacyExtensions(content::BrowserContext*",
        """// Returns true if legacy extensions should be disabled.
bool ShouldDisableLegacyExtensions() {
  if (g_allow_mv2_for_testing) {
    // We allow legacy MV2 extensions for testing purposes.
    return false;
  }

  return true;
}""",
        """// Returns true if legacy extensions should be disabled.
bool ShouldDisableLegacyExtensions(content::BrowserContext* browser_context) {
  if (g_allow_mv2_for_testing) {
    // We allow legacy MV2 extensions for testing purposes.
    return false;
  }
  if (g_ass_allow_mv2_fn && browser_context &&
      g_ass_allow_mv2_fn(browser_context)) {
    return false;
  }

  return true;
}""",
    )
    patch_once(
        mv2_cc,
        "ShouldDisableLegacyExtensions(browser_context_)",
        """bool ManifestV2Handler::ShouldBlockExtensionInstallation(
    int manifest_version,
    Manifest::Type manifest_type,
    mojom::ManifestLocation manifest_location) {
  if (!ShouldDisableLegacyExtensions()) {
    return false;
  }

  // Otherwise, if the extension is affected by the deprecation, it should be
  // blocked.
  return manifest_v2_util::IsExtensionAffected(manifest_version, manifest_type,
                                               manifest_location);
}

bool ManifestV2Handler::ShouldBlockExtensionEnable(const Extension& extension) {
  if (!ShouldDisableLegacyExtensions()) {
    return false;
  }

  return IsExtensionAffected(extension);
}""",
        """bool ManifestV2Handler::ShouldBlockExtensionInstallation(
    int manifest_version,
    Manifest::Type manifest_type,
    mojom::ManifestLocation manifest_location) {
  if (!ShouldDisableLegacyExtensions(browser_context_)) {
    return false;
  }

  // Otherwise, if the extension is affected by the deprecation, it should be
  // blocked.
  return manifest_v2_util::IsExtensionAffected(manifest_version, manifest_type,
                                               manifest_location);
}

bool ManifestV2Handler::ShouldBlockExtensionEnable(const Extension& extension) {
  if (!ShouldDisableLegacyExtensions(browser_context_)) {
    return false;
  }

  return IsExtensionAffected(extension);
}""",
    )
    patch_once(
        mv2_cc,
        "void ManifestV2Handler::DisableAffectedExtensions() {\n  if (!ShouldDisableLegacyExtensions(browser_context_))",
        """void ManifestV2Handler::DisableAffectedExtensions() {
  if (!ShouldDisableLegacyExtensions()) {
    return;
  }""",
        """void ManifestV2Handler::DisableAffectedExtensions() {
  if (!ShouldDisableLegacyExtensions(browser_context_)) {
    return;
  }""",
    )
    patch_once(
        mv2_cc,
        "ShouldDisableLegacyExtensions(browser_context_)) {\n    return;\n  }\n\n  // Remove the disable reason",
        """  if (manifest_v2_util::IsExtensionAffected(extension) &&
      ShouldDisableLegacyExtensions()) {
    return;
  }""",
        """  if (manifest_v2_util::IsExtensionAffected(extension) &&
      ShouldDisableLegacyExtensions(browser_context_)) {
    return;
  }""",
    )
    patch_once(
        mv2_cc,
        "void ManifestV2Handler::EmitMetricsForProfileReady() {\n  if (!ShouldDisableLegacyExtensions(browser_context_))",
        """void ManifestV2Handler::EmitMetricsForProfileReady() {
  if (!ShouldDisableLegacyExtensions()) {""",
        """void ManifestV2Handler::EmitMetricsForProfileReady() {
  if (!ShouldDisableLegacyExtensions(browser_context_)) {""",
    )
    patch_once(
        mv2_cc,
        "void ManifestV2Handler::SyncMv2StateForContext(",
        """base::AutoReset<bool>
ManifestV2Handler::AllowMV2ExtensionsForTesting(  // IN-TEST
    base::PassKey<ScopedTestMV2Enabler> pass_key) {
  return base::AutoReset<bool>(&g_allow_mv2_for_testing, true);
}""",
        """// static
void ManifestV2Handler::SetAssAllowMv2ForContextFn(AssAllowMv2ForContextFn fn) {
  g_ass_allow_mv2_fn = fn;
}

// static
void ManifestV2Handler::SyncMv2StateForContext(
    content::BrowserContext* browser_context) {
  if (!browser_context) {
    return;
  }
  ExtensionSystem* es = ExtensionSystem::Get(browser_context);
  if (!es || !es->ready().is_signaled()) {
    return;
  }
  if (ManifestV2Handler* handler = Get(browser_context)) {
    handler->CheckDisabledExtensions();
    handler->DisableAffectedExtensions();
  }
}

base::AutoReset<bool>
ManifestV2Handler::AllowMV2ExtensionsForTesting(  // IN-TEST
    base::PassKey<ScopedTestMV2Enabler> pass_key) {
  return base::AutoReset<bool>(&g_allow_mv2_for_testing, true);
}""",
    )

    # W3-5. Auto Picture-in-Picture on tab switch (gated by `ass.browsing.pip_auto`)
    pip_gn = os.path.join(src, "chrome", "browser", "picture_in_picture", "BUILD.gn")
    pip_cc = os.path.join(
        src,
        "chrome",
        "browser",
        "picture_in_picture",
        "auto_picture_in_picture_tab_helper.cc",
    )
    blink_features_json5 = os.path.join(
        src,
        "third_party",
        "blink",
        "renderer",
        "platform",
        "runtime_enabled_features.json5",
    )
    patch_once(
        blink_features_json5,
        '// Ass: BrowserInitiatedAutomaticPictureInPicture stable',
        """    {
      name: "BrowserInitiatedAutomaticPictureInPicture",
      public: true,
      status: "experimental",
    },""",
        """    // Ass: BrowserInitiatedAutomaticPictureInPicture stable
    {
      name: "BrowserInitiatedAutomaticPictureInPicture",
      public: true,
      status: "stable",
    },""",
    )
    patch_once(
        pip_gn,
        '//components/prefs',
        """    "//components/permissions",
    "//components/safe_browsing/core/browser/db:v5_get_hash_protocol_manager",""",
        """    "//components/permissions",
    "//components/prefs",
    "//components/safe_browsing/core/browser/db:v5_get_hash_protocol_manager",""",
    )
    patch_once(
        pip_gn,
        '"//net",',
        """    "//media",
    "//services/metrics/public/cpp:ukm_builders",""",
        """    "//media",
    "//net",
    "//services/metrics/public/cpp:ukm_builders",""",
    )
    patch_once(
        pip_cc,
        '#include "components/prefs/pref_service.h"',
        '#include "components/permissions/permission_decision_auto_blocker.h"',
        '#include "components/permissions/permission_decision_auto_blocker.h"\n#include "components/prefs/pref_service.h"\n#include "net/base/url_util.h"',
    )
    patch_once(
        pip_cc,
        '"ass.browsing.pip_auto"',
        """bool AutoPictureInPictureTabHelper::IsEligibleForAutoPictureInPicture(
    bool should_record_blocking_metrics) {
  // Don't try to autopip if picture-in-picture is currently disabled.
  if (PictureInPictureWindowManager::GetInstance()
          ->IsPictureInPictureDisabled()) {
    return false;
  }

  if (!GetPrimaryMainRoutedFrame()) {
    return false;
  }

  if (PrimaryMainFrameHasOpaqueOrigin()) {
    return false;
  }

  // Only https:// or file:// may autopip.
  const GURL url = web_contents()->GetLastCommittedURL();
  if (!url.SchemeIs(url::kHttpsScheme) && !url.SchemeIsFile()) {
    return false;
  }""",
        """bool AutoPictureInPictureTabHelper::IsEligibleForAutoPictureInPicture(
    bool should_record_blocking_metrics) {
  // Ass: honor ass.browsing.pip_auto preference.
  if (Profile* p =
          Profile::FromBrowserContext(web_contents()->GetBrowserContext());
      p && p->GetPrefs() && p->GetPrefs()->FindPreference("ass.browsing.pip_auto") &&
      !p->GetPrefs()->GetBoolean("ass.browsing.pip_auto")) {
    return false;
  }

  // Don't try to autopip if picture-in-picture is currently disabled.
  if (PictureInPictureWindowManager::GetInstance()
          ->IsPictureInPictureDisabled()) {
    return false;
  }

  if (!GetPrimaryMainRoutedFrame()) {
    return false;
  }

  if (PrimaryMainFrameHasOpaqueOrigin()) {
    return false;
  }

  // Allow https://, file://, or loopback http://localhost / 127.0.0.1.
  const GURL url = web_contents()->GetLastCommittedURL();
  if (!url.SchemeIs(url::kHttpsScheme) && !url.SchemeIsFile() &&
      !(url.SchemeIs(url::kHttpScheme) && net::IsLocalhost(url))) {
    return false;
  }""",
    )
    patch_once(
        pip_cc,
        "CanEnterBrowserInitiatedAutoPictureInPicture()",
        """bool AutoPictureInPictureTabHelper::MeetsVideoPlaybackConditions() const {
  return has_audio_focus_ && is_playing_ && WasRecentlyAudible() &&
         has_safe_url_ && MeetsMediaEngagementConditions();
}""",
        """bool AutoPictureInPictureTabHelper::MeetsVideoPlaybackConditions() const {
  return has_audio_focus_ && is_playing_ && WasRecentlyAudible() &&
         has_safe_url_ &&
         (MeetsMediaEngagementConditions() ||
          CanEnterBrowserInitiatedAutoPictureInPicture());
}""",
    )

    # W3-6. Apple Liquid Glass History Swipe Overlay + NSEventPhaseEnded cleanup
    hist_overlay_mm = os.path.join(
        src, "chrome", "browser", "ui", "cocoa", "history_overlay_controller.mm"
    )
    swiper_mm = os.path.join(
        src,
        "chrome",
        "browser",
        "renderer_host",
        "chrome_render_widget_host_view_mac_history_swiper.mm",
    )
    patch_once(
        hist_overlay_mm,
        "#include <algorithm>",
        """#include <cmath>""",
        """#include <algorithm>
#include <cmath>""",
    )
    patch_once(
        hist_overlay_mm,
        "// Ass: Liquid Glass frosted history swipe pill with crisp vector chevron.",
        """#include "chrome/grit/theme_resources.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_features.h"
#include "ui/gfx/image/image.h"

// Constants ///////////////////////////////////////////////////////////////////

// The radius of the circle drawn in the shield.
const CGFloat kShieldRadius = 70;

// The diameter of the circle and the width of its bounding box.
const CGFloat kShieldWidth = kShieldRadius * 2;

// The height of the shield.
const CGFloat kShieldHeight = 140;

// Additional height that is added to kShieldHeight when the gesture is
// considered complete.
const CGFloat kShieldHeightCompletionAdjust = 10;

// HistoryOverlayView //////////////////////////////////////////////////////////

// The content view that draws the semicircle and the arrow.
@interface HistoryOverlayView : NSView
@property(nonatomic) CGFloat shieldAlpha;
- (instancetype)initWithMode:(HistoryOverlayMode)mode image:(NSImage*)image;
@end

@implementation HistoryOverlayView {
  HistoryOverlayMode _mode;
  CAShapeLayer* __strong _shapeLayer;
}

@synthesize shieldAlpha = _shieldAlpha;

- (instancetype)initWithMode:(HistoryOverlayMode)mode image:(NSImage*)image {
  NSRect frame = NSMakeRect(0, 0, kShieldWidth, kShieldHeight);
  if ((self = [super initWithFrame:frame])) {
    _mode = mode;
    _shieldAlpha = 1.0;  // CAShapeLayer's fillColor defaults to opaque black.

    // A layer-hosting view.
    _shapeLayer = [[CAShapeLayer alloc] init];
    self.layer = _shapeLayer;
    self.wantsLayer = YES;

    // If going backward, the arrow needs to be in the right half of the circle,
    // so offset the X position.
    CGFloat offset = _mode == kHistoryOverlayModeBack ? kShieldRadius : 0;
    NSRect arrowRect = NSMakeRect(offset, 0, kShieldRadius, kShieldHeight);
    arrowRect = NSInsetRect(arrowRect, 10, 0);  // Give a little padding.

    NSImageView* imageView = [[NSImageView alloc] initWithFrame:arrowRect];
    imageView.image = image;
    imageView.autoresizingMask = NSViewMinYMargin | NSViewMaxYMargin;
    [self addSubview:imageView];
  }
  return self;
}

- (void)setFrameSize:(CGSize)newSize {
  NSSize oldSize = self.frame.size;
  [super setFrameSize:newSize];

  if (!_shapeLayer.path || !NSEqualSizes(oldSize, newSize)) {
    base::apple::ScopedCFTypeRef<CGMutablePathRef> oval(CGPathCreateMutable());
    CGRect ovalRect = CGRectMake(0, 0, newSize.width, newSize.height);
    CGPathAddEllipseInRect(oval.get(), nullptr, ovalRect);
    _shapeLayer.path = oval.get();
  }
}

- (void)setShieldAlpha:(CGFloat)shieldAlpha {
  if (shieldAlpha != _shieldAlpha) {
    _shieldAlpha = shieldAlpha;
    base::apple::ScopedCFTypeRef<CGColorRef> fillColor(
        CGColorCreateGenericGray(0, shieldAlpha));
    _shapeLayer.fillColor = fillColor.get();
  }
}

@end

// HistoryOverlayController ////////////////////////////////////////////////////

@implementation HistoryOverlayController {
  HistoryOverlayMode _mode;
  HistoryOverlayView* __strong _contentView;
}

- (instancetype)initForMode:(HistoryOverlayMode)mode {
  if ((self = [super init])) {
    _mode = mode;
    DCHECK(mode == kHistoryOverlayModeBack ||
           mode == kHistoryOverlayModeForward);
  }
  return self;
}

- (void)loadView {
  int resourceId = 0;
  if (features::IsRoundedIconsEnabled()) {
    resourceId = (_mode == kHistoryOverlayModeBack) ? IDR_ARROW_BACKWARD
                                                    : IDR_ARROW_FORWARD;
  } else {
    resourceId =
        (_mode == kHistoryOverlayModeBack) ? IDR_SWIPE_BACK : IDR_SWIPE_FORWARD;
  }

  const gfx::Image& image =
      ui::ResourceBundle::GetSharedInstance().GetNativeImageNamed(resourceId);
  _contentView = [[HistoryOverlayView alloc] initWithMode:_mode
                                                    image:image.ToNSImage()];
  self.view = _contentView;
}""",
        """// Ass: Liquid Glass frosted history swipe pill with crisp vector chevron.

// Constants ///////////////////////////////////////////////////////////////////

const CGFloat kShieldRadius = 70;
const CGFloat kShieldWidth = kShieldRadius * 2;
const CGFloat kShieldHeight = 140;
const CGFloat kShieldHeightCompletionAdjust = 10;

// HistoryOverlayView //////////////////////////////////////////////////////////

@interface HistoryOverlayView : NSView
@property(nonatomic) CGFloat shieldAlpha;
- (instancetype)initWithMode:(HistoryOverlayMode)mode;
@end

@implementation HistoryOverlayView {
  HistoryOverlayMode _mode;
  NSView* __strong _backdropView;
  CAShapeLayer* __strong _chevronLayer;
}

@synthesize shieldAlpha = _shieldAlpha;

- (instancetype)initWithMode:(HistoryOverlayMode)mode {
  NSRect frame = NSMakeRect(0, 0, kShieldWidth, kShieldHeight);
  if ((self = [super initWithFrame:frame])) {
    _mode = mode;
    _shieldAlpha = 0.0;
    self.wantsLayer = YES;
    self.layer.masksToBounds = YES;

    if (@available(macOS 26.0, *)) {
      NSGlassEffectView* glass = [[NSGlassEffectView alloc] initWithFrame:frame];
      glass.style = NSGlassEffectViewStyleRegular;
      glass.cornerRadius = kShieldRadius;
      glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      _backdropView = glass;
    } else {
      NSVisualEffectView* vfx = [[NSVisualEffectView alloc] initWithFrame:frame];
      vfx.material = NSVisualEffectMaterialHUDWindow;
      vfx.blendingMode = NSVisualEffectBlendingModeWithinWindow;
      vfx.state = NSVisualEffectStateActive;
      vfx.wantsLayer = YES;
      vfx.layer.cornerRadius = kShieldRadius;
      vfx.layer.masksToBounds = YES;
      vfx.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      _backdropView = vfx;
    }
    [self addSubview:_backdropView];

    _chevronLayer = [CAShapeLayer layer];
    _chevronLayer.fillColor = nil;
    _chevronLayer.lineWidth = 2.4;
    _chevronLayer.lineCap = kCALineCapRound;
    _chevronLayer.lineJoin = kCALineJoinRound;
    _chevronLayer.strokeColor = [[NSColor labelColor] CGColor];
    [self.layer addSublayer:_chevronLayer];
  }
  return self;
}

- (void)viewDidChangeEffectiveAppearance {
  [super viewDidChangeEffectiveAppearance];
  [self.effectiveAppearance performAsCurrentDrawingAppearance:^{
    self->_chevronLayer.strokeColor = [[NSColor labelColor] CGColor];
  }];
}

- (void)setFrameSize:(CGSize)newSize {
  [super setFrameSize:newSize];
  const CGFloat radius = std::min(newSize.width, newSize.height) * 0.5;
  if (@available(macOS 26.0, *)) {
    if ([_backdropView isKindOfClass:[NSGlassEffectView class]]) {
      static_cast<NSGlassEffectView*>(_backdropView).cornerRadius = radius;
    }
  } else if (_backdropView.layer) {
    _backdropView.layer.cornerRadius = radius;
  }

  const CGFloat cx = (_mode == kHistoryOverlayModeBack)
                         ? (newSize.width * 0.72)
                         : (newSize.width * 0.28);
  const CGFloat cy = newSize.height * 0.5;
  const CGFloat dir = (_mode == kHistoryOverlayModeBack) ? -1.0 : 1.0;
  base::apple::ScopedCFTypeRef<CGMutablePathRef> path(CGPathCreateMutable());
  CGPathMoveToPoint(path.get(), nullptr, cx - dir * 5.0, cy - 9.0);
  CGPathAddLineToPoint(path.get(), nullptr, cx + dir * 5.0, cy);
  CGPathAddLineToPoint(path.get(), nullptr, cx - dir * 5.0, cy + 9.0);
  _chevronLayer.path = path.get();
}

- (void)setShieldAlpha:(CGFloat)shieldAlpha {
  if (shieldAlpha != _shieldAlpha) {
    _shieldAlpha = shieldAlpha;
    self.alphaValue = std::min(static_cast<CGFloat>(1.0),
                               std::max(static_cast<CGFloat>(0.25),
                                        shieldAlpha * 1.25));
  }
}

@end

// HistoryOverlayController ////////////////////////////////////////////////////

@implementation HistoryOverlayController {
  HistoryOverlayMode _mode;
  HistoryOverlayView* __strong _contentView;
}

- (instancetype)initForMode:(HistoryOverlayMode)mode {
  if ((self = [super init])) {
    _mode = mode;
    DCHECK(mode == kHistoryOverlayModeBack ||
           mode == kHistoryOverlayModeForward);
  }
  return self;
}

- (void)loadView {
  _contentView = [[HistoryOverlayView alloc] initWithMode:_mode];
  self.view = _contentView;
}""",
    )
    patch_once(
        swiper_mm,
        "// Ass: ensure NSEventPhaseEnded always cleans up dangling overlay and passes through.",
        """  if (theEvent.phase != NSEventPhaseChanged &&
      theEvent.momentumPhase != NSEventPhaseChanged) {
    return NO;
  }""",
        """  // Ass: ensure NSEventPhaseEnded always cleans up dangling overlay and passes through.
  if (theEvent.phase == NSEventPhaseEnded ||
      theEvent.phase == NSEventPhaseCancelled) {
    if (_historyOverlay &&
        _recognitionState != history_swiper::kCompleted &&
        _recognitionState != history_swiper::kCancelled) {
      [self cancelHistorySwipe];
    }
    return NO;
  }
  if (theEvent.phase != NSEventPhaseChanged &&
      theEvent.momentumPhase != NSEventPhaseChanged) {
    return NO;
  }""",
    )

    disk_pressure_mac = os.path.join(
        src, "components/memory_pressure/disk_space_memory_pressure_evaluator_mac.cc"
    )
    if os.path.isfile(disk_pressure_mac):
        patch_variants(
            disk_pressure_mac,
            "kDiskSpaceCheckPeriod = base::Seconds(120)",
            [
                (
                    "constexpr base::TimeDelta kDiskSpaceCheckPeriod = base::Seconds(30);",
                    "constexpr base::TimeDelta kDiskSpaceCheckPeriod = base::Seconds(120);",
                ),
                (
                    "constexpr base::TimeDelta kDiskSpaceCheckPeriod = base::Seconds(5);",
                    "constexpr base::TimeDelta kDiskSpaceCheckPeriod = base::Seconds(120);",
                ),
            ],
        )

    pgo_build_gn = os.path.join(src, "build/config/compiler/pgo/BUILD.gn")
    if os.path.isfile(pgo_build_gn):
        patch_once(
            pgo_build_gn,
            "--bp-startup-sort=function",
            """      } else {
        ldflags = [ "-Wl,-mllvm,-enable-ext-tsp-block-placement=1" ]
      }""",
            """      } else {
        ldflags = [ "-Wl,-mllvm,-enable-ext-tsp-block-placement=1" ]
        if (is_mac && temporal_pgo_profile) {
          ldflags += [
            "-Wl,--irpgo-profile=" + rebase_path(pgo_data_path, root_build_dir),
            "-Wl,--bp-startup-sort=function",
          ]
        }
      }""",
        )

    if _DRY_RUN:
        print(
            f"wire_chromium.py: DRY-RUN OK — all Chromium 158 Ass hooks matched cleanly ({len(_DRY_RUN_TOUCHED)} target writes simulated, 0 disk changes)."
        )
    else:
        print("wire_chromium.py: OK — all Chromium 158 Ass hooks applied.")


if __name__ == "__main__":
    main()
