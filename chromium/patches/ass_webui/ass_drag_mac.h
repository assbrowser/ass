#ifndef CHROME_BROWSER_ASS_WEBUI_ASS_DRAG_MAC_H_
#define CHROME_BROWSER_ASS_WEBUI_ASS_DRAG_MAC_H_

#include <string>

#include "base/files/file_path.h"
#include "base/functional/callback.h"

namespace content {
class WebContents;
}

namespace ass_webui {

// Starts a native macOS NSDraggingSession for a completed downloaded file so it
// can be dragged directly from the sidebar or downloads UI to Finder, Desktop,
// Mail, or other apps. Invokes |on_finished(accepted)| on the UI thread when
// the drag session ends (false if cancelled or unable to start).
void StartNativeDownloadDrag(
    content::WebContents* web_contents,
    const base::FilePath& file_path,
    const std::string& display_name,
    base::OnceCallback<void(bool accepted)> on_finished);

}  // namespace ass_webui

#endif  // CHROME_BROWSER_ASS_WEBUI_ASS_DRAG_MAC_H_
