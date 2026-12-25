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

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>

#include "../../core/app_loop.h"
#if KUMIKOKIT_MACOS_NATIVE_CANVAS
#include "../../raster/cg_canvas.h"
#else
#include "../../raster/blend2d_canvas.h"
#endif
#include "kumikokit/app.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/window.h"

namespace kumiko {
namespace {

struct MacState {
  NSApplication* app = nil;
  std::atomic<int> window_count{0};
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
void decode_utf8_chars(NSString* str, bool shift, WindowDelegate& delegate,
                       StillOpen still_open) {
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
    if (cp >= 0x20 && cp != 0x7F)
      delegate.on_key({KeyKind::Char, cp, 0, false, false, shift});
  }
}

}  // namespace

class MacWindow;

}  // namespace kumiko

// --- Objective-C objects (outside any C++ namespace) ----------------------

@interface KumikoView : NSView <NSTextInputClient>
- (instancetype)initWithOwner:(kumiko::MacWindow*)owner;
- (void)detach;
// NO once the owner has closed or been deleted.
- (BOOL)attached;
- (BOOL)performA11yAction:(uint64_t)id
                   action:(kumiko::a11y::Action)action
                    value:(NSString*)value
                   number:(double)number;
@end

// Vends one a11y::Node from the view-tree snapshot as an AX element.
@interface KumikoAXElement : NSAccessibilityElement
- (instancetype)initWithNode:(const kumiko::a11y::Node&)node
                      inView:(KumikoView*)view
                      parent:(id)parent;
@end

@interface KumikoWindowDelegate : NSObject <NSWindowDelegate>
- (instancetype)initWithOwner:(kumiko::MacWindow*)owner;
- (void)detach;
@end

@interface KumikoAppDelegate : NSObject <NSApplicationDelegate>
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
    [win_ setTitle:[NSString stringWithUTF8String:desc.title.c_str()]];
    [win_ setColorSpace:[NSColorSpace sRGBColorSpace]];

    view_ = [[KumikoView alloc] initWithOwner:this];
    [win_ setContentView:view_];
    delegate_obj_ = [[KumikoWindowDelegate alloc] initWithOwner:this];
    [win_ setDelegate:delegate_obj_];
    [win_ center];
    ++g.window_count;
  }

  ~MacWindow() override {
    close();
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
    [win_ makeKeyAndOrderFront:nil];
    [g.app activateIgnoringOtherApps:YES];
    [win_ makeFirstResponder:view_];  // key events without a first click
  }

  void close() override {
    if (!win_ || closed_) return;
    force_close_ = true;
    [win_ close];  // AppKit answers with windowWillClose: -> window_closed()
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
    if (!shown_) return;
    // Points stay the same; physical pixel size changed. Re-layout at the
    // same logical size so the next paint reallocates the image. The delegate
    // goes last because it may delete this window.
    invalidate();
    delegate_.on_resize(client_size());
  }

  void on_mouse(const MouseEvent& e) { delegate_.on_mouse(e); }

  a11y::Node a11y_snapshot() { return delegate_.on_a11y_snapshot(); }

  bool a11y_action(uint64_t id, a11y::Action action, std::string_view value,
                   double number) {
    return delegate_.on_a11y_action(id, action, value, number);
  }

  IMETarget* ime_target() { return delegate_.ime_target(); }

  void on_key_event(NSEvent* event, bool down) {
    bool ctrl = ([event modifierFlags] & NSEventModifierFlagControl) != 0;
    bool alt = ([event modifierFlags] & NSEventModifierFlagOption) != 0;
    bool shift = ([event modifierFlags] & NSEventModifierFlagShift) != 0;
    bool accel = ([event modifierFlags] & NSEventModifierFlagCommand) != 0;
    uint32_t vk =
        vk_from_keycode([event keyCode], [event charactersIgnoringModifiers]);
    KumikoView* const view = view_;
    delegate_.on_key(
        {down ? KeyKind::Down : KeyKind::Up, 0, vk, ctrl, alt, shift, accel});
    // The key-down handler may have closed and deleted this window.
    if (![view attached]) return;
    // Option-modified characters (é, ç, …) pass through; Command chords
    // and Ctrl chords never produce text.
    if (down && !ctrl && !accel)
      decode_utf8_chars([event characters], shift, delegate_,
                        [view] { return [view attached] == YES; });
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
    [delegate_obj_ detach];
    [view_ detach];
    if (--g.window_count == 0) [g.app terminate:nil];
  }

 private:
  WindowDelegate& delegate_;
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
  int w_ = 0;
  int h_ = 0;
};

}  // namespace kumiko

// --- Objective-C implementations ------------------------------------------

@implementation KumikoAXElement {
  kumiko::a11y::Node node_;
  __weak KumikoView* view_;
}

- (instancetype)initWithNode:(const kumiko::a11y::Node&)node
                      inView:(KumikoView*)view
                      parent:(id)parent {
  self = [super init];
  if (self) {
    node_ = node;
    view_ = view;
    self.accessibilityParent = parent;
  }
  return self;
}

- (BOOL)isAccessibilityElement { return YES; }

- (NSString*)accessibilityRole {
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
    case Role::Group: return NSAccessibilityGroupRole;
  }
}

- (NSString*)accessibilityLabel {
  return node_.name.empty()
             ? nil
             : [NSString stringWithUTF8String:node_.name.c_str()];
}

- (NSString*)accessibilityHelp {
  return node_.description.empty()
             ? nil
             : [NSString stringWithUTF8String:node_.description.c_str()];
}

- (id)accessibilityValue {
  if (node_.role == kumiko::a11y::Role::CheckBox ||
      node_.role == kumiko::a11y::Role::Switch ||
      node_.role == kumiko::a11y::Role::RadioButton) {
    return @(node_.checked ? 1 : 0);
  }
  if (node_.has_range) return @(node_.range_value);
  return node_.value.empty()
             ? nil
             : [NSString stringWithUTF8String:node_.value.c_str()];
}

- (void)setAccessibilityValue:(id)value {
  if (!value) return;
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

- (NSNumber*)accessibilityEnabled { return @(node_.enabled); }
- (NSNumber*)accessibilityFocused { return @(node_.focused); }
- (BOOL)isAccessibilityEnabled { return node_.enabled; }
- (BOOL)isAccessibilityFocused { return node_.focused; }
- (BOOL)isAccessibilitySelected { return node_.selected || node_.checked; }
- (BOOL)isAccessibilityExpanded { return node_.expanded; }
- (id)accessibilityMinValue {
  return node_.has_range ? @(node_.min_value) : nil;
}
- (id)accessibilityMaxValue {
  return node_.has_range ? @(node_.max_value) : nil;
}

- (BOOL)accessibilityPerformPress {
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
  return kumiko::a11y::has_action(node_.actions,
                                  kumiko::a11y::Action::Increment) &&
         [view_ performA11yAction:node_.id
                           action:kumiko::a11y::Action::Increment
                            value:nil
                           number:0.0];
}

- (BOOL)accessibilityPerformDecrement {
  return kumiko::a11y::has_action(node_.actions,
                                  kumiko::a11y::Action::Decrement) &&
         [view_ performA11yAction:node_.id
                           action:kumiko::a11y::Action::Decrement
                            value:nil
                           number:0.0];
}

- (BOOL)isAccessibilitySelectorAllowed:(SEL)selector {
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
  return [super isAccessibilitySelectorAllowed:selector];
}

// NSAccessibility screen coordinates are Cocoa (bottom-left origin);
// the AX bridge flips to Quartz for assistive clients.
- (NSRect)accessibilityFrame {
  KumikoView* view = view_;
  if (!view) return NSZeroRect;
  NSRect r = NSMakeRect(node_.bounds.x, node_.bounds.y, node_.bounds.w,
                        node_.bounds.h);
  return [view.window convertRectToScreen:[view convertRect:r toView:nil]];
}

- (NSArray*)accessibilityChildren {
  NSMutableArray* kids =
      [NSMutableArray arrayWithCapacity:node_.children.size()];
  for (const auto& c : node_.children) {
    [kids addObject:[[KumikoAXElement alloc] initWithNode:c
                                                   inView:view_
                                                   parent:self]];
  }
  return kids;
}

@end

@implementation KumikoView {
  kumiko::MacWindow* owner_;
}

- (instancetype)initWithOwner:(kumiko::MacWindow*)owner {
  self = [super initWithFrame:NSZeroRect];
  if (self) owner_ = owner;
  return self;
}

- (void)detach { owner_ = nullptr; }

- (BOOL)attached { return owner_ != nullptr; }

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

// Accessibility: the view itself is a plain container; the owner-drawn
// widgets appear as AX children rebuilt from the view-tree snapshot.
- (BOOL)isAccessibilityElement { return NO; }

- (NSArray*)accessibilityChildren {
  if (!owner_) return @[];
  const kumiko::a11y::Node tree = owner_->a11y_snapshot();
  NSMutableArray* kids =
      [NSMutableArray arrayWithCapacity:tree.children.size()];
  for (const auto& c : tree.children) {
    [kids addObject:[[KumikoAXElement alloc] initWithNode:c
                                                   inView:self
                                                   parent:self]];
  }
  return kids;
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
}

- (void)setFrameSize:(NSSize)size {
  [super setFrameSize:size];
  if (owner_) owner_->on_configure(size);
}

- (void)viewDidChangeBackingProperties {
  [super viewDidChangeBackingProperties];
  if (owner_) owner_->on_backing_change();
}

- (void)mouseDown:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Down,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::Left, 0});
}

- (void)mouseUp:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Up,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::Left, 0});
}

- (void)rightMouseDown:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Down,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::Right, 0});
}

- (void)rightMouseUp:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Up,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::Right, 0});
}

- (void)otherMouseDown:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Down,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::Middle, 0});
}

- (void)otherMouseUp:(NSEvent*)event {
  if (owner_)
    owner_->on_mouse({kumiko::MouseKind::Up,
                      {(float)[self local_pos:event].x,
                       (float)[self local_pos:event].y},
                      kumiko::MouseButton::Middle, 0});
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
  // While a text input is focused, let the input method see the key
  // first; it only consumes events during an active composition.
  if (owner_->ime_target() && [self.inputContext handleEvent:event]) return;
  // The input method may have sent text that made the app close the window.
  if (owner_) owner_->on_key_event(event, true);
}

- (void)keyUp:(NSEvent*)event {
  if (owner_) owner_->on_key_event(event, false);
}

#pragma mark - NSTextInputClient

- (void)insertText:(id)string replacementRange:(NSRange)replacementRange {
  kumiko::IMETarget* ime = owner_ ? owner_->ime_target() : nullptr;
  if (!ime) return;
  NSString* s = [string isKindOfClass:[NSAttributedString class]]
                    ? [string string]
                    : string;
  ime->ime_composition_commit([s UTF8String]);
}

- (void)setMarkedText:(id)string
        selectedRange:(NSRange)selectedRange
     replacementRange:(NSRange)replacementRange {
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

- (void)doCommandBySelector:(SEL)selector {}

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

- (void)windowWillClose:(NSNotification*)notification {
  if (owner_) owner_->window_closed();
}

@end

@implementation KumikoAppDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:
    (NSApplication*)sender {
  return YES;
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
  kumiko::MenuHandler& handler = kumiko::app_menu_handler();
  if (handler)
    handler(static_cast<int>([[sender representedObject] intValue]));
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
  if (g.app) [g.app terminate:nil];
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
