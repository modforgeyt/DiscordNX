#include "api_nx.h"
#include "swap.h"
#include <cstring>
#include <memory>

namespace dnx {

uint64_t nx_ms() { return armTicksToNs(armGetSystemTick()) / 1000000ULL; }

bool nx_local_time(uint32_t t, int& h, int& m)
{
    TimeCalendarTime ct;
    TimeCalendarAdditionalInfo info;
    if (R_FAILED(timeToCalendarTimeWithMyRule(t, &ct, &info))) return false;
    h = ct.hour;
    m = ct.minute;
    return true;
}

bool NxApi::connect()
{
    if (open_) return true;
    if (nx_ms() < next_try_) return false;
    next_try_ = nx_ms() + 1000;
    if (R_FAILED(smInitialize())) return false;
    // Asking for a missing service would wait for ever, so ask Atmosphere whether it exists first.
    const SmServiceName name = smEncodeName(kServiceName);
    u8 has = 0;
    Handle h = INVALID_HANDLE;
    if (R_SUCCEEDED(tipcDispatchInOut(smGetServiceSessionTipc(), 65100, name, has)) && has && R_SUCCEEDED(smGetServiceOriginal(&h, name))) {
        tipcCreate(&srv_, h);
        open_ = true;
    }
    smExit();
    return open_;
}

void NxApi::disconnect()
{
    if (open_) tipcClose(&srv_);
    open_ = false;
}

bool NxApi::call(Cmd c, const void* in, size_t n, std::string& out, uint32_t& rc)
{
    if (!connect()) return false;
    static u32 none; // writable memory on purpose: messages may not point into code
    out.resize(kListBuf);
    struct { u32 rc, len; } ans{};
    Result r = tipcDispatchOut(&srv_, u32(c), ans,
        .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In, SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
        .buffers = {{n ? in : &none, n ? n : sizeof none}, {&out[0], out.size()}});
    if (R_FAILED(r)) {
        svcCloseHandle(srv_.session);
        open_ = false;
        out.clear();
        return false;
    }
    rc = ans.rc;
    out.resize(ans.len <= kListBuf ? ans.len : 0);
    return true;
}

// The overlay has no SD card open by default, the app has.
struct Card {
    const bool was = fsdevGetDeviceFileSystem("sdmc") != nullptr;
    const bool ok = was || R_SUCCEEDED(fsdevMountSdmc());
    ~Card() { if (!was && ok) fsdevUnmountDevice("sdmc"); }
};

// Wi-Fi address and a small set of network buffers, only while the page is open.
static uint32_t network(bool on)
{
    static std::unique_ptr<Card> card;
    static bool sockets;
    if (!on) {
        if (sockets) socketExit();
        sockets = false;
        card.reset();
        return 0;
    }
    if (!card) card = std::make_unique<Card>();
    if (R_FAILED(smInitialize())) return 0;
    u32 ip = 0;
    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        if (R_FAILED(nifmGetCurrentIpAddress(&ip))) ip = 0;
        nifmExit();
    }
    if (ip && !sockets) {
        static const SocketInitConfig cfg = {
            .tcp_tx_buf_size = 0x4000, .tcp_rx_buf_size = 0x2000, .tcp_tx_buf_max_size = 0, .tcp_rx_buf_max_size = 0,
            .udp_tx_buf_size = 0x2400, .udp_rx_buf_size = 0x2400, .sb_efficiency = 1, .num_bsd_sessions = 1, .bsd_service_type = BsdServiceType_User};
        sockets = R_SUCCEEDED(socketInitialize(&cfg));
    }
    smExit();
    return ip;
}

void nx_logs_begin(Ui& ui, LogShare& logs, const char* who)
{
    ui.logs = &logs;
    ui.network = network;
    ui.random = [](uint8_t* p, size_t n) { randomGet(p, n); };
    ui.service_crashed = [&logs] {
        Card c;
        return logs.new_service_crash();
    };
    Card c;
    const bool a = logs.begin_run(who), b = logs.new_service_crash();
    if (a || b) ui.it_crashed();
}

void nx_logs_end(LogShare& logs, const char* who)
{
    logs.stop();
    network(false);
    Card c;
    logs.end_run(who);
}

bool NxApi::start_service()
{
    // Nothing of ours runs now, so this is the moment to finish an update that was cut off.
    const bool mounted = fsdevGetDeviceFileSystem("sdmc") != nullptr;
    if (mounted || R_SUCCEEDED(fsdevMountSdmc())) {
        swap_recover("sdmc:");
        if (!mounted) fsdevUnmountDevice("sdmc");
    }
    if (R_FAILED(smInitialize())) return false;
    Result r = pmshellInitialize();
    if (R_SUCCEEDED(r)) {
        NcmProgramLocation loc{};
        loc.program_id = kSysTitleId;
        loc.storageID = NcmStorageId_None;
        u64 pid = 0;
        r = pmshellLaunchProgram(0, &loc, &pid);
        pmshellExit();
    }
    smExit();
    next_try_ = nx_ms() + 500;
    return R_SUCCEEDED(r);
}

} // namespace dnx
