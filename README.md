# Kumiko Kit

A lightweight, owner-drawn, cross-platform native UI framework in C++20.

Public repository: <https://pacyworld.dev/buenapp/kumikokit>
GitHub mirror: <https://github.com/buenapp/kumikokit>

Kumiko Kit follows the Chromium Views model: the OS provides a window and an
event stream, and everything inside is drawn by the framework. Widgets, raster,
and app code are platform-neutral; only the window, input, clipboard, IME and
accessibility seams sit in per-platform backends.

## Features

* **Backends**: Win32, X11/XCB, Wayland, macOS Cocoa and Haiku.
* **View tree**: owned children, layout passes, retained damage tracking, focus
  traversal and focus traps, mouse/keyboard/wheel routing, pointer-shape
  requests for resize cursors, DPI scaling.
* **Controls**: Button, IconButton, ToolbarButton (icon plus optional label,
  checkable and emphasized states), TextField (editing, selection, clipboard,
  password masking, IME), CheckBox, RadioButton, Switch, ComboBox, Tabs,
  document TabStrip (closable and addable tabs with overflow scrolling),
  ProgressBar, Slider, GroupBox, Tooltip, Label, TextView (including
  plain-click byte-offset callback), CodeView,
  ImageView, ScrollView, virtualized ListView, SplitView and styleable
  tree-row helpers (connectors, expanders, icons, labels and pluggable icon
  providers).
* **Chrome surfaces**: native and owner-drawn menus, context menus, modal
  dialogs, confirm dialogs and stacked overlay layers.
* **App loop services**: timers, cross-thread `post_to_ui`, and host-loop
  embedding for applications that own their main loop.
* **Theming**: per-platform native palette lookup plus built-in
  `classic_modern_theme()` tokens (silver chrome, 1 px bevels, steel-blue
  accents, rounded card dialogs, pixel-snapped controls).
* **Accessibility & platform integration**: accessibility tree with Win32 UI
  Automation and macOS NSAccessibility bridges, clipboard backends, native
  notifications and DPI/screen-scale handling. `show_open_file_dialog`
  presents the native file chooser (`GetOpenFileNameW`, `NSOpenPanel`,
  Haiku `BFilePanel`, or zenity/kdialog on Unix) with an async UI-thread
  result callback (`kumikokit/file_dialog.h`). `open_url` validates and
  percent-encodes http, https and mailto links once, opens them without a shell
  through the platform browser API, and reports the result asynchronously on
  the UI thread (`kumikokit/url.h`). Native folder icons are
  available through `NativeTreeIconProvider` (Win32 shell image, macOS
  NSWorkspace, freedesktop themes on Unix, Haiku Tracker icon) with vector
  fallback.
* **Vector rendering**: Blend2D-backed raster with a built-in text layout
  engine, font probe list and no FreeType dependency. `FontSpec` can name a
  font family or fallback list on X11/Wayland (through optional fontconfig),
  Windows, macOS and Haiku. Native Direct2D, Core Graphics and Haiku canvases
  are used for window painting by default; Blend2D builds on those systems
  with the native canvas off support the default font only.

## Blocks

Specialist controls are supplied by optional [Blocks](docs/blocks.md). There
are no Blocks yet.

## Platforms

| Platform | Backend | Status |
|---|---|---|
| Windows | Win32 | Implemented |
| FreeBSD | XCB (default) or Wayland | Implemented |
| Linux | XCB (default) or Wayland | Implemented via shared Unix code |
| macOS | Cocoa | Implemented |
| Haiku | BeAPI | Implemented |

## Build

Vendored dependencies: Blend2D and AsmJit (both zlib licensed) live under
`third_party/`. No system font or toolkit libraries are required beyond the
platform windowing/input stack; optional fontconfig enables named font
families on X11 and Wayland.

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

* **Windows**: run from the Visual Studio 2022 x64 developer shell.
* **FreeBSD / Linux**: requires `pkg-config`, `xcb`, `libxkbcommon` and
  `xkbcommon-x11` (plus `wayland-client`, `xkbcommon` and
  `wayland-protocols` when configuring with `-DKUMIKOKIT_WAYLAND=ON`).
  Optional `xcb-cursor` enables themed resize cursors on X11; optional
  `xcb-xkb` enables detectable auto-repeat for held keys. Optional `fontconfig`
  enables named font families on X11 and Wayland; without it named families
  fall back to the default UI font. A DejaVu Sans font is used by the default
  UI text path.
* **macOS**: requires the Xcode command line tools (Cocoa and CoreGraphics are
  system frameworks).
* **Haiku**: requires `cmake` and `ninja` from `pkgman`; the default UI font is
  the system NotoSans.

## Demos

* `kumikokit-hello` - a compact browser-chrome style window: toolbar, nav
  buttons, address field with focus ring/caret/editing and status bar.
* `kumikokit-widgets` - walkthrough of the widget set: text views, lists,
  images, splits, dialogs, menus and timers.
* `kumikokit-gallery` - classic-modern widget gallery with buttons, inputs,
  selection controls, combo box, slider, progress bar, tabs, group boxes,
  tree/list/table specimens, menus, dialogs, tooltips, an icon-only toolbar
  row, ToolbarButton and document TabStrip specimens, and shell chrome. It
  installs `Theme::set_override(classic_modern_theme())` so the look is
  deterministic across backends.

## Install

`cmake --install build --prefix <prefix>` installs `kumikokit-core`, public
headers and the `KumikoKit` CMake package config. Consumers can then use
`find_package(KumikoKit)` and link `KumikoKit::kumikokit-core`. The installed
config looks up the pkg-config modules the build linked, including optional
`xcb-cursor`, `xcb-xkb` and `fontconfig` when they were used. See
[docs/versioning.md](docs/versioning.md) for the version rule and CMake
compatibility.

For a source or `FetchContent` build the same target name works, while
`kumikokit-core` remains available. Replace `<commit>` with a full commit hash
so builds do not change on their own:

```cmake
include(FetchContent)
FetchContent_Declare(kumikokit
  GIT_REPOSITORY https://pacyworld.dev/buenapp/kumikokit.git
  GIT_TAG <commit>)
set(KUMIKOKIT_BUILD_TESTS OFF)
set(KUMIKOKIT_BUILD_DEMOS OFF)
FetchContent_MakeAvailable(kumikokit)
target_link_libraries(my_app PRIVATE KumikoKit::kumikokit-core)
```

## License

BSD-2-Clause. See [LICENSE](LICENSE). Vendored Blend2D and AsmJit retain their
own zlib licenses under `third_party/`.
