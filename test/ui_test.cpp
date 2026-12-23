// Drives the real interface against the pretend Discord server and saves pictures of each screen.
#include "client.h"
#include "mock_server.h"
#include "soft_canvas.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace dnx;
static int g_fail, g_ok;
#define CHECK(c) do { if (c) ++g_ok; else { ++g_fail; printf("FAIL %d %s\n", __LINE__, #c); } } while (0)

struct Tone : AudioIn {
    double ph = 0; u64 next = 0;
    bool open() override { next = now_ms(); return true; }
    bool read(s16* m) override { next += 20; u64 t = now_ms(); if (next > t) sleep_ms(u32(next - t)); for (int i = 0; i < kFrame; ++i) m[i] = s16(6000 * sin(ph += 0.06)); return true; }
    void close() override {}
};
struct Null : AudioOut {
    bool open() override { return true; }
    bool write(const s16*) override { sleep_ms(20); return true; }
    void close() override {}
};
struct LocalApi : Api {
    Client* c = nullptr;
    bool call(Cmd k, const void* in, size_t n, std::string& out, uint32_t& rc) override {
        if (!c) return false;
        out.assign(kListBuf, 0);
        size_t ol = 0;
        rc = c->handle(u32(k), static_cast<const u8*>(in), n, reinterpret_cast<u8*>(&out[0]), out.size(), ol);
        out.resize(ol);
        return true;
    }
    bool start_service() override { return false; }
};
static std::vector<unsigned char> load(const char* p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
static std::string tok(int i) { return "made-up-token-for-the-tests.not-a.real-one-" + std::to_string(i); }

struct View {
    Ui ui; SoftCanvas cv; std::vector<uint32_t> px; std::string name;
    View(Api& a, bool ovl, std::string n) : ui(a, ovl), cv(ovl ? 448 : 1280, 720), px(size_t(cv.width() * 720)), name(std::move(n)) { cv.target(px.data(), cv.width()); }
    void frames(int n) { for (int i = 0; i < n; ++i) { ui.update(now_ms()); std::fill(px.begin(), px.end(), 0xFF406080u); ui.draw(cv); sleep_ms(16); } }
    void press(uint32_t k, int n = 1) { while (n--) { Input in; in.down = in.held = k; ui.input(in, now_ms()); ui.input(Input{}, now_ms()); ui.update(now_ms()); ui.draw(cv); } }
    void touch(int x, int y) { Input in; in.touched = in.touching = true; in.tx = x; in.ty = y; ui.input(in, now_ms()); ui.input(Input{}, now_ms()); }
    void shot(const char* s) {
        frames(2);
        std::ofstream f("/tmp/shots/" + name + "_" + s + ".ppm", std::ios::binary);
        f << "P6 " << cv.width() << " 720 255\n";
        for (uint32_t p : px) { char c[3] = {char(p), char(p >> 8), char(p >> 16)}; f.write(c, 3); }
    }
};

int main()
{
    (void)!system("mkdir -p /tmp/shots");
    auto f1 = load("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
    mock::Server s;
    s.bots = {{1001, tok(1), "alice"}, {1002, tok(2), "bo"}};
    tls_global_init(s.ca_pem.c_str());
    for (bool ovl : {false, true}) {
        Tone in, in2; Null out, out2;
        std::string token;
        auto cfg = [&](std::string* t, AudioIn* i, AudioOut* o) {
            ClientConfig c;
            c.api_host = "localhost"; c.api_port = s.port; c.in = i; c.out = o;
            c.load_token = [t](std::string& why) { if (t->empty()) why = "No bot token yet. Put it in config/discordnx/token.txt on the SD card."; return *t; };
            c.capture = [] { return std::vector<u8>(5000, 1); };
            return c;
        };
        std::string t2 = tok(2);
        LocalApi api;
        View v(api, ovl, ovl ? "overlay" : "app");
        CHECK(v.cv.add_font(f1.data()));
        v.shot("0_down");
        Client a(cfg(&token, &in, &out)), b(cfg(&t2, &in2, &out2));
        api.c = &a;
        a.start();
        b.start();
        sleep_ms(200);
        v.frames(30);
        v.shot("1_notoken");
        v.press(KeyA);
        v.shot("2_help");
        v.press(KeyB);
        token = tok(1);
        v.press(KeyDown);
        v.press(KeyA);
        for (int i = 0; i < 100 && a.controls().volume && i < 100; ++i) v.frames(1);
        v.shot("3_servers");
        // second person joins the call
        LocalApi bapi; bapi.c = &b;
        std::string o; uint32_t rc;
        IdIn g{500000000000000001ULL};
        for (int i = 0; i < 100; ++i) { bapi.call(Cmd::OpenGuild, &g, 8, o, rc); if (!rc) break; sleep_ms(30); }
        sleep_ms(300);
        JoinIn j{g.id, 600000000000000002ULL};
        bapi.call(Cmd::JoinVoice, &j, sizeof j, o, rc);
        CHECK(rc == 0);
        v.press(KeyA);
        v.frames(40);
        v.shot("4_channels");
        v.press(KeyA);
        v.frames(40);
        s.broadcast("MESSAGE_CREATE", "{\"id\":\"1800000000000000000\",\"channel_id\":\"600000000000000001\",\"guild_id\":\"500000000000000001\",\"content\":\"A longer message that has to wrap over several lines, with a very long address: https://example.com/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa and more words after it\",\"type\":0,\"author\":{\"id\":\"5\",\"username\":\"dana\"}}");
        v.frames(30);
        size_t before;
        { Lock l(s.om); before = s.posted.size(); }
        if (ovl) {
            v.press(KeyA);
            v.press(KeyX);
            v.press(KeyA);                 // "Q"
            v.press(KeyX);
            v.press(KeyRight);
            v.press(KeyA, 3);              // "www"
            v.press(KeyB);                 // erases one
            v.touch(20 + 40 * 5 + 10, 500);
            v.shot("6_keyboard");
            v.press(KeyPlus);
            v.frames(30);
            Lock l(s.om);
            CHECK(s.posted.size() == before + 1 && s.posted.back().find("\"content\":\"Qww") != std::string::npos);
        }
        else {
            v.ui.system_keyboard = [](const std::string&, std::string& t) { t = "typed text"; return true; };
            v.press(KeyA);
            v.frames(30);
            Lock l(s.om);
            CHECK(s.posted.size() == before + 1 && s.posted.back().find("typed text") != std::string::npos);
        }
        v.press(KeyY);
        v.frames(30);
        v.shot("5_chat");
        v.press(KeyB);
        v.press(KeyDown);
        v.press(KeyA);                     // joins the voice channel
        v.frames(160);
        v.shot("7_voice");
        v.press(KeyDown, 2);
        v.press(KeyRight, 3);
        CHECK(a.controls().volume == 130);
        v.press(KeyMinus);
        CHECK(a.controls().muted);
        v.press(KeyMinus);
        v.press(KeyB);
        v.frames(20);
        v.shot("8_channels_in_call");
        v.press(KeyB);
        v.press(KeyDown, 10);
        v.press(KeyA);
        v.shot("9_settings");
        // random pressing must never crash or leave a dead end
        u32 x = 77;
        for (int i = 0; i < 6000; ++i) {
            x = x * 1664525 + 1013904223;
            uint32_t k = 1u << (x >> 13) % 14;
            if (v.ui.wants_exit()) break;
            v.press(k);
            if (x >> 28 == 3) v.touch(int(x >> 9) % 1300, int(x >> 5) % 720);
        }
        a.stop();
        b.stop();
    }
    // Update rows, and a background part of another version.
    s.web = [&](const std::string&, const std::string& path, const std::string&) -> std::string {
        if (path != "/repos/own/app/releases/latest") return "";
        std::string j = "{\"tag_name\":\"v9.0.0\",\"assets\":[{\"name\":\"discordnx-9_0_0.zip\",\"state\":\"uploaded\",\"size\":5000,\"digest\":\"sha256:" + std::string(64, 'a') + "\"}]}";
        return "HTTP/1.1 200 OK\r\nContent-Length: " + to_str(j.size()) + "\r\n\r\n" + j;
    };
    for (bool ovl : {false, true}) {
        struct OldApi : LocalApi {
            int mode = 0, quits = 0, starts = 0; // 1: older service, 2: service 1.0.0, 3: newer
            bool gone = false;
            bool call(Cmd k, const void* in, size_t n, std::string& out, uint32_t& rc) override {
                if (gone) return false;
                if (k == Cmd::Quit) { ++quits; rc = mode == 2; if (!rc) gone = true; out.clear(); return true; }
                if (!LocalApi::call(k, in, n, out, rc)) return false;
                if (k == Cmd::GetState && mode) {
                    StateOut st; memcpy(&st, out.data(), sizeof st);
                    if (mode == 2) { out.resize(out.size() - 40); out[0] = 1; return true; }
                    strcpy(st.version_name, mode == 1 ? "1.0.0" : "9.9.9");
                    memcpy(&out[0], &st, sizeof st);
                }
                return true;
            }
            bool start_service() override { ++starts; gone = false; mode = 0; return true; }
        } api;
        Tone in; Null out;
        ClientConfig c;
        c.api_host = "localhost"; c.api_port = s.port; c.in = &in; c.out = &out;
        c.load_token = [](std::string&) { return tok(1); };
        c.update.repo = "own/app"; c.update.root = "/tmp/dnx_ui_sd"; c.update.api_host = c.update.web_host = "localhost"; c.update.port = s.port; c.update.file_hosts = {"localhost"};
        Client a(c);
        a.start();
        api.c = &a;
        View v(api, ovl, ovl ? "overlay" : "app");
        v.cv.add_font(f1.data());
        v.frames(480);
        v.shot("a_update");
        v.press(KeyUp, 10);
        v.press(KeyA); // asks for the install; the pretend GitHub has no such file, so it must come back
        v.frames(60);
        v.shot("b_update_failed");
        CHECK(api.quits == 0 && !v.ui.wants_exit());
        api.mode = 1;
        v.frames(30);
        v.shot("c_older_service");
        for (int i = 0; i < 10; ++i) v.press(KeyUp);
        v.press(KeyA);
        CHECK(api.quits == 1 && api.gone);
        v.frames(90);
        CHECK(api.starts == 1 && !api.gone);
        v.frames(20);
        v.shot("d_restarted");
        api.mode = 2;
        v.frames(30);
        v.press(KeyA);
        v.frames(5);
        CHECK(api.quits == 2 && !api.gone);
        v.shot("e_very_old");
        api.mode = 3;
        View w(api, ovl, ovl ? "overlay" : "app");
        w.cv.add_font(f1.data());
        w.frames(30);
        w.shot("f_newer_service");
        a.stop();
    }
    printf("%d checks passed, %d failed\n", g_ok, g_fail);
    return g_fail != 0;
}
