// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_webui/ass_importer.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <cerrno>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "base/apple/foundation_util.h"
#include "base/apple/scoped_cftyperef.h"
#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "base/strings/sys_string_conversions.h"
#include "base/synchronization/lock.h"
#include "chrome/browser/ass_webui/ass_webui_common.h"
#include "url/gurl.h"

namespace ass_webui {

namespace {

constexpr size_t kMaxMacSafariBookmarks = 5000;

void WalkSafariNode(NSDictionary* node,
                    const std::string& folder,
                    std::set<std::string>* seen_urls,
                    std::vector<ImportedBookmarkItem>* out) {
  if (![node isKindOfClass:[NSDictionary class]] ||
      out->size() >= kMaxMacSafariBookmarks) {
    return;
  }
  NSString* type = [node objectForKey:@"WebBookmarkType"];
  if ([type isKindOfClass:[NSString class]] &&
      [type isEqualToString:@"WebBookmarkTypeLeaf"]) {
    NSString* raw_url = [node objectForKey:@"URLString"];
    if ([raw_url isKindOfClass:[NSString class]]) {
      std::string url_str = base::SysNSStringToUTF8(raw_url);
      GURL gurl(url_str);
      if (gurl.is_valid() && gurl.SchemeIsHTTPOrHTTPS() &&
          gurl.spec().size() <= 2048 &&
          seen_urls->insert(gurl.spec()).second) {
        std::string title;
        id uri_dict = [node objectForKey:@"URIDictionary"];
        if ([uri_dict isKindOfClass:[NSDictionary class]]) {
          id t = [uri_dict objectForKey:@"title"];
          if ([t isKindOfClass:[NSString class]]) {
            title = SanitizeChromeText(base::SysNSStringToUTF8(t), 140);
          }
        }
        std::string clean_folder = SanitizeChromeText(folder, 48);
        out->push_back(ImportedBookmarkItem{
            gurl.spec(),
            title.empty() ? std::string(gurl.host()) : title,
            clean_folder.empty() ? "Safari" : clean_folder,
        });
      }
    }
    return;
  }

  std::string next_folder = folder;
  NSString* raw_title = [node objectForKey:@"Title"];
  if ([raw_title isKindOfClass:[NSString class]] && raw_title.length > 0) {
    std::string candidate = base::SysNSStringToUTF8(raw_title);
    if (candidate == "BookmarksBar") {
      next_folder = "Favorites";
    } else if (candidate != "BookmarksMenu") {
      std::string sanitized = SanitizeChromeText(candidate, 48);
      if (!sanitized.empty()) {
        next_folder = std::move(sanitized);
      }
    }
  }
  NSArray* children = [node objectForKey:@"Children"];
  if (![children isKindOfClass:[NSArray class]]) {
    return;
  }
  for (id child in children) {
    if (out->size() >= kMaxMacSafariBookmarks) {
      break;
    }
    if ([child isKindOfClass:[NSDictionary class]]) {
      WalkSafariNode(child, next_folder, seen_urls, out);
    }
  }
}

std::string ResolveBrowserAppPathMac(const std::string& bundle_id,
                                     const std::string& app_name,
                                     const std::string& explicit_app_path) {
  NSFileManager* fm = [NSFileManager defaultManager];
  NSString* self_bundle = [[NSBundle mainBundle] bundleIdentifier];

  auto is_valid_app_dir = [&](NSString* candidate) -> std::string {
    if (!candidate || candidate.length == 0) {
      return std::string();
    }
    BOOL is_dir = NO;
    if (![fm fileExistsAtPath:candidate isDirectory:&is_dir] || !is_dir) {
      return std::string();
    }
    NSString* lower = [candidate lowercaseString];
    if ([lower hasSuffix:@"/ass.app"]) {
      return std::string();
    }
    NSBundle* b = [NSBundle bundleWithPath:candidate];
    NSString* bid = [b bundleIdentifier];
    if (bid &&
        ((self_bundle && [bid isEqualToString:self_bundle]) ||
         [bid hasPrefix:@"com.assbrowser."] ||
         [bid isEqualToString:@"app.assbrowser.Ass"])) {
      return std::string();
    }
    return base::SysNSStringToUTF8(candidate);
  };

  if (!explicit_app_path.empty()) {
    std::string hit =
        is_valid_app_dir(base::SysUTF8ToNSString(explicit_app_path));
    if (!hit.empty()) {
      return hit;
    }
  }

  if (!bundle_id.empty()) {
    NSString* bid = base::SysUTF8ToNSString(bundle_id);
    if (bid && bid.length > 0) {
      NSURL* url = [[NSWorkspace sharedWorkspace]
          URLForApplicationWithBundleIdentifier:bid];
      if (url && [url isFileURL]) {
        std::string hit = is_valid_app_dir([url path]);
        if (!hit.empty()) {
          return hit;
        }
      }
    }
  }

  if (!app_name.empty()) {
    NSString* ns_name = base::SysUTF8ToNSString(app_name);
    if (ns_name && ns_name.length > 0) {
      NSString* bundle_file = [ns_name hasSuffix:@".app"]
                                  ? ns_name
                                  : [ns_name stringByAppendingString:@".app"];
      NSMutableArray<NSString*>* roots = [NSMutableArray arrayWithObjects:
          @"/Applications",
          @"/Applications/Utilities",
          @"/System/Applications",
          [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"],
          nil];
      NSString* env_home =
          [[[NSProcessInfo processInfo] environment] objectForKey:@"HOME"];
      if (env_home && env_home.length > 0) {
        [roots addObject:[env_home
                             stringByAppendingPathComponent:@"Applications"]];
      }
      for (NSString* root in roots) {
        std::string hit =
            is_valid_app_dir([root stringByAppendingPathComponent:bundle_file]);
        if (!hit.empty()) {
          return hit;
        }
      }
    }
  }
  return std::string();
}

bool InfoPlistDeclaresBrowser(NSDictionary* plist) {
  if (![plist isKindOfClass:[NSDictionary class]]) {
    return false;
  }
  bool has_http = false;
  bool has_https = false;
  id url_types = [plist objectForKey:@"CFBundleURLTypes"];
  if ([url_types isKindOfClass:[NSArray class]]) {
    for (id entry in (NSArray*)url_types) {
      if (![entry isKindOfClass:[NSDictionary class]]) continue;
      id schemes = [(NSDictionary*)entry objectForKey:@"CFBundleURLSchemes"];
      if (![schemes isKindOfClass:[NSArray class]]) continue;
      for (id s in (NSArray*)schemes) {
        if (![s isKindOfClass:[NSString class]]) continue;
        NSString* low = [(NSString*)s lowercaseString];
        if ([low isEqualToString:@"http"]) has_http = true;
        if ([low isEqualToString:@"https"]) has_https = true;
      }
    }
  }
  if (!has_http || !has_https) {
    return false;
  }

  id doc_types = [plist objectForKey:@"CFBundleDocumentTypes"];
  if ([doc_types isKindOfClass:[NSArray class]]) {
    for (id entry in (NSArray*)doc_types) {
      if (![entry isKindOfClass:[NSDictionary class]]) continue;
      id content_types =
          [(NSDictionary*)entry objectForKey:@"LSItemContentTypes"];
      if ([content_types isKindOfClass:[NSArray class]]) {
        for (id ct in (NSArray*)content_types) {
          if ([ct isKindOfClass:[NSString class]] &&
              ([(NSString*)ct isEqualToString:@"public.html"] ||
               [(NSString*)ct isEqualToString:@"public.xhtml"])) {
            return true;
          }
        }
      }
      id exts = [(NSDictionary*)entry objectForKey:@"CFBundleTypeExtensions"];
      if ([exts isKindOfClass:[NSArray class]]) {
        for (id ext in (NSArray*)exts) {
          if ([ext isKindOfClass:[NSString class]] &&
              ([[((NSString*)ext) lowercaseString] isEqualToString:@"html"] ||
               [[((NSString*)ext) lowercaseString] isEqualToString:@"htm"])) {
            return true;
          }
        }
      }
    }
  }
  return false;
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
    std::set<std::string> seen_urls;
    for (const auto& existing : *out) {
      seen_urls.insert(existing.url);
    }
    WalkSafariNode(root, "Safari", &seen_urls, out);
    return true;
  }
}

bool HasMacBrowserAppInstalled(const std::string& bundle_id,
                               const std::string& app_name,
                               std::string* resolved_path_out) {
  @autoreleasepool {
    std::string found = ResolveBrowserAppPathMac(bundle_id, app_name, "");
    if (resolved_path_out) {
      *resolved_path_out = found;
    }
    return !found.empty();
  }
}

std::string GetMacBrowserIconDataUrl(const std::string& bundle_id,
                                     const std::string& app_name,
                                     const std::string& explicit_app_path) {
  static base::NoDestructor<base::Lock> g_icon_lock;
  static base::NoDestructor<std::unordered_map<std::string, std::string>>
      g_icon_cache;

  std::string resolved_path;
  @autoreleasepool {
    resolved_path =
        ResolveBrowserAppPathMac(bundle_id, app_name, explicit_app_path);
    if (resolved_path.empty()) {
      return std::string();
    }
    {
      base::AutoLock lock(*g_icon_lock);
      auto it = g_icon_cache->find(resolved_path);
      if (it != g_icon_cache->end()) {
        return it->second;
      }
    }

    NSString* ns_path = base::SysUTF8ToNSString(resolved_path);
    if (!ns_path) {
      return std::string();
    }
    NSImage* icon = [[NSWorkspace sharedWorkspace] iconForFile:ns_path];
    if (!icon) {
      return std::string();
    }

    constexpr size_t kIconPx = 96;
    NSRect proposed = NSMakeRect(0, 0, kIconPx, kIconPx);
    CGImageRef src_cg =
        [icon CGImageForProposedRect:&proposed context:nil hints:nil];
    base::apple::ScopedCFTypeRef<CGColorSpaceRef> cs(
        CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    if (!cs) {
      cs.reset(CGColorSpaceCreateDeviceRGB());
    }
    if (!cs) {
      return std::string();
    }
    base::apple::ScopedCFTypeRef<CGContextRef> ctx(CGBitmapContextCreate(
        nullptr, kIconPx, kIconPx, 8, kIconPx * 4, cs.get(),
        static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) |
            static_cast<uint32_t>(kCGBitmapByteOrder32Big)));
    if (!ctx) {
      return std::string();
    }
    CGContextSetInterpolationQuality(ctx.get(), kCGInterpolationHigh);
    if (src_cg) {
      CGContextDrawImage(ctx.get(), CGRectMake(0, 0, kIconPx, kIconPx), src_cg);
    } else {
      NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
          initWithBitmapDataPlanes:nil
                        pixelsWide:kIconPx
                        pixelsHigh:kIconPx
                     bitsPerSample:8
                   samplesPerPixel:4
                          hasAlpha:YES
                          isPlanar:NO
                    colorSpaceName:NSDeviceRGBColorSpace
                       bytesPerRow:0
                      bitsPerPixel:0];
      if (!rep) {
        return std::string();
      }
      NSGraphicsContext* gctx =
          [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
      if (!gctx) {
        return std::string();
      }
      [NSGraphicsContext saveGraphicsState];
      [NSGraphicsContext setCurrentContext:gctx];
      [icon drawInRect:NSMakeRect(0, 0, kIconPx, kIconPx)
              fromRect:NSZeroRect
             operation:NSCompositingOperationSourceOver
              fraction:1.0];
      [gctx flushGraphics];
      [NSGraphicsContext restoreGraphicsState];
      NSData* png_fallback =
          [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
      if (!png_fallback || png_fallback.length == 0) {
        return std::string();
      }
      std::string data_url =
          "data:image/png;base64," +
          base::SysNSStringToUTF8([png_fallback base64EncodedStringWithOptions:0]);
      base::AutoLock lock(*g_icon_lock);
      (*g_icon_cache)[resolved_path] = data_url;
      return data_url;
    }

    base::apple::ScopedCFTypeRef<CGImageRef> out_cg(
        CGBitmapContextCreateImage(ctx.get()));
    if (!out_cg) {
      return std::string();
    }
    NSBitmapImageRep* rep =
        [[NSBitmapImageRep alloc] initWithCGImage:out_cg.get()];
    if (!rep) {
      return std::string();
    }
    NSData* png =
        [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    if (!png || png.length == 0) {
      return std::string();
    }
    std::string data_url =
        "data:image/png;base64," +
        base::SysNSStringToUTF8([png base64EncodedStringWithOptions:0]);
    base::AutoLock lock(*g_icon_lock);
    (*g_icon_cache)[resolved_path] = data_url;
    return data_url;
  }
}

std::vector<DiscoveredMacBrowserApp> DiscoverInstalledBrowserAppsMac() {
  std::vector<DiscoveredMacBrowserApp> out;
  @autoreleasepool {
    NSFileManager* fm = [NSFileManager defaultManager];
    NSString* self_bundle = [[NSBundle mainBundle] bundleIdentifier];
    std::set<std::string> seen_paths;
    std::set<std::string> seen_bids;

    NSMutableArray<NSString*>* dirs = [NSMutableArray arrayWithObjects:
        @"/Applications",
        @"/System/Applications",
        [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"],
        nil];
    NSString* env_home =
        [[[NSProcessInfo processInfo] environment] objectForKey:@"HOME"];
    if (env_home && env_home.length > 0) {
      [dirs addObject:[env_home stringByAppendingPathComponent:@"Applications"]];
    }

    for (NSString* dir in dirs) {
      NSArray<NSString*>* items = [fm contentsOfDirectoryAtPath:dir error:nil];
      if (!items) continue;
      for (NSString* item in items) {
        if (out.size() >= 120) break;
        if (![item hasSuffix:@".app"]) continue;
        if ([[item lowercaseString] isEqualToString:@"ass.app"]) continue;
        NSString* app_path = [dir stringByAppendingPathComponent:item];
        NSString* plist_path = [app_path
            stringByAppendingPathComponent:@"Contents/Info.plist"];
        NSDictionary* plist =
            [NSDictionary dictionaryWithContentsOfFile:plist_path];
        if (!InfoPlistDeclaresBrowser(plist)) continue;

        id raw_bid = [plist objectForKey:@"CFBundleIdentifier"];
        std::string bid =
            [raw_bid isKindOfClass:[NSString class]]
                ? base::SysNSStringToUTF8((NSString*)raw_bid)
                : std::string();
        if (self_bundle && bid == base::SysNSStringToUTF8(self_bundle)) {
          continue;
        }
        if (base::StartsWith(bid, "com.assbrowser.",
                             base::CompareCase::INSENSITIVE_ASCII) ||
            bid == "app.assbrowser.Ass") {
          continue;
        }

        std::string path_utf8 = base::SysNSStringToUTF8(app_path);
        if (!seen_paths.insert(path_utf8).second) continue;
        if (!bid.empty() && !seen_bids.insert(base::ToLowerASCII(bid)).second) {
          continue;
        }

        NSString* disp = nil;
        for (NSString* key in
             @[ @"CFBundleDisplayName", @"CFBundleName" ]) {
          id v = [plist objectForKey:key];
          if ([v isKindOfClass:[NSString class]] && [(NSString*)v length] > 0) {
            disp = (NSString*)v;
            break;
          }
        }
        if (!disp) {
          disp = [item stringByDeletingPathExtension];
        }
        std::string clean_name =
            SanitizeChromeText(base::SysNSStringToUTF8(disp), 48);
        if (clean_name.empty()) continue;

        out.push_back(DiscoveredMacBrowserApp{
            std::move(bid), std::move(clean_name), std::move(path_utf8)});
      }
    }
  }
  return out;
}

}  // namespace ass_webui
