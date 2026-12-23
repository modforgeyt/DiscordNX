#include "client.h"
#include <algorithm>
#include <cstring>
#include <openssl/mem.h>
#include <openssl/rand.h>

namespace dnx {

static constexpr size_t kMaxGuilds = 200;
static constexpr size_t kMaxChannels = 500;
static constexpr size_t kMaxMessages = 50;
static constexpr size_t kMaxVStates = 600;
static constexpr size_t kMaxUsers = 600;
static constexpr size_t kMaxUnread = 200;
static constexpr size_t kMaxText = 2400;      // bytes of one message kept for the screen
static constexpr size_t kSmall = 16 * 1024;   // gateway messages up to this size are read twice
static constexpr u32 kApiVersion = 10;

std::string clean_token(const std::string& raw)
{
    size_t a = 0, b = raw.size();
    if (raw.compare(0, 3, "\xEF\xBB\xBF") == 0) a = 3;
    auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"'; };
    while (a < b && sp(raw[a])) ++a;
    if (raw.compare(a, 4, "Bot ") == 0) a += 4;
    while (a < b && sp(raw[a])) ++a;
    size_t e = a;
    while (e < b && !sp(raw[e])) ++e;
    std::string t = raw.substr(a, e - a);
    if (t.size() < 40 || t.size() > 200 || std::count(t.begin(), t.end(), '.') != 2) return "";
    for (char c : t)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) return "";
    return t;
}

Client::Client(ClientConfig cfg) : cfg_(std::move(cfg))
{
    http_.set_host(cfg_.api_host, cfg_.api_port);
    pic_http_.set_host(cfg_.pic_host, cfg_.api_port);
}

Client::~Client() { stop(); }

bool Client::start()
{
    return gw_.start(gw_main, this, 64 * 1024, 0x2F) && rest_.start(rest_main, this, 64 * 1024, 0x30);
}

void Client::stop()
{
    {
        Lock l(m_);
        stop_ = true;
    }
    cv_.notify_all();
    gw_.join();
    rest_.join();
}

void Client::set_status(Conn c, const std::string& text)
{
    Lock l(m_);
    conn_ = c;
    status_text_ = text;
}

void Client::toast(const std::string& text)
{
    Lock l(m_);
    toast_text_ = text;
    ++toast_id_;
}

bool Client::wait_or_stop(u32 ms)
{
    const u64 end = now_ms() + ms;
    while (!stop_ && !reload_ && now_ms() < end) sleep_ms(50);
    return stop_ || reload_;
}

void Client::queue_gw(const std::string& s)
{
    Lock l(m_);
    if (gwq_.size() < 32) gwq_.push_back(s);
}

// ---- names and messages ----

Client::PicHash Client::PicHash::parse(const std::string& s)
{
    PicHash h;
    const size_t at = s.compare(0, 2, "a_") == 0 ? 2 : 0;
    if (s.size() != at + 32) return h;
    for (size_t i = 0; i < 32; ++i) {
        const char c = s[at + i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return PicHash{};
        h.b[i / 2] = u8(h.b[i / 2] << 4 | v);
    }
    h.kind = at ? 2 : 1;
    return h;
}

std::string Client::PicHash::text() const
{
    std::string s = kind == 2 ? "a_" : "";
    for (u8 x : b) { s += "0123456789abcdef"[x >> 4]; s += "0123456789abcdef"[x & 15]; }
    return s;
}

void Client::remember_user(u64 id, const std::string& name, const std::string& avatar)
{
    if (!id || name.empty()) return;
    std::string n = utf8_clean(name.data(), name.size(), false);
    utf8_cut(n, 60);
    if (n.empty()) return;
    for (auto& u : users_)
        if (u.id == id) { u.name = n; u.pic = PicHash::parse(avatar); return; }
    if (users_.size() >= kMaxUsers) {
        // forget someone who isn't in a call
        for (auto it = users_.begin(); it != users_.end(); ++it) {
            u64 uid = it->id;
            if (std::none_of(vstates_.begin(), vstates_.end(), [&](const VState_& v) { return v.user == uid; })) {
                users_.erase(it);
                break;
            }
        }
        if (users_.size() >= kMaxUsers) return;
    }
    users_.push_back({id, n, PicHash::parse(avatar)});
}

std::string Client::user_name(u64 id)
{
    for (auto& u : users_)
        if (u.id == id) return u.name;
    return "Someone";
}

void Client::MsgBuild::on(JsonReader& r, const char* base, JType t, const std::string& v)
{
    if (t == JType::Str) {
        if (r.at(base, "id")) id = parse_u64(v.data(), v.size());
        else if (r.at(base, "channel_id")) channel = parse_u64(v.data(), v.size());
        else if (r.at(base, "guild_id")) guild = parse_u64(v.data(), v.size());
        else if (r.at(base, "content")) { content = v; has_content = true; }
        else if (r.at(base, "author.id")) { author = parse_u64(v.data(), v.size()); has_author = true; }
        else if (r.at(base, "author.username")) username = v;
        else if (r.at(base, "author.global_name")) global = v;
        else if (r.at(base, "author.avatar")) avatar = v.substr(0, 40);
        else if (r.at(base, "member.nick")) nick = v;
        else if (r.at(base, "attachments.#.filename")) { if (files.size() < 4) files.push_back(v.substr(0, 60)); }
        else if (!mentions.empty()) {
            Mention& m = mentions.back();
            if (r.at(base, "mentions.#.id")) m.id = parse_u64(v.data(), v.size());
            else if (r.at(base, "mentions.#.global_name")) { m.name = v; m.global = true; }
            else if (r.at(base, "mentions.#.username") && !m.global) m.name = v;
        }
    }
    else if (t == JType::Num) {
        if (r.at(base, "type")) type = atoi(v.c_str());
    }
    else if (t == JType::ObjBegin) {
        if (r.at(base, "embeds.#")) ++embeds;
        else if (r.at(base, "sticker_items.#")) ++stickers;
        else if (r.at(base, "mentions.#") && mentions.size() < 10) mentions.emplace_back();
    }
}

Client::Message Client::finish(MsgBuild& b)
{
    Message m;
    m.id = b.id;
    m.author_id = b.author;
    m.mine = b.author == self_;
    std::string a = !b.nick.empty() ? b.nick : !b.global.empty() ? b.global : b.username;
    m.author = utf8_clean(a.data(), a.size(), false);
    utf8_cut(m.author, 60);
    if (m.author.empty()) m.author = "Someone";
    remember_user(b.author, m.author, b.avatar);

    // Turn <@id>, <#id>, <:name:id> and <t:...> into something readable.
    std::string t;
    const std::string& c = b.content;
    for (size_t i = 0; i < c.size();) {
        size_t e;
        if (c[i] == '<' && i + 2 < c.size() && (e = c.find('>', i)) != std::string::npos && e - i < 80) {
            std::string in = c.substr(i + 1, e - i - 1);
            std::string rep;
            if (in[0] == '@' && in.size() > 1) {
                if (in[1] == '&') rep = "@role";
                else {
                    size_t s = in[1] == '!' ? 2 : 1;
                    u64 id = parse_u64(in.data() + s, in.size() - s);
                    if (id) {
                        rep = "@someone";
                        for (auto& mm : b.mentions)
                            if (mm.id == id && !mm.name.empty()) rep = "@" + mm.name;
                    }
                }
            }
            else if (in[0] == '#') {
                u64 id = parse_u64(in.data() + 1, in.size() - 1);
                if (id) {
                    rep = "#channel";
                    for (auto& ch : channels_)
                        if (ch.id == id) rep = "#" + ch.name;
                }
            }
            else if (in[0] == ':' || in.compare(0, 2, "a:") == 0) {
                size_t s = in.find(':'), f = in.find(':', s + 1);
                if (f != std::string::npos) rep = in.substr(s, f - s + 1);
            }
            if (!rep.empty()) {
                t += rep;
                i = e + 1;
                continue;
            }
        }
        t += c[i++];
    }
    m.text = utf8_clean(t.data(), t.size(), true);
    if (m.text.size() > kMaxText) {
        utf8_cut(m.text, kMaxText);
        m.text += "...";
    }
    auto line = [&](const std::string& s) {
        if (!m.text.empty()) m.text += '\n';
        m.text += s;
    };
    for (auto& f : b.files) line("[file: " + utf8_clean(f.data(), f.size(), false) + "]");
    if (b.stickers) line("[sticker]");
    if (b.embeds && b.content.empty()) line("[embed]");
    if (m.text.empty()) {
        if (b.type == 7) m.text = "joined the server";
        else if (b.type != 0 && b.type != 19) m.text = "[system message]";
        else m.text = no_content_ ? "[text hidden: turn on Message Content Intent for the bot]" : "[no text]";
    }
    return m;
}

void Client::add_message(MsgBuild& b, bool update)
{
    // caller holds m_
    if (!b.id) return;
    if (b.channel != open_channel_) {
        if (update || b.author == self_ || !b.guild) return;
        for (auto& u : unread_)
            if (u.channel == b.channel) return;
        if (b.guild == open_guild_ && !channels_.empty() &&
            std::none_of(channels_.begin(), channels_.end(), [&](const Channel& c) { return c.id == b.channel; }))
            return; // a thread or another place this app can't open
        if (unread_.size() >= kMaxUnread) unread_.erase(unread_.begin());
        unread_.push_back({b.guild, b.channel});
        ++rev_g_;
        if (b.guild == open_guild_) ++rev_c_;
        return;
    }
    if (update) {
        if (!b.has_author) return; // embed-only updates carry no text
        for (auto& m : messages_)
            if (m.id == b.id) { m = finish(b); ++rev_m_; }
        return;
    }
    for (auto& m : messages_)
        if (m.id == b.id) return;
    messages_.push_back(finish(b));
    while (messages_.size() > kMaxMessages) messages_.pop_front();
    ++rev_m_;
}

// ---- gateway ----

void Client::gw_main(void* p)
{
    Client* c = static_cast<Client*>(p);
    while (!c->stop_) {
        try {
            c->run_gateway();
        }
        catch (const std::exception& e) {
            logf("gateway exception %.80s", e.what());
            c->can_resume_ = false;
            c->drop_voice();
            c->set_status(Conn::Failed, "Out of memory. Trying again...");
            c->wait_or_stop(10000);
        }
    }
    c->drop_voice();
}

void Client::run_gateway()
{
    // Someone in a call is waiting, so the pauses between tries stay short.
    auto patience = [this] { Lock l(m_); return want_channel_ ? 3 : 6; };
    int fails = 0;
    while (!stop_) {
        if (reload_) {
            voice_reset("");
            Lock l(m_);
            reload_ = false;
            can_resume_ = no_content_ = false;
            auth_.clear();
            guilds_.clear();
            channels_.clear();
            messages_.clear();
            vstates_.clear();
            unread_.clear();
            open_guild_ = open_channel_ = 0;
            loading_c_ = loading_m_ = false;
            ++rev_g_, ++rev_c_, ++rev_m_, ++rev_v_;
            fails = 0;
        }
        bool have;
        {
            Lock l(m_);
            have = !auth_.empty();
        }
        if (!have) {
            std::string why, tok = cfg_.load_token ? cfg_.load_token(why) : "";
            if (tok.empty()) {
                voice_reset("");
                set_status(Conn::NoToken, why.empty() ? "No bot token yet" : why);
                while (!stop_ && !reload_) sleep_ms(100);
                continue;
            }
            Lock l(m_);
            auth_ = "Bot " + tok;
            OPENSSL_cleanse(&tok[0], tok.size());
        }
        set_status(Conn::Connecting, fails ? "Reconnecting to Discord..." : "Connecting to Discord...");
        std::string url = can_resume_ && !resume_url_.empty() ? resume_url_ : "";
        bool fatal = false;
        if (url.empty()) {
            // The address and the daily login allowance come from the API.
            int left = 1;
            double reset_ms = 0;
            HttpClient h; // short-lived: this thread must not share the other thread's connection
            h.set_host(cfg_.api_host, cfg_.api_port);
            std::string auth;
            {
                Lock l(m_);
                auth = auth_;
            }
            JsonReader r([&](JsonReader& j, JType t, const std::string& v) {
                if (t == JType::Str && j.at("url")) url = v;
                else if (t == JType::Num && j.at("session_start_limit.remaining")) left = atoi(v.c_str());
                else if (t == JType::Num && j.at("session_start_limit.reset_after")) reset_ms = atof(v.c_str());
            });
            HttpResult res = h.request("GET", "/api/v" + to_str(kApiVersion) + "/gateway/bot", auth, nullptr, "", nullptr, 0, "",
                                       [&](const char* p, size_t n) { r.feed(p, n); }, &stop_);
            if (res.status == 401) {
                set_status(Conn::Failed, "Discord rejected the bot token. Check the token file, then choose Reconnect");
                fatal = true;
            }
            else if (res.status != 200 || url.empty()) {
                std::string why = res.status == 0 ? h.error() : res.status == 429 ? "Discord asked us to slow down" : "Discord has a problem (" + to_str(u64(res.status)) + ")";
                set_status(Conn::Connecting, why + ". Trying again...");
                logf("gateway address: status %d", res.status);
                url.clear();
                ++fails;
                u32 w = u32(1000 << std::min(fails, patience()));
                if (res.retry_after * 1000 > w) w = res.retry_after < 3600 ? u32(res.retry_after * 1000) : 3600000;
                wait_or_stop(w);
                continue;
            }
            else if (left <= 0) {
                set_status(Conn::Failed, "This bot has used up today's logins. Try again later");
                wait_or_stop(reset_ms > 0 && reset_ms < 86400000 ? u32(reset_ms) : 3600000);
                continue;
            }
            can_resume_ = false;
        }
        if (fatal) {
            while (!stop_ && !reload_) sleep_ms(100);
            continue;
        }
        std::string host, path;
        u16 port;
        WebSocket ws;
        int code = 0;
        const u64 t0 = now_ms();
        if (split_url(url, host, port, path) && ws.connect(host, port, "/?v=" + to_str(kApiVersion) + "&encoding=json", &stop_)) {
            gateway_session(ws);
            code = ws.close_code();
            ws.close(stop_ || reload_ ? 1000 : 4000);
        }
        else {
            set_status(Conn::Connecting, (ws.error().empty() ? "Could not reach Discord" : ws.error()) + ". Trying again...");
            can_resume_ = false;
        }
        stream_.reset();
        gbuf_.clear();
        gbuf_.shrink_to_fit();
        in_ = Incoming();
        if (stop_) break;
        logf("gateway closed, code %d", code);
        if (now_ms() - t0 > 60000) fails = 0;
        ++fails;
        switch (code) {
        case 4004:
            set_status(Conn::Failed, "Discord rejected the bot token. Check the token file, then choose Reconnect");
            fatal = true;
            break;
        case 4014:
            if (!no_content_) { // chat still works in part, and calls work fully, without it
                no_content_ = true;
                can_resume_ = false;
                toast("Turn on Message Content Intent for the bot to see message text");
                continue;
            }
            set_status(Conn::Failed, "Discord refused what this bot asked for (intents)");
            fatal = true;
            break;
        case 4010:
        case 4011:
        case 4012:
        case 4013:
            set_status(Conn::Failed, "Discord refused the connection (" + to_str(u64(code)) + ")");
            fatal = true;
            break;
        case 4007:
        case 4009: can_resume_ = false; break;
        default: break;
        }
        if (fatal) {
            voice_reset("");
            while (!stop_ && !reload_) sleep_ms(100);
            continue;
        }
        u8 rnd = 0;
        RAND_bytes(&rnd, 1);
        const u32 base = u32(1000 << std::min(fails - 1, patience()));
        // keep an ongoing call alive while the main connection comes back
        const u64 end = now_ms() + base + rnd * 4u;
        while (now_ms() < end && !stop_ && !reload_) {
            voice_tick();
            sleep_ms(50);
        }
    }
}

void Client::gateway_session(WebSocket& ws)
{
    hb_interval_ = 0;
    hb_acked_ = true;
    probe_now_ = false;
    close_ws_ = false;
    in_ = Incoming();
    const u64 began = now_ms();

    auto handler = [this](JsonReader& r, JType t, const std::string& v) { on_event(r, t, v); };
    bool bad = false;
    auto data = [&](bool text, bool first, bool last, const char* p, size_t n) {
        if (first) {
            in_ = Incoming();
            gbuf_.clear();
            stream_.reset();
            bad = false;
        }
        if (!text || bad) return;
        if (!stream_ && gbuf_.size() + n <= kSmall) {
            gbuf_.append(p, n);
            if (!last) return;
            // First pass finds the kind of message, second pass reads it.
            json_parse(gbuf_.data(), gbuf_.size(), [this](JsonReader& r, JType t, const std::string& v) {
                if (r.depth() == 1) on_event(r, t, v);
            });
            if (!json_parse(gbuf_.data(), gbuf_.size(), handler)) return;
            apply(ws);
            return;
        }
        if (!stream_) {
            stream_ = std::make_unique<JsonReader>(handler);
            bad = !stream_->feed(gbuf_.data(), gbuf_.size());
            gbuf_.clear();
            gbuf_.shrink_to_fit();
        }
        if (!bad) bad = !stream_->feed(p, n);
        if (last) {
            if (!bad && stream_->done()) apply(ws);
            stream_.reset();
        }
    };

    while (!stop_ && !reload_ && !close_ws_) {
        std::vector<std::string> q;
        {
            Lock l(m_);
            if (conn_ == Conn::Online) q.swap(gwq_);
        }
        for (auto& s : q)
            if (!ws.send_text(s)) return;
        if (!ws.poll(50, data)) return;
        const u64 t = now_ms();
        if (probe_now_ && hb_interval_ && hb_acked_) { // ask for a sign of life now, and expect it soon
            probe_now_ = false;
            hb_acked_ = false;
            hb_next_ = t + 8000;
            if (!ws.send_text("{\"op\":1,\"d\":" + (seq_ < 0 ? std::string("null") : std::to_string(seq_)) + "}")) return;
        }
        if (hb_interval_ && t >= hb_next_) {
            if (!hb_acked_) { logf("gateway heartbeat lost"); return; }
            hb_acked_ = false;
            hb_next_ = t + hb_interval_;
            if (!ws.send_text("{\"op\":1,\"d\":" + (seq_ < 0 ? std::string("null") : std::to_string(seq_)) + "}")) return;
        }
        if (!hb_interval_ && t - began > 15000) return;
        voice_tick();
    }
}

void Client::on_event(JsonReader& r, JType t, const std::string& v)
{
    Incoming& x = in_;
    if (r.depth() == 1) {
        if (t == JType::Num && r.at("op")) x.op = atoi(v.c_str());
        else if (t == JType::Num && r.at("s")) x.s = s64(parse_u64(v.data(), v.size()));
        else if (t == JType::True && r.at("d")) x.d_true = true;
        else if (t == JType::Str && r.at("t")) {
            static const struct { const char* n; Ev e; } names[] = {
                {"READY", Ev::Ready}, {"RESUMED", Ev::Resumed}, {"GUILD_CREATE", Ev::GuildCreate},
                {"GUILD_UPDATE", Ev::GuildUpdate}, {"GUILD_DELETE", Ev::GuildDelete}, {"CHANNEL_CREATE", Ev::ChannelChange},
                {"CHANNEL_UPDATE", Ev::ChannelChange}, {"CHANNEL_DELETE", Ev::ChannelChange},
                {"MESSAGE_CREATE", Ev::MsgCreate}, {"MESSAGE_UPDATE", Ev::MsgUpdate}, {"MESSAGE_DELETE", Ev::MsgDelete},
                {"MESSAGE_DELETE_BULK", Ev::MsgBulk}, {"VOICE_STATE_UPDATE", Ev::VoiceState}, {"VOICE_SERVER_UPDATE", Ev::VoiceServer}};
            x.ev = Ev::None;
            for (auto& n : names)
                if (v == n.n) x.ev = n.e;
        }
        return;
    }
    if (x.op == 10) {
        if (t == JType::Num && r.at("d.heartbeat_interval")) x.interval = atof(v.c_str());
        return;
    }
    if (x.op != 0) return;
    const bool str = t == JType::Str;
    auto num = [&] { return parse_u64(v.data(), v.size()); };
    auto vstate = [&](const char* base, VsBuild& s) {
        if (str && r.at(base, "channel_id")) s.channel = num();
        else if (str && r.at(base, "user_id")) s.user = num();
        else if (str && r.at(base, "session_id")) s.session = v;
        else if (t == JType::True && (r.at(base, "mute") || r.at(base, "self_mute"))) s.mute = true;
        else if (t == JType::True && (r.at(base, "deaf") || r.at(base, "self_deaf"))) s.deaf = true;
    };
    auto member = [&](const char* base, UserBuild& u) {
        if (!str) return;
        if (r.at(base, "user.id")) u.id = num();
        else if (r.at(base, "user.username")) u.username = v;
        else if (r.at(base, "user.global_name")) u.global = v;
        else if (r.at(base, "user.avatar")) u.avatar = v.substr(0, 40);
        else if (r.at(base, "nick")) u.nick = v;
    };
    switch (x.ev) {
    case Ev::Ready:
        if (str && r.at("d.user.id")) x.me.id = num();
        else if (str && r.at("d.user.username")) x.me.username = v;
        else if (str && r.at("d.user.global_name")) x.me.global = v;
        else if (str && r.at("d.user.avatar")) x.me.avatar = v.substr(0, 40);
        else if (str && r.at("d.session_id")) x.session = v;
        else if (str && r.at("d.resume_gateway_url")) x.url = v;
        else if (str && r.at("d.guilds.#.id") && x.guilds.size() < kMaxGuilds) x.guilds.push_back({num(), "", {}});
        break;
    case Ev::GuildCreate:
    case Ev::GuildUpdate:
    case Ev::GuildDelete:
        if (str && r.at("d.id")) x.id = num();
        else if (str && r.at("d.name")) x.name = v;
        else if (str && r.at("d.icon")) x.icon = v.substr(0, 40);
        else if (t == JType::True && r.at("d.unavailable")) x.unavailable = true;
        else if (x.ev != Ev::GuildCreate) break;
        else if (r.under("d.voice_states")) {
            if (t == JType::ObjBegin && r.at("d.voice_states.#") && x.vs.size() < kMaxVStates) x.vs.emplace_back();
            else if (!x.vs.empty()) vstate("d.voice_states.#", x.vs.back());
        }
        else if (r.under("d.members")) {
            if (t == JType::ObjBegin && r.at("d.members.#")) {
                // keep the list short while it streams past; most members aren't in a call
                if (x.users.size() < kMaxUsers) x.users.emplace_back();
            }
            else if (!x.users.empty()) member("d.members.#", x.users.back());
        }
        break;
    case Ev::ChannelChange:
        if (str && r.at("d.guild_id")) x.guild = num();
        break;
    case Ev::MsgCreate:
    case Ev::MsgUpdate: x.msg.on(r, "d", t, v); break;
    case Ev::MsgDelete:
        if (str && r.at("d.id")) x.id = num();
        else if (str && r.at("d.channel_id")) x.channel = num();
        break;
    case Ev::MsgBulk:
        if (str && r.at("d.ids.#") && x.ids.size() < 100) x.ids.push_back(num());
        else if (str && r.at("d.channel_id")) x.channel = num();
        break;
    case Ev::VoiceState:
        if (x.vs.empty()) { x.vs.emplace_back(); x.users.emplace_back(); }
        if (str && r.at("d.guild_id")) x.guild = num();
        vstate("d", x.vs[0]);
        member("d.member", x.users[0]);
        break;
    case Ev::VoiceServer:
        if (str && r.at("d.token")) x.token = v;
        else if (str && r.at("d.guild_id")) x.guild = num();
        else if (str && r.at("d.endpoint")) x.endpoint = v;
        break;
    default: break;
    }
}

void Client::apply(WebSocket& ws)
{
    Incoming& x = in_;
    if (x.op == 0) {
        if (x.s >= 0) seq_ = x.s;
        apply_dispatch();
        return;
    }
    if (x.op == 11) hb_acked_ = true;
    else if (x.op == 1) {
        ws.send_text("{\"op\":1,\"d\":" + (seq_ < 0 ? std::string("null") : std::to_string(seq_)) + "}");
    }
    else if (x.op == 7) {
        close_ws_ = true;
    }
    else if (x.op == 9) {
        can_resume_ = x.d_true;
        close_ws_ = true;
    }
    else if (x.op == 10) {
        hb_interval_ = x.interval >= 1000 && x.interval < 600000 ? u32(x.interval) : 41250;
        u8 j = 0;
        RAND_bytes(&j, 1);
        hb_next_ = now_ms() + u64(hb_interval_) * j / 256;
        std::string tok;
        {
            Lock l(m_);
            tok = auth_.size() > 4 ? auth_.substr(4) : "";
        }
        std::string s;
        if (can_resume_ && !session_.empty()) {
            s = "{\"op\":6,\"d\":{\"token\":";
            json_quote(s, tok);
            s += ",\"session_id\":";
            json_quote(s, session_);
            s += ",\"seq\":" + std::to_string(seq_) + "}}";
        }
        else {
            seq_ = -1;
            // servers, voice states, messages, message text
            const u32 intents = 1u << 0 | 1u << 7 | 1u << 9 | (no_content_ ? 0u : 1u << 15);
            s = "{\"op\":2,\"d\":{\"token\":";
            json_quote(s, tok);
            s += ",\"intents\":" + to_str(intents) +
                 ",\"large_threshold\":50,\"properties\":{\"os\":\"horizon\",\"browser\":\"discordnx\",\"device\":\"discordnx\"}}}";
        }
        ws.send_text(s);
        OPENSSL_cleanse(&s[0], s.size());
        if (!tok.empty()) OPENSSL_cleanse(&tok[0], tok.size());
    }
}

void Client::apply_dispatch()
{
    Incoming& x = in_;
    auto del_guild_states = [&](u64 g) {
        vstates_.erase(std::remove_if(vstates_.begin(), vstates_.end(), [&](const VState_& v) { return v.guild == g; }), vstates_.end());
    };
    std::unique_lock<std::mutex> l(m_);
    switch (x.ev) {
    case Ev::Ready: {
        self_ = x.me.id;
        std::string n = x.me.best();
        self_name_ = utf8_clean(n.data(), n.size(), false);
        utf8_cut(self_name_, 60);
        remember_user(self_, n, x.me.avatar);
        session_ = x.session;
        resume_url_ = x.url;
        can_resume_ = !session_.empty();
        // keep the names of servers we already know
        std::vector<Guild> old;
        old.swap(guilds_);
        guilds_ = std::move(x.guilds);
        for (auto& g : guilds_)
            for (auto& o : old)
                if (o.id == g.id) { g.name = o.name; g.icon = o.icon; }
        vstates_.clear();
        gwq_.clear();
        conn_ = Conn::Online;
        status_text_ = "Online";
        ++rev_g_, ++rev_v_;
        logf("online, %u servers", unsigned(guilds_.size()));
        // A new session forgets the call: ask for it again.
        if (want_channel_) want_changed_ = v_leave_first_ = true;
        v_session_.clear();
        v_token_.clear();
        v_joined_channel_ = 0;
        if (open_channel_) { l.unlock(); push_job({JobT::Messages, open_channel_, ""}); }
        break;
    }
    case Ev::Resumed:
        conn_ = Conn::Online;
        status_text_ = "Online";
        logf("gateway resumed");
        break;
    case Ev::GuildCreate: {
        if (!x.id) break;
        std::string n = utf8_clean(x.name.data(), x.name.size(), false);
        utf8_cut(n, 90);
        auto it = std::find_if(guilds_.begin(), guilds_.end(), [&](const Guild& g) { return g.id == x.id; });
        if (it == guilds_.end()) {
            if (guilds_.size() >= kMaxGuilds) break;
            guilds_.push_back({x.id, n, PicHash::parse(x.icon)});
        }
        else if (!n.empty()) { it->name = n; it->icon = PicHash::parse(x.icon); }
        if (x.unavailable) { ++rev_g_; break; }
        del_guild_states(x.id);
        for (auto& v : x.vs) {
            if (!v.channel || !v.user || vstates_.size() >= kMaxVStates) continue;
            vstates_.push_back({x.id, v.channel, v.user, v.mute, v.deaf});
            for (auto& u : x.users)
                if (u.id == v.user) remember_user(u.id, u.best(), u.avatar);
        }
        ++rev_g_, ++rev_v_;
        break;
    }
    case Ev::GuildUpdate:
        for (auto& g : guilds_)
            if (g.id == x.id && !x.name.empty()) {
                g.name = utf8_clean(x.name.data(), x.name.size(), false);
                utf8_cut(g.name, 90);
                g.icon = PicHash::parse(x.icon);
                ++rev_g_;
            }
        break;
    case Ev::GuildDelete:
        if (x.unavailable) break; // an outage, not a removal
        guilds_.erase(std::remove_if(guilds_.begin(), guilds_.end(), [&](const Guild& g) { return g.id == x.id; }), guilds_.end());
        del_guild_states(x.id);
        if (open_guild_ == x.id) {
            open_guild_ = open_channel_ = 0;
            channels_.clear();
            messages_.clear();
            ++rev_c_, ++rev_m_;
        }
        ++rev_g_, ++rev_v_;
        break;
    case Ev::ChannelChange:
        if (x.guild && x.guild == open_guild_) {
            u64 g = open_guild_;
            l.unlock();
            push_job({JobT::Channels, g, ""});
        }
        break;
    case Ev::MsgCreate: add_message(x.msg, false); break;
    case Ev::MsgUpdate: add_message(x.msg, true); break;
    case Ev::MsgDelete: x.ids.push_back(x.id); [[fallthrough]];
    case Ev::MsgBulk:
        if (x.channel != open_channel_) break;
        messages_.erase(std::remove_if(messages_.begin(), messages_.end(), [&](const Message& m) {
            return std::find(x.ids.begin(), x.ids.end(), m.id) != x.ids.end();
        }), messages_.end());
        ++rev_m_;
        break;
    case Ev::VoiceState: {
        if (x.vs.empty() || !x.guild) break;
        VsBuild& v = x.vs[0];
        vstates_.erase(std::remove_if(vstates_.begin(), vstates_.end(), [&](const VState_& s) { return s.guild == x.guild && s.user == v.user; }), vstates_.end());
        if (v.channel && vstates_.size() < kMaxVStates) {
            vstates_.push_back({x.guild, v.channel, v.user, v.mute, v.deaf});
            x.users[0].id = v.user;
            remember_user(v.user, x.users[0].best(), x.users[0].avatar);
        }
        ++rev_v_;
        if (v.user != self_ || x.guild != v_joined_guild_) break;
        if (!v.channel) {
            // Removed from the call by someone else, or our own leave arriving.
            if (want_channel_ && !want_changed_ && v_joined_channel_) {
                l.unlock();
                voice_reset("You were removed from the call");
            }
        }
        else {
            v_session_ = v.session;
            if (want_channel_ && !want_changed_ && v.channel != want_channel_) {
                // An admin moved the bot; a new voice server message follows.
                want_channel_ = v.channel;
                want_name_.clear();
                for (auto& c : channels_)
                    if (c.id == v.channel) want_name_ = c.name;
                if (want_name_.empty()) want_name_ = "Voice";
            }
            v_joined_channel_ = v.channel;
        }
        break;
    }
    case Ev::VoiceServer:
        if (x.guild != v_joined_guild_ || !want_channel_) break;
        v_token_ = x.token;
        v_endpoint_ = x.endpoint; // empty while Discord looks for a new server
        v_deadline_ = now_ms() + 15000;
        l.unlock();
        drop_voice(); // a new server always needs a new connection
        break;
    default: break;
    }
}

// ---- voice control, on the gateway thread ----

// Stopping a call can take a moment, so the lock is only held to take the pointer.
void Client::drop_voice()
{
    std::unique_ptr<Voice> old;
    {
        Lock vl(voice_mtx_);
        old = std::move(voice_);
    }
}

std::string Client::voice_op(u64 guild, u64 channel)
{
    std::string s = "{\"op\":4,\"d\":{\"guild_id\":\"" + to_str(guild) + "\",\"channel_id\":";
    s += channel ? "\"" + to_str(channel) + "\"" : std::string("null");
    s += ",\"self_mute\":" + std::string(ctl_.muted || ctl_.deafened ? "true" : "false") + ",\"self_deaf\":" + (ctl_.deafened ? "true" : "false") + "}}";
    return s;
}

void Client::voice_reset(const std::string& why)
{
    drop_voice();
    {
        Lock l(m_);
        want_guild_ = want_channel_ = 0;
        want_changed_ = false;
        want_name_.clear();
        ++rev_v_;
    }
    v_session_.clear();
    v_token_.clear();
    v_joined_guild_ = v_joined_channel_ = 0;
    v_deadline_ = v_retry_at_ = 0;
    v_retries_ = 0;
    v_lost_.clear();
    v_probe_ = false;
    if (!why.empty()) toast(why);
}

void Client::voice_tick()
{
    u64 g, c, self;
    bool changed, online;
    {
        Lock l(m_);
        g = want_guild_;
        c = want_channel_;
        self = self_;
        online = conn_ == Conn::Online;
        changed = want_changed_ && online;
        if (changed) want_changed_ = false;
    }
    if (changed) {
        drop_voice();
        if (v_joined_guild_ && (!c || v_joined_guild_ != g || v_leave_first_)) queue_gw(voice_op(v_joined_guild_, 0));
        v_session_.clear();
        v_token_.clear();
        v_joined_channel_ = 0;
        v_retry_at_ = 0;
        v_leave_first_ = false;
        v_joined_guild_ = c ? g : 0;
        if (c) {
            queue_gw(voice_op(g, c));
            v_deadline_ = now_ms() + 12000;
        }
        else {
            v_retries_ = 0;
            v_deadline_ = 0;
        }
        return;
    }
    if (!c) return;
    const u64 t = now_ms();
    if (v_retry_at_) {
        // After a failure the line itself may be gone while this side doesn't know it yet.
        if (t < v_retry_at_ || !online || (v_probe_ && !hb_acked_)) return;
        v_probe_ = false;
        v_retry_at_ = 0;
        v_joined_guild_ = g;
        queue_gw(voice_op(g, c));
        v_deadline_ = t + 12000;
        return;
    }
    Voice::Status st = Voice::Status::Connecting;
    std::string err;
    bool have;
    {
        Lock vl(voice_mtx_);
        have = voice_ != nullptr;
        if (have) {
            st = voice_->status();
            if (st == Voice::Status::Rejoin || st == Voice::Status::Ended || st == Voice::Status::Lost) err = voice_->error();
        }
    }
    if (!have) {
        if (!v_session_.empty() && !v_token_.empty() && !v_endpoint_.empty()) {
            VoiceParams p;
            p.guild = g;
            p.channel = c;
            p.self = self;
            p.session = v_session_;
            p.token = v_token_;
            p.endpoint = v_endpoint_;
            v_token_.clear();
            v_deadline_ = 0;
            auto v = std::make_unique<Voice>(std::move(p), ctl_, cfg_.out, cfg_.in);
            if (!v->start()) { v.reset(); voice_reset("Not enough memory for a call"); return; }
            Lock vl(voice_mtx_);
            voice_ = std::move(v);
        }
        else if (v_deadline_ && t > v_deadline_) {
            queue_gw(voice_op(g, 0));
            logf("no answer to the request to join");
            voice_reset(!v_lost_.empty() ? v_lost_ : "Couldn't join. The call may be full, or the bot isn't allowed to connect");
        }
        return;
    }
    if (st == Voice::Status::Connected) {
        v_retries_ = 0;
        v_lost_.clear();
        return;
    }
    if (st == Voice::Status::Lost) {
        // When we were moved, or the call changed servers, Discord sends the new address by itself.
        drop_voice();
        v_lost_ = err;
        v_deadline_ = t + 8000;
        return;
    }
    if (st == Voice::Status::Ended) {
        if (online) queue_gw(voice_op(g, 0));
        voice_reset(err);
        return;
    }
    if (st == Voice::Status::Rejoin) {
        drop_voice();
        if (++v_retries_ > 3) {
            if (online) queue_gw(voice_op(g, 0));
            voice_reset(err);
            return;
        }
        if (online) queue_gw(voice_op(g, 0));
        v_session_.clear();
        v_token_.clear();
        v_joined_channel_ = 0;
        v_retry_at_ = t + 1000u * u32(v_retries_);
        if (online && hb_interval_) {
            v_probe_ = true;
            probe_now_ = true;
        }
    }
}

u64 Client::voice_packets_in()
{
    Lock vl(voice_mtx_);
    return voice_ ? voice_->packets_in() : 0;
}

// ---- REST ----

void Client::push_job(Job j)
{
    {
        Lock l(m_);
        if (j.t == JobT::Channels || j.t == JobT::Messages)
            for (auto& q : jobs_)
                if (q.t == j.t && q.id == j.id) return;
        if (jobs_.size() >= 16) return;
        jobs_.push_back(std::move(j));
    }
    cv_.notify_all();
}

void Client::rest_main(void* p) { static_cast<Client*>(p)->run_rest(); }

void Client::run_rest()
{
    while (!stop_) {
        Job j;
        {
            std::unique_lock<std::mutex> l(m_);
            job_running_ = false;
            auto pic_waits = [&] { return std::any_of(pics_.begin(), pics_.end(), [](const Pic& p) { return p.state == PicState::Pending && p.retry <= now_ms(); }); };
            while (jobs_.empty() && !stop_ && !pic_waits()) {
                l.unlock();
                pic_http_.close(); // nothing left to fetch: give the memory back
                l.lock();
                if (jobs_.empty() && !stop_ && !pic_waits()) cv_.wait(l);
            }
            if (stop_) break;
            if (jobs_.empty()) { // pictures only when nobody waits for anything else
                l.unlock();
                try {
                    do_pic();
                }
                catch (const std::exception&) {
                    logf("no memory for a picture");
                    pic_http_.close();
                }
                continue;
            }
            j = std::move(jobs_.front());
            jobs_.pop_front();
            job_running_ = true;
        }
        if (j.t == JobT::Shot || j.t == JobT::Install) pic_http_.close();
        try {
            switch (j.t) {
            case JobT::Channels: do_channels(j.id); break;
            case JobT::Messages: do_messages(j.id); break;
            case JobT::Send: do_send(j.id, j.text); break;
            case JobT::Shot: do_shot(j.id); break;
            case JobT::Check: do_check(j.id != 0); break;
            case JobT::Install: do_install(); break;
            }
        }
        catch (const std::exception& e) {
            logf("request exception %.80s", e.what());
            http_.close();
            toast("Not enough memory for that");
            Lock l(m_);
            if (upd_ == Upd::Checking || upd_ == Upd::Downloading) upd_ = Upd::Failed;
        }
        Lock l(m_);
        if (j.t == JobT::Channels && open_guild_ == j.id) loading_c_ = false;
        if (j.t == JobT::Messages && open_channel_ == j.id) loading_m_ = false;
    }
    http_.close();
}

HttpResult Client::api(const char* method, const std::string& path, const char* ct, const std::string& head,
                       const void* blob, size_t len, const std::string& tail, JsonReader* rd)
{
    const bool post = strcmp(method, "POST") == 0;
    u64& next = post ? next_post_ : next_get_;
    HttpResult r;
    for (int i = 0; i < 3; ++i) {
        while (now_ms() < next && !stop_) sleep_ms(50);
        if (stop_) return HttpResult{};
        std::string auth;
        {
            Lock l(m_);
            auth = auth_;
        }
        if (auth.empty()) return HttpResult{};
        if (rd) rd->reset();
        r = http_.request(method, "/api/v" + to_str(kApiVersion) + path, auth, ct, head, blob, len, tail,
                          [rd](const char* p, size_t n) { if (rd) rd->feed(p, n); }, &stop_);
        next = r.reset_after > 0 && r.reset_after < 60 ? now_ms() + u64(r.reset_after * 1000) + 50 : 0;
        if (r.status != 429) break;
        const double wait = r.retry_after > 0 ? r.retry_after : 1;
        logf("rate limited for %d s", int(wait));
        next = now_ms() + u64((wait < 3600 ? wait : 3600) * 1000) + 100;
        if (wait > 10) break;
    }
    if (r.status >= 400 || r.status == 0) logf("%s request failed, status %d", method, r.status);
    return r;
}

std::string Client::explain(const HttpResult& r)
{
    switch (r.status) {
    case 0: return http_.error().empty() ? "No answer from Discord" : http_.error();
    case 401: return "Discord rejected the bot token";
    case 403: return "The bot isn't allowed to do that in this channel";
    case 404: return "That channel no longer exists";
    case 413: return "The picture is too large";
    case 429: return "Discord asked us to slow down. Wait a moment";
    default: return "Discord had a problem (" + to_str(u64(r.status)) + ")";
    }
}

void Client::sort_channels(std::vector<Channel>& v)
{
    // Discord's order: loose channels first, then each category; voice after text.
    auto cat_pos = [&](u64 id) {
        for (auto& c : v)
            if (c.id == id) return c.pos;
        return -1;
    };
    struct Key { s32 cat; u64 cat_id; int kind; s32 pos; u64 id; size_t i; };
    std::vector<Key> k;
    k.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        const Channel& c = v[i];
        if (c.type == kChanCategory) k.push_back({c.pos, c.id, 0, 0, c.id, i});
        else {
            s32 cp = c.parent ? cat_pos(c.parent) : -1;
            k.push_back({cp, cp < 0 ? 0 : c.parent, c.type == kChanVoice ? 2 : 1, c.pos, c.id, i});
        }
    }
    std::sort(k.begin(), k.end(), [](const Key& a, const Key& b) {
        if (a.cat != b.cat) return a.cat < b.cat;
        if (a.cat_id != b.cat_id) return a.cat_id < b.cat_id;
        if (a.kind != b.kind) return a.kind < b.kind;
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.id < b.id;
    });
    std::vector<Channel> out;
    out.reserve(v.size());
    for (size_t i = 0; i < k.size(); ++i) {
        const Channel& c = v[k[i].i];
        // skip categories with nothing in them
        if (c.type == kChanCategory && (i + 1 == k.size() || v[k[i + 1].i].type == kChanCategory)) continue;
        out.push_back(c);
    }
    v.swap(out);
}

void Client::do_channels(u64 guild)
{
    std::vector<Channel> list;
    JsonReader r([&](JsonReader& j, JType t, const std::string& v) {
        if (t == JType::ObjBegin && j.at("#")) {
            if (list.size() < 2000) list.push_back({0, 0, 0, 255, ""});
            return;
        }
        if (list.empty() || j.depth() != 2) {
            return;
        }
        Channel& c = list.back();
        if (t == JType::Str) {
            if (j.at("#.id")) c.id = parse_u64(v.data(), v.size());
            else if (j.at("#.parent_id")) c.parent = parse_u64(v.data(), v.size());
            else if (j.at("#.name")) {
                c.name = utf8_clean(v.data(), v.size(), false);
                utf8_cut(c.name, 90);
            }
        }
        else if (t == JType::Num) {
            if (j.at("#.position")) c.pos = atoi(v.c_str());
            else if (j.at("#.type")) c.type = u8(atoi(v.c_str()));
        }
    });
    HttpResult res = api("GET", "/guilds/" + to_str(guild) + "/channels", nullptr, "", nullptr, 0, "",
                         &r);
    if (res.status != 200 || !r.done()) { toast(explain(res)); return; }
    list.erase(std::remove_if(list.begin(), list.end(), [](const Channel& c) {
        return !c.id || !(c.type == kChanText || c.type == kChanVoice || c.type == kChanCategory || c.type == kChanNews);
    }), list.end());
    if (list.size() > kMaxChannels) list.resize(kMaxChannels);
    sort_channels(list);
    Lock l(m_);
    if (open_guild_ != guild) return;
    channels_.swap(list);
    channels_.shrink_to_fit();
    unread_.erase(std::remove_if(unread_.begin(), unread_.end(), [&](const Unread& u) {
        return u.guild == guild && std::none_of(channels_.begin(), channels_.end(), [&](const Channel& c) { return c.id == u.channel; });
    }), unread_.end());
    ++rev_g_;
    ++rev_c_;
}

void Client::do_messages(u64 channel)
{
    std::deque<Message> got;
    MsgBuild cur;
    bool active = false;
    JsonReader r([&](JsonReader& j, JType t, const std::string& v) {
        if (j.at("#")) {
            if (t == JType::ObjBegin) { cur = MsgBuild(); active = true; }
            else if (t == JType::ObjEnd && active) {
                active = false;
                Lock l(m_);
                if (cur.id && got.size() < kMaxMessages) got.push_front(finish(cur)); // newest comes first
            }
            return;
        }
        if (active) cur.on(j, "#", t, v);
    });
    HttpResult res = api("GET", "/channels/" + to_str(channel) + "/messages?limit=30", nullptr, "", nullptr, 0, "",
                         &r);
    if (res.status != 200 || !r.done()) {
        toast(res.status == 403 ? "The bot isn't allowed to read this channel" : explain(res));
        return;
    }
    Lock l(m_);
    if (open_channel_ != channel) return;
    // keep anything that arrived live meanwhile
    for (auto& m : messages_)
        if (got.empty() || m.id > got.back().id) got.push_back(m);
    messages_.swap(got);
    while (messages_.size() > kMaxMessages) messages_.pop_front();
    ++rev_m_;
}

void Client::do_send(u64 channel, const std::string& text)
{
    u8 rnd[8];
    RAND_bytes(rnd, sizeof rnd);
    char nonce[24];
    snprintf(nonce, sizeof nonce, "%02x%02x%02x%02x%02x%02x%02x%02x", rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7]);
    std::string b = "{\"content\":";
    json_quote(b, text);
    // The nonce stops a repeated request from posting twice. Typed text never pings a whole server.
    b += ",\"nonce\":\"" + std::string(nonce) + "\",\"enforce_nonce\":true,\"allowed_mentions\":{\"parse\":[\"users\"]}}";
    MsgBuild sent;
    JsonReader r([&](JsonReader& j, JType t, const std::string& v) { sent.on(j, "", t, v); });
    HttpResult res = api("POST", "/channels/" + to_str(channel) + "/messages", "application/json", b, nullptr, 0, "",
                         &r);
    if (res.status != 200) { toast("Not sent. " + explain(res)); return; }
    Lock l(m_);
    if (r.done() && sent.id && channel == open_channel_) {
        sent.channel = channel;
        add_message(sent, false);
    }
}

void Client::do_shot(u64 channel)
{
    std::vector<u8> jpg = cfg_.capture ? cfg_.capture() : std::vector<u8>();
    if (jpg.empty()) { toast("Couldn't take a screenshot here"); return; }
    static const char* bnd = "dnx7f3a91c5e2b84d06";
    std::string head = std::string("--") + bnd +
                       "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n"
                       "{\"attachments\":[{\"id\":0,\"filename\":\"screenshot.jpg\"}]}\r\n--" +
                       bnd + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"screenshot.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n";
    std::string tail = std::string("\r\n--") + bnd + "--\r\n";
    HttpResult res = api("POST", "/channels/" + to_str(channel) + "/messages", (std::string("multipart/form-data; boundary=") + bnd).c_str(),
                         head, jpg.data(), jpg.size(), tail, nullptr);
    toast(res.status == 200 ? "Screenshot sent" : "Not sent. " + explain(res));
}

// ---- pictures ----

static constexpr size_t kMaxPics = 8;           // the app and the overlay keep their own copies
static constexpr size_t kMaxPicFile = 96 * 1024;

// caller holds m_
PicState Client::get_pic(PicKind k, u64 id, u8* px)
{
    PicHash h;
    if (k == PicKind::User) {
        for (auto& u : users_)
            if (u.id == id) h = u.pic;
    }
    else
        for (auto& g : guilds_)
            if (g.id == id) h = g.icon;
    if (!h.kind) return PicState::None;
    for (auto& p : pics_)
        if (p.id == id && p.kind == k && p.hash == h) {
            p.used = now_ms();
            if (p.state == PicState::Ready) memcpy(px, p.px.data(), p.px.size() * 2);
            return p.state;
        }
    if (pics_.size() >= kMaxPics) {
        auto old = pics_.end();
        for (auto it = pics_.begin(); it != pics_.end(); ++it)
            if (it->state != PicState::Pending && (old == pics_.end() || it->used < old->used)) old = it;
        // Those still on their way go first, unless nobody asks for them any more.
        if (old == pics_.end())
            for (auto it = pics_.begin(); it != pics_.end(); ++it)
                if (now_ms() - it->used > 3000) old = it;
        if (old == pics_.end()) return PicState::Pending;
        pics_.erase(old);
    }
    pics_.push_back({k, id, h, PicState::Pending, now_ms(), 0, {}});
    cv_.notify_all();
    return PicState::Pending;
}

bool Client::do_pic()
{
    PicKind kind;
    u64 id;
    PicHash hash;
    {
        Lock l(m_);
        auto it = std::find_if(pics_.begin(), pics_.end(), [](const Pic& p) { return p.state == PicState::Pending && p.retry <= now_ms(); });
        if (it == pics_.end()) return false;
        kind = it->kind;
        id = it->id;
        hash = it->hash;
        it->state = PicState::None; // stays so when anything below fails
    }
    std::string file;
    bool big = false;
    // Every part of the address is made here: a number, hex digits and fixed text.
    const HttpResult r = pic_http_.request("GET", std::string(kind == PicKind::User ? "/avatars/" : "/icons/") + to_str(id) + "/" + hash.text() + ".png?size=128",
        "", nullptr, "", nullptr, 0, "", [&](const char* p, size_t n) {
            if (pic_http_.status() != 200) return;
            if (file.size() + n > kMaxPicFile) { big = true; pic_http_.abort(); return; }
            if (file.capacity() < file.size() + n) file.reserve(file.size() + n + 8192);
            file.append(p, n);
        }, &stop_);
    std::vector<u16> px;
    const bool ok = r.status == 200 && !big &&
                    png_thumbnail(reinterpret_cast<const u8*>(file.data()), file.size(), kPicSide, kind == PicKind::User ? 0x2B2D31 : 0x313338, px);
    if (!ok && r.status != 404) logf("picture not usable, status %d, %u bytes", r.status, unsigned(file.size()));
    Lock l(m_);
    for (auto& p : pics_)
        if (p.id == id && p.kind == kind && p.hash == hash) {
            p.state = ok ? PicState::Ready : PicState::None;
            p.px = std::move(px);
        }
    return true;
}

// ---- updates ----

void Client::do_check(bool asked)
{
    Release r;
    std::string why;
    http_.close(); // one connection at a time is enough for the memory we have
    const CheckResult res = check_release(cfg_.update, cfg_.version, r, why, &stop_);
    if (res == CheckResult::Failed) logf("update check: %s", why.c_str());
    if (asked) toast(res == CheckResult::Newer ? "Version " + r.version + " is ready to install" : res == CheckResult::Current ? "You have the newest version" : why);
    else if (res == CheckResult::Newer) toast("Version " + r.version + " is ready to install");
    Lock l(m_);
    upd_ = res == CheckResult::Newer ? Upd::Available : res == CheckResult::Current ? Upd::Current : Upd::Failed;
    if (res == CheckResult::Newer) upd_rel_ = r;
    upd_next_ = now_ms() + (res == CheckResult::Failed ? 1 : 24) * 3600000ull;
}

void Client::do_install()
{
    Release r;
    {
        Lock l(m_);
        r = upd_rel_;
    }
    std::string why;
    http_.close();
    const bool ok = install_release(cfg_.update, r, why, [this](int p) { Lock l(m_); upd_percent_ = p; }, &stop_);
    toast(ok ? "Update installed" : "Not updated. " + why);
    Lock l(m_);
    upd_ = ok ? Upd::Installed : Upd::Available;
}

// ---- requests from the app and the overlay ----

template <typename T> static bool take(const u8* in, size_t n, T& v)
{
    if (n < sizeof v) return false;
    memcpy(&v, in, sizeof v);
    return true;
}

static void put(char* dst, size_t cap, const std::string& s)
{
    std::string t = s;
    utf8_cut(t, cap - 1);
    memset(dst, 0, cap);
    memcpy(dst, t.data(), t.size());
}

u32 Client::handle(u32 cmd, const u8* in, size_t n, u8* out, size_t cap, size_t& out_len)
{
    out_len = 0;
    enum { Bad = 1, NoRoom = 2, Memory = 3, Refused = 4 };
    try {
        auto list = [&](u32 rev, size_t total, size_t rec, auto fill) -> u32 {
            ListIn li;
            if (!take(in, n, li)) return Bad;
            if (cap < sizeof(ListHead) + rec) return NoRoom;
            ListHead h{rev, u32(total), 0, 0};
            size_t at = sizeof h;
            for (size_t i = li.offset; i < total && at + rec <= cap; ++i, ++h.count, at += rec) fill(i, out + at);
            memcpy(out, &h, sizeof h);
            out_len = at;
            return 0;
        };
        switch (Cmd(cmd)) {
        case Cmd::GetState: {
            if (cap < sizeof(StateOut)) return NoRoom;
            StateOut s{};
            {
                Lock vl(voice_mtx_);
                if (voice_) {
                    auto st = voice_->status();
                    s.voice = st == Voice::Status::Connected ? VState::Connected : st == Voice::Status::Connecting ? VState::Joining : VState::Reconnecting;
                    s.mic = Mic(voice_->mic_state());
                    s.mic_level = u8(voice_->mic_level());
                    s.sending = voice_->sending();
                    s.e2ee = voice_->e2ee();
                    s.sound = u8(voice_->sound_state());
                }
            }
            Lock l(m_);
            s.version = kProtoVersion;
            s.rev_guilds = rev_g_;
            s.rev_channels = rev_c_;
            s.rev_messages = rev_m_;
            s.rev_voice = rev_v_;
            s.toast_id = toast_id_;
            s.guild = open_guild_;
            s.channel = open_channel_;
            s.voice_guild = want_guild_;
            s.voice_channel = want_channel_;
            s.self_id = self_;
            if (want_channel_ && (s.voice == VState::Idle || want_changed_)) s.voice = VState::Joining;
            if (!want_channel_) s.voice = VState::Idle;
            s.conn = conn_;
            s.muted = ctl_.muted;
            s.deafened = ctl_.deafened;
            s.busy = job_running_ || !jobs_.empty();
            s.loading_channels = loading_c_;
            s.loading_messages = loading_m_;
            s.volume = u16(ctl_.volume);
            s.mic_gain = u16(ctl_.mic_gain);
            put(s.self_name, sizeof s.self_name, self_name_);
            put(s.status, sizeof s.status, status_text_);
            put(s.voice_name, sizeof s.voice_name, want_name_);
            put(s.toast, sizeof s.toast, toast_text_);
            s.update = upd_;
            s.update_percent = u8(upd_percent_);
            put(s.version_name, sizeof s.version_name, cfg_.version);
            put(s.update_version, sizeof s.update_version, upd_rel_.version);
            // Looked up only while someone has the app or overlay open, at most once a day.
            if (!cfg_.update.repo.empty() && jobs_.empty() && !job_running_ && now_ms() >= upd_next_ &&
                (upd_ == Upd::Unknown || upd_ == Upd::Current || upd_ == Upd::Failed)) {
                if (upd_next_ == 0) upd_next_ = now_ms() + 5000; // signing in and the first page come first
                else {
                    upd_ = Upd::Checking;
                    jobs_.push_back({JobT::Check, 0, ""});
                    cv_.notify_all();
                }
            }
            memcpy(out, &s, sizeof s);
            out_len = sizeof s;
            return 0;
        }
        case Cmd::ListGuilds: {
            Lock l(m_);
            return list(rev_g_, guilds_.size(), sizeof(GuildRec), [&](size_t i, u8* p) {
                GuildRec r{};
                r.id = guilds_[i].id;
                for (auto& u : unread_) r.unread |= u.guild == r.id;
                put(r.name, sizeof r.name, guilds_[i].name.empty() ? "Server (loading)" : guilds_[i].name);
                memcpy(p, &r, sizeof r);
            });
        }
        case Cmd::OpenGuild: {
            IdIn a;
            if (!take(in, n, a)) return Bad;
            {
                Lock l(m_);
                if (std::none_of(guilds_.begin(), guilds_.end(), [&](const Guild& g) { return g.id == a.id; })) return Refused;
                if (open_guild_ != a.id) {
                    open_guild_ = a.id;
                    channels_.clear();
                    ++rev_c_;
                }
                loading_c_ = true;
            }
            push_job({JobT::Channels, a.id, ""});
            return 0;
        }
        case Cmd::ListChannels: {
            Lock l(m_);
            return list(rev_c_, channels_.size(), sizeof(ChannelRec), [&](size_t i, u8* p) {
                const Channel& c = channels_[i];
                ChannelRec r{};
                r.id = c.id;
                r.type = c.type;
                for (auto& u : unread_) r.unread |= u.channel == c.id;
                if (c.type == kChanVoice)
                    for (auto& v : vstates_) r.members = u16(r.members + (v.channel == c.id));
                put(r.name, sizeof r.name, c.name);
                memcpy(p, &r, sizeof r);
            });
        }
        case Cmd::OpenChannel: {
            IdIn a;
            if (!take(in, n, a)) return Bad;
            {
                Lock l(m_);
                if (a.id && std::none_of(channels_.begin(), channels_.end(), [&](const Channel& c) { return c.id == a.id && c.type != kChanCategory; })) return Refused;
                if (open_channel_ != a.id) {
                    open_channel_ = a.id;
                    messages_.clear();
                    ++rev_m_;
                }
                if (!a.id) { loading_m_ = false; return 0; }
                loading_m_ = true;
                size_t before = unread_.size();
                unread_.erase(std::remove_if(unread_.begin(), unread_.end(), [&](const Unread& u) { return u.channel == a.id; }), unread_.end());
                if (unread_.size() != before) ++rev_g_, ++rev_c_;
            }
            push_job({JobT::Messages, a.id, ""});
            return 0;
        }
        case Cmd::ListMessages: {
            ListIn li;
            if (!take(in, n, li)) return Bad;
            Lock l(m_);
            if (cap < sizeof(ListHead)) return NoRoom;
            ListHead h{rev_m_, u32(messages_.size()), 0, 0};
            size_t at = sizeof h;
            for (size_t i = li.offset; i < messages_.size(); ++i, ++h.count) {
                const Message& m = messages_[i];
                MsgHead mh{};
                size_t need = sizeof mh + m.author.size() + m.text.size();
                if (at + need > cap) break;
                mh.id = m.id;
                mh.author = m.author_id;
                mh.unix_time = u32(((m.id >> 22) + 1420070400000ULL) / 1000);
                mh.author_len = u16(m.author.size());
                mh.text_len = u16(m.text.size());
                mh.mine = m.mine;
                memcpy(out + at, &mh, sizeof mh);
                memcpy(out + at + sizeof mh, m.author.data(), m.author.size());
                memcpy(out + at + sizeof mh + m.author.size(), m.text.data(), m.text.size());
                at += need;
            }
            memcpy(out, &h, sizeof h);
            out_len = at;
            return 0;
        }
        case Cmd::SendText: {
            IdIn a;
            if (!take(in, n, a) || !a.id || n - 8 > 8000) return Bad;
            std::string t = utf8_clean(reinterpret_cast<const char*>(in) + 8, n - 8, true);
            size_t s = t.find_first_not_of(" \n"), e = t.find_last_not_of(" \n");
            if (s == std::string::npos) return Bad;
            t = t.substr(s, e - s + 1);
            size_t chars = 0;
            for (char c : t) chars += (u8(c) & 0xC0) != 0x80;
            if (chars > 2000) { toast("Too long: 2000 characters at most"); return Refused; }
            push_job({JobT::Send, a.id, t});
            return 0;
        }
        case Cmd::JoinVoice: {
            JoinIn a;
            if (!take(in, n, a) || !a.guild || !a.channel) return Bad;
            Lock l(m_);
            if (conn_ != Conn::Online) return Refused;
            if (want_channel_ == a.channel && !want_changed_) return 0;
            std::string name;
            for (auto& c : channels_)
                if (c.id == a.channel && c.type == kChanVoice) name = c.name;
            if (name.empty()) return Refused;
            want_guild_ = a.guild;
            want_channel_ = a.channel;
            want_name_ = name;
            want_changed_ = true;
            ++rev_v_;
            return 0;
        }
        case Cmd::LeaveVoice: {
            Lock l(m_);
            if (!want_channel_) return 0;
            want_guild_ = want_channel_ = 0;
            want_name_.clear();
            want_changed_ = true;
            ++rev_v_;
            return 0;
        }
        case Cmd::SetVoice: {
            VoiceSetIn a;
            if (!take(in, n, a)) return Bad;
            const bool mute = a.muted != 0, deaf = a.deafened != 0;
            const bool flags = mute != ctl_.muted || deaf != ctl_.deafened;
            ctl_.muted = mute;
            ctl_.deafened = deaf;
            ctl_.volume = a.volume > 200 ? 200 : a.volume;
            ctl_.mic_gain = a.mic_gain > 400 ? 400 : a.mic_gain;
            if (cfg_.save_settings) cfg_.save_settings(ctl_);
            u64 g, c;
            {
                Lock l(m_);
                g = want_guild_;
                c = want_channel_;
                if (want_changed_) c = 0; // the join request will carry the new state
                if (flags) ++rev_v_;
            }
            if (flags && c) queue_gw(voice_op(g, c));
            return 0;
        }
        case Cmd::SendShot: {
            IdIn a;
            if (!take(in, n, a) || !a.id) return Bad;
            push_job({JobT::Shot, a.id, ""});
            return 0;
        }
        case Cmd::Reconnect: {
            Lock l(m_);
            reload_ = true;
            return 0;
        }
        case Cmd::ListVoice: {
            IdIn a;
            if (!take(in, n, a)) return Bad;
            if (cap < sizeof(ListHead)) return NoRoom;
            Lock vl(voice_mtx_);
            Lock l(m_);
            u64 ch = a.id ? a.id : want_channel_;
            ListHead h{rev_v_, 0, 0, 0};
            size_t at = sizeof h;
            for (auto& v : vstates_) {
                if (!ch || v.channel != ch) continue;
                ++h.total;
                if (at + sizeof(VoiceRec) > cap) continue;
                VoiceRec r{};
                r.id = v.user;
                r.self = v.user == self_;
                r.muted = v.muted;
                r.deafened = v.deaf;
                r.speaking = voice_ && ch == want_channel_ && voice_->user_speaking(v.user);
                put(r.name, sizeof r.name, r.self ? self_name_ : user_name(v.user));
                memcpy(out + at, &r, sizeof r);
                at += sizeof r;
                ++h.count;
            }
            memcpy(out, &h, sizeof h);
            out_len = at;
            return 0;
        }
        case Cmd::CheckUpdate: {
            if (cfg_.update.repo.empty()) return Refused;
            {
                Lock l(m_);
                if (upd_ == Upd::Checking || upd_ == Upd::Downloading || upd_ == Upd::Installed) return 0;
                if (jobs_.size() >= 16) return Refused;
                upd_ = Upd::Checking;
                jobs_.push_back({JobT::Check, 1, ""});
            }
            cv_.notify_all();
            return 0;
        }
        case Cmd::InstallUpdate: {
            {
                Lock l(m_);
                if (upd_ != Upd::Available || jobs_.size() >= 16) return Refused;
                if (want_channel_) {
                    toast_text_ = "Leave the call first, then update";
                    ++toast_id_;
                    return 0;
                }
                upd_ = Upd::Downloading;
                upd_percent_ = 0;
                jobs_.push_back({JobT::Install, 0, ""});
            }
            cv_.notify_all();
            return 0;
        }
        case Cmd::Quit: quit_ = true; return 0;
        case Cmd::GetPic: {
            PicIn a;
            if (!take(in, n, a) || u32(a.kind) > 1) return Bad;
            if (cap < sizeof(PicOut) + kPicSide * kPicSide * 2) return NoRoom;
            Lock l(m_);
            const PicOut o{get_pic(a.kind, a.id, out + sizeof(PicOut)), 0};
            memcpy(out, &o, sizeof o);
            out_len = sizeof o + (o.state == PicState::Ready ? kPicSide * kPicSide * 2 : 0);
            return 0;
        }
        case Cmd::GetLog: {
            std::string s = log_text();
            size_t k = s.size() < cap ? s.size() : cap;
            memcpy(out, s.data() + (s.size() - k), k);
            out_len = k;
            return 0;
        }
        default: return Bad;
        }
    }
    catch (const std::exception&) {
        out_len = 0;
        return Memory;
    }
}

} // namespace dnx
