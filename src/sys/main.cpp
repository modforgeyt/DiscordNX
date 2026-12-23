// The background service: keeps the bot online and the call running while a game is played.
#include <atomic>
#include <switch.h>
#undef BIT
#include "client.h"
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <sys/stat.h>
#include <openssl/crypto.h>

using namespace dnx;

static constexpr const char* kDir = "sdmc:/config/discordnx";
static constexpr const char* kToken = "sdmc:/config/discordnx/token.txt";
static constexpr const char* kSettings = "sdmc:/config/discordnx/settings.txt";
static constexpr const char* kLog = "sdmc:/config/discordnx/log.txt";
static constexpr const char* kOldLog = "sdmc:/config/discordnx/log-previous.txt";

extern "C" {

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
TimeServiceType __nx_time_service_type = TimeServiceType_System;

#ifndef DNX_HEAP
#define DNX_HEAP 0x240000
#endif
alignas(16) static u8 g_heap[DNX_HEAP];

void __libnx_initheap(void)
{
    extern char *fake_heap_start, *fake_heap_end;
    fake_heap_start = reinterpret_cast<char*>(g_heap);
    fake_heap_end = reinterpret_cast<char*>(g_heap) + sizeof g_heap;
}

void __libnx_init_time(void);

// Strong randomness for keys comes from the console's own generator.
int _getentropy_r(struct _reent*, void* buf, size_t n)
{
    return R_SUCCEEDED(csrngGetRandomBytes(buf, n)) ? 0 : -1;
}

void __appInit(void)
{
    Result rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(rc);
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }
    rc = fsInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(rc);
    rc = csrngInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(rc);
    fsdevMountSdmc();
    if (R_SUCCEEDED(timeInitialize())) __libnx_init_time();
}

void __appExit(void)
{
    timeExit();
    fsdevUnmountAll();
    csrngExit();
    fsExit();
    smExit();
}

} // extern "C"

// ---- sound ----

// Notes why a sound device refused, once per reason.
static bool sound_ok(const char* what, Result rc)
{
    static Result last[4];
    static u32 at;
    if (R_SUCCEEDED(rc)) return true;
    for (Result x : last)
        if (x == rc) return false;
    last[at++ % 4] = rc;
    logf("%s refused, 0x%x", what, rc);
    return false;
}

static constexpr size_t kBufSize = 0x1000; // devices want whole pages
static_assert(kFrame * 4 <= kBufSize);

class NxOut : public AudioOut {
public:
    bool open() override
    {
        close();
        if (!sound_ok("speaker", audoutInitialize())) return false;
        if (audoutGetSampleRate() != 48000 || audoutGetChannelCount() != 2 || audoutGetPcmFormat() != PcmFormat_Int16) {
            logf("speaker format not usable: %u Hz, %u channels, format %u", audoutGetSampleRate(), audoutGetChannelCount(), unsigned(audoutGetPcmFormat()));
            audoutExit();
            return false;
        }
        for (auto& m : mem_)
            if (!m) m = static_cast<u8*>(memalign(0x1000, kBufSize));
        for (auto& m : mem_)
            if (!m) { audoutExit(); return false; }
        used_ = 0;
        up_ = sound_ok("speaker start", audoutStartAudioOut());
        if (!up_) audoutExit();
        else logf("speaker open");
        return up_;
    }
    bool write(const s16* s) override
    {
        AudioOutBuffer* b = nullptr;
        if (used_ < kCount) b = &buf_[used_], b->buffer = mem_[used_], ++used_;
        else {
            u32 n = 0;
            if (!sound_ok("speaker wait", audoutWaitPlayFinish(&b, &n, 1000000000ULL)) || !n || !b) return false;
        }
        memcpy(b->buffer, s, kFrame * 4);
        armDCacheFlush(b->buffer, kBufSize);
        b->next = nullptr;
        b->buffer_size = kBufSize;
        b->data_size = kFrame * 4;
        b->data_offset = 0;
        return sound_ok("speaker block", audoutAppendAudioOutBuffer(b));
    }
    void close() override
    {
        if (up_) {
            audoutStopAudioOut();
            audoutExit();
            up_ = false;
        }
        for (auto& m : mem_) { free(m); m = nullptr; }
    }

private:
    static constexpr u32 kCount = 3; // 60 ms
    AudioOutBuffer buf_[kCount]{};
    u8* mem_[kCount]{};
    u32 used_ = 0;
    bool up_ = false;
};

class NxIn : public AudioIn {
public:
    bool open() override
    {
        close();
        if (!sound_ok("microphone", audinInitialize())) return false;
        ch_ = audinGetChannelCount();
        if (audinGetSampleRate() != 48000 || ch_ < 1 || ch_ > 2 || audinGetPcmFormat() != PcmFormat_Int16) {
            logf("microphone format not usable: %u Hz, %u channels, format %u", audinGetSampleRate(), ch_, unsigned(audinGetPcmFormat()));
            audinExit();
            return false;
        }
        for (u32 i = 0; i < kCount; ++i) {
            mem_[i] = static_cast<u8*>(memalign(0x1000, kBufSize));
            if (!mem_[i]) { audinExit(); close(); return false; }
            memset(mem_[i], 0, kBufSize);
            armDCacheFlush(mem_[i], kBufSize);
        }
        up_ = sound_ok("microphone start", audinStartAudioIn());
        for (u32 i = 0; up_ && i < kCount; ++i) {
            buf_[i] = AudioInBuffer{};
            buf_[i].buffer = mem_[i];
            buf_[i].buffer_size = kBufSize;
            buf_[i].data_size = u64(kFrame) * 2 * ch_;
            if (!sound_ok("microphone block", audinAppendAudioInBuffer(&buf_[i]))) up_ = false;
        }
        if (!up_) { audinStopAudioIn(); audinExit(); close(); }
        else logf("microphone open, %u channels", ch_);
        return up_;
    }
    bool read(s16* mono) override
    {
        AudioInBuffer* b = nullptr;
        u32 n = 0;
        if (R_FAILED(audinWaitCaptureFinish(&b, &n, 100000000ULL)) || !n || !b) return false;
        armDCacheFlush(b->buffer, kBufSize);
        const s16* p = static_cast<const s16*>(b->buffer);
        // The number of bytes that really arrived can be smaller.
        const int have = b->data_size / 2 / ch_ < u64(kFrame) ? int(b->data_size / 2 / ch_) : kFrame;
        for (int i = 0; i < kFrame; ++i) {
            s32 sum = 0, used = 0;
            for (u32 c = 0; i < have && c < ch_; ++c)
                if (const s32 v = p[u32(i) * ch_ + c]) sum += v, ++used; // a one-ear headset fills one side only
            mono[i] = s16(used ? sum / used : 0);
        }
        b->data_size = u64(kFrame) * 2 * ch_;
        return R_SUCCEEDED(audinAppendAudioInBuffer(b));
    }
    void close() override
    {
        if (up_) {
            audinStopAudioIn();
            audinExit();
            up_ = false;
        }
        for (auto& m : mem_) { free(m); m = nullptr; }
    }

private:
    static constexpr u32 kCount = 4;
    AudioInBuffer buf_[kCount]{};
    u8* mem_[kCount]{};
    u32 ch_ = 2;
    bool up_ = false;
};

// ---- files ----

static std::string read_small(const char* path, size_t max)
{
    std::string s;
    FILE* f = fopen(path, "rb");
    if (!f) return s;
    s.resize(max);
    s.resize(fread(&s[0], 1, max, f));
    fclose(f);
    return s;
}

static std::string load_token(std::string& why)
{
    std::string raw = read_small(kToken, 512);
    if (raw.empty()) {
        why = "No bot token yet. Put it in config/discordnx/token.txt on the SD card.";
        return "";
    }
    std::string t = clean_token(raw);
    OPENSSL_cleanse(&raw[0], raw.size());
    if (t.empty()) why = "token.txt doesn't hold a bot token. Copy the token from the Bot page again.";
    return t;
}

static void load_settings(VoiceControls& c)
{
    std::string s = read_small(kSettings, 128);
    unsigned v = 0, g = 0;
    if (sscanf(s.c_str(), "volume=%u mic=%u", &v, &g) == 2) {
        c.volume = v > 200 ? 200 : v;
        c.mic_gain = g > 400 ? 400 : g;
    }
}

static std::atomic<bool> g_save;
static u64 g_save_at;

static void write_file(const char* path, const std::string& s)
{
    if (FILE* f = fopen(path, "wb")) {
        fwrite(s.data(), 1, s.size(), f);
        fclose(f);
    }
}

// ---- screenshot ----

static std::vector<u8> capture()
{
    std::vector<u8> v;
    if (hosversionBefore(9, 0, 0) || R_FAILED(capsscInitialize())) return v;
    v.resize(CAPSSC_JPEG_BUFFER_SIZE);
    u64 n = 0;
    Result rc = capsscCaptureJpegScreenShot(&n, v.data(), v.size(), ViLayerStack_Screenshot, 1000000000LL);
    capsscExit();
    if (R_FAILED(rc)) logf("screenshot failed, 0x%x", rc);
    v.resize(R_SUCCEEDED(rc) && n <= v.size() ? n : 0);
    return v;
}

// ---- requests from the app and the overlay ----

static void serve(Client& client)
{
    static constexpr int kMaxSessions = 6;
    Handle hs[1 + kMaxSessions];
    if (R_FAILED(smRegisterService(&hs[0], smEncodeName(kServiceName), false, kMaxSessions))) return;
    int n = 1;
    Handle reply = INVALID_HANDLE;
    void* tls = armGetTls();
    auto drop = [&](int i) {
        svcCloseHandle(hs[i]);
        hs[i] = hs[--n];
    };
    std::string saved_log;
    u64 log_at = 0;
    // Must not run while an answer waits in the message buffer, because file calls use that too.
    auto files = [&] {
        // Files are written between requests, also while the app keeps asking. When something crashes,
        // the last lines are the ones that matter, so the log is saved soon after it changes.
        const u64 now = now_ms();
        if (g_save && now > g_save_at) {
            g_save = false;
            char b[64];
            snprintf(b, sizeof b, "volume=%u mic=%u\n", unsigned(client.controls().volume), unsigned(client.controls().mic_gain));
            write_file(kSettings, b);
        }
        if (now > log_at) {
            log_at = now + 5000;
            try {
                std::string l = log_text();
                if (l != saved_log) {
                    write_file(kLog, l);
                    saved_log.swap(l);
                }
            }
            catch (const std::exception&) {
            }
        }
    };
    for (;;) {
        if (reply == INVALID_HANDLE) hipcMakeRequestInline(tls, .type = CmifCommandType_Invalid);
        s32 idx = -1;
        Result rc = svcReplyAndReceive(&idx, hs, n, reply, 1000000000ULL);
        const Handle replied = reply;
        reply = INVALID_HANDLE;

        if (R_VALUE(rc) == KERNELRESULT(TimedOut)) {
            files();
            continue;
        }
        if (R_VALUE(rc) == KERNELRESULT(ConnectionClosed)) {
            if (idx > 0 && idx < n) drop(idx);
            else
                for (int i = 1; i < n; ++i)
                    if (hs[i] == replied) { drop(i); break; }
            continue;
        }
        if (R_FAILED(rc)) {
            svcSleepThread(10000000LL);
            continue;
        }
        if (idx == 0) {
            Handle s;
            if (R_SUCCEEDED(svcAcceptSession(&s, hs[0]))) {
                if (n <= kMaxSessions) hs[n++] = s;
                else svcCloseHandle(s);
            }
            continue;
        }
        if (idx < 0 || idx >= n) continue;

        const HipcParsedRequest r = hipcParseRequest(tls);
        if (r.meta.type == TipcCommandType_Close) {
            hipcMakeRequestInline(tls, .type = 0);
            s32 dummy;
            svcReplyAndReceive(&dummy, nullptr, 0, hs[idx], 0);
            drop(idx);
            continue;
        }
        for (u32 i = 0; i < r.meta.num_copy_handles; ++i) svcCloseHandle(r.data.copy_handles[i]);
        for (u32 i = 0; i < r.meta.num_move_handles; ++i) svcCloseHandle(r.data.move_handles[i]);

        u32 answer = 1, len = 0;
        if (r.meta.type >= 16 && r.meta.num_send_buffers == 1 && r.meta.num_recv_buffers == 1) {
            // Read the addresses before anything else touches this memory.
            const u8* in = static_cast<const u8*>(hipcGetBufferAddress(r.data.send_buffers));
            const size_t in_len = hipcGetBufferSize(r.data.send_buffers);
            u8* out = static_cast<u8*>(hipcGetBufferAddress(r.data.recv_buffers));
            const size_t cap = hipcGetBufferSize(r.data.recv_buffers);
            const u32 cmd = r.meta.type - 16;
            if (in && out) {
                // The sender could change its memory meanwhile, so work on a copy.
                static u8 copy[8192 + 64];
                if (in_len <= sizeof copy) {
                    memcpy(copy, in, in_len);
                    size_t got = 0;
                    answer = client.handle(cmd, copy, in_len, out, cap, got);
                    len = u32(got);
                }
            }
        }
        files();
        const HipcRequest w = hipcMakeRequestInline(tls, .type = 0, .num_data_words = 3);
        w.data_words[0] = 0; // the transport worked; the answer itself follows
        w.data_words[1] = answer;
        w.data_words[2] = len;
        reply = hs[idx];
        if (client.quitting()) {
            // Everything is wound down before the answer goes out, so the caller can start the new version right after it.
            client.stop();
            smUnregisterService(smEncodeName(kServiceName));
            s32 dummy;
            svcReplyAndReceive(&dummy, nullptr, 0, reply, 0);
            return;
        }
    }
}

int main(int, char**)
{
    mkdir("sdmc:/config", 0777);
    mkdir(kDir, 0777);

    // The log of the run before stays, since it may show why that one ended.
    remove(kOldLog);
    rename(kLog, kOldLog);

    static const SocketInitConfig sock = {
        .tcp_tx_buf_size = 0x4000, .tcp_rx_buf_size = 0x4000, .tcp_tx_buf_max_size = 0, .tcp_rx_buf_max_size = 0,
        .udp_tx_buf_size = 0x2400, .udp_rx_buf_size = 0x6000, .sb_efficiency = 3, .num_bsd_sessions = 5,
        .bsd_service_type = BsdServiceType_Auto,
    };
    Result rc = socketInitialize(&sock);
    if (R_FAILED(rc)) logf("sockets unavailable, 0x%x", rc);
    if (!tls_global_init()) logf("TLS could not start");

    static NxOut out;
    static NxIn in;
    ClientConfig cfg;
    cfg.load_token = load_token;
    cfg.capture = capture;
    cfg.save_settings = [](const VoiceControls&) { g_save_at = now_ms() + 2000; g_save = true; };
    cfg.update.repo = DNX_REPO;
    cfg.update.root = "sdmc:";
    cfg.out = &out;
    cfg.in = &in;
    static Client client(cfg);
    load_settings(client.controls());
    if (swap_recover("sdmc:")) logf("finished an update that was cut off");
    logf("discordnx %s started", DNX_VERSION);
    client.start();
    serve(client);
    client.stop();
    logf("stopped");
    write_file(kLog, log_text());
    svcExitProcess(); // the system frees the rest
    return 0;
}
