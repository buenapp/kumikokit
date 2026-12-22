#pragma once

#include <memory>
#include <string>

#include "kumikokit/image.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Aspect-fit image view: the bitmap scales to the largest rect that
// fits the view while preserving aspect ratio, letterboxed and centered.
// Preferred height follows the aspect ratio for ScrollView/ListView
// content. shared_ptr ownership lets apps cache decoded images across
// rows (avatars, inline chat images).
class ImageView : public View {
 public:
  ImageView() = default;
  explicit ImageView(std::shared_ptr<const Image> image);

  void set_image(std::shared_ptr<const Image> image);
  const std::shared_ptr<const Image>& image() const { return image_; }

  // Accessible description (alt text); empty means decorative.
  void set_alt_text(std::string alt) { alt_text_ = std::move(alt); }

  Size natural_size() const;
  float preferred_height_for_width(float width) const override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return !alt_text_.empty(); }
  a11y::Role a11y_role() const override { return a11y::Role::Image; }
  std::string a11y_name() const override { return alt_text_; }

 private:
  std::shared_ptr<const Image> image_;
  std::string alt_text_;
};

}  // namespace kumiko
