// ass — Native Chromium 158 <-> Rust MCP Agent Bridge (C++ Header)
//
// Copied to `chrome/browser/ass_agent/ass_agent_bridge.h` by
// `chromium/patches/apply.sh`. Connects `AssAgentService` to Chromium's
// `TabStripModel` and `BrowserNavigator`.

#ifndef CHROME_BROWSER_ASS_AGENT_ASS_AGENT_BRIDGE_H_
#define CHROME_BROWSER_ASS_AGENT_ASS_AGENT_BRIDGE_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"

class BrowserWindowInterface;

namespace ass_agent {

struct TabSnapshot {
  uint32_t id = 0;
  std::string address;
  std::string title;
  std::string space;
  bool loading = false;
  bool seen_on_screen = false;
};

// Implemented on Chromium UI thread (`content::BrowserThread::UI`):
// - `OpenTab`: adds a background WebContents via `Navigate(&params)` tagged with `agent_id`.
// - `NavigateTab` / `ListTabs` / `CloseTab`: scoped tab operations.
// - `TakeOverTab`: clears agent tag on tab so human regains exclusive ownership.
class ChromiumAgentBridge {
 public:
  explicit ChromiumAgentBridge(BrowserWindowInterface* browser);
  ~ChromiumAgentBridge();

  uint32_t OpenTab(uint64_t agent_id,
                   const std::string& url,
                   const std::string& requested_space = std::string(),
                   std::string* opened_space_out = nullptr,
                   std::string* error_out = nullptr);
  bool NavigateTab(uint64_t agent_id, uint32_t tab_id, const std::string& url);
  std::vector<TabSnapshot> ListTabs(uint64_t agent_id) const;
  bool CloseTab(uint64_t agent_id, uint32_t tab_id);
  void TakeOverTab(uint32_t tab_id);

 private:
  raw_ptr<BrowserWindowInterface> browser_;
};

}  // namespace ass_agent

#endif  // CHROME_BROWSER_ASS_AGENT_ASS_AGENT_BRIDGE_H_
