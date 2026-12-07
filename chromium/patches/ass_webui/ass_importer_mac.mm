// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_webui/ass_importer.h"

#import <Foundation/Foundation.h>

#include <cerrno>
#include <string>
#include <vector>

#include "base/apple/foundation_util.h"
#include "base/strings/sys_string_conversions.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

void WalkSafariNode(NSDictionary* node,
                    const std::string& folder,
                    std::vector<ImportedBookmarkItem>* out) {
  if (![node isKindOfClass:[NSDictionary class]]) {
    return;
  }
  NSString* type = [node objectForKey:@"WebBookmarkType"];
  if ([type isKindOfClass:[NSString class]] &&
      [type isEqualToString:@"WebBookmarkTypeLeaf"]) {
    NSString* raw_url = [node objectForKey:@"URLString"];
    if ([raw_url isKindOfClass:[NSString class]]) {
      std::string url_str = base::SysNSStringToUTF8(raw_url);
      GURL gurl(url_str);
      if (gurl.is_valid() && gurl.SchemeIsHTTPOrHTTPS()) {
        std::string title;
        id uri_dict = [node objectForKey:@"URIDictionary"];
        if ([uri_dict isKindOfClass:[NSDictionary class]]) {
          id t = [uri_dict objectForKey:@"title"];
          if ([t isKindOfClass:[NSString class]]) {
            title = base::SysNSStringToUTF8(t);
          }
        }
        out->push_back(ImportedBookmarkItem{
            gurl.spec(),
            title.empty() ? std::string(gurl.host()) : title,
            folder.empty() ? "Safari" : folder,
        });
      }
    }
    return;
  }

  std::string next_folder = folder;
  NSString* raw_title = [node objectForKey:@"Title"];
  if ([raw_title isKindOfClass:[NSString class]] && raw_title.length > 0) {
    std::string candidate = base::SysNSStringToUTF8(raw_title);
    if (candidate != "BookmarksBar" && candidate != "BookmarksMenu") {
      next_folder = candidate;
    } else if (candidate == "BookmarksBar") {
      next_folder = "Favorites";
    }
  }
  NSArray* children = [node objectForKey:@"Children"];
  if (![children isKindOfClass:[NSArray class]]) {
    return;
  }
  for (id child in children) {
    if ([child isKindOfClass:[NSDictionary class]]) {
      WalkSafariNode(child, next_folder, out);
    }
  }
}

}  // namespace

bool ReadSafariBookmarksPlistMac(const base::FilePath& plist_path,
                                 std::vector<ImportedBookmarkItem>* out,
                                 bool* tcc_denied,
                                 std::string* error_out) {
  if (tcc_denied) {
    *tcc_denied = false;
  }
  @autoreleasepool {
    NSURL* url = base::apple::FilePathToNSURL(plist_path);
    if (!url) {
      if (error_out) *error_out = "Invalid Safari bookmarks path.";
      return false;
    }
    NSError* err = nil;
    NSData* data = [NSData dataWithContentsOfURL:url options:0 error:&err];
    if (!data) {
      if (err &&
          [err.domain isEqualToString:NSCocoaErrorDomain] &&
          (err.code == NSFileReadNoPermissionError ||
           err.code == NSFileReadUnknownError)) {
        if (tcc_denied) *tcc_denied = true;
      }
      if (err && [err.domain isEqualToString:NSPOSIXErrorDomain] &&
          (err.code == EPERM || err.code == EACCES)) {
        if (tcc_denied) *tcc_denied = true;
      }
      if (error_out && err) {
        *error_out = base::SysNSStringToUTF8(err.localizedDescription);
      }
      return false;
    }
    NSError* plist_err = nil;
    id root = [NSPropertyListSerialization
        propertyListWithData:data
                     options:NSPropertyListImmutable
                      format:nil
                       error:&plist_err];
    if (![root isKindOfClass:[NSDictionary class]]) {
      if (error_out) {
        *error_out = plist_err
                         ? base::SysNSStringToUTF8(
                               plist_err.localizedDescription)
                         : "Unable to parse Safari bookmarks.";
      }
      return false;
    }
    WalkSafariNode(root, "Safari", out);
    return true;
  }
}

}  // namespace ass_webui
