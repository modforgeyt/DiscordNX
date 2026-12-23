// Sound devices, supplied by the platform. All audio is 48 kHz, 20 ms at a time.
#pragma once
#include "util.h"

namespace dnx {

static constexpr int kFrame = 960; // samples per channel in 20 ms

class AudioOut {
public:
    virtual ~AudioOut() = default;
    virtual bool open() = 0;
    // Queues kFrame stereo samples and waits until there is room for the next block.
    virtual bool write(const s16* stereo) = 0;
    virtual void close() = 0;
};

class AudioIn {
public:
    virtual ~AudioIn() = default;
    virtual bool open() = 0;
    // Fills kFrame mono samples. False when nothing arrived within about 100 ms.
    virtual bool read(s16* mono) = 0;
    virtual void close() = 0;
};

} // namespace dnx
