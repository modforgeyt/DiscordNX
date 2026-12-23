// The Discord bot session: gateway, REST calls, and the state shown on screen.
#pragma once
#include "json.h"
#include "net.h"
#include "png.h"
#include "update.h"
#include "proto.h"
#include "voice.h"
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <set>

namespace dnx {

struct ClientConfig {
    std::string api_host = "discord.com";
    u16 api_port = 443;
    std::string pic_host = "cdn.discordapp.com"; // the only place pictures come from
    // Returns the bot token, or "" with a reason.
    std::function<std::string(std::string& why)> load_token;
    // Takes a JPEG of the screen. Empty on failure.
    std::function<std::vector<u8>()> capture;
    std::function<void(const VoiceControls&)> save_settings;
    AudioOut* out = nullptr;
    AudioIn* in = nullptr;
    UpdateConfig update;
    std::string version = DNX_VERSION;
};

// Accepts what people paste ("Bot xyz", spaces, line breaks). Empty when it can't be a bot token.
std::string clean_token(const std::string& raw);

class Client {
public:
    explicit Client(ClientConfig cfg);
    ~Client();
    bool start();
    void stop();
    VoiceControls& controls() { return ctl_; }

    // One request from the app or overlay. Returns 0 or an error code; never throws.
    u32 handle(u32 cmd, const u8* in, size_t in_len, u8* out, size_t cap, size_t& out_len);

    u64 voice_packets_in();
    // True once the app asked the service to stop.
    bool quitting() const { return quit_; }

private:
    // Discord names a picture by 32 hex digits, "a_" in front when it moves.
    struct PicHash {
        u8 b[16] = {};
        u8 kind = 0; // 0 none, 1 still, 2 moving
        bool operator==(const PicHash& o) const { return kind == o.kind && memcmp(b, o.b, 16) == 0; }
        static PicHash parse(const std::string& s);
        std::string text() const;
    };
    struct Guild { u64 id; std::string name; PicHash icon; };
    struct User { u64 id; std::string name; PicHash pic; };
    struct Pic {
        PicKind kind;
        u64 id;
        PicHash hash;
        PicState state;
        u64 used, retry;
        std::vector<u16> px;
    };
    struct Channel { u64 id; u64 parent; s32 pos; u8 type; std::string name; };
    struct Message { u64 id, author_id; std::string author, text; bool mine; };
    struct VState_ { u64 guild, channel, user; u8 muted, deaf; };
    struct Unread { u64 guild, channel; };
    enum class JobT { Channels, Messages, Send, Shot, Check, Install };
    struct Job { JobT t; u64 id; std::string text; };

    // Collects one message object while it streams past.
    struct MsgBuild {
        u64 id = 0, channel = 0, guild = 0, author = 0;
        int type = 0, embeds = 0, stickers = 0;
        bool has_content = false, has_author = false;
        std::string content, username, global, nick, avatar;
        std::vector<std::string> files;
        struct Mention { u64 id = 0; std::string name; bool global = false; };
        std::vector<Mention> mentions;
        void on(JsonReader& r, const char* base, JType t, const std::string& v);
    };
    struct UserBuild { u64 id = 0; std::string username, global, nick, avatar;
        std::string best() const { return !nick.empty() ? nick : !global.empty() ? global : username; } };
    struct VsBuild { u64 channel = 0, user = 0; bool mute = false, deaf = false; std::string session; };

    enum class Ev : u8 { None, Ready, Resumed, GuildCreate, GuildUpdate, GuildDelete, ChannelChange, MsgCreate,
                         MsgUpdate, MsgDelete, MsgBulk, VoiceState, VoiceServer };
    // One gateway message while it streams past.
    struct Incoming {
        int op = -1;
        s64 s = -1;
        Ev ev = Ev::None;
        bool d_true = false;
        double interval = 0;
        u64 id = 0, guild = 0, channel = 0;
        bool unavailable = false;
        std::string name, icon, session, url, token, endpoint;
        UserBuild me;
        std::vector<Guild> guilds;
        std::vector<VsBuild> vs;
        std::vector<UserBuild> users;
        std::vector<u64> ids;
        MsgBuild msg;
    };

    static void gw_main(void* p);
    static void rest_main(void* p);
    void run_gateway();
    void gateway_session(WebSocket& ws);
    void on_event(JsonReader& r, JType t, const std::string& v);
    void apply(WebSocket& ws);
    void apply_dispatch();
    void set_status(Conn c, const std::string& text);
    void toast(const std::string& text);
    bool wait_or_stop(u32 ms);

    void drop_voice();
    void voice_tick();
    void voice_reset(const std::string& why);
    void queue_gw(const std::string& s);
    std::string voice_op(u64 guild, u64 channel);

    void run_rest();
    void do_channels(u64 guild);
    void do_messages(u64 channel);
    void do_send(u64 channel, const std::string& text);
    void do_shot(u64 channel);
    void do_check(bool asked);
    void do_install();
    HttpResult api(const char* method, const std::string& path, const char* ct, const std::string& head,
                   const void* blob, size_t len, const std::string& tail, JsonReader* rd);
    std::string explain(const HttpResult& r);
    void push_job(Job j);
    Message finish(MsgBuild& b);
    void add_message(MsgBuild& b, bool update);
    void remember_user(u64 id, const std::string& name, const std::string& avatar);
    bool do_pic();
    PicState get_pic(PicKind k, u64 id, u8* px);
    std::string user_name(u64 id);
    void sort_channels(std::vector<Channel>& v);

    ClientConfig cfg_;
    VoiceControls ctl_;
    std::atomic<bool> stop_{false}, reload_{false}, quit_{false};
    Thread gw_, rest_;

    std::mutex m_; // guards everything from here to the next comment
    std::string auth_;
    u64 self_ = 0;
    std::string self_name_, status_text_, toast_text_;
    Conn conn_ = Conn::Connecting;
    u32 toast_id_ = 0;
    u32 rev_g_ = 1, rev_c_ = 1, rev_m_ = 1, rev_v_ = 1;
    std::vector<Guild> guilds_;
    std::vector<Channel> channels_;
    std::deque<Message> messages_;
    std::vector<VState_> vstates_;
    std::vector<User> users_;
    std::vector<Pic> pics_;
    std::vector<Unread> unread_;
    u64 open_guild_ = 0, open_channel_ = 0;
    bool loading_c_ = false, loading_m_ = false;
    std::vector<std::string> gwq_;
    // voice wishes and progress
    u64 want_guild_ = 0, want_channel_ = 0;
    bool want_changed_ = false;
    std::string want_name_;
    u64 last_toggle_ = 0;
    std::deque<Job> jobs_;
    bool job_running_ = false;
    Upd upd_ = Upd::Unknown;
    int upd_percent_ = 0;
    Release upd_rel_;
    u64 upd_next_ = 0;
    std::condition_variable cv_;
    std::mutex voice_mtx_; // guards the pointer below against the request thread
    std::unique_ptr<Voice> voice_;

    // gateway thread only
    Incoming in_;
    std::string gbuf_;
    std::unique_ptr<JsonReader> stream_;
    std::string gw_url_, resume_url_, session_;
    s64 seq_ = -1;
    u32 hb_interval_ = 0;
    u64 hb_next_ = 0;
    bool hb_acked_ = true, close_ws_ = false, can_resume_ = false, no_content_ = false;
    std::string v_session_, v_token_, v_endpoint_;
    u64 v_joined_guild_ = 0, v_joined_channel_ = 0, v_deadline_ = 0, v_retry_at_ = 0;
    int v_retries_ = 0;
    std::string v_lost_;           // why the last voice connection ended, while a new one may follow
    bool v_leave_first_ = false;   // a new session: clear what Discord may remember of the old call
    bool probe_now_ = false;
    bool v_probe_ = false;         // the main connection has to prove itself first

    // REST thread only
    HttpClient http_, pic_http_;
    u64 next_get_ = 0, next_post_ = 0;
};

} // namespace dnx
