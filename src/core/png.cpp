#include "png.h"
#include <cstdlib>
#include <cstring>
#include <memory>

namespace dnx {

namespace {

struct Bits {
    const u8* p;
    size_t n, at = 0;
    u32 hold = 0;
    int have = 0;
    bool bad = false;
    u32 get(int k)
    {
        while (have < k) {
            if (at >= n) { bad = true; return 0; }
            hold |= u32(p[at++]) << have;
            have += 8;
        }
        const u32 v = hold & ((1u << k) - 1);
        hold >>= k;
        have -= k;
        return v;
    }
};

// Canonical Huffman table, read one bit at a time: slow but small and easy to check.
struct Huff {
    u16 count[16];
    u16 sym[288];
    bool build(const u8* len, int n)
    {
        memset(count, 0, sizeof count);
        for (int i = 0; i < n; ++i) ++count[len[i]];
        if (count[0] == n) return true; // no codes: using one is an error
        int left = 1;
        for (int i = 1; i < 16; ++i) {
            left = left * 2 - count[i];
            if (left < 0) return false; // more codes than fit
        }
        u16 offs[16];
        offs[1] = 0;
        for (int i = 1; i < 15; ++i) offs[i + 1] = u16(offs[i] + count[i]);
        for (int i = 0; i < n; ++i)
            if (len[i]) sym[offs[len[i]]++] = u16(i);
        return true;
    }
    int read(Bits& b) const
    {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l) {
            code |= int(b.get(1));
            if (b.bad) return -1;
            const int c = count[l];
            if (code - c < first) return sym[index + (code - first)];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return -1;
    }
};

struct Tables { Huff lit, dist; };

} // namespace

bool zlib_unpack(const u8* p, size_t n, u8* out, size_t want)
{
    if (n < 6 || (p[0] & 15) != 8 || (p[0] >> 4) > 7 || (p[0] * 256u + p[1]) % 31 || (p[1] & 32)) return false;
    static const u16 lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const u8 lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const u16 dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const u8 dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    Bits b{p + 2, n - 6};
    std::unique_ptr<Tables> t(new Tables);
    size_t o = 0;
    bool last;
    do {
        last = b.get(1);
        const u32 type = b.get(2);
        if (b.bad || type == 3) return false;
        if (type == 0) {
            b.hold = 0;
            b.have = 0;
            if (b.at + 4 > b.n) return false;
            const u32 len = u32(b.p[b.at] | b.p[b.at + 1] << 8), inv = u32(b.p[b.at + 2] | b.p[b.at + 3] << 8);
            b.at += 4;
            if ((len ^ inv) != 0xFFFF || b.n - b.at < len || want - o < len) return false;
            memcpy(out + o, b.p + b.at, len);
            b.at += len;
            o += len;
            continue;
        }
        u8 len[320];
        if (type == 1) {
            int i = 0;
            for (; i < 144; ++i) len[i] = 8;
            for (; i < 256; ++i) len[i] = 9;
            for (; i < 280; ++i) len[i] = 7;
            for (; i < 288; ++i) len[i] = 8;
            if (!t->lit.build(len, 288)) return false;
            for (i = 0; i < 30; ++i) len[i] = 5;
            if (!t->dist.build(len, 30)) return false;
        }
        else {
            static const u8 order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nl = int(b.get(5)) + 257, nd = int(b.get(5)) + 1, nc = int(b.get(4)) + 4;
            if (b.bad || nl > 286 || nd > 30) return false;
            memset(len, 0, 19);
            for (int i = 0; i < nc; ++i) len[order[i]] = u8(b.get(3));
            if (b.bad || !t->lit.build(len, 19)) return false;
            for (int i = 0; i < nl + nd;) {
                const int s = t->lit.read(b);
                if (s < 0) return false;
                if (s < 16) { len[i++] = u8(s); continue; }
                u8 v = 0;
                int rep;
                if (s == 16) {
                    if (i == 0) return false;
                    v = len[i - 1];
                    rep = 3 + int(b.get(2));
                }
                else rep = s == 17 ? 3 + int(b.get(3)) : 11 + int(b.get(7));
                if (b.bad || i + rep > nl + nd) return false;
                while (rep--) len[i++] = v;
            }
            if (len[256] == 0 || !t->dist.build(len + nl, nd) || !t->lit.build(len, nl)) return false;
        }
        for (;;) {
            const int s = t->lit.read(b);
            if (s < 0) return false;
            if (s < 256) {
                if (o >= want) return false;
                out[o++] = u8(s);
                continue;
            }
            if (s == 256) break;
            if (s > 285) return false;
            const u32 l = lbase[s - 257] + b.get(lext[s - 257]);
            const int ds = t->dist.read(b);
            if (ds < 0 || ds > 29) return false;
            const u32 d = dbase[ds] + b.get(dext[ds]);
            if (b.bad || d > o || want - o < l) return false;
            for (u32 i = 0; i < l; ++i, ++o) out[o] = out[o - d];
        }
    } while (!last);
    return o == want;
}

bool png_thumbnail(const u8* p, size_t n, int side, u32 bg, std::vector<u16>& out)
{
    static const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    if (side < 8 || side > 256 || n < 57 || memcmp(p, sig, 8) != 0) return false;
    u32 w = 0, h = 0;
    int depth = 0, color = 0, colors = 0, trans = 0;
    u8 pal[256][4];
    u8 key[6];
    bool has_key = false, end = false;
    std::vector<u8> z;
    size_t at = 8;
    while (!end) {
        if (n - at < 12) return false;
        const u32 len = rd32be(p + at);
        const u8* type = p + at + 4;
        const u8* d = p + at + 8;
        if (len > n - at - 12) return false;
        at += size_t(len) + 12;
        auto is = [&](const char* s) { return memcmp(type, s, 4) == 0; };
        if (!w != is("IHDR")) return false; // comes first, and once
        if (is("IHDR")) {
            if (len != 13) return false;
            w = rd32be(d);
            h = rd32be(d + 4);
            depth = d[8];
            color = d[9];
            if (!w || !h || w > kPngMaxSide || h > kPngMaxSide || d[10] || d[11] || d[12]) return false; // interlaced ones aren't read
            const bool ok = color == 0 ? depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16
                          : color == 3 ? depth == 1 || depth == 2 || depth == 4 || depth == 8
                                       : (color == 2 || color == 4 || color == 6) && (depth == 8 || depth == 16);
            if (!ok) return false;
        }
        else if (is("PLTE")) {
            if (len % 3 || len > 768 || !len || colors) return false;
            colors = int(len / 3);
            for (int i = 0; i < colors; ++i) { memcpy(pal[i], d + 3 * i, 3); pal[i][3] = 255; }
        }
        else if (is("tRNS")) {
            if (color == 3) {
                if (int(len) > colors) return false;
                for (u32 i = 0; i < len; ++i) pal[i][3] = d[i];
                trans = int(len);
            }
            else if ((color == 0 && len == 2) || (color == 2 && len == 6)) { memcpy(key, d, len); has_key = true; }
            else return false;
        }
        else if (is("IDAT")) z.insert(z.end(), d, d + len); // together never longer than the input
        else if (is("IEND")) end = true;
        else if (!(type[0] & 32)) return false; // an unknown part that matters
    }
    (void)trans;
    if (color == 3 && !colors) return false;
    const int ch = color == 0 || color == 3 ? 1 : color == 2 ? 3 : color == 4 ? 2 : 4;
    const size_t bits = size_t(ch * depth), bpp = bits < 8 ? 1 : bits / 8, row = (w * bits + 7) / 8;
    std::vector<u8> raw((row + 1) * h);
    if (!zlib_unpack(z.data(), z.size(), raw.data(), raw.size())) return false;
    std::vector<u8>().swap(z);
    for (u32 y = 0; y < h; ++y) {
        u8* r = &raw[(row + 1) * y];
        const u8 f = *r++;
        const u8* up = y ? r - (row + 1) : nullptr;
        if (f > 4) return false;
        for (size_t i = 0; f && i < row; ++i) {
            const int a = i >= bpp ? r[i - bpp] : 0, b = up ? up[i] : 0, c = up && i >= bpp ? up[i - bpp] : 0;
            int v = 0;
            if (f == 1) v = a;
            else if (f == 2) v = b;
            else if (f == 3) v = (a + b) / 2;
            else {
                const int q = a + b - c, pa = abs(q - a), pb = abs(q - b), pc = abs(q - c);
                v = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            r[i] = u8(r[i] + v);
        }
    }
    const int step = depth == 16 ? 2 : 1;
    auto pixel = [&](u32 x, u32 y, u32* rgb) { // laid over the background
        const u8* r = &raw[(row + 1) * y + 1];
        u32 v[4] = {0, 0, 0, 255};
        if (depth < 8) {
            const u32 i = r[x * u32(depth) / 8] >> (8 - depth - int(x * u32(depth) % 8)) & ((1u << depth) - 1);
            if (color == 3) { const u8* q = pal[i < u32(colors) ? i : 0]; for (int k = 0; k < 4; ++k) v[k] = q[k]; }
            else {
                v[0] = v[1] = v[2] = i * 255 / ((1u << depth) - 1);
                if (has_key && u32(key[0] << 8 | key[1]) == i) v[3] = 0;
            }
        }
        else {
            const u8* q = r + size_t(x) * size_t(ch * step);
            if (color == 3) { const u8* e = pal[*q < colors ? *q : 0]; for (int k = 0; k < 4; ++k) v[k] = e[k]; }
            else if (color == 0 || color == 4) { v[0] = v[1] = v[2] = q[0]; if (color == 4) v[3] = q[step]; }
            else { for (int k = 0; k < 3; ++k) v[k] = q[k * step]; if (color == 6) v[3] = q[3 * step]; }
            if (has_key) {
                bool same = true;
                for (int k = 0; k < ch; ++k) same &= step == 2 ? q[2 * k] == key[2 * k] && q[2 * k + 1] == key[2 * k + 1] : q[k] == key[2 * k + 1];
                if (same) v[3] = 0;
            }
        }
        rgb[0] += (v[0] * v[3] + (bg >> 16 & 255) * (255 - v[3])) / 255;
        rgb[1] += (v[1] * v[3] + (bg >> 8 & 255) * (255 - v[3])) / 255;
        rgb[2] += (v[2] * v[3] + (bg & 255) * (255 - v[3])) / 255;
    };
    out.resize(size_t(side) * size_t(side));
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) { // average of the covered pixels
            const u32 x0 = u32(x) * w / u32(side), y0 = u32(y) * h / u32(side);
            u32 x1 = u32(x + 1) * w / u32(side), y1 = u32(y + 1) * h / u32(side);
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            u32 s[3] = {0, 0, 0};
            for (u32 j = y0; j < y1; ++j)
                for (u32 i = x0; i < x1; ++i) pixel(i, j, s);
            const u32 k = (x1 - x0) * (y1 - y0);
            out[size_t(y * side + x)] = u16((s[0] / k) >> 3 << 11 | (s[1] / k) >> 2 << 5 | (s[2] / k) >> 3);
        }
    return true;
}

} // namespace dnx
