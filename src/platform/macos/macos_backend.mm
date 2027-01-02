// Kumiko Kit macOS platform backend — NSApplication/NSWindow/NSView (Cocoa).
//
// Everything runs on the main thread: kumiko::run() is [NSApp run], window
// hooks arrive on the AppKit main loop. Logical units are points; the
// backing scale factor (Retina) maps them to physical pixels for the
// canvas bitmap, presented as a CGImage. The native Core Graphics canvas
// is the default; KUMIKOKIT_MACOS_NATIVE_CANVAS off restores the Blend2D
// image (PRGB32 == premultiplied BGRA little-endian ==
// kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little).
// The content view is isFlipped=YES so both event coordinates and the
// raster use the top-left origin every other backend uses.
// Keyboard: named keys map from hardware keyCodes (stable Carbon kVK
// scancodes); other printable keys take the unmodified character uppercased,
// matching win32. Command is reported as accel (the platform shortcut
// modifier), Option as alt — see events.h.

#import <Cocoa/Cocoa.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../core/app_loop.h"
#include "../../core/drop_host.h"
#include "../../core/drop_utils.h"
#if KUMIKOKIT_MACOS_NATIVE_CANVAS
#include "../../raster/cg_canvas.h"
#else
#include "../../raster/blend2d_canvas.h"
#endif
#include "../../raster/platform_text.h"
#include "kumikokit/app.h"
#include "kumikokit/measure.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/window.h"
#include "../window_title.h"
#include "macos_drop.h"

namespace {

bool g_quit_skip_close_requests = false;
bool g_quit_closing_windows = false;

}  // namespace

namespace kumiko {
namespace {

struct MacState {
  NSApplication* app = nil;
  std::atomic<int> window_count{0};
  uint64_t next_window_id = 1;
};

MacState g;

// Loop services (M8.1): one CFRunLoopTimer re-armed to the nearest LoopCore
// deadline; post_to_ui marshals via the main dispatch queue.
CFRunLoopTimerRef g_loop_timer = nil;

void on_loop_timer(CFRunLoopTimerRef, void*) {
  detail::loop_core().run_due_timers(std::chrono::steady_clock::now());
}

void arm_loop_timer(std::optional<std::chrono::milliseconds> delay) {
  if (g_loop_timer) {
    CFRunLoopTimerInvalidate(g_loop_timer);
    CFRelease(g_loop_timer);
    g_loop_timer = nil;
  }
  if (delay) {
    CFRunLoopTimerContext ctx = {};
    g_loop_timer = CFRunLoopTimerCreate(
        nullptr, CFAbsoluteTimeGetCurrent() + delay->count() / 1000.0, 0, 0,
        0, &on_loop_timer, &ctx);
    CFRunLoopAddTimer(CFRunLoopGetMain(), g_loop_timer, kCFRunLoopCommonModes);
  }
}

uint32_t vk_from_keycode(unsigned short key_code, NSString* unmodified) {
  switch (key_code) {
    case 0x24: return kKeyEnter;       // kVK_Return
    case 0x30: return kKeyTab;         // kVK_Tab
    case 0x31: return kKeySpace;       // kVK_Space
    case 0x33: return kKeyBackspace;   // kVK_Delete
    case 0x35: return kKeyEscape;      // kVK_Escape
    case 0x75: return kKeyDelete;      // kVK_ForwardDelete
    case 0x7B: return kKeyLeft;        // kVK_LeftArrow
    case 0x7C: return kKeyRight;       // kVK_RightArrow
    case 0x7D: return kKeyDown;        // kVK_DownArrow
    case 0x7E: return kKeyUp;          // kVK_UpArrow
    case 0x73: return kKeyHome;        // kVK_Home
    case 0x77: return kKeyEnd;         // kVK_End
    case 0x74: return kKeyPageUp;      // kVK_PageUp
    case 0x79: return kKeyPageDown;    // kVK_PageDown
    default: break;
  }
  if ([unmodified length] > 0) {
    unichar c = [unmodified characterAtIndex:0];
    if (c >= 'a' && c <= 'z') c -= 0x20;
    return c;
  }
  return 0;
}

// Stops when `still_open()` is false: each event may delete the window and
// the delegate with it.
template <typename StillOpen>
void decode_utf8_chars(NSString* str, bool shift, bool filter_function_keys,
                       WindowDelegate& delegate, StillOpen still_open) {
  const char* p = [str UTF8String];
  if (!p) return;
  const char* end = p + strlen(p);
  while (p < end && still_open()) {
    uint8_t b0 = static_cast<uint8_t>(*p);
    int len = b0 < 0x80 ? 1 : b0 < 0xC0 ? 0 : b0 < 0xE0 ? 2 : b0 < 0xF0 ? 3 : 4;
    if (len == 0 || p + len > end) {
      ++p;
      continue;
    }
    char32_t cp =
        b0 & (len == 1 ? 0x7F : len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
    for (int i = 1; i < len; ++i) cp = (cp << 6) | (p[i] & 0x3F);
    p += len;
    const bool function_key =
        filter_function_keys && cp >= 0xF700 && cp <= 0xF8FF;
    if (cp >= 0x20 && cp != 0x7F && !function_key)
      delegate.on_key({KeyKind::Char, cp, 0, false, false, shift});
  }
}

}  // namespace

class MacWindow;
MacWindow* mac_window_by_id(uint64_t id);
void mac_window_created(MacWindow* window);
void mac_window_closed(MacWindow* window);
void mac_window_activated(MacWindow* window);
void mac_window_scale_changed(MacWindow* window);

}  // namespace kumiko

// --- Objective-C objects (outside any C++ namespace) ----------------------

@class KumikoAXElement;

namespace {

// One keyDown in progress. Local to keyDown: nested key events save and
// restore the outer note, and the note never outlives the event.
struct KumikoKeyDownNote {
  bool command = false;
  bool text_delivered = false;
  bool ime_touched = false;
  bool drop_space_repeat = false;
  KumikoKeyDownNote* previous = nullptr;
};

}  // namespace

// kAXMenuItemMarkCharAttribute from HIServices; VoiceOver reads this legacy
// attribute to announce checked menu items.
static NSString* const kKumikoAXMenuItemMarkCharAttribute =
    @"AXMenuItemMarkChar";

using KumikoMacA11yPostHook = void (*)(void* context, void* element,
                                       void* notification, void* user_info);

namespace {

KumikoMacA11yPostHook g_mac_a11y_post_hook = nullptr;
void* g_mac_a11y_post_hook_context = nullptr;

void post_ns_a11y_notification_with_user_info(
    id element, NSString* notification, NSDictionary* user_info) {
  if (g_mac_a11y_post_hook) {
    g_mac_a11y_post_hook(g_mac_a11y_post_hook_context,
                         (__bridge void*)element,
                         (__bridge void*)notification,
                         (__bridge void*)user_info);
  }
  NSAccessibilityPostNotificationWithUserInfo(element, notification,
                                              user_info);
}

void post_ns_a11y_notification(id element, NSString* notification) {
  if (g_mac_a11y_post_hook) {
    g_mac_a11y_post_hook(g_mac_a11y_post_hook_context,
                         (__bridge void*)element,
                         (__bridge void*)notification, nullptr);
  }
  NSAccessibilityPostNotification(element, notification);
}

const kumiko::a11y::Node* find_focused_node(const kumiko::a11y::Node& node) {
  if (node.focused) return &node;
  for (const auto& child : node.children) {
    if (const auto* found = find_focused_node(child)) return found;
  }
  return nullptr;
}

const kumiko::a11y::Node* find_dialog_for_node(
    const kumiko::a11y::Node& node, uint64_t target,
    const kumiko::a11y::Node* dialog) {
  if (node.role == kumiko::a11y::Role::Dialog) dialog = &node;
  if (node.id == target) return dialog;
  for (const auto& child : node.children) {
    if (const auto* found = find_dialog_for_node(child, target, dialog))
      return found;
  }
  return nullptr;
}

}  // namespace

extern "C" void kumiko_mac_a11y_set_post_hook_for_test(
    KumikoMacA11yPostHook hook, void* context) {
  g_mac_a11y_post_hook = hook;
  g_mac_a11y_post_hook_context = context;
}

@interface KumikoView : NSView <NSTextInputClient, NSDraggingDestination>
- (instancetype)initWithOwner:(kumiko::MacWindow*)owner
                     windowId:(uint64_t)windowId;
- (void)detach;
// NO once the owner has closed or been deleted.
- (BOOL)attached;
- (void)leaveDrag;
- (NSDragOperation)dragUpdate:(id<NSDraggingInfo>)sender;
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender;
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender;
- (void)draggingExited:(id<NSDraggingInfo>)sender;
- (void)draggingEnded:(id<NSDraggingInfo>)sender;
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender;
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender;
- (void)concludeDragOperation:(id<NSDraggingInfo>)sender;
- (BOOL)wantsPeriodicDraggingUpdates;
- (BOOL)performA11yAction:(uint64_t)id
                   action:(kumiko::a11y::Action)action
                    value:(NSString*)value
                   number:(double)number;
- (void)postA11yChanges:(const std::vector<kumiko::a11y::ChangeEvent>*)events;
- (void)scheduleDialogAnnouncementForNode:(uint64_t)nodeId
                                     tree:(const kumiko::a11y::Node&)tree;
- (BOOL)a11yDialogHoldsFocus:(uint64_t)dialogId;
- (void)refreshA11yElements;
- (void)ensureA11yElementsFresh;
- (void)refreshA11yElementsFromTree:(const kumiko::a11y::Node&)tree;
- (KumikoAXElement*)reconcileA11yNode:(const kumiko::a11y::Node&)node
                               parent:(id)parent
                                 seen:(std::unordered_set<uint64_t>*)seen;
- (KumikoAXElement*)a11yElementWithId:(uint64_t)nodeId;
- (void)beginA11yRetirementBatch;
- (void)retireA11yElement:(KumikoAXElement*)element;
- (void)invalidateAllA11yElements;
- (id)a11yTopParent;
@end

// Vends one a11y::Node from the view-tree snapshot as an AX element.
@interface KumikoAXElement : NSAccessibilityElement
- (instancetype)initWithNode:(const kumiko::a11y::Node&)node
                      inView:(KumikoView*)view
                      parent:(id)parent;
- (void)updateWithNode:(const kumiko::a11y::Node&)node parent:(id)parent;
- (void)invalidateA11y;
- (KumikoView*)a11yView;
- (uint64_t)a11yNodeId;
- (BOOL)a11yIsTab;
- (BOOL)a11yIsPassword;
- (size_t)a11yIndexInSet;
@end

@interface KumikoWindowDelegate : NSObject <NSWindowDelegate>
- (instancetype)initWithOwner:(kumiko::MacWindow*)owner;
- (void)detach;
@end

@interface KumikoAppDelegate : NSObject <NSApplicationDelegate>
- (NSApplicationTerminateReply)applicationShouldTerminate:
    (NSApplication*)sender;
- (void)refreshNativeIcons:(NSNotification*)note;
@end

// Target for framework-built NSMenuItems; forwards representedObject
// ids to the C++ MenuHandler registered with set_native_menu_bar.
@interface KumikoMenuTarget : NSObject
- (void)menuAction:(NSMenuItem*)sender;
@end

namespace kumiko {

// The app-global handler for the native menu bar (mainMenu is shared
// by all windows; the last set_menu_bar wins — fine for single-window
// apps like chat).
MenuHandler& app_menu_handler() {
  static MenuHandler handler;
  return handler;
}

// Recursively builds an NSMenu from the menu model. Item shortcuts are
// display-only on other platforms; on macOS they are not bound here
// either — accelerator keys stay app-side KeyEvent handling.
NSMenu* build_ns_menu(const std::vector<MenuItem>& items, id target) {
  NSMenu* menu = [[NSMenu alloc] init];
  for (const MenuItem& item : items) {
    if (item.separator) {
      [menu addItem:[NSMenuItem separatorItem]];
      continue;
    }
    NSMenuItem* mi = [[NSMenuItem alloc]
        initWithTitle:[NSString stringWithUTF8String:item.label.c_str()]
               action:@selector(menuAction:)
        keyEquivalent:@""];
    [mi setTarget:target];
    [mi setRepresentedObject:@(item.id)];
    [mi setEnabled:item.enabled ? YES : NO];
    [mi setState:item.checked ? NSControlStateValueOn
                              : NSControlStateValueOff];
    if (!item.submenu.empty())
      [mi setSubmenu:build_ns_menu(item.submenu, target)];
    [menu addItem:mi];
  }
  return menu;
}

class MacWindow final : public Window {
 public:
  MacWindow(const WindowDesc& desc, WindowDelegate& delegate)
      : delegate_(delegate) {
#if !KUMIKOKIT_MACOS_NATIVE_CANVAS
    canvas_->set_default_font_path(platform::default_ui_font_path());
#endif
    id_ = g.next_window_id++;
    w_ = desc.width;
    h_ = desc.height;

    NSRect frame = NSMakeRect(60, 60, desc.width, desc.height);
    NSWindowStyleMask style = NSWindowStyleMaskTitled |
                              NSWindowStyleMaskClosable |
                              NSWindowStyleMaskMiniaturizable |
                              NSWindowStyleMaskResizable;
    win_ = [[NSWindow alloc] initWithContentRect:frame
                                       styleMask:style
                                         backing:NSBackingStoreBuffered
                                           defer:NO];
    // ARC owns this reference. AppKit's default releasedWhenClosed=YES would
    // release the window a second time when it closes, freeing it while the
    // close animation still references it.
    [win_ setReleasedWhenClosed:NO];
    apply_title(platform::sanitize_window_title(desc.title));
    [win_ setColorSpace:[NSColorSpace sRGBColorSpace]];

    view_ = [[KumikoView alloc] initWithOwner:this windowId:id_];
    [win_ setContentView:view_];
    delegate_obj_ = [[KumikoWindowDelegate alloc] initWithOwner:this];
    [win_ setDelegate:delegate_obj_];
    [win_ center];
    ++g.window_count;
    mac_window_created(this);
  }

  ~MacWindow() override {
    close();
    mac_window_closed(this);
    // The delegate may delete this window from any callback, with AppKit
    // still inside a method of these objects. Release them after the event.
    NSWindow* const win = win_;
    KumikoView* const view = view_;
    KumikoWindowDelegate* const delegate_obj = delegate_obj_;
    dispatch_async(dispatch_get_main_queue(), ^{
      (void)[win self];
      (void)[view self];
      (void)[delegate_obj self];
    });
  }

  void show() override {
    if (!win_) return;
    shown_ = true;
    mac_window_activated(this);
    [win_ makeKeyAndOrderFront:nil];
    [g.app activateIgnoringOtherApps:YES];
    [win_ makeFirstResponder:view_];  // key events without a first click
  }

  void close() override {
    if (!win_ || closed_) return;
    force_close_ = true;
    [win_ close];  // AppKit answers with windowWillClose: -> window_closed()
  }

  void set_title(std::string_view title) override {
    if (!win_ || closed_) return;
    const std::string clean = platform::sanitize_window_title(title);
    if (clean == title_) return;
    apply_title(clean);
  }

  bool is_open() const { return win_ && !closed_; }
  NSWindow* native_window() const { return win_; }
  uint64_t id() const { return id_; }

  bool can_accept_drop() const {
    if (!is_open()) return false;
    if (![win_ isVisible]) return false;
    if ([win_ attachedSheet] != nil) return false;
    if (NSApp.modalWindow != nil && NSApp.modalWindow != win_) return false;
    return true;
  }

  DropKind drag_update(const DragInfo& info) {
    return delegate_.on_drag(info);
  }
  void drag_leave() { delegate_.on_drag_leave(); }
  void drag_drop(const DropEvent& event) { delegate_.on_drop(event); }
  bool drop_hooks(detail::DropHostHooks* out) {
    return detail::drop_host_for(&delegate_, out);
  }

  void invalidate() override { [view_ setNeedsDisplay:YES]; }

  void set_cursor(CursorShape shape) override {
    switch (shape) {
      case CursorShape::ResizeHorizontal:
        [[NSCursor resizeLeftRightCursor] set];
        break;
      case CursorShape::ResizeVertical:
        [[NSCursor resizeUpDownCursor] set];
        break;
      default:
        [[NSCursor arrowCursor] set];
        break;
    }
  }

  Size client_size() const override {
    return {static_cast<float>(w_), static_cast<float>(h_)};
  }

  float scale_factor() const override {
    return win_ ? static_cast<float>([win_ backingScaleFactor]) : 1.0f;
  }

  bool supports_native_menu_bar() const override { return true; }

  void set_native_menu_bar(std::vector<Menu> menus,
                           MenuHandler handler) override {
    app_menu_handler() = std::move(handler);
    static KumikoMenuTarget* target = [[KumikoMenuTarget alloc] init];

    NSMenu* menubar = [[NSMenu alloc] init];
    // The Apple menu (first item) keeps Quit/Cmd+Q.
    NSMenuItem* app_item = [[NSMenuItem alloc] init];
    [menubar addItem:app_item];
    NSMenu* app_menu = [[NSMenu alloc] init];
    [app_menu addItemWithTitle:@"Quit"
                        action:@selector(terminate:)
                 keyEquivalent:@"q"];
    [app_item setSubmenu:app_menu];

    for (const Menu& menu : menus) {
      NSMenuItem* item = [[NSMenuItem alloc] init];
      [item setTitle:[NSString stringWithUTF8String:menu.title.c_str()]];
      [item setSubmenu:build_ns_menu(menu.items, target)];
      [menubar addItem:item];
    }
    [g.app setMainMenu:menubar];
  }

  // --- called from AppKit hooks (main thread) ---

  void paint(NSGraphicsContext* ns_ctx) {
    int width = w_;
    int height = h_;
    float scale = scale_factor();
    if (width <= 0 || height <= 0 || scale <= 0) return;
    int width_px = static_cast<int>(width * scale + 0.5f);
    int height_px = static_cast<int>(height * scale + 0.5f);
    // Held here because the delegate may delete this window while painting.
    const auto canvas = canvas_;
    KumikoView* const view = view_;
    if (!canvas->attach(width_px, height_px, scale)) return;
    canvas->begin_frame();
    delegate_.on_paint(*canvas);
    canvas->end_frame();
    if (![view attached]) return;

    // Headless CI aid: dump the first presented frame to a file.
    static bool dumped = false;
    if (!dumped) {
      const char* dump = getenv("KUMIKOKIT_DUMP_FRAME");
      if (dump && *dump) {
#if KUMIKOKIT_MACOS_NATIVE_CANVAS
        canvas->write_png(dump);
#else
        canvas->image().write_to_file(dump);
#endif
        dumped = true;
      }
    }

    CGContextRef ctx = [ns_ctx CGContext];
    // The view is isFlipped=YES; counter the CTM so the top-down frame
    // bitmap presents right side up.
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0, height);
    CGContextScaleCTM(ctx, 1, -1);
#if KUMIKOKIT_MACOS_NATIVE_CANVAS
    CGContextDrawImage(ctx, CGRectMake(0, 0, width, height), canvas->image());
#else
    BLImageData data;
    bl_image_get_data(&canvas->image(), &data);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef provider = CGDataProviderCreateWithData(
        nullptr, data.pixel_data,
        static_cast<size_t>(data.stride) * height_px, nullptr);
    CGImageRef image = CGImageCreate(
        width_px, height_px, 8, 32, data.stride, cs,
        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little,
        provider, nullptr, false, kCGRenderingIntentDefault);
    CGContextDrawImage(ctx, CGRectMake(0, 0, width, height), image);
    CGImageRelease(image);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(cs);
#endif
    CGContextRestoreGState(ctx);
  }

  void on_configure(NSSize size) {
    int width = static_cast<int>(size.width + 0.5f);
    int height = static_cast<int>(size.height + 0.5f);
    if (width <= 0 || height <= 0) return;
    bool changed = width != w_ || height != h_;
    w_ = width;
    h_ = height;
    // AppKit lays out the content view synchronously inside create()
    // (setContentView/center); the delegate isn't fully constructed yet,
    // so only deliver resize events after show().
    if (changed && shown_) delegate_.on_resize(client_size());
  }

  void on_backing_change() {
    mac_window_scale_changed(this);
    if (!shown_) return;
    // Points stay the same; physical pixel size changed. Re-layout at the
    // same logical size so the next paint reallocates the image. The delegate
    // goes last because it may delete this window.
    invalidate();
    delegate_.on_resize(client_size());
  }

  void became_key() { mac_window_activated(this); }

  void on_mouse(const MouseEvent& e) { delegate_.on_mouse(e); }

  void on_mouse_button(MouseKind kind, Point pos, MouseButton button,
                       int native_click_count) {
    int click_count = 0;
    if (kind == MouseKind::Down)
      click_count = normalized_click_count(native_click_count, button);
    delegate_.on_mouse({kind, pos, button, 0, click_count});
  }

  a11y::Node a11y_snapshot() { return delegate_.on_a11y_snapshot(); }

  bool a11y_action(uint64_t id, a11y::Action action, std::string_view value,
                   double number) {
    return delegate_.on_a11y_action(id, action, value, number);
  }

  IMETarget* ime_target() { return delegate_.ime_target(); }

  KeyEvent key_event_from(NSEvent* event, bool down) {
    bool ctrl = ([event modifierFlags] & NSEventModifierFlagControl) != 0;
    bool alt = ([event modifierFlags] & NSEventModifierFlagOption) != 0;
    bool shift = ([event modifierFlags] & NSEventModifierFlagShift) != 0;
    bool accel = ([event modifierFlags] & NSEventModifierFlagCommand) != 0;
    uint32_t vk =
        vk_from_keycode([event keyCode], [event charactersIgnoringModifiers]);
    const bool repeat = down && [event isARepeat];
    return {down ? KeyKind::Down : KeyKind::Up, 0, vk, ctrl, alt, shift,
            accel, repeat};
  }

  bool note_ime_key(NSEvent* event) {
    return delegate_.note_ime_key(key_event_from(event, true));
  }

  void on_key_event(NSEvent* event, bool down,
                    bool filter_function_keys = false) {
    const KeyEvent key = key_event_from(event, down);
    KumikoView* const view = view_;
    delegate_.on_key(key);
    // The key-down handler may have closed and deleted this window.
    if (![view attached]) return;
    // Option-modified characters (é, ç, …) pass through; Command chords
    // and Ctrl chords never produce text.
    if (down && !key.ctrl && !key.accel)
      decode_utf8_chars([event characters], key.shift, filter_function_keys,
                        delegate_, [view] { return [view attached] == YES; });
  }

  bool close_requested() {
    if (closed_) return true;
    return force_close_ || delegate_.on_close_requested();
  }

  // windowWillClose: — the window is closing, from the close button or from
  // close(). Callbacks stop here; the window stays owned by this MacWindow
  // until it is destroyed, so AppKit's close animation never outlives it.
  void window_closed() {
    if (closed_) return;
    closed_ = true;
    mac_window_closed(this);
    [delegate_obj_ detach];
    [view_ detach];
    if (--g.window_count == 0 && !g_quit_closing_windows) {
      g_quit_skip_close_requests = true;
      [g.app terminate:nil];
      g_quit_skip_close_requests = false;
    }
  }

 private:
  void apply_title(const std::string& clean) {
    title_ = clean;
    NSString* value = clean.empty()
                          ? @""
                          : [NSString stringWithUTF8String:clean.c_str()];
    if (!value) value = @"";
    [win_ setTitle:value];
  }

  // AppKit shares left and right click counts and does not reset across
  // buttons; keep one sequence per button and rebase native count changes.
  int normalized_click_count(int native_count, MouseButton button) {
    const int raw = native_count > 0 ? native_count : 1;
    int count = 1;
    if (has_click_ && button == last_click_button_ && raw > 1 &&
        raw == last_native_click_count_ + 1)
      count = last_click_count_ + 1;
    has_click_ = true;
    last_click_button_ = button;
    last_native_click_count_ = raw;
    last_click_count_ = count;
    return count;
  }

  WindowDelegate& delegate_;
  uint64_t id_ = 0;
#if KUMIKOKIT_MACOS_NATIVE_CANVAS
  const std::shared_ptr<CGCanvas> canvas_ = std::make_shared<CGCanvas>();
#else
  const std::shared_ptr<Blend2DCanvas> canvas_ =
      std::make_shared<Blend2DCanvas>();
#endif
  NSWindow* win_ = nil;
  KumikoView* view_ = nil;
  KumikoWindowDelegate* delegate_obj_ = nil;
  bool force_close_ = false;
  bool closed_ = false;
  bool shown_ = false;
  bool has_click_ = false;
  MouseButton last_click_button_ = MouseButton::None;
  int last_native_click_count_ = 0;
  int last_click_count_ = 0;
  std::string title_;
  int w_ = 0;
  int h_ = 0;
};

namespace {

// Windows in most-recently-activated order. The global ui_scale follows
// the back; closing it falls back to the next live window or main display.
std::vector<MacWindow*> g_active_mac_windows;
std::map<uint64_t, MacWindow*> g_mac_windows_by_id;

}  // namespace

MacWindow* mac_window_by_id(uint64_t id) {
  const auto it = g_mac_windows_by_id.find(id);
  return it != g_mac_windows_by_id.end() ? it->second : nullptr;
}

void mac_window_activated(MacWindow* window) {
  if (!window) return;
  auto it = std::find(g_active_mac_windows.begin(),
                      g_active_mac_windows.end(), window);
  if (it != g_active_mac_windows.end()) g_active_mac_windows.erase(it);
  g_active_mac_windows.push_back(window);
  const float scale = window->scale_factor();
  if (scale > 0.0f) set_ui_scale(scale);
}

void mac_window_created(MacWindow* window) {
  if (window) g_mac_windows_by_id[window->id()] = window;
  mac_window_activated(window);
}

void mac_window_closed(MacWindow* window) {
  if (!window) return;
  g_mac_windows_by_id.erase(window->id());
  auto it = std::find(g_active_mac_windows.begin(),
                      g_active_mac_windows.end(), window);
  if (it == g_active_mac_windows.end()) return;
  g_active_mac_windows.erase(it);
  if (!g_active_mac_windows.empty()) {
    const float scale = g_active_mac_windows.back()->scale_factor();
    if (scale > 0.0f) {
      set_ui_scale(scale);
      return;
    }
  }
  set_ui_scale(platform::main_display_scale());
}

void mac_window_scale_changed(MacWindow* window) {
  if (g_active_mac_windows.empty() || g_active_mac_windows.back() != window)
    return;
  const float scale = window->scale_factor();
  if (scale > 0.0f) set_ui_scale(scale);
}

bool request_close_all_windows_for_quit() {
  if (g_quit_closing_windows) return false;
  g_quit_closing_windows = true;
  bool all_closed = true;
  for (;;) {
    MacWindow* next = nullptr;
    for (MacWindow* window : g_active_mac_windows) {
      if (window->is_open()) {
        next = window;
        break;
      }
    }
    if (!next) break;
    NSWindow* ns_window = next->native_window();
    if (!ns_window) {
      all_closed = false;
      break;
    }
    const bool allowed = next->close_requested();
    MacWindow* live = nullptr;
    for (MacWindow* window : g_active_mac_windows) {
      if (window->native_window() == ns_window && window->is_open()) {
        live = window;
        break;
      }
    }
    if (!live) continue;
    if (!allowed) {
      all_closed = false;
      break;
    }
    live->close();
  }
  g_quit_closing_windows = false;
  return all_closed;
}

class MacA11ySink final : public a11y::ChangeSink {
 public:
  MacA11ySink() : views_([NSMutableArray array]) {}

  void attach(KumikoView* view) {
    if (![views_ containsObject:view]) [views_ addObject:view];
    a11y::set_change_sink(this);
  }

  void detach(KumikoView* view) {
    [views_ removeObject:view];
    if (views_.count == 0) a11y::set_change_sink(nullptr);
  }

  void on_changes(const std::vector<a11y::ChangeEvent>& events) override {
    if (events.empty()) return;
    NSArray<KumikoView*>* views = [views_ copy];
    for (KumikoView* view in views) {
      if ([view attached]) [view postA11yChanges:&events];
    }
  }

 private:
  NSMutableArray<KumikoView*>* views_;
};

MacA11ySink& mac_a11y_sink() {
  static MacA11ySink sink;
  return sink;
}

}  // namespace kumiko

// --- Objective-C implementations ------------------------------------------

@implementation KumikoAXElement {
  kumiko::a11y::Node node_;
  __weak KumikoView* view_;
  BOOL valid_;
}

- (instancetype)initWithNode:(const kumiko::a11y::Node&)node
                      inView:(KumikoView*)view
                      parent:(id)parent {
  self = [super init];
  if (self) {
    view_ = view;
    [self updateWithNode:node parent:parent];
  }
  return self;
}

- (void)updateWithNode:(const kumiko::a11y::Node&)node parent:(id)parent {
  node_ = node;
  valid_ = YES;
  self.accessibilityParent = parent;
}

- (void)invalidateA11y {
  if (!valid_) return;
  valid_ = NO;
  self.accessibilityParent = nil;
  post_ns_a11y_notification(
      self, NSAccessibilityUIElementDestroyedNotification);
}

- (KumikoView*)a11yView { return view_; }
- (uint64_t)a11yNodeId { return node_.id; }
- (BOOL)a11yIsTab { return node_.role == kumiko::a11y::Role::Tab; }
- (BOOL)a11yIsPassword { return node_.password; }
- (size_t)a11yIndexInSet { return node_.index_in_set; }

- (BOOL)refreshForRequest {
  if (!valid_) return NO;
  KumikoView* view = view_;
  if (!view) return NO;
  [view ensureA11yElementsFresh];
  return valid_;
}

- (BOOL)isEqual:(id)object {
  if (self == object) return YES;
  if (![object isKindOfClass:[KumikoAXElement class]]) return NO;
  KumikoAXElement* other = (KumikoAXElement*)object;
  return view_ == [other a11yView] && node_.id == [other a11yNodeId];
}

- (NSUInteger)hash {
  const uintptr_t v = reinterpret_cast<uintptr_t>((__bridge void*)view_);
  return static_cast<NSUInteger>(node_.id ^ (v * 1099511628211ULL));
}

- (BOOL)isAccessibilityElement { return [self refreshForRequest]; }

- (NSString*)accessibilityRole {
  if (![self refreshForRequest]) return nil;
  using kumiko::a11y::Role;
  switch (node_.role) {
    case Role::Button: return NSAccessibilityButtonRole;
    case Role::CheckBox:
    case Role::Switch: return NSAccessibilityCheckBoxRole;
    case Role::RadioButton: return NSAccessibilityRadioButtonRole;
    case Role::TextField: return NSAccessibilityTextFieldRole;
    case Role::StaticText: return NSAccessibilityStaticTextRole;
    case Role::List: return NSAccessibilityListRole;
    case Role::ListItem: return NSAccessibilityRowRole;
    case Role::ComboBox: return NSAccessibilityPopUpButtonRole;
    case Role::Slider: return NSAccessibilitySliderRole;
    case Role::ProgressBar:
      return NSAccessibilityProgressIndicatorRole;
    case Role::TabGroup: return NSAccessibilityTabGroupRole;
    case Role::Tab: return NSAccessibilityRadioButtonRole;
    case Role::Dialog: return NSAccessibilityGroupRole;
    case Role::Image: return NSAccessibilityImageRole;
    case Role::Tree: return NSAccessibilityOutlineRole;
    case Role::TreeItem: return NSAccessibilityRowRole;
    case Role::MenuBar: return NSAccessibilityMenuBarRole;
    case Role::Menu: return NSAccessibilityMenuRole;
    case Role::MenuItem: return NSAccessibilityMenuItemRole;
    case Role::Group: return NSAccessibilityGroupRole;
  }
}

- (NSString*)accessibilitySubrole {
  if (![self refreshForRequest]) return nil;
  if (node_.role == kumiko::a11y::Role::TextField && node_.password)
    return NSAccessibilitySecureTextFieldSubrole;
  if (node_.role == kumiko::a11y::Role::Dialog)
    return NSAccessibilityDialogSubrole;
  return [super accessibilitySubrole];
}

- (BOOL)isAccessibilityModal {
  if (![self refreshForRequest]) return NO;
  if (node_.role == kumiko::a11y::Role::Dialog) return node_.modal ? YES : NO;
  return [super isAccessibilityModal];
}

- (NSString*)accessibilityLabel {
  if (![self refreshForRequest] || node_.name.empty()) return nil;
  return [NSString stringWithUTF8String:node_.name.c_str()];
}

- (NSString*)accessibilityHelp {
  if (![self refreshForRequest] || node_.description.empty()) return nil;
  return [NSString stringWithUTF8String:node_.description.c_str()];
}

- (NSArray*)accessibilityAttributeNames {
  if (valid_) [self refreshForRequest];
  NSArray* super_names = [super accessibilityAttributeNames];
  if (!valid_) return super_names ?: @[];
  NSMutableArray* names =
      [NSMutableArray arrayWithArray:super_names ?: @[]];
  [names removeObject:NSAccessibilityExpandedAttribute];
  if (node_.expandable) [names addObject:NSAccessibilityExpandedAttribute];
  if (node_.role == kumiko::a11y::Role::TabGroup) {
    if (![names containsObject:NSAccessibilityTabsAttribute])
      [names addObject:NSAccessibilityTabsAttribute];
    return names;
  }
  if (node_.role == kumiko::a11y::Role::MenuItem &&
      ![names containsObject:kKumikoAXMenuItemMarkCharAttribute]) {
    [names addObject:kKumikoAXMenuItemMarkCharAttribute];
  }
  return names;
}

- (id)accessibilityAttributeValue:(NSString*)attribute {
  [self refreshForRequest];
  if ([attribute isEqualToString:NSAccessibilityTabsAttribute]) {
    if (!valid_ || node_.role != kumiko::a11y::Role::TabGroup)
      return nil;
    return [self accessibilityTabs];
  }
  if ([attribute isEqualToString:kKumikoAXMenuItemMarkCharAttribute]) {
    if (!valid_ || node_.role != kumiko::a11y::Role::MenuItem ||
        !node_.checked)
      return nil;
    return @"✓";
  }
  if ([attribute isEqualToString:NSAccessibilityExpandedAttribute]) {
    if (!valid_ || !node_.expandable) return nil;
    return @(node_.expanded);
  }
  return [super accessibilityAttributeValue:attribute];
}

- (id)accessibilityValue {
  if (![self refreshForRequest]) return nil;
  if (node_.role == kumiko::a11y::Role::Tab)
    return @(node_.selected ? 1 : 0);
  if (node_.role == kumiko::a11y::Role::CheckBox)
    return @(node_.mixed ? 2 : (node_.checked ? 1 : 0));
  if (node_.role == kumiko::a11y::Role::Switch ||
      node_.role == kumiko::a11y::Role::RadioButton) {
    return @(node_.checked ? 1 : 0);
  }
  if (node_.has_range) return @(node_.range_value);
  return node_.value.empty()
             ? nil
             : [NSString stringWithUTF8String:node_.value.c_str()];
}

- (void)setAccessibilityValue:(id)value {
  if (![self refreshForRequest] || !value) return;
  if (node_.role == kumiko::a11y::Role::TextField && [value isKindOfClass:[NSString class]]) {
    [view_ performA11yAction:node_.id
                      action:kumiko::a11y::Action::SetValue
                       value:static_cast<NSString*>(value)
                      number:0.0];
  } else if (node_.has_range && [value isKindOfClass:[NSNumber class]]) {
    [view_ performA11yAction:node_.id
                      action:kumiko::a11y::Action::SetValue
                       value:nil
                      number:[static_cast<NSNumber*>(value) doubleValue]];
  }
}

- (NSNumber*)accessibilityEnabled {
  return [self refreshForRequest] ? @(node_.enabled) : nil;
}
- (NSNumber*)accessibilityFocused {
  return [self refreshForRequest] ? @(node_.focused) : nil;
}
- (BOOL)isAccessibilityEnabled {
  return [self refreshForRequest] && node_.enabled;
}
- (BOOL)isAccessibilityFocused {
  return [self refreshForRequest] && node_.focused;
}
- (BOOL)isAccessibilitySelected {
  return [self refreshForRequest] && (node_.selected || node_.checked);
}
- (BOOL)isAccessibilityExpanded {
  return [self refreshForRequest] && node_.expandable && node_.expanded;
}
- (id)accessibilityMinValue {
  return [self refreshForRequest] && node_.has_range ? @(node_.min_value)
                                                     : nil;
}
- (id)accessibilityMaxValue {
  return [self refreshForRequest] && node_.has_range ? @(node_.max_value)
                                                     : nil;
}

- (BOOL)accessibilityPerformPress {
  if (![self refreshForRequest]) return NO;
  using kumiko::a11y::Action;
  if (kumiko::a11y::has_action(node_.actions, Action::Toggle) &&
      (node_.role == kumiko::a11y::Role::CheckBox ||
       node_.role == kumiko::a11y::Role::Switch)) {
    return [view_ performA11yAction:node_.id
                              action:Action::Toggle
                               value:nil
                              number:0.0];
  }
  if (kumiko::a11y::has_action(node_.actions, Action::Press)) {
    return [view_ performA11yAction:node_.id
                              action:Action::Press
                               value:nil
                              number:0.0];
  }
  if (kumiko::a11y::has_action(node_.actions, Action::Select)) {
    return [view_ performA11yAction:node_.id
                              action:Action::Select
                               value:nil
                              number:0.0];
  }
  return NO;
}

- (BOOL)accessibilityPerformIncrement {
  if (![self refreshForRequest]) return NO;
  return kumiko::a11y::has_action(node_.actions,
                                  kumiko::a11y::Action::Increment) &&
         [view_ performA11yAction:node_.id
                           action:kumiko::a11y::Action::Increment
                            value:nil
                           number:0.0];
}

- (BOOL)accessibilityPerformDecrement {
  if (![self refreshForRequest]) return NO;
  return kumiko::a11y::has_action(node_.actions,
                                  kumiko::a11y::Action::Decrement) &&
         [view_ performA11yAction:node_.id
                           action:kumiko::a11y::Action::Decrement
                            value:nil
                           number:0.0];
}

- (NSInteger)accessibilityIndex {
  if (![self refreshForRequest]) return NSNotFound;
  if (node_.item_count == 0 ||
      (node_.role != kumiko::a11y::Role::ListItem &&
       node_.role != kumiko::a11y::Role::TreeItem))
    return NSNotFound;
  return static_cast<NSInteger>(node_.index_in_set);
}

- (NSArray*)accessibilityRows {
  if (![self refreshForRequest]) return nil;
  if (node_.role != kumiko::a11y::Role::List &&
      node_.role != kumiko::a11y::Role::Tree)
    return nil;
  return [self accessibilityChildren];
}

- (NSArray*)accessibilitySelectedRows {
  if (![self refreshForRequest]) return nil;
  KumikoView* view = view_;
  if (!view) return nil;
  if (node_.role != kumiko::a11y::Role::List &&
      node_.role != kumiko::a11y::Role::Tree)
    return nil;
  NSMutableArray* rows = [NSMutableArray array];
  for (const auto& child : node_.children) {
    if (!child.selected) continue;
    if (KumikoAXElement* row = [view a11yElementWithId:child.id])
      [rows addObject:row];
  }
  return rows;
}

- (NSArray*)accessibilityTabs {
  if (![self refreshForRequest]) return nil;
  if (node_.role != kumiko::a11y::Role::TabGroup) return nil;
  KumikoView* view = view_;
  if (!view) return nil;
  NSMutableArray* tabs = [NSMutableArray array];
  for (const auto& child : node_.children) {
    if (child.role != kumiko::a11y::Role::Tab) continue;
    if (KumikoAXElement* tab = [view a11yElementWithId:child.id])
      [tabs addObject:tab];
  }
  return tabs;
}

- (BOOL)isAccessibilitySelectorAllowed:(SEL)selector {
  if (![self refreshForRequest]) return NO;
  using kumiko::a11y::Action;
  if (selector == @selector(accessibilityPerformPress)) {
    return kumiko::a11y::has_action(node_.actions, Action::Press) ||
           kumiko::a11y::has_action(node_.actions, Action::Toggle) ||
           kumiko::a11y::has_action(node_.actions, Action::Select);
  }
  if (selector == @selector(accessibilityPerformIncrement)) {
    return kumiko::a11y::has_action(node_.actions, Action::Increment);
  }
  if (selector == @selector(accessibilityPerformDecrement)) {
    return kumiko::a11y::has_action(node_.actions, Action::Decrement);
  }
  if (selector == @selector(setAccessibilityValue:)) {
    return kumiko::a11y::has_action(node_.actions, Action::SetValue);
  }
  if (selector == @selector(isAccessibilityExpanded)) {
    return node_.expandable;
  }
  if (selector == @selector(setAccessibilityExpanded:)) return NO;
  if (selector == @selector(accessibilityAttributeValue:)) {
    return node_.role == kumiko::a11y::Role::MenuItem ||
           node_.role == kumiko::a11y::Role::TabGroup;
  }
  if (selector == @selector(accessibilityTabs)) {
    return node_.role == kumiko::a11y::Role::TabGroup;
  }
  if (selector == @selector(accessibilityIndex)) {
    return node_.item_count > 0;
  }
  if (selector == @selector(accessibilityRows) ||
      selector == @selector(accessibilitySelectedRows)) {
    return node_.role == kumiko::a11y::Role::List ||
           node_.role == kumiko::a11y::Role::Tree;
  }
  return [super isAccessibilitySelectorAllowed:selector];
}

// NSAccessibility screen coordinates are Cocoa (bottom-left origin);
// the AX bridge flips to Quartz for assistive clients.
- (NSRect)accessibilityFrame {
  if (![self refreshForRequest]) return NSZeroRect;
  KumikoView* view = view_;
  if (!view) return NSZeroRect;
  NSRect r = NSMakeRect(node_.bounds.x, node_.bounds.y, node_.bounds.w,
                        node_.bounds.h);
  return [view.window convertRectToScreen:[view convertRect:r toView:nil]];
}

- (NSArray*)accessibilityChildren {
  if (![self refreshForRequest]) return @[];
  KumikoView* view = view_;
  if (!view) return @[];
  NSMutableArray* kids =
      [NSMutableArray arrayWithCapacity:node_.children.size()];
  for (const auto& c : node_.children) {
    if (KumikoAXElement* kid = [view a11yElementWithId:c.id])
      [kids addObject:kid];
  }
  NSArray* unignored = NSAccessibilityUnignoredChildren(kids);
  return unignored ? unignored : @[];
}

@end

@implementation KumikoView {
  kumiko::MacWindow* owner_;
  uint64_t window_id_;
  BOOL drag_open_;
  kumiko::DropKind raw_kind_;
  kumiko::Point raw_position_;
  NSMutableDictionary<NSNumber*, KumikoAXElement*>* a11y_elements_;
  NSMutableArray<KumikoAXElement*>* a11y_retired_recent_;
  NSMutableArray<KumikoAXElement*>* a11y_retired_previous_;
  NSArray<KumikoAXElement*>* a11y_top_level_;
  NSMutableSet<NSNumber*>* a11y_announced_dialogs_;
  KumikoAXElement* a11y_focused_;
  uint64_t a11y_reported_focus_id_;
  size_t a11y_reported_focus_index_;
  BOOL a11y_elements_ready_;
  BOOL a11y_elements_stale_;
  BOOL a11y_elements_refreshing_;
  KumikoKeyDownNote* active_key_down_;
}

- (instancetype)initWithOwner:(kumiko::MacWindow*)owner
                     windowId:(uint64_t)windowId {
  self = [super initWithFrame:NSZeroRect];
  if (self) {
    owner_ = owner;
    window_id_ = windowId;
    drag_open_ = NO;
    raw_kind_ = kumiko::DropKind::None;
    raw_position_ = {};
    a11y_elements_ = [NSMutableDictionary dictionary];
    a11y_retired_recent_ = [NSMutableArray array];
    a11y_retired_previous_ = [NSMutableArray array];
    a11y_top_level_ = @[];
    a11y_announced_dialogs_ = [NSMutableSet set];
    a11y_focused_ = nil;
    a11y_reported_focus_id_ = 0;
    a11y_reported_focus_index_ = 0;
    a11y_elements_ready_ = NO;
    a11y_elements_stale_ = NO;
    a11y_elements_refreshing_ = NO;
    active_key_down_ = nullptr;
    [self registerForDraggedTypes:@[
      NSPasteboardTypeFileURL, NSPasteboardTypeString
    ]];
  }
  return self;
}

- (void)detach {
  [self invalidateAllA11yElements];
  if (owner_) kumiko::mac_a11y_sink().detach(self);
  owner_ = nullptr;
  drag_open_ = NO;
  raw_kind_ = kumiko::DropKind::None;
  raw_position_ = {};
}

- (BOOL)attached { return owner_ != nullptr; }

- (void)leaveDrag {
  if (!drag_open_) return;
  drag_open_ = NO;
  raw_kind_ = kumiko::DropKind::None;
  raw_position_ = {};
  kumiko::MacWindow* owner = kumiko::mac_window_by_id(window_id_);
  if (owner) owner->drag_leave();
}

- (BOOL)wantsPeriodicDraggingUpdates { return NO; }

- (NSDragOperation)dragUpdate:(id<NSDraggingInfo>)sender {
  NSPasteboard* pasteboard = [sender draggingPasteboard];
  const bool files =
      pasteboard &&
      [pasteboard availableTypeFromArray:@[ NSPasteboardTypeFileURL ]] != nil;
  const bool text =
      pasteboard &&
      [pasteboard availableTypeFromArray:@[ NSPasteboardTypeString ]] != nil;
  if (!files && !text) {
    [self leaveDrag];
    return NSDragOperationNone;
  }
  if (([sender draggingSourceOperationMask] & NSDragOperationCopy) == 0) {
    [self leaveDrag];
    return NSDragOperationNone;
  }
  kumiko::MacWindow* owner = kumiko::mac_window_by_id(window_id_);
  if (!owner || !owner->can_accept_drop()) {
    [self leaveDrag];
    return NSDragOperationNone;
  }
  const NSPoint point =
      [self convertPoint:[sender draggingLocation] fromView:nil];
  const kumiko::DragInfo info{
      {static_cast<float>(point.x), static_cast<float>(point.y)}, files, text};
  drag_open_ = YES;
  raw_position_ = info.position;
  const kumiko::DropKind kind = owner->drag_update(info);
  owner = nullptr;
  kumiko::MacWindow* live = kumiko::mac_window_by_id(window_id_);
  if (!live) {
    drag_open_ = NO;
    raw_kind_ = kumiko::DropKind::None;
    return NSDragOperationNone;
  }
  if (!live->can_accept_drop()) {
    [self leaveDrag];
    return NSDragOperationNone;
  }
  if (kind == kumiko::DropKind::Files || kind == kumiko::DropKind::Text) {
    raw_kind_ = kind;
    return NSDragOperationCopy;
  }
  raw_kind_ = kumiko::DropKind::None;
  return NSDragOperationNone;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
  return [self dragUpdate:sender];
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
  return [self dragUpdate:sender];
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
  (void)sender;
  [self leaveDrag];
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender {
  (void)sender;
  [self leaveDrag];
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
  if (([sender draggingSourceOperationMask] & NSDragOperationCopy) == 0) {
    [self leaveDrag];
    return NO;
  }
  if (!kumiko::mac_window_by_id(window_id_)) {
    drag_open_ = NO;
    raw_kind_ = kumiko::DropKind::None;
    return NO;
  }
  if (!drag_open_) return NO;
  return (raw_kind_ == kumiko::DropKind::Files ||
          raw_kind_ == kumiko::DropKind::Text)
             ? YES
             : NO;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
  kumiko::MacWindow* owner = kumiko::mac_window_by_id(window_id_);
  if (!owner) {
    drag_open_ = NO;
    raw_kind_ = kumiko::DropKind::None;
    return NO;
  }
  if (!owner->can_accept_drop()) {
    [self leaveDrag];
    return NO;
  }
  if (([sender draggingSourceOperationMask] & NSDragOperationCopy) == 0) {
    [self leaveDrag];
    return NO;
  }
  const NSPoint point =
      [self convertPoint:[sender draggingLocation] fromView:nil];
  const kumiko::Point drop_position{static_cast<float>(point.x),
                                    static_cast<float>(point.y)};
  if (drop_position.x != raw_position_.x ||
      drop_position.y != raw_position_.y) {
    if ([self dragUpdate:sender] != NSDragOperationCopy) {
      if (drag_open_) [self leaveDrag];
      return NO;
    }
    owner = kumiko::mac_window_by_id(window_id_);
    if (!owner) {
      drag_open_ = NO;
      raw_kind_ = kumiko::DropKind::None;
      return NO;
    }
  }
  if (!drag_open_ || (raw_kind_ != kumiko::DropKind::Files &&
                      raw_kind_ != kumiko::DropKind::Text)) {
    if (drag_open_) [self leaveDrag];
    drag_open_ = NO;
    raw_kind_ = kumiko::DropKind::None;
    return NO;
  }
  kumiko::detail::DropHostHooks hooks;
  const bool has_hooks = owner->drop_hooks(&hooks) && hooks.release;
  kumiko::DropKind kind = raw_kind_;
  uint64_t token = 0;
  if (has_hooks) {
    token = hooks.release(hooks.context, &kind);
    if (!kumiko::mac_window_by_id(window_id_)) {
      drag_open_ = NO;
      raw_kind_ = kumiko::DropKind::None;
      return NO;
    }
    if (!token ||
        (kind != kumiko::DropKind::Files && kind != kumiko::DropKind::Text)) {
      drag_open_ = NO;
      raw_kind_ = kumiko::DropKind::None;
      return NO;
    }
  }
  drag_open_ = NO;
  raw_kind_ = kumiko::DropKind::None;
  kumiko::DropEvent event;
  event.position = raw_position_;
  event.kind = kind;
  NSPasteboard* pasteboard = [sender draggingPasteboard];
  bool ok = false;
  if (kind == kumiko::DropKind::Files) {
    NSArray* urls =
        pasteboard
            ? [pasteboard
                  readObjectsForClasses:@[ [NSURL class] ]
                                options:@{
                                  NSPasteboardURLReadingFileURLsOnlyKey : @YES
                                }]
            : nil;
    event.files =
        kumiko::macos_drop::files_from_urls((NSArray<NSURL*>*)urls);
    ok = !event.files.empty();
  } else {
    ok = kumiko::macos_drop::text_from_pasteboard(pasteboard, event.text);
  }
  if (!kumiko::mac_window_by_id(window_id_)) return NO;
  if (!ok) {
    if (has_hooks) {
      if (hooks.fail) hooks.fail(hooks.context, token);
    } else {
      kumiko::MacWindow* live = kumiko::mac_window_by_id(window_id_);
      if (live) live->drag_leave();
    }
    return NO;
  }
  if (has_hooks) {
    if (!hooks.deliver) return NO;
    return hooks.deliver(hooks.context, token, event) ? YES : NO;
  }
  kumiko::MacWindow* live = kumiko::mac_window_by_id(window_id_);
  if (live) live->drag_drop(event);
  return YES;
}

- (void)concludeDragOperation:(id<NSDraggingInfo>)sender {
  (void)sender;
  [self leaveDrag];
}

- (id)a11yTopParent {
  id ancestor = NSAccessibilityUnignoredAncestor(self);
  if (ancestor) return ancestor;
  NSWindow* window = self.window;
  return window ? (id)window : (id)self;
}

- (void)beginA11yRetirementBatch {
  a11y_retired_previous_ = a11y_retired_recent_;
  a11y_retired_recent_ = [NSMutableArray array];
}

- (void)retireA11yElement:(KumikoAXElement*)element {
  [element invalidateA11y];
  [a11y_retired_recent_ addObject:element];
}

- (void)invalidateAllA11yElements {
  [self beginA11yRetirementBatch];
  NSArray<KumikoAXElement*>* active = [a11y_elements_ allValues];
  for (KumikoAXElement* element in active)
    [self retireA11yElement:element];
  [a11y_elements_ removeAllObjects];
  a11y_top_level_ = @[];
  [a11y_announced_dialogs_ removeAllObjects];
  a11y_focused_ = nil;
  a11y_reported_focus_id_ = 0;
  a11y_reported_focus_index_ = 0;
  a11y_elements_ready_ = NO;
  a11y_elements_stale_ = NO;
}

- (KumikoAXElement*)reconcileA11yNode:(const kumiko::a11y::Node&)node
                               parent:(id)parent
                                 seen:(std::unordered_set<uint64_t>*)seen {
  NSNumber* key = [NSNumber numberWithUnsignedLongLong:node.id];
  KumikoAXElement* element = a11y_elements_[key];
  if (!element) {
    element = [[KumikoAXElement alloc] initWithNode:node
                                             inView:self
                                             parent:parent];
    a11y_elements_[key] = element;
  } else {
    [element updateWithNode:node parent:parent];
  }
  if (node.focused && !a11y_focused_) a11y_focused_ = element;
  seen->insert(node.id);
  for (const auto& child : node.children) {
    [self reconcileA11yNode:child parent:element seen:seen];
  }
  return element;
}

- (void)refreshA11yElementsFromTree:(const kumiko::a11y::Node&)tree {
  if (!owner_) {
    [self invalidateAllA11yElements];
    return;
  }
  a11y_elements_refreshing_ = YES;
  a11y_focused_ = nil;
  [self beginA11yRetirementBatch];
  const id top_parent = [self a11yTopParent];
  NSMutableArray<KumikoAXElement*>* tops =
      [NSMutableArray arrayWithCapacity:tree.children.size()];
  std::unordered_set<uint64_t> seen;
  for (const auto& child : tree.children) {
    KumikoAXElement* element =
        [self reconcileA11yNode:child parent:top_parent seen:&seen];
    if (element) [tops addObject:element];
  }
  NSMutableArray<NSNumber*>* stale = [NSMutableArray array];
  for (NSNumber* key in a11y_elements_) {
    const uint64_t key_id = [key unsignedLongLongValue];
    if (seen.find(key_id) == seen.end())
      [stale addObject:key];
  }
  for (NSNumber* key in stale) {
    KumikoAXElement* element = a11y_elements_[key];
    if (element) [self retireA11yElement:element];
    [a11y_elements_ removeObjectForKey:key];
  }
  for (NSNumber* key in [a11y_announced_dialogs_ allObjects]) {
    if (seen.find([key unsignedLongLongValue]) == seen.end())
      [a11y_announced_dialogs_ removeObject:key];
  }
  NSArray* unignored = NSAccessibilityUnignoredChildren(tops);
  a11y_top_level_ =
      unignored ? (NSArray<KumikoAXElement*>*)unignored : @[];
  a11y_elements_ready_ = YES;
  a11y_elements_stale_ = NO;
  a11y_elements_refreshing_ = NO;
}

- (void)refreshA11yElements {
  if (!owner_) {
    [self invalidateAllA11yElements];
    return;
  }
  const kumiko::a11y::Node tree = owner_->a11y_snapshot();
  [self refreshA11yElementsFromTree:tree];
}

- (void)ensureA11yElementsFresh {
  if (!owner_ || a11y_elements_refreshing_) return;
  if (!a11y_elements_ready_ || a11y_elements_stale_)
    [self refreshA11yElements];
}

- (KumikoAXElement*)a11yElementWithId:(uint64_t)nodeId {
  return a11y_elements_[[NSNumber numberWithUnsignedLongLong:nodeId]];
}

- (void)scheduleDialogAnnouncementForNode:(uint64_t)nodeId
                                     tree:(const kumiko::a11y::Node&)tree {
  const kumiko::a11y::Node* dialog =
      find_dialog_for_node(tree, nodeId, nullptr);
  if (!dialog) return;
  NSNumber* key = [NSNumber numberWithUnsignedLongLong:dialog->id];
  if ([a11y_announced_dialogs_ containsObject:key]) return;
  [a11y_announced_dialogs_ addObject:key];
  if (dialog->name.empty() && dialog->description.empty()) return;
  NSMutableArray<NSString*>* parts = [NSMutableArray array];
  if (!dialog->name.empty()) {
    NSString* name = [NSString stringWithUTF8String:dialog->name.c_str()];
    if (name.length > 0) [parts addObject:name];
  }
  NSString* role = NSAccessibilityRoleDescription(
      NSAccessibilityWindowRole, NSAccessibilityDialogSubrole);
  if (role.length > 0) [parts addObject:role];
  if (!dialog->description.empty()) {
    NSString* description =
        [NSString stringWithUTF8String:dialog->description.c_str()];
    if (description.length > 0) [parts addObject:description];
  }
  if (parts.count == 0) return;
  NSString* announcement = [parts componentsJoinedByString:@", "];
  const uint64_t dialog_id = dialog->id;
  __weak KumikoView* weak_view = self;
  // VoiceOver drops announcements posted before its async focus update.
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                               static_cast<int64_t>(300) *
                                   static_cast<int64_t>(NSEC_PER_MSEC)),
                 dispatch_get_main_queue(), ^{
                   KumikoView* view = weak_view;
                   if (!view || ![view attached]) return;
                   if (![view a11yDialogHoldsFocus:dialog_id]) return;
                   NSWindow* window = view.window;
                   if (!window) return;
                   NSDictionary* info = @{
                     NSAccessibilityAnnouncementKey : announcement,
                     NSAccessibilityPriorityKey :
                         @(NSAccessibilityPriorityMedium)
                   };
                   post_ns_a11y_notification_with_user_info(
                       window, NSAccessibilityAnnouncementRequestedNotification,
                       info);
                 });
}

- (BOOL)a11yDialogHoldsFocus:(uint64_t)dialogId {
  if (!owner_) return NO;
  const kumiko::a11y::Node tree = owner_->a11y_snapshot();
  const kumiko::a11y::Node* focused = find_focused_node(tree);
  if (!focused) return NO;
  const kumiko::a11y::Node* dialog =
      find_dialog_for_node(tree, focused->id, nullptr);
  return dialog && dialog->id == dialogId ? YES : NO;
}

- (void)postA11yChanges:
    (const std::vector<kumiko::a11y::ChangeEvent>*)events {
  if (!owner_ || !events || events->empty()) return;
  using kumiko::a11y::Change;
  const kumiko::a11y::Node tree = owner_->a11y_snapshot();
  [self refreshA11yElementsFromTree:tree];
  const id top_parent = [self a11yTopParent];
  for (const kumiko::a11y::ChangeEvent& event : *events) {
    const Change changes = event.changes;
    KumikoAXElement* element = [self a11yElementWithId:event.node_id];
    if (!element) {
      if (kumiko::a11y::has_change(changes, Change::Structure))
        post_ns_a11y_notification(
            top_parent, NSAccessibilityLayoutChangedNotification);
      continue;
    }
    if (kumiko::a11y::has_change(changes, Change::Focused) &&
        [element isAccessibilityFocused]) {
      post_ns_a11y_notification(
          element, NSAccessibilityFocusedUIElementChangedNotification);
      [self scheduleDialogAnnouncementForNode:event.node_id tree:tree];
    }
    if (kumiko::a11y::has_change(changes, Change::Name) ||
        kumiko::a11y::has_change(changes, Change::Description)) {
      post_ns_a11y_notification(
          element, NSAccessibilityTitleChangedNotification);
    }
    if (kumiko::a11y::has_change(changes, Change::Value)) {
      post_ns_a11y_notification(
          element, NSAccessibilityValueChangedNotification);
    }
    if (kumiko::a11y::has_change(changes, Change::Text)) {
      if (![element a11yIsPassword]) {
        post_ns_a11y_notification(
            element, NSAccessibilitySelectedTextChangedNotification);
      }
      post_ns_a11y_notification(
          element, NSAccessibilityValueChangedNotification);
    }
    if (kumiko::a11y::has_change(changes, Change::Password)) {
      NSDictionary* info = @{NSAccessibilityUIElementsKey : @[ element ]};
      post_ns_a11y_notification_with_user_info(
          element, NSAccessibilityLayoutChangedNotification, info);
    }
    if (kumiko::a11y::has_change(changes, Change::Enabled) ||
        kumiko::a11y::has_change(changes, Change::Checked) ||
        kumiko::a11y::has_change(changes, Change::Expanded)) {
      post_ns_a11y_notification(
          element, NSAccessibilityValueChangedNotification);
    }
    if (kumiko::a11y::has_change(changes, Change::Selection)) {
      post_ns_a11y_notification(
          element, NSAccessibilitySelectedChildrenChangedNotification);
    }
    if (kumiko::a11y::has_change(changes, Change::Selected)) {
      // Selected-children changes belong on the list/tab group parent.
      id parent = [element accessibilityParent];
      if (!parent) parent = top_parent;
      post_ns_a11y_notification(
          parent, NSAccessibilitySelectedChildrenChangedNotification);
    }
    if (kumiko::a11y::has_change(changes, Change::Structure)) {
      post_ns_a11y_notification(
          element, NSAccessibilityLayoutChangedNotification);
    }
  }
  KumikoAXElement* focused = a11y_focused_;
  if (focused) {
    const uint64_t focused_id = [focused a11yNodeId];
    const size_t focused_index = [focused a11yIndexInSet];
    if (focused_id == a11y_reported_focus_id_ && [focused a11yIsTab] &&
        focused_index != a11y_reported_focus_index_) {
      NSDictionary* info = @{NSAccessibilityUIElementsKey : @[ focused ]};
      post_ns_a11y_notification_with_user_info(
          focused, NSAccessibilityLayoutChangedNotification, info);
    }
    a11y_reported_focus_id_ = focused_id;
    a11y_reported_focus_index_ = focused_index;
  } else {
    a11y_reported_focus_id_ = 0;
    a11y_reported_focus_index_ = 0;
  }
}

- (BOOL)performA11yAction:(uint64_t)id
                   action:(kumiko::a11y::Action)action
                    value:(NSString*)value
                   number:(double)number {
  if (!owner_) return NO;
  std::string v;
  if (value) {
    const char* utf8 = [value UTF8String];
    if (utf8) v = utf8;
  }
  return owner_->a11y_action(id, action, v, number) ? YES : NO;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }

// Accessibility: the view itself is an ignored container; the owner-drawn
// widgets are cached AX elements whose contents follow the view snapshot.
- (BOOL)isAccessibilityElement { return NO; }

- (NSArray*)accessibilityChildren {
  if (!owner_) return @[];
  kumiko::mac_a11y_sink().attach(self);
  [self ensureA11yElementsFresh];
  return a11y_top_level_ ?: @[];
}

- (id)accessibilityFocusedUIElement {
  if (!owner_) return [super accessibilityFocusedUIElement];
  kumiko::mac_a11y_sink().attach(self);
  [self ensureA11yElementsFresh];
  if (a11y_focused_ && [a11y_focused_ isAccessibilityElement])
    return a11y_focused_;
  return [super accessibilityFocusedUIElement];
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  for (NSTrackingArea* area in [self trackingAreas])
    [self removeTrackingArea:area];
  NSTrackingArea* area = [[NSTrackingArea alloc]
      initWithRect:[self bounds]
           options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                   NSTrackingActiveInKeyWindow
             owner:self
          userInfo:nil];
  [self addTrackingArea:area];
}

- (NSPoint)local_pos:(NSEvent*)event {
  return [self convertPoint:[event locationInWindow] fromView:nil];
}

- (void)drawRect:(NSRect)dirty {
  if (owner_) owner_->paint([NSGraphicsContext currentContext]);
  a11y_elements_stale_ = YES;
}

- (void)setFrameSize:(NSSize)size {
  [super setFrameSize:size];
  if (owner_) owner_->on_configure(size);
  a11y_elements_stale_ = YES;
}

- (void)viewDidChangeBackingProperties {
  [super viewDidChangeBackingProperties];
  if (owner_) owner_->on_backing_change();
}

- (void)mouseDown:(NSEvent*)event {
  if (!owner_) return;
  const NSPoint p = [self local_pos:event];
  owner_->on_mouse_button(kumiko::MouseKind::Down,
                          {(float)p.x, (float)p.y},
                          kumiko::MouseButton::Left, (int)[event clickCount]);
}

- (void)mouseUp:(NSEvent*)event {
  if (!owner_) return;
  const NSPoint p = [self local_pos:event];
  owner_->on_mouse_button(kumiko::MouseKind::Up,
                          {(float)p.x, (float)p.y},
                          kumiko::MouseButton::Left, 0);
}

- (void)rightMouseDown:(NSEvent*)event {
  if (!owner_) return;
  const NSPoint p = [self local_pos:event];
  owner_->on_mouse_button(kumiko::MouseKind::Down,
                          {(float)p.x, (float)p.y},
                          kumiko::MouseButton::Right, (int)[event clickCount]);
}

- (void)rightMouseUp:(NSEvent*)event {
  if (!owner_) return;
  const NSPoint p = [self local_pos:event];
  owner_->on_mouse_button(kumiko::MouseKind::Up,
                          {(float)p.x, (float)p.y},
                          kumiko::MouseButton::Right, 0);
}

- (void)otherMouseDown:(NSEvent*)event {
  if (!owner_) return;
  const NSPoint p = [self local_pos:event];
  owner_->on_mouse_button(kumiko::MouseKind::Down,
                          {(float)p.x, (float)p.y},
                          kumiko::MouseButton::Middle, (int)[event clickCount]);
}

- (void)otherMouseUp:(NSEvent*)event {
  if (!owner_) return;
  const NSPoint p = [self local_pos:event];
  owner_->on_mouse_button(kumiko::MouseKind::Up,
                          {(float)p.x, (float)p.y},
                          kumiko::MouseButton::Middle, 0);
}

- (void)mouseMoved:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Move,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::None, 0});
}

- (void)mouseDragged:(NSEvent*)event { [self mouseMoved:event]; }
- (void)rightMouseDragged:(NSEvent*)event { [self mouseMoved:event]; }
- (void)otherMouseDragged:(NSEvent*)event { [self mouseMoved:event]; }

- (void)mouseExited:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Leave,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::None, 0});
}

- (void)scrollWheel:(NSEvent*)event {
  if (!owner_) return;
  float dy = [event hasPreciseScrollingDeltas]
                 ? static_cast<float>([event scrollingDeltaY]) / 40.0f
                 : static_cast<float>([event scrollingDeltaY]);
  NSPoint p = [self local_pos:event];
  owner_->on_mouse({kumiko::MouseKind::Wheel, {(float)p.x, (float)p.y},
                    kumiko::MouseButton::None, dy});
}

- (void)keyDown:(NSEvent*)event {
  if (!owner_) return;
  kumiko::IMETarget* ime = owner_->ime_target();
  if (!ime) {
    owner_->on_key_event(event, true);
    return;
  }
  const bool space_repeat = owner_->note_ime_key(event);
  const bool composing_before = ime->ime_composing();
  // Command chords are shortcuts, not text or a new composition. While no
  // composition is active they go straight to the widget, as when no text
  // input is focused. During a composition the input method owns the key.
  if (!composing_before &&
      ([event modifierFlags] & NSEventModifierFlagCommand) != 0) {
    owner_->on_key_event(event, true, true);
    return;
  }

  KumikoKeyDownNote note;
  note.previous = active_key_down_;
  note.drop_space_repeat = space_repeat && !composing_before;
  active_key_down_ = &note;
  const BOOL handled = [self.inputContext handleEvent:event];
  active_key_down_ = note.previous;
  // The input context may have closed the window from a callback.
  if (!owner_) return;
  kumiko::IMETarget* target = owner_->ime_target();
  const bool composing_after = target && target->ime_composing();
  if (composing_before || composing_after || note.text_delivered ||
      note.ime_touched)
    return;
  // A key the input context turned into a command reaches the widget once.
  // An unhandled key keeps the original fallthrough. Function-key Char
  // values (U+F700-U+F8FF) are dropped for these forwarded keys; typed text
  // through insertText stays unfiltered.
  if (note.command || !handled) owner_->on_key_event(event, true, true);
}

- (void)keyUp:(NSEvent*)event {
  if (owner_) owner_->on_key_event(event, false);
}

#pragma mark - NSTextInputClient

- (void)insertText:(id)string replacementRange:(NSRange)replacementRange {
  if (active_key_down_) active_key_down_->text_delivered = true;
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  if (!ime) return;
  NSString* s = [string isKindOfClass:[NSAttributedString class]]
                    ? [string string]
                    : string;
  if (active_key_down_) {
    const bool drop_space = active_key_down_->drop_space_repeat &&
                            !active_key_down_->ime_touched;
    active_key_down_->drop_space_repeat = false;
    if (drop_space && [s isEqualToString:@" "]) return;
  }
  ime->ime_composition_commit([s UTF8String]);
}

- (void)setMarkedText:(id)string
        selectedRange:(NSRange)selectedRange
     replacementRange:(NSRange)replacementRange {
  if (active_key_down_) active_key_down_->ime_touched = true;
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  if (!ime) return;
  NSString* s = [string isKindOfClass:[NSAttributedString class]]
                    ? [string string]
                    : string;
  if (!ime->ime_composing()) {
    ime->ime_composition_begin();
    // It may have deleted itself or the window.
    if (!owner_ || owner_->ime_target() != ime) return;
  }
  kumiko::IMEComposition comp;
  comp.text = [s UTF8String];
  const NSUInteger caret16 =
      MIN(selectedRange.location, (NSUInteger)s.length);
  comp.caret = [[s substringToIndex:caret16]
      lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
  ime->ime_composition_update(comp);
}

- (void)unmarkText {
  if (active_key_down_) active_key_down_->ime_touched = true;
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  if (ime) ime->ime_composition_cancel();
}

- (BOOL)hasMarkedText {
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  return ime && ime->ime_composing();
}

- (NSRange)markedRange {
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  if (!ime || !ime->ime_composing()) return NSMakeRange(NSNotFound, 0);
  // AppKit counts ranges in UTF-16 units.
  NSString* s =
      [NSString stringWithUTF8String:ime->ime_composition().text.c_str()];
  return NSMakeRange(0, s.length);
}

- (NSRange)selectedRange { return NSMakeRange(NSNotFound, 0); }

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range
                                               actualRange:
                                                   (NSRangePointer)actualRange {
  return nil;
}

- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText {
  return @[];
}

- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actualRange {
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  if (!ime) return NSZeroRect;
  const kumiko::Rect caret = ime->ime_caret_rect();
  const NSRect vr = NSMakeRect(caret.x, caret.y, caret.w, caret.h);
  return [self.window convertRectToScreen:[self convertRect:vr toView:nil]];
}

- (NSUInteger)characterIndexForPoint:(NSPoint)point { return 0; }

- (void)doCommandBySelector:(SEL)selector {
  (void)selector;
  if (active_key_down_) active_key_down_->command = true;
}

@end

@implementation KumikoWindowDelegate {
  kumiko::MacWindow* owner_;
}

- (instancetype)initWithOwner:(kumiko::MacWindow*)owner {
  self = [super init];
  if (self) owner_ = owner;
  return self;
}

- (void)detach { owner_ = nullptr; }

- (BOOL)windowShouldClose:(NSWindow*)sender {
  return owner_ ? owner_->close_requested() : YES;
}

- (void)windowDidBecomeKey:(NSNotification*)notification {
  (void)notification;
  if (owner_) owner_->became_key();
}

- (void)windowWillClose:(NSNotification*)notification {
  if (owner_) owner_->window_closed();
}

@end

@implementation KumikoAppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:
    (NSApplication*)sender {
  return YES;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:
    (NSApplication*)sender {
  (void)sender;
  if (g_quit_skip_close_requests) return NSTerminateNow;
  if (g_quit_closing_windows) return NSTerminateCancel;
  return kumiko::request_close_all_windows_for_quit()
             ? NSTerminateNow
             : NSTerminateCancel;
}
- (void)refreshNativeIcons:(NSNotification*)note {
  (void)note;
  dispatch_async(dispatch_get_main_queue(), ^{
    kumiko::tree::refresh_native_icons();
    for (NSWindow* window in [NSApp windows])
      [[window contentView] setNeedsDisplay:YES];
  });
}
@end

@implementation KumikoMenuTarget
- (void)menuAction:(NSMenuItem*)sender {
  const int id = static_cast<int>([[sender representedObject] intValue]);
  // The handler may replace the menu bar or close its window.
  kumiko::MenuHandler handler = kumiko::app_menu_handler();
  if (handler) handler(id);
}
@end

namespace kumiko {

std::unique_ptr<Window> Window::create(const WindowDesc& desc,
                                       WindowDelegate& delegate) {
  if (!g.app) {
    g.app = [NSApplication sharedApplication];
    [g.app setActivationPolicy:NSApplicationActivationPolicyRegular];
    static KumikoAppDelegate* app_delegate = nil;
    app_delegate = [[KumikoAppDelegate alloc] init];
    [g.app setDelegate:app_delegate];
    [[NSNotificationCenter defaultCenter]
        addObserver:app_delegate
           selector:@selector(refreshNativeIcons:)
               name:NSApplicationDidBecomeActiveNotification
             object:nil];
    [[NSDistributedNotificationCenter defaultCenter]
        addObserver:app_delegate
           selector:@selector(refreshNativeIcons:)
               name:@"AppleInterfaceThemeChangedNotification"
             object:nil];

    // Minimal app menu so Cmd+Q works; no Edit menu on purpose, so
    // Cmd+C/V/X/A reach the view's keyDown as accel-modified key events.
    NSMenu* menubar = [[NSMenu alloc] init];
    NSMenuItem* app_item = [[NSMenuItem alloc] init];
    [menubar addItem:app_item];
    NSMenu* app_menu = [[NSMenu alloc] init];
    [app_menu addItemWithTitle:@"Quit"
                        action:@selector(terminate:)
                 keyEquivalent:@"q"];
    [app_item setSubmenu:app_menu];
    [g.app setMainMenu:menubar];
    [g.app finishLaunching];
  }
  return std::make_unique<MacWindow>(desc, delegate);
}

int run() {
  if (!g.app) return 1;
  detail::install_loop_hooks({
      .arm_timer = [](std::optional<std::chrono::milliseconds> delay) {
        arm_loop_timer(delay);
      },
      .wake = [] {
        dispatch_async(dispatch_get_main_queue(), ^{
          detail::loop_core().run_pending();
        });
      },
  });
  detail::loop_core().run_pending();  // flush work queued before run()
  [g.app run];
  detail::install_loop_hooks({});
  return 0;
}

void quit() {
  if (!g.app) return;
  g_quit_skip_close_requests = true;
  [g.app terminate:nil];
  g_quit_skip_close_requests = false;
}

float platform::main_display_scale() {
  const CGDirectDisplayID display = CGMainDisplayID();
  CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
  if (!mode) return 1.0f;
  const size_t width = CGDisplayModeGetWidth(mode);
  const size_t pixel_width = CGDisplayModeGetPixelWidth(mode);
  CGDisplayModeRelease(mode);
  if (width == 0 || pixel_width == 0) return 1.0f;
  const float scale =
      static_cast<float>(pixel_width) / static_cast<float>(width);
  return std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
}

std::string platform::default_ui_font_path() {
  return ui_font_path(platform::FontRole::kRegular);
}

std::string platform::ui_font_path(platform::FontRole role) {
  switch (role) {
    case platform::FontRole::kBold:
      return "/System/Library/Fonts/Supplemental/Arial Bold.ttf";
    case platform::FontRole::kMonospace:
    case platform::FontRole::kMonospaceBold:
    case platform::FontRole::kMonospaceItalic:
    case platform::FontRole::kMonospaceBoldItalic:
      return "/System/Library/Fonts/Menlo.ttc";
    case platform::FontRole::kItalic:
      return "/System/Library/Fonts/Supplemental/Arial Italic.ttf";
    case platform::FontRole::kBoldItalic:
      return "/System/Library/Fonts/Supplemental/Arial Bold Italic.ttf";
    case platform::FontRole::kRegular:
      break;
  }
  return "/System/Library/Fonts/Supplemental/Arial.ttf";
}

}  // namespace kumiko
