// The whole user interface. The app and the overlay run this same code on different canvases,
// which is what keeps them alike.
#pragma once
#include "logshare.h"
#include "proto.h"
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dnx {

// Talks to the background service.
class Api {
public:
    virtual ~Api() = default;
    // False when the service can't be reached. rc is the service's own answer (0 = fine).
    virtual bool call(Cmd c, const void* in, size_t in_len, std::string& out, uint32_t& rc) = 0;
    virtual bool start_service() = 0;
};

enum class Symbol { Mic, MicOff, Ears, EarsOff, Speaker, Chat, Leave, Gear };

// Colors are 0xRRGGBBAA.
class Canvas {
public:
    virtual ~Canvas() = default;
    virtual int width() const = 0;
    virtual int height() const = 0;
    virtual void rect(int x, int y, int w, int h, uint32_t color) = 0;
    virtual void text(int x, int baseline, int size, uint32_t color, const std::string& s) = 0;
    virtual int measure(int size, const std::string& s) = 0;
    virtual void clip(int x, int y, int w, int h) = 0;
    virtual void unclip() = 0;
    // One point, alpha 0 to 255. Outside the clip area it does nothing.
    virtual void blend(int x, int y, uint32_t color, int alpha) = 0;

    void round_rect(int x, int y, int w, int h, int r, uint32_t color);
    void disc(int cx, int cy, int r, uint32_t color) { round_rect(cx - r, cy - r, 2 * r, 2 * r, r, color); }
    void ring(int cx, int cy, int r, int thick, uint32_t color, bool upper_half = false);
    void stroke(float x0, float y0, float x1, float y1, float w, uint32_t color);
    // A square picture of side x side points in R5 G6 B5, drawn at another size with round corners.
    void picture(int x, int y, int size, int r, const uint16_t* px, int side);
    void symbol(Symbol k, int cx, int cy, int s, uint32_t color, uint32_t behind);
};

enum Key : uint32_t {
    KeyA = 1, KeyB = 2, KeyX = 4, KeyY = 8, KeyUp = 16, KeyDown = 32, KeyLeft = 64, KeyRight = 128,
    KeyL = 256, KeyR = 512, KeyPlus = 1024, KeyMinus = 2048, KeyZL = 4096, KeyZR = 8192
};

struct Input {
    uint32_t down = 0, held = 0;     // buttons
    bool touching = false, touched = false; // finger on the screen; touched is true on the first frame
    int tx = 0, ty = 0;
};

class Ui {
public:
    Ui(Api& api, bool overlay);

    void update(uint64_t now);       // once per frame
    void input(const Input& in, uint64_t now);
    void draw(Canvas& c);

    bool wants_exit() const { return exit_; }
    // The app can offer the system keyboard. It returns false when the person cancelled.
    std::function<bool(const std::string& title, std::string& text)> system_keyboard;
    // Local hour and minute of a moment, where the C library doesn't know the time zone.
    std::function<bool(uint32_t, int& hour, int& minute)> local_time;
    // For the page that hands out the log files. network(true) gives the Wi-Fi address in network
    // order, or 0; network(false) tells that it isn't needed any more.
    LogShare* logs = nullptr;
    std::function<uint32_t(bool)> network;
    std::function<void(uint8_t*, size_t)> random;
    std::function<bool()> service_crashed; // looks for a new crash report
    void it_crashed() { crashed_ = true; } // puts the offer on top

private:
    enum class Page { Servers, Channels, Chat, Voice, Settings, Help, Keyboard, Logs };
    struct Row {
        enum Kind { Item, Heading, Info, Slider, Member } kind = Item;
        std::string label, value;
        int action = 0;
        uint64_t id = 0;
        uint8_t flag = 0;            // unread dot, speaking, switched on
        uint32_t vcolor = 0;
    };
    struct Msg { uint64_t id, from; uint32_t time; std::string author, text; bool mine; };
    struct Line { std::string s; uint8_t kind; bool mine; uint64_t from; }; // 0 text, 1 author, 2 gap
    struct Hit { int x, y, w, h, what; };

    bool call(Cmd c, const void* in = nullptr, size_t n = 0);
    void command(Cmd c, const void* in, size_t n);
    void fetch_state(uint64_t now);
    void fetch_guilds();
    void fetch_channels();
    void fetch_messages();
    void fetch_members(uint64_t channel);
    template <typename T> void fetch_list(Cmd c, std::vector<T>& v);
    void build_rows();
    void fill_rows(Page page, std::vector<Row>& rows);
    void fetch_people(uint64_t now);
    void fetch_picture(uint64_t now);
    void share_logs(bool on);
    void open_guild(uint64_t id);
    bool rows_in_main() const;
    Page side_page() const;
    void go(Page p);
    void back();
    void activate();
    void adjust(int dir);
    void move(int dir);
    void clamp_cursor(int dir);
    void write_message();
    void send_voice();
    int service_age() const;
    void restart_service();
    void say(const std::string& s);
    void layout_chat(Canvas& c, int width);
    void draw_rows(Canvas& c, const std::vector<Row>& rows, bool active, int x, int y, int w, int h);
    void draw_rail(Canvas& c, int w, int h);
    void draw_side(Canvas& c, int x, int w, int h);
    void draw_call(Canvas& c, int x, int y, int w, int h);
    void draw_tile(Canvas& c, const VoiceRec& m, int x, int y, int w, int h);
    void draw_controls(Canvas& c, int x, int y, int w);
    void draw_logs(Canvas& c, int x, int y, int w, int h);
    void draw_icon(Canvas& c, PicKind kind, uint64_t id, const std::string& name, int x, int y, int size, int r);
    void draw_chat(Canvas& c, int x, int y, int w, int h);
    void draw_keyboard(Canvas& c, int x, int y, int w, int h);
    void draw_text_block(Canvas& c, int x, int y, int w, int h, const char* const* lines, size_t n);
    std::string title() const;
    std::string hints() const;
    void key_press();
    void key_erase();
    std::string cut(Canvas& c, int size, const std::string& s, int max);
    std::string hhmm(uint32_t t) const;

    Api& api_;
    const bool overlay_;
    bool exit_ = false, up_ = false, was_up_ = false, stopped_ = false, version_ok_ = true;
    StateOut st_{};
    std::string buf_;
    uint32_t rc_ = 0;
    uint64_t next_state_ = 0, next_members_ = 0, next_reopen_ = 0;
    int lost_ = 0;
    bool auto_started_ = false;
    uint64_t started_at_ = 0, start_at_ = 0;
    bool old_service_ = false;       // it can't stop by itself
    uint32_t seen_g_ = 0, seen_c_ = 0, seen_m_ = 0, seen_toast_ = 0;
    bool first_state_ = true;
    std::vector<GuildRec> guilds_;
    std::vector<ChannelRec> channels_;
    std::vector<VoiceRec> members_;
    std::map<uint64_t, std::vector<VoiceRec>> people_; // who is in the voice channels of the open server
    uint32_t seen_v_ = 0, seen_vc_ = 0;
    uint64_t next_people_ = 0;
    std::vector<Msg> msgs_;
    std::vector<Line> lines_;
    int lines_w_ = 0;
    bool lines_dirty_ = true;

    Page page_ = Page::Servers;
    std::vector<Page> stack_;
    std::vector<int> cursors_;
    std::vector<Row> rows_;
    Page rows_page_ = Page::Help;
    int cursor_ = 0, scroll_ = 0;
    int chat_scroll_ = 0;            // lines up from the newest
    std::string guild_name_, channel_name_;
    uint64_t guild_ = 0, channel_ = 0;
    std::string toast_;
    uint64_t toast_until_ = 0, now_ = 0;
    uint64_t rep_at_ = 0;
    uint32_t rep_key_ = 0;
    std::vector<Hit> hits_;
    int drag_y_ = -1, drag_from_ = 0;
    int view_rows_ = 8, view_lines_ = 10;

    int rail_scroll_ = 0;
    int call_page_ = 0, call_pages_ = 1, last_button_ = 0;
    bool crashed_ = false;

    struct Pic { PicState state = PicState::Pending; uint64_t next = 0, used = 0; std::vector<uint16_t> px; };
    std::map<uint64_t, Pic> pics_;   // by id * 2 + kind
    uint64_t next_pic_ = 0;

    // on-screen keyboard
    std::string typed_;
    int kx_ = 0, ky_ = 1, layer_ = 0;
};

} // namespace dnx
