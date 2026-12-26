#include "kumikokit/ui/listview.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/scrollview.h"

namespace kumiko {

namespace {

constexpr float kMinRowHeight = 1.0f;
constexpr float kMaxEstimatedHeight = 1.0e6f;

float sanitize_estimate(float height) {
  if (std::isnan(height) || !std::isfinite(height) ||
      height < kMinRowHeight)
    return kMinRowHeight;
  return std::min(height, kMaxEstimatedHeight);
}

float sanitize_measured(float height) {
  if (std::isnan(height) || !std::isfinite(height) ||
      height < kMinRowHeight)
    return kMinRowHeight;
  return height;
}

// Re-run layout after an incremental change so offsets and scroll
// extents follow the new row count. The parent layout may skip calling
// back into the list when its outer bounds did not change, so layout the
// list explicitly to apply pending rebinds.
void relayout(ListView& lv) {
  if (lv.parent()) lv.parent()->layout();
  lv.layout();
  lv.invalidate();
}

}  // namespace

void ListView::set_model(Model* model) {
  const std::optional<size_t> previous = selected_row_;
  const std::optional<uint64_t> selected_id = selected_item_id_;
  selected_row_.reset();
  selected_item_id_.reset();
  simple_rows_ = false;
  model_ = model;
  uses_estimates_ = false;
  pending_anchor_valid_ = false;
  pending_scroll_set_ = false;
  height_plan_mode_ = HeightPlanMode::None;
  layout_valid_ = false;
  last_scroll_offset_ = 0.0f;
  reload();
  std::optional<size_t> next;
  if (model_) {
    if (selected_id) {
      const size_t index = model_->index_of(*selected_id);
      if (index != Model::kNoIndex && index < model_->row_count())
        next = index;
    } else if (previous && *previous < model_->row_count()) {
      next = previous;
    }
  }
  if (next != previous) {
    selected_row_ = next;
    if (next) {
      const uint64_t id = model_->item_id(*next);
      if (id != 0) selected_item_id_ = id;
    }
    sync_realized_selection();
    const auto cb = on_selection_changed_;
    if (cb) cb(selected_row_);
  } else {
    selected_row_ = previous;
    selected_item_id_ = selected_id;
    sync_realized_selection();
  }
}

void ListView::set_row_factory(
    std::function<std::unique_ptr<View>()> factory) {
  factory_ = std::move(factory);
  // Rows built by the previous factory cannot be reused.
  simple_rows_ = false;
  release_rows();
  pool_.clear();
  reload();
}

void ListView::prepare_scroll_viewport(Size old_viewport, Size new_viewport) {
  (void)new_viewport;
  if (pending_anchor_valid_ || !model_ || heights_.empty() ||
      offsets_.size() != heights_.size() + 1)
    return;
  auto* sv = dynamic_cast<ScrollView*>(parent());
  if (!sv) return;
  ScrollAnchor anchor;
  anchor.scroll = sv;
  anchor.offset = sv->scroll_offset();
  const float old_max =
      std::max(0.0f, total_height() - old_viewport.h);
  anchor.at_bottom = anchor.offset >= old_max - 0.5f;
  const float top = std::max(0.0f, anchor.offset);
  const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), top);
  size_t row = static_cast<size_t>(
      std::max<ptrdiff_t>(0, (it - offsets_.begin()) - 1));
  row = std::min(row, heights_.size() - 1);
  anchor.row = row;
  anchor.screen_y = offsets_[row] - anchor.offset;
  anchor.row_height = heights_[row];
  anchor.valid = true;
  pending_anchor_ = anchor;
  pending_anchor_valid_ = true;
}

void ListView::release_rows() {
  while (!active_.empty()) {
    View* row = active_.begin()->second;
    active_.erase(active_.begin());
    pool_.push_back(remove_child(row));
  }
}

void ListView::update_row_a11y(View& row, size_t index) {
  row.a11y_item_count_ = heights_.size();
  row.a11y_index_in_set_ = index;
  row.a11y_item_id_ = model_ ? model_->item_id(index) : 0;
  if (auto* simple = dynamic_cast<SimpleListRow*>(&row)) {
    simple_rows_ = true;
    simple->list_select_ = [this, index] { set_selected_row(index); };
    simple->set_selected(selected_row_ && *selected_row_ == index);
  }
}

void ListView::sync_realized_selection() {
  for (const auto& [index, row] : active_) {
    if (auto* simple = dynamic_cast<SimpleListRow*>(row)) {
      const bool want = selected_row_ && *selected_row_ == index;
      if (simple->selected() != want) {
        simple->set_selected(want);
        a11y::notify(*simple, a11y::Change::Selected);
      }
    }
  }
}

void ListView::set_selected_row(std::optional<size_t> row) {
  if (row && (!model_ || *row >= model_->row_count())) row.reset();
  if (selected_row_ == row) return;
  selected_row_ = row;
  selected_item_id_.reset();
  if (row && model_) {
    const uint64_t id = model_->item_id(*row);
    if (id != 0) selected_item_id_ = id;
  }
  sync_realized_selection();
  a11y::notify(*this, a11y::Change::Selection | a11y::Change::Value);
  const auto cb = on_selection_changed_;
  if (cb) cb(selected_row_);
}

std::string ListView::a11y_value() const {
  if (!simple_rows_ || !selected_row_) return {};
  auto it = active_.find(*selected_row_);
  if (it != active_.end()) {
    const std::string name = it->second->a11y_name();
    if (!name.empty()) return name;
    const std::string value = it->second->a11y_value();
    if (!value.empty()) return value;
  }
  return std::to_string(*selected_row_);
}

a11y::Action ListView::a11y_actions() const {
  return simple_rows_ && row_count() > 0
             ? a11y::Action::Select | a11y::Action::ClearSelection
             : a11y::Action::None;
}

bool ListView::a11y_perform(a11y::Action action, std::string_view value,
                            double number) {
  if (action == a11y::Action::ClearSelection) {
    if (!model_ || !simple_rows_) return false;
    clear_selection();
    return true;
  }
  if (action != a11y::Action::Select)
    return View::a11y_perform(action, value, number);
  if (!model_ || heights_.empty() || !simple_rows_) return false;
  std::optional<size_t> index;
  if (!value.empty()) {
    constexpr size_t kMax = static_cast<size_t>(-1);
    size_t parsed = 0;
    bool ok = true;
    for (const char ch : value) {
      if (ch < '0' || ch > '9') {
        ok = false;
        break;
      }
      const size_t digit = static_cast<size_t>(ch - '0');
      if (parsed > (kMax - digit) / 10) {
        ok = false;
        break;
      }
      parsed = parsed * 10 + digit;
    }
    if (ok) index = parsed;
  } else if (number > 0.0 &&
             number <= static_cast<double>(std::numeric_limits<size_t>::max()) &&
             number == std::floor(number)) {
    index = static_cast<size_t>(number);
  }
  if (!index || *index >= heights_.size()) return false;
  set_selected_row(index);
  return true;
}

bool ListView::cache_clean() const {
  return model_ && !measure_dirty_ && measured_width_ >= 0.0f &&
         measured_.size() == heights_.size() &&
         offsets_.size() == heights_.size() + 1;
}

ListView::ScrollAnchor ListView::capture_scroll_anchor() const {
  ScrollAnchor anchor;
  auto* sv = dynamic_cast<ScrollView*>(parent());
  if (!sv) return anchor;
  anchor.scroll = sv;
  anchor.offset = sv->scroll_offset();
  const float old_viewport_h =
      layout_valid_ && last_viewport_height_ > 0.0f ? last_viewport_height_
                                                     : sv->size().h;
  const float old_max =
      std::max(0.0f, total_height() - old_viewport_h);
  anchor.at_bottom = anchor.offset >= old_max - 0.5f;
  if (heights_.empty() || offsets_.size() < 2) return anchor;
  const float top = std::max(0.0f, anchor.offset);
  const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), top);
  size_t row = static_cast<size_t>(
      std::max<ptrdiff_t>(0, (it - offsets_.begin()) - 1));
  row = std::min(row, heights_.size() - 1);
  anchor.row = row;
  anchor.screen_y = offsets_[row] - anchor.offset;
  anchor.row_height = heights_[row];
  anchor.valid = true;
  return anchor;
}

void ListView::relayout_anchored(const ScrollAnchor& anchor,
                                 size_t anchor_row, bool keep_anchor) {
  relayout(*this);
  if (!anchor.scroll) return;
  if (anchor.at_bottom && stick_to_bottom_) {
    anchor.scroll->set_scroll_offset(anchor.scroll->max_scroll());
    return;
  }
  if (!keep_anchor || !anchor.valid || heights_.empty() ||
      offsets_.size() < 2)
    return;
  const size_t row = std::min(anchor_row, heights_.size() - 1);
  anchor.scroll->set_scroll_offset(offsets_[row] - anchor.screen_y);
}

void ListView::rebuild_offsets() {
  const size_t n = heights_.size();
  offsets_.resize(n + 1);
  float y = 0.0f;
  offsets_[0] = 0.0f;
  ++offset_writes_;
  for (size_t i = 0; i < n; ++i) {
    y += heights_[i];
    offsets_[i + 1] = y;
    ++offset_writes_;
  }
}

void ListView::update_offsets_from(size_t first_changed) {
  const size_t n = heights_.size();
  if (first_changed >= n) return;
  float y = offsets_[first_changed];
  for (size_t i = first_changed; i < n; ++i) {
    y += heights_[i];
    offsets_[i + 1] = y;
    ++offset_writes_;
  }
}

float ListView::estimate_height(size_t index, float width) const {
  return sanitize_estimate(model_->estimated_row_height(index, width));
}

bool ListView::measure_row(size_t index, float width) {
  const float h = sanitize_measured(model_->row_height(index, width));
  ++height_evals_;
  heights_[index] = h;
  measured_[index] = 1;
  return true;
}

void ListView::fill_from_bottom(float width, float viewport_h) {
  if (heights_.empty()) return;
  const float need = std::max(0.0f, viewport_h);
  float span = 0.0f;
  size_t first_changed = heights_.size();
  for (size_t i = heights_.size(); i-- > 0;) {
    if (!measured_[i] && measure_row(i, width))
      first_changed = std::min(first_changed, i);
    span += heights_[i];
    if (span >= need) break;
  }
  update_offsets_from(first_changed);
}

void ListView::fill_from_anchor(size_t anchor_row, float screen_y, float width,
                                float viewport_h) {
  if (heights_.empty()) return;
  const size_t start = std::min(anchor_row, heights_.size() - 1);
  const float need = std::max(0.0f, viewport_h - screen_y);
  float span = 0.0f;
  size_t first_changed = heights_.size();
  for (size_t i = start; i < heights_.size(); ++i) {
    if (!measured_[i] && measure_row(i, width))
      first_changed = std::min(first_changed, i);
    span += heights_[i];
    if (span >= need) {
      if (screen_y + span <= viewport_h + 0.01f &&
          i + 1 < heights_.size() && !measured_[i + 1] &&
          measure_row(i + 1, width)) {
        first_changed = std::min(first_changed, i + 1);
      }
      break;
    }
  }
  update_offsets_from(first_changed);
}

void ListView::fill_around(size_t anchor_row, float screen_y, float width,
                           float viewport_h) {
  if (heights_.empty()) return;
  const size_t anchor = std::min(anchor_row, heights_.size() - 1);
  size_t first_changed = heights_.size();
  if (screen_y > 0.0f) {
    float span = 0.0f;
    for (size_t i = anchor; i-- > 0;) {
      if (!measured_[i] && measure_row(i, width))
        first_changed = std::min(first_changed, i);
      span += heights_[i];
      if (span >= screen_y) break;
    }
  }
  const float need = std::max(0.0f, viewport_h - screen_y);
  float span = 0.0f;
  for (size_t i = anchor; i < heights_.size(); ++i) {
    if (!measured_[i] && measure_row(i, width))
      first_changed = std::min(first_changed, i);
    span += heights_[i];
    if (span >= need) {
      if (screen_y + span <= viewport_h + 0.01f &&
          i + 1 < heights_.size() && !measured_[i + 1] &&
          measure_row(i + 1, width)) {
        first_changed = std::min(first_changed, i + 1);
      }
      break;
    }
  }
  update_offsets_from(first_changed);
}

float ListView::viewport_height() const {
  return parent() ? parent()->size().h : size().h;
}

float ListView::scroll_hint() const {
  if (auto* sv = dynamic_cast<ScrollView*>(parent()))
    return sv->scroll_offset();
  return std::max(0.0f, -bounds().y);
}

void ListView::measure_height_for_width(float width, float viewport_h) {
  if (!model_ || !uses_estimates_ || heights_.empty()) return;
  const size_t n = heights_.size();
  height_plan_mode_ = HeightPlanMode::None;
  height_plan_width_ = width;
  height_plan_viewport_h_ = viewport_h;
  if (pending_anchor_valid_) {
    const ScrollAnchor& a = pending_anchor_;
    if (a.at_bottom && stick_to_bottom_) {
      fill_from_bottom(width, viewport_h);
      return;
    }
    if (a.valid) {
      const size_t anchor = std::min(a.row, n - 1);
      if (!measured_[anchor]) {
        measure_row(anchor, width);
        update_offsets_from(anchor);
      }
      float screen_y = a.screen_y;
      if (a.screen_y < -0.01f && a.row_height > 0.0f &&
          measured_[anchor]) {
        const float new_height = heights_[anchor];
        if (new_height > 0.0f &&
            std::fabs(new_height - a.row_height) > 0.0001f) {
          screen_y = a.screen_y * (new_height / a.row_height);
        }
      }
      fill_around(anchor, screen_y, width, viewport_h);
      return;
    }
  }
  const bool old_layout =
      layout_valid_ && measured_width_ == width &&
      offsets_.size() == heights_.size() + 1;
  const float old_viewport_h =
      old_layout && last_viewport_height_ > 0.0f ? last_viewport_height_
                                                 : viewport_h;
  const float old_max_scroll =
      std::max(0.0f, total_height() - old_viewport_h);
  const float current_max =
      std::max(0.0f, total_height() - viewport_h);
  const float hint = std::clamp(scroll_hint(), 0.0f, current_max);
  ScrollView* scroll_view = dynamic_cast<ScrollView*>(parent());
  const bool explicit_bottom =
      scroll_view && scroll_view->bottom_scroll_request_pending();
  bool bottom_request = explicit_bottom;
  if (!bottom_request && stick_to_bottom_ && old_layout &&
      last_scroll_offset_ >= old_max_scroll - 0.5f &&
      hint >= old_max_scroll - 0.5f) {
    bottom_request = true;
  }
  bool continuity = false;
  size_t anchor = 0;
  float expected_screen = 0.0f;
  if (!bottom_request && old_layout) {
    const float old_scroll = last_scroll_offset_;
    const auto it = std::upper_bound(offsets_.begin(), offsets_.end(),
                                     std::max(0.0f, old_scroll));
    size_t start = static_cast<size_t>(std::max<ptrdiff_t>(
        0, (it - offsets_.begin()) - 1));
    start = std::min(start, n - 1);
    for (size_t i = start; i < n; ++i) {
      const float old_screen = offsets_[i] - old_scroll;
      if (old_screen >= viewport_h) break;
      const float old_height = heights_[i];
      if (old_screen + old_height <= 0.0f) continue;
      const float expected = offsets_[i] - hint;
      if (expected + old_height > 0.0f && expected < viewport_h) {
        anchor = i;
        expected_screen = expected;
        continuity = true;
        break;
      }
    }
  }
  if (!bottom_request && !continuity && old_layout && hint > 0.001f &&
      hint >= current_max - 0.5f) {
    bottom_request = true;
  }
  if (bottom_request) {
    height_plan_mode_ = HeightPlanMode::Bottom;
    fill_from_bottom(width, viewport_h);
  } else if (continuity) {
    height_plan_mode_ = HeightPlanMode::Anchor;
    height_plan_anchor_ = anchor;
    height_plan_screen_y_ = expected_screen;
    height_plan_around_ = true;
    fill_around(anchor, expected_screen, width, viewport_h);
  } else if (hint <= 0.001f) {
    height_plan_mode_ = HeightPlanMode::Top;
    fill_from_anchor(0, 0.0f, width, viewport_h);
  } else {
    const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), hint);
    size_t anchor_row = static_cast<size_t>(
        std::max<ptrdiff_t>(0, (it - offsets_.begin()) - 1));
    anchor_row = std::min(anchor_row, n - 1);
    const float screen_y = offsets_[anchor_row] - hint;
    height_plan_mode_ = HeightPlanMode::Anchor;
    height_plan_anchor_ = anchor_row;
    height_plan_screen_y_ = screen_y;
    height_plan_around_ = false;
    fill_from_anchor(anchor_row, screen_y, width, viewport_h);
  }
}

void ListView::prepare_estimates(float width, float scroll_hint_value,
                                 float viewport_h) {
  const size_t n = heights_.size();
  if (n == 0) {
    if (offsets_.size() != 1) offsets_.assign(1, 0.0f);
    pending_scroll_ = 0.0f;
    pending_scroll_set_ = true;
    return;
  }
  ScrollView* scroll_view = dynamic_cast<ScrollView*>(parent());
  const bool explicit_bottom =
      scroll_view && scroll_view->take_bottom_scroll_request();
  const bool old_layout =
      layout_valid_ && measured_width_ == width &&
      offsets_.size() == heights_.size() + 1;
  const float old_viewport_h =
      old_layout && last_viewport_height_ > 0.0f ? last_viewport_height_
                                                 : viewport_h;
  const float old_max_scroll =
      std::max(0.0f, total_height() - old_viewport_h);

  bool handled = false;
  if (pending_anchor_valid_) {
    const ScrollAnchor& a = pending_anchor_;
    if (a.at_bottom && stick_to_bottom_) {
      fill_from_bottom(width, viewport_h);
      pending_scroll_ = std::max(0.0f, total_height() - viewport_h);
      handled = true;
    } else if (a.valid) {
      const size_t anchor = std::min(a.row, n - 1);
      if (!measured_[anchor]) {
        measure_row(anchor, width);
        update_offsets_from(anchor);
      }
      float screen_y = a.screen_y;
      if (a.screen_y < -0.01f && a.row_height > 0.0f &&
          measured_[anchor]) {
        const float new_height = heights_[anchor];
        if (new_height > 0.0f &&
            std::fabs(new_height - a.row_height) > 0.0001f) {
          screen_y = a.screen_y * (new_height / a.row_height);
        }
      }
      auto settle_anchor = [&]() {
        const float desired = offsets_[anchor] - screen_y;
        const float max_scroll = std::max(0.0f, total_height() - viewport_h);
        if (desired < -0.001f || desired > max_scroll + 0.001f) return false;
        fill_from_anchor(anchor, screen_y, width, viewport_h);
        const float desired_new = offsets_[anchor] - screen_y;
        const float max_new = std::max(0.0f, total_height() - viewport_h);
        if (desired_new < -0.001f || desired_new > max_new + 0.001f)
          return false;
        pending_scroll_ = std::max(0.0f, desired_new);
        return true;
      };
      if (!settle_anchor()) {
        fill_from_bottom(width, viewport_h);
        if (!settle_anchor())
          pending_scroll_ = std::max(0.0f, total_height() - viewport_h);
      }
      handled = true;
    }
  }

  if (!handled) {
    const float current_max =
        std::max(0.0f, total_height() - viewport_h);
    const float hint = std::clamp(scroll_hint_value, 0.0f, current_max);
    bool bottom_request = explicit_bottom;
    if (!bottom_request && stick_to_bottom_ && old_layout &&
        last_scroll_offset_ >= old_max_scroll - 0.5f &&
        hint >= old_max_scroll - 0.5f) {
      bottom_request = true;
    }
    bool continuity = false;
    bool plan_top = false;
    bool plan_around = true;
    size_t anchor = 0;
    float expected_screen = 0.0f;
    const bool plan_ok =
        height_plan_mode_ != HeightPlanMode::None &&
        std::fabs(height_plan_width_ - width) <= 0.001f &&
        std::fabs(height_plan_viewport_h_ - viewport_h) <= 0.001f;
    if (!bottom_request && plan_ok) {
      if (height_plan_mode_ == HeightPlanMode::Bottom) {
        bottom_request = true;
      } else if (height_plan_mode_ == HeightPlanMode::Top) {
        plan_top = true;
      } else {
        anchor = std::min(height_plan_anchor_, n - 1);
        expected_screen = height_plan_screen_y_;
        plan_around = height_plan_around_;
        continuity = true;
      }
    }
    if (!plan_ok && !bottom_request && !continuity && old_layout) {
      const float old_scroll = last_scroll_offset_;
      size_t start = 0;
      const auto it = std::upper_bound(offsets_.begin(), offsets_.end(),
                                       std::max(0.0f, old_scroll));
      start = static_cast<size_t>(std::max<ptrdiff_t>(
          0, (it - offsets_.begin()) - 1));
      start = std::min(start, n - 1);
      for (size_t i = start; i < n; ++i) {
        const float old_screen = offsets_[i] - old_scroll;
        if (old_screen >= viewport_h) break;
        const float old_height = heights_[i];
        if (old_screen + old_height <= 0.0f) continue;
        const float expected = offsets_[i] - hint;
        if (expected + old_height > 0.0f && expected < viewport_h) {
          anchor = i;
          expected_screen = expected;
          continuity = true;
          break;
        }
      }
    }
    if (!plan_ok && !bottom_request && !continuity && old_layout &&
        hint > 0.001f && hint >= current_max - 0.5f) {
      bottom_request = true;
    }
    if (bottom_request) {
      fill_from_bottom(width, viewport_h);
      pending_scroll_ = std::max(0.0f, total_height() - viewport_h);
    } else if (continuity) {
      if (plan_around)
        fill_around(anchor, expected_screen, width, viewport_h);
      else
        fill_from_anchor(anchor, expected_screen, width, viewport_h);
      const float desired = offsets_[anchor] - expected_screen;
      const float max_new =
          std::max(0.0f, total_height() - viewport_h);
      if (desired > max_new + 0.001f) {
        fill_from_bottom(width, viewport_h);
        pending_scroll_ = std::max(0.0f, total_height() - viewport_h);
      } else {
        pending_scroll_ = std::max(0.0f, desired);
      }
    } else if (plan_top || hint <= 0.001f) {
      fill_from_anchor(0, 0.0f, width, viewport_h);
      pending_scroll_ = 0.0f;
    } else {
      const auto it = std::upper_bound(offsets_.begin(), offsets_.end(),
                                       hint);
      size_t anchor_row = static_cast<size_t>(std::max<ptrdiff_t>(
          0, (it - offsets_.begin()) - 1));
      anchor_row = std::min(anchor_row, n - 1);
      const float screen_y = offsets_[anchor_row] - hint;
      fill_from_anchor(anchor_row, screen_y, width, viewport_h);
      const float desired = offsets_[anchor_row] - screen_y;
      const float max_new =
          std::max(0.0f, total_height() - viewport_h);
      if (desired > max_new + 0.001f) {
        fill_from_bottom(width, viewport_h);
        pending_scroll_ = std::max(0.0f, total_height() - viewport_h);
      } else {
        pending_scroll_ = std::max(0.0f, desired);
      }
    }
  }
  height_plan_mode_ = HeightPlanMode::None;
  pending_scroll_set_ = true;
}

void ListView::reload() {
  const std::optional<size_t> previous = selected_row_;
  const std::optional<uint64_t> selected_id = selected_item_id_;
  if (uses_estimates_ && model_ && !pending_anchor_valid_ &&
      !heights_.empty() && offsets_.size() == heights_.size() + 1) {
    const ScrollAnchor anchor = capture_scroll_anchor();
    if (anchor.scroll) {
      pending_anchor_ = anchor;
      pending_anchor_valid_ = true;
    }
  }
  // Row content may have changed height, so drop every cached height.
  measure_dirty_ = true;
  heights_.clear();
  offsets_.clear();
  measured_.clear();
  rebind_all_ = true;
  rebind_from_ = kNoRebind;
  pending_rebind_.clear();
  pending_scroll_set_ = false;
  height_plan_mode_ = HeightPlanMode::None;
  layout_valid_ = false;
  relayout(*this);
  std::optional<size_t> next;
  if (model_) {
    if (selected_id) {
      const size_t index = model_->index_of(*selected_id);
      if (index != Model::kNoIndex && index < model_->row_count())
        next = index;
    } else if (previous && *previous < model_->row_count()) {
      next = previous;
    }
  }
  if (next != selected_row_)
    set_selected_row(next);
  else
    sync_realized_selection();
  a11y::notify(*this, a11y::Change::Structure);
}

void ListView::row_appended() { rows_appended(1); }

void ListView::rows_appended(size_t count) {
  if (count == 0 || !model_) return;
  const size_t old_n = heights_.size();
  const size_t n = model_->row_count();
  if (!cache_clean() || n < old_n || n - old_n != count) {
    reload();
    return;
  }
  if (!uses_estimates_) {
    const ScrollAnchor anchor = capture_scroll_anchor();
    relayout_anchored(anchor, anchor.row, anchor.valid);
    a11y::notify(*this, a11y::Change::Structure);
    return;
  }
  const ScrollAnchor anchor = capture_scroll_anchor();
  const float width = measured_width_;
  heights_.resize(n);
  measured_.resize(n, 0);
  offsets_.resize(n + 1);
  float y = offsets_[old_n];
  for (size_t i = old_n; i < n; ++i) {
    heights_[i] = estimate_height(i, width);
    y += heights_[i];
    offsets_[i + 1] = y;
    ++offset_writes_;
  }
  if (anchor.scroll) {
    pending_anchor_ = anchor;
    pending_anchor_valid_ = true;
  }
  layout_valid_ = false;
  pending_scroll_set_ = false;
  relayout(*this);
  a11y::notify(*this, a11y::Change::Structure);
}

void ListView::rows_inserted(size_t index, size_t count) {
  if (count == 0 || !model_) return;
  const size_t old_n = heights_.size();
  const size_t n = model_->row_count();
  if (!cache_clean() || index > old_n || n < old_n || n - old_n != count) {
    reload();
    return;
  }
  const ScrollAnchor anchor = capture_scroll_anchor();
  const size_t mapped =
      (anchor.valid && anchor.row >= index) ? anchor.row + count : anchor.row;
  std::optional<size_t> adjusted = selected_row_;
  if (adjusted && *adjusted >= index) *adjusted += count;
  if (!uses_estimates_) {
    // Shift the existing suffix right and measure only the inserted rows.
    heights_.resize(n);
    for (size_t i = old_n; i > index; --i)
      heights_[i - 1 + count] = heights_[i - 1];
    measured_.resize(n, 1);
    const float width = measured_width_;
    for (size_t i = index; i < index + count; ++i) {
      const float h = sanitize_measured(model_->row_height(i, width));
      ++height_evals_;
      heights_[i] = h;
    }
    const float base = offsets_[index];
    offsets_.resize(n + 1);
    float y = base;
    for (size_t i = index; i < n; ++i) {
      y += heights_[i];
      offsets_[i + 1] = y;
      ++offset_writes_;
    }
    rebind_from_ = std::min(rebind_from_, index);
    relayout_anchored(anchor, mapped, anchor.valid);
    if (adjusted != selected_row_)
      set_selected_row(adjusted);
    else
      sync_realized_selection();
    a11y::notify(*this, a11y::Change::Structure);
    return;
  }
  const float width = measured_width_;
  heights_.insert(heights_.begin() + index, count, 0.0f);
  measured_.insert(measured_.begin() + index, count, 0);
  for (size_t i = index; i < index + count; ++i)
    heights_[i] = estimate_height(i, width);
  {
    const float base = offsets_[index];
    offsets_.resize(n + 1);
    float y = base;
    for (size_t i = index; i < n; ++i) {
      y += heights_[i];
      offsets_[i + 1] = y;
      ++offset_writes_;
    }
  }
  rebind_from_ = std::min(rebind_from_, index);
  if (anchor.scroll) {
    pending_anchor_ = anchor;
    pending_anchor_.row = mapped;
    pending_anchor_valid_ = true;
  }
  layout_valid_ = false;
  pending_scroll_set_ = false;
  relayout(*this);
  if (adjusted != selected_row_)
    set_selected_row(adjusted);
  else
    sync_realized_selection();
  a11y::notify(*this, a11y::Change::Structure);
}

void ListView::rows_changed(size_t index, size_t count) {
  if (count == 0 || !model_) return;
  const size_t n = heights_.size();
  if (!cache_clean() || model_->row_count() != n || index > n ||
      count > n - index) {
    reload();
    return;
  }
  const ScrollAnchor anchor = capture_scroll_anchor();
  const float width = measured_width_;
  if (!uses_estimates_) {
    for (size_t i = index; i < index + count; ++i) {
      const float h = sanitize_measured(model_->row_height(i, width));
      ++height_evals_;
      heights_[i] = h;
    }
    float y = offsets_[index];
    for (size_t i = index; i < n; ++i) {
      y += heights_[i];
      offsets_[i + 1] = y;
      ++offset_writes_;
    }
    for (size_t i = index; i < index + count; ++i)
      pending_rebind_.insert(i);
    relayout_anchored(anchor, anchor.row, anchor.valid);
    a11y::notify(*this, a11y::Change::Structure);
    return;
  }
  for (size_t i = index; i < index + count; ++i) {
    heights_[i] = estimate_height(i, width);
    measured_[i] = 0;
    pending_rebind_.insert(i);
  }
  {
    float y = offsets_[index];
    for (size_t i = index; i < n; ++i) {
      y += heights_[i];
      offsets_[i + 1] = y;
      ++offset_writes_;
    }
  }
  if (anchor.scroll) {
    pending_anchor_ = anchor;
    pending_anchor_valid_ = true;
  }
  layout_valid_ = false;
  pending_scroll_set_ = false;
  relayout(*this);
  a11y::notify(*this, a11y::Change::Structure);
}

void ListView::rows_removed(size_t index, size_t count) {
  if (count == 0 || !model_) return;
  const size_t old_n = heights_.size();
  const size_t n = model_->row_count();
  if (!cache_clean() || count > old_n || index > old_n - count ||
      n != old_n - count) {
    reload();
    return;
  }
  const ScrollAnchor anchor = capture_scroll_anchor();
  size_t mapped = anchor.row;
  bool keep_anchor = anchor.valid;
  if (anchor.valid) {
    if (anchor.row >= index + count)
      mapped = anchor.row - count;
    else if (anchor.row >= index)
      keep_anchor = false;
  }
  const float removed = offsets_[index + count] - offsets_[index];
  std::optional<size_t> adjusted = selected_row_;
  if (adjusted) {
    if (*adjusted >= index && *adjusted < index + count)
      adjusted.reset();
    else if (*adjusted >= index + count)
      *adjusted -= count;
  }
  heights_.erase(heights_.begin() + index,
                 heights_.begin() + index + count);
  measured_.erase(measured_.begin() + index,
                  measured_.begin() + index + count);
  offsets_.erase(offsets_.begin() + index + 1,
                 offsets_.begin() + index + 1 + count);
  if (removed != 0.0f) {
    for (size_t i = index + 1; i < offsets_.size(); ++i) {
      offsets_[i] -= removed;
      ++offset_writes_;
    }
  }
  rebind_from_ = std::min(rebind_from_, index);
  if (!uses_estimates_) {
    relayout_anchored(anchor, mapped, keep_anchor);
    if (adjusted != selected_row_)
      set_selected_row(adjusted);
    else
      sync_realized_selection();
    a11y::notify(*this, a11y::Change::Structure);
    return;
  }
  if (anchor.scroll) {
    pending_anchor_ = anchor;
    pending_anchor_.row = mapped;
    pending_anchor_.valid = keep_anchor;
    pending_anchor_valid_ = true;
  }
  layout_valid_ = false;
  pending_scroll_set_ = false;
  relayout(*this);
  if (adjusted != selected_row_)
    set_selected_row(adjusted);
  else
    sync_realized_selection();
  a11y::notify(*this, a11y::Change::Structure);
}

float ListView::total_height() const {
  return offsets_.empty() ? 0.0f : offsets_.back();
}

size_t ListView::measured_rows() const {
  size_t count = 0;
  for (unsigned char measured : measured_)
    if (measured) ++count;
  return count;
}

std::pair<size_t, size_t> ListView::realized_range() const {
  if (active_.empty()) return {0, 0};
  return {active_.begin()->first, active_.rbegin()->first};
}

size_t ListView::row_at_offset(float y) const {
  auto* self = const_cast<ListView*>(this);
  self->ensure_height_model(size().w);
  const size_t n = heights_.size();
  if (n == 0) return 0;
  const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), y);
  const size_t idx =
      static_cast<size_t>(std::max<ptrdiff_t>(0, (it - offsets_.begin()) - 1));
  return std::min(idx, n - 1);
}

float ListView::row_offset(size_t index) const {
  auto* self = const_cast<ListView*>(this);
  self->ensure_height_model(size().w);
  if (offsets_.size() < 2) return 0.0f;
  return offsets_[std::min(index, offsets_.size() - 2)];
}

size_t ListView::first_visible_row() const {
  // As ScrollView content our bounds sit at y = -scroll_offset.
  return row_at_offset(std::max(0.0f, -bounds().y));
}

float ListView::preferred_height_for_width(float width) const {
  if (!model_) return 0.0f;
  const size_t n = model_->row_count();
  if (n == 0) return 0.0f;
  if (uses_estimates_ && !measure_dirty_ && measured_width_ == width &&
      heights_.size() == n && offsets_.size() == n + 1)
    return total_height();
  bool has_estimates = false;
  float total = 0.0f;
  for (size_t i = 0; i < n; ++i) {
    const float raw = model_->estimated_row_height(i, width);
    if (raw != Model::kNoEstimate) has_estimates = true;
    total += sanitize_estimate(raw);
  }
  if (has_estimates) return total;
  auto* self = const_cast<ListView*>(this);
  self->ensure_height_model(width);
  return self->total_height();
}

float ListView::prepare_height_for_width(float width,
                                         float viewport_height) const {
  auto* self = const_cast<ListView*>(this);
  self->height_plan_mode_ = HeightPlanMode::None;
  self->ensure_height_model(width);
  if (!self->model_) return 0.0f;
  if (self->uses_estimates_)
    self->measure_height_for_width(width, viewport_height);
  return self->total_height();
}

void ListView::layout() {
  if (!model_ || !factory_) {
    release_rows();
    last_viewport_height_ = -1.0f;
    return;
  }
  const float width = size().w;
  const float viewport = viewport_height();
  if (!pending_anchor_valid_ && layout_valid_ && !heights_.empty() &&
      (width != measured_width_ ||
       (last_viewport_height_ > 0.0f &&
        std::fabs(viewport - last_viewport_height_) > 0.001f))) {
    const ScrollAnchor anchor = capture_scroll_anchor();
    if (anchor.scroll) {
      pending_anchor_ = anchor;
      pending_anchor_valid_ = true;
    }
  }
  ensure_height_model(width);
  ScrollView* sv = dynamic_cast<ScrollView*>(parent());
  if (!uses_estimates_) {
    const float maximum = std::max(0.0f, total_height() - viewport);
    float target = std::clamp(scroll_hint(), 0.0f, maximum);
    if (pending_anchor_valid_) {
      const ScrollAnchor& a = pending_anchor_;
      const size_t n = heights_.size();
      if (n == 0) {
        target = 0.0f;
      } else if (a.at_bottom && stick_to_bottom_) {
        target = maximum;
      } else if (a.valid) {
        const size_t row = std::min(a.row, n - 1);
        float screen_y = a.screen_y;
        if (a.screen_y < -0.01f && a.row_height > 0.0f) {
          const float new_height = heights_[row];
          if (new_height > 0.0f &&
              std::fabs(new_height - a.row_height) > 0.0001f) {
            screen_y = a.screen_y * (new_height / a.row_height);
          }
        }
        target = std::clamp(offsets_[row] - screen_y, 0.0f, maximum);
      }
    }
    sync_rows_window(width, target, viewport);
    pending_anchor_valid_ = false;
    pending_scroll_set_ = false;
    height_plan_mode_ = HeightPlanMode::None;
    layout_valid_ = true;
    last_scroll_offset_ = target;
    last_viewport_height_ = viewport;
    if (sv && std::fabs(sv->scroll_offset() - target) > 0.01f)
      sv->set_scroll_offset(target);
    View::layout();
    return;
  }
  if (!pending_scroll_set_)
    prepare_estimates(width, scroll_hint(), viewport);
  const float target = pending_scroll_;
  sync_rows_window(width, target, viewport);
  pending_anchor_valid_ = false;
  pending_scroll_set_ = false;
  height_plan_mode_ = HeightPlanMode::None;
  layout_valid_ = true;
  last_scroll_offset_ = target;
  last_viewport_height_ = viewport;
  if (sv && std::fabs(sv->scroll_offset() - target) > 0.01f)
    sv->set_scroll_offset(target);
  View::layout();
}

void ListView::ensure_height_model(float width) {
  const size_t n = model_ ? model_->row_count() : 0;
  const bool sizes_ok =
      !measure_dirty_ && measured_width_ == width && heights_.size() == n &&
      measured_.size() == n && offsets_.size() == n + 1;
  if (sizes_ok && model_) return;
  if (!model_) {
    measure_dirty_ = false;
    measured_width_ = width;
    uses_estimates_ = false;
    heights_.clear();
    measured_.clear();
    offsets_.assign(1, 0.0f);
    pending_anchor_valid_ = false;
    pending_scroll_set_ = false;
    layout_valid_ = false;
    last_scroll_offset_ = 0.0f;
    return;
  }
  const bool cache_shape_ok =
      !measure_dirty_ && measured_width_ == width &&
      measured_.size() == heights_.size() &&
      offsets_.size() == heights_.size() + 1;
  if (!uses_estimates_ && cache_shape_ok && n >= heights_.size()) {
    const size_t old_n = heights_.size();
    if (old_n == n) return;
    heights_.reserve(n);
    offsets_.reserve(n + 1);
    measured_.reserve(n);
    float y = offsets_.empty() ? 0.0f : offsets_.back();
    if (offsets_.empty()) offsets_.push_back(0.0f);
    for (size_t i = old_n; i < n; ++i) {
      const float h = sanitize_measured(model_->row_height(i, width));
      ++height_evals_;
      heights_.push_back(h);
      measured_.push_back(1);
      y += h;
      offsets_.push_back(y);
      ++offset_writes_;
    }
    return;
  }
  if (!uses_estimates_ && cache_shape_ok && n < heights_.size()) {
    heights_.resize(n);
    measured_.resize(n);
    offsets_.resize(n + 1);
    if (offsets_.empty()) offsets_.push_back(0.0f);
    return;
  }

  measured_width_ = width;
  measure_dirty_ = false;
  layout_valid_ = false;
  rebind_all_ = true;
  rebind_from_ = kNoRebind;
  pending_rebind_.clear();

  if (n == 0) {
    uses_estimates_ = false;
    heights_.clear();
    measured_.clear();
    offsets_.assign(1, 0.0f);
    pending_anchor_valid_ = false;
    return;
  }

  std::vector<float> raw(n);
  bool all_no_estimate = true;
  for (size_t i = 0; i < n; ++i) {
    raw[i] = model_->estimated_row_height(i, width);
    if (raw[i] != Model::kNoEstimate) all_no_estimate = false;
  }
  if (all_no_estimate) {
    uses_estimates_ = false;
    heights_.resize(n);
    measured_.assign(n, 1);
    offsets_.resize(n + 1);
    offsets_[0] = 0.0f;
    ++offset_writes_;
    float y = 0.0f;
    for (size_t i = 0; i < n; ++i) {
      const float h = sanitize_measured(model_->row_height(i, width));
      ++height_evals_;
      heights_[i] = h;
      y += h;
      offsets_[i + 1] = y;
      ++offset_writes_;
    }
    layout_valid_ = false;
    return;
  }

  uses_estimates_ = true;
  heights_.resize(n);
  measured_.assign(n, 0);
  for (size_t i = 0; i < n; ++i)
    heights_[i] = sanitize_estimate(raw[i]);
  rebuild_offsets();
}

void ListView::sync_rows_window(float width, float scroll, float viewport_h) {
  const size_t n = heights_.size();
  if (n == 0) {
    release_rows();
    rebind_all_ = false;
    rebind_from_ = kNoRebind;
    pending_rebind_.clear();
    return;
  }
  float vy0 = scroll;
  float vy1 = vy0 + viewport_h;
  vy0 = std::max(vy0, 0.0f);
  vy1 = std::min(vy1, total_height());
  if (vy1 < vy0) vy1 = vy0;

  auto first_gt = [&](float y) {
    return std::upper_bound(offsets_.begin(), offsets_.end(), y) -
           offsets_.begin();
  };
  const size_t first =
      static_cast<size_t>(std::max<ptrdiff_t>(0, first_gt(vy0) - 1));
  const size_t last = std::min(
      n - 1, static_cast<size_t>(std::max<ptrdiff_t>(0, first_gt(vy1) - 1)));

  // Recycle rows that scrolled out of the window.
  for (auto it = active_.begin(); it != active_.end();) {
    if (it->first < first || it->first > last) {
      pool_.push_back(remove_child(it->second));
      it = active_.erase(it);
    } else {
      ++it;
    }
  }
  // Realize the window, reusing pooled rows. bind_row runs for newly
  // realized rows and for every row after a reload/width change; plain
  // scroll layouts that keep the window do not rebind.
  for (size_t i = first; i <= last; ++i) {
    View* row;
    auto it = active_.find(i);
    bool fresh = rebind_all_ ||
                 (rebind_from_ != kNoRebind && i >= rebind_from_) ||
                 pending_rebind_.find(i) != pending_rebind_.end();
    if (it != active_.end()) {
      row = it->second;
    } else {
      std::unique_ptr<View> owned;
      if (!pool_.empty()) {
        owned = std::move(pool_.back());
        pool_.pop_back();
      } else {
        owned = factory_();
      }
      row = add_child(std::move(owned));
      active_[i] = row;
      fresh = true;
    }
    if (fresh) model_->bind_row(*row, i);
    row->set_bounds({0, offsets_[i], width, heights_[i]});
    update_row_a11y(*row, i);
  }
  rebind_all_ = false;
  rebind_from_ = kNoRebind;
  pending_rebind_.clear();
}

void ListView::on_paint(Canvas& canvas) {
  const Size s = size();
  canvas.fill_rect({0, 0, s.w, s.h},
                   background_.value_or(Theme::colors().chrome));
}

SimpleListRow::SimpleListRow(std::string label)
    : label_(std::move(label)) {}

void SimpleListRow::set_label(std::string label) {
  if (label_ == label) return;
  label_ = std::move(label);
  invalidate();
}

void SimpleListRow::set_selected(bool selected) {
  if (selected_ == selected) return;
  selected_ = selected;
  invalidate();
}

void SimpleListRow::set_on_select(std::function<void()> cb) {
  on_select_ = std::move(cb);
}

bool SimpleListRow::a11y_perform(a11y::Action action, std::string_view value,
                                 double number) {
  if (action == a11y::Action::Select) {
    const auto list_select = list_select_;
    const auto on_select = on_select_;
    if (list_select) {
      list_select();
    } else if (!selected_) {
      selected_ = true;
      invalidate();
    }
    if (on_select) on_select();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

void SimpleListRow::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  if (selected_)
    canvas.fill_rect({0, 0, size().w, size().h}, theme.selection);
  if (!label_.empty()) {
    const float baseline = size().h * 0.5f + 13.0f * 0.35f;
    canvas.draw_text(label_, {8.0f, baseline}, 13.0f, theme.text);
  }
}

}  // namespace kumiko
