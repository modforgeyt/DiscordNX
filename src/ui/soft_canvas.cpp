#include "soft_canvas.h"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

namespace dnx {

uint32_t next_char(const std::string& s, size_t& i)
{
    const uint8_t c = uint8_t(s[i++]);
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (!n) return 0xFFFD;
    uint32_t v = c & (0x3F >> n);
    while (n--) {
        if (i >= s.size() || (uint8_t(s[i]) & 0xC0) != 0x80) return 0xFFFD;
        v = v << 6 | (uint8_t(s[i++]) & 0x3F);
    }
    return v;
}

SoftCanvas::SoftCanvas(int w, int h) : w_(w), h_(h) { unclip(); }
SoftCanvas::~SoftCanvas() = default;

bool SoftCanvas::add_font(const unsigned char* ttf)
{
    auto f = std::make_unique<stbtt_fontinfo>();
    if (!stbtt_InitFont(f.get(), ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) return false;
    fonts_.push_back(std::move(f));
    return true;
}

void SoftCanvas::clip(int x, int y, int w, int h)
{
    cx0_ = x < 0 ? 0 : x;
    cy0_ = y < 0 ? 0 : y;
    cx1_ = x + w > w_ ? w_ : x + w;
    cy1_ = y + h > h_ ? h_ : y + h;
}
void SoftCanvas::unclip() { cx0_ = cy0_ = 0; cx1_ = w_; cy1_ = h_; }

static inline uint32_t mix(uint32_t dst, uint32_t color, uint32_t a)
{
    const uint32_t r = color >> 24, g = color >> 16 & 255, b = color >> 8 & 255, i = 255 - a;
    const uint32_t dr = dst & 255, dg = dst >> 8 & 255, db = dst >> 16 & 255;
    return (r * a + dr * i) / 255 | (g * a + dg * i) / 255 << 8 | (b * a + db * i) / 255 << 16 | 0xFF000000u;
}

void SoftCanvas::blend(int x, int y, uint32_t color, int a)
{
    if (x < cx0_ || x >= cx1_ || y < cy0_ || y >= cy1_) return;
    uint32_t* p = px_ + y * stride_ + x;
    *p = mix(*p, color, uint32_t(a));
}

void SoftCanvas::rect(int x, int y, int w, int h, uint32_t color)
{
    int x0 = x < cx0_ ? cx0_ : x, y0 = y < cy0_ ? cy0_ : y, x1 = x + w > cx1_ ? cx1_ : x + w, y1 = y + h > cy1_ ? cy1_ : y + h;
    const uint32_t a = color & 255;
    for (int j = y0; j < y1; ++j) {
        uint32_t* p = px_ + j * stride_;
        if (a == 255) {
            const uint32_t v = mix(0, color, 255);
            for (int i = x0; i < x1; ++i) p[i] = v;
        }
        else for (int i = x0; i < x1; ++i) p[i] = mix(p[i], color, a);
    }
}

const SoftCanvas::Glyph& SoftCanvas::glyph(uint32_t cp, int size)
{
    const uint64_t key = uint64_t(size) << 32 | cp;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    if (cache_bytes_ > 2 * 1024 * 1024 || cache_.size() > 6000) { cache_.clear(); cache_bytes_ = 0; }
    Glyph g;
    stbtt_fontinfo* f = fonts_.empty() ? nullptr : fonts_[0].get();
    int idx = 0;
    for (auto& k : fonts_)
        if (int n = stbtt_FindGlyphIndex(k.get(), int(cp))) { f = k.get(); idx = n; break; }
    if (f) {
        const float sc = stbtt_ScaleForPixelHeight(f, float(size) * 1.15f);
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(f, idx, &adv, &lsb);
        g.adv = float(adv) * sc;
        unsigned char* b = stbtt_GetGlyphBitmap(f, sc, sc, idx, &g.w, &g.h, &g.ox, &g.oy);
        if (b) {
            g.bits.assign(b, b + g.w * g.h);
            cache_bytes_ += g.bits.size();
            stbtt_FreeBitmap(b, nullptr);
        }
    }
    return cache_[key] = std::move(g);
}

int SoftCanvas::measure(int size, const std::string& s)
{
    float x = 0;
    for (size_t i = 0; i < s.size();) x += glyph(next_char(s, i), size).adv;
    return int(x + 0.5f);
}

void SoftCanvas::text(int x, int base, int size, uint32_t color, const std::string& s)
{
    float fx = float(x);
    const uint32_t ca = color & 255;
    for (size_t i = 0; i < s.size();) {
        const Glyph& g = glyph(next_char(s, i), size);
        const int gx = int(fx + 0.5f) + g.ox, gy = base + g.oy;
        for (int j = 0; j < g.h; ++j) {
            const int py = gy + j;
            if (py < cy0_ || py >= cy1_) continue;
            uint32_t* p = px_ + py * stride_;
            for (int k = 0; k < g.w; ++k) {
                const int px = gx + k;
                if (px < cx0_ || px >= cx1_) continue;
                const uint32_t a = g.bits[size_t(j * g.w + k)] * ca / 255;
                if (a) p[px] = mix(p[px], color, a);
            }
        }
        fx += g.adv;
    }
}

} // namespace dnx
