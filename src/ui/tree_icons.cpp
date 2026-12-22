#include "kumikokit/ui/tree_row.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <utility>

#include "kumikokit/measure.h"
#include "../platform/folder_icon.h"

namespace kumiko {

namespace {

constexpr Color kFolderKeyDot = {0x36, 0x4f, 0x7c, 0xff};

}  // namespace

struct NativeTreeIconProvider::Impl {
  TreeFolderIconLoader loader;
  mutable std::mutex mutex;
  mutable std::map<std::pair<int, bool>, std::shared_ptr<Image>> cache;

  std::shared_ptr<Image> icon_for(int pixel_size, bool expanded) const {
    std::lock_guard<std::mutex> lock(mutex);
    const auto key = std::make_pair(pixel_size, expanded);
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    std::shared_ptr<Image> image =
        loader ? loader(pixel_size, expanded)
               : platform::load_folder_icon(pixel_size, expanded);
    cache.emplace(key, image);
    return image;
  }
};

NativeTreeIconProvider::NativeTreeIconProvider(TreeFolderIconLoader loader)
    : impl_(std::make_shared<Impl>()) {
  impl_->loader = std::move(loader);
}

NativeTreeIconProvider::~NativeTreeIconProvider() = default;

void NativeTreeIconProvider::invalidate_cache() const {
  if (!impl_) return;
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->cache.clear();
}

bool NativeTreeIconProvider::paint_folder(Canvas& canvas, Point top_left,
                                          float size, bool selected,
                                          bool expanded,
                                          bool is_folder_key) const {
  (void)selected;
  if (!impl_ || size <= 0.0f) return false;
  const float scale = ui_scale() > 0.0f ? ui_scale() : 1.0f;
  const int pixel_size =
      std::max(1, static_cast<int>(std::lround(size * scale)));
  const std::shared_ptr<Image> image = impl_->icon_for(pixel_size, expanded);
  if (!image || image->empty()) return false;
  canvas.draw_image(*image, {top_left.x, top_left.y, size, size});
  if (is_folder_key) {
    const float dot = size * 0.2625f;
    canvas.fill_rounded_rect(
        {top_left.x + size * 0.7375f, top_left.y + size * 0.575f, dot, dot},
        dot * 0.5f, kFolderKeyDot);
  }
  return true;
}

namespace tree {

namespace {

const std::shared_ptr<const TreeIconProvider>& native_provider_holder() {
  static const std::shared_ptr<const TreeIconProvider> provider =
      std::make_shared<NativeTreeIconProvider>();
  return provider;
}

}  // namespace

std::shared_ptr<const TreeIconProvider> native_icon_provider() {
  return native_provider_holder();
}

void refresh_native_icons() {
  if (const TreeStyle& st = style(); st.icon_provider)
    st.icon_provider->invalidate_cache();
  native_provider_holder()->invalidate_cache();
}

}  // namespace tree
}  // namespace kumiko
