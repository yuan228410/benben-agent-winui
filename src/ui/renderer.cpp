#include "ui/renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ui {
namespace {

uint32_t colorKey(D2D1_COLOR_F c) {
    const auto clamp01 = [](float v) { return std::max(0.0f, std::min(1.0f, v)); };
    const uint32_t a = static_cast<uint32_t>(std::lround(clamp01(c.a) * 255.0f));
    const uint32_t r = static_cast<uint32_t>(std::lround(clamp01(c.r) * 255.0f));
    const uint32_t g = static_cast<uint32_t>(std::lround(clamp01(c.g) * 255.0f));
    const uint32_t b = static_cast<uint32_t>(std::lround(clamp01(c.b) * 255.0f));
    return (a << 24) | (r << 16) | (g << 8) | b;
}

std::string formatKey(float sizePx, bool mono, HAlign h, VAlign v, bool wrap, int weight) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%s|%d|%d|%d|%d|%d|%d", mono ? "m" : "u", weight,
                  static_cast<int>(std::lround(sizePx * 10.0f)), static_cast<int>(h),
                  static_cast<int>(v), wrap ? 1 : 0, 0);
    return buffer;
}

}  // namespace

bool Renderer::create(HWND hwnd) {
    hwnd_ = hwnd;
    if (!d2d_) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.put());
    }
    if (!dwrite_) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(dwrite_.put()));
    }
    if (!wic_) {
        ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                           __uuidof(IWICImagingFactory),
                           reinterpret_cast<void**>(wic_.put()));
    }
    return d2d_ && dwrite_ && ensureTarget();
}

bool Renderer::ensureTarget() {
    if (rt_ || !d2d_ || hwnd_ == nullptr) return static_cast<bool>(rt_);
    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const UINT width = static_cast<UINT>(std::max(1L, rc.right - rc.left));
    const UINT height = static_cast<UINT>(std::max(1L, rc.bottom - rc.top));
    const HRESULT hr = d2d_->CreateHwndRenderTarget(
        software_ ? D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE)
                  : D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(
            hwnd_, D2D1::SizeU(width, height),
            D2D1_PRESENT_OPTIONS_NONE),
        rt_.put());
    if (FAILED(hr)) return false;
    rt_->SetDpi(96.0f, 96.0f);
    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    brushes_.clear();
    fullPaint_ = true;
    return true;
}

void Renderer::discardTarget() {
    brushes_.clear();
    images_.clear();
    imageLru_.clear();
    rt_.reset();
    fullPaint_ = true;
}

void Renderer::discard() {
    discardTarget();
    formats_.clear();
    wic_.reset();
    dwrite_.reset();
    d2d_.reset();
    hwnd_ = nullptr;
}

void Renderer::resize(UINT width, UINT height) {
    if (!rt_) return;
    constexpr uint64_t kSoftwareSurfaceThreshold = 1800000ull;
    if (!software_ &&
        static_cast<uint64_t>(width) * height >= kSoftwareSurfaceThreshold) {
        software_ = true;
        discardTarget();
        return;
    }
    const HRESULT hr =
        rt_->Resize(D2D1::SizeU(std::max(1u, width), std::max(1u, height)));
    if (FAILED(hr)) {
        discardTarget();
        ensureTarget();
    }
}

void Renderer::clearFormats() { formats_.clear(); }

bool Renderer::beginDraw() {
    if (!ensureTarget()) return false;
    rt_->BeginDraw();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    return true;
}

bool Renderer::endDraw() {
    if (!rt_) return false;
    const HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        discardTarget();
        fullPaint_ = true;
        return false;
    }
    return SUCCEEDED(hr);
}

void Renderer::clear(D2D1_COLOR_F color) {
    if (rt_) rt_->Clear(color);
}

void Renderer::fill(const D2D1_RECT_F& r, D2D1_COLOR_F color) {
    if (rt_) rt_->FillRectangle(r, brush(color));
}

void Renderer::fillRound(const D2D1_RECT_F& r, float radius, D2D1_COLOR_F color) {
    if (square_) radius = 0.0f;
    if (rt_) {
        rt_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush(color));
    }
}

void Renderer::strokeRound(const D2D1_RECT_F& r, float radius, D2D1_COLOR_F color,
                           float width) {
    if (square_) radius = 0.0f;
    if (rt_) {
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush(color), width);
    }
}

void Renderer::line(D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_COLOR_F color, float width) {
    if (rt_) rt_->DrawLine(a, b, brush(color), width);
}

void Renderer::circle(D2D1_POINT_2F center, float radius, D2D1_COLOR_F color, bool filled,
                      float strokeWidth) {
    if (!rt_) return;
    const D2D1_ELLIPSE ellipse = D2D1::Ellipse(center, radius, radius);
    if (filled) {
        rt_->FillEllipse(ellipse, brush(color));
    } else {
        rt_->DrawEllipse(ellipse, brush(color), strokeWidth);
    }
}

ID2D1Bitmap* Renderer::ensureImage(size_t key, const std::vector<uint8_t>& bytes) {
    if (!rt_ || !wic_ || bytes.empty()) return nullptr;
    auto found = images_.find(key);
    if (found != images_.end()) {
        const auto touch = std::find(imageLru_.begin(), imageLru_.end(), key);
        if (touch != imageLru_.end()) imageLru_.erase(touch);
        imageLru_.push_back(key);
        return found->second.get();
    }
    core::ComPtr<IWICStream> stream;
    if (FAILED(wic_->CreateStream(stream.put()))) return nullptr;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()),
                                            static_cast<DWORD>(bytes.size())))) {
        return nullptr;
    }
    core::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic_->CreateDecoderFromStream(stream.get(), nullptr,
                                             WICDecodeMetadataCacheOnDemand,
                                             decoder.put()))) {
        return nullptr;
    }
    core::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) return nullptr;
    UINT32 width = 0;
    UINT32 height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0 ||
        static_cast<uint64_t>(width) * height > 40'000'000ull) {
        return nullptr;
    }
    core::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic_->CreateFormatConverter(converter.put()))) return nullptr;
    if (FAILED(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }
    core::ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(rt_->CreateBitmapFromWicBitmap(converter.get(), nullptr, bitmap.put()))) {
        return nullptr;
    }
    auto inserted = images_.emplace(key, std::move(bitmap)).first;
    imageLru_.push_back(key);
    constexpr size_t kMaxCachedImages = 64;
    while (imageLru_.size() > kMaxCachedImages) {
        const size_t oldest = imageLru_.front();
        imageLru_.pop_front();
        if (oldest != key) images_.erase(oldest);
    }
    return inserted->second.get();
}

void Renderer::image(size_t key, const std::vector<uint8_t>& bytes,
                     const D2D1_RECT_F& r) {
    ID2D1Bitmap* bitmap = ensureImage(key, bytes);
    if (bitmap != nullptr) {
        rt_->DrawBitmap(bitmap, r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
}

D2D1_SIZE_F Renderer::imageSize(size_t key, const std::vector<uint8_t>& bytes) {
    ID2D1Bitmap* bitmap = ensureImage(key, bytes);
    return bitmap != nullptr ? bitmap->GetSize() : D2D1::SizeF(0.0f, 0.0f);
}

void Renderer::pushClip(const D2D1_RECT_F& r) {
    if (rt_) rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
}

void Renderer::popClip() {
    if (rt_) rt_->PopAxisAlignedClip();
}

ID2D1SolidColorBrush* Renderer::brush(D2D1_COLOR_F color) {
    if (!rt_) return nullptr;
    const uint32_t key = colorKey(color);
    auto it = brushes_.find(key);
    if (it != brushes_.end()) return it->second.get();
    core::ComPtr<ID2D1SolidColorBrush> created;
    if (FAILED(rt_->CreateSolidColorBrush(color, created.put()))) return nullptr;
    auto* raw = created.get();
    brushes_.emplace(key, std::move(created));
    return raw;
}

IDWriteTextFormat* Renderer::format(float sizePx, bool mono, HAlign h, VAlign v, bool wrap,
                                    int weight) {
    if (!dwrite_) return nullptr;
    const std::string key = formatKey(sizePx, mono, h, v, wrap, weight);
    auto it = formats_.find(key);
    if (it != formats_.end()) return it->second.get();

    const wchar_t* family = mono ? L"Consolas" : L"Segoe UI";
    core::ComPtr<IDWriteTextFormat> created;
    HRESULT hr = dwrite_->CreateTextFormat(
        family, nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight), DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, sizePx, L"zh-CN", created.put());
    if (FAILED(hr) || !created) {
        hr = dwrite_->CreateTextFormat(
            L"Segoe UI", nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizePx, L"zh-CN",
            created.put());
    }
    if (FAILED(hr) || !created) return nullptr;

    switch (h) {
        case HAlign::Left: created->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); break;
        case HAlign::Center: created->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); break;
        case HAlign::Right: created->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING); break;
    }
    switch (v) {
        case VAlign::Top: created->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); break;
        case VAlign::Middle:
            created->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            break;
        case VAlign::Bottom:
            created->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_FAR);
            break;
    }
    created->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    auto* raw = created.get();
    formats_.emplace(key, std::move(created));
    return raw;
}

D2D1_SIZE_F Renderer::measure(const std::wstring& value, float maxWidth, float sizePx,
                               bool mono, int weight) {
    if (!dwrite_ || value.empty()) {
        return D2D1::SizeF(0.0f, sizePx * 1.35f);
    }
    IDWriteTextFormat* single = format(sizePx, mono, HAlign::Left, VAlign::Top, false, weight);
    if (single == nullptr) return D2D1::SizeF(0.0f, sizePx * 1.35f);
    core::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(value.c_str(), static_cast<UINT32>(value.size()),
                                         single, 1000000.0f, 1000000.0f, layout.put()))) {
        return D2D1::SizeF(0.0f, sizePx * 1.35f);
    }
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    float width = metrics.widthIncludingTrailingWhitespace;
    if (width > maxWidth) {
        IDWriteTextFormat* wrapped =
            format(sizePx, mono, HAlign::Left, VAlign::Top, true, weight);
        if (wrapped != nullptr) {
            core::ComPtr<IDWriteTextLayout> wrappedLayout;
            if (SUCCEEDED(dwrite_->CreateTextLayout(
                    value.c_str(), static_cast<UINT32>(value.size()), wrapped, maxWidth,
                    1000000.0f, wrappedLayout.put()))) {
                DWRITE_TEXT_METRICS wrappedMetrics{};
                wrappedLayout->GetMetrics(&wrappedMetrics);
                return D2D1::SizeF(maxWidth, wrappedMetrics.height);
            }
        }
    }
    return D2D1::SizeF(width, metrics.height);
}

int Renderer::hitTestTextIndex(const std::wstring& text, float maxWidth, float sizePx,
                               bool mono, int weight, bool wrap, D2D1_POINT_2F point,
                               bool* trailing) {
    if (trailing != nullptr) *trailing = false;
    if (!dwrite_ || text.empty()) return 0;
    IDWriteTextFormat* fmt = format(sizePx, mono, HAlign::Left, VAlign::Top, wrap, weight);
    if (fmt == nullptr) return 0;
    core::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                         maxWidth, 1000000.0f, layout.put()))) {
        return 0;
    }
    BOOL isTrailing = FALSE;
    BOOL isInside = FALSE;
    DWRITE_HIT_TEST_METRICS metrics{};
    if (FAILED(layout->HitTestPoint(point.x, point.y, &isTrailing, &isInside, &metrics))) {
        return 0;
    }
    if (trailing != nullptr) *trailing = isTrailing != FALSE;
    const int index =
        static_cast<int>(metrics.textPosition) + (isTrailing != FALSE ? 1 : 0);
    return std::max(0, std::min(index, static_cast<int>(text.size())));
}

std::vector<D2D1_RECT_F> Renderer::textRangeRects(const std::wstring& text, float maxWidth,
                                                  float sizePx, bool mono, int weight,
                                                  bool wrap, int start, int length) {
    std::vector<D2D1_RECT_F> result;
    if (!dwrite_ || text.empty() || length <= 0) return result;
    IDWriteTextFormat* fmt = format(sizePx, mono, HAlign::Left, VAlign::Top, wrap, weight);
    if (fmt == nullptr) return result;
    core::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                         maxWidth, 1000000.0f, layout.put()))) {
        return result;
    }
    const int total = static_cast<int>(text.size());
    const UINT32 from = static_cast<UINT32>(std::max(0, std::min(start, total)));
    const UINT32 count = static_cast<UINT32>(
        std::max(0, std::min(length, total - static_cast<int>(from))));
    if (count == 0) return result;
    UINT32 hits = 0;
    layout->HitTestTextRange(from, count, 0.0f, 0.0f, nullptr, 0, &hits);
    if (hits == 0) return result;
    std::vector<DWRITE_HIT_TEST_METRICS> metrics(hits);
    UINT32 actual = 0;
    if (FAILED(layout->HitTestTextRange(from, count, 0.0f, 0.0f, metrics.data(), hits,
                                        &actual))) {
        return result;
    }
    result.reserve(actual);
    for (UINT32 i = 0; i < actual; ++i) {
        result.push_back(D2D1::RectF(metrics[i].left, metrics[i].top,
                                     metrics[i].left + metrics[i].width,
                                     metrics[i].top + metrics[i].height));
    }
    return result;
}
D2D1_SIZE_F Renderer::measureRich(const std::vector<RichRun>& runs, float maxWidth,
                                  float sizePx, int weight) {
    if (!dwrite_ || runs.empty()) {
        return D2D1::SizeF(0.0f, sizePx * 1.4f);
    }
    std::wstring text;
    for (const auto& run : runs) text += run.text;
    if (text.empty()) return D2D1::SizeF(0.0f, sizePx * 1.4f);
    IDWriteTextFormat* fmt = format(sizePx, false, HAlign::Left, VAlign::Top, true, weight);
    if (fmt == nullptr) return D2D1::SizeF(0.0f, sizePx * 1.4f);
    core::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                         maxWidth, 1000000.0f, layout.put()))) {
        return D2D1::SizeF(0.0f, sizePx * 1.4f);
    }
    UINT32 position = 0;
    for (const auto& run : runs) {
        const UINT32 length = static_cast<UINT32>(run.text.size());
        if (length == 0) continue;
        const DWRITE_TEXT_RANGE range{position, length};
        if (run.bold) layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
        if (run.italic) layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range);
        if (run.strike) layout->SetStrikethrough(TRUE, range);
        if (run.mono) {
            layout->SetFontFamilyName(L"Consolas", range);
            layout->SetFontSize(sizePx * 0.92f, range);
        }
        position += length;
    }
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    return D2D1::SizeF(maxWidth, metrics.height);
}

void Renderer::drawRich(const std::vector<RichRun>& runs, const D2D1_RECT_F& box, float sizePx,
                        D2D1_COLOR_F color, D2D1_COLOR_F linkColor, D2D1_COLOR_F codeColor,
                        int weight, std::vector<std::pair<std::wstring, RECT>>* linkHits,
                        HAlign align) {
    if (!rt_ || runs.empty()) return;
    std::wstring text;
    for (const auto& run : runs) text += run.text;
    if (text.empty()) return;

    IDWriteTextFormat* fmt = format(sizePx, false, align, VAlign::Top, true, weight);
    if (fmt == nullptr) return;
    core::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                         box.right - box.left, 1000000.0f, layout.put()))) {
        return;
    }

    ID2D1SolidColorBrush* linkBrush = brush(linkColor);
    ID2D1SolidColorBrush* codeBrush = brush(codeColor);
    struct LinkRange {
        UINT32 start;
        UINT32 length;
        std::wstring url;
    };
    std::vector<LinkRange> links;
    UINT32 position = 0;
    for (const auto& run : runs) {
        const UINT32 length = static_cast<UINT32>(run.text.size());
        if (length == 0) continue;
        const DWRITE_TEXT_RANGE range{position, length};
        if (run.bold) layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
        if (run.italic) layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range);
        if (run.strike) layout->SetStrikethrough(TRUE, range);
        if (run.mono) {
            layout->SetFontFamilyName(L"Consolas", range);
            layout->SetFontSize(sizePx * 0.92f, range);
            if (run.hasColor) {
                ID2D1SolidColorBrush* custom = brush(run.color);
                if (custom != nullptr) layout->SetDrawingEffect(custom, range);
            } else if (codeBrush != nullptr) {
                layout->SetDrawingEffect(codeBrush, range);
            }
        }
        if (!run.link.empty()) {
            layout->SetUnderline(TRUE, range);
            if (linkBrush != nullptr) layout->SetDrawingEffect(linkBrush, range);
            links.push_back(LinkRange{position, length, run.link});
        }
        position += length;
    }

    rt_->DrawTextLayout(D2D1::Point2F(box.left, box.top), layout.get(), brush(color),
                        D2D1_DRAW_TEXT_OPTIONS_CLIP |
                            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

    if (linkHits != nullptr) {
        for (const auto& link : links) {
            UINT32 count = 0;
            layout->HitTestTextRange(link.start, link.length, 0.0f, 0.0f, nullptr, 0, &count);
            if (count == 0) continue;
            std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
            UINT32 actual = 0;
            if (FAILED(layout->HitTestTextRange(link.start, link.length, 0.0f, 0.0f,
                                                metrics.data(), count, &actual))) {
                continue;
            }
            for (UINT32 i = 0; i < actual; ++i) {
                const RECT rect{
                    static_cast<LONG>(metrics[i].left + box.left),
                    static_cast<LONG>(metrics[i].top + box.top),
                    static_cast<LONG>(metrics[i].left + metrics[i].width + box.left),
                    static_cast<LONG>(metrics[i].top + metrics[i].height + box.top)};
                linkHits->emplace_back(link.url, rect);
            }
        }
    }
}

void Renderer::text(const std::wstring& value, float sizePx, bool mono, const D2D1_RECT_F& r,
                    D2D1_COLOR_F color, HAlign h, VAlign v, bool wrap, int weight) {
    if (!rt_ || value.empty()) return;
    IDWriteTextFormat* fmt = format(sizePx, mono, h, v, wrap, weight);
    ID2D1SolidColorBrush* br = brush(color);
    if (fmt == nullptr || br == nullptr) return;
    rt_->DrawTextW(value.c_str(), static_cast<UINT32>(value.size()), fmt, r, br,
                   D2D1_DRAW_TEXT_OPTIONS_CLIP |
                       D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT,
                   DWRITE_MEASURING_MODE_NATURAL);
}

}  // namespace ui
