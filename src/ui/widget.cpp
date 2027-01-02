#include "kumikokit/ui/widget.h"

#include <algorithm>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "core/drop_host.h"
#include "kumikokit/ui/menubar.h"

namespace kumiko {

namespace {

// M8.8 window registry: live widgets in creation order.
std::vector<Widget*>& widget_registry() {
  static std::vector<Widget*> registry;
  return registry;
}

uint64_t widget_drop_release(void* context, DropKind* kind_out) {
  return static_cast<Widget*>(context)->root().release_drag_drop(kind_out);
}

bool widget_drop_deliver(void* context, uint64_t token,
                         const DropEvent& event) {
  return static_cast<Widget*>(context)->root().deliver_drop(token, event);
}

void widget_drop_fail(void* context, uint64_t token) {
  static_cast<Widget*>(context)->root().fail_drop(token);
}

void widget_drop_discard(void* context, uint64_t token) {
  static_cast<Widget*>(context)->root().discard_drop(token);
}

}  // namespace

namespace app {

std::vector<Widget*> widgets() { return widget_registry(); }

}  // namespace app

std::unique_ptr<Widget> Widget::create(const WindowDesc& desc) {
  auto widget = std::unique_ptr<Widget>(new Widget());
  widget->window_ = Window::create(desc, *widget);
  if (!widget->window_) return nullptr;
  widget->root_.set_invalidate_callback(
      [w = widget->window_.get()] { w->invalidate(); });
  widget->root_.set_cursor_callback(
      [w = widget->window_.get()](CursorShape shape) {
        if (w) w->set_cursor(shape);
      });
  widget->root_.set_size(widget->window_->client_size());
  widget_registry().push_back(widget.get());
  detail::register_drop_host(
      widget.get(), {widget.get(), widget_drop_release, widget_drop_deliver,
                     widget_drop_fail, widget_drop_discard});
  return widget;
}

std::unique_ptr<Widget> Widget::create_dialog(const WindowDesc& desc,
                                               Widget& owner) {
  WindowDesc dialog_desc = desc;
  dialog_desc.dialog = true;
  if (dialog_desc.owner_handle == 0 && owner.window())
    dialog_desc.owner_handle = owner.window()->native_handle();
  return create(dialog_desc);
}

Widget::~Widget() {
  detail::unregister_drop_host(this, this);
  auto& registry = widget_registry();
  registry.erase(std::remove(registry.begin(), registry.end(), this),
                 registry.end());
}

View* Widget::set_contents(std::unique_ptr<View> contents) {
  if (contents_) root_.remove_child(contents_);
  contents_ = root_.add_child(std::move(contents));
  layout_chrome();
  return contents_;
}

void Widget::set_menu_bar(std::vector<Menu> menus, MenuHandler handler) {
  if (window_->supports_native_menu_bar()) {
    // Native bars remain OS-native for painting and accessibility.
    window_->set_native_menu_bar(std::move(menus), std::move(handler));
    return;
  }
  if (!bar_) bar_ = root_.add_child(std::make_unique<MenuBarView>());
  bar_->set_menus(std::move(menus), std::move(handler));
  layout_chrome();
}

void Widget::show_context_menu(const Menu& menu, Point at,
                               MenuHandler handler) {
  auto* layer = root_.add_child(
      std::make_unique<MenuLayer>(std::move(handler)));
  const Size s = root_.size();
  layer->set_bounds({0, 0, s.w, s.h});
  layer->open(menu.items, at, menu.title);
}

DialogLayer* Widget::show_dialog(std::unique_ptr<View> panel,
                                 DialogLayer::Options opts,
                                 std::function<void()> on_closed) {
  return DialogLayer::show(root_, std::move(panel), opts,
                           std::move(on_closed));
}

DialogLayer* Widget::show_confirm(std::string title, std::string message,
                                  ConfirmOptions opts) {
  return kumiko::show_confirm(root_, std::move(title), std::move(message),
                              std::move(opts));
}

void Widget::layout_chrome() {
  const Size s = root_.size();
  const float bar_h = bar_ ? MenuBarView::kHeight : 0;
  if (bar_) bar_->set_bounds({0, 0, s.w, bar_h});
  if (contents_)
    contents_->set_bounds({0, bar_h, s.w, s.h - bar_h});
}

void Widget::show() { window_->show(); }

void Widget::close() {
  if (window_) window_->close();
  notify_closed();
}

void Widget::notify_closed() {
  if (close_notified_) return;
  close_notified_ = true;
  if (on_close_) {
    auto cb = std::move(on_close_);
    on_close_ = nullptr;
    post_to_ui([cb = std::move(cb)] { cb(); });
  }
}

bool Widget::on_close_requested() {
  if (!on_close_request_) {
    notify_closed();
    return true;
  }
  auto handler = on_close_request_;
  std::weak_ptr<char> lifetime = lifetime_;
  const bool allow = handler();
  if (lifetime.expired()) return allow;
  if (allow) notify_closed();
  return allow;
}

bool Widget::on_session_end_requested() {
  auto handler = on_close_request_;
  if (!handler) return true;
  std::weak_ptr<char> lifetime = lifetime_;
  const bool allow = handler();
  if (lifetime.expired()) return true;
  return allow;
}

std::string Widget::session_end_block_reason() {
  return session_end_block_reason_;
}

void Widget::on_session_ending() {
  if (!on_close_request_ || close_notified_) return;
  close_notified_ = true;
  auto cb = std::move(on_close_);
  on_close_ = nullptr;
  if (cb) cb();
}

void Widget::on_paint(Canvas& canvas) { root_.dispatch_paint(canvas); }

void Widget::on_resize(Size logical_size) {
  root_.set_size(logical_size);
  layout_chrome();
  // Platform windows may report WM_SIZE during creation, before
  // Widget::create has installed window_.
  if (window_) window_->invalidate();
}

void Widget::on_mouse(const MouseEvent& e) { root_.dispatch_mouse(e); }

void Widget::on_key(const KeyEvent& e) {
  if (on_key_hook_ && on_key_hook_(e)) return;
  root_.dispatch_key(e);
}

DropKind Widget::on_drag(const DragInfo& info) {
  return root_.dispatch_drag(info);
}

void Widget::on_drag_leave() { root_.dispatch_drag_leave(); }

void Widget::on_drop(const DropEvent& event) { root_.dispatch_drop(event); }

bool Widget::note_ime_key(const KeyEvent& e) {
  return root_.note_ime_key(e);
}

a11y::Node Widget::on_a11y_snapshot() { return a11y::snapshot(root_); }

bool Widget::on_a11y_action(uint64_t id, a11y::Action action,
                            std::string_view value, double number) {
  return a11y::perform(root_, id, action, value, number);
}

IMETarget* Widget::ime_target() {
  View* focused = root_.focused();
  return focused ? focused->as_ime_target() : nullptr;
}

}  // namespace kumiko
