#pragma once

#include "kumikokit/color.h"

// Built-in widget palette. Widgets paint from kumiko::Theme (theme.h);
// these constants seed the fallback used on platforms without a native
// palette (X11, Wayland) and as the ui_color-less fallback on Haiku.
namespace kumiko::ui_colors {

inline constexpr Color kChrome{0xec, 0xee, 0xf1, 255};
inline constexpr Color kEdge{0x8a, 0x90, 0x99, 255};
inline constexpr Color kText{0x1e, 0x29, 0x37, 255};
inline constexpr Color kTextDim{0x5e, 0x69, 0x78, 255};
inline constexpr Color kAccent{0x2c, 0x62, 0xb6, 255};
inline constexpr Color kSelection{0x2c, 0x62, 0xb6, 64};
inline constexpr Color kFieldBg{0xff, 0xff, 0xff, 255};

inline constexpr Color kButton{0xf2, 0xf4, 0xf7, 255};
inline constexpr Color kButtonHover{0xe8, 0xf1, 0xfb, 255};
inline constexpr Color kButtonDown{0xde, 0xe3, 0xea, 255};
inline constexpr Color kButtonDisabled{0xef, 0xf1, 0xf4, 255};

}  // namespace kumiko::ui_colors
