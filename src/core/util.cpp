#include "util.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <unistd.h>
#ifdef __SWITCH__
#include <switch.h>
#undef BIT
#endif

namespace dnx {

#ifdef __SWITCH__
static constexpr size_t kMinStack = 0x4000;
#else
static constexpr size_t kMinStack = 256 * 1024;
#endif

u64 now_ms()
{
#ifdef __SWITCH__
    return armTicksToNs(armGetSystemTick()) / 1000000ULL;
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return u64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#endif
}

void sleep_ms(u32 ms)
{
#ifdef __SWITCH__
    svcSleepThread(s64(ms) * 1000000LL);
#else
    usleep(ms * 1000);
#endif
}

static std::mutex g_log_mtx;
static char g_log[8192];
static size_t g_log_len;

void logf(const char* fmt, ...)
{
    char line[256];
    int n = snprintf(line, sizeof line, "[%llu] ", (unsigned long long)now_ms());
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    if (m < 0) return;
    size_t len = size_t(n) + size_t(m);
    if (len > sizeof line - 2) len = sizeof line - 2;
    line[len++] = '\n';
    Lock l(g_log_mtx);
    if (g_log_len + len > sizeof g_log) {
        // drop the oldest half, at a line break
        size_t cut = g_log_len / 2;
        while (cut < g_log_len && g_log[cut] != '\n') ++cut;
        if (cut < g_log_len) ++cut;
        memmove(g_log, g_log + cut, g_log_len - cut);
        g_log_len -= cut;
    }
    memcpy(g_log + g_log_len, line, len);
    g_log_len += len;
#ifndef __SWITCH__
    if (getenv("DNX_LOG")) fwrite(line, 1, len, stderr);
#endif
}

std::string log_text()
{
    Lock l(g_log_mtx);
    return std::string(g_log, g_log_len);
}

void* Thread::entry(void* p)
{
    Ctx* c = static_cast<Ctx*>(p);
#ifdef __SWITCH__
    svcSetThreadPriority(CUR_THREAD_HANDLE, c->prio);
#endif
    c->fn(c->arg);
    return nullptr;
}

bool Thread::start(void (*fn)(void*), void* arg, size_t stack, int prio)
{
    join();
    ctx_ = {fn, arg, prio};
    pthread_attr_t a;
    pthread_attr_init(&a);
#ifndef __SWITCH__
    // Host libc and sanitizers need more. With DNX_STACK set, real sizes are used and measured.
    if (getenv("DNX_STACK")) {
        size_ = stack;
        paint_ = static_cast<u8*>(aligned_alloc(4096, stack));
        memset(paint_, 0xA5, stack);
        pthread_attr_setstack(&a, paint_, stack);
    }
    else
#endif
    pthread_attr_setstacksize(&a, stack < kMinStack ? kMinStack : stack);
    started_ = pthread_create(&th_, &a, entry, &ctx_) == 0;
    pthread_attr_destroy(&a);
    if (!started_) logf("could not start a thread");
    return started_;
}

void Thread::join()
{
    if (!started_) return;
    pthread_join(th_, nullptr);
    started_ = false;
#ifndef __SWITCH__
    if (paint_) {
        size_t i = 0;
        while (i < size_ && paint_[i] == 0xA5) ++i;
        printf("  stack of %zu KB: %zu KB used\n", size_ / 1024, (size_ - i) / 1024);
        free(paint_);
        paint_ = nullptr;
    }
#endif
}

u64 parse_u64(const char* s, size_t n)
{
    u64 v = 0;
    if (n == 0 || n > 20) return 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + u64(s[i] - '0');
    }
    return v;
}

std::string to_str(u64 v)
{
    char b[24];
    snprintf(b, sizeof b, "%llu", (unsigned long long)v);
    return b;
}

void utf8_cut(std::string& s, size_t max)
{
    if (s.size() <= max) return;
    while (max > 0 && (u8(s[max]) & 0xC0) == 0x80) --max;
    s.resize(max);
}

void append_utf8(std::string& out, u32 cp)
{
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
    if (cp < 0x80) {
        out += char(cp);
    }
    else if (cp < 0x800) {
        out += char(0xC0 | cp >> 6);
        out += char(0x80 | (cp & 63));
    }
    else if (cp < 0x10000) {
        out += char(0xE0 | cp >> 12);
        out += char(0x80 | (cp >> 6 & 63));
        out += char(0x80 | (cp & 63));
    }
    else {
        out += char(0xF0 | cp >> 18);
        out += char(0x80 | (cp >> 12 & 63));
        out += char(0x80 | (cp >> 6 & 63));
        out += char(0x80 | (cp & 63));
    }
}

std::string utf8_clean(const char* p, size_t n, bool keep_newlines)
{
    std::string out;
    out.reserve(n);
    const u8* s = reinterpret_cast<const u8*>(p);
    for (size_t i = 0; i < n;) {
        u8 c = s[i];
        u32 cp = 0xFFFD;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        }
        else {
            size_t want = c >= 0xF0 && c < 0xF5 ? 4 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
            if (want && i + want <= n) {
                u32 v = c & (0x7F >> want);
                size_t k = 1;
                for (; k < want && (s[i + k] & 0xC0) == 0x80; ++k) v = v << 6 | (s[i + k] & 63);
                static const u32 low[5] = {0, 0, 0x80, 0x800, 0x10000};
                if (k == want && v >= low[want] && v <= 0x10FFFF && !(v >= 0xD800 && v < 0xE000)) {
                    cp = v;
                    len = want;
                }
            }
        }
        i += len;
        if (cp == '\n' && keep_newlines) { out += '\n'; continue; }
        if (cp == '\t' || cp == '\n') { out += ' '; continue; }
        // control characters, direction overrides and zero-width marks can disguise text
        if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) continue;
        if ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) ||
            cp == 0xFEFF || cp == 0xFE0F)
            continue;
        append_utf8(out, cp);
    }
    return out;
}

void json_quote(std::string& out, const std::string& s)
{
    out += '"';
    for (char ch : s) {
        u8 c = u8(ch);
        if (c == '"' || c == '\\') { out += '\\'; out += ch; }
        else if (c == '\n') out += "\\n";
        else if (c < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        }
        else out += ch;
    }
    out += '"';
}

} // namespace dnx
