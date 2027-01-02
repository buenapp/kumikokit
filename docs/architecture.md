# Kumiko Kit architecture

Kumiko Kit is an owner-drawn, cross-platform native UI framework in C++20.
The OS provides one native window per top-level object; all chrome inside the
window is rendered by the framework from a retained view tree.

## Principles

1. **One native object per platform**: the OS window. Everything inside is
   owner-drawn (the Chromium/Views model).
2. **Small surface**: chrome-scale controls, menus, dialogs, text and lists,
   not a general-purpose application toolkit. Specialist controls live in
   [Blocks](blocks.md).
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
  It also receives window-local drag calls `on_drag(const DragInfo&)`,
  `on_drag_leave()` and `on_drop(const DropEvent&)`; closed or deleted
  windows get no further drag callbacks. On Windows only today
  it also receives `on_session_end_requested`,
  `session_end_block_reason` and `on_session_ending`. `on_paint`, `on_resize`,
  `on_key`, `on_close_requested` and the session-end callbacks may close or
  delete the window. Backends check that it is still open before they use it
  again, and hold the canvas until `on_paint` returns. Input-method target
  callbacks (`ime_composition_begin`, `update`, `commit`, `cancel`) may also
  delete the target or its window; backends check the window and re-fetch the
  target after each callback.
  `Widget::set_on_close_request` runs before a user close is accepted and
  before Windows asks about a sign-out or shutdown; true lets the window close
  or the session end and false keeps it open. On Windows the handler must
  answer at once: refuse and show any confirmation dialog instead of waiting
  inside it. `Widget::set_session_end_block_reason` sets the text Windows
  shows while a window refuses; empty leaves Windows' own text. A refusal
  registers a non-empty reason with `ShutdownBlockReasonCreate`; agreement,
  a cancelled session end or window destruction removes it. `on_session_ending`
  runs `on_close` directly before `WM_ENDSESSION` returns, and only when a
  close request handler is set. `Widget::close` closes without asking and
  `set_on_close` runs once after the window closes.
* `Canvas` works in logical DIP coordinates and provides rects, rounded rects,
  gradients, lines, text measurement/drawing, clip stacks, save/restore and
  translate. `FontSpec` combines size, bold, italic, monospace and an optional
  `FontFamily` handle; all eight size/weight/slant/spacing combinations use the
  platform's real faces in measuring and drawing. A `FontFamily` is an interned
  handle to a process-lifetime name table tried in order (ASCII
  case-insensitive, empty names dropped); only real installed family names
  count, not generic aliases such as `serif` or `monospace`. The first installed
  family wins; `monospace` then only affects tab stops, while bold and italic
  use the family's real faces (missing bold uses its nearest face, missing
  italic slants the upright face as before). If no listed family is installed,
  the default for that style is used and `monospace` still selects the default
  face. Missing characters use the system fallback on Windows, macOS and Haiku
  and the Kit default face for the same style on X11/Wayland; line height
  always comes from the chosen family. Measuring and drawing share one
  resolution path, and default text is unchanged. `font_family_installed()`
  reports real installed families; fonts installed while the app runs are seen
  after a restart.
  X11 and Wayland look families up with optional fontconfig (outline faces
  only; substitutes are rejected by checking the result family; collections and
  variable-font instance index bits are handled; with Blend2D a variable font
  is drawn in its default weight, so bold has no effect for a family that
  exists only as a variable font; loaded family faces are cached per process,
  and fontconfig initializes only on the first named lookup); without
  fontconfig every name counts as missing. Direct2D uses the DirectWrite
  system collection `FindFamilyName`, Core Graphics verifies
  `CTFontCopyFamilyName`, and Haiku enumerates families with
  `count_font_families` and checks `SetFamilyAndStyle` (missing answers are not
  cached before `BApplication` exists). Blend2D builds on Windows, macOS and
  Haiku with the native canvas off support the default font only and go away at
  1.0. Native Direct2D/DirectWrite, Core
  Graphics/Core Text and Haiku BView/BFont canvases are the default on those
  platforms; Blend2D remains the portable raster fallback.
* Paths: `Path` is a copyable, comparable list of move, line, cubic and close
  steps with non-finite input dropped and clean parts (recording rules in
  `path.h`). `Canvas::fill_path` and `stroke_path` are virtual with coarse
  fallbacks for custom canvases (each cubic flattened to 0.25 logical-unit
  flatness with depth limit 8; lines are never dropped; fill draws nonzero
  winding rows clipped to path bounds, one logical unit high up to 256 units
  of height and taller rows above that, in at most 256 rows covering the whole
  height). All four Kit canvases map points to device space without
  rounding, fill nonzero winding, stroke antialiased with round joins and butt
  caps and a device width of `width * scale` (at least 1 pixel), blend alpha
  once per call, and preserve pen, join, cap, fill rule and drawing mode.
  Direct2D creates one winding path geometry per call and one stroke style per
  factory; Core Graphics uses nonzero `CGContextFillPath` and clears the current
  path; Haiku uses `BShape` with nonzero fill rule and butt/round line mode;
  Blend2D uses `BLPath`. No existing widget uses paths.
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
  z-order), and receives local mouse/key events. Views accept drops by
  overriding `accepts_drop(const DragInfo&)` and receiving
  `on_drag_enter`, `on_drag_move`, `on_drag_leave` and `on_drop`.
* `RootView` owns the window-size root: dispatch of paint/mouse/key events,
  implicit pointer grab while a button is down, hover tracking, focus
  (`set_focus`, Tab/Shift-Tab traversal) and focus traps used by modal dialogs
  and overlays. Click counts are isolated per view: another widget or button
  restarts at 1, a press that closes a menu and is forwarded underneath
  arrives as a fresh single click, and `reset_click_count()` restarts the
  sequence after `TextArea` text replacement or blur only when that view was
  the last click target. Drag dispatch hit-tests the view under the pointer
  and walks parents until one accepts a kind the drag offers; an answer the
  drag does not offer counts as None. A drag sends enter, moves, then exactly
  one leave or drop, leaving the old target before entering a new one. Modal
  dialogs, overlays and blocked input stop a drag. The internal token API
  (`release_drag_drop`, `deliver_drop`, `fail_drop`, `discard_drop`) freezes
  the accepted target and local position at release so backends can read
  data asynchronously; a target hidden while a read is pending receives one
  `on_drag_leave` when hidden and its data is discarded, while removed or
  deleted targets and closed windows receive no callback. A second drag
  during a pending read is independent. `drop.h` defines `DropKind` (None,
  Files, Text), `DragInfo`
  and `DropEvent`; file drops list local absolute paths from local `file:`
  URIs (empty host, `localhost` or the local hostname, percent-decoded,
  rejecting bad escapes, NUL, relative paths, comments and other schemes or
  hosts, preserving system bytes and order; on Windows paths are UTF-8
  converted the way file dialogs convert them) and text drops replace invalid
  UTF-8 with U+FFFD. Reads are copy-only and capped at 64 MiB; X11 and Wayland
  read non-blockingly, while Windows and macOS read synchronously in
  `Drop`/`performDragOperation:` while the data object or pasteboard is valid.
  Reads fail with `on_drag_leave` after 5 s without progress, refusal,
  timeout, a failed read or an empty file list.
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
  paint frame. `text::Layout` draws a tab as space to the next tab stop and
  never passes a string containing a tab to text measurement or drawing.
  Stops start at each visual line's text edge and default to width 4: a
  monospace run uses tab width times the advance of `0` in its font, other
  fonts use tab width times the font size. A tab at a stop advances to the
  next stop; if the next stop is past the layout width, the tab takes the
  rest of the line and following text starts on the next line. A tab is one
  caret position with its laid-out width in selection, highlights and copy,
  and appears as its own tab fragment in `Layout::fragments()`.
  `Layout`, `TextView`, `CodeView` and `TextArea` expose `set_tab_width` and
  `tab_width`; single-line `Label` uses the default width 4. Other
  single-line controls still hand tabs to the platform canvas unchanged.
  `text::Style` also has an optional `background` and
  `background_full_line`. Backgrounds cover the full visual line height;
  neighboring fragments with the same background, tabs included, join into
  one rectangle, different backgrounds never merge and meet without gaps or
  overlap, and `background_full_line` fills each visual line the run is on
  from the left edge to the layout width with the first such run deciding
  the line color. Empty lines inside a full-line run fill, while a trailing
  newline does not fill the line after it. `Layout::draw_backgrounds` draws
  full-line and run backgrounds before highlights, selection and text, and
  paints translucent backgrounds once per area. `TextView`, `CodeView` and
  `Label` call it; `CodeView` starts full-line fills at the code edge and
  keeps the gutter clear. `Fragment` carries the background, so apps drawing
  from `fragments()` or calling `Layout::draw` call `draw_backgrounds`
  first. Without a background, output and cost are unchanged.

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
  and blur restart the sequence), byte-range search highlights drawn behind
  the selection and text (theme colors for all matches and the current one,
  visible without focus, hidden while disabled or composing, cleared before
  `on_changed` on any text change), clipboard, grouped bounded undo/redo,
  inline IME preedit, key hook, accessibility and `set_base_style` for an app
  font and optional text color (without a color text follows the theme;
  placeholder text keeps `theme.text_dim` when a color is set; disabled fields
  use the disabled theme color; font changes relayout every paragraph and keep
  the view position; tab stops follow the shared tab rule and keep text,
  selection, caret, undo, composition and view position), logical line
  geometry and visible line queries, scroll
  to line, and caret/scroll plus line layout change callbacks (paint, height
  measurement and layout resizes never call apps directly; changes first seen
  there are posted to the event loop); shares `TextEditModel`
  text/caret/selection/history with
  `TextField`), `ComboBox`
  (in-window popup list overlay), `Slider`, `ProgressBar`, form `Tabs` and
  document `TabStrip` (application-owned closable/addable tabs, overflow
  scrolling, virtual accessibility children).
* Content: `Label` (single-line tabs use the default stop width 4),
  `TextView` (multi-style wrapping rich text, grapheme
  selection with `set_selection` and caret-index highlight ranges, clickable
  links, copy, and `set_on_click` for a plain left click reporting a UTF-8
  byte offset into the layout text; links take precedence, non-selectable
  views and empty text still report, points below the last line clamp to it,
  and the callback may change the text or destroy the view; `Layout` converts
  byte offsets and caret indices in both directions; `set_tab_width` keeps
  text, selection and highlights),
  `CodeView` (read-only monospace
  rich-text code surface with optional line-number gutter, padded wrapping
  layout, grapheme selection, Ctrl+C copy, Ctrl+A select all and
  `set_tab_width` keeping the selection),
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
* Layout/chrome: `SplitView` (draggable ratio or fixed pane, per-pane minimums,
  divider-drag callback),
  `GroupBox`, `Tooltip`, `Menu`/`MenuItem` model, `MenuBarView`, `MenuLayer`,
  `OverlayLayer`, `DialogLayer`, `show_confirm` and native confirm dialogs.

## App loop and embedding

* `src/core/loop_core.cpp` implements a portable timer heap and posted-task
  queue behind `kumiko::set_timer`, `cancel_timer` and `post_to_ui`.
  `run_due_timers` removes one-shots and advances repeating deadlines before
  callbacks, rechecks each collected timer before running it, and leaves a
  timer out of `next_timer_delay` and platform re-arming while its own callback
  runs, so nested loops do not run that timer or spin on its deadline. The
  platform timer is armed after `run_due_timers` and by `set_timer` or
  `cancel_timer`. Order by deadline, rhythm and skipped beats are unchanged.
* Each backend installs loop hooks: kqueue/`EVFILT_TIMER` on XCB/Wayland,
  a message-only window + `WM_TIMER`/`PostMessage` on Win32, a re-armed
  `CFRunLoopTimer` + main-queue dispatch on Cocoa, and `BMessageRunner` +
  app messages on Haiku.
* The shared Unix loop stages dynamically collected descriptors, including
  the IBus D-Bus watches and address watcher, into the same kqueue or epoll
  wait as the platform connection and wake pipe. Readiness is reported after
  the wait and removed watches are forgotten before libdbus closes or reuses
  the descriptor. IBus setup, reconnects and key replies never poll or block
  the loop.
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
  NSPasteboard and BClipboard. Copy-only drag-and-drop is implemented on all
  backends: X11 and Wayland share the backend connection and `wl_data_device`
  with the clipboard, Win32 registers an `IDropTarget` per window, macOS
  registers dragged types on `KumikoView`, and Haiku handles `MouseMoved`
  drag messages and `MessageReceived` drops. Win32 `Drop` and macOS
  `performDragOperation:` read the data object or pasteboard synchronously
  while it is valid, the explicit exceptions to non-blocking reads, under the
  shared 64 MiB cap. Haiku resolves `refs` on the window thread and replies
  to nothing, so sources never move or delete data; its window thread never
  waits for the UI thread and there is no not-allowed drag pointer. The
  gallery's Drag & Drop area lists received paths and text.
* `IMETarget` implements inline preedit/commit composition and caret
  reporting: IMM32 on Win32, `NSTextInputClient` on macOS, `BInputMethod` on
  Haiku, `text-input-v3` on Wayland, and IBus over D-Bus on XCB when
  `libdbus-1` is available. The XCB IBus client sets up and reconnects
  asynchronously on the shared Unix loop, resolves `IBUS_ADDRESS`, the address
  file or watcher events, tracks the focused window and target, orders key
  requests with a one-second unresponsive fallback, delivers forwarded keys
  through the normal key path, reports caret rectangles in window pixels,
  resets on target or composition changes, and bypasses password targets.
  Right after creating a context it asks IBus to set `ClientCommitPreedit`
  through `org.freedesktop.DBus.Properties.Set` and accepts an error reply
  from older IBus. It reads the mode from `UpdatePreeditTextWithMode`: a
  plain `UpdatePreeditText` counts as mode 0. When the backend ends a
  composition on a left click or window focus loss, mode 1 commits the shown
  preedit into the old target at its old caret before the click or focus
  change, and mode 0 cancels; app-driven focus or text changes keep the
  view's cancellation, so the text is dropped. `Reset` and `FocusOut` are
  sent with replies and all InputContext signals are ignored until every
  barrier reply arrives, which keeps late commits and preedits from reaching
  another target on newer and older IBus; the barrier is cleared on service
  loss or reconnect. Password targets never receive commits composed elsewhere.
  Keys offered to IBus ask `note_ime_key` before queueing, preserve
  `KeyEvent.repeat` from press time through replies, timeouts and forwarded
  keys, and drop only an exact committed space from a suppressed held Space
  whose key touched no preedit. Without IBus or a focused target the XCB key
  path stays direct and unchanged. The shared `TextField` mouse handler does
  not cancel composition, so other platforms keep their existing behavior.
  Wayland caches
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
* Drag-and-drop registers a reference-counted `IDropTarget` per top-level
  window (`RegisterDragDrop`, revoked before the window is destroyed) and
  offers `CF_HDROP` and `CF_UNICODETEXT` as `TYMED_HGLOBAL`. Embedded child
  views do not register a drop target, so the host window keeps its drops.
  `DragEnter` only asks which formats exist; the effect is `DROPEFFECT_COPY`
  only when the source allows copy and the view accepts, otherwise
  `DROPEFFECT_NONE`. The target can outlive its window and then answers
  `DROPEFFECT_NONE`. Drops share the UIA single-threaded COM apartment
  requirement: on a multithreaded UI thread drops are off with one debug
  message and the rest of the window works. When the drop point differs from
  the last drag update, `Drop` asks the view again there; it then releases the
  target token before reading inside `Drop` while the data object is valid, an
  explicit exception to non-blocking reads; `GlobalSize` is checked before
  copying, file names are UTF-8 converted like the file dialog, and text ends
  at the first NUL or the end of the block. The shell `IDropTargetHelper` keeps
  Explorer's drag picture when it can be created; drops still work without it.
  Closing a window detaches the target and revokes the registration without
  calling the delegate.
* Native menus via HMENU + `WM_COMMAND`; owner-drawn context menus otherwise.
* Session end: `WM_QUERYENDSESSION` asks every top-level Kit window,
  including hidden, disabled and owned dialogs; embedded views and
  message-only helper windows are not asked. A refusal returns FALSE and
  registers a non-empty sanitized block reason (invalid UTF-8 and NUL become
  U+FFFD, capped below MAX_STR_BLOCKREASON); agreement, a cancelled session
  end and destruction remove it. `WM_ENDSESSION` TRUE calls `on_session_ending`
  synchronously before it returns; FALSE closes nothing. All `lParam` flags
  take the same path.
* Default UI font: `segoeui.ttf`. Named families resolve through the
  DirectWrite system font collection (`FindFamilyName`); the Blend2D fallback
  with the native canvas off uses the default font only.

### XCB
* Shared connection with per-window GC; present via `xcb_put_image` (32bpp
  ZPixmap into a 24-depth root-visual window).
* Keyboard via xkbcommon-x11 (server keymap), UTF-8 text decoded from keysyms.
  With `xcb-xkb`, the backend selects XKB `NewKeyboardNotify` for key code
  changes and `MapNotify` for key types, symbols, the modifier map and virtual
  modifiers on the core keyboard. A matching event only marks the keymap
  stale; the next key event rebuilds keymap and state before translating it,
  so a burst of layout changes rebuilds once and keys already queued before
  the change keep the old layout. A failed rebuild keeps the old keymap and
  state pair and tries again at the next change. StateNotify is not selected:
  modifiers and group come from every key event's state. Held keys follow
  each event's state unless the keymap was rebuilt after the press; then
  repeats and releases keep the pressed key, and focus loss still clears held
  keys. IBus requests carry the keyval from their event, and a forwarded key
  uses the old keyval for text when the layout changed since it was queued;
  layout changes do not cancel a composition. Without an input method the
  backend does not compose dead keys itself; a dead key delivers its keysym
  and the next key is not combined with it. Without `xcb-xkb` at build time
  the keymap is read once at connect and X11 key behavior is unchanged.
* Scale from `Xft.dpi`; repaint on Expose/ConfigureNotify.
* Default font probe list covers common FreeBSD/Linux font paths. Named font
  families (also used by Wayland) resolve through optional fontconfig, linked
  when the `fontconfig` pkg-config module is found and lazy-initialized on the
  first named lookup; without it named families are missing and defaults are
  used. Outline faces only, verified against the result family and loadable by
  Blend2D; family faces are cached per process. Blend2D builds with the native
  canvas off on Windows, macOS and Haiku use the default font only.
* CLIPBOARD via an unmapped 1x1 owner window; large payloads transfer
  incrementally (INCR). One event-mask calculation combines the XSETTINGS
  window, outgoing clipboard transfers and drag-source watches, so one window
  can serve several roles without losing events.
* XDND version 5: every Kit window advertises `XdndAware` (version 5),
  handles sources down to version 3, reads `XdndTypeList` when more than
  three types are offered, answers every position with an empty-rectangle
  `XdndStatus` accepting only `XdndActionCopy`, and prefers `text/uri-list`,
  `UTF8_STRING` then `text/plain;charset=utf-8`. `XdndSelection` reads run on
  the shared event loop through a per-read hidden requestor window and
  property, including INCR chunks, with a 5 s no-progress timer and 64 MiB
  cap; `XdndFinished` reports success or failure for every drop. Source
  windows are watched for destruction, and closing a target window cancels
  its pending reads.
* IBus input method over D-Bus through the shared Unix loop's staged
  descriptors: ordered key queue, preedit/commit/forwarded-key signals, focus
  and cursor tracking, password bypass and event-driven reconnect. The client
  sets `ClientCommitPreedit`, tracks the preedit mode, commits mode 1 preedit
  into the old target at the old caret before a left click or focus loss, and
  ignores signals until the replies to `Reset` and `FocusOut` arrive. The
  target's commit or cancel callback may delete the window, so the backend
  rechecks it before continuing.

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
* Drag-and-drop shares the clipboard's `wl_data_device`. Drag offers declare
  copy only while accepted and none while refused (`set_actions` is repeated
  only when that changes), prefer `text/uri-list` for files and
  the text flavors for text, and use the `wl_surface` from enter with the CSD
  title bar/frame excluded from content positions. Dropped data is read
  through a non-blocking pipe watched by the shared loop alongside timers
  and other descriptors; `finish` is sent only after a successful read and
  only for offers at version 3 or newer. Closing a target surface cancels its
  pending reads and destroys the offer cleanly.
* Synthetic-input test helper in `tools/wlinject` uses wlr virtual
  keyboard/pointer protocols.

### Cocoa
* `NSApplication`/`NSWindow`/custom `NSView` host; CoreGraphics image present;
  named families use Core Text with `CTFontCopyFamilyName` verification, and
  the Blend2D fallback with the native canvas off uses the default font only;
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
* `KumikoView` registers for `NSPasteboardTypeFileURL` and
  `NSPasteboardTypeString` and handles `NSDraggingDestination` with
  `wantsPeriodicDraggingUpdates` NO. It returns `NSDragOperationCopy` only
  when the source mask contains copy and the view accepts; flipped-view
  coordinates match the mouse path. File drops resolve file reference URLs and
  use file-system representation bytes; non-file URLs and file promises are
  ignored. When the drop location differs from the last drag update,
  `performDragOperation:` asks the view again there; it then releases the
  target token and reads the pasteboard while it is valid, the same explicit
  exception to non-blocking reads as Windows, under the shared 64 MiB cap.
  `draggingEnded:` ends an active target with one leave; a closing window
  clears drag state without calling the delegate, and a window hidden or
  covered by a sheet or modal panel refuses drags.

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
  thread presents with `DrawBitmap`. Named families enumerate installed BFont
  families and styles and check `SetFamilyAndStyle`; before a `BApplication`
  exists named families use the existing Blend2D fallback exception without
  caching a missing answer.
* The content view sets `B_INPUT_METHOD_AWARE` only while the delegate offers
  an `IMETarget`. Otherwise the input server opens its own input window and
  sends the result as key events, so apps without a text field still get text.
* The input method is told to stop when the app ends a composition: by moving
  the focus, by cancelling it, or when the window is deactivated or closed.
  Its later events are ignored until it starts a new session.
* Keyboard, clipboard and notifications are implemented. `BWindow` turns
  Command+X, C, V and A into editing messages; the view turns them back into
  key events, so shortcuts reach the app like any other key.
* Drag-and-drop uses the dragged `BMessage` in `MouseMoved` for enter, move
  and leave, with drag and mouse events delivered together and moves merged
  like pointer moves; messages with neither `refs` nor `text/plain` start no
  drag, and `WasDropped()` messages in `MessageReceived` run before the
  shortcut and editing codes, whatever their `what`; `DropPoint()` converts
  from the screen into the content view below the menu bar. The window thread
  keeps only the fields' existence for hover, resolves `refs` to paths without
  following links and skips missing refs, and snapshots `text/plain` for a
  drop, then hands them to the UI thread through `push_event`. The UI thread
  asks the target again at the drop position, releases the token and delivers
  or fails. `on_drag_leave` runs only while a drag is open; closing a window
  clears drag state without calling the delegate. No reply is sent, so the
  source cannot delete or move data. There is no drag answer or not-allowed
  pointer, and the window thread never waits for the UI thread.
* `kumiko::quit()` ends `run()` without asking Kumiko windows or
  application-owned `BWindow`s, so close-request handlers cannot refuse it.
  A `B_QUIT_REQUESTED` request to the application still asks each window in
  turn and the first refusal keeps the app running; closing a single window
  is unchanged. Before `run()`, `quit()` only records the request for the
  first loop pass. An open file panel is shut down on the looper thread in
  `Quit()` before the base class exits and drops its callback.
* `tests/haiku_threads_test.cpp` checks the threading with two live windows
  and `quit()` behavior, including system quit requests, closing the last
  window and application-owned `BWindow`s.

## Tests

Headless CTest targets build against `kumikokit-core` with no display server:

* `smoke_raster` exercises Blend2D raster, image output and the text path.
* `widgets_test` covers the view tree, focus rules, text editing/selection/
  password masking, theme overrides, accessibility snapshots/actions, loop core
  timers/posts, virtualized list measurement/recycling, rich text layout,
  menus/dialogs, split views, images, form controls, combo popups, tabs,
  sliders, tooltips, tree rows and input blocking.
* `tab_stops_test` covers tab stop spacing, stops at visual line edges,
  wrapping, caret/selection/highlight edges, `Label`, view tab width state,
  and spies checking that no tab reaches text measurement or drawing.
* `run_background_test` covers run and full-line backgrounds, joining,
  drawing order, translucent fills, fractional raster edges, copy/move and
  tab width changes, and unchanged output without backgrounds.
* `drop_test` covers shared target selection through parents, enter/move/
  leave/drop order, unsupported answers, nested and scrolled positions,
  modal/popup/blocked input, callback lifetimes and deletion, URI-list and
  text decoding, and asynchronous pending drop tokens including concurrent
  drops and target hiding/removal.

`xcb_drop_test` needs X11 and uses a second X connection as the drag source
for XDND v3-v5, type lists, empty-rectangle status, INCR, deadline, cap,
failure/concurrency and source/target close cases. `wayland_drop_test` uses
`wayland_test_server` (also run with a version 2 data device manager as
`wayland_drop_legacy_test`) for offers, copy-only actions, title-bar
rejection, slow and never sources, cap, concurrent drops, window close and
raw delegates, while keeping the clipboard working on the same device.
`window_lifetime_test` needs a display and is skipped without one. It closes,
deletes and replaces real windows from inside `on_paint` and `on_resize`.
`win32_session_end_test` sends `WM_QUERYENDSESSION` and `WM_ENDSESSION` to real
Windows windows and checks the block reason with `ShutdownBlockReasonQuery`.
`input_lifetime_test` deletes windows and text fields from inside the key, input
method and close callbacks on Windows, macOS and Wayland, and checks that
confirmed text and the next composition both arrive. On Wayland it needs no
display: `wayland_test_server` plays the compositor and the input method.
`xcb_layout_test` (modes `usde`, `burst`, `held`, `repeat`, `groups`,
`ctrl`, `plain_dead` and `failure`) changes the layout with `setxkbmap` while
an X11 window is open and checks rebuilt characters, one rebuild for a burst,
held-key releases and repeats, group switching before and after a change,
Ctrl shortcuts, the no-input-method dead key result and failed rebuilds.
`xcb_ibus_review_test` modes `layout_dead`, `layout_compose` and
`layout_forward` cover the IBus dead acute keyval, commit text, composition
survival and forwarded old-keyval text. These tests restore the original
layout and skip with 77 when `setxkbmap` is missing.
`xcb_ibus_test` and `xcb_ibus_review_test` run real X11 windows under Xvfb
against a fake IBus service on a private D-Bus session, covering key
repetition, held-Space commit filtering, `TextArea` preedit/commit/caret,
preedit commit modes across clicks and focus changes, late-signal barriers,
reconnect and callback-deletion lifetimes. Run these suites under
AddressSanitizer to catch every use of something deleted.
