// Takes pictures of the interface filled with made-up people, servers and messages.
#include "soft_canvas.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
using namespace dnx;

static const char* const kPeople[] = {"Juniper", "Marlo", "PixelOtter", "Tamsin", "Bramble", "Kit", "Odessa", "Finch", "Wren", "Sol", "Ivo", "Nettle", "Quill", "Hazel", "Rook"};
static const char* const kGuilds[] = {"Cozy Couch Co-op", "Kart Night", "Pixel Garden", "Rhythm Room", "Space Potatoes", "Book Dragons", "Trail Snacks"};
static const char* const kText[][2] = {
    {"1", "Kart night starts at 8, who's in?"}, {"2", "me! let me grab a snack first"}, {"2", "also my left stick drifts so go easy"},
    {"4", "I made a track with way too many jumps"}, {"0", "In. I'm on the couch with the Switch, talking from the overlay"},
    {"1", "Nice, the call is open in Game night. Hop in whenever you want, we'll do a few warm-up rounds before the real cup starts."}, {"3", "\xC2\xA1Voy en cinco minutos!"}};

// Computer fonts lack the Switch's button symbols, so letters in circles stand in for them.
struct DemoCanvas : SoftCanvas {
    using SoftCanvas::SoftCanvas;
    static std::string swap(std::string s) {
        static const char* const m[][2] = {{"\uE0E0", "\u24B6"}, {"\uE0E1", "\u24B7"}, {"\uE0E2", "\u24CD"}, {"\uE0E3", "\u24CE"}, {"\uE0E4", "\u24C1"}, {"\uE0E5", "\u24C7"}, {"\uE0EF", "\u2295"}, {"\uE0F0", "\u2296"}};
        for (auto& k : m) for (size_t i; (i = s.find(k[0])) != std::string::npos;) s.replace(i, 3, k[1]);
        return s;
    }
    void text(int x, int y, int z, uint32_t c, const std::string& s) override { SoftCanvas::text(x, y, z, c, swap(s)); }
    int measure(int z, const std::string& s) override { return SoftCanvas::measure(z, swap(s)); }
};

struct DemoApi : Api {
    StateOut st{};
    int talk = 0, people = 6;
    DemoApi() {
        st.version = kProtoVersion; st.rev_guilds = st.rev_channels = st.rev_messages = st.rev_voice = 1;
        st.self_id = 100; st.conn = Conn::Online; st.voice = VState::Idle; st.mic = Mic::Ok; st.mic_level = 60; st.e2ee = 1; st.volume = 100; st.mic_gain = 100; st.sound = 1; st.update = Upd::Current;
        strcpy(st.self_name, kPeople[0]); strcpy(st.status, "Online"); strcpy(st.version_name, DNX_VERSION);
    }
    template <class T> static void put(std::string& o, const T& t) { o.append(reinterpret_cast<const char*>(&t), sizeof t); }
    static void picture(std::string& o, uint64_t id) {
        const int k = int(id % 7);
        for (int y = 0; y < kPicSide; ++y) for (int x = 0; x < kPicSide; ++x) {
            float h = float(id * 47 % 360) / 60, t = float(y) / kPicSide;
            auto ch = [&](float n) { float a = std::fmod(n + h, 6.f); float v = a < 1 ? a : a < 3 ? 1 : a < 4 ? 4 - a : 0; return 0.35f + 0.5f * v * (1 - 0.4f * t); };
            float r = ch(2), g = ch(0), b = ch(4), u = float(x - 48), w = float(y - 48);
            bool ink = k == 0 ? w > 14 + 7 * std::sin(u / 9) : k == 1 ? std::hypot(u, w) < 24 : k == 2 ? std::fabs(u) + std::fabs(w) < 32 : k == 3 ? (int(u + w + 200) / 14) % 2 : k == 4 ? (w > std::fabs(u + 8) - 14 && w < 26) : k == 5 ? std::hypot(u, w + 6) < 20 || w > 24 : std::fabs(std::hypot(u, w) - 24) < 7;
            if (ink) { r = r * 0.35f + 0.62f; g = g * 0.35f + 0.6f; b = b * 0.35f + 0.55f; }
            put(o, uint16_t(int(std::fmin(r, 1) * 31) << 11 | int(std::fmin(g, 1) * 63) << 5 | int(std::fmin(b, 1) * 31)));
        }
    }
    bool call(Cmd c, const void* in, size_t, std::string& o, uint32_t& rc) override {
        rc = 0; o.clear();
        auto id = [&] { IdIn a; memcpy(&a, in, 8); return a.id; };
        auto off = [&] { ListIn a; memcpy(&a, in, 4); return a.offset; };
        auto voice = [&](uint64_t ch) {
            const int n = ch == 22 || !ch ? people : ch == 23 ? 2 : 0;
            put(o, ListHead{1, uint32_t(n), uint32_t(n), 0});
            for (int i = 0; i < n; ++i) { VoiceRec v{}; const int p = ch == 23 ? i + 9 : st.voice == VState::Idle ? i + 1 : i; v.id = uint64_t(100 + p); v.self = p == 0; v.muted = p == 3 || p == 7; v.deafened = p == 7; v.speaking = st.voice != VState::Idle && (p == talk || p == 2); strcpy(v.name, kPeople[p]); put(o, v); }
        };
        switch (c) {
        case Cmd::GetState: put(o, st); break;
        case Cmd::ListGuilds: put(o, ListHead{1, 7, 7, 0}); for (int i = 0; i < 7; ++i) { GuildRec g{}; g.id = uint64_t(200 + i); g.unread = i == 1 || i == 4; strcpy(g.name, kGuilds[i]); put(o, g); } break;
        case Cmd::OpenGuild: st.guild = id(); ++st.rev_channels; break;
        case Cmd::ListChannels: {
            struct { int id, type; const char* n; int unread, mem; } l[] = {{10, 4, "HANGOUT", 0, 0}, {11, 0, "general", 0, 0}, {12, 0, "clips-and-pictures", 1, 0}, {13, 0, "game-night", 0, 0}, {20, 4, "CALLS", 0, 0}, {22, 2, "Game night", 0, people}, {23, 2, "Quiet corner", 0, 2}, {24, 2, "Music", 0, 0}};
            put(o, ListHead{1, 8, 8, 0}); for (auto& x : l) { ChannelRec r{}; r.id = uint64_t(x.id); r.type = uint8_t(x.type); r.unread = uint8_t(x.unread); r.members = uint16_t(x.mem); strcpy(r.name, x.n); put(o, r); } break; }
        case Cmd::OpenChannel: st.channel = id(); ++st.rev_messages; break;
        case Cmd::ListMessages: { const uint32_t n = 7, f = off(); put(o, ListHead{1, n, n - f, 0}); for (uint32_t i = f; i < n; ++i) { MsgHead m{}; int p = atoi(kText[i][0]); m.id = i + 1; m.author = uint64_t(100 + p); m.unix_time = 1766534400 + i * 80; m.author_len = uint16_t(strlen(kPeople[p])); m.text_len = uint16_t(strlen(kText[i][1])); m.mine = p == 0; put(o, m); o += kPeople[p]; o += kText[i][1]; } break; }
        case Cmd::JoinVoice: st.voice = VState::Connected; st.voice_guild = st.guild; st.voice_channel = 22; st.sending = 1; strcpy(st.voice_name, "Game night"); ++st.rev_voice; break;
        case Cmd::ListVoice: voice(id()); break;
        case Cmd::SetVoice: { VoiceSetIn v; memcpy(&v, in, sizeof v); st.muted = v.muted; st.deafened = v.deafened; st.volume = v.volume; st.mic_gain = v.mic_gain; break; }
        case Cmd::GetPic: { PicIn p; memcpy(&p, in, sizeof p); const bool none = p.id == 103 || p.id == 205; put(o, PicOut{none ? PicState::None : PicState::Ready, 0}); if (!none) picture(o, p.id); break; }
        default: break;
        }
        return true;
    }
    bool start_service() override { return true; }
};

int main(int argc, char** argv)
{
    std::ifstream f(argc > 1 ? argv[1] : "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", std::ios::binary);
    std::vector<unsigned char> font((std::istreambuf_iterator<char>(f)), {});
    std::ifstream f2(argc > 2 ? argv[2] : "", std::ios::binary);
    std::vector<unsigned char> extra((std::istreambuf_iterator<char>(f2)), {});
    (void)!system("mkdir -p /tmp/shots /tmp/demo_sd/config/discordnx");
    { std::ofstream l("/tmp/demo_sd/config/discordnx/log.txt"); l << "[1] discordnx started\n"; }
    for (bool ovl : {false, true}) {
        DemoApi api;
        LogShare logs("/tmp/demo_sd");
        Ui ui(api, ovl);
        ui.logs = &logs;
        ui.network = [](bool) { return 0x0100007Fu; };
        ui.random = [](uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) p[i] = uint8_t(i * 37); };
        const int W = ovl ? 448 : 1280;
        DemoCanvas cv(W, 720);
        cv.add_font(font.data());
        if (!extra.empty()) cv.add_font(extra.data());
        std::vector<uint32_t> px(size_t(W) * 720);
        cv.target(px.data(), W);
        uint64_t t = 1000;
        auto run = [&](int n) { while (n--) { t += 16; ui.update(t); ui.draw(cv); } };
        auto press = [&](uint32_t k) { Input in; in.down = in.held = k; ui.input(in, t); ui.input(Input{}, t); run(2); };
        auto shot = [&](const char* n) {
            run(120);
            std::ofstream o(std::string("/tmp/shots/demo_") + (ovl ? "overlay_" : "app_") + n + ".ppm", std::ios::binary);
            o << "P6 " << W << " 720 255\n";
            for (uint32_t p : px) { char c[3] = {char(p), char(p >> 8), char(p >> 16)}; o.write(c, 3); }
        };
        shot("1_servers");
        press(KeyA); shot("2_channels");
        press(KeyA); shot("3_chat");
        press(KeyB); run(5); press(KeyDown); press(KeyDown); press(KeyDown); press(KeyA); shot("4_call");
        press(KeyB); shot("5_channels_in_call");
        api.people = 15; press(KeyA); shot("6_big_call");
        api.people = 1; api.st.mic = Mic::Missing; shot("7_alone");
        press(KeyB); press(KeyB); press(KeyL); press(KeyL); for (int i = 0; i < 9; ++i) press(KeyDown); press(KeyA); shot("8_settings");
        for (int i = 0; i < 9; ++i) press(KeyDown);
        press(KeyA); shot("9_logs");
    }
}
