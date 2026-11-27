#pragma once

#include <windows.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/com_ptr.hpp"

namespace ui {

struct RichRun {
    std::wstring text;
    bool bold = false;
    bool italic = false;
    bool mono = false;
    bool strike = false;
    std::wstring link;
    bool hasColor = false;
    D2D1_COLOR_F color = D2D1::ColorF(D2D1::ColorF::Black);
};

enum class HAlign { Left, Center, Right };
enum class VAlign { Top, Middle, Bottom };

inline D2D1_RECT_F rectF(const RECT& r) {
    return D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top),
                       static_cast<float>(r.right), static_cast<float>(r.bottom));
}

inline D2D1_RECT_F rectF(float left, float top, float right, float bottom) {
    return D2D1::RectF(left, top, right, bottom);
}

class Renderer {
public:
    bool create(HWND hwnd);
    void discard();
    void discardTarget();
    void resize(UINT width, UINT height);
    void clearFormats();

    bool beginDraw();
    bool endDraw();
    bool takeFullPaint() {
        const bool value = fullPaint_;
        fullPaint_ = false;
        return value;
    }

    void clear(D2D1_COLOR_F color);
    void fill(const D2D1_RECT_F& r, D2D1_COLOR_F color);
    void fillRound(const D2D1_RECT_F& r, float radius, D2D1_COLOR_F color);
    void strokeRound(const D2D1_RECT_F& r, float radius, D2D1_COLOR_F color,
                     float width = 1.0f);
    void line(D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_COLOR_F color, float width = 1.0f);
    void circle(D2D1_POINT_2F center, float radius, D2D1_COLOR_F color, bool filled = true,
                float strokeWidth = 1.0f);
    void image(size_t key, const std::vector<uint8_t>& bytes, const D2D1_RECT_F& r);
    D2D1_SIZE_F imageSize(size_t key, const std::vector<uint8_t>& bytes);
    void setSquareMode(bool square) { square_ = square; }

    void text(const std::wstring& value, float sizePx, bool mono, const D2D1_RECT_F& r,
              D2D1_COLOR_F color, HAlign h = HAlign::Left, VAlign v = VAlign::Top,
              bool wrap = false, int weight = 400);

    D2D1_SIZE_F measure(const std::wstring& value, float maxWidth, float sizePx, bool mono,
                        int weight = 400);

    D2D1_SIZE_F measureRich(const std::vector<RichRun>& runs, float maxWidth, float sizePx,
                            int weight = 400);
    int hitTestTextIndex(const std::wstring& text, float maxWidth, float sizePx, bool mono,
                         int weight, bool wrap, D2D1_POINT_2F point,
                         bool* trailing = nullptr);
    std::vector<D2D1_RECT_F> textRangeRects(const std::wstring& text, float maxWidth,
                                            float sizePx, bool mono, int weight, bool wrap,
                                            int start, int length);
    void drawRich(const std::vector<RichRun>& runs, const D2D1_RECT_F& box, float sizePx,
                  D2D1_COLOR_F color, D2D1_COLOR_F linkColor, D2D1_COLOR_F codeColor,
                  int weight, std::vector<std::pair<std::wstring, RECT>>* linkHits,
                  HAlign align = HAlign::Left);

    void pushClip(const D2D1_RECT_F& r);
    void popClip();

    bool ready() const { return static_cast<bool>(rt_); }

private:
    ID2D1SolidColorBrush* brush(D2D1_COLOR_F color);
    IDWriteTextFormat* format(float sizePx, bool mono, HAlign h, VAlign v, bool wrap,
                              int weight);
    bool ensureTarget();
    ID2D1Bitmap* ensureImage(size_t key, const std::vector<uint8_t>& bytes);

    core::ComPtr<ID2D1Factory> d2d_;
    core::ComPtr<IDWriteFactory> dwrite_;
    core::ComPtr<IWICImagingFactory> wic_;
    std::unordered_map<size_t, core::ComPtr<ID2D1Bitmap>> images_;
    std::deque<size_t> imageLru_;
    core::ComPtr<ID2D1HwndRenderTarget> rt_;
    HWND hwnd_ = nullptr;
    std::unordered_map<uint32_t, core::ComPtr<ID2D1SolidColorBrush>> brushes_;
    std::unordered_map<std::string, core::ComPtr<IDWriteTextFormat>> formats_;
    bool square_ = false;
    bool fullPaint_ = true;
    bool software_ = false;
};

}  // namespace ui
