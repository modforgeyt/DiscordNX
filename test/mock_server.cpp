#include "mock_server.h"
#include "json.h"
#include <algorithm>
#include <cstring>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/base64.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

namespace mock {

static const u64 kGuild = 500000000000000001ULL, kText = 600000000000000001ULL, kVoice = 600000000000000002ULL, kVoice2 = 600000000000000003ULL;

Ws::~Ws()
{
    if (ssl) SSL_free(ssl);
    if (fd >= 0) ::close(fd);
}
std::atomic<int> g_outage{0};

bool Ws::read_exact(void* p, size_t n)
{
    char* c = static_cast<char*>(p);
    while (n) {
        for (;;) {
            bool pend;
            { std::lock_guard<std::mutex> l(wm); pend = SSL_pending(ssl) > 0; }
            if (pend) break;
            pollfd pf{fd, POLLIN, 0};
            int r = poll(&pf, 1, 50);
            if (dead || r < 0 || g_outage == 1) return false;
            if (g_outage == 2) { usleep(20000); continue; }
            if (r > 0) break;
        }
        std::lock_guard<std::mutex> l(wm);
        int r = SSL_read(ssl, c, int(n));
        if (r <= 0) { dead = true; return false; }
        c += r;
        n -= size_t(r);
    }
    return true;
}
bool Ws::write_all(const std::string& s)
{
    std::lock_guard<std::mutex> l(wm);
    if (dead || g_outage == 1) return false;
    if (g_outage == 2) return true; // lost on the way
    size_t at = 0;
    while (at < s.size()) {
        int r = SSL_write(ssl, s.data() + at, int(std::min<size_t>(s.size() - at, 16000)));
        if (r <= 0) { dead = true; return false; }
        at += size_t(r);
    }
    return true;
}
void Ws::frame(int op, const std::string& s)
{
    std::string f;
    f += char(0x80 | op);
    if (s.size() < 126) f += char(s.size());
    else if (s.size() < 65536) { f += char(126); f += char(s.size() >> 8); f += char(s.size()); }
    else { f += char(127); for (int i = 7; i >= 0; --i) f += char(u64(s.size()) >> (8 * i)); }
    write_all(f + s);
}
void Ws::close(int code)
{
    if (code) {
        std::string b;
        b += char(code >> 8);
        b += char(code);
        frame(8, b);
    }
    dead = true;
    shutdown(fd, SHUT_RDWR);
}

static bssl::UniquePtr<EVP_PKEY> new_key()
{
    bssl::UniquePtr<EC_KEY> ec(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1));
    EC_KEY_generate_key(ec.get());
    bssl::UniquePtr<EVP_PKEY> k(EVP_PKEY_new());
    EVP_PKEY_set1_EC_KEY(k.get(), ec.get());
    return k;
}
static bssl::UniquePtr<X509> new_cert(EVP_PKEY* key, EVP_PKEY* signer, X509* issuer, const char* cn, bool ca)
{
    bssl::UniquePtr<X509> x(X509_new());
    X509_set_version(x.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x.get()), ca ? 1 : 2);
    X509_gmtime_adj(X509_getm_notBefore(x.get()), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x.get()), 86400);
    X509_set_pubkey(x.get(), key);
    X509_NAME* n = X509_get_subject_name(x.get());
    X509_NAME_add_entry_by_txt(n, "CN", MBSTRING_ASC, reinterpret_cast<const u8*>(cn), -1, -1, 0);
    X509_set_issuer_name(x.get(), issuer ? X509_get_subject_name(issuer) : n);
    X509V3_CTX c;
    X509V3_set_ctx(&c, issuer ? issuer : x.get(), x.get(), nullptr, nullptr, 0);
    auto add = [&](int nid, const char* v) {
        X509_EXTENSION* e = X509V3_EXT_nconf_nid(nullptr, &c, nid, v);
        X509_add_ext(x.get(), e, -1);
        X509_EXTENSION_free(e);
    };
    if (ca) { add(NID_basic_constraints, "critical,CA:TRUE"); add(NID_key_usage, "critical,keyCertSign"); }
    else add(NID_subject_alt_name, "DNS:localhost");
    X509_sign(x.get(), signer, EVP_sha256());
    return x;
}

Server::Server()
{
    auto ck = new_key(), sk = new_key();
    auto ca = new_cert(ck.get(), ck.get(), nullptr, "mock ca", true);
    auto sc = new_cert(sk.get(), ck.get(), ca.get(), "localhost", false);
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(b, ca.get());
    const u8* p;
    size_t n;
    BIO_mem_contents(b, &p, &n);
    ca_pem.assign(reinterpret_cast<const char*>(p), n);
    BIO_free(b);
    ctx_ = SSL_CTX_new(TLS_server_method());
    SSL_CTX_use_certificate(ctx_, sc.get());
    SSL_CTX_use_PrivateKey(ctx_, sk.get());

    lfd_ = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(lfd_, reinterpret_cast<sockaddr*>(&a), sizeof a);
    listen(lfd_, 32);
    socklen_t l = sizeof a;
    getsockname(lfd_, reinterpret_cast<sockaddr*>(&a), &l);
    port = ntohs(a.sin_port);
    udp_ = socket(AF_INET, SOCK_DGRAM, 0);
    a.sin_port = 0;
    bind(udp_, reinterpret_cast<sockaddr*>(&a), sizeof a);
    l = sizeof a;
    getsockname(udp_, reinterpret_cast<sockaddr*>(&a), &l);
    udp_port_ = ntohs(a.sin_port);
    next_msg_ = (u64(time(nullptr)) * 1000 - 1420070400000ULL) << 22;
    at_ = std::thread([this] { accept_loop(); });
    ut_ = std::thread([this] { udp_loop(); });
}

Server::~Server()
{
    stop_ = true;
    shutdown(lfd_, SHUT_RDWR);
    at_.join();
    ut_.join();
    {
        std::lock_guard<std::mutex> l(tm_);
        for (auto& s : socks_)
            if (auto p = s.lock()) { p->dead = true; shutdown(p->fd, SHUT_RDWR); }
    }
    for (auto& t : threads_) t.join();
    ::close(lfd_);
    ::close(udp_);
    gw_.clear();
    vc_.clear();
    SSL_CTX_free(ctx_);
}

void Server::accept_loop()
{
    while (!stop_) {
        pollfd pf{lfd_, POLLIN, 0};
        if (poll(&pf, 1, 100) <= 0) continue;
        int fd = accept(lfd_, nullptr, nullptr);
        if (fd < 0) continue;
        while (outage == 2 && !stop_) usleep(20000);
        if (outage == 1) { ::close(fd); continue; }
        std::lock_guard<std::mutex> l(tm_);
        threads_.emplace_back([this, fd] { serve(fd); });
    }
}

void Server::serve(int fd)
{
    auto w = std::make_shared<Ws>();
    w->fd = fd;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    timeval tv{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    w->ssl = SSL_new(ctx_);
    SSL_set_fd(w->ssl, fd);
    if (SSL_accept(w->ssl) != 1) { w->dead = true; return; }
    {
        std::lock_guard<std::mutex> l(tm_);
        socks_.push_back(w);
    }
    serve_http(w);
}

static std::string header(const std::string& h, const std::string& name)
{
    size_t p = h.find("\r\n" + name + ": ");
    if (p == std::string::npos) return "";
    p += name.size() + 4;
    return h.substr(p, h.find("\r\n", p) - p);
}

static std::string avatar(const Bot& b) { return b.avatar.empty() ? "null" : "\"" + b.avatar + "\""; }

void Server::serve_http(std::shared_ptr<Ws> w)
{
    while (!stop_ && !w->dead) {
        std::string h;
        char c;
        while (h.size() < 4 || h.compare(h.size() - 4, 4, "\r\n\r\n") != 0) {
            if (!w->read_exact(&c, 1)) return;
            h += c;
        }
        std::string line = h.substr(0, h.find("\r\n"));
        std::string method = line.substr(0, line.find(' '));
        std::string path = line.substr(method.size() + 1);
        path = path.substr(0, path.find(' '));
        if (header(h, "Upgrade") == "websocket") {
            std::string k = header(h, "Sec-WebSocket-Key") + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
            u8 d[20];
            SHA1(reinterpret_cast<const u8*>(k.data()), k.size(), d);
            char e[40];
            EVP_EncodeBlock(reinterpret_cast<u8*>(e), d, 20);
            w->path = path;
            w->write_all("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + std::string(e) + "\r\n\r\n");
            if (path.find("encoding=json") != std::string::npos) serve_gateway(w);
            else serve_voice(w);
            return;
        }
        if (web && path.compare(0, 5, "/api/") != 0) {
            const std::string r = web(header(h, "Host"), path, h);
            if (!r.empty()) { w->write_all(r); w->dead = true; return; }
        }
        std::string body(strtoull(header(h, "Content-Length").c_str(), nullptr, 10), 0);
        if (!body.empty() && !w->read_exact(&body[0], body.size())) return;
        std::string auth = header(h, "Authorization");
        const Bot* bot = nullptr;
        for (auto& b : bots)
            if (auth == "Bot " + b.token) bot = &b;
        {
            std::lock_guard<std::mutex> l(om);
            last_user_agent = header(h, "User-Agent");
        }
        int st = 200;
        std::string out, extra;
        auto msg = [&](u64 id, const std::string& content, const Bot& b) {
            std::string s = "{\"type\":0,\"id\":\"" + to_str(id) + "\",\"channel_id\":\"" + to_str(kText) + "\",\"content\":";
            json_quote(s, content);
            s += ",\"mentions\":[{\"id\":\"77\",\"username\":\"zoe\",\"global_name\":\"Zoe Z\"}],\"attachments\":[],\"embeds\":[],\"author\":{\"id\":\"" + to_str(b.id) + "\",\"username\":\"" + b.name + "\",\"global_name\":null,\"avatar\":" + avatar(b) + "}";
            return s;
        };
        if (!bot) { st = 401; out = "{\"message\":\"401: Unauthorized\",\"code\":0}"; }
        else if (path == "/api/v10/gateway/bot")
            out = "{\"url\":\"wss://localhost:" + to_str(port) + "\",\"session_start_limit\":{\"max_concurrency\":1,\"remaining\":999,\"reset_after\":1000,\"total\":1000},\"shards\":1}";
        else if (path == "/api/v10/guilds/" + to_str(kGuild) + "/channels") {
            out = "[{\"id\":\"600000000000000009\",\"type\":4,\"name\":\"Voice Channels\",\"position\":1,\"parent_id\":null,\"permission_overwrites\":[{\"id\":\"1\",\"type\":0}]},"
                  "{\"id\":\"600000000000000008\",\"type\":4,\"name\":\"Empty\",\"position\":2,\"parent_id\":null},"
                  "{\"id\":\"600000000000000003\",\"type\":2,\"name\":\"Second\",\"position\":1,\"parent_id\":\"600000000000000009\"},"
                  "{\"id\":\"600000000000000002\",\"type\":2,\"name\":\"General\",\"position\":0,\"parent_id\":\"600000000000000009\"},"
                  "{\"id\":\"600000000000000001\",\"type\":0,\"name\":\"general \\ud83d\\ude00\",\"position\":0,\"parent_id\":null},"
                  "{\"id\":\"600000000000000007\",\"type\":15,\"name\":\"forum\",\"position\":0,\"parent_id\":null}]";
        }
        else if (method == "GET" && path.find("/api/v10/channels/" + to_str(kText) + "/messages") == 0) {
            out = "[" + msg(next_msg_ + 2, "hi <@77> see <#600000000000000001> <:blob:123>", bots[0]) + ",\"referenced_message\":{\"id\":\"1\",\"content\":\"WRONG\",\"author\":{\"id\":\"3\",\"username\":\"wrong\"}}}," +
                  msg(next_msg_ + 1, "first \xE2\x80\xAE line\ntwo", bots[0]) + "}]";
        }
        else if (method == "POST" && path.find("/messages") != std::string::npos) {
            if (forbid_send) { st = 403; out = "{\"message\":\"Missing Permissions\",\"code\":50013}"; }
            else if (rate_limit_next > 0) {
                --rate_limit_next;
                st = 429;
                extra = "Retry-After: 1\r\nX-RateLimit-Remaining: 0\r\nX-RateLimit-Reset-After: 0.5\r\n";
                out = "{\"message\":\"You are being rate limited.\",\"retry_after\":0.5,\"global\":false}";
            }
            else {
                u64 id;
                {
                    std::lock_guard<std::recursive_mutex> l(m_);
                    id = next_msg_ += 4096;
                }
                std::string content;
                if (header(h, "Content-Type").find("multipart") == 0) last_upload = body.size();
                else json_parse(body.data(), body.size(), [&](JsonReader& r, JType t, const std::string& v) { if (t == JType::Str && r.at("content")) content = v; });
                {
                    std::lock_guard<std::mutex> l(om);
                    posted.push_back(body.substr(0, 4000));
                }
                out = msg(id, content, *bot) + "}";
                broadcast("MESSAGE_CREATE", msg(id, content, *bot) + ",\"guild_id\":\"" + to_str(kGuild) + "\"}");
            }
        }
        else { st = 404; out = "{\"message\":\"Unknown\",\"code\":10003}"; }
        // Chunked for some answers, plain length for others: both must work.
        std::string resp = "HTTP/1.1 " + to_str(u64(st)) + " X\r\nContent-Type: application/json\r\n" + extra;
        if (out.size() % 2) {
            char hx[20];
            size_t half = out.size() / 2;
            resp += "Transfer-Encoding: chunked\r\n\r\n";
            snprintf(hx, sizeof hx, "%zx\r\n", half);
            resp += hx + out.substr(0, half) + "\r\n";
            snprintf(hx, sizeof hx, "%zx\r\n", out.size() - half);
            resp += hx + out.substr(half) + "\r\n0\r\n\r\n";
        }
        else resp += "Content-Length: " + to_str(out.size()) + "\r\n\r\n" + out;
        w->write_all(resp);
    }
}

bool Server::read_msg(Ws& w, int& op, std::string& out)
{
    out.clear();
    u8 h[2];
    if (!w.read_exact(h, 2)) return false;
    op = h[0] & 15;
    u64 n = h[1] & 127;
    if (!(h[1] & 128)) { fprintf(stderr, "mock: client frame not masked\n"); abort(); }
    if (n == 126) { u8 e[2]; if (!w.read_exact(e, 2)) return false; n = rd16be(e); }
    u8 mask[4];
    if (!w.read_exact(mask, 4)) return false;
    out.resize(n);
    if (n && !w.read_exact(&out[0], n)) return false;
    for (size_t i = 0; i < n; ++i) out[i] = char(out[i] ^ mask[i & 3]);
    return op != 8;
}


std::string Server::member(const Bot& b)
{
    return "{\"nick\":null,\"user\":{\"id\":\"" + to_str(b.id) + "\",\"username\":\"" + b.name + "\",\"global_name\":\"" + b.name + " G\",\"avatar\":" + avatar(b) + "},\"mute\":false,\"deaf\":false}";
}

std::string Server::guild_create(const Bot& b)
{
    std::string s = "{\"voice_states\":[";
    bool first = true;
    for (auto& v : vstate_) {
        if (!v.second.channel) continue;
        if (!first) s += ",";
        first = false;
        s += "{\"user_id\":\"" + to_str(v.first) + "\",\"channel_id\":\"" + to_str(v.second.channel) + "\",\"self_mute\":true,\"self_deaf\":false,\"mute\":false,\"deaf\":false}";
    }
    s += "],\"padding\":[";
    for (int i = 0; i < guild_padding; ++i) s += (i ? "," : "") + std::string("{\"id\":\"900\",\"roles\":[\"1\",\"2\",\"3\"],\"topic\":\"some long topic text that nobody needs here\",\"nested\":{\"a\":[1,2,{\"b\":null}]}}");
    s += "],\"members\":[";
    first = true;
    for (auto& x : bots) {
        auto it = vstate_.find(x.id);
        if (x.id != b.id && (it == vstate_.end() || !it->second.channel)) continue;
        if (!first) s += ",";
        first = false;
        s += member(x);
    }
    return s + "],\"id\":\"" + to_str(kGuild) + "\",\"icon\":\"" + std::string(32, '9') + "\",\"name\":\"" + guild_name + "\"}";
}

void Server::serve_gateway(std::shared_ptr<Ws> w)
{
    auto c = std::make_shared<GwConn>();
    c->ws = w;
    w->text("{\"t\":null,\"s\":null,\"op\":10,\"d\":{\"heartbeat_interval\":2000,\"_trace\":[\"x\"]}}");
    int op;
    std::string m;
    static std::map<std::string, std::pair<u64, int>> sessions;
    while (!stop_ && read_msg(*w, op, m)) {
        int o = -1;
        std::string token, session, ch;
        bool ch_null = false;
        u64 intents = 0, guild = 0;
        json_parse(m.data(), m.size(), [&](JsonReader& r, JType t, const std::string& v) {
            if (r.at("op")) o = atoi(v.c_str());
            else if (r.at("d.token")) token = v;
            else if (r.at("d.session_id")) session = v;
            else if (r.at("d.intents")) intents = parse_u64(v.data(), v.size());
            else if (r.at("d.guild_id")) guild = parse_u64(v.data(), v.size());
            else if (r.at("d.channel_id")) { ch = v; ch_null = t == JType::Null; }
        });
        std::lock_guard<std::recursive_mutex> l(m_);
        if (o == 1) w->text("{\"op\":11,\"d\":null}");
        else if (o == 2) {
            ++identifies;
            const Bot* bot = nullptr;
            for (auto& b : bots) if (b.token == token) bot = &b;
            if (!bot) { w->close(4004); break; }
            if (refuse_content && (intents & 1 << 15)) { w->close(4014); break; }
            c->user = bot->id;
            c->session = "sess" + to_str(bot->id) + "_" + to_str(u64(identifies));
            sessions[c->session] = {bot->id, 0};
            gw_.push_back(c);
            w->text("{\"t\":\"READY\",\"s\":" + to_str(u64(++c->seq)) + ",\"op\":0,\"d\":{\"v\":10,\"user\":{\"id\":\"" + to_str(bot->id) + "\",\"username\":\"" + bot->name + "\",\"global_name\":null},\"session_id\":\"" + c->session +
                    "\",\"resume_gateway_url\":\"wss://localhost:" + to_str(port) + "\",\"guilds\":[{\"id\":\"" + to_str(kGuild) + "\",\"unavailable\":true}]}}");
            w->text("{\"t\":\"GUILD_CREATE\",\"s\":" + to_str(u64(++c->seq)) + ",\"op\":0,\"d\":" + guild_create(*bot) + "}");
        }
        else if (o == 6) {
            if (!sessions.count(session)) { w->text("{\"op\":9,\"d\":false}"); continue; }
            ++resumes;
            c->user = sessions[session].first;
            c->session = session;
            c->seq = 100;
            gw_.push_back(c);
            w->text("{\"t\":\"RESUMED\",\"s\":" + to_str(u64(++c->seq)) + ",\"op\":0,\"d\":{}}");
        }
        else if (o == 4) {
            VS& v = vstate_[c->user];
            u64 nc = ch_null ? 0 : parse_u64(ch.data(), ch.size());
            const bool moved = nc != v.channel;
            v.channel = nc;
            if (moved) v.session = "vs" + to_str(c->user) + "_" + to_str(next_msg_++);
            const Bot* bot = nullptr;
            for (auto& b : bots) if (b.id == c->user) bot = &b;
            broadcast("VOICE_STATE_UPDATE", "{\"guild_id\":\"" + to_str(guild) + "\",\"user_id\":\"" + to_str(c->user) + "\",\"channel_id\":" + (nc ? "\"" + to_str(nc) + "\"" : "null") +
                      ",\"session_id\":\"" + v.session + "\",\"self_mute\":false,\"self_deaf\":false,\"mute\":false,\"deaf\":false,\"member\":" + member(*bot) + "}");
            if (moved && nc) {
                v.token = "tok" + to_str(next_msg_++);
                w->text("{\"t\":\"VOICE_SERVER_UPDATE\",\"s\":" + to_str(u64(++c->seq)) + ",\"op\":0,\"d\":{\"token\":\"" + v.token + "\",\"guild_id\":\"" + to_str(guild) + "\",\"endpoint\":\"localhost:" + to_str(port) + "\"}}");
            }
            if (moved && !nc)
                if (auto x = vfind(c->user)) x->ws->close(4014);
        }
    }
    w->dead = true;
    std::lock_guard<std::recursive_mutex> l(m_);
    gw_.erase(std::remove(gw_.begin(), gw_.end(), c), gw_.end());
}

void Server::broadcast(const std::string& type, const std::string& d)
{
    std::lock_guard<std::recursive_mutex> l(m_);
    for (auto& c : gw_) c->ws->text("{\"t\":\"" + type + "\",\"s\":" + to_str(u64(++c->seq)) + ",\"op\":0,\"d\":" + d + "}");
}

void Server::kick_gateway(int x)
{
    std::lock_guard<std::recursive_mutex> l(m_);
    for (auto& c : gw_) {
        if (x == 7) c->ws->text("{\"op\":7,\"d\":null}");
        else if (x == 9) c->ws->text("{\"op\":9,\"d\":false}");
        else c->ws->close(x);
    }
}

// ---- voice ----

std::shared_ptr<Server::VConn> Server::vfind(u64 user)
{
    for (auto& v : vc_)
        if (v->user == user) return v;
    return nullptr;
}
void Server::drop_voice(u64 user, int code)
{
    std::lock_guard<std::recursive_mutex> l(m_);
    if (auto v = vfind(user)) v->ws->close(code);
}
void Server::voice_raw(u64 user, int op, const std::string& d)
{
    std::lock_guard<std::recursive_mutex> l(m_);
    if (auto v = vfind(user)) v->ws->frame(op, d);
}
void Server::set_outage(int o)
{
    outage = o;
    g_outage = o;
}
void Server::voice_move(u64 user, int code)
{
    drop_voice(user, code);
    usleep(400000); // the new address follows a moment later
    std::lock_guard<std::recursive_mutex> l(m_);
    VS& v = vstate_[user];
    v.token = "tok" + to_str(next_msg_++);
    for (auto& c : gw_)
        if (c->user == user)
            c->ws->text("{\"t\":\"VOICE_SERVER_UPDATE\",\"s\":" + to_str(u64(++c->seq)) + ",\"op\":0,\"d\":{\"token\":\"" + v.token + "\",\"guild_id\":\"" + to_str(kGuild) + "\",\"endpoint\":\"localhost:" + to_str(port) + "\"}}");
}
void Server::voice_kick(u64 user)
{
    std::lock_guard<std::recursive_mutex> l(m_);
    vstate_[user].channel = 0;
    const Bot* bot = nullptr;
    for (auto& b : bots) if (b.id == user) bot = &b;
    broadcast("VOICE_STATE_UPDATE", "{\"guild_id\":\"" + to_str(kGuild) + "\",\"user_id\":\"" + to_str(user) + "\",\"channel_id\":null,\"session_id\":\"x\",\"member\":" + member(*bot) + "}");
    drop_voice(user, 4014);
}
void Server::vtext(VConn& v, const std::string& s) { v.ws->text("{\"seq\":" + to_str(u64(++v.seq)) + "," + s.substr(1)); }
void Server::vbin(VConn& v, int op, const std::vector<u8>& b)
{
    std::string s;
    ++v.seq;
    s += char(v.seq >> 8);
    s += char(v.seq);
    s += char(op);
    s.append(b.begin(), b.end());
    v.ws->frame(2, s);
}

void Server::serve_voice(std::shared_ptr<Ws> w)
{
    auto v = std::make_shared<VConn>();
    v->ws = w;
    w->text("{\"op\":8,\"d\":{\"v\":8,\"heartbeat_interval\":1500}}");
    int op;
    std::string m;
    static std::map<std::string, std::shared_ptr<VConn>> sess;
    while (!stop_ && read_msg(*w, op, m)) {
        std::lock_guard<std::recursive_mutex> l(m_);
        if (op == 2) { on_voice_bin(v, m); continue; }
        int o = -1;
        std::string session, token;
        json_parse(m.data(), m.size(), [&](JsonReader& r, JType, const std::string& s) {
            if (r.at("op")) o = atoi(s.c_str());
            else if (r.at("d.session_id")) session = s;
            else if (r.at("d.token")) token = s;
        });
        if (o == 7) {
            auto it = sess.find(session);
            if (it == sess.end()) { w->close(4006); break; }
            ++voice_resumes;
            v = it->second;
            v->ws = w;
            vtext(*v, "{\"op\":9,\"d\":null}");
            continue;
        }
        if (o == 0) {
            sess[session] = v;
            bool ok = false;
            for (auto& s : vstate_)
                if (s.second.session == session && s.second.token == token && m.find("\"max_dave_protocol_version\":1") != std::string::npos) {
                    ok = true;
                    v->user = s.first;
                    v->channel = s.second.channel;
                }
            if (!ok) { w->close(4004); break; }
        }
        on_voice_text(v, m);
    }
    w->dead = true;
    // A cut line keeps the session for a resume; a proper leave ends it.
    for (int i = 0; i < 30 && !stop_; ++i) {
        {
            std::lock_guard<std::recursive_mutex> l(m_);
            if (v->ws != w) return; // resumed
            auto it = vstate_.find(v->user);
            if (it == vstate_.end() || it->second.channel != v->channel) break;
        }
        usleep(100000);
    }
    std::lock_guard<std::recursive_mutex> l(m_);
    if (v->ws == w && v->user) leave_room(v);
}

void Server::leave_room(std::shared_ptr<VConn> v)
{
    if (std::find(vc_.begin(), vc_.end(), v) == vc_.end()) return;
    vc_.erase(std::remove(vc_.begin(), vc_.end(), v), vc_.end());
    for (auto& o : vc_)
        if (o->channel == v->channel) vtext(*o, "{\"op\":13,\"d\":{\"user_id\":\"" + to_str(v->user) + "\"}}");
    Room& r = rooms_[v->channel];
    if (v->in_group) r.removing.push_back(v->user);
    r.adding.erase(std::remove(r.adding.begin(), r.adding.end(), v->user), r.adding.end());
    v->in_group = false;
    bool anyone = false;
    for (auto& o : vc_) anyone |= o->channel == v->channel;
    if (!anyone) rooms_.erase(v->channel);
    else next_change(v->channel);
}

void Server::on_voice_text(std::shared_ptr<VConn> v, const std::string& m)
{
    int op = -1;
    u32 ssrc = 0, tid = 0;
    std::string mode;
    u64 spk = 0;
    json_parse(m.data(), m.size(), [&](JsonReader& r, JType, const std::string& s) {
        if (r.at("op")) op = atoi(s.c_str());
        else if (r.at("d.data.mode")) mode = s;
        else if (r.at("d.ssrc")) ssrc = u32(atoll(s.c_str()));
        else if (r.at("d.speaking")) spk = u64(atoi(s.c_str()));
        else if (r.at("d.transition_id")) tid = u32(atoi(s.c_str()));
    });
    if (op == 0) {
        ++voice_identifies;
        static u32 next_ssrc = 1000;
        v->ssrc = ++next_ssrc;
        vtext(*v, "{\"op\":2,\"d\":{\"ssrc\":" + to_str(v->ssrc) + ",\"ip\":\"127.0.0.1\",\"port\":" + to_str(udp_port_) + ",\"modes\":[" +
                  (xchacha_only ? "" : "\"aead_aes256_gcm_rtpsize\",") + "\"aead_xchacha20_poly1305_rtpsize\"]}}");
        vc_.push_back(v);
    }
    else if (op == 3) v->ws->text("{\"op\":6,\"d\":{\"t\":1}}");
    else if (op == 1) {
        if (v->selected) { v->ws->close(4006); return; }
        v->selected = true;
        v->mode = mode;
        v->key.resize(32);
        RAND_bytes(v->key.data(), 32);
        v->aead.Reset();
        EVP_AEAD_CTX_init(v->aead.get(), mode == "aead_aes256_gcm_rtpsize" ? EVP_aead_aes_256_gcm() : EVP_aead_xchacha20_poly1305(), v->key.data(), 32, 16, nullptr);
        Room& r = rooms_[v->channel];
        if (!r.ext) r.ext = std::make_unique<discord::dave::test::ExternalSender>(1, v->channel);
        std::string k, ids;
        for (u8 b : v->key) k += (k.empty() ? "" : ",") + to_str(b);
        for (auto& o : vc_)
            if (o->channel == v->channel && o != v) {
                ids += (ids.empty() ? "\"" : ",\"") + to_str(o->user) + "\"";
                vtext(*o, "{\"op\":11,\"d\":{\"user_ids\":[\"" + to_str(v->user) + "\"]}}");
                if (!quiet_ids) vtext(*v, "{\"op\":5,\"d\":{\"user_id\":\"" + to_str(o->user) + "\",\"ssrc\":" + to_str(o->ssrc) + ",\"speaking\":0}}");
            }
        vtext(*v, "{\"op\":4,\"d\":{\"mode\":\"" + mode + "\",\"secret_key\":[" + k + "],\"audio_codec\":\"opus\",\"dave_protocol_version\":1}}");
        if (!ids.empty()) vtext(*v, "{\"op\":11,\"d\":{\"user_ids\":[" + ids + "]}}");
        vbin(*v, 25, r.ext->GetMarshalledExternalSender());
    }
    else if (op == 5) {
        v->spoke = true;
        if (!quiet_ids)
        for (auto& o : vc_)
            if (o->channel == v->channel && o != v)
                vtext(*o, "{\"op\":5,\"d\":{\"speaking\":" + to_str(spk) + ",\"user_id\":\"" + to_str(v->user) + "\",\"ssrc\":" + to_str(ssrc) + "}}");
    }
    else if (op == 23) {
        Room& r = rooms_[v->channel];
        if (tid == r.transition) r.ready.push_back(v->user);
        size_t members = 0;
        for (auto& o : vc_) members += o->channel == v->channel && o->in_group;
        if (tid == r.transition && r.ready.size() == members)
            for (auto& o : vc_)
                if (o->channel == v->channel && o->in_group) vtext(*o, "{\"op\":22,\"d\":{\"transition_id\":" + to_str(tid) + "}}");
    }
    else if (op == 31) {
        ++invalid_commits;
        Room& r = rooms_[v->channel];
        if (v->in_group) { r.removing.push_back(v->user); v->in_group = false; }
    }
}

// Starts the next group change when nothing is in progress.
void Server::next_change(u64 channel)
{
    Room& r = rooms_[channel];
    if (r.committing || !r.ext) return;
    std::vector<std::shared_ptr<VConn>> members, waiting;
    for (auto& v : vc_)
        if (v->channel == channel) {
            if (v->in_group) members.push_back(v);
            else if (!v->key_package.empty()) waiting.push_back(v);
        }
    r.adding.clear();
    if (members.empty()) {
        if (waiting.size() < 2) return;
        r.epoch = 0;
        r.leaves.clear();
        r.removing.clear();
        r.committing = true;
        for (auto& v : waiting) r.adding.push_back(v->user);
        for (auto& v : waiting)
            for (auto& o : waiting)
                if (o != v) vbin(*v, 27, r.ext->ProposeAdd(0, o->key_package));
        return;
    }
    if (waiting.empty() && r.removing.empty()) return;
    r.committing = true;
    std::vector<std::vector<u8>> props;
    for (u64 u : r.removing)
        for (size_t i = 0; i < r.leaves.size(); ++i)
            if (r.leaves[i] == u) props.push_back(r.ext->ProposeRemove(u32(r.epoch), u32(i)));
    for (auto& v : waiting) {
        r.adding.push_back(v->user);
        props.push_back(r.ext->ProposeAdd(u32(r.epoch), v->key_package));
    }
    for (auto& v : members)
        for (auto& p : props) vbin(*v, 27, p);
}

void Server::on_voice_bin(std::shared_ptr<VConn> v, const std::string& m)
{
    std::vector<u8> b(m.begin() + 1, m.end());
    Room& r = rooms_[v->channel];
    if (m[0] == 26) {
        v->key_package = b;
        next_change(v->channel);
        return;
    }
    if (m[0] != 28 || !r.committing) return;
    // Wait for the commit that covers every proposal, as Discord does.
    auto cw = r.ext->SplitCommitWelcome(b);
    auto msg = ::mlspp::tls::get<::mlspp::MLSMessage>(cw.first);
    auto& pub = ::mlspp::tls::var::get<::mlspp::PublicMessage>(msg.message);
    const auto auth = pub.authenticated_content();
    const auto& commit = ::mlspp::tls::var::get<::mlspp::Commit>(auth.content.content);
    const bool initial = r.leaves.empty();
    size_t want = initial ? r.adding.size() - 1 : r.adding.size() + r.removing.size();
    if (commit.proposals.size() != want || pub.authenticated_content().content.epoch != u64(r.epoch)) return;
    if (!initial && !v->in_group) return;
    r.committing = false;
    ++r.epoch;
    if (initial) r.leaves.push_back(v->user);
    for (u64 u : r.removing)
        for (auto& l : r.leaves) if (l == u) l = 0;
    r.removing.clear();
    const u16 id = initial ? 0 : ++r.transition;
    r.ready.clear();
    std::vector<u8> head = {u8(id >> 8), u8(id)};
    auto with = [&](const std::vector<u8>& x) { auto y = head; y.insert(y.end(), x.begin(), x.end()); return y; };
    // Proposal order decides the leaf; adds fill the first blank one. The initial commit's
    // additions follow the order in which its author received them.
    for (u64 u : r.adding) {
        if (initial && u == v->user) continue;
        auto it = std::find(r.leaves.begin(), r.leaves.end(), 0);
        if (it != r.leaves.end()) *it = u;
        else r.leaves.push_back(u);
    }
    for (auto& o : vc_) {
        if (o->channel != v->channel) continue;
        const bool added = std::find(r.adding.begin(), r.adding.end(), o->user) != r.adding.end() && o != v;
        if (o->in_group || o == v) { o->in_group = true; vbin(*o, 29, with(cw.first)); }
        else if (added) { o->in_group = true; vbin(*o, 30, with(cw.second)); }
        if (o->in_group) o->key_package.clear();
    }
    r.adding.clear();
    next_change(v->channel);
}

void Server::udp_loop()
{
    std::vector<u8> held;
    std::shared_ptr<VConn> held_to;
    u32 rng = 12345;
    while (!stop_) {
        pollfd pf{udp_, POLLIN, 0};
        if (poll(&pf, 1, 100) <= 0) continue;
        u8 b[2000];
        sockaddr_in a{};
        socklen_t l = sizeof a;
        ssize_t n = recvfrom(udp_, b, sizeof b, 0, reinterpret_cast<sockaddr*>(&a), &l);
        if (n <= 8 || outage) continue;
        std::lock_guard<std::recursive_mutex> g(m_);
        if (n == 74 && rd16be(b) == 1) {
            u32 ssrc = rd32be(b + 4);
            for (auto& v : vc_) if (v->ssrc == ssrc) { v->addr = a.sin_addr.s_addr; v->port = a.sin_port; }
            wr16be(b, 2);
            strcpy(reinterpret_cast<char*>(b + 8), "127.0.0.1");
            wr16be(b + 72, ntohs(a.sin_port));
            sendto(udp_, b, 74, 0, reinterpret_cast<sockaddr*>(&a), l);
            continue;
        }
        std::shared_ptr<VConn> from;
        for (auto& v : vc_) if (v->port == a.sin_port && v->addr == a.sin_addr.s_addr) from = v;
        if (!from || from->key.empty()) continue;
        u8 nonce[24] = {};
        memcpy(nonce, b + n - 4, 4);
        u8 plain[2000];
        size_t pl = 0;
        const size_t nl = from->mode == "aead_aes256_gcm_rtpsize" ? 12 : 24;
        if (rd32be(b + 8) != from->ssrc || !EVP_AEAD_CTX_open(from->aead.get(), plain, &pl, sizeof plain, nonce, nl, b + 12, size_t(n) - 16, b, 12)) {
            fprintf(stderr, "mock: undecryptable packet\n");
            continue;
        }
        ++media_frames;
        if (!from->spoke) ++early_voice;
        const bool silence = pl == 3 && plain[0] == 0xF8;
        if (!silence && !(pl > 2 && plain[pl - 1] == 0xFA && plain[pl - 2] == 0xFA)) ++plaintext_frames;
        for (auto& v : vc_) {
            if (v == from || v->channel != from->channel || !v->port || v->key.empty()) continue;
            rng = rng * 1103515245 + 12345;
            if (int(rng >> 16) % 100 < drop_percent) continue;
            // Forwarded with a header extension and padding, as real packets have.
            u8 out[2000];
            memcpy(out, b, 12);
            out[0] = 0x80 | 0x10 | 0x20;
            wr16be(out + 12, 0xBEDE);
            wr16be(out + 14, 1);
            u8 body[2000] = {0x10, 0xFF, 0, 0};
            memcpy(body + 4, plain, pl);
            size_t bl = 4 + pl;
            if (corrupt) {
                for (u32 k = rng >> 16 & 3; k; --k) { rng = rng * 1103515245 + 12345; body[(rng >> 8) % bl] = u8(rng >> 20); }
                if ((rng >> 18 & 7) == 0) bl = rng % bl + 1;
            }
            memset(body + bl, 0, 3);
            body[bl + 2] = 3;
            bl += 3;
            u8 nn[24] = {};
            ++v->nonce;
            memcpy(nn, &v->nonce, 4);
            size_t ol = 0;
            EVP_AEAD_CTX_seal(v->aead.get(), out + 16, &ol, sizeof out - 20, nn, v->mode == "aead_aes256_gcm_rtpsize" ? 12 : 24, body, bl, out, 16);
            memcpy(out + 16 + ol, nn, 4);
            size_t total = 16 + ol + 4;
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_addr.s_addr = v->addr;
            to.sin_port = v->port;
            if (reorder && held.empty() && rng >> 16 & 1) { held.assign(out, out + total); held_to = v; continue; }
            sendto(udp_, out, total, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
            if (!held.empty() && held_to == v) {
                sendto(udp_, held.data(), held.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
                held.clear();
            }
        }
    }
}

} // namespace mock
