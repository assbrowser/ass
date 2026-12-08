cask "ass" do
  arch arm: "arm64"

  version "0.1.0"
  sha256 "2e85f8013d19d38c8454faaca60072c73b54411f7afcb9c776be45640e2a75c2"

  url "https://updates.assbrowser.com/v#{version}/Ass-#{version}-#{arch}.dmg",
      verified: "updates.assbrowser.com/"
  name "ass"
  desc "Fast, private macOS browser built on Chromium and Rust for humans and AI agents"
  homepage "https://assbrowser.com/"

  livecheck do
    url "https://updates.assbrowser.com/manifest.json"
    strategy :json do |json|
      json.dig("payload", "app_version") || json["app_version"]
    end
  end

  depends_on macos: ">= :sonoma"

  app "ass.app"
  binary "#{appdir}/ass.app/Contents/Helpers/ass", target: "ass"

  zap trash: [
    "~/Library/Application Support/Ass",
    "~/Library/Caches/Ass",
    "~/Library/Preferences/dev.ass.browser.plist",
    "~/Library/Saved Application State/dev.ass.browser.savedState",
  ]
end
