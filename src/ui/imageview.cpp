#include "kumikokit/ui/imageview.h"

#include <algorithm>

#include "kumikokit/canvas.h"

namespace kumiko {

ImageView::ImageView(std::shared_ptr<const Image> image)
    : image_(std::move(image)) {}

void ImageView::set_image(std::shared_ptr<const Image> image) {
  image_ = std::move(image);
  invalidate();
}

Size ImageView::natural_size() const {
  return image_ ? image_->size() : Size{};
}

float ImageView::preferred_height_for_width(float width) const {
  const Size natural = natural_size();
  if (natural.w <= 0) return 0;
  return width * natural.h / natural.w;
}

void ImageView::on_paint(Canvas& canvas) {
  if (!image_ || image_->empty()) return;
  const Size s = size();
  const Size natural = image_->size();
  if (natural.w <= 0 || natural.h <= 0) return;
  const float scale = std::min(s.w / natural.w, s.h / natural.h);
  const float w = natural.w * scale, h = natural.h * scale;
  canvas.draw_image(*image_, {(s.w - w) / 2, (s.h - h) / 2, w, h});
}

}  // namespace kumiko
