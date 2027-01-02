#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace kumiko::ui_detail {

// Normalizes input ranges in `Index` units into sorted, disjoint normal
// spans and an optional current span. Endpoints clamp to `limit`, inverted
// ranges swap, empty ranges are dropped. The current range wins over normal
// ranges and is removed from them. Touching or overlapping normal ranges
// merge. `current_index` refers to the input list as passed.
template <typename Index, typename Range>
std::vector<std::pair<Index, Index>> normalize_highlights(
    const std::vector<Range>& ranges, int current_index, Index limit,
    bool* has_current, Index* current_begin, Index* current_end) {
  if (has_current) *has_current = false;
  std::vector<std::pair<Index, Index>> normal;
  normal.reserve(ranges.size());
  bool current_valid = false;
  std::pair<Index, Index> current{0, 0};
  for (size_t i = 0; i < ranges.size(); ++i) {
    Index begin = static_cast<Index>(ranges[i].begin);
    Index end = static_cast<Index>(ranges[i].end);
    if (begin > limit) begin = limit;
    if (end > limit) end = limit;
    if (begin > end) std::swap(begin, end);
    if (begin == end) continue;
    if (current_index >= 0 &&
        static_cast<size_t>(current_index) == i) {
      current_valid = true;
      current = {begin, end};
    } else {
      normal.emplace_back(begin, end);
    }
  }
  std::sort(normal.begin(), normal.end());
  std::vector<std::pair<Index, Index>> merged;
  merged.reserve(normal.size());
  for (const auto& range : normal) {
    if (!merged.empty() && range.first <= merged.back().second) {
      if (range.second > merged.back().second)
        merged.back().second = range.second;
    } else {
      merged.push_back(range);
    }
  }
  if (current_valid) {
    std::vector<std::pair<Index, Index>> outside;
    outside.reserve(merged.size() + 1);
    for (const auto& range : merged) {
      if (range.second <= current.first || range.first >= current.second) {
        outside.push_back(range);
      } else {
        if (range.first < current.first)
          outside.emplace_back(range.first, current.first);
        if (range.second > current.second)
          outside.emplace_back(current.second, range.second);
      }
    }
    merged.swap(outside);
    if (has_current) *has_current = true;
    if (current_begin) *current_begin = current.first;
    if (current_end) *current_end = current.second;
  }
  return merged;
}

// First span whose end is after `pos`. Spans are sorted and disjoint, so
// ends are nondecreasing.
template <typename Index>
size_t first_highlight_ending_after(
    const std::vector<std::pair<Index, Index>>& ranges, Index pos) {
  size_t lo = 0, hi = ranges.size();
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (ranges[mid].second <= pos)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo;
}

}  // namespace kumiko::ui_detail
