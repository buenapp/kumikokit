#include "kumikokit/ui/listview.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/scrollview.h"

namespace kumiko {

void ListView::set_model(Model* model) {
  model_ = model;
  reload();
}

void ListView::set_row_factory(
    std::function<std::unique_ptr<View>()> factory) {
  factory_ = std::move(factory);
  // Rows built by the previous factory cannot be reused.
  release_rows();
  pool_.clear();
  reload();
}

void ListView::release_rows() {
  while (!active_.empty()) {
    View* row = active_.begin()->second;
    active_.erase(active_.begin());
    pool_.push_back(remove_child(row));
  }
}

namespace {

// Re-run layout after an incremental change so offsets and scroll
// extents follow the new row count.
void relayout(ListView& lv) {
  if (lv.parent())
    lv.parent()->layout();
  else
    lv.layout();
  lv.invalidate();
}

}  // namespace

void ListView::reload() {
  // Row content may have changed height, so drop every cached height.
  measure_dirty_ = true;
  measured_count_ = 0;
  heights_.clear();
  offsets_.clear();
  rebind_all_ = true;
  relayout(*this);
}

void ListView::row_appended() { rows_appended(1); }

void ListView::rows_appended(size_t count) {
  if (count == 0 || !model_) return;
  // Appending cannot change the height of existing rows, so the
  // measured prefix stays valid and only the new tail is measured.
  // Any pending full invalidation (reload, width change) still wins.
  const size_t n = model_->row_count();
  if (measure_dirty_ || measured_count_ > n ||
      n - measured_count_ != count) {
    // The model does not match the reported append; fall back rather than
    // retaining heights for rows that may have changed or shifted.
    reload();
    return;
  }
  relayout(*this);
}

void ListView::rows_inserted(size_t index, size_t count) {
  if (count == 0 || !model_) return;
  const size_t n = model_->row_count();
  if (measure_dirty_ || index > measured_count_ || measured_count_ > n ||
      n - measured_count_ != count) {
    reload();
    return;
  }
  // Rows at or after `index` shifted, so their cached heights are stale.
  // Keep the prefix before `index` and re-measure the rest lazily.
  measured_count_ = index;
  // resize preserves the still-valid prefix, including offsets_.
  heights_.resize(measured_count_);
  offsets_.resize(measured_count_ + 1);
  if (offsets_.empty()) offsets_.push_back(0.0f);
  rebind_all_ = true;
  relayout(*this);
}

float ListView::total_height() const {
  return offsets_.empty() ? 0.0f : offsets_.back();
}

std::pair<size_t, size_t> ListView::realized_range() const {
  if (active_.empty()) return {0, 0};
  return {active_.begin()->first, active_.rbegin()->first};
}

size_t ListView::row_at_offset(float y) const {
  auto* self = const_cast<ListView*>(this);
  self->ensure_measured(size().w);
  const size_t n = heights_.size();
  if (n == 0) return 0;
  const auto it = std::upper_bound(offsets_.begin(), offsets_.end(), y);
  const size_t idx =
      static_cast<size_t>(std::max<ptrdiff_t>(0, (it - offsets_.begin()) - 1));
  return std::min(idx, n - 1);
}

float ListView::row_offset(size_t index) const {
  auto* self = const_cast<ListView*>(this);
  self->ensure_measured(size().w);
  if (offsets_.size() < 2) return 0.0f;
  return offsets_[std::min(index, offsets_.size() - 2)];
}

size_t ListView::first_visible_row() const {
  // As ScrollView content our bounds sit at y = -scroll_offset.
  return row_at_offset(std::max(0.0f, -bounds().y));
}

float ListView::preferred_height_for_width(float width) const {
  auto* self = const_cast<ListView*>(this);
  self->ensure_measured(width);
  return total_height();
}

void ListView::layout() {
  if (!model_ || !factory_) {
    release_rows();
    return;
  }
  const float w = size().w;
  ensure_measured(w);
  sync_rows(w);
  View::layout();
}

void ListView::ensure_measured(float width) {
  if (!measure_dirty_ && measured_width_ == width && model_ &&
      measured_count_ == model_->row_count())
    return;
  if (measure_dirty_ || measured_width_ != width) {
    // A dirty cache or a new width invalidates every measured row.
    rebind_all_ = true;
    measured_count_ = 0;
    heights_.clear();
    offsets_.clear();
    measured_width_ = width;
  }
  measure_dirty_ = false;
  if (!model_) {
    measured_count_ = 0;
    heights_.clear();
    offsets_.clear();
    return;
  }
  const size_t n = model_->row_count();
  if (measured_count_ > n) {
    // Model shrank underneath us; drop the heights that no longer exist.
    measured_count_ = n;
    heights_.resize(n);
    offsets_.resize(n + 1);
  }
  if (offsets_.empty()) offsets_.push_back(0.0f);
  // Measure only the tail past the valid prefix: appends must not pay
  // for rows whose heights are already known.
  if (measured_count_ < n) {
    heights_.reserve(n);
    offsets_.reserve(n + 1);
    float y = offsets_[measured_count_];
    for (size_t i = measured_count_; i < n; ++i) {
      const float h = std::max(1.0f, model_->row_height(i, width));
      ++height_evals_;
      heights_.push_back(h);
      y += h;
      offsets_.push_back(y);
    }
    measured_count_ = n;
  }
}

void ListView::sync_rows(float width) {
  const size_t n = heights_.size();
  if (n == 0) {
    release_rows();
    return;
  }
  // Visible window in list-local coordinates. As ScrollView content our
  // bounds sit at y = -offset and the parent is the viewport.
  float vy0 = -bounds().y;
  float vy1 = vy0 + (parent() ? parent()->size().h : size().h);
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
    bool fresh = rebind_all_;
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
  }
  rebind_all_ = false;
}

void ListView::on_paint(Canvas& canvas) {
  const Size s = size();
  canvas.fill_rect({0, 0, s.w, s.h}, Theme::colors().chrome);
}

}  // namespace kumiko
