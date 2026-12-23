// Discord's end-to-end encryption for calls (DAVE), on top of Discord's libdave.
#pragma once
#include "util.h"
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <dave/dave_interfaces.h>

namespace dnx {

class DaveMgr {
public:
    // Sends to the voice gateway: a JSON text, or a binary message whose first byte is the opcode.
    using SendJson = std::function<void(const std::string&)>;
    using SendBin = std::function<void(const std::vector<u8>&)>;

    DaveMgr(u64 self, u64 channel, SendJson sj, SendBin sb);
    ~DaveMgr();

    // Signaling, all from the voice socket thread.
    void user_joined(u64 id);
    void user_left(u64 id);
    void on_session(u16 version);
    void on_prepare_transition(u16 id, u16 version);
    void on_execute(u16 id);
    void on_prepare_epoch(u32 epoch, u16 version);
    void on_binary(u8 op, const u8* p, size_t n);

    // Media, from the audio threads.
    void set_ssrc(u32 ssrc);
    // Both return the output size, or -1 when the frame has to be dropped.
    int encrypt(u32 ssrc, const u8* in, size_t n, u8* out, size_t cap);
    int decrypt(u64 user, const u8* in, size_t n, u8* out, size_t cap);
    // Finds who sent a frame by trying the keys of everyone the known list leaves out. 0 when nobody fits.
    u64 identify(const u8* in, size_t n, u8* out, size_t cap, int& len, const std::vector<u64>& known);
    // Asks to be added again, for when nothing can be decrypted any more. From the signaling thread.
    void rejoin_group();
    bool encrypted() const { return e2ee_; }

private:
    void init_group(u16 version);
    void send_key_package();
    void prepare(u16 id, u16 version);
    void execute(u16 version);
    void setup_receiver(u64 user, u16 version);
    void recover(u16 id);
    u16 last_transition_ = 0;

    const u64 self_, channel_;
    SendJson send_json_;
    SendBin send_bin_;
    std::shared_ptr<::mlspp::SignaturePrivateKey> key_;
    std::unique_ptr<discord::dave::mls::ISession> session_;
    std::set<u64> users_;
    std::map<u16, u16> pending_;   // transition id -> protocol version
    u16 version_ = 0;              // version of the current or next group
    std::mutex media_;             // guards the encryptor and the decryptors
    std::unique_ptr<discord::dave::IEncryptor> enc_;
    std::map<u64, std::unique_ptr<discord::dave::IDecryptor>> dec_;
    std::atomic<bool> e2ee_{false};
};

} // namespace dnx
