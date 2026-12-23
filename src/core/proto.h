// What the app and the overlay exchange with the background service. Plain data only.
#pragma once
#include <cstddef>
#include <cstdint>

namespace dnx {

static constexpr uint32_t kProtoVersion = 3;
static constexpr const char* kServiceName = "dcordnx"; // at most 8 characters
static constexpr uint64_t kSysTitleId = 0x4200000000D15C0DULL;
static constexpr size_t kListBuf = 0x8000;

enum class Cmd : uint32_t {
    GetState = 0,   // out: StateOut
    ListGuilds,     // in: ListIn, out: ListHead + GuildRec[]
    OpenGuild,      // in: IdIn
    ListChannels,   // in: ListIn, out: ListHead + ChannelRec[]
    OpenChannel,    // in: IdIn
    ListMessages,   // in: ListIn, out: ListHead + packed messages (MsgHead, author, text)
    SendText,       // in: u64 channel + UTF-8 text
    JoinVoice,      // in: JoinIn
    LeaveVoice,
    SetVoice,       // in: VoiceSetIn
    SendShot,       // in: IdIn (channel)
    Reconnect,      // reads the token file again
    ListVoice,      // in: IdIn (channel, 0 = current call), out: ListHead + VoiceRec[]
    GetLog,         // out: text
    CheckUpdate,    // looks for a new release now
    InstallUpdate,
    Quit = 16,      // stops the service, so that a new version can start. Keep this number for ever
    GetPic,         // in: PicIn, out: PicOut and, when ready, kPicSide * kPicSide pixels of R5 G6 B5
    Count
};

enum class Conn : uint8_t { NoToken, Connecting, Online, Failed };
enum class VState : uint8_t { Idle, Joining, Connected, Reconnecting };
enum class Upd : uint8_t { Unknown, Checking, Current, Available, Downloading, Installed, Failed };
enum class Mic : uint8_t { Unknown, Ok, Missing };

struct StateOut {
    uint32_t version;
    uint32_t rev_guilds, rev_channels, rev_messages, rev_voice;
    uint32_t toast_id;
    uint64_t guild, channel;            // what is open
    uint64_t voice_guild, voice_channel;
    uint64_t self_id;
    Conn conn;
    VState voice;
    Mic mic;
    uint8_t mic_level;                  // 0..100
    uint8_t muted, deafened, e2ee, busy;
    uint8_t sending;                    // voice is being sent now
    uint8_t loading_channels, loading_messages, pad;
    uint16_t volume, mic_gain;          // percent
    char self_name[64];
    char status[128];
    char voice_name[96];
    char toast[128];
    Upd update;
    uint8_t update_percent;
    uint8_t sound;                      // speaker in a call: 0 unknown, 1 working, 2 refused by the system
    uint8_t pad2[5];
    char version_name[16];              // of the running service
    char update_version[16];
};

struct ListIn { uint32_t offset; };
struct ListHead { uint32_t rev, total, count, pad; };
struct IdIn { uint64_t id; };
struct JoinIn { uint64_t guild, channel; };
struct VoiceSetIn { uint8_t muted, deafened; uint16_t volume, mic_gain, pad; };

// Profile pictures and server icons.
static constexpr int kPicSide = 96;
enum class PicKind : uint32_t { User, Guild };
enum class PicState : uint32_t { None, Pending, Ready }; // None: draw the initials
struct PicIn { uint64_t id; PicKind kind; uint32_t pad; };
struct PicOut { PicState state; uint32_t pad; };

struct GuildRec { uint64_t id; uint8_t unread; char name[103]; };
enum : uint8_t { kChanCategory = 4, kChanText = 0, kChanVoice = 2, kChanNews = 5 };
struct ChannelRec { uint64_t id; uint8_t type, unread; uint16_t members; char name[100]; };
struct VoiceRec { uint64_t id; uint8_t speaking, muted, deafened, self; char name[68]; };
struct MsgHead { uint64_t id, author; uint32_t unix_time; uint16_t author_len, text_len; uint8_t mine, pad[7]; };

static_assert(sizeof(GuildRec) == 112 && sizeof(ChannelRec) == 112 && sizeof(VoiceRec) == 80 && sizeof(MsgHead) == 32);

} // namespace dnx
