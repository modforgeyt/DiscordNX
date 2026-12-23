// A small stand-in for Discord: REST API, gateway, voice gateway with DAVE, and media relay.
#pragma once
#include "util.h"
#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <openssl/ssl.h>
#include <openssl/aead.h>
#include "external_sender.h"

namespace mock {
using namespace dnx;

struct Ws { // server side of one TLS socket
    int fd = -1;
    SSL* ssl = nullptr;
    std::mutex wm;
    std::string path;
    std::atomic<bool> dead{false};
    bool read_exact(void* p, size_t n);
    bool write_all(const std::string& s);
    void frame(int op, const std::string& s);
    void text(const std::string& s) { frame(1, s); }
    void close(int code);
    ~Ws();
};

struct Bot { u64 id; std::string token, name, avatar = ""; };

class Server {
public:
    Server();
    ~Server();
    u16 port = 0;
    std::string ca_pem;
    std::vector<Bot> bots;
    std::string guild_name = "Test \\\"Server\\\""; // as JSON

    // knobs
    std::atomic<int> rate_limit_next{0};      // answer the next n POSTs with 429
    std::atomic<bool> refuse_content{false};  // close 4014 when message text is asked for
    std::atomic<int> guild_padding{0};        // extra members in the server payload
    std::atomic<int> drop_percent{0};         // media loss
    std::atomic<bool> reorder{false};
    std::atomic<bool> xchacha_only{false};
    std::atomic<bool> forbid_send{false};
    std::atomic<bool> quiet_ids{false};       // never say whose sound it is
    std::atomic<bool> stale_keys{false};      // hand over welcome messages that nobody can use
    std::atomic<int> outage{0};               // 1: connections cut and refused, 2: nothing gets through in either direction
    std::atomic<int> early_voice{0};          // packets sent before saying so, for which Discord hangs up
    std::atomic<bool> corrupt{false};         // damage frames as a hostile participant could

    // observations
    std::atomic<int> identifies{0}, resumes{0}, voice_identifies{0}, voice_resumes{0}, invalid_commits{0}, plaintext_frames{0}, media_frames{0};
    std::atomic<size_t> last_upload{0};
    std::mutex om;
    std::vector<std::string> posted; // bodies
    std::string last_user_agent;
    // Answers requests outside Discord's API: a whole raw response, or "" to go on as usual.
    std::function<std::string(const std::string& host, const std::string& path, const std::string& head)> web;

    void broadcast(const std::string& type, const std::string& d);
    void kick_gateway(int code_or_op); // op 7 or op 9, or a close code
    void drop_voice(u64 user, int code); // 0: cut the socket without a close message
    void voice_kick(u64 user);
    void set_outage(int o);
    void voice_move(u64 user, int code);  // the call goes on at a new server
    void voice_raw(u64 user, int op, const std::string& data);

private:
    struct GwConn { std::shared_ptr<Ws> ws; u64 user = 0; int seq = 0; std::string session; };
    struct VConn {
        std::shared_ptr<Ws> ws;
        u64 user = 0, channel = 0;
        u32 ssrc = 0;
        int seq = -1;
        std::vector<u8> key;
        std::string mode;
        bssl::ScopedEVP_AEAD_CTX aead;
        u32 nonce = 0;
        bool selected = false, spoke = false;
        u32 addr = 0; u16 port = 0;
        std::vector<u8> key_package;
        bool in_group = false;
    };
    struct Room {
        std::unique_ptr<discord::dave::test::ExternalSender> ext;
        int epoch = 0;
        std::vector<u64> leaves; // user per leaf, 0 blank
        bool committing = false;
        std::vector<u64> adding, removing;
        u16 transition = 0;
        std::vector<u64> ready;
        std::vector<std::vector<u8>> held;
    };

    void accept_loop();
    void serve(int fd);
    void serve_http(std::shared_ptr<Ws> w);
    void serve_gateway(std::shared_ptr<Ws> w);
    void serve_voice(std::shared_ptr<Ws> w);
    void udp_loop();
    void on_voice_text(std::shared_ptr<VConn> v, const std::string& m);
    void on_voice_bin(std::shared_ptr<VConn> v, const std::string& m);
    void vtext(VConn& v, const std::string& s);
    void vbin(VConn& v, int op, const std::vector<u8>& b);
    void next_change(u64 channel);
    void leave_room(std::shared_ptr<VConn> v);
    bool read_msg(Ws& w, int& op, std::string& out);
    std::string guild_create(const Bot& b);
    std::string member(const Bot& b);
    std::shared_ptr<VConn> vfind(u64 user);

    SSL_CTX* ctx_ = nullptr;
    int lfd_ = -1, udp_ = -1;
    u16 udp_port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread at_, ut_;
    std::mutex tm_;
    std::list<std::thread> threads_;
    std::list<std::weak_ptr<Ws>> socks_;
    std::recursive_mutex m_;
    std::vector<std::shared_ptr<GwConn>> gw_;
    std::vector<std::shared_ptr<VConn>> vc_;
    std::map<u64, Room> rooms_;
    struct VS { u64 channel; std::string session, token; };
    std::map<u64, VS> vstate_;
    u64 next_msg_ = 0;
};

} // namespace mock
