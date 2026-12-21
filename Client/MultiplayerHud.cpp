#include "MultiplayerHud.h"
#include "MultiplayerHudName.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <string_view>

namespace GPlayer {
namespace {
using namespace GRuntime;

// A small, fixed alphabet keeps these statistics available even when the
// project has no fonts or Canvas. Each row is a five-bit mask, left bit first.
using Rows = std::array<unsigned char, 7>;
Rows Glyph(char c) {
    switch (c) {
    case '0': return {14, 17, 17, 17, 17, 17, 14};
    case '1': return {4, 12, 4, 4, 4, 4, 14};
    case '2': return {14, 17, 1, 2, 4, 8, 31};
    case '3': return {30, 1, 1, 14, 1, 1, 30};
    case '4': return {2, 6, 10, 18, 31, 2, 2};
    case '5': return {31, 16, 16, 30, 1, 1, 30};
    case '6': return {14, 16, 16, 30, 17, 17, 14};
    case '7': return {31, 1, 2, 4, 8, 8, 8};
    case '8': return {14, 17, 17, 14, 17, 17, 14};
    case '9': return {14, 17, 17, 15, 1, 1, 14};
    case 'F': return {31, 16, 16, 30, 16, 16, 16};
    case 'P': return {30, 17, 17, 30, 16, 16, 16};
    case 'S': return {15, 16, 16, 14, 1, 1, 30};
    case 'R': return {30, 17, 17, 30, 20, 18, 17};
    case 'T': return {31, 4, 4, 4, 4, 4, 4};
    case 'm': return {0, 0, 26, 21, 21, 21, 21};
    case 's': return {0, 0, 15, 16, 14, 1, 30};
    case 'k': return {16, 16, 18, 20, 24, 20, 18};
    case '+': return {0, 4, 4, 31, 4, 4, 0};
    case '<': return {0, 2, 4, 8, 4, 2, 0};
    case '-': return {0, 0, 0, 14, 0, 0, 0};
    default: return {};
    }
}

int DisplayValue(std::optional<double> sample) {
    if (!sample || !std::isfinite(*sample) || *sample < 0) return -1;
    if (*sample < 1) return 0;
    return static_cast<int>(std::min(10000.0, std::round(*sample)));
}

constexpr float Width = 120, Height = 15;
constexpr Color Label{.69f, .76f, .85f};
struct Panel {
    UIDebugDrawList& List;
    float X, Y, Scale;

    void Quad(float left, float top, float right, float bottom, Color color) {
        List.Triangles.push_back({{left, top}, {right, top}, {left, bottom}, color});
        List.Triangles.push_back({{right, top}, {right, bottom}, {left, bottom}, color});
    }

    void Rect(float x, float y, float w, float h, Color color) {
        Quad(std::round(X + x * Scale), std::round(Y + y * Scale), std::round(X + (x + w) * Scale),
            std::round(Y + (y + h) * Scale), color);
    }

    void Text(float x, std::string_view text, Color color) {
        for (char c : text) {
            auto rows = Glyph(c);
            for (std::size_t y = 0; y < rows.size(); ++y) {
                for (int i = 0; i < 5;) {
                    if (!(rows[y] & (16 >> i))) { ++i; continue; }
                    const int start = i;
                    int mask = 0;
                    while (i < 5 && (rows[y] & (16 >> i))) mask |= 16 >> i++;
                    auto end = y + 1;
                    while (end < rows.size() && (rows[end] & mask) == mask)
                        rows[end++] ^= static_cast<unsigned char>(mask);
                    Rect(x + float(start), 4 + float(y), float(i - start), float(end - y), color);
                }
            }
            x += 6;
        }
    }

    void Value(float center, int value, Color color) {
        char digits[4];
        std::string_view text;
        if (value < 0) text = "--";
        else if (!value) text = "<1";
        else if (value > 9999) text = "9k+";
        else text = {digits, std::to_chars(digits, digits + sizeof(digits), value).ptr};
        Text(center - (float(text.size()) * 6 - 1) * .5f, text, value < 0 ? Label : color);
    }

    void Static(std::string_view name, float nameSpace, bool stacked) {
        // Rasterize only on layout/name changes. Bound the mask resolution
        // independently of the display scale and the length of the nickname.
        const float density = std::min(Scale, 3.f);
        const int maxWidth = int((nameSpace - 11) * density);
        const int fontHeight = int(std::round(8 * density));
        auto mask = maxWidth > 0 ? RenderHudName(name, maxWidth, fontHeight) : HudNameMask{};
        const float labelWidth = float(mask.Width) / density;
        const float extra = mask.Width && !stacked ? labelWidth + 11 : 0;
        const float h = stacked && mask.Width ? Height * 2 : Height;
        const float y = Height - h;
        const float w = Width + extra;
        constexpr Color background{.012f, .019f, .036f, .90f};
        Rect(2 - extra, y, w - 4, 1, background);
        Rect(1 - extra, y + 1, w - 2, 1, background);
        Rect(-extra, y + 2, w, h - 4, background);
        Rect(1 - extra, Height - 2, w - 2, 1, background);
        Rect(2 - extra, Height - 1, w - 4, 1, background);
        constexpr Color separator{.30f, .37f, .48f, .7f};
        if (extra) Rect(-1, 3, 1, 9, separator);
        Rect(52, 3, 1, 9, separator);
        Text(5, "FPS", Label);
        Text(58, "RTT", Label);
        Text(104, "ms", Label);

        // Snap the entire raster to one origin. Rounding each run's width
        // separately would create gaps and overlap on fractional displays.
        const float x0 = std::round(X + (stacked ? (Width - labelWidth) * .5f : 5 - extra) * Scale);
        const float y0 = std::round(Y + (y + (Height - float(mask.Height) / density) * .5f) * Scale);
        const float pixel = Scale / density;
        // A vertical stem should be one quad, not one quad per scanline.
        // Merge equal-coverage runs and consume the covered pixels in place.
        for (auto& a : mask.Coverage) a = a < 48 ? 0 : a < 155 ? 1 : 2;
        for (int row = 0; row < mask.Height; ++row) {
            auto* line = mask.Coverage.data() + row * mask.Width;
            for (int x = 0; x < mask.Width;) {
                const int start = x++;
                const auto a = line[start];
                if (!a) continue;
                while (x < mask.Width && line[x] == a) ++x;
                int end = row + 1;
                for (; end < mask.Height; ++end) {
                    auto* next = mask.Coverage.data() + end * mask.Width;
                    if (!std::all_of(next + start, next + x, [a](auto v) { return a == v; })) break;
                    std::fill(next + start, next + x, 0);
                }
                Quad(x0 + std::round(start * pixel), y0 + std::round(row * pixel),
                    x0 + std::round(x * pixel), y0 + std::round(end * pixel), {.92f, .95f, 1, a == 1 ? .43f : 1.f});
            }
        }
    }
};
}

void MultiplayerHud::SetServerName(std::string_view utf8) {
    if (utf8 == _ServerName) return;
    _ServerName = utf8;
    _Last = {};
}

void MultiplayerHud::Presented(std::chrono::steady_clock::time_point now) {
    if (!_Start) { _Start = now; return; }
    ++_Intervals;
    const auto elapsed = now - *_Start;
    if (elapsed < std::chrono::milliseconds(500)) return;
    _Fps = _Intervals / std::chrono::duration<double>(elapsed).count();
    _Start = now;
    _Intervals = 0;
}

void MultiplayerHud::Reset() {
    _Start.reset();
    _Intervals = 0;
    _Fps.reset();
}

const UIDebugDrawList* MultiplayerHud::Draw(const RuntimeInputViewportMetrics& metrics, std::optional<double> rttMs) {
    const auto& content = metrics.ContentRect;
    const auto& safe = metrics.SafeArea;
    const auto size = metrics.RenderSize;
    if (!(content.Size.X > 0 && content.Size.Y > 0 && size.X > 0 && size.Y > 0)) return nullptr;
    const float sx = size.X / content.Size.X, sy = size.Y / content.Size.Y;
    float left = 0, top = 0, right = size.X, bottom = size.Y;
    if (safe.Size.X > 0 && safe.Size.Y > 0) {
        const auto origin = safe.Position - content.Position;
        left = std::max(left, std::ceil(origin.X * sx));
        top = std::max(top, std::ceil(origin.Y * sy));
        right = std::min(right, std::floor((origin.X + safe.Size.X) * sx));
        bottom = std::min(bottom, std::floor((origin.Y + safe.Size.Y) * sy));
    }
    const float density = std::max({1.f, sx, sy, metrics.PixelRatio});
    const bool stacked = !_ServerName.empty() && right - left < (Width + 45) * 2 * density &&
        bottom - top >= 2 * Height;
    const float rows = stacked ? 2.f : 1.f;
    const float scale = std::min({2 * density, (right - left) / Width, (bottom - top) / (Height * rows)});
    if (!(scale >= 1 && std::isfinite(scale) && std::isfinite(right))) return nullptr;
    const float x = std::max(left, right - (Width + 5) * scale);
    const float y = std::min(top + (5 + Height * (rows - 1)) * scale, bottom - Height * scale);
    const float nameSpace = _ServerName.empty() ? 0 : stacked ? Width : std::min(Width, (x - left) / scale);
    const Layout key{x, y, scale, nameSpace, stacked};
    Panel panel{_DrawList, key.X, key.Y, key.Scale};
    const int fps = DisplayValue(_Fps), rtt = DisplayValue(rttMs);
    if (key != _Last) {
        _DrawList.Triangles.clear();
        panel.Static(_ServerName, nameSpace, stacked);
        _StaticTriangles = _DrawList.Triangles.size();
        _Last = key;
    } else if (_FpsLabel == fps && _RttLabel == rtt) {
        return &_DrawList;
    }
    _DrawList.Triangles.resize(_StaticTriangles);
    panel.Value(36, fps, {.27f, 1, .72f});
    panel.Value(89, rtt, {.4f, .81f, 1});
    _FpsLabel = fps;
    _RttLabel = rtt;
    return &_DrawList;
}
}
