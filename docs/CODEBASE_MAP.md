# Ass Codebase Coupling & Invariant Map

Read the relevant section before editing any shared surface. Every entry lists the exact coupled files and the invariant that breaks if only one side is changed.

## 1. Theme, Polarity & Native Glass Pipeline

- **Canonical polarity cutoff**: Relative luminance `<= 0.4` is Dark (`isDark`), `> 0.4` is Light. Must match across `webui/apply.js`, `webui/color-picker.js`, `webui/theme/theme.js`, `chromium/patches/ass_sidebar/ass_sidebar_view.cc`, and `chromium/patches/wire_chromium.py`.
- **4-Role Space Tokens**:
  - `ground` (`--ground`), `ink` (`--ink`), optional `artInk` (`--art-ink`, defaults to `--ink`), optional `button` (`--btn-bg` + auto-contrasted `--btn-ink`).
  - Must flow end-to-end through: `design/tokens.css` (byte-identical to `webui/tokens.css`) -> `webui/apply.js` (including `blendPalettes` / `applyLiveBlend` / `LIVE_BLEND_PROPS`) -> `webui/color-picker.js` -> `webui/theme/theme.js` (hero mark, Start preview, AND all 24 artwork thumbnails) -> `webui/start/start.js` (`ass-theme-blend`) -> `webui/popover/popover.js` -> `webui/library/library.js` -> `ass_theme_manager.{h,cc}` -> `ass_spaces_store.{h,cc}` -> `ass_chrome_handler.cc` (`BuildChromeState` + `HandlePreviewChromeBlend`) -> `ass_pages_handler.cc` (`BuildLibrarySpacesSnapshot`).
- **Native Glass Polarity Sync (`AssModalWidget`, `AssPopoverWidget`, `AssCommandBarWidget`, `AssZoomHudWidget`, `CompactHoverOverlay`)**:
  - Transparent WebUI (`html[data-glass="1"]` and `body[data-compact-overlay="true"]`) relies on native macOS 26+ `NSGlassEffectView` (`NSGlassEffectViewStyleRegular`, with `NSVisualEffectView` fallback on macOS 13–15) via `InstallMacLiquidGlass` in `chromium/patches/ass_sidebar/ass_peek_mac.mm`.
  - Whenever `ass.theme.*` or `ass.spaces.*` or live theme preview changes polarity (or Space color for `CompactHoverOverlay`'s `tintColor`), views MUST call `InstallMacLiquidGlass` to update `appearance`/`tintColor`; `CompactHoverOverlay` MUST observe `RenderViewReady`/`DidFinishNavigation` to keep `WebContents` transparent.
- **Native ColorProvider & Focus Paint Lock**:
  - Every popup anchored to the browser (`AssModalWidget`, `AssPopoverWidget`, `AssCommandBarWidget`, `AssPeekWidget`, `CompactHoverOverlay`, `ExtensionPopup` via `ass_extension_bridge.cc`) MUST hold `parent_widget->LockPaintAsActive()` for its lifetime so `BrowserView::PaintAsActiveChanged()` does not dim/repaint the Space frame.
  - `ApplyAssPaletteToColorProvider` (`wire_chromium.py`) MUST override `kColorToolbar` and install `AssSpaceThemeSupplier` for both custom and neutral/inherit themes; `BrowserView::FrameColorsChanged()` MUST use `ass_sidebar_view_->EffectiveChromeColor()`.
- **Private Window Theme Isolation (`ass_theme_manager.cc`, `ass_pages_handler.cc`, `ass_sidebar_view.cc`)**:
  - `ResolveThemeColorsForSpace(..., is_off_the_record)` MUST check `kPrefPrivateThemeInk/Ground/ArtInk/Button` first and fall back to the fixed Private default (`#ffffff` on `#09090b`) — NEVER bleeding normal Space or global theme prefs.
  - `SidebarPalette::FromPrefsAndTheme` MUST receive `is_off_the_record`; `HandleSetTheme`/`HandleResetTheme` on OTR profiles write/clear only `kPrefPrivateTheme*` on `GetOriginalProfile()->GetPrefs()` and notify OTR listeners without mutating normal Spaces.
- **Compact Hover Overlay Parity (`ass_sidebar_view.cc`, `ass_wheel_monitor_mac.mm`, `ass_peek_mac.mm`, `webui/chrome/`)**:
  - `CompactHoverOverlay` MUST animate via macOS WindowServer `SetWindowFrameAndAlphaMac` (never `ui::Layer` transforms that desync `NativeViewHostMac`), attach all callbacks (`SetChromeBlendCallback`, `SetLibrarySwipeCallback`, `SetOpenCommandBarCallback`), expose its `NSWindow` + `WebContents` to `AssWheelMonitorMac`, guard auto-hide against `IsLeftMouseButtonPressedMac()` and `OverlayResizeHandleView::is_dragging()`, and keep `body[data-compact-overlay="true"] .sidebar { min-width: 0; width: 100%; }`.

## 2. Space Swipe & Switch 120 Hz Hot Path

- **Space-Scoped Pinned Tabs (`webui/chrome/chrome.js`, `webui/library/library.js`, `ass_spaces_store.cc`, `ass_pages_handler.cc`)**:
  - Pinned tabs (`t.pinned`) MUST be filtered strictly by `(t.spaceId || 'personal') === space.id` (never rendered globally across Spaces).
  - Each `.space-pane` owns its own `.pinned-grid` right below `.space-head` so pinned tiles slide with their Space during 120 Hz swipes with zero vertical carousel jump; `topPinned` filters to `activeSpaceId`.
  - Library Spaces columns MUST render pinned tabs in a distinct `.lib-pin-section` / `.lib-pin-grid` tile grid above `.lib-rule` (never mixed as plain rows), and `HandleLibraryCloseTab` with `unpin: true` MUST clear `SetTabPinId`, unpin (`SetTabPinned(false)`), remove from `ass.tabs.pinned`, relocate `current_idx`, and call `NotifySpacesChanged` so single-click close leaves zero ghost pins.
  - `ReorderPinnedItem` (`ass_spaces_store.cc`) MUST reorder strictly within the pin's own `spaceId` subset.
- **Trackpad wheel (`AssWheelMonitorMac::HandleWheelSample` -> `onNativeWheelPhase`)**:
  - NEVER parse `kPrefSpacesJson` or validate base64 `startArt` on wheel samples; cache `is_on_first_space_` on `AssSidebarView` and update only on pref change.
  - NEVER read layout (`offsetLeft`, `scrollWidth`, `clientWidth`) immediately after mutating `:root` CSS variables in `onNativeWheelPhase` / `stepSpaceSpring`; cache strip geometry before animation.
- **Carousel Spring (`webui/chrome/chrome.js`)**:
  - `ResizeObserver` on `.spaces-carousel` MUST check `carousel.clientWidth !== lastCarouselWidth` before calling `alignCarousel(false)` — vertical height shifts (e.g. `extBar.hidden` toggling across Profiles) must NEVER cancel `spaceSpring`.
  - Queue incoming `receiveState` snapshots in `pendingState` while `nativeSwipe.active || spaceSpring.raf`, flushing when the spring settles.
  - `AssSidebarView::RefreshPalette()` must NOT wipe `blend_chrome_color_` while a live swipe blend is active.
- **Cross-Profile Extension Sync (`SwitchBrowserToSpace` in `ass_spaces_store.cc`)**:
  - NEVER run `ExtensionRegistrar::EnableExtension` / `DisableExtension` synchronously inside `SwitchBrowserToSpace` (stalls the compositor thread mid-swipe).
  - `BuildChromeState` reads `kPrefProfileExtensionsJson` immediately in 0 ms and embeds each Space's Profile `pinnedExtensions` directly on every Space dict so each `.space-pane` owns its own `.side-ext-bar` (hidden whenever `pinnedExtensions.length === 0`, sliding 1:1 with its Space during swipes with zero delay and zero layout jump); actual `ExtensionRegistrar` enable/disable runs on a cancellable post-settle `OneShotTimer` (~220 ms), with an immediate synchronous flush if the user clicks an extension or opens `ass://extensions`.
  - Sidebar drag-to-pin, 2D FLIP pinned-grid reorder, and drag-to-unpin (`webui/chrome/chrome.js`): `resolveExternalDropTarget` MUST return `null` while dragging a pinned tile inside its own `.pinned-grid` (so `.space-pane` never intercepts and unpins it), and cross-container drags (tab UP -> pin, pin DOWN -> unpin) MUST use the fixed-position `.drag-ghost` overlay so `.tabs-scroll { overflow-y: auto }` never clips or traps the dragged item.
  - Coalesce `SwitchBrowserToSpace` pref/tab-strip notifications to a single state push; resolve Space themes/art from the already-parsed `spaces` list in `BuildChromeState` (avoid O(N) JSON re-parses); defer macOS `NSMenu` rebuild via `PostTask`.

## 3. Session Restore ("Continue Where You Left Off")

- `ass.general.startup` (`"restore"` | `"start"`) MUST stay synced to Chromium's `prefs::kRestoreOnStartup` (`SessionStartupPref::kPrefValueLast` vs `kPrefValueNewTab`) both on profile startup and inside `HandleSetSettings`.
- Tab Space ownership (`SpaceTabUserData`) is persisted in SNSS via `AddTabExtraData(..., "ass.space", space_id)` (on `TabInserted`, `SetTabSpace`, and `SessionService::BuildCommandsForTab` rebuilds) and restored in `CreateRestoredTab` (`browser_tabrestore.cc`) together with its Space's `StoragePartitionConfig` (`PartitionConfigForSpace`).
- `SessionServiceBase::BuildCommandsForBrowser` omits pinned tabs (handled by `ass.tabs.pinned`) and MUST adjust `selected_tab_index` by the count of skipped tabs before `active_index()`.

## 4. Dot Art Engine (`webui/dot-art.js`)

- Density range `5..28` (default `12`) uses a smooth monotonic curve `Math.pow(12 / d, 0.45)` with zero flat clamps.
- `STIP_CAP = 65536`; `pitchOf(w, h, full, least, areaBudget)` enforces a viewport-area floor `Math.sqrt((w * h) / areaBudget)` so NO renderer can ever exhaust `STIP_CAP` and cut horizontal bands across any screen resolution (`1600×1000`..`3840×2160`).
- Every built-in `FIELDS` renderer must honor `_activeDensityScale` and stay `<10 ms` per frame.

## 5. Form Controls (`webui/settings/`, `webui/popover/`, `webui/library/`)

- `<select class="sh-select">` MUST use `appearance: none` + wrapper `<div class="select-wrap">` + inline SVG chevron `.select-chev` (never native Blink arrow flush against border-box, never `background: url(...)` which Liquid Glass overrides).
- Font family `<select>` lists MUST include macOS Chromium defaults (`Times`, `Helvetica`, `Courier`, `Menlo`) and `settings.js` must dynamically append unknown pref values so no dropdown ever renders blank.
