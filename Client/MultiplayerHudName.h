#pragma once
#include <cstdint>
#include <string_view>
#include <vector>

namespace GPlayer {
struct HudNameMask {
    int Width = 0, Height = 0;
    std::vector<std::uint8_t> Coverage;
};
// Host font, independent of the active scene. Pixels are top to bottom.
HudNameMask RenderHudName(std::string_view utf8, int maxWidth, int fontHeight);
}
