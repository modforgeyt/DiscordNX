// Draws into a plain RGBA picture. Used by the app, and by the tests to take pictures.
#pragma once
#include "ui.h"
#include <memory>
#include <unordered_map>

struct stbtt_fontinfo;

namespace dnx {

class SoftCanvas : public Canvas {
public:
    SoftCanvas(int w, int h);
    ~SoftCanvas() override;
    // Fonts are tried in the order they were added. The data must stay valid.
    bool add_font(const unsigned char* ttf);
    // stride is in pixels. Pixels are stored R, G, B, A.
    void target(uint32_t* px, int stride) { px_ = px; stride_ = stride; }

    int width() const override { return w_; }
    int height() const override { return h_; }
    void rect(int x, int y, int w, int h, uint32_t color) override;
    void text(int x, int baseline, int size, uint32_t color, const std::string& s) override;
    int measure(int size, const std::string& s) override;
    void clip(int x, int y, int w, int h) override;
    void unclip() override;
    void blend(int x, int y, uint32_t color, int alpha) override;

private:
    struct Glyph { int w = 0, h = 0, ox = 0, oy = 0; float adv = 0; std::vector<uint8_t> bits; };
    const Glyph& glyph(uint32_t cp, int size);
    int w_, h_, cx0_, cy0_, cx1_, cy1_;
    uint32_t* px_ = nullptr;
    int stride_ = 0;
    std::vector<std::unique_ptr<stbtt_fontinfo>> fonts_;
    std::unordered_map<uint64_t, Glyph> cache_;
    size_t cache_bytes_ = 0;
};

// Reads one character and moves on. Broken bytes give U+FFFD.
uint32_t next_char(const std::string& s, size_t& i);

} // namespace dnx
