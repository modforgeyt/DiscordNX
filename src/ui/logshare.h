// Hands the log files to a phone or computer on the same Wi-Fi while the "Log files" page is open.
//
// A tiny web server answers GET and HEAD for one text file behind a random path, one connection at a
// time, with short time limits. The file is put together when the page opens: our own logs and the
// system's crash reports about this program, with memory dumps and anything that looks like a token
// taken out. Nothing is uploaded anywhere and token.txt is never opened.
//
// After logshare.c of SteamNX, Copyright (C) 2026 Modforge, LGPL-2.1-or-later.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace dnx {

class LogShare {
public:
    explicit LogShare(std::string root) : root_(std::move(root)) {}
    ~LogShare() { stop(); }
    LogShare(const LogShare&) = delete;
    LogShare& operator=(const LogShare&) = delete;

    enum class State { Off, NoNetwork, NoPort, Ready, Expired };
    // ip is the console's address in network order. random gives 16 unpredictable bytes.
    State start(uint32_t ip, const uint8_t random[16], uint64_t now);
    void poll(uint64_t now); // call often; never waits
    void stop();

    State state() const { return state_; }
    const std::string& url() const { return url_; }
    unsigned served() const { return served_; }
    bool has_report() const { return has_report_; }
    // Dark cells of the QR code, qr_size() x qr_size().
    int qr_size() const { return qr_n_; }
    bool qr_dark(int x, int y) const { return qr_[size_t(y) * size_t(qr_n_) + size_t(x)]; }

    // Markers for "it didn't close normally". who is "app" or "overlay".
    bool begin_run(const char* who); // true when the run before wasn't ended
    void end_run(const char* who);
    // True once for each new crash report about the background part.
    bool new_service_crash();

    // For the tests.
    static void clean(std::string& text);
    static int route(const std::string& request, const std::string& secret); // 1 GET, 2 HEAD, 0 anything else
    std::string collect();

private:
    std::vector<std::string> reports(const char* dir, bool only_service);
    void drop();
    bool wanted(const std::string& name, const std::string& path);
    std::string root_, url_, secret_, body_, head_, req_;
    State state_ = State::Off;
    int listener_ = -1, conn_ = -1;
    size_t sent_ = 0;
    bool answering_ = false, only_head_ = false, good_ = false, has_report_ = false;
    uint64_t conn_until_ = 0, until_ = 0;
    unsigned served_ = 0, bad_ = 0;
    std::vector<bool> qr_;
    int qr_n_ = 0;
};

} // namespace dnx
