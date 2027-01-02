# Kumiko Kit roadmap

Kumiko Kit is an active pre-release framework. The core platform backends,
view system, widgets and app-loop services are implemented and covered by the
headless test suite.

## Implemented

* **Platforms**: Win32, X11/XCB, Wayland, macOS Cocoa and Haiku backends.
* **Core loop**: portable `LoopCore` timers and `post_to_ui`, caret blink, host
  embedding surface (Win32 implemented).
* **View tree**: layout, damage tracking, clipping, focus traversal/traps,
  pointer grab, hover tracking, wheel bubbling.
* **Widgets**: Button, IconButton, ToolbarButton, TextField (selection,
  clipboard, password masking, IME), TextArea (multi-line wrapping,
  scrolling, undo/redo, IME, custom base font and text color, visible
  logical line positions, scroll to line, caret/scroll and line layout
  notifications with resize delivery through the event loop), CheckBox,
  RadioButton, Switch, ComboBox, Tabs,
  document TabStrip (closable and addable tabs with overflow scrolling),
  ProgressBar, Slider, GroupBox, Tooltip, Label, TextView, ImageView,
  ScrollView, virtualized ListView, SplitView, and styleable tree-row
  helpers with native OS folder icons (Win32, macOS, Unix icon themes,
  Haiku Tracker) and an optional icon provider.
* **Chrome**: owner-drawn and native menus, submenus, context menus, overlay
  layers, modal dialogs, confirm dialogs and native confirm windows.
* **File dialogs**: `show_open_file_dialog` and `show_save_file_dialog`
  (`kumikokit/file_dialog.h`) with async UI-thread callbacks, a shared
  single-dialog slot, advisory filters, Kit-applied default extensions and
  unprompted-overwrite reporting across Win32 (`GetOpenFileNameW`,
  `GetSaveFileNameW`), macOS (`NSOpenPanel`, `NSSavePanel`), Haiku
  (`BFilePanel`) and Unix (zenity or kdialog spawned via fork/exec with a
  worker thread and `post_to_ui` result delivery).
* **Theming**: native palettes plus the deterministic `classic_modern_theme()`
  token set and widget styling.
* **Platform integration**: accessibility snapshot and Win32 UIA / macOS
  NSAccessibility bridges, clipboard, notifications, IME drivers (including
  IBus on X11), DPI scaling.
* **Build**: CMake install/export package (`find_package(KumikoKit)`), demo
  programs (`hello`, `widgets`, `gallery`) and headless CTest coverage.

## Next

* **Theming polish**: live OS appearance/dark-mode updates and expanded theme
  tokens for additional widget states.
* **Controls**: editable rich text, table/tree model helpers on top of
  `ListView`, calendar/date controls, tooltips with delay and placement
  policies.
* **Blocks**: charts is the first Block; a catalog on the website follows
  after it.
* **Known text-area cost**: typing in one 100,000 byte hard line takes about
  49 ms per character because the whole hard line is laid out again.
* **Accessibility**: AT-SPI bridge on X11/Wayland, live accessibility change
  notifications, and expanded keyboard navigation coverage.
* **Input**: fcitx on X11 and drag-and-drop backends (IBus over D-Bus is
  implemented on X11).
* **Rendering performance**: glyph atlas/cache, partial-present dirty regions
  where the platform supports them, and batched invalidation.
* **Packaging**: reproducible binary/source packages and broader CI coverage on
  all supported platforms.

## Compatibility

Kumiko Kit has no stable API promise yet; interfaces may change between
pre-release snapshots. Downstream fixes and new widgets should keep the
headless tests green on every platform.
