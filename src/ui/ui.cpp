#include "ui.h"
#include <cstdio>
#include <cstring>
#include <ctime>

namespace dnx {

// Palette
static constexpr uint32_t cRail = 0x1E1F22FF, cSide = 0x2B2D31FF, cMain = 0x313338FF, cInput = 0x383A40FF, cStage = 0x111214FF, cSel = 0x404249FF, cLine = 0x3F4147FF,
                          cText = 0xDBDEE1FF, cHead = 0xF2F3F5FF, cDim = 0x949BA4FF, cAccent = 0x5865F2FF, cGood = 0x23A55AFF, cWarn = 0xF0B232FF, cBad = 0xF23F43FF,
                          cWhite = 0xFFFFFFFF;
static constexpr int kOvlTop = 64, kAppTop = 60, kFoot = 40;
enum Touch { TKey = 10000, TOpen = 20000, TBack, THome, TMute, TRail = 30000, TSide = 40000 };

enum Action { ANone, AGuild, AText, AVoiceChan, AVoicePage, ASettings, AMute, ADeaf, AVolume, AGain, ALeave, ACallChat, AReconnect, AHelp, AExit, AStart, ACheck, AInstall, AFinish, ARestart, ALogs };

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

void Ui::fetch_members(uint64_t channel)
{
    IdIn a{channel};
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

// Who sits in the voice channels of the open server, for the channel list.
void Ui::fetch_people(uint64_t now)
{
    if (now < next_people_ || (seen_v_ == st_.rev_voice && seen_vc_ == seen_c_ && st_.voice == VState::Idle)) return;
    next_people_ = now + 500;
    seen_v_ = st_.rev_voice;
    seen_vc_ = seen_c_;
    people_.clear();
    std::vector<VoiceRec> keep;
    keep.swap(members_);
    int asked = 0;
    for (auto& c : channels_) {
        if (c.type != kChanVoice || (!c.members && c.id != st_.voice_channel)) continue;
        if (++asked > 12) break;
        fetch_members(c.id);
        if (!members_.empty()) people_[c.id].swap(members_);
    }
    members_.swap(keep);
}

// One picture at a time, and only those that were drawn lately.
void Ui::fetch_picture(uint64_t now)
{
    if (now < next_pic_ || !up_ || !version_ok_ || st_.conn != Conn::Online) return;
    const size_t most = overlay_ ? 40 : 200;
    if (pics_.size() > most) {
        auto old = pics_.begin();
        for (auto it = pics_.begin(); it != pics_.end(); ++it)
            if (it->second.used < old->second.used) old = it;
        if (old->second.used + 1000 < now) pics_.erase(old);
    }
    for (auto& e : pics_) {
        Pic& p = e.second;
        if (now < p.next || p.used + 1000 < now) continue;
        next_pic_ = now + 30;
        PicIn in{e.first >> 1, e.first & 1 ? PicKind::Guild : PicKind::User, 0};
        p.next = now + 1000;
        if (!call(Cmd::GetPic, &in, sizeof in) || buf_.size() < sizeof(PicOut)) return;
        PicOut o;
        memcpy(&o, buf_.data(), sizeof o);
        const size_t want = size_t(kPicSide) * kPicSide * 2;
        if (o.state == PicState::Ready && buf_.size() >= sizeof o + want) {
            p.state = o.state;
            p.next = now + 600000; // people change their picture now and then
            const int side = overlay_ ? kPicSide * 2 / 3 : kPicSide;
            std::vector<uint16_t> full(want / 2);
            memcpy(full.data(), buf_.data() + sizeof o, want);
            if (side == kPicSide) p.px.swap(full);
            else { // 3 x 3 points become 2 x 2, to save the overlay's memory
                p.px.resize(size_t(side * side));
                auto px = [&](int x, int y) { return full[size_t(y * kPicSide + x)]; };
                for (int y = 0; y < side; ++y)
                    for (int x = 0; x < side; ++x) {
                        const int u = x / 2 * 3, v = y / 2 * 3, a = x & 1 ? 2 : 0, b = y & 1 ? 2 : 0;
                        const uint16_t q[4] = {px(u + a, v + b), px(u + 1, v + b), px(u + a, v + 1), px(u + 1, v + 1)};
                        static const int m[4] = {4, 2, 2, 1};
                        int R = 4, G = 4, B = 4;
                        for (int i = 0; i < 4; ++i) R += (q[i] >> 11) * m[i], G += (q[i] >> 5 & 63) * m[i], B += (q[i] & 31) * m[i];
                        p.px[size_t(y * side + x)] = uint16_t(R / 9 << 11 | G / 9 << 5 | B / 9);
                    }
            }
        }
        else if (o.state == PicState::None) {
            p.state = o.state;
            p.next = now + 60000;
            std::vector<uint16_t>().swap(p.px);
        }
        else p.next = now + 250;
        return;
    }
}

void Ui::share_logs(bool on)
{
    if (!logs) return;
    if (!on) {
        logs->stop();
        if (network) network(false);
        return;
    }
    uint8_t rnd[16] = {};
    if (random) random(rnd, sizeof rnd);
    logs->start(network && random ? network(true) : 0, rnd, now_);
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
            msgs_.push_back({m.id, m.author, m.unix_time, buf_.substr(at, m.author_len), buf_.substr(at + m.author_len, m.text_len), m.mine != 0});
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
    if (page_ == Page::Voice) fetch_members(0);
    if (guild_ && s.guild == guild_ && s.conn == Conn::Online) fetch_people(now);
}

void Ui::update(uint64_t now)
{
    now_ = now;
    if (now >= next_state_) {
        fetch_state(now);
        if (was_up_ && !up_) {
            stopped_ = true;
            if (service_crashed && service_crashed()) crashed_ = true;
        }
        was_up_ = up_;
        if (up_) stopped_ = false;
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
    fetch_picture(now);
    if (logs && page_ == Page::Logs) logs->poll(now);
    if (page_ == Page::Voice && st_.voice == VState::Idle && now > next_members_) back();
}

// ---- pages ----

// Rebuilds the list and keeps the selection on the same entry when others appear or vanish.
void Ui::build_rows()
{
    const bool same = rows_page_ == page_ && cursor_ >= 0 && cursor_ < int(rows_.size());
    const int action = same ? rows_[size_t(cursor_)].action : 0;
    const uint64_t id = same ? rows_[size_t(cursor_)].id : 0;
    fill_rows(page_, rows_);
    if (same && action) {
        int found = -1;
        for (size_t i = 0; i < rows_.size() && found < 0; ++i)
            if (rows_[i].action == action && (rows_[i].kind == Row::Slider || rows_[i].id == id)) found = int(i);
        cursor_ = found < 0 ? 0 : found;
    }
    rows_page_ = page_;
    clamp_cursor(1);
}

void Ui::fill_rows(Page page, std::vector<Row>& rows)
{
    rows.clear();
    auto add = [&](Row::Kind k, std::string label, std::string value = "", int action = 0, uint64_t id = 0, uint8_t flag = 0, uint32_t vc = cDim) {
        rows.push_back({k, std::move(label), std::move(value), action, id, flag, vc});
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
            if (stopped_) add(Row::Info, "The background part stopped by itself. Its log files can show why.");
            else add(Row::Info, "The background part isn't running. It needs about 5 MB of free system memory: close other background tools, or check that all files were copied.");
            add(Row::Item, "Start it", "", AStart);
        }
        if (logs) add(Row::Item, "Get the log files", "with a QR code", ALogs);
        return;
    }
    auto call_row = [&] {
        if (st_.voice == VState::Idle) return;
        const char* s = st_.voice == VState::Connected ? (st_.muted ? "muted" : "in call") : st_.voice == VState::Joining ? "joining..." : "reconnecting...";
        add(Row::Item, st_.voice_name, s, AVoicePage, 0, 1, st_.voice == VState::Connected ? cGood : cWarn);
    };
    switch (page) {
    case Page::Servers:
        if (crashed_ && logs) add(Row::Item, "It didn't close normally", "Get the log files", ALogs, 0, 1, cWarn);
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
                    add(Row::Item, c.name, here ? "in call" : "", AVoiceChan, c.id, 0, cGood);
                    auto it = people_.find(c.id);
                    if (it == people_.end()) continue;
                    size_t n = 0;
                    for (auto& m : it->second) {
                        if (++n > 12) { add(Row::Member, std::to_string(it->second.size() - 12) + " more", ""); break; }
                        add(Row::Member, m.name, m.deafened ? "d" : m.muted ? "m" : "", 0, m.id, m.speaking);
                    }
                }
                else add(Row::Item, c.name, "", AText, c.id, c.unread);
            }
        break;
    case Page::Voice:
        // Four round buttons, then two sliders. draw_controls places them.
        add(Row::Item, st_.mic == Mic::Missing ? "No mic" : st_.muted || st_.deafened ? "Unmute" : "Mute", "", AMute);
        add(Row::Item, st_.deafened ? "Undeafen" : "Deafen", "", ADeaf);
        add(Row::Item, "Chat", "", ACallChat);
        add(Row::Item, "Leave", "", ALeave);
        add(Row::Slider, "Volume", std::to_string(st_.volume) + "%", AVolume, st_.volume);
        add(Row::Slider, "Mic boost", std::to_string(st_.mic_gain) + "%", AGain, st_.mic_gain);
        break;
    case Page::Settings:
        add(Row::Info, st_.self_name[0] ? std::string("Signed in as ") + st_.self_name : std::string("Not signed in"));
        add(Row::Info, st_.status);
        add(Row::Item, "Reconnect", "reads token.txt again", AReconnect);
        add(Row::Item, "How to set up", "", AHelp);
        if (!overlay_) add(Row::Item, "Close the app", "calls keep running", AExit);
        if (st_.update == Upd::Checking) add(Row::Info, "Looking for updates...");
        else if (st_.update != Upd::Available && st_.update != Upd::Downloading && st_.update != Upd::Installed && service_age() == 0)
            add(Row::Item, "Check for updates", st_.update == Upd::Current ? "up to date" : "", ACheck);
        if (logs) add(Row::Item, "Get the log files", "with a QR code", ALogs);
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

// Short lists that need room to explain something go in the main area.
bool Ui::rows_in_main() const
{
    return page_ == Page::Settings || (page_ == Page::Servers && (!up_ || !version_ok_ || st_.conn == Conn::NoToken));
}

// The list that stays next to a chat or a call.
Ui::Page Ui::side_page() const
{
    if (page_ == Page::Channels || page_ == Page::Servers) return page_;
    for (size_t i = stack_.size(); i-- > 0;)
        if (stack_[i] == Page::Channels) return Page::Channels;
    return Page::Servers;
}

void Ui::go(Page p)
{
    stack_.push_back(page_);
    cursors_.push_back(cursor_);
    page_ = p;
    cursor_ = scroll_ = 0;
    chat_scroll_ = 0;
    next_state_ = 0;
    if (p == Page::Voice) next_members_ = now_ + 1500, call_page_ = 0; // time for the join to show up
    if (p == Page::Logs) share_logs(true);
    build_rows();
}

void Ui::back()
{
    if (page_ == Page::Logs) share_logs(false);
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
        people_.clear();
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
        channel_name_ = r.action == AText ? r.label : std::string(st_.voice_name);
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
    case ALogs: crashed_ = false; go(Page::Logs); break;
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
    up_ = was_up_ = stopped_ = false;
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
    else if (page_ != Page::Voice) scroll_ += dir; // lets the text above or below the last entry scroll into view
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

void Ui::open_guild(uint64_t id)
{
    while (!stack_.empty()) back();
    for (size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i].action == AGuild && rows_[i].id == id) {
            cursor_ = int(i);
            activate();
            return;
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
                const int t = h.what;
                if (t >= TSide) { // the list beside a chat or a call
                    const Page p = side_page();
                    while (page_ != p && !stack_.empty()) back();
                    if (page_ != p || t - TSide >= int(rows_.size())) break;
                    cursor_ = t - TSide;
                    d |= KeyA;
                }
                else if (t >= TRail) {
                    if (size_t(t - TRail) < guilds_.size()) open_guild(guilds_[size_t(t - TRail)].id);
                }
                else if (t == TOpen) d |= KeyA;
                else if (t == TBack) d |= KeyB;
                else if (t == TMute) d |= KeyMinus;
                else if (t == THome) while (!stack_.empty()) back();
                else if (t >= TKey) { kx_ = (t - TKey) % kCols; ky_ = (t - TKey) / kCols; key_press(); }
                else if (size_t(t) < rows_.size()) { cursor_ = t; if (rows_[size_t(t)].kind != Row::Slider) d |= KeyA; }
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
    if (page_ == Page::Logs) {
        if (d & KeyB) back();
        else if ((d & KeyA) && logs && logs->state() != LogShare::State::Ready) share_logs(true);
        return;
    }
    if (page_ == Page::Help) {
        if (d & (KeyB | KeyA)) back();
        return;
    }
    if (page_ == Page::Voice && rows_.size() == 6) {
        if (d & KeyL) call_page_ = (call_page_ + call_pages_ - 1) % call_pages_;
        if (d & KeyR) call_page_ = (call_page_ + 1) % call_pages_;
        if (cursor_ < 4) {
            if ((d & KeyLeft) && cursor_ > 0) --cursor_;
            if ((d & KeyRight) && cursor_ < 3) ++cursor_;
            last_button_ = cursor_;
            if (d & KeyDown) cursor_ = 4;
        }
        else {
            if (d & KeyLeft) adjust(-1);
            if (d & KeyRight) adjust(1);
            if ((d & KeyDown) && cursor_ == 4) cursor_ = 5;
            else if (d & KeyUp) cursor_ = cursor_ == 5 ? 4 : last_button_;
        }
        if (d & KeyA) activate();
        else if (d & KeyB) back();
        if (!exit_) build_rows();
        return;
    }
    if (page_ == Page::Channels && (d & KeyLeft)) { back(); return; }
    if (page_ == Page::Servers && (d & KeyRight) && size_t(cursor_) < rows_.size() && rows_[size_t(cursor_)].action == AGuild) { activate(); return; }
    if (d & KeyUp) move(-1);
    if (d & KeyDown) move(1);
    if (d & KeyL) for (int i = 0; i < view_rows_ - 1; ++i) move(-1);
    if (d & KeyR) for (int i = 0; i < view_rows_ - 1; ++i) move(1);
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
    case Page::Keyboard: return channel_name_;
    case Page::Voice: return st_.voice_name;
    case Page::Settings: return "Settings";
    case Page::Help: return "How to set up";
    case Page::Logs: return "Get the log files";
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
    case Page::Logs: return B + "Back" + (logs && logs->state() != LogShare::State::Ready ? s + A + "Try again" : "");
    case Page::Voice: return A + "Select" + s + B + "Back" + mute + (call_pages_ > 1 ? s + "\uE0E4 \uE0E5 More people" : "");
    case Page::Servers: return A + "Open" + s + B + "Close" + mute;
    default: return A + "Select" + s + B + "Back" + mute;
    }
}

void Ui::draw(Canvas& c)
{
    const int W = c.width(), H = c.height();
    const int top = overlay_ ? kOvlTop : kAppTop, y = top, h = H - top - kFoot;
    hits_.clear();
    c.rect(0, 0, W, H, cMain);

    // Where the main area starts. The overlay is narrow: there a chat or a call takes all of it.
    int x = 0;
    const bool lists = page_ == Page::Servers || page_ == Page::Channels;
    if (!overlay_) {
        draw_rail(c, 76, H);
        draw_side(c, 76, 284, H);
        x = 360;
    }
    else if (page_ == Page::Channels) {
        draw_rail(c, 60, H);
        x = 60;
    }
    const int pad = overlay_ ? (x ? 10 : 18) : 28, mx = x + pad, mw = W - x - 2 * pad;

    // The bar on top
    const char* cs = !up_ ? "Not running" : st_.conn == Conn::Online ? "Online" : st_.conn == Conn::Connecting ? "Connecting" : "Offline";
    const bool good = up_ && st_.conn == Conn::Online;
    int tx = mx, room = mw;
    if (overlay_ && lists) {
        const int cw = c.measure(15, cs);
        c.text(W - pad - cw, top / 2 + 6, 15, good ? cGood : cWarn, cs);
        c.disc(W - pad - cw - 12, top / 2 + 1, 5, good ? cGood : cWarn);
        room -= cw + 30;
    }
    else if (page_ == Page::Voice) c.symbol(Symbol::Speaker, mx + 12, top / 2, 22, cDim, cMain), tx += 34, room -= 34;
    else if (page_ == Page::Chat || page_ == Page::Keyboard) c.text(mx, top / 2 + 10, 28, cDim, "#"), tx += 28, room -= 28;
    std::string t = title();
    if (!overlay_ && lists && !rows_in_main()) t = page_ == Page::Servers ? "Welcome" : "Pick a channel";
    if (page_ == Page::Voice) {
        const char* e = st_.voice == VState::Joining ? "Connecting..." : st_.voice != VState::Connected ? "Reconnecting..." : st_.e2ee ? "End-to-end encrypted" : "Connected";
        const int ew = c.measure(15, e);
        c.text(W - pad - ew, top / 2 + 6, 15, st_.voice == VState::Connected ? cGood : cWarn, e);
        room -= ew + 16;
    }
    c.text(tx, top / 2 + 8, 22, cHead, cut(c, 22, t, room));
    c.rect(x, top - 1, W - x, 1, cRail);

    switch (page_) {
    case Page::Chat: draw_chat(c, mx, y, mw, h); break;
    case Page::Keyboard: draw_keyboard(c, mx, y + 8, mw, h - 12); break;
    case Page::Help: draw_text_block(c, mx, y + 6, mw, h - 6, kHelp, sizeof kHelp / sizeof *kHelp); break;
    case Page::Voice: draw_call(c, x, y, W - x, h); break;
    case Page::Logs: draw_logs(c, mx, y + 6, mw, h - 6); break;
    default:
        if (overlay_ || rows_in_main()) draw_rows(c, rows_, true, mx, y + 6, mw, h - 8);
        else {
            const char* const note[] = {page_ == Page::Servers ? "Pick a server on the left to see its channels." : "Open a text channel to chat, or a voice channel to join the call.",
                                        "Calls keep running when you go back to your game. Open the overlay to see who's there."};
            draw_text_block(c, mx, y + 10, mw, h - 10, note, 2);
        }
    }

    // The bar at the bottom
    c.rect(x, H - kFoot, W - x, kFoot, cSide);
    c.text(mx, H - 14, 16, cDim, cut(c, 16, hints(), mw));

    if (now_ < toast_until_ && !toast_.empty()) {
        const int th = 44, ty = H - kFoot - th - 10;
        c.round_rect(mx, ty, mw, th, 8, cStage);
        c.round_rect(mx, ty, 5, th, 2, cAccent);
        c.text(mx + 18, ty + 28, 17, cText, cut(c, 17, toast_, mw - 30));
    }
}

// The picture of a person or server, or the first letters of the name.
void Ui::draw_icon(Canvas& c, PicKind kind, uint64_t id, const std::string& name, int x, int y, int size, int r)
{
    if (id) {
        const uint64_t key = id * 2 + (kind == PicKind::Guild);
        const size_t most = overlay_ ? 48 : 220;
        auto it = pics_.find(key);
        if (it == pics_.end() && pics_.size() < most) it = pics_.emplace(key, Pic{}).first;
        if (it != pics_.end()) {
            it->second.used = now_;
            if (!it->second.px.empty()) {
                c.picture(x, y, size, r, it->second.px.data(), overlay_ ? kPicSide * 2 / 3 : kPicSide);
                return;
            }
        }
    }
    static const uint32_t tint[] = {0x5865F2FF, 0x3BA55DFF, 0xC27C0EFF, 0xD0488BFF, 0x2D8C9EFF, 0x9B59B6FF, 0x747F8DFF};
    c.round_rect(x, y, size, size, r, kind == PicKind::Guild ? cSide : tint[(id >> 22) % 7]);
    std::string s;
    int letters = 0;
    for (size_t i = 0; i < name.size() && letters < (kind == PicKind::Guild ? 3 : 1);) {
        while (i < name.size() && (name[i] == ' ' || name[i] == '#' || name[i] == '.' || name[i] == '_')) ++i;
        size_t e = i;
        if (e < name.size()) ++e;
        while (e < name.size() && (uint8_t(name[e]) & 0xC0) == 0x80) ++e;
        std::string l = name.substr(i, e - i);
        if (l.size() == 1 && l[0] >= 'a' && l[0] <= 'z') l[0] = char(l[0] - 32);
        s += l;
        ++letters;
        while (i < name.size() && name[i] != ' ') ++i;
    }
    int fs = size * (letters > 2 ? 30 : letters > 1 ? 36 : 44) / 100;
    c.text(x + (size - c.measure(fs, s)) / 2, y + size / 2 + fs * 36 / 100, fs, cWhite, s);
}

// The servers, down the left side.
void Ui::draw_rail(Canvas& c, int w, int H)
{
    const int size = overlay_ ? 42 : 48, step = size + 10, x = (w - size) / 2;
    c.rect(0, 0, w, H, cRail);
    const bool home = page_ != Page::Channels && side_page() == Page::Servers;
    c.round_rect(x, 10, size, size, home ? 14 : size / 2, home ? cAccent : cMain);
    const int fs = size * 38 / 100;
    c.text(x + (size - c.measure(fs, "NX")) / 2, 10 + size / 2 + fs * 36 / 100, fs, cWhite, "NX");
    hits_.push_back({0, 0, w, size + 16, THome});
    c.rect(x + 8, size + 20, size - 16, 2, cLine);
    if (!up_ || !version_ok_ || st_.conn == Conn::NoToken) return;

    // Keep the chosen one in view.
    const uint64_t at = home && page_ == Page::Servers && size_t(cursor_) < rows_.size() && rows_[size_t(cursor_)].action == AGuild ? rows_[size_t(cursor_)].id : home ? 0 : guild_;
    const int y0 = size + 30, h = H - y0, total = int(guilds_.size()) * step;
    int y = 0;
    for (auto& g : guilds_) {
        if (g.id == at) {
            if (y < rail_scroll_) rail_scroll_ = y;
            if (y + step > rail_scroll_ + h) rail_scroll_ = y + step - h;
        }
        y += step;
    }
    if (rail_scroll_ > total - h) rail_scroll_ = total - h;
    if (rail_scroll_ < 0) rail_scroll_ = 0;
    c.clip(0, y0, w, h);
    for (size_t i = 0; i < guilds_.size(); ++i) {
        const auto& g = guilds_[i];
        const int gy = y0 + int(i) * step - rail_scroll_;
        if (gy + size <= y0 || gy >= H) continue;
        const bool sel = g.id == at;
        draw_icon(c, PicKind::Guild, g.id, g.name, x, gy, size, sel ? 14 : size / 2);
        if (sel) c.round_rect(-4, gy + 6, 8, size - 12, 4, cWhite);
        else if (g.unread) c.round_rect(-4, gy + size / 2 - 4, 8, 8, 4, cWhite);
        if (st_.voice != VState::Idle && st_.voice_guild == g.id) {
            c.disc(x + size - 6, gy + size - 6, 11, cRail);
            c.disc(x + size - 6, gy + size - 6, 9, cGood);
            c.symbol(Symbol::Speaker, x + size - 6, gy + size - 6, 11, cWhite, cGood);
        }
        if (gy >= y0) hits_.push_back({0, gy - 5, w, step, TRail + int(i)});
    }
    c.unclip();
}

// The app's second column: servers or channels, and who is signed in.
void Ui::draw_side(Canvas& c, int x, int w, int H)
{
    c.rect(x, 0, w, H, cSide);
    const Page p = side_page();
    c.text(x + 16, kAppTop / 2 + 7, 19, cHead, cut(c, 19, p == Page::Channels ? guild_name_ : "Discord NX", w - 32));
    c.rect(x, kAppTop - 1, w, 1, cRail);
    const int foot = 64;
    if (up_ && version_ok_) {
        if (page_ == p && !rows_in_main()) draw_rows(c, rows_, true, x + 8, kAppTop + 6, w - 16, H - kAppTop - foot - 10);
        else if (st_.conn != Conn::NoToken) {
            std::vector<Row> side;
            fill_rows(p, side);
            draw_rows(c, side, false, x + 8, kAppTop + 6, w - 16, H - kAppTop - foot - 10);
        }
    }
    const int y = H - foot;
    c.rect(x, y, w, foot, 0x232428FF);
    const std::string me = st_.self_name[0] ? st_.self_name : "Not signed in";
    draw_icon(c, PicKind::User, st_.self_id, me, x + 12, y + 12, 40, 20);
    const bool good = up_ && st_.conn == Conn::Online;
    c.disc(x + 47, y + 47, 8, 0x232428FF);
    c.disc(x + 47, y + 47, 6, good ? cGood : cWarn);
    c.text(x + 64, y + 29, 17, cHead, cut(c, 17, me, w - 64 - 52));
    c.text(x + 64, y + 49, 14, cDim, !up_ ? "Not running" : good ? "Online" : st_.conn == Conn::Connecting ? "Connecting" : "Offline");
    if (up_ && st_.voice != VState::Idle) {
        const bool off = st_.muted || st_.deafened;
        c.symbol(off ? Symbol::MicOff : Symbol::Mic, x + w - 28, y + 32, 22, off ? cBad : cText, 0x232428FF);
        hits_.push_back({x + w - 56, y, 56, foot, TMute});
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

void Ui::draw_rows(Canvas& c, const std::vector<Row>& rows, bool active, int x, int y, int w, int h)
{
    // Heights first, since notes can take several lines.
    struct Box { int y, h; bool two; };
    std::vector<Box> box(rows.size());
    std::vector<std::vector<std::string>> notes(rows.size());
    const bool big_icons = overlay_ && page_ == Page::Servers;
    int total = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        int rh = r.action == AGuild ? (big_icons ? 58 : 48) : r.action == AText || r.action == AVoiceChan ? 42 : 48;
        bool two = false;
        if (r.kind == Row::Heading) rh = 38;
        else if (r.kind == Row::Member) rh = 36;
        else if (r.kind == Row::Info) {
            wrap(c, 17, w - 16, r.label, notes[i]);
            rh = 18 + 24 * int(notes[i].size());
        }
        else if (r.kind == Row::Item && !r.value.empty() && c.measure(19, r.label) + c.measure(15, r.value) + 72 > w) two = true, rh = 60;
        box[i] = {total, rh, two};
        total += rh;
    }
    if (active) view_rows_ = h / 48;
    // Keeps the selected entry in view. scroll_ is an extra offset, only used below the last one.
    size_t at = 0;
    if (active) at = size_t(cursor_);
    else for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].id && ((rows[i].action == AText && rows[i].id == channel_) || (rows[i].action == AVoiceChan && page_ == Page::Voice && rows[i].id == st_.voice_channel))) at = i;
    int off = 0;
    if (total > h && at < rows.size()) {
        const Box& b = box[at];
        off = b.y + b.h / 2 - h / 2;
        if (active && scroll_ > 0) off += scroll_ * 42;
        if (off > total - h) off = total - h;
        if (off < 0) off = 0;
    }
    if (active) {
        const int max_extra = total > h ? (total - h) / 42 + 1 : 0;
        if (scroll_ > max_extra) scroll_ = max_extra;
        if (scroll_ < 0) scroll_ = 0;
    }
    c.clip(x - 8 < 0 ? 0 : x - 8, y, w + 16, h);
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        const int ry = y + box[i].y - off, rh = box[i].h, mid = ry + rh / 2;
        if (ry + rh <= y || ry >= y + h) continue;
        if (r.kind == Row::Heading) {
            c.text(x + 8, ry + 28, 14, cDim, cut(c, 14, r.label, w - 16));
            continue;
        }
        if (r.kind == Row::Info) {
            for (size_t k = 0; k < notes[i].size(); ++k) c.text(x + 8, ry + 26 + 24 * int(k), 17, cDim, notes[i][k]);
            continue;
        }
        if (r.kind == Row::Member) {
            if (r.id) {
                draw_icon(c, PicKind::User, r.id, r.label, x + 38, mid - 13, 26, 13);
                if (r.flag) c.ring(x + 51, mid, 16, 2, cGood);
            }
            if (!r.value.empty()) c.symbol(r.value == "d" ? Symbol::EarsOff : Symbol::MicOff, x + w - 20, mid, 16, cDim, overlay_ ? cMain : cSide);
            c.text(x + 74, mid + 6, 16, r.flag ? cHead : cDim, cut(c, 16, r.label, w - 74 - 40));
            continue;
        }
        const bool sel = i == at && (active || rows[i].id);
        if (sel) c.round_rect(x, ry + 2, w, rh - 4, 6, active ? cSel : cInput);
        if (sel && active) c.round_rect(x, ry + 10, 4, rh - 20, 2, cAccent);
        int lx = x + 14;
        const bool strong = sel || r.flag;
        if (r.action == AText) c.text(lx, mid + 8, 23, cDim, "#"), lx += 26;
        else if (r.action == AVoiceChan || r.action == AVoicePage) c.symbol(Symbol::Speaker, lx + 9, mid, 18, r.action == AVoicePage ? r.vcolor : cDim, cSide), lx += 28;
        else if (r.action == ASettings) c.symbol(Symbol::Gear, lx + 9, mid, 18, cDim, cSide), lx += 28;
        else if (r.action == AGuild && big_icons) draw_icon(c, PicKind::Guild, r.id, r.label, lx, mid - 21, 42, sel ? 14 : 21), lx += 56;
        if (r.flag && (r.action == AText || r.action == AGuild)) c.round_rect(x - 8, mid - 4, 8, 8, 4, cWhite);
        else if (r.flag && r.action != AVoicePage) c.disc(lx + 4, mid, 4, cAccent), lx += 18;
        if (box[i].two) {
            c.text(lx, mid - 2, 18, cHead, cut(c, 18, r.label, x + w - 10 - lx));
            c.text(lx, mid + 19, 14, r.vcolor, cut(c, 14, r.value, x + w - 10 - lx));
        }
        else {
            int vw = 0;
            if (!r.value.empty()) {
                vw = c.measure(15, r.value) + 10;
                c.text(x + w - 2 - vw, mid + 6, 15, r.vcolor, r.value);
            }
            c.text(lx, mid + 7, 19, strong ? cHead : r.action == AText || r.action == AVoiceChan ? cDim : cText, cut(c, 19, r.label, x + w - 14 - vw - lx));
        }
        if (ry >= y && ry + rh <= y + h) hits_.push_back({x, ry, w, rh, active ? int(i) : TSide + int(i)});
    }
    c.unclip();
    if (total > h) {
        const int bar = h * h / total;
        c.round_rect(x + w + 2, y + (h - bar) * off / (total - h), 4, bar, 2, cRail);
    }
}

void Ui::draw_tile(Canvas& c, const VoiceRec& m, int x, int y, int w, int h)
{
    c.round_rect(x, y, w, h, 10, cSide);
    if (m.speaking) {
        c.round_rect(x, y, w, h, 10, cGood);
        c.round_rect(x + 3, y + 3, w - 6, h - 6, 8, cSide);
    }
    const std::string name = std::string(m.name) + (m.self ? " (you)" : "");
    int size = (w < h - 44 ? w : h - 44) - 20;
    if (size > 128) size = 128;
    if (size < 24) size = 24;
    const int cx = x + w / 2, cy = y + (h - 26) / 2;
    draw_icon(c, PicKind::User, m.id, m.name, cx - size / 2, cy - size / 2, size, size / 2);
    if (m.speaking) c.ring(cx, cy, size / 2 + 7, 4, cGood);
    if (m.muted || m.deafened) {
        const int bx = cx + size * 36 / 100, by = cy + size * 36 / 100, r = size > 70 ? 16 : 12;
        c.disc(bx, by, r + 3, cSide);
        c.disc(bx, by, r, cBad);
        c.symbol(m.deafened ? Symbol::EarsOff : Symbol::MicOff, bx, by, r * 5 / 4, cWhite, cBad);
    }
    const std::string s = cut(c, 16, name, w - 20);
    c.text(cx - c.measure(16, s) / 2, y + h - 12, 16, m.speaking ? cHead : cText, s);
}

void Ui::draw_call(Canvas& c, int x, int y, int w, int h)
{
    c.rect(x, y, w, h, cStage);
    const int controls = overlay_ ? 176 : 172, gap = overlay_ ? 8 : 12, note = 30;
    const int gx = x + gap, gy = y + gap, gw = w - 2 * gap, gh = h - controls - note - gap;
    const int most = overlay_ ? 8 : 12, n = int(members_.size());
    call_pages_ = n > most ? (n + most - 1) / most : 1;
    if (call_page_ >= call_pages_) call_page_ = 0;
    const int first = call_page_ * most, shown = n - first < most ? n - first : most;
    if (shown > 0) {
        // The number of columns that gives the largest tiles.
        int cols = 1, best = 0;
        for (int k = 1; k <= shown && k <= 4; ++k) {
            const int rows = (shown + k - 1) / k, tw = (gw - (k - 1) * gap) / k, th = (gh - (rows - 1) * gap) / rows, m = tw < th ? tw : th;
            if (m > best) best = m, cols = k;
        }
        const int rows = (shown + cols - 1) / cols;
        int tw = (gw - (cols - 1) * gap) / cols, th = (gh - (rows - 1) * gap) / rows;
        if (tw > th * 2) tw = th * 2;
        const int oy = gy + (gh - rows * th - (rows - 1) * gap) / 2;
        for (int i = 0; i < shown; ++i) {
            const int row = i / cols, in_row = row == rows - 1 ? shown - row * cols : cols;
            const int ox = gx + (gw - in_row * tw - (in_row - 1) * gap) / 2;
            draw_tile(c, members_[size_t(first + i)], ox + (i % cols) * (tw + gap), oy + row * (th + gap), tw, th);
        }
    }
    std::string s;
    uint32_t col = cDim;
    if (st_.voice == VState::Joining) s = "Joining the call...";
    else if (st_.voice != VState::Connected) s = "The connection dropped. Getting back in...", col = cWarn;
    else if (st_.sound == 2) s = "The Switch won't play the call's sound right now. Still trying.", col = cWarn;
    else if (st_.mic == Mic::Missing) s = overlay_ ? "To talk, plug in a headset with a microphone" : "To talk, plug a headset with a microphone into the headphone jack.", col = cWarn;
    else if (n <= 1) s = "Nobody else is here yet";
    else if (call_pages_ > 1) s = std::to_string(n) + " people, page " + std::to_string(call_page_ + 1) + " of " + std::to_string(call_pages_);
    s = cut(c, 15, s, w - 24);
    c.text(x + (w - c.measure(15, s)) / 2, y + h - controls - 8, 15, col, s);
    draw_controls(c, x, y + h - controls, w);
}

void Ui::draw_controls(Canvas& c, int x, int y, int w)
{
    c.rect(x, y, w, 176, 0x232428FF);
    if (rows_.size() != 6) return;
    const int step = overlay_ ? w / 4 : 120, x0 = x + (w - 4 * step) / 2;
    for (int i = 0; i < 4; ++i) {
        const Row& r = rows_[size_t(i)];
        const int cx = x0 + i * step + step / 2, cy = y + 38;
        const bool off = r.action == AMute ? st_.muted || st_.deafened || st_.mic == Mic::Missing : r.action == ADeaf && st_.deafened;
        const uint32_t bg = r.action == ALeave ? cBad : off ? cHead : cSel;
        if (cursor_ == i) c.disc(cx, cy, 31, cWhite), c.disc(cx, cy, 29, 0x232428FF);
        // The button fills up with the loudness of the microphone while it sends.
        c.disc(cx, cy, 26, bg);
        if (r.action == AMute && !off && st_.sending) c.ring(cx, cy, 26, 2 + st_.mic_level / 12, cGood);
        const Symbol k = r.action == AMute ? (off ? Symbol::MicOff : Symbol::Mic) : r.action == ADeaf ? (off ? Symbol::EarsOff : Symbol::Ears) : r.action == ACallChat ? Symbol::Chat : Symbol::Leave;
        c.symbol(k, cx, cy, 24, off ? cBad : cWhite, bg);
        c.text(cx - c.measure(14, r.label) / 2, y + 86, 14, cursor_ == i ? cHead : cDim, r.label);
        hits_.push_back({cx - step / 2, y, step, 92, i});
    }
    const int lw = 92, vw = 52, bw = overlay_ ? w - 40 - lw - vw : 300, sx = x + (w - lw - bw - vw) / 2;
    for (int i = 4; i < 6; ++i) {
        const Row& r = rows_[size_t(i)];
        const int my = y + 112 + (i - 4) * 36, max = r.action == AVolume ? 200 : 400;
        const int fill = int(int64_t(bw) * int64_t(r.id) / max);
        const bool sel = cursor_ == i;
        if (sel) c.round_rect(sx - 10, my - 16, lw + bw + vw + 20, 32, 6, cSel);
        c.text(sx, my + 5, 15, sel ? cHead : cDim, r.label);
        c.round_rect(sx + lw, my - 3, bw, 6, 3, sel ? cRail : cLine);
        c.round_rect(sx + lw, my - 3, fill, 6, 3, cAccent);
        c.disc(sx + lw + fill, my, 8, cWhite);
        c.text(sx + lw + bw + vw - c.measure(15, r.value), my + 5, 15, cText, r.value);
        hits_.push_back({sx, my - 16, lw + bw + vw, 32, i});
    }
}

void Ui::draw_logs(Canvas& c, int x, int y, int w, int h)
{
    const auto st = logs ? logs->state() : LogShare::State::Off;
    if (st != LogShare::State::Ready) {
        const char* const why[] = {st == LogShare::State::NoNetwork ? "The Switch isn't on Wi-Fi. Connect it, then try again."
                                   : st == LogShare::State::Expired ? "The code ran out. Press A for a new one."
                                                                    : "Couldn't share the files right now. Try again.",
                                   "The same files are on the SD card, in config/discordnx and atmosphere/crash_reports."};
        draw_text_block(c, x, y, w, h, why, 2);
        return;
    }
    const int n = logs->qr_size() + 8; // with the quiet edge that scanners need
    int cell = (overlay_ ? w : h - 190) / n;
    if (cell > 8) cell = 8;
    const int side = cell * n, qx = x + (w - side) / 2, qy = y + 8;
    c.rect(qx, qy, side, side, cWhite);
    for (int j = 0; j < logs->qr_size(); ++j)
        for (int i = 0; i < logs->qr_size();) {
            int e = i;
            while (e < logs->qr_size() && logs->qr_dark(e, j)) ++e;
            if (e > i) c.rect(qx + (i + 4) * cell, qy + (j + 4) * cell, (e - i) * cell, cell, 0x000000FF);
            i = e > i ? e : i + 1;
        }
    const std::string got = logs->served() ? "Sent. You can go back now." : "Scan it with a phone on the same Wi-Fi to get one text file with the logs.";
    const char* const info[] = {got.c_str(), logs->has_report() ? "A crash report is in it." : "There's no crash report, only the logs.",
                                "It works only while this page is open. Your token and messages aren't in the file."};
    draw_text_block(c, x, qy + side + 4, w, h - side - 12, info, 3);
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
        if (!prev || prev->from != m.from || prev->author != m.author || m.time - prev->time > 300) {
            if (prev) lines_.push_back({"", 2, false, 0});
            lines_.push_back({m.author + "\n" + hhmm(m.time), 1, m.mine, m.from});
        }
        out.clear();
        wrap(c, 18, width, m.text, out);
        for (auto& s : out) lines_.push_back({s, 0, m.mine, 0});
        prev = &m;
    }
}

void Ui::draw_chat(Canvas& c, int x, int y, int w, int h)
{
    static constexpr int lh = 26;
    const int icon = overlay_ ? 36 : 42, left = icon + 14, box = 54;
    layout_chat(c, w - left);
    h -= box;
    if (lines_.empty()) c.text(x + 8, y + 36, 18, cDim, st_.loading_messages || st_.channel != channel_ ? "Loading messages..." : "No messages here yet");
    const int vis = h / lh, n = int(lines_.size());
    view_lines_ = vis;
    const int max = n > vis ? n - vis : 0;
    if (chat_scroll_ > max) chat_scroll_ = max;
    int first = n - vis - chat_scroll_;
    if (first < 0) first = 0;
    // The newest message sits at the bottom, next to the box to write in.
    const int y0 = n < vis ? y + (vis - n) * lh + (h - vis * lh) : y + (h - vis * lh);
    c.clip(x, y, w, h);
    for (int i = first > 0 ? first - 1 : 0; i < n && i < first + vis; ++i) {
        const Line& l = lines_[size_t(i)];
        const int by = y0 + (i - first) * lh + 19;
        if (l.kind == 1) {
            const size_t k = l.s.find('\n');
            const std::string who = l.s.substr(0, k);
            draw_icon(c, PicKind::User, l.from, who, x, by - 14, icon, icon / 2);
            const std::string a = cut(c, 18, who, w - left - 90);
            c.text(x + left, by, 18, l.mine ? 0xA5B0FFFF : cHead, a);
            c.text(x + left + c.measure(18, a) + 10, by, 13, cDim, l.s.substr(k + 1));
        }
        else if (l.kind == 0) c.text(x + left, by, 18, cText, l.s);
    }
    c.unclip();
    const int iy = y + h + 6;
    c.round_rect(x, iy, w, 42, 8, cInput);
    const std::string s = "\uE0E0  Message #" + channel_name_;
    c.text(x + 14, iy + 27, 17, typed_.empty() ? cDim : cText, cut(c, 17, typed_.empty() ? s : typed_, w - 28));
    hits_.push_back({x, iy, w, 42, TOpen});
    if (chat_scroll_ > 0) {
        const char* const m = "Newer messages below";
        const int bw = c.measure(15, m) + 28;
        c.round_rect(x + (w - bw) / 2, y + h - 30, bw, 28, 14, cAccent);
        c.text(x + (w - bw) / 2 + 14, y + h - 11, 15, cWhite, m);
    }
}

void Ui::draw_keyboard(Canvas& c, int x, int y, int w, int h)
{
    const int kw = w / kCols, kh = w > 700 ? 56 : 52, kt = y + h - kRows * (kh + 4);
    // text so far, newest lines
    std::vector<std::string> out;
    wrap(c, 19, w - 20, typed_ + "_", out);
    const int box = kt - y - 12, vis = (box - 14) / 26;
    c.rect(x, y, w, box, cRail);
    size_t from = out.size() > size_t(vis) ? out.size() - size_t(vis) : 0;
    for (size_t i = from; i < out.size(); ++i) c.text(x + 10, y + 28 + int(i - from) * 26, 19, cText, out[i]);
    for (int r = 0; r < 4; ++r)
        for (int k = 0; k < kCols; ++k) {
            const int px = x + k * kw, py = kt + r * (kh + 4);
            const bool sel = kx_ == k && ky_ == r;
            c.rect(px + 1, py, kw - 2, kh, sel ? cAccent : cInput);
            const std::string s(1, kKeys[layer_][r][k]);
            c.text(px + (kw - c.measure(22, s)) / 2, py + kh / 2 + 8, 22, sel ? cWhite : cText, s);
            hits_.push_back({px, py, kw, kh, TKey + r * kCols + k});
        }
    static const char* const wide[5] = {"Shift", "Space", "Space", "Erase", "Send"};
    for (int k = 0; k < 5; ++k) {
        const int px = x + 2 * k * kw, py = kt + 4 * (kh + 4);
        const bool sel = ky_ == 4 && kx_ / 2 == k;
        c.rect(px + 1, py, 2 * kw - 2, kh, sel ? cAccent : cInput);
        c.text(px + (2 * kw - c.measure(17, wide[k])) / 2, py + kh / 2 + 6, 17, sel ? cWhite : k == 0 && layer_ ? cAccent : cText, wide[k]);
        hits_.push_back({px, py, 2 * kw, kh, TKey + 4 * kCols + 2 * k});
    }
}

} // namespace dnx
