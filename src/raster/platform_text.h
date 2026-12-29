#pragma once

#include <string_view>

#include "kumikokit/canvas.h"

namespace kumiko {

namespace platform {

// Device scale of the main display, callable before any window exists.
// Backends that need a platform connection return 1.0 until they have one.
float main_display_scale();

}  // namespace platform

namespace raster {

#if defined(_WIN32) || defined(__APPLE__) || defined(__HAIKU__)
// Process-lifetime native UI text metrics, independent of any canvas.
// Return false when native canvas support is off or the platform text
// service is unavailable; callers then use the Blend2D fallback.
bool native_measure_text(std::string_view utf8, const FontSpec& font,
                         float scale, float* width);
bool native_line_height(const FontSpec& font, float scale, float* height);
#endif

}  // namespace raster

}  // namespace kumiko
