// A small, strict PNG reader for profile pictures. Input comes from strangers, so every size is
// checked and anything unusual is refused rather than guessed at.
#pragma once
#include "util.h"

namespace dnx {

static constexpr u32 kPngMaxSide = 256;

// Shrinks the picture to side x side pixels, R5 G6 B5, laid over the given 0xRRGGBB background.
// False for anything that isn't a complete, plain PNG of at most kPngMaxSide pixels each way.
bool png_thumbnail(const u8* p, size_t n, int side, u32 background, std::vector<u16>& out);

// Unpacks a zlib stream into exactly want bytes. Used by the function above and the tests.
bool zlib_unpack(const u8* p, size_t n, u8* out, size_t want);

} // namespace dnx
