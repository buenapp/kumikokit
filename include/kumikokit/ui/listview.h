#pragma once

#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/color.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

class ScrollView;

// Virtualized vertical list: only the rows intersecting the viewport are
// realized as views; scrolling recycles them through a pool. Row heights
// are variable and may depend on the list width (e.g. wrapped text).
//
// Models may supply a cheap estimated_row_height. With estimates, a row is
// passed to row_height only while it is in or near the viewport, and its
// measured height is kept until the width or the row content changes. A
// width change, reload or opening a long list therefore measures the visible
// rows, not the whole model. Without estimates every row is measured eagerly.
// Estimates are provisional: total_height, preferred_height_for_width,
// row_offset and row_at_offset describe the current layout using measured
// heights for known rows and sanitized estimates for the rest. Visible rows
// are measured before a layout pass finishes, so those values can shift
// slightly as estimates are replaced (the scroll bar may move a little).
// Scrolling to row_offset(index) places row index at the viewport top when
// the offset is not clamped at an end. When the first visible row starts
// above the viewport, only a change of list width rescales the same fraction
// of that row above the top edge (even if the row also grew). At the same
// width, a row that grows or shrinks keeps its visible text in place, with
// the offset limited by the end of the list. A row whose top is visible
// keeps its position.
//
// Place the ListView as the direct content of a ScrollView — its
// preferred_height_for_width reports the total row height and it reads
// the visible window from the ScrollView's content offset. Outside a
// ScrollView it renders its own top.
//
// The app supplies a Model (data + row content) and a row factory:
class ListView : public View {
 public:
  class Model {
   public:
    virtual ~Model() = default;
    virtual size_t row_count() const = 0;
    // Height of `index` when laid out `width` wide. Called for visible rows
    // only when estimates are supplied; the list never scrolls or calls back
    // into the model while this runs.
    virtual float row_height(size_t index, float width) const = 0;
    // Sentinel returned by estimated_row_height when a model has no
    // estimate. A model whose rows all return this value keeps the eager
    // measure-every-row behavior.
    static constexpr float kNoEstimate = std::numeric_limits<float>::lowest();
    // Optional cheap estimate for `index` at `width`. The default returns
    // kNoEstimate (no estimate); then the list measures every row eagerly as
    // before. A model with estimates should return a positive finite height.
    // Zero, negative, NaN and infinite results are clamped to a safe
    // provisional height; the list calls this for every row on load, reload
    // and width change, so it must not measure or call back into the list.
    virtual float estimated_row_height(size_t /*index*/, float /*width*/) const {
      return kNoEstimate;
    }
    // Fills a (possibly recycled) row view with the data at `index`.
    virtual void bind_row(View& row, size_t index) = 0;
    // Optional stable row identity used by accessibility collection
    // metadata. Zero means unset. index_of() is the reverse lookup and
    // returns kNoIndex when the id is unknown.
    static constexpr size_t kNoIndex = static_cast<size_t>(-1);
    virtual uint64_t item_id(size_t /*index*/) const { return 0; }
    virtual size_t index_of(uint64_t /*item_id*/) const { return kNoIndex; }
  };

  void set_model(Model* model);  // not owned
  Model* model() const { return model_; }
  void set_row_factory(std::function<std::unique_ptr<View>()> factory);
  // Optional background override; defaults to Theme::colors().chrome.
  void set_background(Color color) {
    background_ = color;
    invalidate();
  }

  // Single-row selection state. Selecting a row through accessibility or
  // set_selected_row updates SimpleListRow views automatically and reports
  // through on_selection_changed. Row indices clamp to no selection when
  // out of range.
  std::optional<size_t> selected_row() const { return selected_row_; }
  void set_selected_row(std::optional<size_t> row);
  void clear_selection() { set_selected_row(std::nullopt); }
  void set_on_selection_changed(
      std::function<void(std::optional<size_t>)> cb) {
    on_selection_changed_ = std::move(cb);
  }

  // Model data changed: drops every cached height. Without estimates this
  // measures every row; with estimates it rebuilds estimates and measures
  // only visible rows.
  void reload();

  // Incremental updates for append-heavy data (chat, logs). These keep the
  // measured heights of untouched rows so the cost stays proportional to
  // what changed. With estimates, new or changed rows stay estimated until
  // visible. A bad index or a count inconsistent with the model falls back
  // to `reload`.
  void row_appended();                 // one row at the end
  void rows_appended(size_t count);    // `count` rows at the end
  // `count` rows were inserted at `index`; rows before `index` keep their
  // heights and bindings, and new rows are measured when visible (or
  // immediately without estimates).
  void rows_inserted(size_t index, size_t count);
  // `count` existing rows at `index` changed. Without estimates only those
  // rows are measured and rebound; with estimates they are invalidated and
  // re-measured when visible.
  void rows_changed(size_t index, size_t count);
  // `count` rows at `index` were removed; remaining heights are kept and
  // later offsets shift by the removed height.
  void rows_removed(size_t index, size_t count);

  // When true, incremental changes and viewport height changes made while
  // the parent ScrollView is at the bottom keep it pinned to the bottom.
  // Otherwise the first visible row stays at its viewport position when
  // rows above it change height or the viewport height changes.
  void set_stick_to_bottom(bool stick) { stick_to_bottom_ = stick; }
  bool stick_to_bottom() const { return stick_to_bottom_; }
  bool keeps_scroll_at_bottom() const override { return stick_to_bottom_; }
  void prepare_scroll_viewport(Size old_viewport,
                               Size new_viewport) override;
  // Rows whose height is currently measured exactly (all rows without
  // estimates; visible rows plus previously measured rows with estimates).
  size_t measured_rows() const;
  // Row-height evaluations since the last reset, for tests.
  size_t height_evals() const { return height_evals_; }
  void reset_height_evals() { height_evals_ = 0; }
  // Prefix-sum offset entries written since the last reset, for tests.
  size_t offset_writes() const { return offset_writes_; }
  void reset_offset_writes() { offset_writes_ = 0; }

  size_t row_count() const { return heights_.size(); }
  // Provisional total height: measured heights where known plus sanitized
  // estimates for the remaining rows.
  float total_height() const;
  // First/last realized row indices, for tests and diagnostics.
  std::pair<size_t, size_t> realized_range() const;
  size_t pool_size() const { return pool_.size(); }

  // Row index containing list-local y in the provisional layout, clamped to
  // the last row.
  size_t row_at_offset(float y) const;
  // List-local y where `index` starts in the provisional layout (for scroll
  // anchoring math), clamped to the last row's start.
  float row_offset(size_t index) const;
  // Row intersecting the top of the ScrollView viewport. Pair with
  // ScrollView::set_on_scrolled for near-edge paging (chat scrollback).
  size_t first_visible_row() const;

  // Height query for a candidate content width. It does not move the scroll
  // position or the captured viewport anchor.
  float preferred_height_for_width(float width) const override;
  // Measures rows near the viewport for the chosen content width and
  // returns the resulting total height.
  float prepare_height_for_width(float width,
                                 float viewport_height) const override;
  void layout() override;
  // Paints the chrome background so rows over empty space and
  // translucent rows never show stale framebuffer content.
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::List; }
  std::string a11y_value() const override;
  a11y::Action a11y_actions() const override;
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;
  size_t a11y_item_count() const override { return row_count(); }

 private:
  static constexpr size_t kNoRebind = static_cast<size_t>(-1);

  struct ScrollAnchor {
    ScrollView* scroll = nullptr;
    float offset = 0;
    bool at_bottom = false;
    size_t row = 0;
    float screen_y = 0;  // row top relative to the viewport top
    float row_height = 0;
    float list_width = 0;  // list width the row heights were measured at
    bool valid = false;
  };

  void ensure_height_model(float width);
  void rebuild_offsets();
  void update_offsets_from(size_t first_changed);
  bool measure_row(size_t index, float width);
  float estimate_height(size_t index, float width) const;
  void fill_from_bottom(float width, float viewport_h);
  void fill_from_anchor(size_t anchor_row, float screen_y, float width,
                        float viewport_h);
  void fill_around(size_t anchor_row, float screen_y, float width,
                   float viewport_h);
  void measure_height_for_width(float width, float viewport_h);
  void prepare_estimates(float width, float scroll_hint, float viewport_h);
  void sync_rows_window(float width, float scroll, float viewport_h);
  float viewport_height() const;
  float scroll_hint() const;
  void release_rows();  // moves every realized row to the pool
  bool cache_clean() const;
  ScrollAnchor capture_scroll_anchor() const;
  void relayout_anchored(const ScrollAnchor& anchor, size_t anchor_row,
                         bool keep_anchor);
  void update_row_a11y(View& row, size_t index);
  void sync_realized_selection();

  Model* model_ = nullptr;
  std::function<std::unique_ptr<View>()> factory_;
  std::vector<float> heights_;   // current measured or estimated height
  std::vector<float> offsets_;   // prefix sums, size row_count + 1
  std::vector<unsigned char> measured_;  // 1 when heights_[i] is exact
  float measured_width_ = -1;
  bool uses_estimates_ = false;
  size_t height_evals_ = 0;
  size_t offset_writes_ = 0;
  bool measure_dirty_ = true;
  bool rebind_all_ = true;
  size_t rebind_from_ = kNoRebind;
  std::set<size_t> pending_rebind_;
  bool stick_to_bottom_ = false;
  ScrollAnchor pending_anchor_;
  bool pending_anchor_valid_ = false;
  bool pending_scroll_set_ = false;
  float pending_scroll_ = 0.0f;
  enum class HeightPlanMode { None, Bottom, Anchor, Top };
  HeightPlanMode height_plan_mode_ = HeightPlanMode::None;
  size_t height_plan_anchor_ = 0;
  float height_plan_screen_y_ = 0.0f;
  bool height_plan_around_ = true;
  float height_plan_width_ = -1.0f;
  float height_plan_viewport_h_ = -1.0f;
  float last_scroll_offset_ = 0.0f;
  float last_viewport_height_ = -1.0f;
  bool layout_valid_ = false;
  std::map<size_t, View*> active_;  // index -> row (owned as children)
  std::vector<std::unique_ptr<View>> pool_;
  std::optional<Color> background_;
  std::optional<size_t> selected_row_;
  std::optional<uint64_t> selected_item_id_;
  std::function<void(std::optional<size_t>)> on_selection_changed_;
  bool simple_rows_ = false;
};

// Opt-in row view for lists whose rows only need a text label. Exposes
// Role::ListItem with the label as its name and Select action; when created
// by a ListView, selecting it updates the list's selected_row() and the
// selected state follows the list.
class SimpleListRow : public View {
 public:
  explicit SimpleListRow(std::string label = {});
  void set_label(std::string label);
  const std::string& label() const { return label_; }
  void set_selected(bool selected);
  bool selected() const { return selected_; }
  void set_on_select(std::function<void()> cb);

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::ListItem; }
  std::string a11y_name() const override { return label_; }
  bool a11y_selected() const override { return selected_; }
  a11y::Action a11y_actions() const override { return a11y::Action::Select; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;
  void on_paint(Canvas& canvas) override;

 private:
  friend class ListView;
  std::string label_;
  bool selected_ = false;
  std::function<void()> on_select_;
  std::function<void()> list_select_;
};

}  // namespace kumiko
