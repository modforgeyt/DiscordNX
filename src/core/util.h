// Small helpers shared by every part of the program.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdarg>
#include <mutex>
#include <string>
#include <vector>
#include <pthread.h>

namespace dnx {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;
using Lock = std::lock_guard<std::mutex>;

u64 now_ms();          // monotonic
void sleep_ms(u32 ms);

// Writes one line to the in-memory log. Never pass tokens or message text.
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
std::string log_text();

// Joinable thread with an explicit stack size. prio is a Horizon priority and ignored elsewhere.
class Thread {
public:
    ~Thread() { join(); }
    bool start(void (*fn)(void*), void* arg, size_t stack, int prio);
    void join();
    bool running() const { return started_; }

private:
    struct Ctx { void (*fn)(void*); void* arg; int prio; };
    static void* entry(void* p);
    pthread_t th_{};
    Ctx ctx_{};
    bool started_ = false;
#ifndef __SWITCH__
    u8* paint_ = nullptr;
    size_t size_ = 0;
#endif
};

u64 parse_u64(const char* s, size_t n);
std::string to_str(u64 v);

// Cuts a UTF-8 string to at most max bytes without splitting a character.
void utf8_cut(std::string& s, size_t max);
// Replaces invalid UTF-8 and control characters so that text is safe to draw and to put in JSON.
std::string utf8_clean(const char* s, size_t n, bool keep_newlines);
void append_utf8(std::string& out, u32 cp);

// Appends s as a quoted JSON string.
void json_quote(std::string& out, const std::string& s);

inline u16 rd16be(const u8* p) { return u16(p[0] << 8 | p[1]); }
inline u32 rd32be(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }
inline void wr16be(u8* p, u16 v) { p[0] = u8(v >> 8); p[1] = u8(v); }
inline void wr32be(u8* p, u32 v) { p[0] = u8(v >> 24); p[1] = u8(v >> 16); p[2] = u8(v >> 8); p[3] = u8(v); }

} // namespace dnx
