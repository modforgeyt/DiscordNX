#include "voice.h"
#include "json.h"
#include <opus.h>
#include <openssl/mem.h>
#include <openssl/rand.h>
#include <arpa/inet.h>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace dnx {

static constexpr size_t kMaxPkt = 1500;
static constexpr size_t kMaxSpeakers = 25;   // decoders kept at once
static constexpr size_t kMaxQueue = 24;      // packets held per speaker
static constexpr int kPrebuffer = 3;         // packets before playback starts (60 ms)
static constexpr size_t kMaxSignal = 128 * 1024;
static const u8 kSilence[3] = {0xF8, 0xFF, 0xFE};

Voice::Speaker::~Speaker()
{
    if (dec) opus_decoder_destroy(dec);
}

Voice::Voice(VoiceParams p, VoiceControls& ctl, AudioOut* out, AudioIn* in)
    : p_(std::move(p)), ctl_(ctl), out_(out), in_(in)
{
}

Voice::~Voice()
{
    stop_ = true;
    ws_th_.join();
    stop_media();
}

bool Voice::start()
{
    dave_ = std::make_unique<DaveMgr>(
        p_.self, p_.channel, [this](const std::string& s) { queue_json(s); }, [this](const std::vector<u8>& b) { queue_bin(b); });
    return ws_th_.start(ws_main, this, 160 * 1024, 0x2E);
}

std::string Voice::error()
{
    Lock l(err_mtx_);
    return err_;
}

void Voice::fail(Status st, const std::string& why)
{
    {
        Lock l(err_mtx_);
        err_ = why;
    }
    logf("voice stopped: %s", why.c_str());
    fatal_ = true;
    status_ = st;
}

bool Voice::user_speaking(u64 user)
{
    if (user == p_.self) return sending_;
    Lock l(spk_mtx_);
    for (auto& kv : speakers_)
        if (kv.second->user == user && now_ms() - kv.second->last_voice < 250) return true;
    return false;
}

void Voice::queue_json(const std::string& s)
{
    Lock l(send_mtx_);
    if (sendq_.size() < 64) sendq_.emplace_back(true, s);
}

void Voice::queue_bin(const std::vector<u8>& b)
{
    Lock l(send_mtx_);
    if (sendq_.size() < 64) sendq_.emplace_back(false, std::string(b.begin(), b.end()));
}

static const std::string kSpeaking = "{\"op\":5,\"d\":{\"speaking\":";

// One line that shows where sound gets stuck. Counts only.
void Voice::report(const char* when)
{
    logf("%s: sent %u (failed %u), received %u, played %llu, unknown sender %u, locked %u, mic %d level %d, speaker %d, encrypted %d", when,
         unsigned(n_tx_), unsigned(n_send_fail_), unsigned(n_rx_), (unsigned long long)pkts_in_.load(), unsigned(n_foreign_), unsigned(n_locked_),
         mic_state_.load(), mic_level_.load(), sound_state_.load(), int(e2ee()));
}

// ---- signaling ----

void Voice::ws_main(void* p)
{
    Voice* v = static_cast<Voice*>(p);
    try {
        v->run_ws();
    }
    catch (const std::exception& e) {
        v->fail(Status::Ended, "The call used too much memory");
        logf("voice exception %.80s", e.what());
    }
    if (v->n_rx_ || v->n_tx_) v->report("call over");
    v->stop_media();
}

void Voice::run_ws()
{
    bool resume = false;
    int failures = 0;
    while (!stop_ && !fatal_) {
        WebSocket ws;
        std::string host, path;
        u16 port;
        if (!split_url(p_.endpoint, host, port, path)) {
            fail(Status::Rejoin, "Discord sent a bad voice address");
            return;
        }
        resumed_ok_ = false;
        if (ws.connect(host, port, "/?v=8", &stop_)) {
            session_loop(ws, resume);
            ws.close(stop_ ? 1000 : 4000);
        }
        else {
            logf("voice connect: %s", ws.error().c_str());
        }
        if (stop_ || fatal_) return;
        const int code = ws.close_code();
        logf("voice socket closed, code %d", code);
        if (resumed_ok_) failures = 0;
        switch (code) {
        case 4014: // moved, removed, or the main connection was lost
        case 4022: // the call ended or goes on at another server
            fail(Status::Lost, "You were disconnected from the call");
            return;
        case 4021: fail(Status::Ended, "Discord ended the call: too many requests"); return;
        case 4017: fail(Status::Ended, "This channel needs newer call encryption"); return;
        case 4004:
        case 4006:
        case 4009:
        case 4011: fail(Status::Rejoin, "The call session expired"); return;
        case 4001:
        case 4002:
        case 4003:
        case 4005:
        case 4012:
        case 4016:
        case 4020: fail(Status::Rejoin, "Discord ended the call (" + to_str(u64(code)) + ")"); return;
        default: break;
        }
        if (++failures > 4) { fail(Status::Rejoin, "Lost the connection to the call"); return; }
        status_ = Status::Reconnecting;
        resume = ready_ && aead_ok_;
        for (int i = 0; i < failures * 5 && !stop_; ++i) sleep_ms(100);
    }
}

bool Voice::session_loop(WebSocket& ws, bool resume)
{
    hb_interval_ = 0;
    hb_acked_ = true;
    in_msg_.clear();
    too_big_ = false;
    {
        // Handshake answers prepared for the lost socket would be out of order now.
        Lock l(send_mtx_);
        if (!resume) sendq_.clear();
    }
    std::string hello;
    if (resume) {
        hello = "{\"op\":7,\"d\":{\"server_id\":\"" + to_str(p_.guild) + "\",\"session_id\":";
        json_quote(hello, p_.session);
        hello += ",\"token\":";
        json_quote(hello, p_.token);
        hello += ",\"seq_ack\":" + std::to_string(seq_) + "}}";
    }
    else {
        seq_ = -1;
        ready_ = false;
        hello = "{\"op\":0,\"d\":{\"server_id\":\"" + to_str(p_.guild) + "\",\"user_id\":\"" + to_str(p_.self) + "\",\"session_id\":";
        json_quote(hello, p_.session);
        hello += ",\"token\":";
        json_quote(hello, p_.token);
        hello += ",\"max_dave_protocol_version\":" + to_str(discord::dave::MaxSupportedProtocolVersion()) + "}}";
    }
    if (!ws.send_text(hello)) return false;
    const u64 began = now_ms();
    u64 report_at = began + 10000;

    auto on_data = [&](bool text, bool first, bool last, const char* p, size_t n) {
        if (first) { in_msg_.clear(); too_big_ = false; }
        if (in_msg_.size() + n > kMaxSignal) too_big_ = true;
        if (!too_big_) in_msg_.append(p, n);
        if (!last || too_big_) return;
        if (text) on_text(ws, in_msg_);
        else on_bin(in_msg_);
    };

    while (!stop_ && !fatal_) {
        for (;;) {
            std::pair<bool, std::string> m;
            {
                Lock l(send_mtx_);
                // Nothing but the greeting may go out before the server has accepted it.
                if (sendq_.empty() || !(resume ? resumed_ok_ : ready_)) break;
                m = std::move(sendq_.front());
                sendq_.pop_front();
            }
            if (!ws.send(m.first, m.second.data(), m.second.size())) return false;
            if (m.first && m.second.compare(0, kSpeaking.size(), kSpeaking) == 0) announced_ = m.second[kSpeaking.size()] == '1';
        }
        if (heal_.exchange(false)) dave_->rejoin_group();
        if (now_ms() >= report_at) {
            report("call");
            report_at = now_ms() + 30000;
        }
        if (!ws.poll(20, on_data)) return false;
        const u64 t = now_ms();
        if (hb_interval_ && t >= hb_next_) {
            if (!hb_acked_) { logf("voice heartbeat lost"); return false; }
            hb_acked_ = false;
            hb_next_ = t + hb_interval_;
            if (!ws.send_text("{\"op\":3,\"d\":{\"t\":" + to_str(t) + ",\"seq_ack\":" + std::to_string(seq_) + "}}")) return false;
        }
        if (status_ != Status::Connected && t - began > 20000) { logf("voice handshake timed out"); return false; }
    }
    return true;
}

void Voice::on_text(WebSocket& ws, const std::string& m)
{
    int op = -1, seq = -1;
    json_parse(m.data(), m.size(), [&](JsonReader& r, JType t, const std::string& v) {
        if (t != JType::Num) return;
        if (r.at("op")) op = atoi(v.c_str());
        else if (r.at("seq")) seq = atoi(v.c_str());
    });
    if (seq >= 0) seq_ = seq;

    u32 num_ssrc = 0, port = 0, epoch = 0, tid = 0, ver = 0;
    double interval = 0;
    std::string ip, mode;
    u64 user = 0;
    bool aes = false, xcc = false;
    std::vector<u64> ids;
    std::vector<u8> key;
    json_parse(m.data(), m.size(), [&](JsonReader& r, JType t, const std::string& v) {
        if (t == JType::Num) {
            const u32 n = u32(strtoul(v.c_str(), nullptr, 10));
            if (r.at("d.heartbeat_interval")) interval = atof(v.c_str());
            else if (r.at("d.ssrc")) num_ssrc = n;
            else if (r.at("d.port")) port = n;
            else if (r.at("d.epoch")) epoch = n;
            else if (r.at("d.transition_id")) tid = n;
            else if (r.at("d.protocol_version") || r.at("d.dave_protocol_version")) ver = n;
            else if (r.at("d.secret_key.#") && key.size() < 64) key.push_back(u8(n));
        }
        else if (t == JType::Str) {
            if (r.at("d.ip")) ip = v;
            else if (r.at("d.mode")) mode = v;
            else if (r.at("d.user_id")) user = parse_u64(v.data(), v.size());
            else if (r.at("d.user_ids.#") && ids.size() < 256) ids.push_back(parse_u64(v.data(), v.size()));
            else if (r.at("d.modes.#")) {
                aes |= v == "aead_aes256_gcm_rtpsize";
                xcc |= v == "aead_xchacha20_poly1305_rtpsize";
            }
        }
    });

    switch (op) {
    case 8:
        hb_interval_ = interval >= 100 && interval < 600000 ? u32(interval) : 10000;
        hb_next_ = now_ms() + hb_interval_ / 2;
        break;
    case 6: hb_acked_ = true; break;
    case 2: {
        if (ready_) break;
        if (!aes && !xcc) { fail(Status::Ended, "Discord offers no known call encryption"); break; }
        mode_ = aes ? "aead_aes256_gcm_rtpsize" : "aead_xchacha20_poly1305_rtpsize";
        aes_ = aes;
        stop_media();
        ssrc_ = num_ssrc;
        std::string ext;
        u16 ext_port = 0;
        if (port == 0 || port > 65535 || !open_udp(ip, u16(port), num_ssrc, ext, ext_port)) {
            logf("no answer from the voice server over UDP, port %u", port);
            fail(Status::Rejoin, "Your network blocks voice traffic (UDP)");
            break;
        }
        ready_ = true;
        std::string s = "{\"op\":1,\"d\":{\"protocol\":\"udp\",\"data\":{\"address\":";
        json_quote(s, ext);
        s += ",\"port\":" + to_str(ext_port) + ",\"mode\":\"" + mode_ + "\"}}}";
        ws.send_text(s);
        break;
    }
    case 4: {
        if (mode != mode_ || key.size() != 32) { fail(Status::Rejoin, "Discord sent a bad call key"); break; }
        {
            Lock l(aead_mtx_);
            aead_.Reset();
            aead_ok_ = EVP_AEAD_CTX_init(aead_.get(), aes_ ? EVP_aead_aes_256_gcm() : EVP_aead_xchacha20_poly1305(),
                                         key.data(), key.size(), 16, nullptr);
        }
        OPENSSL_cleanse(key.data(), key.size());
        dave_->set_ssrc(ssrc_);
        dave_->on_session(u16(ver));
        if (!aead_ok_ || !start_media()) { fail(Status::Ended, "Not enough memory for a call"); break; }
        // Discord wants to hear this once before any voice.
        queue_json(kSpeaking + "0,\"delay\":0,\"ssrc\":" + to_str(ssrc_) + "}}");
        status_ = Status::Connected;
        logf("voice connected, %s, e2ee version %u", mode_.c_str(), ver);
        break;
    }
    case 9:
        resumed_ok_ = true;
        status_ = Status::Connected;
        logf("voice resumed");
        break;
    case 5:
        if (user && num_ssrc) {
            Lock l(spk_mtx_);
            if (ssrc_user_.size() < 512 || ssrc_user_.count(num_ssrc)) ssrc_user_[num_ssrc] = user;
        }
        break;
    case 11:
        for (u64 id : ids) dave_->user_joined(id);
        break;
    case 13: {
        dave_->user_left(user);
        Lock l(spk_mtx_);
        for (auto it = ssrc_user_.begin(); it != ssrc_user_.end();) {
            if (it->second == user) {
                speakers_.erase(it->first);
                it = ssrc_user_.erase(it);
            }
            else ++it;
        }
        break;
    }
    case 21: dave_->on_prepare_transition(u16(tid), u16(ver)); break;
    case 22: dave_->on_execute(u16(tid)); break;
    case 24: dave_->on_prepare_epoch(epoch, u16(ver)); break;
    default: break;
    }
}

void Voice::on_bin(const std::string& m)
{
    if (m.size() < 3) return;
    const u8* p = reinterpret_cast<const u8*>(m.data());
    seq_ = rd16be(p);
    dave_->on_binary(p[2], p + 3, m.size() - 3);
}

// ---- media ----

bool Voice::open_udp(const std::string& ip, u16 port, u32 ssrc, std::string& ext_ip, u16& ext_port)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1) return false;
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { ::close(fd); return false; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    u8 b[74] = {};
    for (int i = 0; i < 5 && !stop_; ++i) {
        memset(b, 0, sizeof b);
        wr16be(b, 1);
        wr16be(b + 2, 70);
        wr32be(b + 4, ssrc);
        ::send(fd, b, sizeof b, 0);
        const u64 end = now_ms() + 1000;
        while (now_ms() < end && !stop_) {
            pollfd pf{fd, POLLIN, 0};
            if (::poll(&pf, 1, 100) <= 0) continue;
            u8 r[128];
            ssize_t n = ::recv(fd, r, sizeof r, 0);
            if (n != 74 || rd16be(r) != 2 || rd32be(r + 4) != ssrc) continue;
            r[71] = 0;
            ext_ip = reinterpret_cast<char*>(r + 8);
            ext_port = rd16be(r + 72);
            in_addr chk;
            if (inet_pton(AF_INET, ext_ip.c_str(), &chk) != 1) continue;
            udp_ = fd;
            return true;
        }
    }
    ::close(fd);
    return false;
}

bool Voice::start_media()
{
    if (rx_th_.running()) return true;
    media_stop_ = false;
    RAND_bytes(reinterpret_cast<u8*>(&rtp_seq_), sizeof rtp_seq_);
    nonce_ = 0;
    return rx_th_.start(rx_main, this, 40 * 1024, 0x2C) && play_th_.start(play_main, this, 64 * 1024, 0x2B) &&
           tx_th_.start(tx_main, this, 80 * 1024, 0x2C);
}

void Voice::stop_media()
{
    media_stop_ = true;
    rx_th_.join();
    tx_th_.join();
    play_th_.join();
    if (udp_ >= 0) ::close(udp_);
    udp_ = -1;
    sending_ = false;
    Lock l(spk_mtx_);
    speakers_.clear();
}

void Voice::rx_main(void* p)
{
    Voice* v = static_cast<Voice*>(p);
    u8 b[kMaxPkt];
    u64 keep = 0, counter = 0;
    while (!v->media_stop_) {
        pollfd pf{v->udp_, POLLIN, 0};
        int r = ::poll(&pf, 1, 100);
        const u64 t = now_ms();
        if (t >= keep) { // keeps the router's mapping open while nobody talks
            u8 k[8];
            for (int i = 0; i < 8; ++i) k[i] = u8(counter >> (8 * i));
            ++counter;
            ::send(v->udp_, k, sizeof k, 0);
            keep = t + 5000;
        }
        if (r <= 0) continue;
        for (int i = 0; i < 32; ++i) {
            ssize_t n = ::recv(v->udp_, b, sizeof b, 0);
            if (n <= 0) {
                if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) sleep_ms(20);
                break;
            }
            try {
                v->on_packet(b, size_t(n));
            }
            catch (const std::exception&) {
                // out of memory: drop the packet
            }
        }
    }
}

void Voice::on_packet(u8* p, size_t n)
{
    // RTP version 2, payload type 120 (Opus)
    if (n < 12 + 16 + 4 || (p[0] & 0xC0) != 0x80 || (p[1] & 0x7F) != 120) return;
    const u16 seq = rd16be(p + 2);
    const u32 ssrc = rd32be(p + 8);
    if (ssrc == ssrc_) return;
    size_t hdr = 12 + 4u * (p[0] & 0x0F);
    size_t ext = 0;
    if (p[0] & 0x10) {
        if (n < hdr + 4) return;
        ext = 4u * rd16be(p + hdr + 2);
        hdr += 4;
    }
    if (n < hdr + 16 + 4) return;

    u8 nonce[24] = {};
    memcpy(nonce, p + n - 4, 4);
    u8 plain[kMaxPkt];
    size_t len = 0;
    {
        Lock l(aead_mtx_);
        if (!aead_ok_ || !EVP_AEAD_CTX_open(aead_.get(), plain, &len, sizeof plain, nonce, aes_ ? 12 : 24, p + hdr, n - hdr - 4, p, hdr))
            return;
    }
    if (len < ext) return;
    size_t end = len;
    if (p[0] & 0x20) { // padding
        u8 pad = end ? plain[end - 1] : 0;
        if (pad == 0 || pad > end - ext) return;
        end -= pad;
    }
    const u8* body = plain + ext;
    const size_t blen = end - ext;
    if (blen == 0) return;
    if (n_rx_++ == 0) logf("first voice packet arrived");

    u64 user = 0;
    std::vector<u64> known;
    {
        Lock l(spk_mtx_);
        auto it = ssrc_user_.find(ssrc);
        if (it != ssrc_user_.end()) user = it->second;
        else if (now_ms() >= next_guess_)
            for (auto& k : ssrc_user_) known.push_back(k.second);
    }
    u8 opus[kMaxPkt];
    int on = -1;
    if (user) on = dave_->decrypt(user, body, blen, opus, sizeof opus);
    else {
        // Someone who was already talking when we came in: Discord may not have said who it is.
        ++n_foreign_;
        if (now_ms() < next_guess_) return;
        user = dave_->identify(body, blen, opus, sizeof opus, on, known);
        if (!user) { next_guess_ = now_ms() + 200; return; }
        Lock l(spk_mtx_);
        if (ssrc_user_.size() < 512) ssrc_user_[ssrc] = user;
    }
    if (on <= 0) {
        ++n_locked_;
        // Seconds without a single readable packet: our keys are out of step.
        if (locked_run_++ == 0) locked_since_ = now_ms();
        if (locked_run_ > 100 && now_ms() - locked_since_ > 5000) {
            logf("voice can't be decrypted");
            heal_ = true;
            locked_run_ = 0;
        }
        return;
    }
    locked_run_ = 0;
    if (pkts_in_++ == 0) logf("first voice packet decrypted");

    Lock l(spk_mtx_);
    auto it = speakers_.find(ssrc);
    if (it == speakers_.end()) {
        if (speakers_.size() >= kMaxSpeakers) {
            // replace whoever has been quiet the longest
            auto old = speakers_.begin();
            for (auto k = speakers_.begin(); k != speakers_.end(); ++k)
                if (k->second->last_voice < old->second->last_voice) old = k;
            if (now_ms() - old->second->last_voice < 2000) return;
            speakers_.erase(old);
        }
        auto s = std::make_unique<Speaker>();
        int e = 0;
        s->dec = opus_decoder_create(48000, 2, &e);
        if (!s->dec) return;
        s->user = user;
        s->ssrc = ssrc;
        it = speakers_.emplace(ssrc, std::move(s)).first;
    }
    Speaker& s = *it->second;
    if (s.playing && s16(seq - s.next_seq) < 0) return; // too late
    auto pos = s.q.end();
    while (pos != s.q.begin()) {
        auto prev = std::prev(pos);
        if (prev->seq == seq) return;
        if (s16(seq - prev->seq) > 0) break;
        pos = prev;
    }
    if (s.q.empty()) s.first_ms = now_ms();
    s.q.insert(pos, Packet{seq, std::vector<u8>(opus, opus + on)});
    while (s.q.size() > kMaxQueue) s.q.pop_front();
}

// Produces 20 ms of one speaker. False when there is nothing to play.
bool Voice::pull(Speaker& s, s16* out)
{
    if (!s.playing) {
        if (s.q.empty()) return false;
        if (int(s.q.size()) < kPrebuffer && now_ms() - s.first_ms < 80) return false;
        s.playing = true;
        s.next_seq = s.q.front().seq;
        s.lost = 0;
        s.pcm.clear();
    }
    // The sender's clock runs slightly faster than ours: skip a block now and then.
    if (s.q.size() > 9) {
        s.q.pop_front();
        s.next_seq = s.q.front().seq;
    }
    static constexpr int kMaxDec = 5760; // 120 ms
    while (s.pcm.size() < size_t(kFrame) * 2) {
        const size_t at = s.pcm.size();
        if (!s.q.empty() && s16(s.q.front().seq - s.next_seq) <= 0) {
            Packet pk = std::move(s.q.front());
            s.q.pop_front();
            s.next_seq = u16(pk.seq + 1);
            s.lost = 0;
            s.pcm.resize(at + kMaxDec * 2);
            int n = opus_decode(s.dec, pk.data.data(), opus_int32(pk.data.size()), s.pcm.data() + at, kMaxDec, 0);
            if (n <= 0) { // damaged packet: treat as a gap
                n = kFrame;
                memset(s.pcm.data() + at, 0, size_t(n) * 2 * sizeof(s16));
            }
            s.pcm.resize(at + size_t(n) * 2);
            continue;
        }
        if (s.q.empty() && s.lost >= 3) {
            s.playing = false; // the speaker stopped
            break;
        }
        // A packet is missing. Use the copy inside the next one if there is one, else conceal it.
        ++s.lost;
        s.pcm.resize(at + kFrame * 2);
        int n = -1;
        if (!s.q.empty() && s.q.front().seq == u16(s.next_seq + 1))
            n = opus_decode(s.dec, s.q.front().data.data(), opus_int32(s.q.front().data.size()), s.pcm.data() + at, kFrame, 1);
        if (n != kFrame) n = opus_decode(s.dec, nullptr, 0, s.pcm.data() + at, kFrame, 0);
        if (n != kFrame) memset(s.pcm.data() + at, 0, kFrame * 2 * sizeof(s16));
        ++s.next_seq;
        if (s.lost > 10 && !s.q.empty()) s.next_seq = s.q.front().seq; // long gap: jump ahead
    }
    if (s.pcm.size() < size_t(kFrame) * 2) {
        if (s.pcm.empty()) return false;
        s.pcm.resize(kFrame * 2, 0);
    }
    memcpy(out, s.pcm.data(), kFrame * 2 * sizeof(s16));
    s.pcm.erase(s.pcm.begin(), s.pcm.begin() + kFrame * 2);
    return true;
}

bool Voice::mix(s32* acc)
{
    static constexpr int N = kFrame * 2;
    memset(acc, 0, N * sizeof(s32));
    bool any = false;
    s16 one[N];
    Lock l(spk_mtx_);
    for (auto& kv : speakers_) {
        Speaker& s = *kv.second;
        if (!pull(s, one)) continue;
        any = true;
        int peak = 0;
        for (int i = 0; i < N; ++i) {
            acc[i] += one[i];
            int a = one[i] < 0 ? -one[i] : one[i];
            if (a > peak) peak = a;
        }
        if (peak > 200) s.last_voice = now_ms();
    }
    return any;
}

void Voice::play_main(void* p)
{
    Voice* v = static_cast<Voice*>(p);
    static constexpr int N = kFrame * 2;
    std::vector<s32> acc;
    std::vector<s16> out;
    try {
        acc.resize(N);
        out.resize(N);
    }
    catch (const std::exception&) {
        return;
    }
    bool open = false;
    while (!v->media_stop_) {
        if (!open) {
            open = v->out_ && v->out_->open();
            v->sound_state_ = open ? 1 : 2;
            if (!open) { sleep_ms(500); continue; }
        }
        bool any = false;
        try {
            any = v->mix(acc.data());
        }
        catch (const std::exception&) {
        }
        const s32 vol = v->ctl_.deafened ? 0 : s32(v->ctl_.volume.load());
        for (int i = 0; i < N; ++i) {
            s64 x = any ? s64(acc[size_t(i)]) * vol / 100 : 0;
            out[size_t(i)] = s16(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
        }
        if (!v->out_->write(out.data())) {
            logf("the speaker stopped taking sound");
            v->out_->close();
            open = false;
            sleep_ms(200);
        }
    }
    if (open) v->out_->close();
}

void Voice::send_opus(const u8* opus, size_t n, u32 ts)
{
    u8 e2e[kMaxPkt];
    int en = dave_->encrypt(ssrc_, opus, n, e2e, 1300);
    if (en <= 0) return; // never sent without the call's own encryption
    u8 pkt[kMaxPkt];
    pkt[0] = 0x80;
    pkt[1] = 120;
    wr16be(pkt + 2, rtp_seq_++);
    wr32be(pkt + 4, ts);
    wr32be(pkt + 8, ssrc_);
    u8 nonce[24] = {};
    ++nonce_;
    memcpy(nonce, &nonce_, 4);
    size_t len = 0;
    {
        Lock l(aead_mtx_);
        if (!aead_ok_ || !EVP_AEAD_CTX_seal(aead_.get(), pkt + 12, &len, sizeof pkt - 16, nonce, aes_ ? 12 : 24, e2e, size_t(en), pkt, 12))
            return;
    }
    memcpy(pkt + 12 + len, nonce, 4);
    if (::send(udp_, pkt, 12 + len + 4, 0) < 0) ++n_send_fail_;
    else if (n_tx_++ == 0) logf("first voice packet sent");
}

void Voice::tx_main(void* p)
{
    Voice* v = static_cast<Voice*>(p);
    int e = 0;
    OpusEncoder* enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &e);
    if (!enc) { logf("no opus encoder"); return; }
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(40000));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(3));
    opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(5));
    opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));

    s16 pcm[kFrame];
    u8 out[600];
    bool open = false;
    u32 ts = 0;
    RAND_bytes(reinterpret_cast<u8*>(&ts), sizeof ts);
    u64 last_ok = now_ms();
    int hold = 0, tail = 0, zeros = 0;
    double noise = 100;
    auto speaking = [&](bool on) {
        v->sending_ = on;
        if (!on) v->announced_ = false;
        v->queue_json(kSpeaking + std::string(on ? "1" : "0") + ",\"delay\":0,\"ssrc\":" + to_str(v->ssrc_) + "}}");
    };
    while (!v->media_stop_) {
        if (!open) {
            open = v->in_ && v->in_->open();
            if (!open) {
                v->mic_state_ = 2;
                for (int i = 0; i < 20 && !v->media_stop_; ++i) sleep_ms(100);
                continue;
            }
            last_ok = now_ms();
        }
        if (!v->in_->read(pcm)) {
            v->mic_level_ = 0;
            if (now_ms() - last_ok > 3000) { // the device went away
                v->in_->close();
                open = false;
                v->mic_state_ = 2;
            }
            if (v->sending_) speaking(false);
            hold = tail = 0;
            continue;
        }
        last_ok = now_ms();
        ts += kFrame;

        // level, with the constant offset removed
        s64 sum = 0;
        for (s16 x : pcm) sum += x;
        const s32 dc = s32(sum / kFrame);
        const s32 gain = s32(v->ctl_.mic_gain.load());
        double sq = 0;
        bool all_zero = true;
        for (s16& x : pcm) {
            if (x) all_zero = false;
            s32 y = (s32(x) - dc) * gain / 100;
            x = s16(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
            sq += double(x) * x;
        }
        const double rms = std::sqrt(sq / kFrame);
        zeros = all_zero ? zeros + 1 : 0;
        v->mic_state_ = zeros > 100 ? 2 : 1; // two seconds of exact silence means nothing is plugged in
        const double db = rms > 1 ? 20 * std::log10(rms / 32768) : -90;
        v->mic_level_ = db <= -60 ? 0 : int((db + 60) * 100 / 60);

        // Send only while someone talks: the threshold follows the background noise.
        noise += (rms - noise) * (rms < noise ? 0.2 : 0.002);
        const double open_at = noise * 2.5 > 250 ? (noise * 2.5 < 2500 ? noise * 2.5 : 2500) : 250;
        const bool allowed = !v->ctl_.muted && !v->ctl_.deafened;
        if (allowed && rms > open_at) hold = 20; // 400 ms
        else if (!allowed) hold = 0;
        if (hold > 0) {
            --hold;
            if (!v->sending_) speaking(true);
            tail = 5;
            int n = opus_encode(enc, pcm, kFrame, out, sizeof out);
            if (n > 0 && v->announced_) v->send_opus(out, size_t(n), ts);
        }
        else if (tail > 0) {
            if (v->announced_) v->send_opus(kSilence, 3, ts);
            if (--tail == 0) speaking(false);
        }
    }
    if (open) v->in_->close();
    v->sending_ = false;
    v->mic_level_ = 0;
    opus_encoder_destroy(enc);
}

} // namespace dnx
