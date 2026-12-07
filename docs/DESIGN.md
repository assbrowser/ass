# Ass Design System

How Ass looks, sounds, and moves, and why. Read this before building or reviewing any browser chrome, WebUI page, or native sheet.

Canonical tokens live in `design/tokens.css` (byte-identical to `webui/tokens.css` and checked by `scripts/check-webui-tokens.py`). Shipped WebUI pages sit under `webui/` (`chrome/`, `start/`, `theme/`, `settings/`, `library/`, `cmdk/`, `popover/`, `about/`, `agents/`, `welcome/`, `extensions/`, `history/`, `downloads/`).

## 1. Core principles

Ass starts monochrome (`#000000` on `#ffffff` in Light mode, `#ffffff` on `#000000` in Dark mode). Marks, icons, and scenes have to read clearly in 1-bit before any Space color enters. Two stored Space colors (`--ink` and `--ground`) compute every surface, border, hover state, pill, muted string, and shadow. Never hard-code hex, `rgb()`, or `oklch()` values in a component stylesheet.

We ship zero remote assets: no external fonts, scripts, CDNs, or images live in browser chrome or WebUI. Standard browser behavior (AppKit menus, pointer scroll, keyboard shortcuts) follows macOS conventions while the chrome keeps its own visual system. Spend visual weight in one spot per screen, cut competing buttons and magic pixel values, and inspect actual 2x Light and Dark screenshots before calling a change done.

## 2. Brand voice and microcopy

Every label, button, and error follows these rules. Write **Ass** capitalized in prose, page titles, sentences, and UI copy (`Welcome to Ass`, `About Ass`, `Ass is not your default browser`). Keep lowercase `ass` strictly for CLI commands (`ass mcp`), paths, and `ass://` URLs.

Name controls for what the user does rather than internal schema keys (`Clear browsing history`, `Show in Finder`, `Save most memory`). Keep macOS verbs consistent: use **Show in Finder** everywhere (never `Reveal in Finder`), plus **Tabs on top**, **Vertical sidebar**, **Copy link**, and **Settings**. Buttons name their outcome (`Save changes`, `Create Space`, `Open Agent Space`) rather than `Submit` or `OK`, and toasts repeat the same verb (`Remove` turns into `Removed`).

Keep sentence case everywhere and avoid `text-transform: uppercase` or wide tracking on eyebrows, headers, or badges. Enforce these microcopy bans across every surface:
- Skip `->` or right-arrow glyphs appended to buttons or links (`Configure Spaces`, never `Configure Spaces ->`).
- Skip spaced em-dashes in UI chrome labels or headings, and join two essential metadata tokens with a middle dot (` · `).
- Skip ASCII `...`, use the typographic ellipsis `…` solely on controls that open a confirmation or picker (`Clear history…`), and omit trailing ellipses in search inputs (`Search history`, `Find in Settings`).
- Skip decorative sequence numbers (`01 / 04`, `01`, `02`, `03`) on unordered lists, and print `Unavailable` or `Loading` instead of placeholder dashes.
- Write error and empty states that never blame the user or dump raw stacks, stating what happened and giving one recovery button.

## 3. Token architecture (`design/tokens.css`)

### Color, contrast, and native glass

Each Space keeps two colors (`--ink`, `--ground`) plus `--radius` (`10px` default). Every UI surface computes from them:
- `--chrome`: `color-mix(in srgb, var(--ink) 5%, var(--ground))` (light) / `var(--ground)` (dark)
- `--page`: `var(--ground)` (light) / `color-mix(in srgb, var(--ink) 6%, var(--ground))` (dark)
- `--raised`: `var(--ground)` (light) / `color-mix(in srgb, var(--ink) 11%, var(--ground))` (dark)
- `--hover`: `color-mix(in srgb, var(--ink) 6%, transparent)`
- `--active`: `color-mix(in srgb, var(--ink) 10%, transparent)`
- `--line`: `color-mix(in srgb, var(--ink) 12%, transparent)`
- `--muted`: `color-mix(in srgb, var(--ink) var(--muted-share, 60%), var(--ground))`
- `--tint`: `color-mix(in srgb, var(--ink) 18%, transparent)`

Theme setup rejects custom ink/ground pairs below a `7.5:1` WCAG relative-luminance contrast ratio and shows the live ratio, keeping `--muted` text at `>= 4.5:1` across `--chrome` and `--raised`. Polarity flips at luminance `<= 0.4`.

Adaptive neutral surfaces (`data-surface="neutral"`) keep modals, popovers, the Command Bar, Settings, and utility sheets in Light alabaster (`#0a0a0a` on `#fbfaf7` or `#ffffff`) or Dark obsidian (`#ffffff` on `#121212` or `#1b1b1d`) without inheriting Space tint hues. Native Views (`SidebarPalette::Neutral`) match those exact hex colors (`#f3f1ec` light chrome, `#18181a` dark chrome). Private windows isolate onto `#ffffff` on `#09090b`.

Floating panels (`data-glass="1"` and `body[data-compact-overlay="true"]`) layer translucent `--glass-surface`, `--glass-field`, and `--glass-rim` values over native macOS 26+ `NSGlassEffectView` (`NSGlassEffectViewStyleRegular`, with `effectIsInteractive = NO` on macOS 27+), falling back to `NSVisualEffectView` (`HUDWindow` dark or `Popover` light) on macOS 13 through 15. Both honor `prefers-reduced-transparency: reduce` and `prefers-contrast: more`. Raster screenshots and previews take an inset `1px` neutral outline (`--img-outline`, `oklch(0 0 0 / 0.1)` light, `oklch(1 0 0 / 0.1)` dark, `outline-offset: -1px`).

### Monochrome hierarchy and button discipline

Place only one primary solid action (`.btn-primary` / `.sh-btn.solid`, `--ink` fill on `--ground`) per view or card. Secondary buttons take `.btn-secondary` (`--raised` + `--elev` shadow with zero solid borders), and tertiary actions take `.btn-quiet` (`--hover` on pointer hover). Active toggle chips use `--active` with a `1px` `--ink` ring (`inset 0 0 0 1.5px var(--ink)`) or a pill switch rather than heavy solid CTA blocks. High-impact destructive actions (`Stop All`, `Clear`, `Uninstall`) sit in hairline or quiet styling at rest and escalate via Hold-to-Confirm (`1.5s–2s` linear fill) or the 500 ms anti-clickjacking Confirmation Card.

### Eight-point spacing grid (`--space-*`)

All paddings, gaps, and margins snap to the 4/8-point grid:

| Token | Value | Primary Usage |
| --- | --- | --- |
| `--space-half` | `2px` | Inner inset inside segmented tracks and compact keycaps |
| `--space-1` | `4px` | Icon-to-label nudge, micro badge padding, stacked list gap |
| `--space-2` | `8px` | Button gap, inline control gap, compact row padding |
| `--space-3` | `12px` | Card internal gap, input horizontal padding, form field spacing |
| `--space-4` | `16px` | Standard card padding, panel gutter, section sub-gap |
| `--space-5` | `20px` | Modal sheet padding, popover horizontal margin |
| `--space-6` | `24px` | Major section spacing, stage padding |
| `--space-8` | `32px` | Page header separation, two-column split gap |
| `--space-10` | `40px` | Desktop control hit-target height, vertical page rhythm |
| `--space-12` | `48px` | Hero and onboarding stage padding |

Keep interactive desktop hit targets `>= 40x40px` (`44x44px` for standalone primary triggers). Smaller `24px` or `28px` icon buttons extend their invisible hit area via `::after { inset: -6px; }` without overlapping neighbors. Cap body paragraphs and descriptions at `max-width: 65ch`.

### Five-step type scale (`--text-*`)

Every visible string uses one of five sizes from `--font-ui` (`system-ui, -apple-system, ...`) and `--font-mono` (`ui-monospace, "SF Mono", ...`). We forbid intermediate sizes (`10.5px`, `11.5px`, `12.5px`, `13.5px`, `14.5px`).

| Token | Size | Line Height | Tracking | Weight | Role |
| --- | --- | --- | --- | --- | --- |
| `--text-xs` | `11px` | `1.35` (`15px`) | `+0.01em` | `400–500` | Captions, shortcut `<kbd>`, timestamps, compact chrome status |
| `--text-sm` | `12px` | `1.4` (`17px`) | `0` | `400–600` | Helper descriptions, sidebar tab labels, segmented tabs, secondary buttons |
| `--text-base` | `14px` | `1.5` (`21px`) | `0` | `400–600` | Primary body copy, settings titles, form inputs, primary buttons |
| `--text-lg` | `18px` | `1.25` (`22.5px`) | `-0.015em` | `600` | Modal/sheet titles, section headers |
| `--text-xl` | `28px` | `1.1` (`31px`) | `-0.025em` | `650` | Hero titles (Welcome, About, New Tab clock/display) |

Set `-webkit-font-smoothing: antialiased; -moz-osx-font-smoothing: grayscale;` once on `html`. Use `text-wrap: balance` on headings (`<= 6` lines) and `text-wrap: pretty` on short descriptions. Apply `font-variant-numeric: tabular-nums` (`class="num"`) to counters, RAM readouts, download sizes, contrast ratios, clocks, and timestamps, formatting numbers, plurals, relative dates (`<= 7` days), and middle-truncated filenames through `Intl` APIs.

### Elevation, concentric radii, and surface restraint

When a rounded element sits inside a rounded container within `24px` padding, compute `innerRadius = max(outerRadius - padding, 4px)` (and `inner_r = max(1, r - 1)` on native `NativeViewHost::SetNativeViewCornerRadii`). Cards, popovers, and elevated sheets separate using layered transparent shadows (`--elev`, `--pop`). Reserve `1px solid var(--line)` strictly for list dividers, structural panel edges, and inputs. Avoid stacking three or more nested rounded borders inside one container, and apply gradient edge masks to scrollable popover/sidebar lists instead of hard sticky clip bars.

## 4. Graphics, dot art, iconography, and logos

`webui/dot-art.js` draws dot art on `<canvas>` in honeycomb (default), matrix, or spiral grids using round or square dots (`density` range `5..28`, `STIP_CAP = 65536` with area-scaled `pitchOf`). Dot area tracks surface lighting like an inflated relief while shrinking edge dots proportionally so outlines don't stair-step. On the Start page, light follows the pointer softly, rests completely 8 seconds after the last move (`0` idle frames), orbits once while loading, and counter-rotates with two highlights when an agent runs. Under `prefers-reduced-motion: reduce`, dot art stays static. Constellation scenes render purely from dots without astrolabe rings or compass graphics.

The turned mark uses a `1.18` width-to-height ratio: one superellipse bowl (exponent `2.5`) above two lobes (exponent `2.4`) meeting at `60%` height from the top, with a centered bottom cleft (`15%` height at `>= 32px` filled or `> 13` dots across, `19%` at `11` dots across, and up to `30%` or `>= 3.5px` at tiny sizes). Icons `>= 96px` (`>= 80px` mark width) render in round honeycomb dots (`11` across). Icons under `96px` and all tab/address bar marks draw solid filled paths. Site favicons replace the mark when loaded, and active agent tabs always show a browser-drawn `Agent` pill next to the title.

Active focus and live agent surfaces use two focused Libraries.dev (MIT) ports: `webui/border-beam.css` (colorful prismatic perimeter beam via `--beam-*` spectral tokens in `tokens.css`, reserved strictly for focused Start search, open Command Bar, active agent tabs, and the click-through agent viewport border) and `webui/thinking-orb.js` (monochrome 2D-canvas dotted orb with nine tuned agent states across agent pills, the Whisper Bar, approval cards, and the live agent viewport HUD). Both honor `prefers-reduced-motion: reduce` and pause when hidden.

`design/app-icon/build.sh` compiles `design/app-icon/icon.html` deterministically into `resources/mac/Ass.icns` (`1024px` canvas, `824px` squircle plate, radius `185.4`, mark `84%` width, solid marks at `16..128px` and dots at `256px+`).

Icons match adjacent text weight: `1.5px` stroke next to regular (`400`) copy on `16–24px` grids, `2px` next to semibold (`600`) labels or standalone triggers, with zero mixed fractional stroke weights on one screen. Drive hover, active, and disabled states through `currentColor` and `opacity` on one SVG. Trim `2px` padding on the icon side of icon+text buttons, mirror directional glyphs under `[dir="rtl"]`, skip four-point AI sparkles everywhere, and bundle sanitized third-party SVG logos locally in `webui/icons/` with explicit `width` and `height`.

## 5. Component anatomy and containment

Buttons ship in `sm` (`28px`), `md` (`32px`), and `lg` (`40px`) heights with `12px` or `16px` horizontal padding, `scale(0.96)` tactile press (`120ms --ease-out`), and fixed `inline-grid` width reservation when labels swap (`Copy` to `Copied`). Switches are `36x20px` tracks (`14px` thumb, `3px` inset) gliding `translateX(16px)` in `180ms --ease-spring`. Segmented controls slide a `--raised` thumb over a `2px` inset track with `transform: translateX()`, never animating `width`.

Inputs (`32px` or `40px`, `--chrome` + `1px solid var(--line)`) focus via `inset 0 0 0 1.5px var(--ink)` plus `0 0 0 3px var(--hover)`. Custom `<select class="sh-select">` controls use `appearance: none` inside `<div class="select-wrap">` with an inline SVG chevron rather than native Blink arrows or CSS `url()` backgrounds. Popovers scale from trigger origin (`scale(0.95) -> 1`, `150ms --ease-out`), while centered modals enter `scale(0.96) -> 1` in `200ms --ease-out`. Sidebar Question and Approval Cards lock answers at `35%` opacity for `>= 500ms` until pointer or keyboard arrival after that window. Toasts float fixed at bottom center (`400ms ease`, pausing timers when hidden).

Empty views sit right on the parent surface with one `24px` line icon, one plain explanatory sentence, and one action button. Async lists (`Saved Passwords`, `History`, `Downloads`) show row-height-matched skeletons only past `300ms`. For worst-case strings, set `min-width: 0` on grid/flex text tracks, `flex-shrink: 0` on icons and actions, `overflow-wrap: anywhere` on URLs and tokens, top-aligned avatars when titles wrap, and `textContent` escaping under `trusted-types 'none'`.

## 6. Motion rules and physics

| Interaction Frequency | Rule | Browser Examples |
| --- | --- | --- |
| `100+ / day` or keyboard | `0ms`, no animation | Command Bar (`Cmd+K`), keyboard shortcuts, tab switch, focus rings, layout swaps |
| `10s / day` | `<= 150ms` opacity/bg only (`@media (hover: hover) and (pointer: fine)`) | Tab/row hovers, inline icon buttons, dropdown highlights |
| Occasional | GPU `transform`/`opacity` under `300ms` (sheets up to `500ms`, toasts `400ms`) | Popovers (`150ms`), modals (`200ms`), drawers (`280–500ms`), permission accordions (`200ms`) |
| Rare / first-time | Short reveal budget (`prefers-reduced-motion` safe) | Welcome onboarding, empty-state reveal, Start light tracking |

Canonical curves: `--ease-out: cubic-bezier(0.23, 1, 0.32, 1)` (`120ms`/`180ms` enter, `140ms` exit, never `ease-in` on UI), `--ease-in-out: cubic-bezier(0.77, 0, 0.175, 1)` (`280ms`), `--ease-drawer: cubic-bezier(0.32, 0.72, 0, 1)`, `--swap: cubic-bezier(0.2, 0, 0, 1)`, and `--ease-spring: cubic-bezier(0.22, 1, 0.36, 1)`. Animate strictly `transform`, `opacity`, and sparingly `filter` or `clip-path`, never `transition: all` or layout properties (`width`, `height`, `padding`, `margin`, `top`, `left`), and never start from `scale(0)`.

Use CSS transitions or `@starting-style` for interruptible toggles, keep exits shorter than enters (`140ms` vs `180–200ms`), and never stack container entrances with child staggers. Drive drag-to-reorder straight through `transform` with FLIP settlement and momentum projection, and pause CSS color transitions via `.is-blending` during 120 Hz OKLab Space swipes. Under `prefers-reduced-motion: reduce`, keep gentle `150–200ms` opacity transitions while removing movement, springs, and loops.

## 7. Shipped surface specs

- **Address field:** Shows `Search or enter address` only while editing. Empty Start tabs show the turned mark alone (`about:blank` shows muted `about:blank`), and newly entered hosts hold until first commit.
- **Find in page (`Cmd+F`):** Opens right below the address row inside the sidebar without covering page text, keeps query per tab, clears stale counts on edits, shows `Loading` mid-navigation, and holds its slot on close while the pointer rests below it.
- **Sidebar downloads:** Appears at the sidebar foot only when active or recent items exist (`<= 1/3` sidebar height), newest first, middle-truncated filenames, `Show in Finder` when finished, and pointer-hold stability so clearing items doesn't jump rows under the cursor.
- **Spatial chrome and dormant pins:** One horizontal swipe maps to at most one Space switch with momentum cooldown. Swiping past Space 0 opens Full-Browser Library (`?full=1`) clearing the top-left `38px` traffic lights. Dormant pins (`tabIndex: -1`) keep zero background renderer memory until clicked. Native floating overlays (`AssModalWidget`, `AssPopoverWidget`, `AssCommandBarWidget`, `AssPeekWidget`, `CompactHoverOverlay`) match corner radii concentrically. `CompactHoverOverlay` leaves `26px` horizontal and `34px` bottom gutter so shadows decay inside the 10 px viewport corner radius.

## 8. Pre-ship 12-point craft check

Before shipping any UI change: verify one primary solid CTA per view, generous 8-pt whitespace, exact `--space-*` alignment, strictly `--text-xs` through `--text-xl` sizing, pure `--ink`/`--ground` derivations (`>= 7.5:1` theme, `>= 4.5:1` text), `-2px` icon-side optical button padding, actionable empty states, `>= 300ms` row-matched skeletons, `scale(0.96)` tactile feedback gated behind `(hover: hover)`, clear CTA/secondary/chip hierarchy, zero animation on 100+/day keyboard actions, and pass `python3 -I -B scripts/check-webui-tokens.py` plus direct 2x Light and Dark screenshot inspection.

## 9. Rejected directions (do not revive)

- **2026-11-23:** Early donkey mark, monospace `ass://` wordmark, and lilac rounded palette.
- **2026-11-23:** Dotted sphere mark, dots inside marks `< 96px` (blurs), 45-degree diagonal dot grid (reads as heart), seam line down from cleft, blended-circle outline, and random dot glyphs as tab icons.
- **2026-12-06:** Left-edge highlight strokes (`border-left`, `box-shadow: inset 2px 0 0`, or vertical accent rails) on rounded rows, tabs, or cards. Use full-surface `--active` fills instead.
