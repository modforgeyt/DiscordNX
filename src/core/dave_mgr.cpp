#include "dave_mgr.h"
#include <mls/crypto.h>
#include <dave/logger.h>
#include <algorithm>
#include <cstring>

namespace dave = discord::dave;

namespace dnx {

static constexpr size_t kMaxUsers = 200;

static void quiet_sink(dave::LoggingSeverity sev, const char*, int, const std::string& msg)
{
    if (sev == dave::LS_ERROR) logf("e2ee: %.120s", msg.c_str());
}

DaveMgr::DaveMgr(u64 self, u64 channel, SendJson sj, SendBin sb)
    : self_(self), channel_(channel), send_json_(std::move(sj)), send_bin_(std::move(sb))
{
    dave::SetLogSink(quiet_sink);
    session_ = dave::mls::CreateSession(nullptr, "", [](const std::string&, const std::string& why) {
        logf("e2ee failure: %.100s", why.c_str());
    });
    enc_ = dave::CreateEncryptor();
}

DaveMgr::~DaveMgr() = default;

void DaveMgr::user_joined(u64 id)
{
    if (id == 0 || id == self_ || users_.size() >= kMaxUsers) return;
    if (!users_.insert(id).second) return;
    session_->AddRecognizedUser(to_str(id));
    setup_receiver(id, version_);
}

void DaveMgr::user_left(u64 id)
{
    users_.erase(id);
    session_->RemoveRecognizedUser(to_str(id));
    Lock l(media_);
    dec_.erase(id);
}

void DaveMgr::init_group(u16 version)
{
    version_ = version;
    if (version > 0) {
        session_->Init(version, channel_, to_str(self_), key_);
        send_key_package();
    }
    else {
        session_->Reset();
        execute(0);
    }
}

void DaveMgr::send_key_package()
{
    std::vector<u8> kp = session_->GetMarshalledKeyPackage();
    if (kp.empty()) { logf("e2ee: no key package"); return; }
    kp.insert(kp.begin(), u8(26));
    send_bin_(kp);
}

void DaveMgr::on_session(u16 version)
{
    if (version > dave::MaxSupportedProtocolVersion()) version = dave::MaxSupportedProtocolVersion();
    pending_.clear();
    init_group(version);
    if (version == 0)
        for (u64 u : users_) setup_receiver(u, 0);
}

void DaveMgr::on_prepare_epoch(u32 epoch, u16 version)
{
    if (epoch == 1) init_group(version);
    else {
        version_ = version;
        session_->SetProtocolVersion(version);
    }
}

void DaveMgr::on_prepare_transition(u16 id, u16 version)
{
    if (version == 0) version_ = 0;
    prepare(id, version);
}

// Receivers switch as soon as the new keys exist; the sender waits for the execute message.
void DaveMgr::prepare(u16 id, u16 version)
{
    last_transition_ = id;
    for (u64 u : users_) setup_receiver(u, version);
    if (id == 0) {
        execute(version);
        return;
    }
    if (pending_.size() >= 16) pending_.erase(pending_.begin());
    pending_[id] = version;
    send_json_("{\"op\":23,\"d\":{\"transition_id\":" + to_str(id) + "}}");
}

void DaveMgr::on_execute(u16 id)
{
    auto it = pending_.find(id);
    if (it == pending_.end()) return;
    u16 v = it->second;
    pending_.erase(it);
    execute(v);
}

void DaveMgr::execute(u16 version)
{
    if (version == 0) {
        Lock l(media_);
        enc_->SetPassthroughMode(true);
        e2ee_ = false;
        return;
    }
    auto ratchet = session_->GetKeyRatchet(to_str(self_));
    Lock l(media_);
    enc_->SetPassthroughMode(false);
    e2ee_ = ratchet != nullptr;
    enc_->SetKeyRatchet(std::move(ratchet));
}

void DaveMgr::setup_receiver(u64 user, u16 version)
{
    std::unique_ptr<dave::IKeyRatchet> r;
    if (version > 0) r = session_->GetKeyRatchet(to_str(user));
    Lock l(media_);
    auto& d = dec_[user];
    if (!d) d = dave::CreateDecryptor();
    if (version == 0) d->TransitionToPassthroughMode(true);
    else if (r) {
        d->TransitionToPassthroughMode(false);
        d->TransitionToKeyRatchet(std::move(r));
    }
}

void DaveMgr::recover(u16 id)
{
    logf("e2ee: asking to be added to the call again");
    send_json_("{\"op\":31,\"d\":{\"transition_id\":" + to_str(id) + "}}");
    init_group(version_ ? version_ : 1);
}

void DaveMgr::rejoin_group()
{
    if (version_) recover(last_transition_);
}

void DaveMgr::on_binary(u8 op, const u8* p, size_t n)
{
    switch (op) {
    case 25:
        session_->SetExternalSender(std::vector<u8>(p, p + n));
        break;
    case 27: {
        auto out = session_->ProcessProposals(std::vector<u8>(p, p + n));
        if (out && !out->empty()) {
            out->insert(out->begin(), u8(28));
            send_bin_(*out);
        }
        break;
    }
    case 29: {
        if (n < 2) return;
        u16 id = rd16be(p);
        auto res = session_->ProcessCommit(std::vector<u8>(p + 2, p + n));
        if (std::holds_alternative<dave::ignored_t>(res)) return;
        if (std::holds_alternative<dave::failed_t>(res)) recover(id);
        else prepare(id, session_->GetProtocolVersion());
        break;
    }
    case 30: {
        if (n < 2) return;
        u16 id = rd16be(p);
        auto res = session_->ProcessWelcome(std::vector<u8>(p + 2, p + n));
        if (!res) recover(id);
        else prepare(id, session_->GetProtocolVersion());
        break;
    }
    default: break;
    }
}

void DaveMgr::set_ssrc(u32 ssrc)
{
    Lock l(media_);
    enc_->AssignSsrcToCodec(ssrc, dave::Codec::Opus);
}

int DaveMgr::encrypt(u32 ssrc, const u8* in, size_t n, u8* out, size_t cap)
{
    Lock l(media_);
    size_t w = 0;
    if (enc_->GetMaxCiphertextByteSize(dave::MediaType::Audio, n) > cap) return -1;
    auto r = enc_->Encrypt(dave::MediaType::Audio, ssrc, dave::MakeArrayView(in, n), dave::MakeArrayView(out, cap), &w);
    return r == dave::IEncryptor::Success ? int(w) : -1;
}

u64 DaveMgr::identify(const u8* in, size_t n, u8* out, size_t cap, int& len, const std::vector<u64>& known)
{
    std::vector<u64> ids;
    {
        Lock l(media_);
        for (auto& d : dec_)
            if (std::find(known.begin(), known.end(), d.first) == known.end()) ids.push_back(d.first);
    }
    if (ids.size() == 1 && !e2ee_) { len = decrypt(ids[0], in, n, out, cap); return len > 0 ? ids[0] : 0; }
    if (!e2ee_) return 0; // without the call's own keys there is no proof of who it is
    for (u64 id : ids)
        if ((len = decrypt(id, in, n, out, cap)) > 0) return id;
    return 0;
}

int DaveMgr::decrypt(u64 user, const u8* in, size_t n, u8* out, size_t cap)
{
    Lock l(media_);
    auto it = dec_.find(user);
    if (it == dec_.end()) return -1;
    size_t w = 0;
    if (it->second->GetMaxPlaintextByteSize(dave::MediaType::Audio, n) > cap) return -1;
    auto r = it->second->Decrypt(dave::MediaType::Audio, dave::MakeArrayView(in, n), dave::MakeArrayView(out, cap), &w);
    return r == dave::IDecryptor::Success ? int(w) : -1;
}

} // namespace dnx
