#include "ui.h"
#include <cstdio>
#include <cstring>
#include <ctime>

namespace dnx {

// Palette
static constexpr uint32_t cBg = 0x12161CF4, cBar = 0x1B222BFF, cLine = 0x2C3642FF, cText = 0xE9EEF4FF, cDim = 0x93A1B0FF,
                          cAccent = 0x35C9A5FF, cSel = 0x263340FF, cWarn = 0xF2B35EFF, cBad = 0xF0706AFF, cKey = 0x222B36FF;

enum Action { ANone, AGuild, AText, AVoiceChan, AVoicePage, ASettings, AMute, ADeaf, AVolume, AGain, ALeave, ACallChat, AReconnect, AHelp, AExit, AStart, ACheck, AInstall, AFinish, ARestart };

static const char* const kKeys[2][4] = {{"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?"}, {"!@#$%^&*()", "QWERTYUIOP", "ASDFGHJKL\"", "ZXCVBNM-_:"}};
static constexpr int kCols = 10, kRows = 5; // the fifth row holds the wide keys

static const char* const kHelp[] = {
    "1. On a computer, open Discord's developer site and make an app. Its Bot page has a Reset Token button.",
    "2. On that Bot page, turn on Message Content Intent.",
    "3. Invite the bot to your server. It needs View Channels, Send Messages, Attach Files, Read Message History, Connect, Speak and Use Voice Activity.",
    "4. Put the token alone in a text file named token.txt and save it on the SD card in config/discordnx.",
    "5. Come back here and choose Reconnect.",
    "Keep the token secret. Anyone who has it controls the bot.",
};

Ui::Ui(Api& api, bool overlay) : api_(api), overlay_(overlay) {}

// ---- data ----

bool Ui::call(Cmd c, const void* in, size_t n)
{
    rc_ = 0;
    buf_.clear();
    up_ = api_.call(c, in, n, buf_, rc_);
    return up_ && rc_ == 0;
}

void Ui::command(Cmd c, const void* in, size_t n)
{
    if (!call(c, in, n) && up_ && c != Cmd::SendText) say("That didn't work. Try again");
    next_state_ = 0;
}

void Ui::say(const std::string& s)
{
    toast_ = s;
    toast_until_ = now_ + 4000;
}

template <typename T> void Ui::fetch_list(Cmd c, std::vector<T>& v)
{
    v.clear();
    for (int guard = 0; guard < 40; ++guard) {
        ListIn li{uint32_t(v.size())};
        if (!call(c, &li, sizeof li) || buf_.size() < sizeof(ListHead)) return;
        ListHead h;
        memcpy(&h, buf_.data(), sizeof h);
        size_t have = (buf_.size() - sizeof h) / sizeof(T);
        size_t n = h.count < have ? h.count : have;
        if (n == 0) return;
        size_t at = v.size();
        v.resize(at + n);
        memcpy(static_cast<void*>(&v[at]), buf_.data() + sizeof h, n * sizeof(T));
        for (size_t i = at; i < v.size(); ++i) v[i].name[sizeof v[i].name - 1] = 0;
        if (v.size() >= h.total) return;
    }
}

void Ui::fetch_guilds() { fetch_list(Cmd::ListGuilds, guilds_); }
void Ui::fetch_channels() { fetch_list(Cmd::ListChannels, channels_); }

void Ui::fetch_members()
{
    IdIn a{0};
    members_.clear();
    if (!call(Cmd::ListVoice, &a, sizeof a) || buf_.size() < sizeof(ListHead)) return;
    ListHead h;
    memcpy(&h, buf_.data(), sizeof h);
    size_t n = (buf_.size() - sizeof h) / sizeof(VoiceRec);
    if (n > h.count) n = h.count;
    members_.resize(n);
    if (n) memcpy(static_cast<void*>(members_.data()), buf_.data() + sizeof h, n * sizeof(VoiceRec));
    for (auto& m : members_) m.name[sizeof m.name - 1] = 0;
}

void Ui::fetch_messages()
{
    const uint64_t newest = msgs_.empty() ? 0 : msgs_.back().id;
    msgs_.clear();
    for (int guard = 0; guard < 60; ++guard) {
        ListIn li{uint32_t(msgs_.size())};
        if (!call(Cmd::ListMessages, &li, sizeof li) || buf_.size() < sizeof(ListHead)) break;
        ListHead h;
        memcpy(&h, buf_.data(), sizeof h);
        size_t at = sizeof h;
        uint32_t i = 0;
        for (; i < h.count && at + sizeof(MsgHead) <= buf_.size(); ++i) {
            MsgHead m;
            memcpy(&m, buf_.data() + at, sizeof m);
            at += sizeof m;
            if (at + m.author_len + m.text_len > buf_.size()) break;
            msgs_.push_back({m.id, m.unix_time, buf_.substr(at, m.author_len), buf_.substr(at + m.author_len, m.text_len), m.mine != 0});
            at += size_t(m.author_len) + m.text_len;
        }
        if (i == 0 || msgs_.size() >= h.total) break;
    }
    lines_dirty_ = true;
    if (!msgs_.empty() && msgs_.back().mine && msgs_.back().id != newest) chat_scroll_ = 0;
}

void Ui::fetch_state(uint64_t now)
{
    next_state_ = now + (page_ == Page::Voice ? 120 : 250);
    if (!call(Cmd::GetState)) return;
    if (buf_.size() < sizeof(StateOut)) {
        // Another version. Its number always comes first.
        version_ok_ = false;
        st_ = StateOut{};
        if (buf_.size() >= 4) memcpy(&st_.version, buf_.data(), 4);
        return;
    }
    StateOut s;
    memcpy(&s, buf_.data(), sizeof s);
    version_ok_ = s.version == kProtoVersion;
    if (!version_ok_) { st_ = StateOut{}; st_.version = s.version; return; }
    for (char* p : {s.self_name + sizeof s.self_name, s.status + sizeof s.status, s.voice_name + sizeof s.voice_name, s.toast + sizeof s.toast,
                    s.version_name + sizeof s.version_name, s.update_version + sizeof s.update_version}) p[-1] = 0;
    st_ = s;
    if (first_state_) {
        first_state_ = false;
        seen_toast_ = s.toast_id;
        // Pick up where the person left off, also when the app was closed in between.
        guild_ = s.guild;
        channel_ = s.channel;
    }
    if (s.toast_id != seen_toast_) {
        seen_toast_ = s.toast_id;
        say(s.toast);
    }
    if (s.rev_guilds != seen_g_) {
        seen_g_ = s.rev_guilds;
        fetch_guilds();
        for (auto& g : guilds_)
            if (g.id == guild_) guild_name_ = g.name;
    }
    if (s.rev_channels != seen_c_ && s.guild == guild_) {
        seen_c_ = s.rev_channels;
        fetch_channels();
        for (auto& c : channels_)
            if (c.id == channel_) channel_name_ = c.name;
    }
    if (s.rev_messages != seen_m_ && s.channel == channel_) {
        seen_m_ = s.rev_messages;
        fetch_messages();
    }
    // After a reconnect, or when the app and the overlay were both used, ask for our place again.
    const bool in_chat = page_ == Page::Chat || page_ == Page::Keyboard;
    if (s.conn == Conn::Online && now >= next_reopen_) {
        if ((page_ == Page::Channels || in_chat) && s.guild != guild_) {
            next_reopen_ = now + 2000;
            seen_c_ = 0;
            IdIn a{guild_};
            if (!call(Cmd::OpenGuild, &a, sizeof a) && rc_ && page_ == Page::Channels && ++lost_ > 2) { lost_ = 0; back(); } // the bot was removed
        }
        else if (in_chat && s.channel != channel_ && !channels_.empty()) {
            next_reopen_ = now + 2000;
            seen_m_ = 0;
            IdIn a{channel_};
            call(Cmd::OpenChannel, &a, sizeof a);
        }
        else lost_ = 0;
    }
    if (page_ == Page::Voice) fetch_members();
}

void Ui::update(uint64_t now)
{
    now_ = now;
    if (now >= next_state_) {
        fetch_state(now);
        if (!up_ && !auto_started_) { // the service isn't started with the console, only when it is needed
            auto_started_ = true;
            started_at_ = now;
            api_.start_service();
        }
        if (!up_ && start_at_ && now >= start_at_) {
            start_at_ = 0;
            started_at_ = now;
            api_.start_service();
        }
        build_rows();
    }
    if (page_ == Page::Voice && st_.voice == VState::Idle && now > next_members_) back();
}

// ---- pages ----

// Rebuilds the list and keeps the selection on the same entry when others appear or vanish.
void Ui::build_rows()
{
    const bool same = rows_page_ == page_ && cursor_ >= 0 && cursor_ < int(rows_.size());
    const int action = same ? rows_[size_t(cursor_)].action : 0;
    const uint64_t id = same ? rows_[size_t(cursor_)].id : 0;
    fill_rows();
    if (same && action) {
        int found = -1;
        for (size_t i = 0; i < rows_.size() && found < 0; ++i)
            if (rows_[i].action == action && (rows_[i].kind == Row::Slider || rows_[i].id == id)) found = int(i);
        cursor_ = found < 0 ? 0 : found;
    }
    rows_page_ = page_;
    clamp_cursor(1);
}

void Ui::fill_rows()
{
    rows_.clear();
    auto add = [&](Row::Kind k, std::string label, std::string value = "", int action = 0, uint64_t id = 0, uint8_t flag = 0, uint32_t vc = cDim) {
        rows_.push_back({k, std::move(label), std::move(value), action, id, flag, vc});
    };
    // The app and the background part can differ after an update, until both were started again.
    auto add_version_rows = [&] {
        if (old_service_) add(Row::Info, "The old background part is still running. Restart the Switch to finish the update.");
        else if (service_age() > 0) add(Row::Info, "The background part is newer. Close this and open it again.");
        else add(Row::Item, "Finish the update", st_.voice != VState::Idle ? "ends the call" : "", ARestart, 0, 1);
    };
    if (!up_ || !version_ok_) {
        if (up_ && !version_ok_) add_version_rows();
        else if (auto_started_ && now_ - started_at_ < 5000) add(Row::Info, "Starting...");
        else {
            add(Row::Info, "The background part isn't running. It needs about 5 MB of free system memory: close other background tools, or check that all files were copied.");
            add(Row::Item, "Start it", "", AStart);
        }
        return;
    }
    auto call_row = [&] {
        if (st_.voice == VState::Idle) return;
        const char* s = st_.voice == VState::Connected ? (st_.muted ? "muted" : "in call") : st_.voice == VState::Joining ? "joining..." : "reconnecting...";
        add(Row::Item, std::string("Call: ") + st_.voice_name, s, AVoicePage, 0, 1, st_.voice == VState::Connected ? cAccent : cWarn);
    };
    switch (page_) {
    case Page::Servers:
        if (service_age() != 0) add_version_rows();
        else if (st_.update == Upd::Available) add(Row::Item, std::string("Update to ") + st_.update_version, "you have " DNX_VERSION, AInstall, 0, 1);
        else if (st_.update == Upd::Downloading) add(Row::Info, "Downloading version " + std::string(st_.update_version) + "... " + std::to_string(st_.update_percent) + "%");
        else if (st_.update == Upd::Installed) add(Row::Item, "Close to finish the update", "then open it again", AFinish, 0, 1);
        call_row();
        if (st_.conn == Conn::NoToken) {
            add(Row::Info, st_.status);
            add(Row::Item, "How to set up", "", AHelp);
            add(Row::Item, "Reconnect", "", AReconnect);
        }
        else if (st_.conn != Conn::Online) add(Row::Info, st_.status);
        else if (guilds_.empty()) add(Row::Info, "This bot isn't in any server yet. Invite it on a computer.");
        if (st_.conn != Conn::NoToken)
            for (auto& g : guilds_) add(Row::Item, g.name, "", AGuild, g.id, g.unread);
        add(Row::Item, "Settings", "", ASettings);
        break;
    case Page::Channels:
        call_row();
        if (channels_.empty() || st_.guild != guild_) add(Row::Info, st_.loading_channels || st_.guild != guild_ ? "Loading channels..." : "No channels to show");
        else
            for (auto& c : channels_) {
                if (c.type == kChanCategory) add(Row::Heading, c.name);
                else if (c.type == kChanVoice) {
                    const bool here = st_.voice != VState::Idle && st_.voice_channel == c.id;
                    std::string v = here ? "in call" : c.members ? std::to_string(c.members) + (c.members == 1 ? " person" : " people") : "";
                    add(Row::Item, std::string("Voice: ") + c.name, v, AVoiceChan, c.id, 0, here ? cAccent : cDim);
                }
                else add(Row::Item, std::string("# ") + c.name, "", AText, c.id, c.unread);
            }
        break;
    case Page::Voice: {
        const char* mic = st_.mic == Mic::Missing ? "no microphone" : st_.muted || st_.deafened ? "off" : st_.sending ? "sending" : "on";
        add(Row::Item, "Microphone", mic, AMute, 0, 0, st_.mic == Mic::Missing ? cWarn : st_.sending ? cAccent : cDim);
        add(Row::Item, "Hear the call", st_.deafened ? "off" : "on", ADeaf);
        add(Row::Slider, "Volume", std::to_string(st_.volume) + "%", AVolume, st_.volume);
        add(Row::Slider, "Mic boost", std::to_string(st_.mic_gain) + "%", AGain, st_.mic_gain);
        add(Row::Item, "Chat of this call", "", ACallChat);
        add(Row::Item, "Leave call", "", ALeave);
        add(Row::Heading, st_.voice != VState::Connected ? "Connecting..." : st_.e2ee ? "In the call, end-to-end encrypted" : "In the call");
        for (auto& m : members_) {
            const char* v = m.deafened ? "deafened" : m.muted ? "muted" : m.speaking ? "talking" : "";
            add(Row::Member, std::string(m.name) + (m.self ? " (you)" : ""), v, 0, m.id, m.speaking, m.speaking ? cAccent : cDim);
        }
        if (st_.voice == VState::Connected && members_.size() <= 1) add(Row::Info, "Nobody else is here yet.");
        if (st_.mic == Mic::Missing) add(Row::Info, "To talk, plug a headset with a microphone into the headphone jack.");
        break;
    }
    case Page::Settings:
        add(Row::Info, st_.self_name[0] ? std::string("Signed in as ") + st_.self_name : std::string("Not signed in"));
        add(Row::Info, st_.status);
        add(Row::Item, "Reconnect", "reads token.txt again", AReconnect);
        add(Row::Item, "How to set up", "", AHelp);
        if (!overlay_) add(Row::Item, "Close the app", "calls keep running", AExit);
        if (st_.update == Upd::Checking) add(Row::Info, "Looking for updates...");
        else if (st_.update != Upd::Available && st_.update != Upd::Downloading && st_.update != Upd::Installed && service_age() == 0)
            add(Row::Item, "Check for updates", st_.update == Upd::Current ? "up to date" : "", ACheck);
        add(Row::Heading, "About");
        add(Row::Info, "Discord NX " DNX_VERSION " by Modforge. Unofficial: not made or approved by Discord. Calls use Discord's own libdave library.");
        break;
    default: break;
    }
}

static bool selectable(int kind) { return kind == 0 || kind == 3; }

void Ui::clamp_cursor(int dir)
{
    const int n = int(rows_.size());
    if (n == 0) { cursor_ = 0; return; }
    if (cursor_ >= n) cursor_ = n - 1;
    if (cursor_ < 0) cursor_ = 0;
    if (selectable(rows_[size_t(cursor_)].kind)) return;
    for (int pass = 0; pass < 2; ++pass, dir = -dir)
        for (int i = cursor_; i >= 0 && i < n; i += dir)
            if (selectable(rows_[size_t(i)].kind)) { cursor_ = i; return; }
}

void Ui::go(Page p)
{
    stack_.push_back(page_);
    cursors_.push_back(cursor_);
    page_ = p;
    cursor_ = scroll_ = 0;
    chat_scroll_ = 0;
    next_state_ = 0;
    if (p == Page::Voice) next_members_ = now_ + 1500; // time for the join to show up
    build_rows();
}

void Ui::back()
{
    if (page_ == Page::Chat) {
        IdIn a{0};
        channel_ = 0;
        command(Cmd::OpenChannel, &a, sizeof a);
    }
    if (stack_.empty()) {
        exit_ = true;
        return;
    }
    page_ = stack_.back();
    cursor_ = cursors_.back();
    stack_.pop_back();
    cursors_.pop_back();
    scroll_ = 0;
    build_rows();
}

void Ui::send_voice()
{
    VoiceSetIn v{st_.muted, st_.deafened, st_.volume, st_.mic_gain, 0};
    command(Cmd::SetVoice, &v, sizeof v);
}

void Ui::activate()
{
    if (cursor_ < 0 || cursor_ >= int(rows_.size())) return;
    const Row r = rows_[size_t(cursor_)];
    switch (r.action) {
    case AStart:
        if (!api_.start_service()) say("Couldn't start it. Restart the Switch and try again");
        next_state_ = 0;
        break;
    case AGuild: {
        IdIn a{r.id};
        guild_ = r.id;
        guild_name_ = r.label;
        channels_.clear();
        seen_c_ = 0;
        command(Cmd::OpenGuild, &a, sizeof a);
        go(Page::Channels);
        break;
    }
    case AText:
    case ACallChat: {
        if (r.action == ACallChat && st_.guild != st_.voice_guild) { say("Open the call's server first"); break; }
        IdIn a{r.action == AText ? r.id : st_.voice_channel};
        channel_ = a.id;
        channel_name_ = r.action == AText ? r.label.substr(2) : std::string(st_.voice_name);
        msgs_.clear();
        lines_dirty_ = true;
        seen_m_ = 0;
        command(Cmd::OpenChannel, &a, sizeof a);
        go(Page::Chat);
        break;
    }
    case AVoiceChan: {
        JoinIn j{guild_, r.id};
        command(Cmd::JoinVoice, &j, sizeof j);
        if (rc_ == 0) go(Page::Voice);
        break;
    }
    case AVoicePage: go(Page::Voice); break;
    case ASettings: go(Page::Settings); break;
    case AHelp: go(Page::Help); break;
    case AMute: st_.muted = !st_.muted; if (!st_.muted) st_.deafened = 0; send_voice(); break;
    case ADeaf: st_.deafened = !st_.deafened; send_voice(); break;
    case ALeave: command(Cmd::LeaveVoice, nullptr, 0); back(); break;
    case AReconnect: command(Cmd::Reconnect, nullptr, 0); say("Reconnecting..."); break;
    case AExit: exit_ = true; break;
    case ACheck: command(Cmd::CheckUpdate, nullptr, 0); break;
    case AInstall: command(Cmd::InstallUpdate, nullptr, 0); break;
    case AFinish:
        // The files are new already. Stop the old background part; opening this again starts the new one.
        command(Cmd::Quit, nullptr, 0);
        exit_ = true;
        break;
    case ARestart: restart_service(); break;
    default: break;
    }
}

// Below 0: the running service is older than this app. Above 0: newer. 0: the same.
int Ui::service_age() const
{
    if (!version_ok_) return st_.version > kProtoVersion ? 1 : -1;
    int a[3] = {}, b[3] = {};
    if (sscanf(st_.version_name, "%d.%d.%d", &a[0], &a[1], &a[2]) != 3 || sscanf(DNX_VERSION, "%d.%d.%d", &b[0], &b[1], &b[2]) != 3) return 0;
    for (int i = 0; i < 3; ++i)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

void Ui::restart_service()
{
    if (!call(Cmd::Quit)) {
        if (up_) old_service_ = true; // 1.0.0 doesn't know this request
        return;
    }
    up_ = false;
    auto_started_ = true;
    version_ok_ = true;
    first_state_ = true;
    st_ = StateOut{};
    seen_g_ = seen_c_ = seen_m_ = 0;
    started_at_ = now_;
    start_at_ = now_ + 1000; // the old one needs a moment to be gone
    next_state_ = now_ + 1000;
}

void Ui::adjust(int dir)
{
    if (cursor_ < 0 || cursor_ >= int(rows_.size())) return;
    const int a = rows_[size_t(cursor_)].action;
    auto step = [&](uint16_t v, int max) { int n = int(v) + dir * 10; return uint16_t(n < 0 ? 0 : n > max ? max : n); };
    if (a == AVolume) st_.volume = step(st_.volume, 200);
    else if (a == AGain) st_.mic_gain = step(st_.mic_gain, 400);
    else return;
    send_voice();
}

void Ui::move(int dir)
{
    int i = cursor_ + dir;
    while (i >= 0 && i < int(rows_.size()) && !selectable(rows_[size_t(i)].kind)) i += dir;
    if (i >= 0 && i < int(rows_.size())) cursor_ = i;
    else scroll_ += dir; // lets the text above or below the last entry scroll into view
}

void Ui::write_message()
{
    if (system_keyboard) {
        std::string t = typed_;
        if (!system_keyboard("Message #" + channel_name_, t)) return;
        typed_ = t;
        if (typed_.empty()) return;
        std::string b(8, 0);
        memcpy(&b[0], &channel_, 8);
        b += typed_;
        command(Cmd::SendText, b.data(), b.size());
        if (up_ && rc_ == 0) typed_.clear();
        return;
    }
    kx_ = 0;
    ky_ = 1;
    go(Page::Keyboard);
}

// ---- keyboard ----

void Ui::key_erase()
{
    while (!typed_.empty()) {
        const char c = typed_.back();
        typed_.pop_back();
        if ((uint8_t(c) & 0xC0) != 0x80) break;
    }
}

void Ui::key_press()
{
    if (ky_ < 4) {
        if (typed_.size() < 1900) typed_ += kKeys[layer_][ky_][kx_];
        return;
    }
    switch (kx_ / 2) {
    case 0: layer_ ^= 1; break;
    case 1:
    case 2: if (typed_.size() < 1900) typed_ += ' '; break;
    case 3: key_erase(); break;
    case 4: {
        if (typed_.find_first_not_of(' ') == std::string::npos) { say("Type something first"); break; }
        std::string b(8, 0);
        memcpy(&b[0], &channel_, 8);
        b += typed_;
        command(Cmd::SendText, b.data(), b.size());
        if (up_ && rc_ == 0) typed_.clear();
        back();
        chat_scroll_ = 0;
        break;
    }
    }
}

// ---- input ----

void Ui::input(const Input& in, uint64_t now)
{
    now_ = now;
    uint32_t d = in.down;
    // Directions repeat while held.
    const uint32_t dirs = in.held & (KeyUp | KeyDown | KeyLeft | KeyRight | (page_ == Page::Keyboard ? uint32_t(KeyB) : 0u));
    if (dirs != rep_key_) { rep_key_ = dirs; rep_at_ = now + 380; }
    else if (dirs && now >= rep_at_) { d |= dirs; rep_at_ = now + 70; }

    if (in.touched) {
        drag_y_ = in.ty;
        drag_from_ = page_ == Page::Chat ? chat_scroll_ : scroll_;
        for (auto& h : hits_)
            if (in.tx >= h.x && in.tx < h.x + h.w && in.ty >= h.y && in.ty < h.y + h.h) {
                if (h.what >= 1000) { kx_ = (h.what - 1000) % kCols; ky_ = (h.what - 1000) / kCols; key_press(); }
                else if (h.what == 900) d |= KeyA;
                else if (h.what == 901) d |= KeyB;
                else { cursor_ = h.what; d |= KeyA; }
                break;
            }
    }
    else if (in.touching && drag_y_ >= 0 && page_ == Page::Chat) {
        chat_scroll_ = drag_from_ + (in.ty - drag_y_) / 26;
        if (chat_scroll_ < 0) chat_scroll_ = 0;
    }
    else if (!in.touching) drag_y_ = -1;

    if (!d) return;
    if (page_ == Page::Keyboard) {
        if (d & KeyUp) ky_ = (ky_ + kRows - 1) % kRows;
        if (d & KeyDown) ky_ = (ky_ + 1) % kRows;
        const int step = ky_ == 4 ? 2 : 1;
        if (ky_ == 4) kx_ &= ~1;
        if (d & KeyLeft) kx_ = (kx_ + kCols - step) % kCols;
        if (d & KeyRight) kx_ = (kx_ + step) % kCols;
        if (d & KeyA) key_press();
        else if (d & KeyB) { if (typed_.empty() && (in.down & KeyB)) back(); else key_erase(); }
        else if (d & KeyX) layer_ ^= 1;
        else if (d & KeyY) { if (typed_.size() < 1900) typed_ += ' '; }
        else if (d & KeyPlus) { ky_ = 4; kx_ = 8; key_press(); }
        else if (d & KeyMinus) back();
        return;
    }
    // Mute works everywhere during a call.
    if ((d & KeyMinus) && st_.voice != VState::Idle) {
        st_.muted = !st_.muted;
        if (!st_.muted) st_.deafened = 0;
        send_voice();
        say(st_.muted ? "Microphone off" : "Microphone on");
        build_rows();
        return;
    }
    if (page_ == Page::Chat) {
        if (d & KeyUp) ++chat_scroll_;
        if ((d & KeyDown) && chat_scroll_ > 0) --chat_scroll_;
        if (d & KeyL) chat_scroll_ += view_lines_ - 2;
        if (d & KeyR) chat_scroll_ = chat_scroll_ > view_lines_ - 2 ? chat_scroll_ - (view_lines_ - 2) : 0;
        if (d & KeyA) write_message();
        else if (d & KeyY) {
            IdIn a{channel_};
            command(Cmd::SendShot, &a, sizeof a);
            if (rc_ == 0) say("Taking a screenshot...");
        }
        else if (d & KeyX) {
            IdIn a{channel_};
            command(Cmd::OpenChannel, &a, sizeof a);
        }
        else if (d & KeyB) back();
        return;
    }
    if (page_ == Page::Help) {
        if (d & (KeyB | KeyA)) back();
        return;
    }
    if (d & KeyUp) move(-1);
    if (d & KeyDown) move(1);
    if (d & KeyL) for (int i = 0; i < view_rows_ - 1; ++i) move(-1);
    if (d & KeyR) for (int i = 0; i < view_rows_ - 1; ++i) move(1);
    if (d & KeyLeft) adjust(-1);
    if (d & KeyRight) adjust(1);
    if (d & KeyA) activate();
    else if (d & KeyB) back();
    else if ((d & KeyPlus) && !overlay_) exit_ = true;
    if (!exit_) build_rows();
}

// ---- drawing ----

std::string Ui::cut(Canvas& c, int size, const std::string& s, int max)
{
    if (c.measure(size, s) <= max) return s;
    const int dots = c.measure(size, "...");
    size_t lo = 0, hi = s.size();
    while (lo < hi) { // longest start that fits
        size_t mid = (lo + hi + 1) / 2;
        if (c.measure(size, s.substr(0, mid)) + dots <= max) lo = mid;
        else hi = mid - 1;
    }
    while (lo > 0 && (uint8_t(s[lo]) & 0xC0) == 0x80) --lo;
    return s.substr(0, lo) + "...";
}

std::string Ui::hhmm(uint32_t t) const
{
    int hour = 0, min = 0;
    if (local_time) {
        if (!local_time(t, hour, min)) return "";
    }
    else {
        time_t tt = time_t(t);
        tm* l = localtime(&tt);
        if (!l) return "";
        hour = l->tm_hour;
        min = l->tm_min;
    }
    char b[24];
    snprintf(b, sizeof b, "%d:%02d %s", hour % 12 ? hour % 12 : 12, min, hour < 12 ? "AM" : "PM");
    return b;
}

std::string Ui::title() const
{
    switch (page_) {
    case Page::Servers: return "Discord NX";
    case Page::Channels: return guild_name_;
    case Page::Chat:
    case Page::Keyboard: return "# " + channel_name_;
    case Page::Voice: return st_.voice_name;
    case Page::Settings: return "Settings";
    case Page::Help: return "How to set up";
    }
    return "";
}

std::string Ui::hints() const
{
    // \uE0E0.. are the Switch button symbols in the system font.
    const std::string A = "\uE0E0 ", B = "\uE0E1 ", X = "\uE0E2 ", Y = "\uE0E3 ", P = "\uE0EF ", M = "\uE0F0 ", s = "   ";
    std::string mute = st_.voice != VState::Idle ? s + M + (st_.muted ? "Unmute" : "Mute") : "";
    switch (page_) {
    case Page::Chat: return A + "Write" + s + Y + "Screenshot" + s + B + "Back" + mute;
    case Page::Keyboard: return P + "Send" + s + B + "Erase" + s + X + "Shift" + s + M + "Close";
    case Page::Help: return B + "Back";
    case Page::Servers: return A + "Open" + s + B + "Close" + mute;
    default: return A + "Select" + s + B + "Back" + mute;
    }
}

void Ui::draw(Canvas& c)
{
    const int W = c.width(), H = c.height();
    const int pad = W > 800 ? 80 : 20;
    const int top = 78, bottom = 56;
    hits_.clear();
    c.rect(0, 0, W, H, overlay_ ? cBg : cBg | 0xFF);
    c.rect(0, 0, W, top, cBar);
    c.rect(0, top - 2, W, 2, cLine);

    const bool good = up_ && st_.conn == Conn::Online;
    const char* cs = !up_ ? "Not running" : st_.conn == Conn::Online ? "Online" : st_.conn == Conn::Connecting ? "Connecting" : "Offline";
    const int cw = c.measure(16, cs);
    c.text(W - pad - cw, 48, 16, good ? cAccent : cWarn, cs);
    c.rect(W - pad - cw - 16, 38, 8, 8, good ? cAccent : cWarn);
    c.text(pad, 50, 26, cText, cut(c, 26, title(), W - 2 * pad - cw - 40));

    const int y = top + 6, h = H - top - bottom - 12;
    if (page_ == Page::Chat) draw_chat(c, pad, y, W - 2 * pad, h);
    else if (page_ == Page::Keyboard) draw_keyboard(c, pad, y, W - 2 * pad, h);
    else if (page_ == Page::Help) draw_text_block(c, pad, y, W - 2 * pad, h, kHelp, sizeof kHelp / sizeof *kHelp);
    else draw_rows(c, pad, y, W - 2 * pad, h);

    c.rect(0, H - bottom, W, 1, cLine);
    c.text(pad, H - 20, 17, cDim, cut(c, 17, hints(), W - 2 * pad));

    if (now_ < toast_until_ && !toast_.empty()) {
        const int th = 44;
        c.rect(pad, H - bottom - th - 8, W - 2 * pad, th, cSel);
        c.rect(pad, H - bottom - th - 8, 4, th, cAccent);
        c.text(pad + 16, H - bottom - 23, 17, cText, cut(c, 17, toast_, W - 2 * pad - 28));
    }
}

// Breaks text into lines that fit. Used for messages and for longer notes.
static void wrap(Canvas& c, int size, int width, const std::string& s, std::vector<std::string>& out)
{
    const int space = c.measure(size, " ");
    std::string line;
    int lw = 0;
    size_t i = 0;
    auto flush = [&] { out.push_back(line); line.clear(); lw = 0; };
    while (i <= s.size()) {
        size_t e = i;
        while (e < s.size() && s[e] != ' ' && s[e] != '\n') ++e;
        std::string word = s.substr(i, e - i);
        int w = c.measure(size, word);
        if (!line.empty() && lw + space + w > width) flush();
        while (w > width) { // a word longer than a line, such as an address
            size_t n = 0;
            int acc = 0;
            while (n < word.size()) {
                size_t k = n + 1;
                while (k < word.size() && (uint8_t(word[k]) & 0xC0) == 0x80) ++k;
                int g = c.measure(size, word.substr(n, k - n));
                if (acc + g > width && n > 0) break;
                acc += g;
                n = k;
            }
            out.push_back(word.substr(0, n));
            word.erase(0, n);
            w = c.measure(size, word);
            if (word.empty()) break;
        }
        if (!word.empty()) {
            if (!line.empty()) { line += ' '; lw += space; }
            line += word;
            lw += w;
        }
        if (e >= s.size()) break;
        if (s[e] == '\n') flush();
        i = e + 1;
    }
    if (!line.empty() || out.empty()) out.push_back(line);
}

void Ui::draw_rows(Canvas& c, int x, int y, int w, int h)
{
    // Heights first, since notes can take several lines.
    struct Box { int y, h; };
    std::vector<Box> box(rows_.size());
    std::vector<std::vector<std::string>> notes(rows_.size());
    int total = 0;
    for (size_t i = 0; i < rows_.size(); ++i) {
        int rh = 54;
        if (rows_[i].kind == Row::Heading) rh = 40;
        else if (rows_[i].kind == Row::Member) rh = 42;
        else if (rows_[i].kind == Row::Info) {
            wrap(c, 18, w - 16, rows_[i].label, notes[i]);
            rh = 20 + 25 * int(notes[i].size());
        }
        box[i] = {total, rh};
        total += rh;
    }
    view_rows_ = h / 54;
    // scroll_ is an extra offset in rows, only used below the last selectable entry
    int off = 0;
    if (total > h && !rows_.empty()) {
        const Box& b = box[size_t(cursor_)];
        off = b.y + b.h / 2 - h / 2;
        if (scroll_ > 0) off += scroll_ * 42;
        if (off > total - h) { off = total - h; }
        if (off < 0) off = 0;
    }
    const int max_extra = total > h ? (total - h) / 42 + 1 : 0;
    if (scroll_ > max_extra) scroll_ = max_extra;
    if (scroll_ < 0) scroll_ = 0;
    c.clip(0, y, c.width(), h);
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row& r = rows_[i];
        const int ry = y + box[i].y - off, rh = box[i].h;
        if (ry + rh <= y || ry >= y + h) continue;
        if (r.kind == Row::Heading) {
            c.text(x + 8, ry + 28, 15, cDim, cut(c, 15, r.label, w - 16));
            c.rect(x, ry + rh - 3, w, 1, cLine);
            continue;
        }
        if (r.kind == Row::Info) {
            for (size_t k = 0; k < notes[i].size(); ++k) c.text(x + 8, ry + 28 + 25 * int(k), 18, cDim, notes[i][k]);
            continue;
        }
        const bool sel = int(i) == cursor_ && selectable(r.kind);
        if (sel) {
            c.rect(x, ry + 2, w, rh - 4, cSel);
            c.rect(x, ry + 2, 4, rh - 4, cAccent);
        }
        int lx = x + 16;
        if (r.flag) {
            c.rect(lx, ry + rh / 2 - 4, 8, 8, cAccent);
            lx += 18;
        }
        int vw = 0;
        const int size = r.kind == Row::Member ? 18 : 21;
        if (r.kind == Row::Slider) {
            const int bw = w > 700 ? 300 : 110;
            const int max = r.action == AVolume ? 200 : 400;
            vw = bw + 70;
            c.rect(x + w - 12 - vw, ry + rh / 2 - 3, bw, 6, cLine);
            c.rect(x + w - 12 - vw, ry + rh / 2 - 3, int(int64_t(bw) * int64_t(r.id) / max), 6, sel ? cAccent : cDim);
            c.text(x + w - 12 - c.measure(17, r.value), ry + rh / 2 + 6, 17, cText, r.value);
        }
        else if (!r.value.empty()) {
            vw = c.measure(17, r.value);
            c.text(x + w - 12 - vw, ry + rh / 2 + 6, 17, r.vcolor, r.value);
        }
        c.text(lx, ry + rh / 2 + size / 3, size, cText, cut(c, size, r.label, x + w - 24 - vw - lx));
        if (r.action == AMute && st_.voice == VState::Connected) // live microphone level
            c.rect(x + 16, ry + rh - 8, (w - 32) * st_.mic_level / 100, 3, st_.sending ? cAccent : cDim);
        if (selectable(r.kind) && ry >= y && ry + rh <= y + h) hits_.push_back({x, ry, w, rh, int(i)});
    }
    c.unclip();
    if (total > h) {
        const int bar = h * h / total;
        c.rect(x + w + 6, y + (h - bar) * off / (total - h), 4, bar, cLine);
    }
}

void Ui::draw_text_block(Canvas& c, int x, int y, int w, int h, const char* const* lines, size_t n)
{
    int ty = y + 26;
    c.clip(0, y, c.width(), h);
    for (size_t i = 0; i < n; ++i) {
        std::vector<std::string> out;
        wrap(c, 18, w, lines[i], out);
        for (auto& s : out) {
            c.text(x, ty, 18, cText, s);
            ty += 25;
        }
        ty += 10;
    }
    c.unclip();
}

void Ui::layout_chat(Canvas& c, int width)
{
    if (!lines_dirty_ && lines_w_ == width) return;
    lines_dirty_ = false;
    lines_w_ = width;
    lines_.clear();
    std::vector<std::string> out;
    const Msg* prev = nullptr;
    for (auto& m : msgs_) {
        if (!prev || prev->author != m.author || m.time - prev->time > 300) {
            if (prev) lines_.push_back({"", 2, false});
            lines_.push_back({m.author + "\n" + hhmm(m.time), 1, m.mine});
        }
        out.clear();
        wrap(c, 19, width, m.text, out);
        for (auto& s : out) lines_.push_back({s, 0, m.mine});
        prev = &m;
    }
}

void Ui::draw_chat(Canvas& c, int x, int y, int w, int h)
{
    static constexpr int lh = 26;
    layout_chat(c, w);
    if (lines_.empty()) {
        c.text(x + 8, y + 30, 18, cDim, st_.loading_messages || st_.channel != channel_ ? "Loading messages..." : "No messages here yet");
    }
    const int vis = h / lh, n = int(lines_.size());
    view_lines_ = vis;
    const int max = n > vis ? n - vis : 0;
    if (chat_scroll_ > max) chat_scroll_ = max;
    int first = n - vis - chat_scroll_;
    if (first < 0) first = 0;
    c.clip(0, y, c.width(), h);
    for (int i = first; i < n && i < first + vis; ++i) {
        const Line& l = lines_[size_t(i)];
        const int by = y + (i - first) * lh + 19;
        if (l.kind == 1) {
            const size_t k = l.s.find('\n');
            const std::string a = cut(c, 17, l.s.substr(0, k), w - 110);
            c.text(x, by, 17, l.mine ? cAccent : 0x8FB8F2FF, a);
            c.text(x + c.measure(17, a) + 12, by, 14, cDim, l.s.substr(k + 1));
        }
        else if (l.kind == 0) c.text(x, by, 19, cText, l.s);
    }
    c.unclip();
    if (chat_scroll_ > 0) {
        c.rect(x + w / 2 - 90, y + h - 28, 180, 26, cSel);
        c.text(x + w / 2 - c.measure(15, "Newer messages below") / 2, y + h - 10, 15, cAccent, "Newer messages below");
    }
}

void Ui::draw_keyboard(Canvas& c, int x, int y, int w, int h)
{
    const int kw = w / kCols, kh = w > 700 ? 56 : 52, kt = y + h - kRows * (kh + 4);
    // text so far, newest lines
    std::vector<std::string> out;
    wrap(c, 19, w - 20, typed_ + "_", out);
    const int box = kt - y - 12, vis = (box - 14) / 26;
    c.rect(x, y, w, box, cKey);
    size_t from = out.size() > size_t(vis) ? out.size() - size_t(vis) : 0;
    for (size_t i = from; i < out.size(); ++i) c.text(x + 10, y + 28 + int(i - from) * 26, 19, cText, out[i]);
    for (int r = 0; r < 4; ++r)
        for (int k = 0; k < kCols; ++k) {
            const int px = x + k * kw, py = kt + r * (kh + 4);
            const bool sel = kx_ == k && ky_ == r;
            c.rect(px + 1, py, kw - 2, kh, sel ? cAccent : cKey);
            const std::string s(1, kKeys[layer_][r][k]);
            c.text(px + (kw - c.measure(22, s)) / 2, py + kh / 2 + 8, 22, sel ? 0x0B1510FF : cText, s);
            hits_.push_back({px, py, kw, kh, 1000 + r * kCols + k});
        }
    static const char* const wide[5] = {"Shift", "Space", "Space", "Erase", "Send"};
    for (int k = 0; k < 5; ++k) {
        const int px = x + 2 * k * kw, py = kt + 4 * (kh + 4);
        const bool sel = ky_ == 4 && kx_ / 2 == k;
        c.rect(px + 1, py, 2 * kw - 2, kh, sel ? cAccent : cKey);
        c.text(px + (2 * kw - c.measure(17, wide[k])) / 2, py + kh / 2 + 6, 17, sel ? 0x0B1510FF : k == 0 && layer_ ? cAccent : cText, wide[k]);
        hits_.push_back({px, py, 2 * kw, kh, 1000 + 4 * kCols + 2 * k});
    }
}

} // namespace dnx
