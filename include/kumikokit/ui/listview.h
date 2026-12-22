#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Virtualized vertical list: only the rows intersecting the viewport are
// realized as views; scrolling recycles them through a pool. Row heights
// are variable and may depend on the list width (e.g. wrapped text).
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
    // Height of `index` when laid out `width` wide.
    virtual float row_height(size_t index, float width) const = 0;
    // Fills a (possibly recycled) row view with the data at `index`.
    virtual void bind_row(View& row, size_t index) = 0;
  };

  void set_model(Model* model);  // not owned
  Model* model() const { return model_; }
  void set_row_factory(std::function<std::unique_ptr<View>()> factory);

  // Model data changed: re-measures all rows and re-binds the visible
  // ones. O(row_count).
  void reload();

  // Incremental updates for append-heavy data (chat, logs). `reload` is
  // still required when existing rows change height; these keep the
  // measured heights of untouched rows so the cost stays O(changed).
  // A count/index inconsistent with the model falls back to `reload`.
  void row_appended();                 // one row at the end
  void rows_appended(size_t count);    // `count` rows at the end
  // `count` rows were inserted at `index`; heights before it are kept
  // and the rest re-measure lazily.
  void rows_inserted(size_t index, size_t count);
  size_t measured_rows() const { return heights_.size(); }
  // Row-height evaluations since the last reset, for tests.
  size_t height_evals() const { return height_evals_; }
  void reset_height_evals() { height_evals_ = 0; }

  size_t row_count() const { return heights_.size(); }
  float total_height() const;
  // First/last realized row indices, for tests and diagnostics.
  std::pair<size_t, size_t> realized_range() const;
  size_t pool_size() const { return pool_.size(); }

  // Row index containing list-local y, clamped to the last row.
  size_t row_at_offset(float y) const;
  // List-local y where `index` starts (for scroll anchoring math).
  float row_offset(size_t index) const;
  // Row intersecting the top of the ScrollView viewport. Pair with
  // ScrollView::set_on_scrolled for near-edge paging (chat scrollback).
  size_t first_visible_row() const;

  float preferred_height_for_width(float width) const override;
  void layout() override;
  // Paints the chrome background so rows over empty space and
  // translucent rows never show stale framebuffer content.
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::List; }

 private:
  void ensure_measured(float width);
  void sync_rows(float width);
  void release_rows();  // moves every realized row to the pool

  Model* model_ = nullptr;
  std::function<std::unique_ptr<View>()> factory_;
  std::vector<float> heights_;  // per row
  std::vector<float> offsets_;  // prefix sums, size row_count + 1
  float measured_width_ = -1;
  // Rows [0, measured_count_) have valid heights/offsets; a lazy tail
  // beyond that is measured on demand by ensure_measured.
  size_t measured_count_ = 0;
  size_t height_evals_ = 0;
  bool measure_dirty_ = true;
  bool rebind_all_ = true;
  std::map<size_t, View*> active_;  // index -> row (owned as children)
  std::vector<std::unique_ptr<View>> pool_;
};

}  // namespace kumiko
