# Pellic Architecture & Contracts

## 1. Design Goals

- **Fast capture → gallery → quick-edit workflow**, simple, modern, and ultra-lightweight.
- **Idle Resident RAM < 10 MB** (average Working Set and Private Working Set while idle in tray).
- **Hardware portability**: Standard x64 MSVC build (no AVX2/vendor-specific CPU requirements); pure Win32 + on-demand GDI+ / 32bpp DIB + DWM (no Direct3D / Vulkan / OpenGL / WebView2 / GPU UMD loading). Works identically on Ryzen/Intel CPUs and GeForce/Radeon/Intel GPUs.
- **Modern Windows 11 UI**: Dark neutral palette, crisp antialiasing, rounded corners (`DWMWA_WINDOW_CORNER_PREFERENCE`), Per-Monitor DPI v2 aware, minimal text (let layout, icons, and actions speak).

## 2. Memory Lifecycle (Idle < 10 MB Strategy)

When Pellic is idle in the system tray:
1. Only the hidden message-only/coordinator HWND, tray icon (`Shell_NotifyIconW`), single-instance mutex, and low-level keyboard hook (`WH_KEYBOARD_LL`) exist.
2. **No UI windows exist**: `CaptureOverlay`, `GalleryWindow`, and `EditorWindow` destroy their HWNDs and release all `HBITMAP` / pixel buffers / cached thumbnails as soon as they close or auto-hide. The gallery's thumbnail worker thread is joined at the same point, so no decoder thread survives a hide.
3. **On-demand GDI+**: `GdiplusScope` reference-counts GDI+ initialization. When the last active consumer (`CaptureOverlay`, `GalleryWindow`, `EditorWindow`, or image save/load) releases its scope, `GdiplusShutdown` runs. Thumbnails decode through WIC (`windowscodecs`), which decodes at a reduced JPEG DCT scale and never loads GPU/DirectX drivers.
4. **Idle trim**: After transitioning back to idle (all windows closed and GDI+ shut down), call `TrimIdleMemory()` (`SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1)` plus heap compaction via `HeapCompact(GetProcessHeap(), 0)`).

## 3. Core Flows

### 3.1 Capture Flow (`PrintScreen`)
1. `WH_KEYBOARD_LL` intercepts un-modified `VK_SNAPSHOT` key-down (consumes the key so the built-in Windows capture does not take it) and posts `WM_APP_START_CAPTURE` to the coordinator window.
2. Immediately on capture start (before showing any overlay):
   - Snapshot the entire virtual desktop (`SM_XVIRTUALSCREEN`, `SM_YVIRTUALSCREEN`, `SM_CXVIRTUALSCREEN`, `SM_CYVIRTUALSCREEN`) into an `ImageBuffer` (32bpp top-down BGRA DIB) using `BitBlt(..., SRCCOPY | CAPTUREBLT)`.
   - Snapshot all visible top-level windows in Z-order via `CaptureWindowRects()` using `DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS)` while excluding cloaked (`DWMWA_CLOAKED`), invisible, minimized, empty, and Pellic's own windows.
3. Show `CaptureOverlay` spanning the full virtual desktop (`WS_EX_TOPMOST | WS_EX_TOOLWINDOW`, borderless) displaying the frozen screenshot so the underlying desktop cannot move or react during selection.
4. Selection interaction:
   - Hover (before drag): highlight the innermost large region element containing the cursor (see 3.1.1; over a browser's tabs/toolbar that is the whole window, over the page the content area), or the window itself while no element is known (bright inside, dimmed outside, accent border, concise `W × H` size pill). Single click captures the highlighted rectangle immediately. Mouse wheel up/down steps to the parent / back to the child element — down through small regions and individual controls (never the default) — ending at the whole display above the window (with the small-elements setting off, wheel-down stops at the large regions just below the default); once wheeled, the chosen size sticks as a target — across captures and restarts — and later hover points pick the closest-sized level containing the cursor. Hovering a taskbar on any display highlights that taskbar alone.
   - Drag (move >= 4px): free-form rectangular selection with live `W × H` pill and corner magnifier loupe. Release captures the rectangle.
   - `Enter` / `Space`: capture the monitor under the cursor.
   - `Esc` / Right-click: cancel capture cleanly. The overlay is shown from the hook flow and is not always the foreground window, so while it is active the tray's `WH_KEYBOARD_LL` hook swallows `VK_ESCAPE` (down and up) and posts the cancel to the overlay; the overlay also tries harder to activate itself (`AttachThreadInput` + `SetForegroundWindow`) when shown. Right-click not while dragging cancels the same way.
5. On capture completion:
   - Crop `ImageBuffer` to the selected rect (clamped to virtual desktop bounds).
   - Destroy `CaptureOverlay` and free the full-screen `ImageBuffer` immediately.
   - Save to `%USERPROFILE%\Pictures\Pellic\Pellic_YYYYMMDD_HHMMSS.jpg` as JPEG (quality 92) by default, or as lossless PNG (`.png`) when the `image_format=png` setting is on (collision-safe `_01`, `_02` suffix; the extension always matches the format in `settings.ini`).
   - Copy cropped image to clipboard as `CF_DIB` (standard 24bpp or 32bpp `BI_RGB` DIB compatible with browsers, Discord, Slack, Office, Paint).
   - Show / refresh `GalleryWindow` docked at the bottom-right work area of the active/primary monitor with auto-hide timer (default 7 seconds, paused while hovering, focused, dragging, or pinned).

#### 3.1.1 Element snapping (`src/core/element_snap.*`, `src/core/element_probe.*`)
- **Source**: UI Automation. It returns bounding rectangles for single-HWND apps (Chrome, Edge, Electron, WPF) where Win32 child windows do not exist, and has proxies for classic controls. `QueryWin32ChildChain` (`ChildWindowFromPointEx`) is the fallback when UI Automation is unavailable or yields nothing.
- **Overlay exclusion**: `ElementFromPoint` would return the topmost overlay, so the probe starts at the top-level HWND already chosen from the frozen window list (never a Pellic window) with `ElementFromHandle`. First it tries the cheap path — `ElementFromPointBuildCache` for the innermost element at the point plus a parent walk (`GetParentElementBuildCache`, cached `BoundingRectangle`/`IsOffscreen`/`ControlType`/`NativeWindowHandle`) up to the target window, one cross-process call per level — which succeeds only when the walk reaches the target window (runtime-id / window-handle match). While the overlay covers the point the walk reaches the overlay window instead and fails fast. Next is a z-order-independent MSAA hit test anchored on the target: `AccessibleObjectFromWindow` on the deepest Win32 child of the target under the point (`ChildWindowFromPointEx`/`RealChildWindowFromPoint` descent inside the target only), then on the target itself, with recursive `accHitTest`. The hit is converted with `ElementFromIAccessibleBuildCache` (childId included, so simple elements convert too) and walked to the target window as above; when a provider refuses conversion (generic OLEACC objects of classic Win32 and XAML-island windows), the hit's MSAA parent chain (`accParent`/`accLocation`/`accRole`, roles mapped to `ElementKind`) is used instead — the tray-side builder clips the above-window levels away. A chain ending in a control is accepted directly; a region-ending MSAA chain is compared with the scoped descent below, and the descent wins when it reached a strictly smaller leaf. The descent remains the last fallback. Measured under a foreign topmost covering window: Win32 dialog button via the MSAA parent chain (~7 ms warm), Explorer nav-pane tree items via converted MSAA hits (the descent alone stopped at the tree), Edge page button reached once Chromium's lazy accessibility tree materialized (MSAA hit queries help trigger it; cold queries return Document/Group levels). `oleacc.dll` is delay-loaded (`/DELAYLOAD`, delay-imports only) and called only in the helper, so the tray never maps it for the probe (idle and gallery phases stay clean in the bench module audit); the editor's pre-existing text-input framework maps `oleacc.dll` in the tray when the editor opens (`textinputframework.dll`/`TextShaping.dll`/`Oleacc.dll` appear together then, before this change too), which is why the bench forbids `UIAutomationCore.dll` but not `oleacc.dll`. The descent follows every `FindAllBuildCache(TreeScope_Children)` child containing the point (at most 3 per level, 80 calls); the deepest chain wins, offscreen/empty ones are skipped; depth <= 40 and a 1200 ms whole-query budget (under the tray's 1500 ms reply timeout; one cross-process cache build alone can take ~650 ms for plain Win32 windows, so a shorter budget would stop the descent before level 2 and no smaller ancestor would be sent) bound each query; connection/transaction timeouts are 150/300 ms (`IUIAutomation6`).
- **Threading**: `ElementProbe` owns one worker thread with its own MTA apartment. `Request` is latest-wins; results come back as a private message to the overlay (`WM_APP + 50`) and are discarded when the cursor has left the answer. While a query is pending the overlay shows the innermost known rectangle that still contains the cursor, at worst the window rectangle, so hover never waits on UI Automation; with a snapshot from the last answer for this window it instead resolves the point against that snapshot first (see Snapshot below). A new query is issued when the cursor moved >= 3 px.
- **Chain**: `BuildElementChainLevels` (pure; `BuildElementChain` is its rectangle-only view) clips each raw rectangle to the previous kept one (so to the window and the virtual screen) and drops empty, degenerate (under `kMinSnappableSidePx` = 4 px on a side after clipping), parent-equal, near-duplicate (every edge within 8 DIP of the kept parent, DPI-scaled) and unknown-kind rectangles, and keeps at most three *large region* levels below the window (both sides >= `kMinElementSizeDip` = 120 DIP, scaled by the DPI of the monitor the window is on through `MinElementSizePx`): excess large regions are skipped while deeper elements are still kept, up to twelve kept levels below the window in total. Each kept level is an `ElementLevel` (rect, kind, `mayBeDefault`): the window and large region elements (Window, Pane, Document, Group, List, Tree, DataGrid, Table, Custom) may be the default; individual controls of every other kind (Button, Edit, ComboBox, ListItem, TabItem, Text, ToolBar, …; `Other` is the catch-all) are kept in the chain as wheel-down-only levels and never may be the default nor count toward the large-region cap, however large they are. Small region elements below the minimum size likewise stay wheel-only. With `snap_small_elements=0` (the settings-window toggle) the builder instead applies the pre-small-elements cut-off (before 8cef067 / cae144f): region kinds only, both sides at least the minimum size, at most three levels below the window, so wheel-down ends at the innermost large region; the default highlight is the same rectangle in both modes, snapshot chains are filtered the same way, and probe/snapshot collection is unchanged (the tray filters). The helper maps the full UIA control type to `ElementKind` per rectangle (wire format carries it; the tray never loads UIA); Win32 child-window fallback rects count as Pane. A browser's content area (91% of the window height) is far outside the 8 DIP near-duplicate band and stays. `DefaultLevelsUp` picks the default highlight: the innermost large region containing the cursor, or the whole window when none does (cursor over the tabs/toolbar/bookmarks bar, or over a small region or a control only) — so over page text the content area is highlighted even when the leaf region is small, and wheel-down then reaches that small region and any control below it. `StepLevelsUp` (wheel up = parent, down = child) walks the chain (window plus the regions and controls below them). UI Automation returns physical pixels, equal to virtual-screen coordinates in this per-monitor-v2 process, including monitors with a negative origin. `WithDisplayLevel` puts the monitor rect containing the cursor (clipped to the virtual screen) above the window as the outermost wheel level — skipped when it equals the window (maximized/fullscreen) — and the overlay applies it on the probe path, the Win32 fallback path and the no-probe path alike; taskbars get it too (a taskbar has no inner regions). The default highlight never changes: innermost large region containing the cursor, else the window; small regions and the display are reached only by the wheel. Over the desktop (no window) the highlight stays the whole display.
- **Sticky wheel size** (`StickySizeTarget` in `element_snap.*`, pure): wheeling to a level that is not the default at the cursor (`UpdateStickyTargetAfterWheel`) remembers that rectangle's size; at every later hover point and on every new probe result, `ResolveLevelsUp` picks the chain level containing the cursor whose size is closest to the target (`ClosestLevelsUpToSize`: `|log w ratios| + |log h ratios|`, ties prefer the inner level), so crossing a gap over a container shows the container and a same-sized sibling snaps in with no wheel input. Wheeling again updates the target (window and display sizes included, across windows and displays); the target is kept across captures while the tray runs, and only wheeling back onto the default level at that point clears it. Without a target the default rule above applies unchanged. The target also persists in `settings.ini` (`snap_sticky_active`/`snap_sticky_width`/`snap_sticky_height`; missing or garbage values sanitize to none via `SanitizeStickySizeTarget`): the app loads it into the overlay at startup and before each capture and saves it once when a capture ends if it changed (clearing included), never per wheel tick. A persisted target smaller than the `snap_small_elements=0` cut-off resolves to the closest allowed level.
- **Snapshot (instant sibling moves)**: measured under a foreign topmost cover, every point used to pay the always-failing `ElementFromPoint` attempt (~3-10 ms), the used path (MSAA ~24 ms on an Edge page, the descent ~25-650 ms where MSAA ends in a region), and a `PeekNamedPipe` + `Sleep(1)` reply poll quantized to the 15.6 ms timer tick (~7-14 ms). The reply now also carries a snapshot: rectangles (kind + tree parent, at most 384 entries) of the elements inside the answer's anchor subtree — the innermost region level whose rectangle differs from the leaf's (MSAA window+client duplicates share one), that region's parent when the chain ends at the region, else the window — collected in the helper by one cached `FindAll` / MSAA-children walk pruned to a 600 px neighbourhood of the point, nearest first, recursing only into containers and the hit containing the point, under a 250 ms slice of the remaining query budget (deadline-checked per child; a generic OLEACC anchor that enumerates nothing retries from the UIA root). The tray synthesizes the same shape locally from Win32 descendants when the helper's snapshot is anchor-only but its leaf is exactly a Win32 child window's rectangle (classic dialogs). `BuildElementChainFromSnapshot` / `FindSnapshotEntryAt` (pure, in `element_snap.*`) rebuild a chain for a new point from the snapshot; the overlay hit-tests it synchronously on every move (`TryApplySnapshot`) and only then still issues the probe request, whose answer confirms/replaces the provisional chain. The `ElementFromPoint` attempt is latched off after its first failure in a helper session (the overlay covers every later point), and the tray reads replies with overlapped reads instead of polling. The helper also remembers the last anchor it sent (target HWND + anchor rect/kind/path + UIA runtime id when the anchor element has one) and the point it collected around: a query with the same anchor inside that neighbourhood skips the subtree walk and sends an anchor-only reply, which the tray treats as "keep the previous snapshot", so confirming round trips no longer pay ~40-70 ms of re-collection on every sibling move. The tray forces a fresh collection with a request flag whenever the point was not resolved locally (no usable snapshot for the window, or a snapshot miss), and on every window change; a new overlay session spawns a new helper with an empty cache, and a far move outside the collected neighbourhood re-collects around the new point. Measured with the same cover harness: sibling steps resolve locally in ~0.002-0.01 ms (Win32 dialog 16/16, Explorer 16/18, Edge page 14/18; misses are anchor/neighbourhood transitions and still pay the walk, Edge ~95-108 ms), while confirming round trips fall to Win32 ~2.6 ms, Explorer ~28-34 ms, Edge ~22-38 ms. Settings' XAML-island content stays unreachable from the frame window (snapshot anchor-only; round trip ~16 ms -> ~10 ms from the latch + overlapped reads).
- **Memory**: the worker is created with the overlay and `Stop()` (called from `Finish` and `CleanupResources`) joins it after releasing every UI Automation object and calling `CoUninitialize`, which lets `UIAutomationCore.dll` unload. If a cross-process call hangs, `Stop()` waits at most 300 ms and leaves the detached worker to finish alone. `tests/bench_memory.ps1` lists `UIAutomationCore.dll` as forbidden in the tray after a capture.
- `CaptureOverlay::SetElementSnapEnabled(false)` turns it off (no settings UI yet). `tests/test_ui_e2e.cpp` `TestElementSnapE2E` needs an input desktop; `PELLIC_FORCE_ELEMENT_TESTS=1` forces it locally.

#### 3.1.1 Element snapping (`src/core/element_snap.*`, `src/core/element_probe.*`)
- **Source**: UI Automation, because it returns bounding rectangles for single-HWND apps (Chrome, Edge, Electron, WPF) that have no Win32 child windows, and has proxies for classic controls. `QueryWin32ChildChain` (`ChildWindowFromPointEx`) is the fallback when the helper is unavailable, times out or finds nothing. Chromium exposes its browser UI (tab strip, toolbar, address bar, page area) but not the web page's inner elements unless the browser's accessibility is on, so inside a page the highlight stops at the page area.
- **Process isolation**: `UIAutomationCore.dll` never unloads from a process that has talked to another process (measured: it stays mapped after releasing every object, `CoUninitialize` and `CoFreeUnusedLibrariesEx`), and costs ~14 MB working set. So the tray never calls UI Automation: `ElementProbe` starts `Pellic.exe --element-probe` with the first query (only for a real HWND), exchanging one fixed binary request (`hwnd`, `x`, `y`, snapshot-request flag) and one reply (header + chain `RECT`s + snapshot entries) over pipes (only the two pipe ends are inherited): the request pipe is anonymous, the reply pipe is a uniquely named pipe whose tray read end is opened `FILE_FLAG_OVERLAPPED`, which is what makes the overlapped read deadline real (on a synchronous handle `ReadFile` with an `OVERLAPPED` blocks until the bytes arrive, so no deadline, stop check or cancellation ever fires). Closing the pipe ends the helper; a helper that does not reply within 1.5 s (4 s for the first reply) is terminated and the Win32 chain is used for the rest of the overlay (`TestElementProbeReplyTimeout` proves this against `pellic_fake_probe_helper.exe`, a test-only stand-in). The helper's environment carries `PELLIC_ELEMENT_PROBE_CHILD=1` so a helper never starts a helper (tests point the probe at `Pellic.exe` with `SetElementProbeHelperExeForTest`).
- **Overlay exclusion**: `ElementFromPoint` would return the topmost overlay, so the helper starts at the top-level HWND already chosen from the frozen window list (never a Pellic window) with `ElementFromHandle`. It first tries `ElementFromPointBuildCache` plus a parent walk to that window (one cross-process call per level, succeeding only when the walk reaches the target window; under the overlay it reaches the overlay window and fails fast, so it is latched off after the first failure for the rest of the helper session). Next comes a z-order-independent MSAA hit test anchored on the target (deepest Win32 child under the point, then the target itself; recursive `accHitTest`, converted via `ElementFromIAccessibleBuildCache` and walked to the target, or the hit's MSAA parent chain with roles mapped to kinds when conversion is refused), then the walking-down fallback (`FindAllBuildCache(TreeScope_Children)` with cached `BoundingRectangle`/`IsOffscreen`), which is also compared against a region-ending MSAA chain (see the first 3.1.1 above). `oleacc.dll` is delay-loaded and called only in the helper (the editor's pre-existing text-input framework may map it in the tray; see above). Every child that contains the point is followed (stacked sibling panes are common in Chromium; at most 3 per level, 80 calls, a 1200 ms whole-query budget in total, under the tray's 1500 ms reply timeout) and the deepest chain wins. The helper sends every ancestor on that path regardless of size (depth <= 40, no size filter; at most 64 wire rects); the tray-side chain builder caps the kept levels. A no-op focus-changed handler tells Chromium a UI Automation client is listening.
- **Threading**: the tray side is one worker thread (no COM). `Request` is latest-wins; the reply is posted to the overlay (`WM_APP + 50`) and discarded when the cursor has left the answer. Until it arrives the overlay shows the innermost known rectangle that still contains the cursor, at worst the window rectangle, so hover never waits on UI Automation; a snapshot carried by the last answer for the window resolves sibling moves locally first (see Snapshot above). A new query is sent when the cursor moved >= 3 px.
- **Chain**: `BuildElementChainLevels` (pure) clips each raw rectangle to the previous kept one (so to the window and the virtual screen) and drops empty, degenerate (under 4 px on a side), parent-equal, near-duplicate (every edge within 8 DIP of the kept parent, DPI-scaled) and unknown-kind rectangles. It keeps at most three large *region* levels below the window (both sides >= `kMinElementSizeDip` = 120 DIP, DPI-scaled): excess large regions are skipped while deeper elements are still kept, up to twelve kept levels in total. The helper carries the full UIA control type per rectangle on the wire, mapped to `ElementKind` with a per-level `mayBeDefault` flag (Window/Pane/Document/Group/List/Tree/DataGrid/Table/Custom large regions and the window may be the default; every control kind — ToolBar/TabItem/Button/Text/… — is a wheel-down-only level, never the default and never counted toward the large-region cap); Win32 fallback rects count as Pane. `DefaultLevelsUp` shows the innermost large region containing the cursor, else the whole window (small regions and controls are wheel-down only); `StepLevelsUp` (wheel up = parent, down = child) walks the chain, also for the Win32 child fallback. Once the user wheels, `ResolveLevelsUp` keeps the level whose size is closest (log scale, ties inner) to the wheel-chosen size at every hover point and probe result, until wheeling back to the default clears the target (see the sticky rule in the first 3.1.1 above). The target persists across restarts in `settings.ini`; with `snap_small_elements=0` the chain stops at large regions only, so a smaller persisted target resolves to the closest allowed level. UI Automation reports physical pixels, equal to virtual-screen coordinates in this per-monitor-v2 process, including monitors with a negative origin. `WithDisplayLevel` adds the monitor rect containing the cursor (clipped to the virtual screen) above the window as the outermost wheel level (skipped when equal to the window), on the probe, Win32-fallback and no-probe paths; the default is unchanged and never selects the display. Taskbars (`Shell_TrayWnd` / `Shell_SecondaryTrayWnd`, kept by `CaptureVisibleWindowRects` unlike the excluded `Progman`/`WorkerW` desktop) snap to the taskbar alone with no inner element regions and the display level above: the rect is chosen between `DWMWA_EXTENDED_FRAME_BOUNDS` and `GetWindowRect` by what is visible on the monitor, an auto-hidden taskbar (off-screen / 1-2 px reveal strip) yields no snap target, and top-level windows fully contained in a taskbar rect (XAML islands, overflow hosts on the strip) are dropped so they cannot steal the hover.
- `CaptureOverlay::SetElementSnapEnabled(false)` turns it off (no settings UI yet). `TestElementSnapE2E` needs an input desktop (`PELLIC_FORCE_ELEMENT_TESTS=1` forces it locally, never in CI); `tests/bench_memory.ps1` lists `UIAutomationCore.dll` as forbidden in the tray.

### 3.2 Gallery Window (Bottom-Right Workspace)
- Frameless modern dark popup (`360 x 500` DIPs, rounded corners via DWM, drop shadow).
- Minimal header bar: compact title `Pellic` + icon buttons (New Capture, Open Folder, Pin toggle, Close). No explanatory subtitles or status clutter.
- Scrollable 2-column thumbnail card grid of images in `Pictures\Pellic` sorted newest first (`.jpg`, `.jpeg`, `.png`).
- Async thumbnail loading (only decode thumbnails for visible + small buffer items; cap thumbnail dimensions to ~160px wide to keep RAM tiny).
  - `RenderToBackBuffer` never decodes: it draws card frames/placeholders and queues missing thumbnails.
  - One `ThumbnailWorker` background thread loads cards visible-first, then the prefetch buffer; each card reads the disk cache, else decodes with WIC and writes the cache entry.
  - Results come back as `WM_APP + 20` with a per-instance generation tag, are applied on the UI thread, and repaint only that card. The worker never touches `GalleryWindow::Impl`.
  - `HideAndRelease` joins the worker and drains queued payloads, so no thread and no thumbnail bitmaps survive a hide.
  - The back buffer is rendered before `ShowWindow`, so the first visible frame is already complete.
- Selection & interaction:
  - Single click: select single item.
  - `Ctrl + Click`: toggle multi-selection.
  - `Shift + Click`: range selection.
  - **OLE Drag & Drop**: dragging any selected item (or multiple selected items) initiates `DoDragDrop` with a `CF_HDROP` `IDataObject` containing full paths of all selected files, enabling drop into Explorer, browsers, Discord, Slack, Office, Photoshop, etc. Auto-hide timer stays paused during drag.
  - **Double-click**: opens `EditorWindow` for that image.
  - `Ctrl+C`: copy primary selected image to clipboard.
  - `Delete`: move selected file(s) to Recycle Bin (`SHFileOperationW` / `IFileOperation` with `FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT`) and refresh list.
  - Right-click context menu: Edit, Copy Image, Open in Explorer, Delete.
- Auto-hide: hides after 7s of inactivity (mouse outside, not dragging, not pinned, context menu closed), destroying its HWND and thumbnail buffers so RAM returns to idle < 10 MB.

### 3.3 Simple Image Editor (`EditorWindow`)
- Opens on double-click of a gallery item (or context menu "Edit").
- Modern dark window (`960 x 680` DIPs default, resizable, centered on monitor).
- Minimal top toolbar (icon + tooltip, clean active states):
  - Tools: **Crop**, **Rectangle**, **Ellipse**, **Mosaic**
  - Style controls (shown cleanly in toolbar): **Fill / Outline** toggle (for Rect & Ellipse), **Color swatches** (Red `#EF4444`, Amber `#F59E0B`, Green `#22C55E`, Blue `#3B82F6`, White `#F8FAFC`, Black `#0F172A`), **Size/Strength** (S / M / L — stroke width for outline, block size for mosaic).
  - History: **Undo** (`Ctrl+Z`), **Redo** (`Ctrl+Y`).
  - Save actions (right side of toolbar): **上書き保存** (`Ctrl+S`), **コピー保存** (`Ctrl+Shift+S`).
- Non-destructive annotation stack on top of the loaded `ImageBuffer`:
  - `RectAnnotation` (bounds, color, strokeWidth, filled)
  - `EllipseAnnotation` (bounds, color, strokeWidth, filled)
  - `MosaicAnnotation` (bounds, blockSize)
  - `Crop` applies to the working canvas and is pushable onto the undo stack (store full snapshot or compact action for undo/redo so Crop + Draw + Mosaic all undo/redo cleanly!).
- `Shift` while dragging Rectangle or Ellipse constrains to square / circle.
- In Crop mode: drag to define crop rect (or drag corner/edge handles), press `Enter` or click inline Apply button to commit crop, `Esc` to cancel.
- Save behavior:
  - **Overwrite Save** (`上書き保存`): renders final composited image, overwrites the original in its own format by extension (`.png` stays PNG, `.jpg`/`.jpeg` stays JPEG quality 92), copies to clipboard, notifies gallery to refresh thumbnail, shows brief subtle confirmation feedback.
  - **Save Copy** (`コピー保存`): renders final composited image, saves as a new collision-safe file in `Pictures\Pellic` in the configured format (e.g. `Pellic_YYYYMMDD_HHMMSS_edit.jpg`, or `_edit.png` when lossless saving is on), copies to clipboard, notifies gallery to insert/refresh, updates current editor path or keeps clear feedback.
- Closing `EditorWindow` releases all bitmaps and undo buffers immediately and triggers idle trim if gallery is also hidden.

## 4. Module Interfaces

### `src/util/win_utils.h`
- RAII wrappers: `UniqueHBitmap`, `UniqueHDC`, `UniqueHRgn`, `UniqueHIcon`, `UniqueHBrush`, `UniqueHFont`.
- `Utf8ToWide`, `WideToUtf8`.
- `EnableDarkRoundedWindow(HWND hwnd)` (`DWMWA_USE_IMMERSIVE_DARK_MODE`, `DWMWA_WINDOW_CORNER_PREFERENCE = DWMWCP_ROUND`, `DWMWA_BORDER_COLOR`).
- `GetWindowDpiScale(HWND hwnd)` and `ScaleDip(int dip, float scale)`.

### `src/core/gdiplus_scope.h`
- `class GdiplusScope`: RAII ref-counted `GdiplusStartup` / `GdiplusShutdown`. Thread-safe (UI thread primary, mutex guarded).

### `src/core/memory_trim.h`
- `void TrimIdleMemory();`
- `struct MemoryStats { size_t workingSetBytes; size_t privateBytes; };`
- `MemoryStats QueryProcessMemoryStats();`

### `src/core/image_buffer.h`
- `class ImageBuffer`: owns a 32bpp top-down BGRA `HBITMAP` (`CreateDIBSection`) + raw `uint8_t* pixels_` + `width_`, `height_`, `stride_`.
- Move-only, clean `Reset()`.
- Static/member methods:
  - `static ImageBuffer Create(int width, int height);`
  - `static ImageBuffer CaptureVirtualScreen(RECT& outVirtualRect);`
  - `static ImageBuffer LoadFromFile(const std::wstring& path);`
  - `static ImageBuffer LoadThumbnail(const std::wstring& path, int maxWidth, int maxHeight);` (aspect-fit, never upscales, empty on failure; decodes at a reduced JPEG DCT scale via WIC and falls back to GDI+ when WIC cannot decode)
  - `bool SaveAsJpeg(const std::wstring& path, int quality = 92) const;`
  - `bool SaveAsPng(const std::wstring& path) const;` and `bool SaveAs(const std::wstring& path, ImageFormat format) const;` (JPEG 92 or lossless PNG; both write a temp file then rename, like `SaveAsJpeg`)
  - `ImageBuffer Crop(const RECT& localRect) const;`
  - `void ApplyMosaic(const RECT& localRect, int blockSize);`
  - `bool CopyToClipboard(HWND owner = nullptr) const;`
  - `HBITMAP Bitmap() const`, `uint8_t* Pixels()`, `const uint8_t* Pixels() const`, `int Width() const`, `int Height() const`, `int Stride() const`, `bool Empty() const`.

### `src/core/thumbnail_cache.h`
- `std::wstring GetThumbnailCacheDir();` — `%LOCALAPPDATA%\Pellic\thumbs` (`<exe dir>\data\thumbs` in portable mode); follows an active storage-dir override, and supports `SetThumbnailCacheDirOverrideForTest(const std::wstring&)`.
- `std::wstring GetThumbnailCacheFilePath(path, modifiedTime, fileSize, maxWidth, maxHeight);` — filename is `<hash(path)>-<hash(key)>.bin`, so a changed source or target size misses automatically.
- `ImageBuffer LoadCachedThumbnail(...)` / `bool StoreCachedThumbnail(...)` — tiny header (magic, width, height, stride, byte count) followed by raw BGRA rows; atomic temp-file + rename write, corrupt/truncated entries are ignored.
- `void RemoveCachedThumbnailsForSource(const std::wstring& sourcePath);` (called when a capture is deleted), `void PruneThumbnailCache(size_t maxFiles = 500);` (oldest first, throttled; called when the loader goes idle).

### `src/core/storage.h`
- `struct CaptureItem { std::wstring path; std::wstring fileName; uint64_t modifiedTime; uint64_t fileSize; };`
- `std::wstring GetPicturesPellicDir();` (creates directory if missing; supports test override via `SetStorageDirOverrideForTest(const std::wstring&)`).
- `bool IsStorageDirOverridden();` (per-profile state such as the thumbnail cache follows the override).
- `std::wstring GenerateNewCapturePath(const std::wstring& suffix = L"", ImageFormat format = ImageFormat::Jpeg);` (extension follows the format: `.jpg` or `.png`)
- `src/core/image_format.*`: `ImageFormat {Jpeg, Png}`, `ImageFormatIniValue` / `ParseImageFormat` (`image_format=jpeg|png`), `ImageFormatExtension`, and `ImageFormatForPath` (`.png` -> Png, everything else -> Jpeg, so overwrites never mismatch data and extension).
- `std::vector<CaptureItem> ListCaptures();` (newest first; lists every supported image so captures saved under the previous product name keep showing up).
- `bool MoveFilesToRecycleBin(const std::vector<std::wstring>& paths);`
- `void OpenFolderInExplorer(const std::wstring& dir, const std::wstring& selectFile = L"");`
- `const wchar_t* PicturesFolderName();` (capture folder name, reused by the legacy-name migration).

### `src/core/portable.h`
- `std::wstring PortableDataDirForExeDir(const std::wstring& exeDir);` — `<exeDir>\data` when the regular file `<exeDir>\portable` exists, otherwise empty.
- `GetPortableDataDir()` / `IsPortableMode()` — the same check for the running executable, resolved once per process.
- `SetPortableExeDirOverrideForTest(const std::wstring&)` — injects the executable directory so tests never read the real one.
- Precedence for `GetSettingsFilePath()` and `GetThumbnailCacheDir()`: explicit test/CLI overrides, then portable mode, then `%LOCALAPPDATA%\Pellic`. Captures always stay in `Pictures\Pellic`.

### `src/core/migration.h`
- `struct MigrationPaths { picturesParentDir; localAppDataDir; runSubKey; exePath; migrateScheduledTask; };` — every location is injected, so tests never touch the real profile or the real Run key.
- `struct MigrationOps { moveDirectory; copyFile; };` — replaceable operations, so a failing rename is testable.
- `struct MigrationResult { picturesRenamed; legacyPicturesLeftInPlace; settingsCopied; legacyAutostartRemoved; autostartRewritten; };`
- `MigrationResult MigrateLegacyProfile(const MigrationPaths&, bool launchAtStartup, bool elevated, const MigrationOps& = {});`
- `MigrationResult MigrateLegacyProfileAtStartup();` — production entry point, called from `PellicApp::Run` before any path resolves; does nothing while `IsStorageDirOverridden()`, `IsSettingsPathOverridden()` or `IsPortableMode()` is true.

### `src/core/window_snap.h`
- `struct WindowSnapRect { HWND hwnd; RECT rect; bool isTaskbar; };`
- `std::vector<WindowSnapRect> CaptureVisibleWindowRects(HWND excludeOwner = nullptr);` — keeps `Shell_TrayWnd`/`Shell_SecondaryTrayWnd` (flagged `isTaskbar`), still excludes the `Progman`/`WorkerW` desktop; taskbar rects come from `ChooseTaskbarRect` and must pass `IsVisibleTaskbarRect`; windows fully contained in a taskbar rect are removed.
- Pure: `IsExcludedDesktopClassName`, `IsTaskbarClassName`, `IsVisibleTaskbarRect`, `ChooseTaskbarRect`, `RectFullyContains`, `RemoveTaskbarSubWindows`.
- `bool FindWindowAtPoint(const std::vector<WindowSnapRect>& rects, POINT pt, RECT& outRect);` — a taskbar entry holding the point wins over entries above it.

### `src/core/element_snap.h` / `src/core/element_probe.h`
- Pure: `BuildElementChain`, `BuildElementChainLevels`, `WithDisplayLevel`, `DefaultLevelsUp`, `MinElementSizePx`, `ElementBoundsToRect`, `InnermostLevelContaining`, `StepLevelsUp`, `RectForLevelsUp`, `StickyTargetForRect`, `SanitizeStickySizeTarget`, `SizeLogDistance`, `ClosestLevelsUpToSize`, `ResolveLevelsUp`, `UpdateStickyTargetAfterWheel` (typed `ElementChain`/`ElementLevel` and rectangle-only forms).
- `class ElementProbe { Start(notifyHwnd, msg); Request(hwnd, pt); TakeResult(out); Stop(); }`, `QueryWin32ChildChain`.
- `FindWindowSnapAtPoint` (in `window_snap.h`) returns the topmost entry including its HWND.

### `src/core/element_snap.h` / `src/core/element_probe.h`
- Pure: `BuildElementChain`, `BuildElementChainLevels`, `WithDisplayLevel`, `DefaultLevelsUp`, `MinElementSizePx`, `ElementBoundsToRect`, `InnermostLevelContaining`, `StepLevelsUp`, `RectForLevelsUp`, `StickyTargetForRect`, `SanitizeStickySizeTarget`, `SizeLogDistance`, `ClosestLevelsUpToSize`, `ResolveLevelsUp`, `UpdateStickyTargetAfterWheel` (typed `ElementChain`/`ElementLevel` and rectangle-only forms).
- `class ElementProbe { Start(notifyHwnd, msg); Request(hwnd, pt); TakeResult(out); Stop(); }`, `RunElementProbeHelper()` (the `--element-probe` process), `QueryWin32ChildChain`.
- `FindWindowSnapAtPoint` (in `window_snap.h`) returns the topmost entry including its HWND.

### `src/ui/theme.h`
- Centralized dark color palette, corner radii, spacing constants, GDI+ color/rect/rounded-rect path helpers.

### `src/ui/ole_drag_drop.h`
- `HRESULT CreateFileDropDataObject(const std::vector<std::wstring>& filePaths, IDataObject** outDataObject);`
- `HRESULT StartFileDragDrop(const std::vector<std::wstring>& filePaths, DWORD* outEffect = nullptr);`

### `src/ui/capture_overlay.h`
- `struct CaptureResult { bool accepted = false; RECT screenRect{}; };`
- `class CaptureOverlay`:
  - `bool Start(HINSTANCE hInst, HWND notifyHwnd, const ImageBuffer& frozenScreen, RECT virtualRect, std::vector<WindowSnapRect> windows, std::function<void(CaptureResult)> onFinish);`
  - `void Cancel();`
  - `bool IsActive() const;`

### `src/ui/gallery_window.h`
- `struct GalleryCallbacks { std::function<void()> onRequestCapture; std::function<void(const std::wstring&)> onOpenEditor; std::function<void()> onHidden; };`
- `class GalleryWindow`:
  - `bool Show(HINSTANCE hInst, HWND ownerHwnd, const GalleryCallbacks& callbacks, bool startAutoHideTimer, const std::wstring& highlightPath = L"");`
  - `void Refresh(const std::wstring& highlightPath = L"");`
  - `void HideAndRelease();`
  - `bool IsVisible() const;`
  - `HWND Handle() const;`

### `src/ui/editor_window.h`
- `struct EditorCallbacks { std::function<void(const std::wstring& savedPath, bool isCopy)> onSaved; std::function<void()> onClosed; };`
- `class EditorWindow`:
  - `bool Open(HINSTANCE hInst, HWND ownerHwnd, const std::wstring& imagePath, const EditorCallbacks& callbacks);`
  - `void CloseAndRelease();`
  - `bool IsOpen() const;`
  - `HWND Handle() const;`

## 5. IPC / Automation Hooks (for Headless/Automated Verification)

The coordinator window registers a unique window class `Pellic_Coordinator_Wnd` and handles custom `WM_APP` messages:
- `WM_APP + 1`: Start interactive capture
- `WM_APP + 2`: Show gallery window
- `WM_APP + 3`: Hide gallery window
- `WM_APP + 4`: Trigger instant test capture of a specified rect (used only when launched with `--enable-test-ipc` for automated E2E / RAM verification)
- `WM_APP + 5`: Exit cleanly
- `WM_APP + 11`: Start a recording of a region at the virtual-screen origin (`wParam` = auto-stop ms, `lParam` = width | height << 16); test IPC only

### Hotkeys and the recorder process

- `src/core/hotkeys.*` owns the hotkey model (`Hotkey{vk, mods}`, six `HotkeyAction`s, parsing/formatting, duplicate detection). The tray's single `WH_KEYBOARD_LL` hook matches the configured combinations exactly, swallows the key and its key-up, and masks Alt/Win menu activation. While the settings window is recording a key, the hook forwards it as `WM_APP + 40`. While the capture overlay (region screenshot or record-region selection) is active, the hook also swallows `VK_ESCAPE` down and up (`ShouldSwallowCaptureEscapeKey` in `src/core/capture_keys.h`) and posts `WM_KEYDOWN/VK_ESCAPE` to the overlay, because the overlay is shown from the hook flow and is not always the foreground window, so Escape sent as a normal key message may go to the previously active app instead.
- Recording never runs in the tray. The tray picks the region (same overlay), then starts `Pellic.exe --record-session=<token>` (`src/core/record_args.*`: `key=value` pairs, percent-encoded). One session at a time; the tray waits on the process handle (`WM_APP + 32` on exit) and shows the gallery with the new file. The child reports the saved path with `WM_COPYDATA`. A second record hotkey posts the registered message `Pellic_RecordToggle` to the child's bar window (`Pellic_RecordBar_Wnd`): stop while recording, bring forward before. The child does not take the single-instance lock.
- `src/recorder/` (static library `pellic_recorder`, used only by the child processes): `desktop_capture` (DXGI Desktop Duplication per output, composited, GDI fallback, cursor drawn), `mf_writer` (Media Foundation sink writer, hardware MFT with D3D11 manager, software fallback), `gif_writer` (WIC), `audio_capture` (WASAPI loopback / microphone, mixed to AAC 48 kHz stereo), `recorder_engine` (constant-frame-rate pacing), `session_ui` (dashed frame, control bar, both `WDA_EXCLUDEFROMCAPTURE`, never activated). Media Foundation and Direct3D/DXGI are linked with `/DELAYLOAD`, so `Pellic.exe` itself never maps them; `tests/bench_memory.ps1` checks the tray's loaded modules after a recording.
- `Pellic.exe --video-thumb=<token>` writes a poster JPEG of an MP4 for the gallery (the tray must not load Media Foundation). GIFs are decoded with WIC directly.
- `src/core/bar_placement.*` is the pure control-bar placement rule (below, above, right, left, then inside the region); `src/core/monitor_select.*` picks the active monitor.

## 6. Legacy Name Migration (`src/core/migration.*`)

`PellicApp::Run` calls `MigrateLegacyProfileAtStartup()` once, after the `--storage-dir` / `--settings-path` overrides are applied and before any path or setting is read. While either override is active (tests, RAM benchmark) or portable mode is on, the migration returns immediately, so scratch profiles are never mixed with the real one.

- **Capture folder**: `Pictures\<previous name>` is renamed to `Pictures\Pellic` with `MoveFileExW(from, to, 0)`. The missing `MOVEFILE_COPY_ALLOWED` keeps this a same-volume rename instead of a copy-then-delete. An existing `Pellic` folder wins (the legacy folder is left untouched rather than merged), and a failed rename also leaves the legacy folder as it was. Nothing is ever deleted.
- **Settings**: `%LOCALAPPDATA%\<previous name>\settings.ini` is copied to `%LOCALAPPDATA%\Pellic\settings.ini` only when the destination is missing. The thumbnail cache is not migrated (it rebuilds from the captures) and the legacy profile folder stays in place, so a rollback loses nothing.
- **Autostart**: the legacy HKCU Run value is deleted, a legacy elevated Task Scheduler entry is removed (detected first through its `%SystemRoot%\System32\Tasks` file, so the app does not spawn `schtasks.exe` when no legacy task exists), and the current registration is written back — Run value or `Pellic_AutoStart` task, matching `AppSettings::captureElevatedApps` — only when the migrated settings still enable autostart.
- `MigrateLegacyProfile()` takes injected directories, an injected HKCU subkey, and replaceable move/copy operations. `pellic_tests` covers the rename, the settings copy, both existing-target no-ops, a failing rename, both autostart directions (rewritten / dropped), and legacy capture names still being listed.
- Captures are written as `Pellic_YYYYMMDD_HHMMSS.jpg` (JPEG 92) by default, or `Pellic_YYYYMMDD_HHMMSS.png` (lossless) when `image_format=png`; `ListCaptures()` accepts both the current and the legacy file names because it lists every supported image in the folder.

## 7. Version, Installer & CI

- **Version**: `project(Pellic VERSION x.y.z)` in `CMakeLists.txt` is the only place the number is written. `PELLIC_BUILD_NUMBER` (default `0`, set by CI to the run number) is the fourth component. `resources/app.rc.in` is configured to `<build>/app.rc` and fills `FILEVERSION`, `PRODUCTVERSION`, `FileVersion` and `ProductVersion`.
- **Installer** (`installer/pellic.iss`, Inno Setup 6, `/DAppVersion=x.y.z.n`): per-user (`PrivilegesRequired=lowest`, `{localappdata}\Programs\Pellic`), Start Menu shortcut, optional HKCU Run value `Pellic` (the same value name and quoted exe path as `SyncStartupRegistration`; it also sets `launch_at_startup=1` in settings.ini so the settings toggle agrees). Before installing or uninstalling it posts `WM_CLOSE` to the `Pellic_Coordinator_Wnd` window, which the default window procedure turns into the normal clean shutdown (`WM_DESTROY`); a still-running elevated instance aborts with a message. Uninstall removes the Run value and the program files only, never captures or settings.
- **Packaging**: `scripts/package.ps1` reads the version from `CMakeLists.txt`, checks it against the built exe's `FileVersion`, and writes `Pellic-Portable-<ver>.zip` (exe, empty `portable` marker, LICENSE, README.txt) and `Pellic-Setup-<ver>.exe` into `dist/`.
- **CI** (`.github/workflows/build.yml`): the `build` job (read-only token) configures Release with the run number, builds, runs `ctest` with `PELLIC_CI=1`, packages and uploads the artifacts. The `release` job (`contents: write`, push to `main` only) creates the GitHub Release `v<ver>` for this repository on the pushed commit and marks it a prerelease while the major version is 0. `tests/ci_env.h` provides `SkipInteractive()` (`PELLIC_CI=1` or no input desktop): live clipboard, live window enumeration and timing thresholds are skipped; `PrintWindow`/GDI based tests and every other assertion still run.

## 8. Packaged (Microsoft Store / MSIX) mode

The same `Pellic.exe` runs from an MSIX package (`packaging/msix/AppxManifest.xml.in`, identity `7D811E17.Pellic`, x64, `Windows.Desktop` 10.0.19041+, full trust). It is built by `scripts/package-msix.ps1`, which reads `project(Pellic VERSION x.y.z)`, uses `x.y.z.0` (the Store owns the fourth part, `PELLIC_BUILD_NUMBER` is ignored), stages `Pellic.exe`, the manifest and `packaging/msix/Assets` (generated from `resources/icon.ico` by `scripts/generate-msix-assets.ps1`), indexes the logos with `makepri.exe` and packs and unpacks with `makeappx.exe` for validation. The package is unsigned: the Store signs it. `.github/workflows/build.yml` does not build it. Nothing in the repository installs or sideloads it.

- **Detection** (`src/core/package_identity.*`): `IsPackagedApp()` is `GetCurrentPackageFullName != APPMODEL_ERROR_NO_PACKAGE`, resolved once; `SetPackagedOverrideForTest(std::optional<bool>)` injects the answer. Everything below hangs off this one call.
- **Disabled when packaged**: portable mode (`GetPortableDataDir()` is empty even with a `portable` file) and the legacy-name migration (`ShouldMigrateLegacyProfile()` is false), because a package has a read-only install folder and no previous product name, and must not touch the Run key or Task Scheduler. Settings and thumbnails stay under `%LOCALAPPDATA%\Pellic` (Windows redirects the writes into the package's private data); captures and recordings still go to `Pictures\Pellic` and `Videos\Pellic`.
- **Autostart** (`src/core/startup_task.*`): `ChooseAutostartBackend(packaged)` routes `SyncStartupRegistration` to the manifest's `desktop:StartupTask` (`TaskId="PellicStartup"`, `Enabled="false"`) instead of the HKCU Run value. The StartupTask is reached through a short-lived child, `Pellic.exe --startup-task=<query|enable|disable>` (`src/startup/startup_task_helper.cpp`, C++/WinRT on its own MTA thread, exit code = `StartupTaskState`). It inherits package identity and keeps WinRT out of the tray: `windowsapp.lib` is linked into `Pellic.exe` but `api-ms-win-core-winrt-l1-1-0.dll` and `api-ms-win-core-winrt-error-l1-1-1.dll` are `/DELAYLOAD`ed, so only the helper maps them. The tray talks to it only when the settings window opens (reads the real state into the toggle) and when the toggle moves (`enable` / `disable`). `DisabledByUser` and `DisabledByPolicy` are never fought: the request is not retried, and the toggle is set back to the state Windows reports (`SettingsWindow::SetLaunchAtStartup`). Tests replace the child with `SetStartupTaskBackendForTest`.
- **Elevation**: the manifest declares `rescap:runFullTrust`, `rescap:allowElevation` and a `desktop:ExecutionAlias` (`pellic.exe`, `%LOCALAPPDATA%\Microsoft\WindowsApps\pellic.exe`). `RelaunchElevated` / `RelaunchUnelevated` start `GetRelaunchExecutablePath()`: the alias when packaged, because the exe in `WindowsApps` cannot be started with identity (or elevated) by its path. The elevated Task Scheduler autostart does not exist in a package: autostart always starts Pellic unelevated and, with "capture elevated apps" on, the normal startup relaunch asks for UAC (declining keeps the unelevated instance). The settings toggles stay visible.
- **Child processes**: `--record-session` and `--video-thumb` are started with `GetModuleFileNameW` of the running exe (the real path inside the package), and children of a packaged process inherit its identity.
- **Microphone**: the manifest declares `DeviceCapability microphone` for the recorder's WASAPI microphone capture; system-audio loopback needs no capability.
- Tests: `TestPackagedMode` (detection override, portable and migration skipped, autostart routing with a fake backend, manifest/code agreement). The RAM benchmark and the tray module audit run unpackaged only. Only an installed package can show the real StartupTask round trip, the alias-based elevated relaunch and de-elevation, and the microphone consent; these are unverified until the Store build is installed.
