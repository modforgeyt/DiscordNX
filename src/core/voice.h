// One voice call: signaling socket, UDP media, encryption, Opus and mixing.
#pragma once
#include "audio.h"
#include "dave_mgr.h"
#include "net.h"
#include <atomic>
#include <deque>
#include <map>
#include <openssl/aead.h>

struct OpusDecoder;

namespace dnx {

struct VoiceParams {
    u64 guild = 0, channel = 0, self = 0;
    std::string session, token, endpoint;
};

struct VoiceControls {
    std::atomic<bool> muted{false}, deafened{false};
    std::atomic<u32> volume{100}, mic_gain{100}; // percent
};

class Voice {
public:
    enum class Status { Connecting, Connected, Reconnecting, Rejoin, Lost, Ended }; // Lost: wait whether Discord names a new server

    Voice(VoiceParams p, VoiceControls& ctl, AudioOut* out, AudioIn* in);
    ~Voice(); // stops every thread
    bool start();

    Status status() const { return status_; }
    std::string error();
    bool e2ee() const { return dave_ && dave_->encrypted(); }
    bool sending() const { return sending_; }
    int mic_level() const { return mic_level_; }
    int mic_state() const { return mic_state_; } // 0 unknown, 1 working, 2 none
    bool user_speaking(u64 user);
    int sound_state() const { return sound_state_; } // same for the speaker
    u64 packets_in() const { return pkts_in_; }

private:
    struct Packet { u16 seq; std::vector<u8> data; };
    struct Speaker {
        u64 user = 0;
        u32 ssrc = 0;
        ::OpusDecoder* dec = nullptr;
        std::deque<Packet> q;
        bool playing = false;
        u16 next_seq = 0;
        int lost = 0;
        u64 first_ms = 0;          // arrival of the first waiting packet
        u64 last_voice = 0;        // last audible block
        std::vector<s16> pcm;      // decoded but not yet played
        ~Speaker();
    };

    static void ws_main(void* p);
    static void rx_main(void* p);
    static void tx_main(void* p);
    static void play_main(void* p);

    void run_ws();
    bool session_loop(WebSocket& ws, bool resume);
    void on_text(WebSocket& ws, const std::string& m);
    void on_bin(const std::string& m);
    bool open_udp(const std::string& ip, u16 port, u32 ssrc, std::string& ext_ip, u16& ext_port);
    bool start_media();
    void stop_media();
    void on_packet(u8* p, size_t n);
    bool mix(s32* acc);
    bool pull(Speaker& s, s16* out);
    void send_opus(const u8* opus, size_t n, u32 ts);
    void fail(Status st, const std::string& why);
    void report(const char* when);
    void queue_json(const std::string& s);
    void queue_bin(const std::vector<u8>& b);

    VoiceParams p_;
    VoiceControls& ctl_;
    AudioOut* out_;
    AudioIn* in_;
    std::unique_ptr<DaveMgr> dave_;
    std::atomic<bool> stop_{false}, media_stop_{false};
    std::atomic<Status> status_{Status::Connecting};
    std::mutex err_mtx_;
    std::string err_;

    // signaling
    std::string in_msg_;
    bool too_big_ = false;
    std::mutex send_mtx_;
    std::deque<std::pair<bool, std::string>> sendq_;
    u32 hb_interval_ = 0;
    u64 hb_next_ = 0;
    bool hb_acked_ = true, ready_ = false, fatal_ = false, resumed_ok_ = false;
    int seq_ = -1;
    std::string mode_;

    // media
    int udp_ = -1;
    u32 ssrc_ = 0;
    std::mutex aead_mtx_;
    bssl::ScopedEVP_AEAD_CTX aead_;
    bool aead_ok_ = false, aes_ = true;
    std::mutex spk_mtx_;
    std::map<u32, std::unique_ptr<Speaker>> speakers_; // by ssrc
    std::map<u32, u64> ssrc_user_;
    std::atomic<bool> sending_{false};
    std::atomic<int> mic_level_{0}, mic_state_{0}, sound_state_{0};
    std::atomic<bool> announced_{false}; // Discord was told that we speak; no voice may go out before
    std::atomic<bool> heal_{false};
    std::atomic<u32> n_rx_{0}, n_foreign_{0}, n_locked_{0}, n_tx_{0}, n_send_fail_{0};
    u32 locked_run_ = 0;
    u64 locked_since_ = 0, next_guess_ = 0;
    std::atomic<u64> pkts_in_{0};
    u16 rtp_seq_ = 0;
    u32 nonce_ = 0;
    Thread ws_th_, rx_th_, tx_th_, play_th_;
};

} // namespace dnx
