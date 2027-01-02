// Kumiko Kit Haiku platform backend: BApplication/BWindow/BView (Be API).
//
// Threads: the BApplication thread is the UI thread. It runs every
// WindowDelegate call, timer, posted task and paint. Each BWindow also has
// its own thread, which only queues events for the UI thread and draws the
// last finished frame. A window thread never waits for the UI thread, so the
// UI thread may lock a window at any time.
//
// Frames are painted with the native BView/BFont canvas;
// KUMIKOKIT_HAIKU_NATIVE_CANVAS off paints with Blend2D instead.
// Haiku has no display scaling: logical units are pixels, scale is 1.0.
// Keyboard: B_KEY_DOWN byte values map to kumiko keys; Ctrl+letter arrives
// as a control code and folds to the uppercase letter vk (0x01 + Ctrl is
// 'A', without Ctrl it is Home).

#include <AppDefs.h>
#include <Application.h>
#include <Bitmap.h>
#include <Input.h>
#include <InterfaceDefs.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <Message.h>
#include <OS.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <SeparatorItem.h>
#include <View.h>
#include <Window.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../core/app_loop.h"
#include "../../core/drop_host.h"
#if KUMIKOKIT_HAIKU_NATIVE_CANVAS
#include "../../raster/haiku_canvas.h"
#else
#include "../../raster/blend2d_canvas.h"
#endif
#include "../../raster/platform_text.h"
#include "kumikokit/app.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/window.h"
#include "../window_title.h"
#include "haiku_drop.h"
#include "haiku_drop_hooks.h"

namespace kumiko::detail {
void shutdown_open_file_dialog();
}

namespace kumiko {
namespace {

class HaikuWindow;

constexpr uint32 kMsgTimerDue = 'kktd';
constexpr uint32 kMsgWake = 'kkwk';
constexpr uint32 kMsgMenuCommand = 'kkmc';

// Work a window thread hands to the UI thread. It names its window by id, so
// an event that outlives the window is dropped.
struct UiEvent {
  // An event replaces a directly preceding one of the same window and kind;
  // only the latest pointer position or size matters.
  enum class Merge { kNever, kMove, kResize };

  uint64_t window = 0;
  Merge merge = Merge::kNever;
  std::function<void(HaikuWindow&)> run;
};

struct HaikuState {
  BApplication* app = nullptr;  // set once, before the first window thread

  // UI thread only.
  std::map<uint64_t, HaikuWindow*> windows;
  uint64_t next_window_id = 1;
  bool dispatching = false;

  // Any thread.
  std::mutex events_mutex;
  std::vector<UiEvent> events;
  std::atomic<bool> wake_pending{false};
  std::atomic<bool> quit_pending{false};
};

HaikuState g;

// Makes the UI thread run one pass of KumikoApplication::DispatchMessage().
// Any thread; never blocks. PostMessage() fails when the port is full, but
// then the messages already in it cause the pass.
void wake_ui() {
  if (!g.app || g.wake_pending.exchange(true)) return;
  if (g.app->PostMessage(kMsgWake) != B_OK) g.wake_pending = false;
}

// Any thread.
void push_event(UiEvent event) {
  {
    std::lock_guard<std::mutex> lock(g.events_mutex);
    if (event.merge != UiEvent::Merge::kNever && !g.events.empty() &&
        g.events.back().window == event.window &&
        g.events.back().merge == event.merge)
      g.events.back() = std::move(event);
    else
      g.events.push_back(std::move(event));
  }
  wake_ui();
}

HaikuWindow* window_for(uint64_t id) {
  auto it = g.windows.find(id);
  return it != g.windows.end() ? it->second : nullptr;
}

std::vector<uint64_t> window_ids() {
  std::vector<uint64_t> ids;
  for (const auto& [id, window] : g.windows) ids.push_back(id);
  return ids;
}

// Recursively appends the menu model to a BMenu; the chosen item posts
// kMsgMenuCommand with its "id" to the window. Shortcuts are not bound
// (they stay app-side KeyEvent handling, as on the other backends).
void append_menu_items(BMenu* menu, const std::vector<MenuItem>& items) {
  for (const MenuItem& item : items) {
    if (item.separator) {
      menu->AddItem(new BSeparatorItem());
      continue;
    }
    if (!item.submenu.empty()) {
      BMenu* sub = new BMenu(item.label.c_str());
      append_menu_items(sub, item.submenu);
      menu->AddItem(sub);  // BMenu wraps the submenu in its own item
      continue;
    }
    BMessage* msg = new BMessage(kMsgMenuCommand);
    msg->AddInt32("id", item.id);
    BMenuItem* mi = new BMenuItem(item.label.c_str(), msg);
    mi->SetEnabled(item.enabled);
    mi->SetMarked(item.checked);
    menu->AddItem(mi);
  }
}

class KumikoApplication : public BApplication {
 public:
  KumikoApplication() : BApplication("application/x-vnd.kumikokit") {}

  // Every message serves all pending work, whichever kind woke the loop: a
  // full port may have dropped the message meant for it.
  void DispatchMessage(BMessage* message, BHandler* handler) override;
  ~KumikoApplication() override;
  // System quit requests ask each window in turn; the first refusal keeps
  // the app running.
  bool QuitRequested() override;
  void Quit() override;
};

BMessageRunner* g_timer_runner = nullptr;

void arm_loop_timer(std::optional<std::chrono::milliseconds> delay) {
  delete g_timer_runner;
  g_timer_runner = nullptr;
  if (delay && g.app) {
    BMessage msg(kMsgTimerDue);
    // One-shot; LoopCore re-arms after run_due_timers().
    g_timer_runner =
        new BMessageRunner(BMessenger(g.app), &msg,
                           std::max<int64_t>(delay->count(), 1) * 1000, 1);
  }
}

uint32_t map_byte_to_vk(uint8_t b, bool ctrl_or_alt) {
  // With a command modifier down, control codes fold to the uppercase
  // letter vk (Ctrl+A -> 'A'); the named control keys keep their identity.
  if (ctrl_or_alt && b >= 0x01 && b <= 0x1a && b != B_BACKSPACE &&
      b != B_TAB && b != B_RETURN)
    return b | 0x40;
  switch (b) {
    case B_BACKSPACE: return kKeyBackspace;
    case B_RETURN: return kKeyEnter;
    case B_ESCAPE: return kKeyEscape;
    case B_DELETE: return kKeyDelete;
    case B_LEFT_ARROW: return kKeyLeft;
    case B_RIGHT_ARROW: return kKeyRight;
    case B_HOME: return kKeyHome;
    case B_END: return kKeyEnd;
    case B_PAGE_UP: return kKeyPageUp;
    case B_PAGE_DOWN: return kKeyPageDown;
    case B_TAB: return kKeyTab;
    case B_SPACE: return kKeySpace;
    case B_UP_ARROW: return kKeyUp;
    case B_DOWN_ARROW: return kKeyDown;
    default:
      // Fold a-z to the uppercase vk used by win32, so shortcuts compare
      // uniformly regardless of shift state.
      if (b >= 'a' && b <= 'z') return b - 0x20;
      return b;
  }
}

// Decodes one UTF-8 codepoint, advancing p; returns 0 on invalid input.
char32_t utf8_decode_one(const char*& p, const char* end) {
  if (p >= end) return 0;
  uint8_t b0 = static_cast<uint8_t>(*p);
  int len = b0 < 0x80 ? 1 : b0 < 0xC0 ? 0 : b0 < 0xE0 ? 2 : b0 < 0xF0 ? 3 : 4;
  if (len == 0 || p + len > end) {
    ++p;
    return 0;
  }
  char32_t cp =
      b0 & (len == 1 ? 0x7F : len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
  for (int i = 1; i < len; ++i) cp = (cp << 6) | (p[i] & 0x3F);
  p += len;
  return cp;
}

uint32_t current_modifiers(BView* view) {
  BWindow* w = view->Window();
  BMessage* msg = w ? w->CurrentMessage() : nullptr;
  return msg ? msg->GetInt32("modifiers", modifiers()) : modifiers();
}

int32 current_buttons(BView* view) {
  BWindow* w = view->Window();
  BMessage* msg = w ? w->CurrentMessage() : nullptr;
  return msg ? msg->GetInt32("buttons", 0) : 0;
}

int32 current_clicks(BView* view) {
  BWindow* w = view->Window();
  BMessage* msg = w ? w->CurrentMessage() : nullptr;
  int32 clicks = 1;
  if (msg && msg->FindInt32("clicks", &clicks) == B_OK && clicks > 0)
    return clicks;
  return 1;
}

MouseButton button_from_buttons(int32 buttons) {
  if (buttons & B_PRIMARY_MOUSE_BUTTON) return MouseButton::Left;
  if (buttons & B_TERTIARY_MOUSE_BUTTON) return MouseButton::Middle;
  if (buttons & B_SECONDARY_MOUSE_BUTTON) return MouseButton::Right;
  return MouseButton::None;
}

// The last finished frame of a window, shared by the UI thread (publishes)
// and the window thread (draws). The canvas keeps its own surface because
// damage-tracked painting builds on the previous frame.
class FrameStore {
 public:
  void publish(const uint8_t* src, size_t src_stride, int width, int height) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!bitmap_ || bitmap_->Bounds().IntegerWidth() + 1 != width ||
        bitmap_->Bounds().IntegerHeight() + 1 != height) {
      bitmap_ = std::make_unique<BBitmap>(
          BRect(0, 0, width - 1, height - 1), B_RGB32);
      if (!bitmap_->IsValid()) {
        bitmap_.reset();
        return;
      }
    }
    uint8_t* dst = static_cast<uint8_t*>(bitmap_->Bits());
    const size_t dst_stride = static_cast<size_t>(bitmap_->BytesPerRow());
    for (int y = 0; y < height; ++y)
      memcpy(dst + static_cast<size_t>(y) * dst_stride,
             src + static_cast<size_t>(y) * src_stride,
             static_cast<size_t>(width) * 4);
  }

  // DrawBitmap() returns once the app server has read the pixels.
  void draw(BView* view) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (bitmap_) view->DrawBitmap(bitmap_.get(), BPoint(0, 0));
  }

 private:
  std::mutex mutex_;
  std::unique_ptr<BBitmap> bitmap_;
};

struct HaikuDropPayload {
  Point position;
  bool files_offered = false;
  bool text_offered = false;
  bool text_ok = false;
  std::vector<std::string> files;
  std::string text;
};

// Content view; all hooks run on the window thread.
class KumikoView : public BView {
 public:
  KumikoView(BRect frame, uint64_t window, std::shared_ptr<FrameStore> frames);

  void Draw(BRect updateRect) override;
  void FrameResized(float newWidth, float newHeight) override;
  void MouseDown(BPoint where) override;
  void MouseUp(BPoint where) override;
  void MouseMoved(BPoint where, uint32 code, const BMessage* message) override;
  void KeyDown(const char* bytes, int32 numBytes) override;
  void KeyUp(const char* bytes, int32 numBytes) override;
  void MessageReceived(BMessage* message) override;
  // Tells the input server whether this view shows compositions inline. If
  // not, it opens its own input window and sends the result as keys. Locked.
  void SetInputMethodAware(bool aware);
  // A key held while the window loses focus never sends its KeyUp.
  void ClearHeldKey() { held_key_.clear(); }
  // The dropped-message handler shared with the test hook. Returns false
  // for a message without refs or text/plain so it falls through as before.
  bool HandleDropMessage(const BMessage* message, BPoint screen_point);

 private:
  // Mouse hooks read the live pointer: the position carried by the event
  // can lag behind it (a VNC server injects button events at a stale point).
  Point pointer_position();
  void push_mouse(const MouseEvent& e);
  int normalized_click_count(int32 native_clicks, MouseButton button);
  void push_key(const char* bytes, int32 numBytes, bool down, bool repeat);

  const uint64_t window_;
  const std::shared_ptr<FrameStore> frames_;
  MouseButton down_button_ = MouseButton::None;
  bool has_click_ = false;
  MouseButton last_click_button_ = MouseButton::None;
  int32 last_native_clicks_ = 0;
  int last_click_count_ = 0;
  std::string held_key_;
  bool drag_hover_ = false;
};

class KumikoBWindow : public BWindow {
 public:
  KumikoBWindow(BRect frame, const char* title, uint64_t window,
                std::shared_ptr<FrameStore> frames);
  // Always refuses: the UI thread asks the delegate and then destroys the
  // window with Quit(), which does not come through here.
  bool QuitRequested() override;
  void WindowActivated(bool focus) override;
  void MessageReceived(BMessage* message) override;
  KumikoView* ContentView() const { return view_; }
  // (Re)builds the menu bar; the content view shifts below it. Locked.
  void InstallMenuBar(const std::vector<Menu>& menus);

 private:
  const uint64_t window_;
  KumikoView* view_;
  BMenuBar* menu_bar_ = nullptr;
};

// UI thread only. A delegate may delete its window from any callback, so
// code that continues after one looks the window up again by id.
class HaikuWindow final : public Window {
 public:
  HaikuWindow(const WindowDesc& desc, WindowDelegate& delegate)
      : id_(g.next_window_id++),
        delegate_(delegate),
        frames_(std::make_shared<FrameStore>()),
        w_(desc.width),
        h_(desc.height) {
#if !KUMIKOKIT_HAIKU_NATIVE_CANVAS
    canvas_->set_default_font_path(platform::default_ui_font_path());
#endif
    BRect frame(60, 60, 60 + desc.width - 1, 60 + desc.height - 1);
    bwin_ = new KumikoBWindow(frame, "", id_, frames_);
    set_title(desc.title);
    g.windows[id_] = this;
  }

  ~HaikuWindow() override { close(); }

  void set_title(std::string_view title) override {
    if (!bwin_) return;
    const std::string clean = platform::sanitize_window_title(title);
    if (clean == title_) return;
    title_ = clean;
    if (bwin_->Lock()) {
      bwin_->SetTitle(title_.c_str());
      bwin_->Unlock();
    }
  }

  void show() override {
    if (!bwin_) return;
    bwin_->Show();  // Show/Activate are safe to call unlocked
    bwin_->Activate();
    if (bwin_->Lock()) {
      // Key events without a first click.
      bwin_->ContentView()->MakeFocus(true);
      bwin_->Unlock();
    }
    shown_ = true;
    invalidate();
  }

  void close() override {
    drag_active_ = false;
    KumikoBWindow* w = std::exchange(bwin_, nullptr);
    if (!w) return;
    end_im_session();
    g.windows.erase(id_);
    // Ends the window thread, waits for it and deletes the window.
    if (w->Lock()) w->Quit();
    if (g.windows.empty()) quit();
  }

  // The current pass paints once after its callbacks, however many changes
  // they made; outside a pass a new one is started.
  void invalidate() override {
    dirty_ = true;
    if (!g.dispatching) wake_ui();
  }

  Size client_size() const override {
    return {static_cast<float>(w_), static_cast<float>(h_)};
  }

  float scale_factor() const override { return 1.0f; }

  bool supports_native_menu_bar() const override { return true; }

  void set_native_menu_bar(std::vector<Menu> menus,
                           MenuHandler handler) override {
    menu_handler_ = std::move(handler);
    if (bwin_ && bwin_->Lock()) {
      bwin_->InstallMenuBar(menus);
      bwin_->Unlock();
    }
  }

  // --- called by the dispatch pass ---

  // Runs after the callbacks of a pass, any of which may have moved the
  // focus or ended the composition.
  void sync_input_method() {
    if (!shown_ || !bwin_) return;
    IMETarget* ime = delegate_.ime_target();
    end_stale_im_session(ime);
    const bool aware = ime != nullptr;
    if (aware == im_aware_ || !bwin_->Lock()) return;
    im_aware_ = aware;
    bwin_->ContentView()->SetInputMethodAware(aware);
    bwin_->Unlock();
  }

  void paint_if_dirty() {
    if (!dirty_ || !shown_ || !bwin_ || w_ <= 0 || h_ <= 0) return;
    dirty_ = false;
    // Held here because the delegate may delete this window while painting.
    const auto canvas = canvas_;
    if (!canvas->attach(w_, h_, 1.0f)) return;
    const uint64_t id = id_;
    canvas->begin_frame();
    delegate_.on_paint(*canvas);
    canvas->end_frame();
    if (!window_for(id)) return;  // closed or deleted

#if KUMIKOKIT_HAIKU_NATIVE_CANVAS
    BBitmap* surface = canvas->bitmap();
    frames_->publish(static_cast<const uint8_t*>(surface->Bits()),
                     static_cast<size_t>(surface->BytesPerRow()), w_, h_);
#else
    BLImageData data;
    bl_image_get_data(&canvas->image(), &data);
    frames_->publish(static_cast<const uint8_t*>(data.pixel_data),
                     static_cast<size_t>(data.stride), w_, h_);
#endif
    if (bwin_->Lock()) {
      bwin_->ContentView()->Invalidate();
      bwin_->Unlock();
    }
    // Painting may ask for another frame; take it in the next pass so input
    // and timers get their turn.
    if (dirty_) wake_ui();
  }

  void on_configure(int width, int height) {
    if (width <= 0 || height <= 0 || (width == w_ && height == h_)) return;
    w_ = width;
    h_ = height;
    invalidate();
    delegate_.on_resize(client_size());
  }

  void on_mouse(const MouseEvent& e) { delegate_.on_mouse(e); }

  void on_drag_hover(Point position, bool files, bool text) {
    if (!files && !text) return;
    if (!can_accept_drop_now()) {
      on_drag_leave();
      return;
    }
    const uint64_t id = id_;
    drag_active_ = true;
    (void)delegate_.on_drag({position, files, text});
    if (!window_for(id)) return;
    if (!can_accept_drop_now()) on_drag_leave();
  }

  void on_drag_leave() {
    if (!drag_active_) return;
    drag_active_ = false;
    delegate_.on_drag_leave();
  }

  void on_drop_payload(const HaikuDropPayload& payload) {
    const uint64_t id = id_;
    if (!can_accept_drop_now()) {
      on_drag_leave();
      return;
    }
    drag_active_ = true;
    const DropKind asked = delegate_.on_drag(
        {payload.position, payload.files_offered, payload.text_offered});
    if (!window_for(id)) return;
    if (!can_accept_drop_now()) {
      on_drag_leave();
      return;
    }
    if (asked != DropKind::Files && asked != DropKind::Text) {
      on_drag_leave();
      return;
    }
    detail::DropHostHooks hooks;
    const bool has_hooks =
        detail::drop_host_for(&delegate_, &hooks) && hooks.release;
    if (has_hooks) {
      DropKind kind = DropKind::None;
      const uint64_t token = hooks.release(hooks.context, &kind);
      drag_active_ = false;
      if (!window_for(id)) return;
      if (!token || (kind != DropKind::Files && kind != DropKind::Text))
        return;
      DropEvent event;
      event.position = payload.position;
      event.kind = kind;
      bool ok = true;
      if (kind == DropKind::Files) {
        event.files = payload.files;
        ok = !event.files.empty();
      } else {
        ok = payload.text_ok;
        if (ok) event.text = payload.text;
      }
      if (!window_for(id)) return;
      if (!ok) {
        if (hooks.fail) hooks.fail(hooks.context, token);
        return;
      }
      if (hooks.deliver) hooks.deliver(hooks.context, token, event);
      return;
    }
    DropEvent event;
    event.position = payload.position;
    event.kind = asked;
    bool ok = true;
    if (asked == DropKind::Files) {
      event.files = payload.files;
      ok = !event.files.empty();
    } else {
      ok = payload.text_ok;
      if (ok) event.text = payload.text;
    }
    if (!window_for(id)) return;
    if (!ok) {
      on_drag_leave();
      return;
    }
    drag_active_ = false;
    delegate_.on_drop(event);
  }

  void on_key_event(const std::string& bytes, bool down, uint32_t mods,
                    bool repeat = false) {
    if (bytes.empty()) return;
    const uint64_t id = id_;
    const bool ctrl = (mods & B_CONTROL_KEY) != 0;
    const bool accel = (mods & B_COMMAND_KEY) != 0;  // Haiku's shortcut key
    const bool alt = (mods & B_OPTION_KEY) != 0;
    const bool shift = (mods & B_SHIFT_KEY) != 0;
    const uint8_t b = static_cast<uint8_t>(bytes[0]);
    delegate_.on_key({down ? KeyKind::Down : KeyKind::Up, 0,
                      map_byte_to_vk(b, ctrl || accel), ctrl, alt, shift,
                      accel, down && repeat});
    if (!down || ctrl || accel || b < 0x20) return;
    const char* p = bytes.data();
    const char* end = p + bytes.size();
    while (p < end && window_for(id)) {
      if (char32_t cp = utf8_decode_one(p, end))
        delegate_.on_key({KeyKind::Char, cp, 0, false, false, shift});
    }
  }

  // Returns false when the delegate vetoes.
  bool request_close() {
    const uint64_t id = id_;
    if (!delegate_.on_close_requested()) return false;
    if (HaikuWindow* window = window_for(id)) window->close();
    return true;
  }

  void menu_command(int32_t id) {
    // The handler may replace the menu bar and with it this callback.
    if (MenuHandler handler = menu_handler_) handler(id);
  }

  void on_activated() {
    tree::refresh_native_icons();
    invalidate();
  }

  // The input server sends to the active window only, so a session cannot
  // continue here.
  void on_deactivated() {
    IMETarget* ime = delegate_.ime_target();
    end_stale_im_session(ime);
    const bool composing = im_preedit_;
    end_im_session();
    if (composing) ime->ime_composition_cancel();
  }

  void on_im_event(const BMessage& message);

 private:
  void send_im_location(const IMETarget& ime);
  void end_im_session();
  void end_stale_im_session(const IMETarget* current);
  bool can_accept_drop_now() const {
    return bwin_ && shown_ && !bwin_->IsHidden() && !bwin_->IsMinimized();
  }

  const uint64_t id_;
  WindowDelegate& delegate_;
#if KUMIKOKIT_HAIKU_NATIVE_CANVAS
  const std::shared_ptr<HaikuCanvas> canvas_ = std::make_shared<HaikuCanvas>();
#else
  const std::shared_ptr<Blend2DCanvas> canvas_ =
      std::make_shared<Blend2DCanvas>();
#endif
  const std::shared_ptr<FrameStore> frames_;
  KumikoBWindow* bwin_ = nullptr;  // null once closed
  std::string title_;
  int w_;
  int h_;
  bool shown_ = false;
  bool dirty_ = false;  // repaint due at the end of this pass
  bool drag_active_ = false;
  MenuHandler menu_handler_;
  bool im_aware_ = false;  // what the input server was last told
  // Target of the input method session, null outside one. Set from STARTED to
  // STOPPED, also while there is no unconfirmed text. Only compared, never
  // dereferenced: the target may be gone.
  const IMETarget* im_target_ = nullptr;
  BMessenger im_messenger_;  // the session's input method, for replies
  bool im_preedit_ = false;  // im_target_ was given unconfirmed text
};

void send_im_stopped(const BMessenger& method) {
  if (!method.IsValid()) return;
  BMessage stop(B_INPUT_METHOD_EVENT);
  stop.AddInt32("be:opcode", B_INPUT_METHOD_STOPPED);
  method.SendMessage(&stop, static_cast<BHandler*>(nullptr), 0);
}

// The input method sends the whole preedit in be:string on every change.
// be:clause_start/end list its clauses and the two be:selection values
// delimit the one being converted, all as byte offsets. One session can
// confirm text several times. Members are updated before the target is
// called, because the target may delete this window.
void HaikuWindow::on_im_event(const BMessage& message) {
  const uint64_t id = id_;
  IMETarget* ime = delegate_.ime_target();
  // An event queued before this one may have moved the focus.
  end_stale_im_session(ime);
  const int32 opcode = message.GetInt32("be:opcode", -1);
  if (opcode == B_INPUT_METHOD_STARTED) {
    BMessenger method;
    if (message.FindMessenger("be:reply_to", &method) != B_OK) return;
    // A session that was never stopped is replaced. The same input method
    // knows that it started over; another one is told.
    const bool composing = im_preedit_;
    if (im_target_ && im_messenger_ != method) end_im_session();
    im_preedit_ = false;
    im_target_ = ime;
    im_messenger_ = ime ? method : BMessenger();
    if (!ime) send_im_stopped(method);  // the field lost focus meanwhile
    if (composing) ime->ime_composition_cancel();
    return;
  }
  // Events of a session that end_im_session() closed may still arrive.
  if (!im_target_) return;

  switch (opcode) {
    case B_INPUT_METHOD_CHANGED: {
      const char* str = nullptr;
      if (message.FindString("be:string", &str) != B_OK) return;
      if (message.GetBool("be:confirmed", false)) {
        im_preedit_ = false;
        // An empty result means the user erased the preedit; committing it
        // would delete the selected text.
        if (*str)
          ime->ime_composition_commit(str);
        else
          ime->ime_composition_cancel();
        return;
      }
      IMEComposition comp;
      comp.text = str;
      const auto offset = [&](const char* name, int32 index, size_t* out) {
        int32 value = 0;
        if (message.FindInt32(name, index, &value) != B_OK) return false;
        *out = std::min(static_cast<size_t>(std::max<int32>(value, 0)),
                        comp.text.size());
        return true;
      };
      size_t sel_begin = comp.text.size();
      offset("be:selection", 0, &sel_begin);
      size_t sel_end = sel_begin;
      offset("be:selection", 1, &sel_end);
      comp.caret = sel_begin;
      IMESpan span;
      for (int32 i = 0; offset("be:clause_start", i, &span.begin) &&
                        offset("be:clause_end", i, &span.end);
           ++i) {
        if (span.begin >= span.end) continue;
        span.thick_underline = span.begin < sel_end && sel_begin < span.end;
        comp.spans.push_back(span);
      }
      if (!ime->ime_composing()) {
        ime->ime_composition_begin();
        // It may have deleted the window or moved the focus. The pass ends
        // a session whose target changed.
        if (!window_for(id) || delegate_.ime_target() != ime) return;
      }
      im_preedit_ = true;
      ime->ime_composition_update(comp);
      return;
    }

    case B_INPUT_METHOD_STOPPED:
      im_target_ = nullptr;
      im_messenger_ = BMessenger();
      im_preedit_ = false;
      ime->ime_composition_cancel();
      return;

    case B_INPUT_METHOD_LOCATION_REQUEST:
      send_im_location(*ime);
      return;
  }
}

// Replies with the screen position of every preedit character; the input
// method picks the one it anchors its candidate window to.
void HaikuWindow::send_im_location(const IMETarget& ime) {
  if (!im_messenger_.IsValid() || !bwin_ || !bwin_->Lock()) return;
  const BPoint origin = bwin_->ContentView()->ConvertToScreen(BPoint(0, 0));
  bwin_->Unlock();

  BMessage reply(B_INPUT_METHOD_EVENT);
  reply.AddInt32("be:opcode", B_INPUT_METHOD_LOCATION_REQUEST);
  const std::string text =
      ime.ime_composing() ? ime.ime_composition().text : std::string();
  size_t offset = 0;
  do {
    const Rect r = ime.ime_rect_at(offset);
    reply.AddPoint("be:location_reply", origin + BPoint(r.x, r.y));
    reply.AddFloat("be:height_reply", r.h);
    do {
      ++offset;
    } while (offset < text.size() && (text[offset] & 0xC0) == 0x80);
  } while (offset < text.size());
  // A busy input method misses one location rather than stalling the UI.
  im_messenger_.SendMessage(&reply, static_cast<BHandler*>(nullptr), 0);
}

// Closes the session, if there is one, from this side.
void HaikuWindow::end_im_session() {
  if (!im_target_) return;
  send_im_stopped(im_messenger_);
  im_target_ = nullptr;
  im_messenger_ = BMessenger();
  im_preedit_ = false;
}

// Ends the session when its target is no longer the `current` one, or has
// dropped the unconfirmed text by itself.
void HaikuWindow::end_stale_im_session(const IMETarget* current) {
  if (im_target_ != current || (im_preedit_ && !current->ime_composing()))
    end_im_session();
}

// --- UI thread dispatch ---------------------------------------------------

void run_events() {
  std::vector<UiEvent> events;
  {
    std::lock_guard<std::mutex> lock(g.events_mutex);
    events.swap(g.events);
  }
  for (const UiEvent& event : events)
    if (HaikuWindow* window = window_for(event.window)) event.run(*window);
}

void KumikoApplication::DispatchMessage(BMessage* message, BHandler* handler) {
  g.dispatching = true;
  // Cleared before the queues are read, so work added from here on posts a
  // new wake-up.
  g.wake_pending = false;
  run_events();
  detail::loop_core().run_pending();

  const auto now = std::chrono::steady_clock::now();
  const auto delay = detail::loop_core().next_timer_delay(now);
  // A timer message that arrives early still has to re-arm the timer.
  if (message->what == kMsgTimerDue || (delay && delay->count() == 0))
    detail::loop_core().run_due_timers(now);

  if (message->what != kMsgTimerDue && message->what != kMsgWake)
    BApplication::DispatchMessage(message, handler);

  for (uint64_t id : window_ids()) {
    if (HaikuWindow* window = window_for(id)) window->sync_input_method();
    if (HaikuWindow* window = window_for(id)) window->paint_if_dirty();
  }
  g.dispatching = false;

  if (g.quit_pending.exchange(false)) Quit();
}

KumikoApplication::~KumikoApplication() {
  kumiko::detail::shutdown_open_file_dialog();
}

void KumikoApplication::Quit() {
  g.quit_pending = false;
  // Base BApplication::Quit() posts _QUIT_ when called off the looper thread,
  // so only touch native panels inline when already on the looper thread.
  if (be_app && find_thread(NULL) == be_app->Thread())
    kumiko::detail::shutdown_open_file_dialog();
  BApplication::Quit();
}

bool KumikoApplication::QuitRequested() {
  for (uint64_t id : window_ids())
    if (HaikuWindow* window = window_for(id))
      if (!window->request_close()) return false;
  // BApplication::QuitRequested() (_WindowQuitLoop) quits file-panel windows
  // itself; detach and delete any open file panel wrapper and handler before
  // the base implementation closes native panel windows. Runs on looper.
  kumiko::detail::shutdown_open_file_dialog();
  // Windows the app opened through the Be API directly.
  return BApplication::QuitRequested();
}

// --- Window thread --------------------------------------------------------

KumikoView::KumikoView(BRect frame, uint64_t window,
                       std::shared_ptr<FrameStore> frames)
    : BView(frame, "kumikokit_content", B_FOLLOW_ALL_SIDES,
            B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE | B_FRAME_EVENTS |
                B_NAVIGABLE),
      window_(window),
      frames_(std::move(frames)) {
  SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
}

void KumikoView::SetInputMethodAware(bool aware) {
  SetFlags(aware ? Flags() | B_INPUT_METHOD_AWARE
                 : Flags() & ~B_INPUT_METHOD_AWARE);
  // The input server learns the flag when a view takes focus.
  if (!IsFocus()) return;
  MakeFocus(false);
  MakeFocus(true);
}

void KumikoView::Draw(BRect) { frames_->draw(this); }

void KumikoView::FrameResized(float newWidth, float newHeight) {
  const int width = static_cast<int>(newWidth) + 1;
  const int height = static_cast<int>(newHeight) + 1;
  push_event({window_, UiEvent::Merge::kResize,
              [width, height](HaikuWindow& w) {
                w.on_configure(width, height);
              }});
}

Point KumikoView::pointer_position() {
  BPoint p;
  uint32 buttons = 0;
  GetMouse(&p, &buttons, false);
  return {p.x, p.y};
}

void KumikoView::push_mouse(const MouseEvent& e) {
  push_event({window_,
              e.kind == MouseKind::Move ? UiEvent::Merge::kMove
                                        : UiEvent::Merge::kNever,
              [e](HaikuWindow& w) { w.on_mouse(e); }});
}

int KumikoView::normalized_click_count(int32 native_clicks,
                                       MouseButton button) {
  const int raw = native_clicks > 0 ? native_clicks : 1;
  int count = 1;
  if (has_click_ && button == last_click_button_ && raw > 1 &&
      raw == last_native_clicks_ + 1)
    count = last_click_count_ + 1;
  has_click_ = true;
  last_click_button_ = button;
  last_native_clicks_ = raw;
  last_click_count_ = count;
  return count;
}

void KumikoView::push_key(const char* bytes, int32 numBytes, bool down,
                          bool repeat) {
  if (!bytes || numBytes <= 0) return;
  push_event({window_, UiEvent::Merge::kNever,
              [text = std::string(bytes, static_cast<size_t>(numBytes)), down,
               repeat, mods = current_modifiers(this)](HaikuWindow& w) {
                w.on_key_event(text, down, mods, repeat);
              }});
}

void KumikoView::MouseDown(BPoint where) {
  // Until the buttons are released, the view also gets the pointer events
  // outside its bounds. Leaving the view needs no mask.
  SetMouseEventMask(B_POINTER_EVENTS,
                    B_LOCK_WINDOW_FOCUS | B_NO_POINTER_HISTORY);
  down_button_ = button_from_buttons(current_buttons(this));
  const int click_count =
      normalized_click_count(current_clicks(this), down_button_);
  push_mouse({MouseKind::Down, pointer_position(), down_button_, 0,
              click_count});
  BView::MouseDown(where);  // takes keyboard focus (B_NAVIGABLE)
}

void KumikoView::MouseUp(BPoint where) {
  const Point p = pointer_position();
  push_mouse({MouseKind::Up, p, down_button_, 0});
  down_button_ = MouseButton::None;
  // A drag that ends outside has no exit event left to come.
  if (!Bounds().Contains(BPoint(p.x, p.y)))
    push_mouse({MouseKind::Leave, p, MouseButton::None, 0});
  BView::MouseUp(where);
}

void KumikoView::MouseMoved(BPoint where, uint32 code,
                            const BMessage* message) {
  // A drag goes on outside the view.
  const bool left = down_button_ == MouseButton::None &&
                    (code == B_EXITED_VIEW || code == B_OUTSIDE_VIEW);
  const MouseEvent mouse{left ? MouseKind::Leave : MouseKind::Move,
                         pointer_position(), MouseButton::None, 0};
  if (message) {
    const bool files = haiku_drop::message_has_files(*message);
    const bool text = haiku_drop::message_has_text(*message);
    if (code == B_EXITED_VIEW || code == B_OUTSIDE_VIEW) {
      const bool had_drag = drag_hover_ || files || text;
      drag_hover_ = false;
      if (had_drag) {
        push_event({window_, UiEvent::Merge::kNever,
                    [](HaikuWindow& w) { w.on_drag_leave(); }});
      }
      push_mouse(mouse);
      return;
    }
    if (files || text) {
      drag_hover_ = true;
      const uint64_t window = window_;
      push_event({window, UiEvent::Merge::kMove,
                  [window, mouse, p = Point{where.x, where.y}, files,
                   text](HaikuWindow& w) {
                    w.on_mouse(mouse);
                    if (HaikuWindow* live = window_for(window))
                      live->on_drag_hover(p, files, text);
                  }});
      return;
    }
    push_mouse(mouse);
    return;
  }
  if (drag_hover_) {
    drag_hover_ = false;
    push_event({window_, UiEvent::Merge::kNever,
                [](HaikuWindow& w) { w.on_drag_leave(); }});
  }
  push_mouse(mouse);
}

bool KumikoView::HandleDropMessage(const BMessage* message,
                                   BPoint screen_point) {
  if (!message) return false;
  const bool files_offered = haiku_drop::message_has_files(*message);
  const bool text_offered = haiku_drop::message_has_text(*message);
  if (!files_offered && !text_offered) return false;
  BPoint where = screen_point;
  ConvertFromScreen(&where);
  auto payload = std::make_shared<HaikuDropPayload>();
  payload->position = {static_cast<float>(where.x),
                       static_cast<float>(where.y)};
  payload->files_offered = files_offered;
  payload->text_offered = text_offered;
  if (files_offered)
    payload->files = haiku_drop::files_from_message(*message);
  if (text_offered)
    payload->text_ok = haiku_drop::text_from_message(*message, payload->text);
  drag_hover_ = false;
  push_event({window_, UiEvent::Merge::kNever,
              [payload](HaikuWindow& w) { w.on_drop_payload(*payload); }});
  return true;
}

void KumikoView::KeyDown(const char* bytes, int32 numBytes) {
  if (bytes && numBytes > 0) {
    const std::string key(bytes, static_cast<size_t>(numBytes));
    push_key(bytes, numBytes, true, key == held_key_);
    held_key_ = key;
  }
  BView::KeyDown(bytes, numBytes);  // lets the menu bar see key nav
}

void KumikoView::KeyUp(const char* bytes, int32 numBytes) {
  if (bytes && numBytes > 0) {
    const std::string key(bytes, static_cast<size_t>(numBytes));
    if (key == held_key_) held_key_.clear();
  }
  push_key(bytes, numBytes, false, false);
  BView::KeyUp(bytes, numBytes);
}

void KumikoView::MessageReceived(BMessage* message) {
  // A dropped message is handled before the shortcut and editing codes,
  // whatever its what is. No reply is sent, so the source keeps its data.
  if (message->WasDropped()) {
    const BPoint screen = message->DropPoint();
    if (HandleDropMessage(message, screen)) return;
    BView::MessageReceived(message);
    return;
  }
  if (message->what == B_MOUSE_WHEEL_CHANGED) {
    // Haiku reports notches, positive = down; three lines per notch as on
    // the other platforms.
    const float dy = message->GetFloat("be:wheel_delta_y", 0.0f);
    push_mouse({MouseKind::Wheel, pointer_position(), MouseButton::None,
                -dy * 3.0f});
    return;
  }
  // BWindow takes these Command shortcuts and sends the view an editing
  // message instead of the key.
  const char* shortcut = nullptr;
  switch (message->what) {
    case B_CUT: shortcut = "x"; break;
    case B_COPY: shortcut = "c"; break;
    case B_PASTE: shortcut = "v"; break;
    case B_SELECT_ALL: shortcut = "a"; break;
  }
  if (shortcut) {
    push_event({window_, UiEvent::Merge::kNever, [shortcut](HaikuWindow& w) {
                  w.on_key_event(shortcut, true, B_COMMAND_KEY);
                }});
    return;
  }
  if (message->what == B_INPUT_METHOD_EVENT) {
    push_event({window_, UiEvent::Merge::kNever,
                [copy = std::make_shared<BMessage>(*message)](HaikuWindow& w) {
                  w.on_im_event(*copy);
                }});
    return;
  }
  BView::MessageReceived(message);
}

KumikoBWindow::KumikoBWindow(BRect frame, const char* title, uint64_t window,
                             std::shared_ptr<FrameStore> frames)
    : BWindow(frame, title, B_DOCUMENT_WINDOW, B_ASYNCHRONOUS_CONTROLS),
      window_(window) {
  view_ = new KumikoView(Bounds(), window, std::move(frames));
  AddChild(view_);
}

bool KumikoBWindow::QuitRequested() {
  push_event({window_, UiEvent::Merge::kNever,
              [](HaikuWindow& w) { w.request_close(); }});
  return false;
}

void KumikoBWindow::WindowActivated(bool focus) {
  if (!focus && view_) view_->ClearHeldKey();
  push_event({window_, UiEvent::Merge::kNever, [focus](HaikuWindow& w) {
                if (focus)
                  w.on_activated();
                else
                  w.on_deactivated();
              }});
  BWindow::WindowActivated(focus);
}

void KumikoBWindow::MessageReceived(BMessage* message) {
  if (message->what == kMsgMenuCommand) {
    int32 id = 0;
    if (message->FindInt32("id", &id) == B_OK)
      push_event({window_, UiEvent::Merge::kNever,
                  [id](HaikuWindow& w) { w.menu_command(id); }});
    return;
  }
  BWindow::MessageReceived(message);
}

void KumikoBWindow::InstallMenuBar(const std::vector<Menu>& menus) {
  if (menu_bar_) {
    RemoveChild(menu_bar_);
    delete menu_bar_;
    menu_bar_ = nullptr;
  }
  menu_bar_ = new BMenuBar(BRect(0, 0, Bounds().Width(), 0), "kk_menubar",
                           B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
  for (const Menu& menu : menus) {
    BMenu* bmenu = new BMenu(menu.title.c_str());
    append_menu_items(bmenu, menu.items);
    menu_bar_->AddItem(bmenu);
  }
  // BMenuItem messages default to be_app; route them to this window so
  // MessageReceived can map ids to the MenuHandler.
  menu_bar_->SetTargetForItems(this);
  AddChild(menu_bar_);
  menu_bar_->ResizeToPreferred();
  const float bar_h = menu_bar_->Bounds().Height() + 1;
  // B_FOLLOW_ALL_SIDES keeps the new margins on later resizes.
  view_->MoveTo(0, bar_h);
  view_->ResizeTo(Bounds().Width(), Bounds().Height() - bar_h);
  view_->Invalidate();
}

}  // namespace

namespace detail {

bool haiku_drop_message_for_test(BView* view, const BMessage* message,
                                 BPoint screen_point) {
  auto* content = dynamic_cast<KumikoView*>(view);
  if (!content) return false;
  return content->HandleDropMessage(message, screen_point);
}

void haiku_mouse_moved_for_test(BView* view, BPoint where, uint32 transit,
                                const BMessage* drag_message) {
  auto* content = dynamic_cast<KumikoView*>(view);
  if (content) content->MouseMoved(where, transit, drag_message);
}

}  // namespace detail

std::unique_ptr<Window> Window::create(const WindowDesc& desc,
                                       WindowDelegate& delegate) {
  if (!g.app) g.app = new KumikoApplication();
  return std::make_unique<HaikuWindow>(desc, delegate);
}

int run() {
  if (!g.app) return 1;
  detail::install_loop_hooks({
      .arm_timer = [](std::optional<std::chrono::milliseconds> delay) {
        arm_loop_timer(delay);
      },
      .wake = [] { wake_ui(); },
  });
  wake_ui();     // serves work queued before run()
  g.app->Run();  // occupies the calling thread until the app quits
  // Covers quit paths that bypassed QuitRequested() (e.g. direct be_app->Quit()
  // posting _QUIT_ which sets fTerminating directly) before native windows
  // are swept by ~BApplication.
  kumiko::detail::shutdown_open_file_dialog();
  detail::install_loop_hooks({});
  return 0;
}

void quit() {
  // Recorded for the next UI pass; Quit() ends the loop without asking
  // windows, unlike a B_QUIT_REQUESTED quit request.
  g.quit_pending = true;
  wake_ui();
}

float platform::main_display_scale() { return 1.0f; }

std::string platform::default_ui_font_path() {
  return ui_font_path(platform::FontRole::kRegular);
}

std::string platform::ui_font_path(platform::FontRole role) {
  const char* file = "NotoSans-Regular.ttf";
  switch (role) {
    case platform::FontRole::kRegular: file = "NotoSans-Regular.ttf"; break;
    case platform::FontRole::kBold: file = "NotoSans-Bold.ttf"; break;
    case platform::FontRole::kMonospace:
      file = "NotoSansMono-Regular.ttf";
      break;
    case platform::FontRole::kItalic: file = "NotoSans-Italic.ttf"; break;
    case platform::FontRole::kBoldItalic:
      file = "NotoSans-BoldItalic.ttf";
      break;
    case platform::FontRole::kMonospaceBold:
      file = "NotoSansMono-Bold.ttf";
      break;
    case platform::FontRole::kMonospaceItalic:
      file = "NotoSansMono-Italic.ttf";
      break;
    case platform::FontRole::kMonospaceBoldItalic:
      file = "NotoSansMono-BoldItalic.ttf";
      break;
  }
  return std::string("/boot/system/data/fonts/ttfonts/") + file;
}

}  // namespace kumiko
