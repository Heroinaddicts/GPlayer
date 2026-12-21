#include "MultiplayerHudName.h"
#include <algorithm>
#include <cmath>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#endif

namespace GPlayer {
#if defined(_WIN32)
namespace {
struct Surface {
    HDC DC = CreateCompatibleDC(nullptr);
    HBITMAP Bitmap = nullptr;
    HFONT Font = nullptr;
    ~Surface() {
        if (DC) DeleteDC(DC);
        if (Bitmap) DeleteObject(Bitmap);
        if (Font) DeleteObject(Font);
    }
};
}
#elif defined(__APPLE__)
namespace {
template<class T> struct ScopedCF {
    T Value;
    ~ScopedCF() { if (Value) CFRelease(Value); }
};
}
#endif

HudNameMask RenderHudName(std::string_view utf8, int maxWidth, int fontHeight) {
    if (utf8.empty() || utf8.size() > 4096 || maxWidth <= 0 || fontHeight <= 0) return {};
    HudNameMask mask;
#if defined(_WIN32)
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), nullptr, 0);
    if (!length) return {};
    std::wstring name(length, L' ');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), name.data(), length)) return {};
    Surface surface;
    if (!surface.DC) return {};
    surface.Font = CreateFontW(-fontHeight, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!surface.Font || !SelectObject(surface.DC, surface.Font)) return {};
    SIZE text{};
    if (!GetTextExtentPoint32W(surface.DC, name.data(), length, &text) || text.cx <= 0) return {};
    mask.Width = std::min(maxWidth, int(text.cx));
    mask.Height = std::min(fontHeight * 3 / 2, int(text.cy));
    BITMAPINFO info{};
    auto& header = info.bmiHeader;
    header.biSize = sizeof(header);
    header.biWidth = mask.Width;
    header.biHeight = -mask.Height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    void* pixels = nullptr;
    surface.Bitmap = CreateDIBSection(surface.DC, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!surface.Bitmap || !pixels || !SelectObject(surface.DC, surface.Bitmap)) return {};
    RECT bounds{0, 0, mask.Width, mask.Height};
    FillRect(surface.DC, &bounds, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    SetBkColor(surface.DC, RGB(0, 0, 0));
    SetTextColor(surface.DC, RGB(255, 255, 255));
    if (!DrawTextW(surface.DC, name.data(), length, &bounds,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX) || !GdiFlush()) return {};
    mask.Coverage.resize(mask.Width * mask.Height);
    for (std::size_t i = 0; i < mask.Coverage.size(); ++i)
        mask.Coverage[i] = static_cast<const std::uint8_t*>(pixels)[4 * i + 1];
#elif defined(__APPLE__)
    const ScopedCF<CFStringRef> name{CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(utf8.data()),
        CFIndex(utf8.size()), kCFStringEncodingUTF8, false)};
    const ScopedCF<CTFontRef> font{CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, fontHeight, nullptr)};
    if (!name.Value || !font.Value) return {};
    const void* keys[]{kCTFontAttributeName, kCTForegroundColorFromContextAttributeName};
    const void* values[]{font.Value, kCFBooleanTrue};
    const ScopedCF<CFDictionaryRef> style{CFDictionaryCreate(nullptr, keys, values, 2,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks)};
    const auto lineFor = [&](CFStringRef str) {
        const ScopedCF<CFAttributedStringRef> text{CFAttributedStringCreate(nullptr, str, style.Value)};
        return CTLineCreateWithAttributedString(text.Value);
    };
    const ScopedCF<CTLineRef> full{lineFor(name.Value)}, token{lineFor(CFSTR("\u2026"))};
    const ScopedCF<CTLineRef> line{CTLineCreateTruncatedLine(full.Value, maxWidth, kCTLineTruncationEnd, token.Value)};
    if (!line.Value) return {};
    CGFloat ascent = 0, descent = 0;
    mask.Width = std::min(maxWidth, int(std::ceil(CTLineGetTypographicBounds(line.Value, &ascent, &descent, nullptr))));
    if (mask.Width <= 0) return {};
    mask.Height = fontHeight * 3 / 2;
    mask.Coverage.resize(mask.Width * mask.Height);
    const ScopedCF<CGColorSpaceRef> gray{CGColorSpaceCreateDeviceGray()};
    const ScopedCF<CGContextRef> dc{CGBitmapContextCreate(mask.Coverage.data(), mask.Width, mask.Height,
        8, mask.Width, gray.Value, kCGImageAlphaNone)};
    if (!dc.Value) return {};
    CGContextSetGrayFillColor(dc.Value, 1, 1);
    CGContextSetTextPosition(dc.Value, 0, (mask.Height - ascent + descent) / 2);
    CTLineDraw(line.Value, dc.Value);
#endif
    return mask;
}
}
