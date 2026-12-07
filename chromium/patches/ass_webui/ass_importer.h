// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_IMPORTER_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_IMPORTER_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/time/time.h"
#include "base/values.h"

namespace ass_webui {

struct ImportedBookmarkItem {
  std::string url;
  std::string title;
  std::string folder;
};

struct ImportedHistoryItem {
  std::string url;
  std::string title;
  base::Time visit_time;
};

struct SourceBrowserProfileInfo {
  std::string dir_name;
  std::string display_name;
  bool has_bookmarks = false;
  bool has_history = false;
};

struct ImportedProfileBucket {
  ImportedProfileBucket();
  ImportedProfileBucket(ImportedProfileBucket&&);
  ImportedProfileBucket& operator=(ImportedProfileBucket&&);
  ~ImportedProfileBucket();

  std::string dir_name;
  std::string display_name;
  std::vector<ImportedBookmarkItem> bookmarks;
  std::vector<ImportedHistoryItem> history;
};

struct BrowserImportData {
  BrowserImportData();
  BrowserImportData(BrowserImportData&&);
  BrowserImportData& operator=(BrowserImportData&&);
  ~BrowserImportData();

  bool ok = false;
  std::string source;
  std::string display_name;
  std::string error;
  std::vector<ImportedBookmarkItem> bookmarks;
  std::vector<ImportedHistoryItem> history;
  std::vector<ImportedProfileBucket> profiles;
  base::ListValue spaces;
  base::DictValue theme_config;
};

struct ExportBundleResult {
  bool ok = false;
  std::string path;
  std::string error;
};

// Validates that a Chromium profile directory name is strictly "Default" or
// "Profile <digits>" with no path separators or traversal characters.
bool IsSafeChromiumProfileDirName(std::string_view name);

// Enumerates discoverable source browser profiles (e.g. Chrome/Brave/Arc/Dia
// `Local State` `profile.info_cache`) on a blocking worker.
std::vector<SourceBrowserProfileInfo> ListExternalBrowserProfilesOnWorker(
    const std::string& source);

// Reads bookmarks, history, and compatible Space metadata from `source`
// ("chrome", "safari", "dia", "arc", "zen", "brave", "edge", "html",
// "safari_html", "ass_bundle") on a blocking worker. When `selected_profiles`
// is non-empty for a Chromium-family source, only those profile directories
// are imported.
BrowserImportData ReadExternalBrowserDataOnWorker(
    const std::string& source,
    std::vector<std::string> selected_profiles = {});

// Serializes an ass handover bundle to `~/Downloads/ass-handover-bundle.json`.
ExportBundleResult WriteExportBundleOnWorker(base::DictValue bundle_dict);

// Objective-C++ helper reading macOS Safari `Bookmarks.plist`. Sets `tcc_denied`
// when macOS TCC blocks read access.
bool ReadSafariBookmarksPlistMac(const base::FilePath& plist_path,
                                 std::vector<ImportedBookmarkItem>* out,
                                 bool* tcc_denied,
                                 std::string* error_out);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_IMPORTER_H_
