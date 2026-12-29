#include "kumikokit/ui/dialog.h"

#include <algorithm>
#include <memory>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/widget.h"

namespace kumiko {

DialogLayer::DialogLayer(std::unique_ptr<View> panel, Options opts)
    : opts_(opts) {
  panel_ = add_child(std::move(panel));
}

DialogLayer* DialogLayer::show(RootView& root, std::unique_ptr<View> panel,
                               Options opts,
                               std::function<void()> on_closed) {
  auto layer = std::make_unique<DialogLayer>(std::move(panel), opts);
  DialogLayer* ptr = layer.get();
  ptr->set_on_closed(std::move(on_closed));
  const Size s = root.size();
  ptr->set_bounds({0, 0, s.w, s.h});
  root.add_child(std::move(layer));

  const Size ps = opts.panel_size;
  const float x = std::max(0.0f, (s.w - ps.w) / 2);
  const float y = std::max(0.0f, (s.h - ps.h) / 2);
  ptr->panel_->set_bounds({x, y, ps.w, ps.h});
  ptr->grab_focus();
  // Land on the first focusable control (no-op when the panel has none:
  // the trap subtree then contains only the layer itself).
  root.advance_focus(false);
  return ptr;
}

void DialogLayer::on_root_resized(Size root_size) {
  OverlayLayer::on_root_resized(root_size);
  const Size ps = opts_.panel_size;
  const float x = std::max(0.0f, (root_size.w - ps.w) / 2);
  const float y = std::max(0.0f, (root_size.h - ps.h) / 2);
  panel_->set_bounds({x, y, ps.w, ps.h});
}

View* DialogLayer::hit_content(Point p) {
  const Rect b = panel_->bounds();
  if (b.contains(p)) return panel_->hit_test({p.x - b.x, p.y - b.y});
  return nullptr;
}

void DialogLayer::set_accessible_name(std::string name) {
  if (opts_.name == name) return;
  opts_.name = std::move(name);
  a11y::notify(*this, a11y::Change::Name);
}

void DialogLayer::set_accessible_description(std::string description) {
  if (opts_.description == description) return;
  opts_.description = std::move(description);
  a11y::notify(*this, a11y::Change::Description);
}

bool DialogLayer::on_key(const KeyEvent& e) {
  if (e.kind == KeyKind::Down && e.vk == kKeyTab) {
    // The layer itself holds focus: start traversal inside the panel.
    if (RootView* r = root()) r->advance_focus(e.shift);
    return true;
  }
  return OverlayLayer::on_key(e);  // Escape closes when cancellable
}

void DialogLayer::on_open(RootView& r) {
  prev_trap_ = r.focus_trap() ? r.focus_trap()->a11y_id() : 0;
  r.set_focus_trap(this);
}

void DialogLayer::on_closing(RootView& r) {
  if (r.focus_trap() == this) {
    r.set_focus_trap(r.find_view(prev_trap_));
    return;
  }
  // Closing below a nested dialog: hand it our outer trap.
  for (const auto& child : r.children()) {
    auto* inner = dynamic_cast<DialogLayer*>(child.get());
    if (inner && inner->prev_trap_ == a11y_id())
      inner->prev_trap_ = prev_trap_;
  }
}

void DialogLayer::on_paint(Canvas& c) {
  const Size s = size();
  c.fill_rect({0, 0, s.w, s.h}, Color::rgba(0, 0, 0, 120));  // scrim
}

namespace {

// Panel content for show_confirm: title, wrapped message, button row.
class ConfirmPanel : public View {
 public:
  ConfirmPanel(std::string title, std::string message,
               std::string ok_label, std::string cancel_label) {
    auto* title_label = new Label(std::move(title));
    title_label->set_font(FontSpec{14.0f, true, false});
    title_label->set_color(Theme::colors().text);
    title_ = add_child(std::unique_ptr<View>(title_label));

    message_ = add_child(std::make_unique<Label>(std::move(message)));
    message_->set_font(FontSpec{12.0f, false, false});
    message_->set_wrap(true);
    message_->set_color(Theme::colors().text);

    auto* ok = new Button(std::move(ok_label));
    static_cast<Button*>(ok)->set_default(true);
    ok_ = add_child(std::unique_ptr<View>(ok));
    if (!cancel_label.empty()) {
      auto* cancel = new Button(std::move(cancel_label));
      cancel_ = add_child(std::unique_ptr<View>(cancel));
    }
  }

  void wire(DialogLayer* layer, std::function<void(bool)> on_result) {
    static_cast<Button*>(ok_)->set_on_click([layer, on_result] {
      layer->close();
      if (on_result) on_result(true);
    });
    if (cancel_) {
      static_cast<Button*>(cancel_)->set_on_click([layer, on_result] {
        layer->close();
        if (on_result) on_result(false);
      });
    }
    layer->set_on_dismissed([on_result] {
      if (on_result) on_result(false);
    });
  }

  void on_paint(Canvas& c) override {
    // The layer paints only the scrim; the panel owns its surface.
    // Clean in-window card styling: no fake titlebar chrome.
    const auto& t = Theme::colors();
    const Size s = size();
    const Rect outer{0, 0, s.w, s.h};
    c.fill_rounded_rect(outer, 8.0f, t.card_border);
    c.fill_rounded_rect(outer.inset(1.0f), 7.0f, t.card);
    c.stroke_rounded_rect(outer.inset(1.5f), 6.5f,
                          with_alpha(t.bevel_light, 170), 1.0f);
  }

  void layout() override {
    const Size s = size();
    const float pad = 18.0f;
    title_->set_bounds({pad, 14.0f, s.w - 2.0f * pad, 20.0f});
    const float msg_w = s.w - 2.0f * pad;
    const float msg_h = message_->preferred_height_for_width(msg_w);
    message_->set_bounds({pad, 42.0f, msg_w, msg_h});
    const float y = s.h - 16.0f - 26.0f;
    float x = s.w - pad - 72.0f;
    if (cancel_) {
      cancel_->set_bounds({x, y, 72.0f, 26.0f});
      x -= 82.0f;
    }
    ok_->set_bounds({x, y, 72.0f, 26.0f});
    View::layout();
  }

 private:
  View* title_ = nullptr;
  Label* message_ = nullptr;
  View* ok_ = nullptr;
  View* cancel_ = nullptr;
};

}  // namespace

class NativeConfirmPanel final : public View {
 public:
  NativeConfirmPanel(std::string message, std::string ok_label,
                     std::string cancel_label) {
    message_ = add_child(std::make_unique<Label>(std::move(message)));
    message_->set_font(FontSpec{12.0f, false, false});
    message_->set_wrap(true);
    message_->set_color(Theme::colors().text);
    auto* ok = new Button(std::move(ok_label));
    static_cast<Button*>(ok)->set_default(true);
    ok_ = add_child(std::unique_ptr<View>(ok));
    if (!cancel_label.empty()) {
      cancel_ =
          add_child(std::make_unique<Button>(std::move(cancel_label)));
    }
  }

  ~NativeConfirmPanel() override { state_->alive = false; }

  // `on_closed` gets the choice once the dialog has closed.
  void wire(Widget* dialog, std::function<void(bool)> on_closed) {
    dialog_ = dialog;
    static_cast<Button*>(ok_)->set_on_click([this] { choose(true); });
    if (cancel_)
      static_cast<Button*>(cancel_)->set_on_click([this] { choose(false); });
    dialog->set_on_close([state = state_, on_closed = std::move(on_closed)] {
      on_closed(state->ok);
    });
  }

  // Settles the result and closes the dialog. Later choices are ignored.
  void choose(bool ok) {
    if (state_->settled) return;
    state_->settled = true;
    state_->ok = ok;
    post_to_ui([state = state_, dialog = dialog_] {
      if (state->alive) dialog->close();
    });
  }

  void on_paint(Canvas& c) override {
    const auto& t = Theme::colors();
    const Size s = size();
    c.fill_rect({0, 0, s.w, s.h}, t.card);
    const Rect icon{20.0f, 24.0f, 24.0f, 24.0f};
    c.fill_rounded_rect(icon, 12.0f, Color::rgb(0x28, 0x5c, 0xa8));
    c.stroke_rounded_rect(icon.inset(1.0f), 11.0f, t.bevel_light, 1.8f);
    c.draw_text("?", {28.0f, 41.0f}, FontSpec{14.0f, true, false},
                t.titlebar_text);
  }

  void layout() override {
    const Size s = size();
    const float msg_x = 52.0f;
    const float msg_w = s.w - msg_x - 20.0f;
    const float msg_h = message_->preferred_height_for_width(msg_w);
    message_->set_bounds({msg_x, 24.0f, msg_w, msg_h});
    const float y = s.h - 12.0f - 26.0f;
    float x = s.w - 12.0f - 72.0f;
    if (cancel_) {
      cancel_->set_bounds({x, y, 72.0f, 26.0f});
      x -= 82.0f;
    }
    ok_->set_bounds({x, y, 72.0f, 26.0f});
    View::layout();
  }

 private:
  // Shared with callbacks that can run after the dialog is gone.
  struct State {
    bool settled = false;
    bool ok = false;
    bool alive = true;  // the dialog still owns this panel
  };

  std::shared_ptr<State> state_ = std::make_shared<State>();
  Widget* dialog_ = nullptr;
  Label* message_ = nullptr;
  View* ok_ = nullptr;
  View* cancel_ = nullptr;
};

std::unique_ptr<Widget> show_native_confirm(Widget& owner, std::string title,
                                            std::string message,
                                            ConfirmOptions opts,
                                            std::function<void()> on_closed) {
  WindowDesc desc;
  desc.title = std::move(title);
  desc.width = 380;
  const float msg_w = 380.0f - 52.0f - 20.0f;
  text::Layout msg_layout;
  msg_layout.set_base_style({12.5f}, Theme::colors().text);
  msg_layout.set_runs({{message, {}}});
  msg_layout.layout(msg_w);
  const float msg_h = msg_layout.height();
  desc.height = static_cast<int>(std::clamp(msg_h + 82.0f, 126.0f, 460.0f));

  auto dialog = Widget::create_dialog(desc, owner);
  if (!dialog) return nullptr;

  auto panel = std::make_unique<NativeConfirmPanel>(
      message, opts.ok_label, opts.cancel_label);
  NativeConfirmPanel* raw = panel.get();
  dialog->set_contents(std::move(panel));

  const bool modal = opts.modal;
  if (modal) owner.set_input_blocked(true);
  // The owner takes input again before the callbacks, which may open the
  // next modal dialog.
  raw->wire(dialog.get(),
            [&owner, modal, on_result = std::move(opts.on_result),
             on_closed = std::move(on_closed)](bool ok) {
              if (modal) owner.set_input_blocked(false);
              if (on_result) on_result(ok);
              if (on_closed) on_closed();
            });
  dialog->set_on_key([raw](const KeyEvent& e) {
    if (e.kind == KeyKind::Down && e.vk == kKeyEscape) {
      raw->choose(false);
      return true;
    }
    return false;
  });
  dialog->show();
  dialog->root().advance_focus(false);
  return dialog;
}

DialogLayer* show_confirm(RootView& root, std::string title,
                          std::string message, ConfirmOptions opts) {
  DialogLayer::Options dialog_opts;
  dialog_opts.name = title;
  dialog_opts.description = message;
  auto panel = std::make_unique<ConfirmPanel>(
      std::move(title), message, opts.ok_label, opts.cancel_label);
  ConfirmPanel* panel_ptr = panel.get();

  // Size to the message: fixed width, wrapped-message height + chrome.
  dialog_opts.panel_size.w = 380;
  const float msg_w = dialog_opts.panel_size.w - 36;
  text::Layout msg_layout;
  msg_layout.set_base_style({12.5f}, Theme::colors().text);
  msg_layout.set_runs({{message, {}}});
  msg_layout.layout(msg_w);
  const float msg_h = msg_layout.height();
  dialog_opts.panel_size.h = std::clamp(msg_h + 104.0f, 136.0f, 480.0f);

  DialogLayer* layer =
      DialogLayer::show(root, std::move(panel), dialog_opts);
  panel_ptr->wire(layer, std::move(opts.on_result));
  return layer;
}

}  // namespace kumiko
