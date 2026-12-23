// Shapes with smooth edges, drawn the same way on every canvas.
#include "ui.h"
#include <cmath>

namespace dnx {

static int cover(float d) { return d <= -0.5f ? 0 : d >= 0.5f ? 255 : int((d + 0.5f) * 255); }

void Canvas::round_rect(int x, int y, int w, int h, int r, uint32_t color)
{
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (h > 2 * r) rect(x, y + r, w, h - 2 * r, color);
    const int a = int(color & 255);
    for (int j = 0; j < r; ++j) {
        const float dy = float(r) - float(j) - 0.5f;
        int solid = r; // columns from here on are fully inside
        for (int i = 0; i < r; ++i) {
            const float dx = float(r) - float(i) - 0.5f;
            const int k = cover(float(r) - std::sqrt(dx * dx + dy * dy));
            if (k == 255) { solid = i; break; }
            if (!k) continue;
            for (int px : {x + i, x + w - 1 - i})
                for (int py : {y + j, y + h - 1 - j}) blend(px, py, color, k * a / 255);
        }
        rect(x + solid, y + j, w - 2 * solid, 1, color);
        rect(x + solid, y + h - 1 - j, w - 2 * solid, 1, color);
    }
}

void Canvas::ring(int cx, int cy, int r, int thick, uint32_t color, bool upper_half)
{
    for (int j = -r; j < (upper_half ? 0 : r); ++j)
        for (int i = -r; i < r; ++i) {
            const float dx = float(i) + 0.5f, dy = float(j) + 0.5f, d2 = dx * dx + dy * dy;
            const float in = float(r - thick - 1);
            if (in > 0 && d2 < in * in) continue;
            const float d = std::sqrt(d2);
            const int k = cover(float(r) - d) * cover(d - float(r - thick)) / 255;
            if (k) blend(cx + i, cy + j, color, k * int(color & 255) / 255);
        }
}

void Canvas::stroke(float x0, float y0, float x1, float y1, float w, uint32_t color)
{
    const float hw = w / 2, dx = x1 - x0, dy = y1 - y0, len = dx * dx + dy * dy;
    const int l = int(std::floor(std::fmin(x0, x1) - hw)) - 1, t = int(std::floor(std::fmin(y0, y1) - hw)) - 1;
    const int r = int(std::fmax(x0, x1) + hw) + 2, b = int(std::fmax(y0, y1) + hw) + 2;
    for (int y = t; y < b; ++y)
        for (int x = l; x < r; ++x) {
            const float px = float(x) + 0.5f - x0, py = float(y) + 0.5f - y0;
            float k = len > 0 ? (px * dx + py * dy) / len : 0;
            k = k < 0 ? 0 : k > 1 ? 1 : k;
            const float ex = px - k * dx, ey = py - k * dy;
            const int c = cover(hw - std::sqrt(ex * ex + ey * ey));
            if (c) blend(x, y, color, c * int(color & 255) / 255);
        }
}

void Canvas::picture(int x, int y, int size, int r, const uint16_t* px, int side)
{
    if (r > size / 2) r = size / 2;
    const int step = side * 256 / size;
    for (int j = 0; j < size; ++j) {
        int v = j * step + step / 2 - 128;
        v = v < 0 ? 0 : v > (side - 1) * 256 ? (side - 1) * 256 : v;
        const int v0 = v >> 8, fy = v & 255, v1 = v0 + 1 < side ? v0 + 1 : v0;
        const int ey = j < r ? r - j : j >= size - r ? j - (size - r) + 1 : 0;
        for (int i = 0; i < size; ++i) {
            int k = 255;
            const int ex = i < r ? r - i : i >= size - r ? i - (size - r) + 1 : 0;
            if (ex && ey) {
                const float dx = float(ex) - 0.5f, dy = float(ey) - 0.5f;
                k = cover(float(r) - std::sqrt(dx * dx + dy * dy));
                if (!k) continue;
            }
            int u = i * step + step / 2 - 128;
            u = u < 0 ? 0 : u > (side - 1) * 256 ? (side - 1) * 256 : u;
            const int u0 = u >> 8, fx = u & 255, u1 = u0 + 1 < side ? u0 + 1 : u0;
            const uint16_t q[4] = {px[v0 * side + u0], px[v0 * side + u1], px[v1 * side + u0], px[v1 * side + u1]};
            const int m[4] = {(256 - fx) * (256 - fy), fx * (256 - fy), (256 - fx) * fy, fx * fy};
            uint32_t R = 0, G = 0, B = 0;
            for (int n = 0; n < 4; ++n) {
                R += uint32_t((q[n] >> 11) * 255 / 31 * m[n]);
                G += uint32_t((q[n] >> 5 & 63) * 255 / 63 * m[n]);
                B += uint32_t((q[n] & 31) * 255 / 31 * m[n]);
            }
            blend(x + i, y + j, (R >> 16) << 24 | (G >> 16) << 16 | (B >> 16) << 8 | 255, k);
        }
    }
}

// Our own small symbols, made of strokes. s is the height.
void Canvas::symbol(Symbol k, int cx, int cy, int s, uint32_t color, uint32_t behind)
{
    const float x = float(cx), y = float(cy), u = float(s) / 20.0f, w = 2.0f * u < 1.4f ? 1.4f : 2.0f * u;
    switch (k) {
    case Symbol::Mic:
    case Symbol::MicOff:
        stroke(x, y - 5.5f * u, x, y - 0.5f * u, 6.5f * u, color);
        for (int i = 0; i < 6; ++i) { // the holder, as a half circle
            const float a = 3.14159f * float(i) / 6, b = 3.14159f * float(i + 1) / 6;
            stroke(x + 6.5f * u * std::cos(a), y + 6.5f * u * std::sin(a), x + 6.5f * u * std::cos(b), y + 6.5f * u * std::sin(b), w, color);
        }
        stroke(x, y + 6.5f * u, x, y + 9.5f * u, w, color);
        break;
    case Symbol::Ears:
    case Symbol::EarsOff:
        ring(cx, cy + int(u), int(8.5f * u), int(w + 0.5f), color, true);
        stroke(x - 7 * u, y + 2.5f * u, x - 7 * u, y + 6 * u, 4.5f * u, color);
        stroke(x + 7 * u, y + 2.5f * u, x + 7 * u, y + 6 * u, 4.5f * u, color);
        break;
    case Symbol::Speaker:
        rect(int(x - 8 * u), int(y - 3 * u), int(5 * u), int(6 * u), color);
        for (int i = 0; i <= int(5 * u); ++i) rect(int(x - 4 * u) + i, int(y - 3 * u) - i, 1, int(6 * u) + 2 * i, color);
        stroke(x + 4.5f * u, y - 3 * u, x + 5.5f * u, y, w, color);
        stroke(x + 5.5f * u, y, x + 4.5f * u, y + 3 * u, w, color);
        break;
    case Symbol::Chat:
        round_rect(int(x - 9 * u), int(y - 8 * u), int(18 * u), int(13 * u), int(4 * u), color);
        stroke(x - 4 * u, y + 4 * u, x - 5 * u, y + 8 * u, 2.5f * u, color);
        for (int i = -1; i <= 1; ++i) stroke(x + float(i) * 4.5f * u, y - 1.5f * u, x + float(i) * 4.5f * u, y - 1.5f * u, 2.6f * u, behind);
        break;
    case Symbol::Leave:
        stroke(x - 6 * u, y - 6 * u, x + 6 * u, y + 6 * u, 3 * u, color);
        stroke(x + 6 * u, y - 6 * u, x - 6 * u, y + 6 * u, 3 * u, color);
        break;
    case Symbol::Gear:
        ring(cx, cy, int(6 * u + 0.5f), int(3 * u), color);
        for (int i = 0; i < 8; ++i) {
            const float a = 3.14159f * float(i) / 4;
            stroke(x + 6 * u * std::cos(a), y + 6 * u * std::sin(a), x + 8 * u * std::cos(a), y + 8 * u * std::sin(a), 2.6f * u, color);
        }
        break;
    }
    if (k == Symbol::MicOff || k == Symbol::EarsOff) {
        stroke(x - 8 * u, y + 9 * u, x + 8 * u, y - 9 * u, 5 * u, behind);
        stroke(x - 8 * u, y + 9 * u, x + 8 * u, y - 9 * u, w, color);
    }
}

} // namespace dnx
