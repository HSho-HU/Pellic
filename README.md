# Pellic

A lightweight screenshot tool for Windows: press `PrintScreen`, drag, and the capture is saved, copied and waiting in a small gallery you can drag from. It sits in the tray using under 10 MB of RAM.

<p align="center">
  <img src="docs/screenshots/capture-overlay.png" alt="Capture overlay with a drag selection" width="720">
</p>
<p align="center">
  <img src="docs/screenshots/gallery.png" alt="Gallery" width="300">
  <img src="docs/screenshots/editor-annotations.png" alt="Editor with annotations" width="420">
</p>

All screenshots are generated from synthetic test content (see [Screenshots](#screenshots)).

## Features

- **Frozen capture.** `PrintScreen` freezes the whole desktop, so animations and pop-ups cannot move under the cursor. Hover to snap to a window, or drag a free rectangle with a live size label and a magnifier. Selection tracks the mouse at up to 300 fps.
- **Saved and copied.** Every capture is written as a JPG to `Pictures\Pellic` and copied to the clipboard.
- **Gallery.** A dark gallery docks to the bottom-right of the primary display after each capture. Select several images (`Ctrl` / `Shift`) and drag them straight into a browser, chat app, Explorer or Office. It hides itself after a configurable delay.
- **Quick editor.** Open any capture to crop, draw rectangles and ellipses (filled or outline), or hide details with mosaic. Overwrite the original or save a copy. Undo / redo, zoom and pan are built in.
- **Admin windows.** An optional setting lets Pellic capture over windows of elevated applications.
- **Multi-monitor.** Captures spanning monitors with different resolutions and vertical offsets are stitched correctly.
- **Light by design.** Idle resident memory stays under 10 MB (working set and private working set). Pure Win32 and GDI+, no Direct3D, no GPU drivers, no runtime to install. Per-monitor DPI aware.

The interface text is currently in Japanese.

## Download

Get the latest build from the [Releases](../../releases) page:

- **`Pellic-Setup-<version>.exe`**: per-user installer (no administrator rights). Adds a Start Menu shortcut and can optionally start Pellic with Windows.
- **`Pellic-Portable-<version>.zip`**: unzip anywhere and run `Pellic.exe`. Settings stay next to the executable (see [Portable mode](#portable-mode)).

Requires 64-bit Windows 10 or 11.

## Usage

Pellic lives in the tray. Left-click the tray icon to show or hide the gallery; right-click for the menu (capture, open gallery, open save folder, settings, exit).

### Capture

| Input | Action |
| --- | --- |
| `PrintScreen` | Start a capture (unmodified key only) |
| Click | Capture the highlighted window |
| Drag | Capture a rectangle |
| `Enter` / `Space` | Capture the monitor under the cursor |
| `Esc` / right-click | Cancel |

### Gallery

| Input | Action |
| --- | --- |
| Click, `Ctrl`+click, `Shift`+click | Select one / toggle / range |
| `Ctrl`+`A` | Select all |
| Drag | Drop the selected files into another app |
| Double-click, `Enter` | Open in the editor |
| `Ctrl`+`C` | Copy the selected image |
| `Delete` | Move the selection to the Recycle Bin |
| `Esc` | Close the gallery |

### Editor

| Input | Action |
| --- | --- |
| `V` or `H` / `C` / `R` / `E` / `M` | View / crop / rectangle / ellipse / mosaic |
| `Shift` while dragging | Constrain to a square or circle |
| Mouse wheel | Zoom |
| `Space`+drag, middle-drag | Pan |
| `0` / `Ctrl`+`0` | Fit to window |
| `Enter` / `Esc` | Apply / cancel the crop selection |
| `Ctrl`+`Z` / `Ctrl`+`Y` or `Ctrl`+`Shift`+`Z` | Undo / redo |
| `Ctrl`+`C` | Copy the edited image |
| `Ctrl`+`S` / `Ctrl`+`Shift`+`S` | Overwrite / save as copy |

## Data locations

| What | Standard install | Portable mode |
| --- | --- | --- |
| Captures | `Pictures\Pellic` | `Pictures\Pellic` |
| Settings (`settings.ini`) | `%LOCALAPPDATA%\Pellic` | `data\` next to `Pellic.exe` |
| Thumbnail cache | `%LOCALAPPDATA%\Pellic\thumbs` | `data\thumbs` |

The uninstaller never deletes captures or settings.

### Portable mode

If a file named `portable` (no extension) exists next to `Pellic.exe`, Pellic keeps its settings and thumbnail cache in a `data` folder beside the executable. The portable zip ships with this file. Delete it to switch back to the standard profile. Captures still go to `Pictures\Pellic`, and the one-time migration below is skipped. "Start with Windows" still works and points at the current location of the executable.

### Migrating from the previous name

Pellic was previously named ScreenX. On first launch of a standard install it moves `Pictures\ScreenX` to `Pictures\Pellic` (a same-volume rename; an existing `Pictures\Pellic` wins and nothing is deleted), copies `%LOCALAPPDATA%\ScreenX\settings.ini` if no new settings exist, and re-registers autostart under the new name. The old folders are left in place.

## Build from source

Requirements: Visual Studio 2022 Build Tools (MSVC x64), CMake 3.22+, Ninja.

```powershell
cmd /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build --output-on-failure'
```

This produces `build\Pellic.exe` (statically linked CRT). The version comes from `project(Pellic VERSION x.y.z)` in `CMakeLists.txt`; add `-DPELLIC_BUILD_NUMBER=<n>` to set the fourth component. To build the release files after a build, run `scripts\package.ps1 -BuildNumber <n>` (the installer needs [Inno Setup 6](https://jrsoftware.org/isinfo.php); without it only the zip is produced).

Tests that need a real interactive desktop (live clipboard and window enumeration, timing thresholds) are skipped when `PELLIC_CI=1` is set or no input desktop is available.

### Screenshots

The UI test (`pellic_ui_tests`) renders each window with `PrintWindow` from generated content and writes PNGs to `build\e2e_screenshots` (override with `--screenshots-dir=<dir>`). The files in `docs/screenshots` come from there.

## License

MIT. See [LICENSE](LICENSE).

---

## 日本語

Pellic は Windows 向けの軽量なスクリーンショットツールです。`PrintScreen` で画面を静止して範囲選択すると、JPG として `Pictures\Pellic` に保存され、クリップボードにもコピーされます。右下に出るギャラリーから他のアプリへドラッグ&ドロップでき、切り抜き・矩形・楕円・モザイクの簡易編集もできます。トレイ常駐時のメモリは 10 MB 未満、GPU やランタイムへの依存はありません。

- ダウンロード: [Releases](../../releases) からインストーラー（管理者権限不要）またはポータブル版 zip を入手します。
- ポータブル版: `Pellic.exe` と同じフォルダに拡張子なしの `portable` ファイルがあると、設定とサムネイルキャッシュを同じ場所の `data` フォルダに保存します。キャプチャは常に `Pictures\Pellic` です。
- 旧名 ScreenX のデータ（`Pictures\ScreenX`、設定、自動起動）は、標準インストールの初回起動時に自動で引き継がれます。
- ビルド方法・ショートカット・データの保存先は上の英語セクションを参照してください。
