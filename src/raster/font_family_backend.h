#pragma once

#include <string_view>

namespace kumiko::raster {

#if defined(_WIN32)
bool d2d_font_family_installed(std::string_view name);
#elif defined(__APPLE__)
bool cg_font_family_installed(std::string_view name);
#elif defined(__HAIKU__)
bool haiku_font_family_installed(std::string_view name);
#elif defined(KUMIKOKIT_HAVE_FONTCONFIG)
bool blend2d_font_family_installed(std::string_view name);
#endif

}  // namespace kumiko::raster
