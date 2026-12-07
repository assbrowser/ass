// Copyright 2026 Ass Browser Authors. Use of this source code is governed by a
// BSD-3-Clause license that can be found in the LICENSE file.

#import "chrome/browser/ass_webui/ass_menu_mac.h"

#import <AppKit/AppKit.h>
#import <LocalAuthentication/LocalAuthentication.h>

#include <utility>

#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/strings/sys_string_conversions.h"
#include "base/task/sequenced_task_runner.h"

namespace ass_webui {
namespace {

base::DictValue SnapshotMenuItem(NSMenuItem* item, NSWindow* fallback_window) {
  base::DictValue dict;
  dict.Set("title", item.title ? base::SysNSStringToUTF8(item.title) : "");
  dict.Set("tag", static_cast<int>(item.tag));
  dict.Set("hidden", static_cast<bool>(item.isHidden));
  BOOL enabled = item.isEnabled;
  if (!item.hasSubmenu && !enabled && !item.target && fallback_window &&
      [NSApp keyWindow] != fallback_window &&
      item.action == @selector(commandDispatch:) &&
      [fallback_window respondsToSelector:@selector(validateUserInterfaceItem:)]) {
    enabled = [fallback_window validateUserInterfaceItem:item];
  }
  dict.Set("enabled", static_cast<bool>(enabled));
  dict.Set("checked", item.state == NSControlStateValueOn);
  dict.Set("isSeparator", static_cast<bool>(item.isSeparatorItem));
  dict.Set("keyEquivalent",
           item.keyEquivalent ? base::SysNSStringToUTF8(item.keyEquivalent)
                              : "");
  if (item.hasSubmenu && item.submenu) {
    [item.submenu update];
    base::ListValue children;
    for (NSMenuItem* sub in item.submenu.itemArray) {
      children.Append(SnapshotMenuItem(sub, fallback_window));
    }
    dict.Set("submenu", std::move(children));
  }
  return dict;
}

}  // namespace

base::ListValue SnapshotMacMainMenu(gfx::NativeWindow fallback_window) {
  base::ListValue out;
  @autoreleasepool {
    NSMenu* main_menu = [NSApp mainMenu];
    if (!main_menu) {
      return out;
    }
    NSWindow* ns_win = fallback_window.GetNativeNSWindow();
    for (NSMenuItem* item in main_menu.itemArray) {
      out.Append(SnapshotMenuItem(item, ns_win));
    }
  }
  return out;
}

void RequestMacOsPasswordAuth(std::string reason,
                              base::OnceCallback<void(bool)> callback) {
  scoped_refptr<base::SequencedTaskRunner> caller_runner =
      base::SequencedTaskRunner::GetCurrentDefault();
  @autoreleasepool {
    LAContext* ctx = [[LAContext alloc] init];
    NSError* can_err = nil;
    if (![ctx canEvaluatePolicy:LAPolicyDeviceOwnerAuthentication
                          error:&can_err]) {
      caller_runner->PostTask(FROM_HERE,
                              base::BindOnce(std::move(callback), false));
      return;
    }
    __block base::OnceCallback<void(bool)> block_cb = std::move(callback);
    NSString* ns_reason =
        base::SysUTF8ToNSString(reason.empty() ? "reveal saved password" : reason);
    [ctx evaluatePolicy:LAPolicyDeviceOwnerAuthentication
        localizedReason:ns_reason
                  reply:^(BOOL success, NSError* _Nullable error) {
                    const bool ok = (success == YES && error == nil);
                    caller_runner->PostTask(
                        FROM_HERE,
                        base::BindOnce(std::move(block_cb), ok));
                  }];
  }
}

}  // namespace ass_webui
