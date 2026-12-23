#include "client.h"
#include "mock_server.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <malloc.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace dnx;
static int g_fail, g_ok;
#define CHECK(c) do { if (c) ++g_ok; else { ++g_fail; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fflush(stdout); } } while (0)

struct ToneIn : AudioIn {
    double hz; bool on = true; double ph = 0; u64 next = 0; std::atomic<bool> gone{false};
    explicit ToneIn(double h) : hz(h) {}
    bool open() override { next = now_ms(); return !gone; }
    bool read(s16* m) override {
        next += 20;
        u64 t = now_ms();
        if (next > t) sleep_ms(u32(next - t));
        if (gone) return false;
        for (int i = 0; i < kFrame; ++i) { m[i] = on ? s16(8000 * std::sin(ph)) : 0; ph += 2 * M_PI * hz / 48000; }
        return true;
    }
    void close() override {}
};
struct RecOut : AudioOut {
    std::mutex m; std::vector<s16> pcm; u64 next = 0;
    bool open() override { next = now_ms(); return true; }
    bool write(const s16* s) override {
        { Lock l(m); pcm.insert(pcm.end(), s, s + kFrame * 2); if (pcm.size() > 48000 * 2 * 2) pcm.erase(pcm.begin(), pcm.begin() + kFrame * 2); }
        next += 20;
        u64 t = now_ms();
        if (next > t) sleep_ms(u32(next - t));
        return true;
    }
    void close() override {}
    // share of the last second's energy at one frequency
    double tone(double hz) {
        Lock l(m);
        size_t n = pcm.size() / 2, k = n < 48000 ? n : 48000;
        if (k < 9600) return 0;
        double hit = 0, e = 1;
        for (size_t w = 0; w + 4800 <= k; w += 4800) { // 100 ms windows, so a skip only spoils one
            double re = 0, im = 0;
            for (size_t i = 0; i < 4800; ++i) { double x = pcm[(n - k + w + i) * 2]; re += x * cos(2 * M_PI * hz * double(i) / 48000); im += x * sin(2 * M_PI * hz * double(i) / 48000); e += x * x; }
            hit += 2 * (re * re + im * im) / 4800;
        }
        return hit / e;
    }
    double rms() { Lock l(m); size_t k = std::min<size_t>(pcm.size(), 48000); double e = 0; for (size_t i = pcm.size() - k; i < pcm.size(); ++i) e += double(pcm[i]) * pcm[i]; return k ? sqrt(e / double(k)) : 0; }
    void clear() { Lock l(m); pcm.clear(); }
};

struct Peer {
    ToneIn in; RecOut out; std::string token; std::unique_ptr<Client> c;
    Peer(double hz, std::string t, u16 port, std::function<void(ClientConfig&)> more = nullptr) : in(hz), token(std::move(t)) {
        ClientConfig cfg;
        cfg.api_host = "localhost";
        cfg.api_port = port;
        cfg.load_token = [this](std::string& why) { if (token.empty()) why = "none"; return token; };
        cfg.capture = [] { return std::vector<u8>(300000, 7); };
        cfg.in = &in;
        cfg.out = &out;
        if (more) more(cfg);
        c = std::make_unique<Client>(cfg);
        c->start();
    }
    std::string call(Cmd k, const void* p = nullptr, size_t n = 0, u32* rc = nullptr) {
        std::string o(kListBuf, 0);
        size_t ol = 0;
        u32 r = c->handle(u32(k), static_cast<const u8*>(p), n, reinterpret_cast<u8*>(&o[0]), o.size(), ol);
        if (rc) *rc = r;
        o.resize(ol);
        return o;
    }
    StateOut st() { StateOut s; std::string o = call(Cmd::GetState); memcpy(&s, o.data(), sizeof s); return s; }
    u32 id(Cmd k, u64 v) { IdIn a{v}; u32 rc; call(k, &a, sizeof a, &rc); return rc; }
    u32 send(u64 ch, const std::string& t) { std::string b(8, 0); memcpy(&b[0], &ch, 8); b += t; u32 rc; call(Cmd::SendText, b.data(), b.size(), &rc); return rc; }
    std::vector<std::pair<std::string, std::string>> msgs() {
        ListIn li{0};
        std::string o = call(Cmd::ListMessages, &li, sizeof li);
        ListHead h; memcpy(&h, o.data(), sizeof h);
        std::vector<std::pair<std::string, std::string>> v;
        size_t at = sizeof h;
        for (u32 i = 0; i < h.count; ++i) { MsgHead m; memcpy(&m, o.data() + at, sizeof m); at += sizeof m; v.emplace_back(o.substr(at, m.author_len), o.substr(at + m.author_len, m.text_len)); at += m.author_len + m.text_len; }
        return v;
    }
    template <typename T> std::vector<T> list(Cmd k) { ListIn li{0}; u64 z = 0; std::string o = k == Cmd::ListVoice ? call(k, &z, 8) : call(k, &li, sizeof li); ListHead h; memcpy(&h, o.data(), sizeof h); std::vector<T> v(h.count); if (h.count) memcpy(v.data(), o.data() + sizeof h, h.count * sizeof(T)); return v; }
    void voice(bool mute, bool deaf, int vol = 100) { VoiceSetIn v{mute, deaf, u16(vol), 100, 0}; call(Cmd::SetVoice, &v, sizeof v); }
    void join(u64 g, u64 ch) { JoinIn j{g, ch}; u32 rc; call(Cmd::JoinVoice, &j, sizeof j, &rc); CHECK(rc == 0); }
};
template <typename F> static bool until(F f, u32 ms) { u64 e = now_ms() + ms; while (now_ms() < e) { if (f()) return true; sleep_ms(20); } return f(); }

static const u64 G = 500000000000000001ULL, T = 600000000000000001ULL, V = 600000000000000002ULL, V2 = 600000000000000003ULL;
static std::string tok(int i) { return "made-up-token-for-the-tests.not-a.real-one-" + std::to_string(i); }

static void unit()
{
    CHECK(clean_token("  Bot " + tok(1) + "\r\n") == tok(1));
    CHECK(clean_token("\xEF\xBB\xBF" + tok(1) + "\n") == tok(1));
    CHECK(clean_token("hello") == "" && clean_token("") == "" && clean_token(tok(1) + "\r\nX: y") == tok(1));
    std::string got;
    const char* doc = "{\"a\":[1,{\"b\":\"x\\u00e9\\ud83d\\ude00\\n\"}],\"c\":-1.5e3}";
    CHECK(json_parse(doc, strlen(doc), [&](JsonReader& r, JType t, const std::string& v) { if (t == JType::Str && r.at("a.#.b")) got = v; }));
    CHECK(got == "x\xC3\xA9\xF0\x9F\x98\x80\n");
    for (const char* bad : {"{", "[1,]", "{\"a\"}", "{\"a\":}", "tru", "[1 2]", "{\"a\":1,}", "\"\x01\"", "[\"\\x\"]"})
        CHECK(!json_parse(bad, strlen(bad), nullptr));
    std::string deep(100, '[');
    CHECK(!json_parse(deep.data(), deep.size(), nullptr));
    std::string s = "ab\xE2\x82\xAC";
    utf8_cut(s, 4);
    CHECK(s == "ab");
    CHECK(utf8_clean("a\xFF\xC0\x80""b\xED\xA0\x80", 8, false).find('\xFF') == std::string::npos);
    std::string h, p; u16 port;
    CHECK(split_url("wss://a.b:443/x?y", h, port, p) && h == "a.b" && port == 443 && p == "/x?y");
    CHECK(!split_url("wss://a b/", h, port, p) && !split_url("a:99999", h, port, p) && !split_url("evil\r\nX: 1", h, port, p));
}

static void chat(mock::Server& s)
{
    Peer a(440, "", s.port);
    CHECK(until([&] { return a.st().conn == Conn::NoToken; }, 2000));
    a.token = tok(9);
    a.call(Cmd::Reconnect);
    CHECK(until([&] { return a.st().conn == Conn::Failed; }, 5000));
    printf("  bad token: %s\n", a.st().status);
    a.token = tok(1);
    a.call(Cmd::Reconnect);
    CHECK(until([&] { return a.st().conn == Conn::Online; }, 5000));
    CHECK(until([&] { auto g = a.list<GuildRec>(Cmd::ListGuilds); return g.size() == 1 && !strcmp(g[0].name, "Test \"Server\""); }, 3000));
    CHECK(a.id(Cmd::OpenGuild, 42) != 0);
    CHECK(a.id(Cmd::OpenGuild, G) == 0);
    CHECK(until([&] { return a.list<ChannelRec>(Cmd::ListChannels).size() == 4; }, 3000));
    auto ch = a.list<ChannelRec>(Cmd::ListChannels);
    if (ch.size() == 4) CHECK(ch[0].id == T && ch[1].type == 4 && ch[2].id == V && ch[3].id == V2);
    CHECK(a.id(Cmd::OpenChannel, T) == 0);
    CHECK(until([&] { return a.msgs().size() == 2; }, 3000));
    auto m = a.msgs();
    if (m.size() == 2) { CHECK(m[0].second == "first  line\ntwo"); CHECK(m[1].second == "hi @Zoe Z see #general \xF0\x9F\x98\x80 :blob:"); CHECK(m[1].first == "alice"); }
    CHECK(a.send(T, "hello \"world\"\n\xC3\xA9") == 0);
    CHECK(until([&] { return a.msgs().size() == 3; }, 3000));
    sleep_ms(200);
    CHECK(a.msgs().size() == 3); // the live copy isn't shown twice
    CHECK(a.msgs().back().second == "hello \"world\"\n\xC3\xA9");
    CHECK(s.last_user_agent.find("DiscordBot (") == 0);
    s.rate_limit_next = 1;
    a.send(T, "after limit");
    CHECK(until([&] { return a.msgs().size() == 4; }, 5000));
    s.forbid_send = true;
    a.send(T, "no");
    CHECK(until([&] { return strstr(a.st().toast, "isn't allowed") != nullptr; }, 3000));
    s.forbid_send = false;
    CHECK(a.send(T, std::string(2001, 'x')) != 0 && a.send(T, "   ") != 0);
    s.broadcast("MESSAGE_UPDATE", "{\"id\":\"" + to_str(123) + "\",\"channel_id\":\"" + to_str(T) + "\"}");
    s.broadcast("MESSAGE_CREATE", "{\"id\":\"900000000000000000\",\"channel_id\":\"" + to_str(T) + "\",\"guild_id\":\"" + to_str(G) + "\",\"content\":\"live\",\"type\":0,\"author\":{\"id\":\"5\",\"username\":\"bob\"},\"member\":{\"nick\":\"Bobby\"},\"attachments\":[{\"filename\":\"a.png\"}]}");
    CHECK(until([&] { auto x = a.msgs(); return x.size() == 5 && x[4].first == "Bobby" && x[4].second == "live\n[file: a.png]"; }, 2000));
    s.broadcast("MESSAGE_UPDATE", "{\"id\":\"900000000000000000\",\"channel_id\":\"" + to_str(T) + "\",\"content\":\"edited\",\"author\":{\"id\":\"5\",\"username\":\"bob\"}}");
    CHECK(until([&] { return a.msgs().back().second == "edited"; }, 2000));
    s.broadcast("MESSAGE_DELETE", "{\"id\":\"900000000000000000\",\"channel_id\":\"" + to_str(T) + "\"}");
    CHECK(until([&] { return a.msgs().size() == 4; }, 2000));
    CHECK(a.id(Cmd::SendShot, T) == 0);
    CHECK(until([&] { return s.last_upload > 300000; }, 5000));
    CHECK(until([&] { return !strcmp(a.st().toast, "Screenshot sent"); }, 3000));
    // reconnects
    int id0 = s.identifies;
    s.kick_gateway(7);
    CHECK(until([&] { return s.resumes == 1 && a.st().conn == Conn::Online; }, 8000));
    s.kick_gateway(4000);
    CHECK(until([&] { return s.resumes == 2 && a.st().conn == Conn::Online; }, 8000));
    CHECK(s.identifies == id0);
    s.kick_gateway(9);
    CHECK(until([&] { return s.identifies == id0 + 1 && a.st().conn == Conn::Online; }, 10000));
    // no token in the log
    CHECK(log_text().find(tok(1).substr(0, 20)) == std::string::npos);
    s.refuse_content = true;
    a.call(Cmd::Reconnect);
    CHECK(until([&] { return s.identifies >= id0 + 3 && a.st().conn == Conn::Online; }, 10000));
    printf("  no content intent: %s\n", a.st().toast);
    s.refuse_content = false;
}

static void big(mock::Server& s)
{
    s.guild_padding = 40000; // about 6 MB
    struct mallinfo2 m0 = mallinfo2();
    Peer a(440, tok(1), s.port);
    CHECK(until([&] { auto g = a.list<GuildRec>(Cmd::ListGuilds); return g.size() == 1 && g[0].name[0] == 'T'; }, 20000));
    (void)m0;
    s.guild_padding = 0;
}

static void voice(mock::Server& s, bool xchacha)
{
    s.xchacha_only = xchacha;
    int inv0 = s.invalid_commits, plain0 = s.plaintext_frames;
    Peer a(440, tok(1), s.port), b(700, tok(2), s.port), c(1100, tok(3), s.port);
    Peer* ps[] = {&a, &b, &c};
    for (Peer* p : ps) {
        CHECK(until([&] { return p->st().conn == Conn::Online && p->list<GuildRec>(Cmd::ListGuilds)[0].name[0] == 'T'; }, 8000));
        p->id(Cmd::OpenGuild, G);
        CHECK(until([&] { return p->list<ChannelRec>(Cmd::ListChannels).size() == 4; }, 3000));
    }
    a.join(G, V);
    CHECK(until([&] { return a.st().voice == VState::Connected; }, 5000));
    b.join(G, V);
    CHECK(until([&] { return b.st().voice == VState::Connected; }, 5000));
    CHECK(until([&] { return a.st().e2ee && b.st().e2ee; }, 5000));
    CHECK(until([&] { return a.out.tone(700) > 0.8 && b.out.tone(440) > 0.8; }, 5000));
    printf("  two people: a hears %.2f, b hears %.2f\n", a.out.tone(700), b.out.tone(440));
    c.join(G, V);
    CHECK(until([&] { return c.out.tone(440) > 0.3 && c.out.tone(700) > 0.3 && a.out.tone(1100) > 0.3 && b.out.tone(1100) > 0.3; }, 8000));
    printf("  three people: c hears %.2f + %.2f\n", c.out.tone(440), c.out.tone(700));
    CHECK(a.list<VoiceRec>(Cmd::ListVoice).size() == 3);
    CHECK(until([&] { int n = 0; for (auto& v : a.list<VoiceRec>(Cmd::ListVoice)) n += v.speaking; return n == 3; }, 2000));
    // mute, deafen, volume
    b.voice(true, false);
    CHECK(until([&] { return a.out.tone(700) < 0.02 && a.out.tone(1100) > 0.8; }, 4000));
    CHECK(!b.st().sending);
    b.voice(false, false);
    CHECK(until([&] { return a.out.tone(700) > 0.3; }, 4000));
    c.voice(false, true);
    CHECK(until([&] { return c.out.rms() < 1; }, 4000));
    c.voice(false, false);
    // someone leaves: the group gets new keys, the others go on
    b.call(Cmd::LeaveVoice);
    CHECK(until([&] { return b.st().voice == VState::Idle && a.list<VoiceRec>(Cmd::ListVoice).size() == 2; }, 5000));
    sleep_ms(500);
    CHECK(until([&] { return a.out.tone(1100) > 0.9 && c.out.tone(440) > 0.9; }, 6000));
    // and comes back
    b.join(G, V);
    CHECK(until([&] { return b.out.tone(440) > 0.3 && b.out.tone(1100) > 0.3 && a.out.tone(700) > 0.3; }, 8000));
    // the signaling socket drops: resume, sound goes on
    int vr = s.voice_resumes;
    s.drop_voice(1001, 0);
    CHECK(until([&] { return s.voice_resumes == vr + 1 && a.st().voice == VState::Connected; }, 8000));
    CHECK(until([&] { return a.out.tone(700) > 0.3 && b.out.tone(440) > 0.3; }, 5000));
    // server ends the session: full rejoin
    int vi = s.voice_identifies;
    s.drop_voice(1001, 4006);
    CHECK(until([&] { return s.voice_identifies > vi && a.st().voice == VState::Connected; }, 15000));
    CHECK(until([&] { return a.out.tone(700) > 0.3 && b.out.tone(440) > 0.3; }, 10000));
    // the main connection drops during the call: the call survives
    s.kick_gateway(7);
    sleep_ms(1500);
    CHECK(until([&] { return a.st().conn == Conn::Online && a.st().voice == VState::Connected && a.out.tone(700) > 0.3; }, 8000));
    // bad network
    s.drop_percent = 10;
    s.reorder = true;
    sleep_ms(2500);
    printf("  10%% loss and reordering: a hears %.2f + %.2f\n", a.out.tone(700), a.out.tone(1100));
    CHECK(a.out.tone(700) > 0.25 && a.out.tone(1100) > 0.25);
    s.drop_percent = 0;
    s.reorder = false;
    // headset unplugged
    a.in.gone = true;
    CHECK(until([&] { return a.st().mic == Mic::Missing; }, 6000));
    a.in.gone = false;
    CHECK(until([&] { return a.st().mic == Mic::Ok; }, 6000));
    // change channel, then get removed by an admin
    c.join(G, V2);
    CHECK(until([&] { return c.st().voice == VState::Connected && c.st().voice_channel == V2; }, 8000));
    s.voice_kick(1003);
    CHECK(until([&] { return c.st().voice == VState::Idle; }, 5000));
    printf("  kicked: %s\n", c.st().toast);
    CHECK(s.plaintext_frames == plain0);
    CHECK(s.invalid_commits == inv0);
}

// Highest memory use of one client, with everybody else in another process. Thread stacks are extra.
static int memory()
{
    int fd[2], back[2];
    if (pipe(fd) || pipe(back)) return 1;
    pid_t pid = fork();
    if (pid == 0) {
        mock::Server s;
        s.bots = {{1001, tok(1), "alice"}};
        for (int i = 2; i < 10; ++i) s.bots.push_back({u64(1000 + i), tok(i), "p" + std::to_string(i)});
        s.guild_padding = 20000;
        tls_global_init(s.ca_pem.c_str());
        u32 n = u32(s.ca_pem.size());
        (void)!write(fd[1], &s.port, 2);
        (void)!write(fd[1], &n, 4);
        (void)!write(fd[1], s.ca_pem.data(), n);
        std::vector<std::unique_ptr<Peer>> ps;
        for (int i = 2; i < 10; ++i) ps.push_back(std::make_unique<Peer>(300 + 90 * i, tok(i), s.port));
        for (auto& p : ps) {
            until([&] { return p->st().conn == Conn::Online && !p->list<GuildRec>(Cmd::ListGuilds).empty(); }, 20000);
            p->id(Cmd::OpenGuild, G);
            until([&] { return p->list<ChannelRec>(Cmd::ListChannels).size() == 4; }, 5000);
            p->join(G, V);
        }
        char c;
        (void)!read(back[0], &c, 1);
        _exit(0);
    }
    u16 port;
    u32 n;
    (void)!read(fd[0], &port, 2);
    (void)!read(fd[0], &n, 4);
    std::string pem(n, 0);
    (void)!read(fd[0], &pem[0], n);
    mallopt(M_ARENA_MAX, 1);
    mallopt(M_MMAP_THRESHOLD, 1 << 30);
    const size_t base = mallinfo2().uordblks;
    std::atomic<size_t> peak{0};
    std::atomic<bool> stop{false};
    std::thread t([&] { while (!stop) { size_t u = mallinfo2().uordblks; if (u > peak) peak = u; usleep(300); } });
    auto show = [&](const char* w) { printf("  %-28s now %4zu KB, peak %4zu KB\n", w, (mallinfo2().uordblks - base) / 1024, (peak - base) / 1024); peak = 0; };
    tls_global_init(pem.c_str());
    show("certificates loaded");
    {
        ToneIn in(440);
        struct Quiet : AudioOut { bool open() override { return true; } bool write(const s16*) override { sleep_ms(20); return true; } void close() override {} } out;
        ClientConfig cfg;
        cfg.api_host = "localhost";
        cfg.api_port = port;
        cfg.load_token = [](std::string&) { return tok(1); };
        cfg.capture = [] { std::vector<u8> v(0x80000); v.resize(300000); return v; };
        cfg.in = &in;
        cfg.out = &out;
        Client c(cfg);
        auto call = [&](Cmd k, const void* p, size_t len) { static u8 o[kListBuf]; size_t ol; c.handle(u32(k), static_cast<const u8*>(p), len, o, sizeof o, ol); StateOut s; memcpy(&s, o, sizeof s); return s; };
        c.start();
        until([&] { return call(Cmd::GetState, nullptr, 0).conn == Conn::Online; }, 30000);
        sleep_ms(1500);
        show("online");
        call(Cmd::OpenGuild, &G, 8);
        sleep_ms(500);
        call(Cmd::OpenChannel, &T, 8);
        sleep_ms(500);
        show("chat open");
        JoinIn j{G, V};
        call(Cmd::JoinVoice, &j, sizeof j);
        CHECK(until([&] { return call(Cmd::GetState, nullptr, 0).e2ee; }, 15000));
        sleep_ms(6000);
        show("call with 9 people talking");
        call(Cmd::SendShot, &T, 8);
        sleep_ms(1500);
        show("screenshot during the call");
        c.stop();
    }
    stop = true;
    t.join();
    (void)!write(back[1], "x", 1);
    return g_fail != 0;
}

static u32 rnd() { static u32 x = 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }

static void fuzz(mock::Server& s)
{
    const std::string seed = "{\"t\":\"MESSAGE_CREATE\",\"s\":3,\"op\":0,\"d\":{\"id\":\"1\",\"content\":\"\\ud83d\\u0041<@1><:a:>\",\"mentions\":[{\"id\":\"1\"}],\"x\":[[],{},null,true]}}";
    for (int i = 0; i < 60000; ++i) {
        std::string t = seed;
        for (u32 k = rnd() % 6; k; --k) t[rnd() % t.size()] = char(rnd());
        if (rnd() % 4 == 0) t.resize(rnd() % t.size());
        JsonReader r([](JsonReader& j, JType, const std::string&) { j.at("d.mentions.#.id"); j.under("d"); });
        size_t cut = rnd() % (t.size() + 1);
        r.feed(t.data(), cut);
        r.feed(t.data() + cut, t.size() - cut);
        utf8_clean(t.data(), t.size(), true);
    }
    Peer a(440, tok(1), s.port);
    until([&] { return a.st().conn == Conn::Online; }, 5000);
    a.id(Cmd::OpenGuild, G);
    until([&] { return a.list<ChannelRec>(Cmd::ListChannels).size() == 4; }, 3000);
    a.id(Cmd::OpenChannel, T);
    // requests of every kind with random contents and tiny buffers
    for (int i = 0; i < 40000; ++i) {
        u8 in[64], out[4096];
        for (u8& b : in) b = u8(rnd());
        u32 cmd = rnd() % (u32(Cmd::Count) + 2);
        if (cmd == u32(Cmd::Reconnect) || cmd == u32(Cmd::SendText) || cmd == u32(Cmd::SendShot)) continue;
        size_t ol = 0, cap = rnd() % sizeof out;
        a.c->handle(cmd, in, rnd() % sizeof in, out, cap, ol);
        CHECK(ol <= cap);
    }
    // events with random contents
    for (int i = 0; i < 600; ++i) {
        static const char* ev[] = {"MESSAGE_CREATE", "MESSAGE_UPDATE", "GUILD_CREATE", "VOICE_STATE_UPDATE", "VOICE_SERVER_UPDATE", "MESSAGE_DELETE_BULK", "GUILD_DELETE", "READY"};
        std::string d = "{\"id\":\"" + to_str(rnd()) + "\",\"channel_id\":\"" + to_str(T) + "\",\"guild_id\":\"" + to_str(rnd() % 2 ? G : 7) + "\",\"content\":\"<<@!x><#><::>\\udfff\",\"mentions\":[{}],\"author\":[],\"members\":[[],{\"user\":3}],\"voice_states\":[{},7],\"ids\":[{}],\"endpoint\":\"\\n:0\",\"user_id\":\"1\",\"guilds\":{\"id\":4},\"user\":null}";
        s.broadcast(ev[rnd() % 7], d);
    }
    sleep_ms(500);
    CHECK(until([&] { return a.st().conn == Conn::Online; }, 5000));
    a.id(Cmd::OpenGuild, G);
}

// Hostile input during a call: damaged media frames and random signaling.
static void vfuzz(mock::Server& s)
{
    Peer a(440, tok(1), s.port), b(700, tok(2), s.port);
    for (Peer* p : {&a, &b}) {
        until([&] { return p->st().conn == Conn::Online; }, 8000);
        p->id(Cmd::OpenGuild, G);
        until([&] { return p->list<ChannelRec>(Cmd::ListChannels).size() == 4; }, 3000);
        p->join(G, V);
    }
    CHECK(until([&] { return a.out.tone(700) > 0.5; }, 15000));
    s.corrupt = true;
    sleep_ms(4000);
    s.corrupt = false;
    CHECK(until([&] { return a.out.tone(700) > 0.5; }, 5000));
    for (int i = 0; i < 400; ++i) {
        std::string m;
        for (u32 n = rnd() % 300; n; --n) m += char(rnd());
        s.voice_raw(1001, 2, std::string("\0\7", 2) + char(25 + rnd() % 7) + m);
        if (i % 10 == 0) sleep_ms(20);
        static const char* js[] = {"{\"op\":21,\"d\":{\"transition_id\":70000,\"protocol_version\":9}}", "{\"op\":22,\"d\":{}}", "{\"op\":24,\"d\":{\"epoch\":1,\"protocol_version\":7}}",
                                   "{\"op\":4,\"d\":{\"secret_key\":[1,2],\"mode\":\"x\"}}", "{\"op\":8,\"d\":{\"heartbeat_interval\":0}}", "{\"op\":13,\"d\":null}", "[]", "\xff"};
        s.voice_raw(1001, 1, js[rnd() % 8]);
    }
    CHECK(until([&] { return a.st().conn == Conn::Online; }, 5000));
    CHECK(a.st().voice != VState::Connected || a.st().conn == Conn::Online);
}

// ---- updates ----

static std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
static void spill(const std::string& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
static void le(std::string& s, u32 v, int n) { for (int i = 0; i < n; ++i) s += char(u64(v) >> (8 * i)); }
static std::string fake_nro(const std::string& ver, size_t body, char fill)
{
    std::string s(0x10, fill);
    s += "NRO0";
    le(s, 0, 4);
    le(s, u32(body), 4);
    s.resize(body, fill);
    std::string a = "ASET";
    le(a, 0, 4); le(a, 0x38, 4); le(a, 0, 4); le(a, 0, 4); le(a, 0, 4); le(a, 0x38, 4); le(a, 0, 4); le(a, 0x4000, 4); le(a, 0, 4);
    a.resize(0x38 + 0x4000);
    a.replace(0x38 + 0x3060, ver.size(), ver);
    return s + a;
}
struct ZipOpt { int method = 0; u32 size_off = 0; std::string rename0; bool drop2 = false, twice = false; };
static std::string make_zip(const std::string* f, ZipOpt o = {})
{
    std::string z, d;
    int n = 0;
    auto put = [&](const std::string& name, const std::string& data) {
        const u32 at = u32(z.size());
        z += std::string("PK\3\4", 4); le(z, 10, 2); le(z, 0, 2); le(z, u32(o.method), 2); le(z, 0, 8); le(z, u32(data.size()), 4); le(z, u32(data.size()), 4); le(z, u32(name.size()), 2); le(z, 0, 2);
        z += name + data;
        d += std::string("PK\1\2", 4); le(d, 10, 2); le(d, 10, 2); le(d, 0, 2); le(d, u32(o.method), 2); le(d, 0, 8); le(d, u32(data.size()) + o.size_off, 4); le(d, u32(data.size()) + o.size_off, 4);
        le(d, u32(name.size()), 2); le(d, 0, 2); le(d, 0, 2); le(d, 0, 2); le(d, 0, 2); le(d, 0, 4); le(d, at, 4);
        d += name;
        ++n;
    };
    put("README.txt", "hello");
    put("config/discordnx/token.txt", "EVIL");
    put("../../evil.txt", "EVIL");
    for (int i = 0; i < 3; ++i) if (!(i == 2 && o.drop2)) put(i == 0 && !o.rename0.empty() ? o.rename0 : kSwapItems[i].path + 1, f[i]);
    if (o.twice) put(kSwapItems[2].path + 1, f[2]);
    const u32 at = u32(z.size());
    z += d + std::string("PK\5\6", 4); le(z, 0, 4); le(z, u32(n), 2); le(z, u32(n), 2); le(z, u32(d.size()), 4); le(z, at, 4); le(z, 0, 2);
    return z;
}
static std::string sha_of(const std::string& s) { spill("/tmp/dnx_sha", s); return file_sha256("/tmp/dnx_sha"); }

static int g_steps, g_stop_at;
static bool g_crash;
struct PowerCut {};
static bool step_hook() { if (++g_steps != g_stop_at) return true; if (g_crash) throw PowerCut{}; return false; }

static void update_test(mock::Server& s)
{
    char tmpl[] = "/tmp/dnxsdXXXXXX";
    const std::string root = mkdtemp(tmpl);
    const std::string older[3] = {fake_nro("1.0.1", 5000, 'a'), fake_nro("1.0.1", 6000, 'b'), "PFS0" + std::string(9000, 'c')};
    const std::string newer[3] = {fake_nro("1.0.2", 500000, 'x'), fake_nro("1.0.2", 400000, 'y'), "PFS0" + std::string(1500000, 'z')};
    auto reset = [&] {
        (void)!system(("rm -rf " + root + "/*; mkdir -p " + root + "/switch/discordnx " + root + "/switch/.overlays " + root + "/atmosphere/contents/4200000000D15C0D " + root + "/config/discordnx").c_str());
        for (int i = 0; i < 3; ++i) spill(root + kSwapItems[i].path, older[i]);
        spill(root + "/config/discordnx/token.txt", "keep me");
    };
    auto holds = [&](const std::string* f) { for (int i = 0; i < 3; ++i) if (slurp(root + kSwapItems[i].path) != f[i]) return false; return slurp(root + "/config/discordnx/token.txt") == "keep me" && access("/tmp/evil.txt", F_OK) != 0; };
    auto clean = [&] { return system(("test -z \"$(ls -A " + root + "/config/discordnx/update 2>/dev/null)\"").c_str()) == 0; };

    int v[3];
    CHECK(parse_version("v1.0.2", v) && v[2] == 2 && parse_version("10.20.3", v) && !parse_version("1.0", v) && !parse_version("1.0.2-rc", v) && !parse_version("1..2", v) && !parse_version("99999.0.0", v));
    CHECK(compare_versions("1.0.10", "1.0.9") > 0 && compare_versions("v1.0.1", "1.0.1") == 0 && compare_versions("0.9.9", "1.0.0") < 0);

    // Every change of a file can be the last one before a power cut, or can fail.
    for (bool crash : {true, false}) {
        int done_new = 0, done_old = 0, cuts = 0;
        for (g_stop_at = 1; g_stop_at < 60; ++g_stop_at) {
            reset();
            swap_test_hook = nullptr;
            swap_prepare(root);
            SwapSet set;
            for (int i = 0; i < 3; ++i) { spill(swap_new(root, i), newer[i]); set.use[i] = true; set.sha[i] = sha_of(newer[i]); }
            g_steps = 0;
            g_crash = crash;
            swap_test_hook = step_hook;
            bool ok = false, cut = false;
            try { ok = swap_commit(root, set); } catch (PowerCut&) { cut = true; }
            const bool used = g_steps >= g_stop_at;
            if (cut) {
                ++cuts;
                // A second power cut while recovering, too.
                for (int again = 1; again < 40; ++again) {
                    g_steps = 0;
                    int keep = g_stop_at;
                    g_stop_at = again;
                    bool c2 = false;
                    try { swap_recover(root); } catch (PowerCut&) { c2 = true; }
                    g_stop_at = keep;
                    if (!c2) break;
                }
            }
            else CHECK(ok == holds(newer) && (ok || holds(older)));
            swap_test_hook = nullptr;
            swap_recover(root);
            const bool n = holds(newer), o = holds(older);
            CHECK(n || o);
            if (!(n || o)) printf("  mixed files at step %d, crash %d\n", g_stop_at, crash);
            CHECK(!swap_recover(root) && swap_prepare(root) && clean());
            done_new += n; done_old += o;
            if (!used) break;
        }
        printf("  %s at each of %d steps: %d ended new, %d old, %d cuts\n", crash ? "power cut" : "failure", g_stop_at - 1, done_new, done_old, cuts);
        CHECK(done_new > 0 && done_old > 0);
    }
    swap_test_hook = nullptr;
    // A new file that went bad between the check and the swap.
    reset(); swap_prepare(root);
    { SwapSet set; for (int i = 0; i < 3; ++i) { spill(swap_new(root, i), newer[i]); set.use[i] = true; set.sha[i] = sha_of(newer[i]); } spill(swap_new(root, 2), "bad"); CHECK(!swap_commit(root, set) && holds(older) && clean()); }
    // Damaged markers.
    for (const char* t : {"", "x", "zz"}) { reset(); swap_prepare(root); spill(root + "/config/discordnx/update/go", std::string(t) + std::string(t[0] == 'z' ? 193 : 0, 'q')); CHECK(swap_recover(root) && holds(older) && clean()); }

    // The whole way, over TLS.
    std::string zip = make_zip(newer), tag = "v1.0.2", asset = "discordnx-1_0_2.zip", digest, served, location, release_extra;
    std::atomic<int> dl{0}, cut_at{0}, api_status{200};
    std::string api_head;
    std::mutex wm;
    bool redirect = true;
    s.web = [&](const std::string&, const std::string& path, const std::string& head) -> std::string {
        Lock l(wm);
        if (path == "/repos/own/app/releases/latest") {
            api_head = head;
            std::string j = "{\"url\":\"x\",\"tag_name\":\"" + tag + "\",\"draft\":false,\"prerelease\":false" + release_extra + ",\"author\":{\"name\":\"n\",\"size\":5},\"assets\":["
                "{\"name\":\"discordnx.nro\",\"uploader\":{\"name\":\"q\"},\"state\":\"uploaded\",\"size\":5,\"digest\":null},"
                "{\"name\":\"" + asset + "\",\"uploader\":{\"login\":\"q\"},\"state\":\"uploaded\",\"size\":" + to_str(zip.size()) + ",\"digest\":" + (digest.empty() ? "null" : "\"" + digest + "\"") + "}],\"body\":\"" + std::string(100000, 'n') + "\"}";
            return "HTTP/1.1 " + to_str(u64(api_status)) + " X\r\nContent-Length: " + to_str(j.size()) + "\r\n\r\n" + j;
        }
        if (path == "/own/app/releases/download/" + tag + "/" + asset && redirect)
            return "HTTP/1.1 302 Found\r\nContent-Security-Policy: " + std::string(6000, 'c') + "\r\nLocation: " + location + "\r\nContent-Length: 4\r\n\r\nmove";
        if (path == "/files/1?sig=a%2Fb") {
            ++dl;
            std::string r = "HTTP/1.1 200 OK\r\nContent-Length: " + to_str(served.size()) + "\r\n\r\n" + served;
            if (cut_at) r.resize(size_t(cut_at));
            return r;
        }
        return "";
    };
    UpdateConfig c;
    c.repo = "own/app"; c.root = root; c.api_host = c.web_host = "localhost"; c.port = s.port; c.file_hosts = {"localhost"};
    std::atomic<bool> stop{false};
    Release r;
    std::string why;
    auto fresh = [&] { Lock l(wm); zip = make_zip(newer); served = zip; digest = "sha256:" + sha_of(zip); tag = "v1.0.2"; asset = "discordnx-1_0_2.zip"; location = "https://localhost:" + to_str(s.port) + "/files/1?sig=a%2Fb"; cut_at = 0; redirect = true; release_extra.clear(); api_status = 200; };
    auto attempt = [&] {
        reset();
        why.clear();
        if (check_release(c, "1.0.1", r, why, &stop) != CheckResult::Newer) return false;
        return install_release(c, r, why, nullptr, &stop);
    };
    auto refused = [&](const char* what) { const bool ok = attempt(); CHECK(!ok && holds(older) && clean()); printf("  %-22s %s\n", what, why.c_str()); fresh(); };
    fresh();
    CHECK(attempt() && holds(newer) && clean() && dl == 1);
    CHECK(api_head.find("Authorization") == std::string::npos && api_head.find("User-Agent: discordnx/") != std::string::npos);
    CHECK(check_release(c, "1.0.2", r, why, &stop) == CheckResult::Current && check_release(c, "1.1.0", r, why, &stop) == CheckResult::Current);
    release_extra = ",\"prerelease\":true"; CHECK(check_release(c, "1.0.1", r, why, &stop) == CheckResult::Current);
    api_status = 404; CHECK(check_release(c, "1.0.1", r, why, &stop) == CheckResult::Current); fresh();
    for (const char* n : {"discordnx-1.0.2.zip", "Discordnx_1_0_2.zip"}) { { Lock l(wm); asset = n; } CHECK(attempt() && holds(newer)); }
    fresh();
    api_status = 403; refused("rate limited");
    cut_at = 700000; refused("cut off");
    served[900000] ^= 1; refused("one bit changed");
    served += "more"; refused("longer");
    served.resize(served.size() - 9); refused("shorter");
    digest.clear(); refused("no digest");
    digest = "sha256:" + std::string(64, 'g'); refused("bad digest");
    location = "https://evil.example/files/1"; refused("unknown host");
    location = "http://localhost:" + to_str(s.port) + "/files/1?sig=a%2Fb"; refused("not https");
    location = "https://localhost.evil.example/x"; refused("look-alike host");
    location = "https://localhost:1/x"; refused("other port");
    location = "https://localhost:" + to_str(s.port) + "/own/app/releases/download/v1.0.2/discordnx-1_0_2.zip"; refused("endless redirect");
    asset = "discordnx-1.0.3.zip"; refused("other version's file");
    tag = "latest"; refused("no version");
    tag = "v1.0.3"; asset = "discordnx-1.0.3.zip"; refused("wrong version inside");
    auto pack = [&](ZipOpt o, const char* what) { zip = served = make_zip(newer, o); digest = "sha256:" + sha_of(zip); refused(what); };
    { ZipOpt o; o.method = 8; pack(o, "compressed"); }
    { ZipOpt o; o.drop2 = true; pack(o, "service missing"); }
    { ZipOpt o; o.twice = true; pack(o, "file twice"); }
    { ZipOpt o; o.rename0 = "switch/discordnx/../x"; pack(o, "wrong path"); }
    { ZipOpt o; o.size_off = 50000000; pack(o, "size lies"); }
    { ZipOpt o; o.size_off = 1400000; pack(o, "size past the end"); }
    // An overlay that was deleted on purpose stays away.
    reset(); ::remove((root + kSwapItems[1].path).c_str());
    CHECK(check_release(c, "1.0.1", r, why, &stop) == CheckResult::Newer && install_release(c, r, why, nullptr, &stop));
    CHECK(!file_exists(root + kSwapItems[1].path) && slurp(root + kSwapItems[0].path) == newer[0] && slurp(root + kSwapItems[2].path) == newer[2]);
    // Random damage to the package itself must never crash or take effect partly.
    reset();
    u32 x = 5;
    for (int i = 0; i < 400; ++i) {
        std::string z = make_zip(older);
        for (int k = 0; k < 4; ++k) { x = x * 1664525 + 1013904223; const size_t tail = 900; z[z.size() - 1 - (x >> 8) % tail] = char(x >> 3); }
        if (i % 5 == 0) z.resize((x >> 4) % z.size());
        spill(root + "/config/discordnx/p.zip", z);
        swap_prepare(root);
        SwapSet set;
        if (unpack_release(c, root + "/config/discordnx/p.zip", "1.0.1", set, why)) for (int k = 0; k < 3; ++k) CHECK(set.use[k] && set.sha[k].size() == 64);
    }
    swap_prepare(root);

    // Through the service, as the app does it.
    fresh(); reset();
    {
        Peer p(440, tok(1), s.port, [&](ClientConfig& g) { g.update = c; g.version = "1.0.1"; });
        CHECK(until([&] { return p.st().update == Upd::Available; }, 15000));
        CHECK(std::string(p.st().update_version) == "1.0.2" && std::string(p.st().toast).find("1.0.2") != std::string::npos);
        until([&] { return p.st().conn == Conn::Online; }, 5000);
        u32 rc;
        p.id(Cmd::OpenGuild, G);
        until([&] { return p.list<ChannelRec>(Cmd::ListChannels).size() == 4; }, 3000);
        p.join(G, V);
        p.call(Cmd::InstallUpdate, nullptr, 0, &rc);
        CHECK(p.st().update == Upd::Available && std::string(p.st().toast).find("Leave the call") == 0);
        p.call(Cmd::LeaveVoice);
        p.call(Cmd::InstallUpdate, nullptr, 0, &rc);
        CHECK(rc == 0 && until([&] { return p.st().update == Upd::Installed; }, 8000));
        CHECK(holds(newer) && clean());
        p.call(Cmd::InstallUpdate, nullptr, 0, &rc);
        CHECK(rc != 0 && !p.c->quitting());
        p.call(Cmd::Quit, nullptr, 0, &rc);
        CHECK(rc == 0 && p.c->quitting());
        u64 t = now_ms();
        p.c->stop();
        CHECK(now_ms() - t < 3000);
        CHECK(log_text().find("made-up-token") == std::string::npos);
    }
    s.web = nullptr;
    (void)!system(("rm -rf " + root).c_str());
}

// Checks a finished package, and that a real answer from GitHub (saved to a file) is understood.
static int package_test(const char* zip, const char* ver, const char* json)
{
    mock::Server s;
    if (!tls_global_init(s.ca_pem.c_str())) return 1;
    char tmpl[] = "/tmp/dnxpkXXXXXX";
    UpdateConfig c;
    c.repo = "modforgeyt/DiscordNX"; c.root = mkdtemp(tmpl); c.api_host = c.web_host = "localhost"; c.port = s.port;
    for (int i = 0; i < 3; ++i) { std::string p = c.root + kSwapItems[i].path; (void)!system(("mkdir -p $(dirname " + p + ")").c_str()); spill(p, "old"); }
    CHECK(swap_prepare(c.root));
    SwapSet set;
    std::string why;
    CHECK(unpack_release(c, zip, ver, set, why) && swap_commit(c.root, set));
    printf("  package: %s\n", why.empty() ? "installs" : why.c_str());
    (void)!system(("cd " + c.root + " && find . -type f | xargs sha256sum").c_str());
    s.web = [&](const std::string&, const std::string& path, const std::string&) { std::string j = slurp(json); return path == "/repos/modforgeyt/DiscordNX/releases/latest" ? "HTTP/1.1 200 OK\r\nContent-Length: " + to_str(j.size()) + "\r\n\r\n" + j : std::string(); };
    Release r;
    std::atomic<bool> stop{false};
    CHECK(check_release(c, "0.9.9", r, why, &stop) == CheckResult::Newer);
    printf("  release: %s %s %s %llu\n", r.version.c_str(), r.asset.c_str(), r.sha.c_str(), (unsigned long long)r.size);
    CHECK(check_release(c, ver, r, why, &stop) == CheckResult::Current);
    printf("%d checks passed, %d failed\n", g_ok, g_fail);
    return g_fail != 0;
}

static void tls()
{
    // A server whose certificate isn't signed by a trusted root must be refused.
    mock::Server other;
    other.bots = {{1, tok(1), "x"}};
    TlsConn t;
    std::atomic<bool> stop{false};
    CHECK(!t.connect("localhost", other.port, 4000, &stop));
    printf("  untrusted server: %s\n", t.error().c_str());
}

int main(int argc, char** argv)
{
    std::string what = argc > 1 ? argv[1] : "all";
    if (what == "memory") return memory();
    if (what == "package" && argc > 4) return package_test(argv[2], argv[3], argv[4]);
    mock::Server s;
    s.bots = {{1001, tok(1), "alice"}, {1002, tok(2), "bo"}, {1003, tok(3), "cy"}};
    if (!tls_global_init(s.ca_pem.c_str())) return 1;
    auto run = [&](const char* n, auto f) { if (what == "all" || what == n) { printf("%s\n", n); fflush(stdout); f(); } };
    run("unit", [&] { unit(); });
    run("tls", [&] { tls(); });
    run("update", [&] { update_test(s); });
    run("chat", [&] { chat(s); });
    run("big", [&] { big(s); });
    run("voice", [&] { voice(s, false); });
    run("voice2", [&] { voice(s, true); });
    run("vfuzz", [&] { vfuzz(s); });
    run("fuzz", [&] { fuzz(s); });
    printf("%d checks passed, %d failed\n", g_ok, g_fail);
    return g_fail != 0;
}
