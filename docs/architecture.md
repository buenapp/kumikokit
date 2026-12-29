# Kumiko Kit architecture

Kumiko Kit is an owner-drawn, cross-platform native UI framework in C++20.
The OS provides one native window per top-level object; all chrome inside the
window is rendered by the framework from a retained view tree.

## Principles

1. **One native object per platform**: the OS window. Everything inside is
   owner-drawn (the Chromium/Views model).
2. **Small surface**: chrome-scale controls, menus, dialogs, text and lists,
   not a general-purpose application toolkit.
3. **Permissive dependencies only**: zlib/BSD/MIT/MPL-compatible, static linking
   allowed. Currently vendored: Blend2D and AsmJit (zlib).
4. **Cross-platform parity**: FreeBSD, Linux, Windows, macOS and Haiku share
   the same widget, raster and app-loop layers; only platform seams differ.
5. **No platform awareness above the seam**: widgets and app code never branch
   on the OS.

## Layers

```
application views (include/kumikokit/ui)
        |
Kumiko Kit widgets, layout, theme, menus, dialogs
        |
raster: Blend2D canvas, image decode, text layout   (src/raster)
        |
platform backends: win32, xcb, wayland, cocoa, haiku (src/platform)
        |
loop services: portable LoopCore + per-backend hooks (src/core)
```

### Window and Canvas seam

* `kumiko::Window::create(WindowDesc, WindowDelegate&)` creates the native
  window; `WindowDesc` carries title, logical size, minimum size, PNG window
  icon and dialog/owner hints. `Window::set_title` changes the native title
  after creation; invalid UTF-8 and embedded NUL bytes become U+FFFD, Wayland
  shortens long titles at a UTF-8 boundary to fit its message limit, and the
  accessible window name follows the title.
* `WindowDelegate` receives `on_paint(Canvas&)`, `on_resize`, `on_mouse`,
  `on_key`, `on_close_requested`, accessibility snapshots and IME targets.
  `on_paint`, `on_resize`, `on_key`, `on_close_requested` and the `IMETarget`
  composition calls may close or delete the window. Backends check that it is
  still open before they use it again, and hold the canvas until `on_paint`
  returns. `Widget::set_on_close_request` runs before a user close is
  accepted; true lets the window close and false keeps it open. `Widget::close`
  closes without asking and `set_on_close` runs once after the window closes.
* `Canvas` works in logical DIP coordinates and provides rects, rounded rects,
  gradients, lines, text measurement/drawing, clip stacks, save/restore and
  translate. `FontSpec` combines size, bold, italic and monospace; all eight
  combinations use the platform's real faces in measuring and drawing. When an
  italic face is not installed, all backends fall back to a synthetically
  slanted upright face (Blend2D, Core Graphics, Haiku and Direct2D shear, or the
  upright DirectWrite format if italic creation fails), so drawing never fails.
  Native Direct2D/DirectWrite, Core
  Graphics/Core Text and Haiku BView/BFont canvases are the default on those
  platforms; Blend2D remains the portable raster fallback.
* `Image` decodes PNG/JPEG/BMP and wraps straight-alpha RGBA pixels via
  `Image::from_rgba()`; it also exports straight-alpha RGBA for platform APIs
  such as window icons.
* Events arrive in logical coordinates with platform virtual keys normalized
  to `kumiko::Key`; letter keys are uppercase on every backend. `KeyEvent.accel`
  is the platform shortcut modifier (Ctrl on Windows/X11/Wayland, Command on
  macOS/Haiku). `KeyEvent.repeat` marks repeated key-down events from a held
  key. `RootView::dispatch_key` drops the Space `Char` of a press whose handled
  `Down` moved focus, and the repeats of that held press until its `Up`.
* `MouseEvent.click_count` is 1 for a single press, 2 for double, 3 for
  triple, and continues with 4, 5, ... for further fast presses. It is 0 on
  `Up`, `Move`, `Leave` and `Wheel`; a hand-built `Down` left at 0 is treated
  as a single click. macOS uses `NSEvent.clickCount` (normalized per button)
  and Haiku uses the `B_MOUSE_DOWN` `clicks` field (also normalized per
  button). Win32, X11 and Wayland share a plain counter keyed by event time
  stamp (with 32-bit millisecond wraparound), position, button and window.
  Win32 uses `GetDoubleClickTime` and the DPI-scaled
  `SM_CXDOUBLECLK`/`SM_CYDOUBLECLK` rectangle centered on the first click;
  X11 reads `Net/DoubleClickTime` and `Net/DoubleClickDistance` from
  XSETTINGS; Wayland, and X11 without settings, use fixed defaults of 500 ms
  and 4 logical pixels. Win32 compares raw physical client pixels against the
  DPI-scaled metrics; X11 and Wayland compare logical pixels after scaling. A
  sequence restarts after a slow click, movement beyond the distance, another
  button, or another window.

### View tree

* `View` owns children, stores parent-relative bounds, optionally overrides
  `layout()`, paints recursively through `paint_tree` (translate + clip +
  z-order), and receives local mouse/key events.
* `RootView` owns the window-size root: dispatch of paint/mouse/key events,
  implicit pointer grab while a button is down, hover tracking, focus
  (`set_focus`, Tab/Shift-Tab traversal) and focus traps used by modal dialogs
  and overlays. Click counts are isolated per view: another widget or button
  restarts at 1, a press that closes a menu and is forwarded underneath
  arrives as a fresh single click, and `reset_click_count()` restarts the
  sequence after `TextArea` text replacement or blur only when that view was
  the last click target.
* `Widget` binds a `RootView` to a `Window` and keeps contents sized to the
  client area. `Widget::set_menu_bar` uses a native menu bar where supported
  and falls back to an owner-drawn bar; `show_context_menu`, `show_dialog` and
  `show_confirm` expose menu and modal surfaces.
* Damage tracking: `View::invalidate()` reports root-space bounds to
  `RootView`, which coalesces overlapping rectangles and clips the next paint
  pass to them. Damage and clip edges snap to pixel boundaries so retained
  fills do not leave seams.
* Pointer shapes: views can return a `CursorShape` while hovered or holding the
  mouse grab. `RootView` tracks the active shape and notifies `Widget`, which
  calls `Window::set_cursor`; Win32 (`IDC_SIZEWE`/`IDC_SIZENS`), XCB (EW/NS
  resize cursors via optional `xcb-cursor`) and Cocoa (`NSCursor` resize
  cursors) update the OS pointer. `SplitView` requests horizontal or vertical
  resize cursors over its divider strip and while dragging.
* `measure_ui_text` provides event-time text metrics using the same platform
  UI font as Canvas text, so hit-testing and caret placement never require a
  paint frame.

### Widgets

* Push controls: `Button` (text, default/primary emphasis, keyboard
  activation, optional leading icon), `IconButton` (vector glyph with
  accessible name and hover callback for tooltips), `ToolbarButton` (built-in,
  image or draw-callback icon with optional beside/below label, checkable and
  emphasized states), `CheckBox`, `RadioButton` and `Switch` with optional
  tri-state support on check boxes.
* Input and selection: `TextField` (editing, grapheme-aware caret/selection,
  clipboard, password masking, disabled state, IME composition), `TextArea`
  (multi-line UTF-8 editing with LF-normalized hard breaks, soft wrap,
  min/max line growth, vertical scrolling, word/line/page navigation, mouse
  selection using `MouseEvent.click_count` for double-click word and
  triple/continuing-click line selection (no private timing; text replacement
  and blur restart the sequence), clipboard, grouped bounded undo/redo,
  inline IME preedit, key hook, accessibility and `set_base_style` for an app
  font and optional text color (without a color text follows the theme;
  placeholder text keeps `theme.text_dim` when a color is set; disabled fields
  use the disabled theme color; font changes relayout every paragraph and keep
  the view position), logical line geometry and visible line queries, scroll
  to line, and caret/scroll plus line layout change callbacks (paint, height
  measurement and layout resizes never call apps directly; changes first seen
  there are posted to the event loop); shares `TextEditModel`
  text/caret/selection/history with
  `TextField`), `ComboBox`
  (in-window popup list overlay), `Slider`, `ProgressBar`, form `Tabs` and
  document `TabStrip` (application-owned closable/addable tabs, overflow
  scrolling, virtual accessibility children).
* Content: `Label`, `TextView` (multi-style wrapping rich text, grapheme
  selection, clickable links, copy, and `set_on_click` for a plain left click
  reporting a UTF-8 byte offset into the layout text; links take precedence,
  non-selectable views and empty text still report, points below the last line
  clamp to it, and the callback may change the text or destroy the view),
  `CodeView` (read-only monospace
  rich-text code surface with optional line-number gutter, padded wrapping
  layout, grapheme selection, Ctrl+C copy and Ctrl+A select all),
  `ImageView` (aspect-fit, alt-text a11y), `ListView` over a model with
  virtualized row recycling and variable row heights (optional lazy row
  height estimates, incremental append, insert, change and removal updates,
  first-visible-row anchoring and opt-in bottom pinning), `ScrollView` with
  wheel bubbling and scrollbar dragging.
* Tree rows: `ui/tree_row.h` provides `TreeStyle` presets
  (`classic_modern_style()`, `sharp_classic_style()`, `modern_style()`)
  and custom metrics, crisp or soft dotted connectors, boxed or chevron
  expanders, clipped/ellipsized labels, server/folder/key icons and an
  optional `TreeIconProvider` hook. `tree::native_icon_provider()` supplies
  cached OS folder icons from Win32 shell icons, macOS NSWorkspace, freedesktop
  icon themes on Unix, or the Haiku Tracker folder icon, with per-size/open-
  state caching and vector fallback when no icon is available. Providers can
  drop cached bitmaps through `TreeIconProvider::invalidate_cache()` (or
  `tree::refresh_native_icons()`); backends refresh automatically on X11
  XSETTINGS `Net/IconThemeName` changes (with a focus fallback when no
  XSETTINGS manager is present), Win32 theme/setting changes, macOS wake or
  appearance notifications and Haiku window activation.
* Layout/chrome: `SplitView` (draggable ratio, per-pane minimums),
  `GroupBox`, `Tooltip`, `Menu`/`MenuItem` model, `MenuBarView`, `MenuLayer`,
  `OverlayLayer`, `DialogLayer`, `show_confirm` and native confirm dialogs.

## App loop and embedding

* `src/core/loop_core.cpp` implements a portable timer heap and posted-task
  queue behind `kumiko::set_timer`, `cancel_timer` and `post_to_ui`.
* Each backend installs loop hooks: kqueue/`EVFILT_TIMER` on XCB/Wayland,
  a message-only window + `WM_TIMER`/`PostMessage` on Win32, a re-armed
  `CFRunLoopTimer` + main-queue dispatch on Cocoa, and `BMessageRunner` +
  app messages on Haiku.
* Host applications that own their loop can use `embed_init()` (Win32
  implemented; see `docs/event-loop-embedding.md`) to drive Kumiko via a
  wait-fd/deadline/pump surface instead of `kumiko::run()`.

## Theming

`kumiko::Theme` exposes a platform-neutral `ThemeColors` palette (chrome,
edge, text, text_dim, accent, selection, field, button states, classic-modern
bevel tokens, titlebar and danger colors). Each backend resolves the native
palette on first access:

* **Win32**: system colors (`GetSysColor`).
* **macOS**: `NSColor` roles.
* **Haiku**: `ui_color` roles with a fallback for headless use.
* **X11/Wayland**: built-in classic-modern fallback palette.

`Theme::set_override(classic_modern_theme())` installs the deterministic
classic-modern look: silver chrome, restrained 1 px bevels, steel-blue
accents, crisp pixel-snapped controls and rounded dialog cards. Apps and tests
can call `Theme::clear_override()` to return to the platform palette.

## Accessibility

`kumiko::a11y` defines a platform-neutral tree built on demand from the
view tree. Roles cover groups, buttons, check boxes, radio buttons,
switches, text fields, static text, lists and items, combo boxes, sliders,
progress bars, tab lists, tabs, dialogs, images and trees/tree items.
Nodes carry stable IDs, name/description/value, bounds, enabled/focused and
selection/check/expansion/editable/read-only/password/modal/default state,
an action bitmask (press, toggle, focus, set value, increment, decrement,
expand, collapse, select), numeric range metadata and UTF-8 text
selection/caret offsets. Password fields report no value or text selection
offsets. Dialog layers expose the `Dialog` role with optional accessible
name/description from `DialogLayer::Options` or setters, while text fields
and text areas take an explicit accessible name or fall back to the
placeholder. Widgets expose themselves through `View::a11y_*` overrides and
implement `View::a11y_perform` for actions; platform bridges dispatch
actions through `a11y::perform` and `WindowDelegate::on_a11y_action` back
into the live view tree.

* **Win32**: UI Automation fragment providers via `WM_GETOBJECT`, including
  invoke, toggle, selection item, range value, value and expand/collapse
  patterns, focus/hit-test recursion and rich control properties. Dialogs
  report `IsDialog`, and password text fields report `IsPassword` and
  notify changes.
* **macOS**: `NSAccessibilityElement` children sourced from the snapshot,
  with roles, values, ranges, help text, selection/expansion state and
  press/increment/decrement/value actions. Password text fields use the
  secure text field subrole and dialogs use the dialog subrole with modal
  state. Focusing into a dialog announces its name, localized role and
  description once on the window after the focus change settles; a dialog
  with neither name nor description stays silent and focus moves inside
  the dialog or back from a nested dialog do not repeat the announcement.
* **X11/Wayland**: AT-SPI2 bridge over libdbus when `dbus-1` is available.
  The process registers one application root, exposes the hierarchical
  accessible tree through `org.a11y.atspi.Accessible`, `Component`,
  `Action`, `Value`, `Text`, `EditableText` and `Cache` interfaces, and
  marshals actions to the UI thread with `post_to_ui`. Password fields use
  the `password text` role in the tree, cache and role-change property
  events, and dialogs expose the dialog role with name, description and
  modal state.
* **Haiku**: no system accessibility bridge yet.

Snapshot publishing, action dispatch and live change notifications are
implemented. Virtual-child controls such as `TabStrip` expose their tabs and
close/add/scroll buttons as separate accessibility elements and forward the
focused state to the selected tab.

## Clipboard, IME and notifications

* `Clipboard::instance()` exposes a flavor-oriented API (`text/plain`
  implemented) over CF_UNICODETEXT, X11 CLIPBOARD selection, wl_data_device,
  NSPasteboard and BClipboard. Drag-and-drop is API-shaped only.
* `IMETarget` implements inline preedit/commit composition and caret
  reporting: IMM32 on Win32, `NSTextInputClient` on macOS, `BInputMethod` on
  Haiku, and `text-input-v3` on Wayland. X11 IME is deferred. Wayland caches
  the last cursor rectangle sent to text-input-v3 so a `done` event with
  unchanged state does not trigger another commit loop, and applies a commit
  and a new preedit from the same batch in order.
* `kumiko::notify` sends best-effort OS notifications through notification
  helper/daemon APIs on Unix, `osascript` on macOS, `Shell_NotifyIcon` on
  Win32 and `BNotification` on Haiku; headless environments no-op.

## Opening links

`kumiko::open_url` (`include/kumikokit/url.h`) validates and normalizes links
once in shared code before any backend sees them: only http, https and mailto
(scheme matched case-insensitively), non-empty host without spaces for http
and https, a valid IPv6 address when the host is bracketed, valid UTF-8 and no
control characters are accepted; links are refused rather than trimmed or
repaired. Accepted links become plain ASCII: spaces, quotes and non-Latin
UTF-8 bytes are percent-encoded, brackets are encoded outside a valid IPv6
host, a second or later `#` becomes `%23`, and a `%` not followed by two hex
digits becomes `%25` while valid escapes stay as written. The optional
callback receives an empty success string or an error text and is posted to
the UI thread under the same loop-exit and app shutdown rules as the file
dialog. Unix runs `xdg-open` without a shell after searching PATH before fork,
passing the link as one argument, `/dev/null` as stdin and closing other
descriptors (`close_range` through `syscall` on Linux where available, with a
bounded descriptor loop as fallback); a detached helper thread blocks in
`waitpid` (ECHILD when SIGCHLD is ignored is success). Success is reported
after 3 seconds through a one-shot timer, or earlier when `xdg-open` exits 0;
exit status after the deadline is ignored, the child is still reaped, and app
exit does not wait for or kill a long-lived xdg-open. Win32 uses
`ShellExecuteExW` on an apartment-threaded worker thread; macOS uses
`NSWorkspace openURL:configuration:completionHandler:`; Haiku uses
`be_roster->Launch` with `application/x-vnd.Be.URL.<scheme>` on a worker
thread. Tests use a fake `xdg-open` on Unix PATH and an internal test hook on
the other platforms.

## Native file dialogs

`show_open_file_dialog` and `show_save_file_dialog`
(`include/kumikokit/file_dialog.h`) present native choosers and invoke the
caller's callback later on the UI thread via `post_to_ui` when the loop
executes posted tasks (callbacks still queued at loop exit are not guaranteed
to run). The save dialog never writes a file; its path may not exist yet. Only
one dialog of either kind can be open per process at a time, with the slot
reserved atomically on entry. Save suggestions are cleaned by one shared helper on every platform: the
folder prefix is dropped (slash always, backslash only on Windows), control
characters, newlines and `|` become `_` on every platform, and Windows
forbidden characters become `_` only on Windows, so the suggestion is a leaf
on every platform and use `initial_directory` for the start folder. Save
results append
`default_extension` with a shared helper after the native dialog closes, only
when the last path component has no dot (`.profile` and `archive.tar.gz` stay
unchanged; backslash is a path separator only on Windows), and set
`overwrite_unprompted` when that final path exists after an extension was
added or when a helper did not ask before replacing an unchanged existing
path. Win32 runs `GetOpenFileNameW` (`comdlg32`, `OFN_NOCHANGEDIR`; filter
patterns separated by `;` and `*` for all files; native modal loop inside the
call, then the callback is posted) and cleans the save suggestion before
`GetSaveFileNameW` with `OFN_OVERWRITEPROMPT`, `OFN_PATHMUSTEXIST` and
`OFN_NOCHANGEDIR`, ignoring a returned path that is not absolute so a quit
cannot report a selection. macOS uses an `NSOpenPanel` or `NSSavePanel` sheet
when a parent window exists and `beginWithCompletionHandler:` otherwise
(advisory `UTType` filters on open with `UTType.data` included so extensionless
files stay selectable; an empty-pattern group or complex pattern leaves types
unrestricted; the save panel leaves content types unrestricted and sets
`extensionHidden = NO` so NSSavePanel cannot append an extension of its own
and the Kit's default-extension rule applies uniformly); Haiku uses
`BFilePanel` open and save modes: open sends `B_REFS_RECEIVED`, save sends
`B_SAVE_REQUESTED` with `directory` and `name` (the cleaned leaf suggestion is
set with `SetSaveText`), and the panel itself confirms overwrite, while both
send `B_CANCEL` to a single process-lifetime `BHandler`
target on `be_app` that is never deleted during the run, so Kumiko's
`DispatchMessage` (which runs `loop_core().run_pending()` before forwarding to
the already-selected `BHandler*`) can never forward to a freed handler. A
unique `kk_dialog_token` field in the panel's `BMessage` template is copied by
`TFilePanel` into the confirmation and `B_CANCEL` messages; `MessageReceived`
only accepts messages whose token equals `current_token` while `busy`, so a
trailing cancel from dialog 1 cannot cancel dialog 2 even if opened from
callback 1. The matching message marks `busy = false` and moves the
`BFilePanel` pointer into `pending_panels` plus posts a task; the task claims
(erases) the wrapper from `pending_panels` before deleting it and invoking the
callback, so ownership of every wrapper is always tracked by either
`current_panel`, `pending_panels` or a local task claim. Shutdown cleanup
(invoked in `QuitRequested()` before `BApplication::QuitRequested()`'s
`_WindowQuitLoop` closes file-panel windows, in on-looper `Quit()`, after
`BApplication::Run()` returns and in `~KumikoApplication()`) atomically claims
`current_panel` and all `pending_panels` and deletes them on the looper
thread, clearing callback and leaving queued tasks with nothing to delete or
deliver (Haiku filters ignored). Unix backends
(XCB and Wayland) run one joinable worker thread per dialog that creates the
`pipe2(O_CLOEXEC)` pipe (fallback `pipe` + checked `fcntl` off Linux/BSD),
forks and `execv`s `zenity` or `kdialog` without a shell (save uses zenity
`--file-selection --save --confirm-overwrite`, which prompts on version 3 and
is harmless apart from a stderr warning on version 4, or kdialog
`--getsavefilename` with an absolute start path because kdialog parses its
start argument through `QUrl::fromUserInput`; Qt confirms overwrite in save
mode, so both helpers prompt; Unix save suggestions use the shared cleaned leaf
and keep a leading `-` from becoming an option; kdialog filter uses
`Label (pat1 pat2) | ...` groups matching kdialog's `|` to newline mapping and
Qt `setNameFilter`, sanitizing label delimiters and skipping patterns with
`|`, `;`, `\` or parens; zenity labels and patterns likewise exclude `|` in
the wrong field). Because the worker spawns the child itself and `s.worker`
is stored under the same mutex before the worker's startup gate opens,
process exit either blocks launch before fork or finds `s.worker` to join:
there is never an unpublished child. The worker is the sole caller of `kill`
and `waitpid` on that PID (`waitpid` `WNOHANG` with EINTR retry, never `kill`
after a terminal wait error), eliminating cross-thread PID-reuse signals.
It drains stdout non-blockingly (`poll` + `O_NONBLOCK` with `POLLNVAL` checks,
bounded passes at 64 KiB retained plus discard of excess) and finishes once
the direct child is reaped and available bytes drained, so a background
grandchild holding the pipe open does not block completion. The posted UI
completion clears `active`, joins the finished worker and then calls the
callback. An `atexit` handler (registered during static initialization before
`main` so concurrent first-launch `exit` cannot miss registration) sets
`shutting_down` and joins the worker;
workers kill any unreaped child themselves on shutdown and never post once
shutdown is observed (bounded 1 s shutdown reap budget). `loop_core()` and
dialog state are heap-allocated process-lifetime singletons, and
`LoopCore::post` has a strong guarantee (a throw means nothing was queued).
Helper exit status 0 yields the path with only the single trailing `\n`
removed (empty path, read failure or output over 64 KiB is reported as
error), exit status 1 means cancel (empty `path` and empty `error`), and other
exit codes, signals or `waitpid` failures report `error`.

## Window decorations

Native decorations are used wherever the platform provides them. Client-side
decorations are limited to Wayland, where xdg-decoration negotiation chooses
between server-side decorations (when the compositor requests them) and an
owner-drawn fallback frame. The fallback draws a 30 px title bar with a close
button and drag-to-move, a 1 px frame around the content and 4 px resize
edges, while preserving the content size across a decoration mode change.
macOS uses the native title bar; Win32 uses `WS_OVERLAPPEDWINDOW`; X11 uses
WM-provided decorations; Haiku uses `B_DOCUMENT_WINDOW`.

## Backend notes

### Win32
* Per-Monitor V2 DPI awareness with `WM_DPICHANGED` rescaling.
* Paint with the native Direct2D/DirectWrite canvas, straight into the
  `WM_PAINT` device context. When `KUMIKOKIT_WIN32_NATIVE_CANVAS` is off, a
  Blend2D image is presented with `StretchDIBits`.
* UTF-16 surrogate pairs assembled across `WM_CHAR`; legacy IME messages via
  IMM32; UIA fragment providers for accessibility. These need the UI thread
  in a single-threaded COM apartment; if the app initialized it as
  multithreaded, widgets are not exposed and a debug message says so.
* Native menus via HMENU + `WM_COMMAND`; owner-drawn context menus otherwise.
* Default UI font: `segoeui.ttf`.

### XCB
* Shared connection with per-window GC; present via `xcb_put_image` (32bpp
  ZPixmap into a 24-depth root-visual window).
* Keyboard via xkbcommon-x11 (server keymap), UTF-8 text decoded from keysyms.
* Scale from `Xft.dpi`; repaint on Expose/ConfigureNotify.
* Default font probe list covers common FreeBSD/Linux font paths.
* CLIPBOARD via an unmapped 1x1 owner window; large payloads transfer
  incrementally (INCR).

### Wayland
* `xdg-shell` toplevels, `wl_shm` double-buffered present,
  fractional-scale-v1 + viewport, xkbcommon keyboard, wl_pointer,
  text-input-v3 commit strings/preedit. Resizes allocate a new buffer set
  and retire the previous set until its buffers are released, so a
  compositor holding the current buffer cannot stall the first frame.
  An explicitly empty `WAYLAND_DISPLAY` falls back to `wayland-0`.
* xdg-decoration negotiation with an owner-drawn CSD fallback: title bar,
  close button, frame, resize edges and titlebar drag; compositor-selected
  server-side mode hides the fallback frame without changing content size.
  All pointer and surface listener slots are populated so optional protocol
  events (such as wheel axis_source/axis_stop) cannot abort the client.
* Synthetic-input test helper in `tools/wlinject` uses wlr virtual
  keyboard/pointer protocols.

### Cocoa
* `NSApplication`/`NSWindow`/custom `NSView` host; CoreGraphics image present;
  `NSPasteboard` clipboard; `NSTextInputClient` IME; `NSAccessibility` bridge;
  `CFRunLoopTimer` and GCD main-queue loop hooks. User Quit asks each open
  window in activation order and really closes each window that agrees; a
  refusal cancels termination and keeps the app running. `app::quit()` and
  closing the last window terminate without asking. With a text input focused,
  Command chords bypass the input context while no composition is active, and
  keys the input context turns into commands are forwarded once to the normal
  key path when no composition was active before or after the event; their
  function-key `Char` values (U+F700-U+F8FF) are dropped, while text delivered
  through `insertText:` is not filtered. A held Space repeat inserted through
  the input method is dropped when the original press moved focus. Compositions
  and dead keys stay with the input method.

### Haiku
* The `BApplication` thread is the UI thread: it runs every delegate call,
  timer, posted task and paint. Each `B_DOCUMENT_WINDOW` hosts one owner-drawn
  `BView` and has its own thread, which only queues events for the UI thread
  and draws the last finished frame. A window thread never waits for the UI
  thread, so the UI thread can lock a window without deadlocking.
* Every application message serves the whole queue, because `PostMessage`
  drops a wake-up when the port is full.
* Paint with the native `BView`/`BFont` canvas (Blend2D when
  `KUMIKOKIT_HAIKU_NATIVE_CANVAS` is off), copied to a bitmap that the window
  thread presents with `DrawBitmap`.
* The content view sets `B_INPUT_METHOD_AWARE` only while the delegate offers
  an `IMETarget`. Otherwise the input server opens its own input window and
  sends the result as key events, so apps without a text field still get text.
* The input method is told to stop when the app ends a composition: by moving
  the focus, by cancelling it, or when the window is deactivated or closed.
  Its later events are ignored until it starts a new session.
* Keyboard, clipboard and notifications are implemented. `BWindow` turns
  Command+X, C, V and A into editing messages; the view turns them back into
  key events, so shortcuts reach the app like any other key.
* `tests/haiku_threads_test.cpp` checks the threading with two live windows.

## Tests

Headless CTest targets build against `kumikokit-core` with no display server:

* `smoke_raster` exercises Blend2D raster, image output and the text path.
* `widgets_test` covers the view tree, focus rules, text editing/selection/
  password masking, theme overrides, accessibility snapshots/actions, loop core
  timers/posts, virtualized list measurement/recycling, rich text layout,
  menus/dialogs, split views, images, form controls, combo popups, tabs,
  sliders, tooltips, tree rows and input blocking.

`window_lifetime_test` needs a display and is skipped without one. It closes,
deletes and replaces real windows from inside `on_paint` and `on_resize`.
`input_lifetime_test` deletes windows and text fields from inside the key, input
method and close callbacks on Windows, macOS and Wayland, and checks that
confirmed text and the next composition both arrive. On Wayland it needs no
display: `wayland_test_server` plays the compositor and the input method. Run
both under AddressSanitizer to catch every use of something deleted.
