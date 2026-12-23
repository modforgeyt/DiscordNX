#include "logshare.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
extern "C" {
#include "qrcodegen.h"
}
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace dnx {

static constexpr size_t kFileMax = 48 * 1024;    // of each file, the end of it
static constexpr uint64_t kOpenFor = 10 * 60000; // then the page has to be opened again
static constexpr uint64_t kConnFor = 15000;
static constexpr unsigned kBadMax = 64;
static constexpr const char* kService = "4200000000d15c0d";

// ---- what is handed out ----

static bool hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static bool tokenish(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("_-+/=.", c); }

void LogShare::clean(std::string& t)
{
    std::string out;
    out.reserve(t.size());
    bool in_dump = false;
    for (size_t at = 0; at < t.size();) {
        size_t e = t.find('\n', at);
        if (e == std::string::npos) e = t.size();
        // A row of a memory dump has eight or more separate hex bytes. Memory can hold secrets.
        int bytes = 0;
        for (size_t i = at; i + 1 < e; ++i)
            if (hex(t[i]) && hex(t[i + 1]) && (i == at || t[i - 1] == ' ' || t[i - 1] == ':' || t[i - 1] == '\t') && (i + 2 >= e || t[i + 2] == ' ' || t[i + 2] == '\r')) ++bytes, ++i;
        if (bytes >= 8) {
            if (!in_dump) out += "[memory dump left out]\n";
            in_dump = true;
            at = e + 1;
            continue;
        }
        in_dump = false;
        for (size_t i = at; i < e;) {
            const char c = t[i];
            if (!c || !tokenish(c)) {
                out += (uint8_t(c) < 32 && c != '\t' && c != '\r') || c == 127 ? ' ' : c;
                ++i;
                continue;
            }
            size_t j = i;
            int up = 0, low = 0, dig = 0, dots = 0;
            for (; j < e && t[j] && tokenish(t[j]); ++j) {
                up |= t[j] >= 'A' && t[j] <= 'Z';
                low |= t[j] >= 'a' && t[j] <= 'z';
                dig |= t[j] >= '0' && t[j] <= '9';
                dots += t[j] == '.';
            }
            // Bot tokens have two dots; keys mix upper and lower case letters with digits.
            // Addresses and build ids are plain hex and stay readable.
            const bool secret = (j - i >= 40 && dots >= 2 && up && low) || (j - i >= 28 && up && low && dig) || t.compare(i, 3, "eyJ") == 0;
            if (secret) out += "[left out]";
            else out.append(t, i, j - i);
            i = j;
        }
        if (e < t.size()) out += '\n';
        at = e + 1;
    }
    t.swap(out);
}

static std::string tail_of(const std::string& path, size_t max)
{
    std::string s;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return s;
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    const bool cut = len > long(max);
    fseek(f, cut ? len - long(max) : 0, SEEK_SET);
    s.resize(len < 0 ? 0 : cut ? max : size_t(len));
    if (!s.empty()) s.resize(fread(&s[0], 1, s.size(), f));
    fclose(f);
    if (cut) s.erase(0, s.find('\n') == std::string::npos ? s.size() : s.find('\n') + 1); // a cut line could hide half a token
    return s;
}

// Reports of the background part carry its title id in their name. Those of the app and the overlay
// carry the id of whatever hosted them, so they only count when they name our program inside.
bool LogShare::wanted(const std::string& name, const std::string& path)
{
    std::string low = name;
    for (char& c : low) if (c >= 'A' && c <= 'Z') c = char(c + 32);
    if (low.size() < 5 || low.compare(low.size() - 4, 4, ".log") != 0) return false;
    if (low.find(kService) != std::string::npos) return true;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    static const char kName[] = "discordnx";
    bool hit = false;
    size_t k = 0;
    char b[512];
    for (size_t total = 0, n; !hit && total < 256 * 1024 && (n = fread(b, 1, sizeof b, f)) > 0; total += n)
        for (size_t i = 0; i < n && !hit; ++i) {
            k = b[i] == kName[k] ? k + 1 : b[i] == kName[0] ? 1 : 0;
            hit = k == sizeof kName - 1;
        }
    fclose(f);
    return hit;
}

// Newest first. Atmosphere starts each name with the time.
std::vector<std::string> LogShare::reports(const char* dir, bool only_service)
{
    std::vector<std::string> names;
    const std::string base = root_ + dir;
    if (DIR* d = opendir(base.c_str())) {
        int seen = 0;
        while (dirent* e = readdir(d)) {
            if (++seen > 3000) break;
            const std::string n = e->d_name;
            if (n.size() < 5 || n.size() > 100) continue;
            names.push_back(n);
        }
        closedir(d);
    }
    std::sort(names.rbegin(), names.rend());
    std::vector<std::string> out;
    int looked = 0;
    for (auto& n : names) {
        std::string low = n;
        for (char& c : low) if (c >= 'A' && c <= 'Z') c = char(c + 32);
        const bool ours = low.find(kService) != std::string::npos;
        if (only_service ? !ours : (++looked > 30 || !wanted(n, base + n))) continue;
        out.push_back(base + n);
        if (out.size() == 2) break;
    }
    return out;
}

std::string LogShare::collect()
{
    std::string out = "Discord NX " DNX_VERSION " log files\n";
    has_report_ = false;
    auto add = [&](const std::string& title, const std::string& path) {
        std::string s = tail_of(path, kFileMax);
        clean(s);
        out += "\n===== " + title + " =====\n" + (s.empty() ? "(none)\n" : s);
        if (out.back() != '\n') out += '\n';
    };
    add("background part, this run", root_ + "/config/discordnx/log.txt");
    add("background part, the run before", root_ + "/config/discordnx/log-previous.txt");
    for (const char* dir : {"/atmosphere/crash_reports/", "/atmosphere/fatal_reports/"})
        for (auto& p : reports(dir, false)) {
            add("system report " + p.substr(p.rfind('/') + 1), p);
            has_report_ = true;
        }
    if (!has_report_) out += "\nNo crash reports about Discord NX.\n";
    return out;
}

// ---- runs that ended badly ----

bool LogShare::begin_run(const char* who)
{
    const std::string p = root_ + "/config/discordnx/open-" + who + ".txt";
    struct stat st;
    const bool bad = stat(p.c_str(), &st) == 0;
    mkdir((root_ + "/config").c_str(), 0777);
    mkdir((root_ + "/config/discordnx").c_str(), 0777);
    if (FILE* f = fopen(p.c_str(), "wb")) {
        fputs("This file goes away when Discord NX closes normally.\n", f);
        fclose(f);
    }
    return bad;
}

void LogShare::end_run(const char* who) { remove((root_ + "/config/discordnx/open-" + who + ".txt").c_str()); }

bool LogShare::new_service_crash()
{
    const std::string seen = root_ + "/config/discordnx/crash-seen.txt";
    std::string newest;
    for (const char* dir : {"/atmosphere/crash_reports/", "/atmosphere/fatal_reports/"})
        for (auto& p : reports(dir, true)) newest = std::max(newest, p.substr(p.rfind('/') + 1));
    if (newest.empty() || tail_of(seen, 200) >= newest) return false;
    if (FILE* f = fopen(seen.c_str(), "wb")) {
        fputs(newest.c_str(), f);
        fclose(f);
    }
    return true;
}

// ---- the server ----

int LogShare::route(const std::string& r, const std::string& secret)
{
    const int kind = r.compare(0, 4, "GET ") == 0 ? 1 : r.compare(0, 5, "HEAD ") == 0 ? 2 : 0;
    if (!kind || secret.size() < 16) return 0;
    const std::string want = "/" + secret + "/discordnx-logs.txt HTTP/1.";
    return r.compare(kind == 1 ? 4 : 5, want.size(), want) == 0 ? kind : 0;
}

static bool nonblock(int fd) { return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) == 0; }

LogShare::State LogShare::start(uint32_t ip, const uint8_t random[16], uint64_t now)
{
    stop();
    served_ = bad_ = 0;
    if (!ip) return state_ = State::NoNetwork;
    if ((listener_ = socket(AF_INET, SOCK_STREAM, 0)) < 0) return state_ = State::NoPort;
    int one = 1;
    setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    int port = 8080;
    for (; port < 8090; ++port) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(port));
        a.sin_addr.s_addr = ip; // the Wi-Fi address only
        if (bind(listener_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) break;
    }
    if (port == 8090 || listen(listener_, 2) != 0 || !nonblock(listener_)) {
        stop();
        return state_ = State::NoPort;
    }
    static const char abc[] = "abcdefghijkmnpqrstuvwxyz23456789"; // 32 characters, none that look alike
    for (int i = 0; i < 16; ++i) secret_ += abc[random[i] & 31];  // 80 bits
    char b[64];
    const uint8_t* q = reinterpret_cast<const uint8_t*>(&ip);
    snprintf(b, sizeof b, "http://%u.%u.%u.%u:%d/", q[0], q[1], q[2], q[3], port);
    url_ = b + secret_ + "/discordnx-logs.txt";
    body_ = collect();

    std::vector<uint8_t> tmp(qrcodegen_BUFFER_LEN_FOR_VERSION(10)), code(qrcodegen_BUFFER_LEN_FOR_VERSION(10));
    if (qrcodegen_encodeText(url_.c_str(), tmp.data(), code.data(), qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, true)) {
        qr_n_ = qrcodegen_getSize(code.data());
        qr_.assign(size_t(qr_n_ * qr_n_), false);
        for (int y = 0; y < qr_n_; ++y)
            for (int x = 0; x < qr_n_; ++x) qr_[size_t(y * qr_n_ + x)] = qrcodegen_getModule(code.data(), x, y);
    }
    until_ = now + kOpenFor;
    return state_ = State::Ready;
}

void LogShare::drop()
{
    if (conn_ >= 0) { shutdown(conn_, SHUT_RDWR); close(conn_); }
    conn_ = -1;
    req_.clear();
    head_.clear();
    answering_ = false;
    sent_ = 0;
}

void LogShare::stop()
{
    drop();
    if (listener_ >= 0) close(listener_);
    listener_ = -1;
    state_ = State::Off;
    std::fill(secret_.begin(), secret_.end(), 'x');
    secret_.clear();
    url_.clear();
    std::string().swap(body_);
    qr_.clear();
    qr_n_ = 0;
}

void LogShare::poll(uint64_t now)
{
    if (state_ != State::Ready) return;
    if (now > until_ || bad_ >= kBadMax) {
        stop();
        state_ = State::Expired;
        return;
    }
    if (conn_ < 0) {
        pollfd p{listener_, POLLIN, 0};
        if (::poll(&p, 1, 0) <= 0) return;
        conn_ = accept(listener_, nullptr, nullptr);
        if (conn_ < 0) return;
        if (!nonblock(conn_)) { drop(); return; }
        conn_until_ = now + kConnFor;
    }
    if (now > conn_until_) { drop(); return; }
    if (!answering_) {
        char b[512];
        const ssize_t n = recv(conn_, b, sizeof b, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { drop(); return; }
        if (n < 0) return;
        req_.append(b, size_t(n));
        if (req_.find("\r\n\r\n") == std::string::npos) {
            if (req_.size() > 4096) { ++bad_; drop(); }
            return;
        }
        const int kind = route(req_, secret_);
        good_ = kind != 0;
        only_head_ = kind == 2;
        if (!good_) {
            ++bad_;
            head_ = "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 10\r\nConnection: close\r\n\r\nNot found\n";
        }
        else head_ = "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: " + std::to_string(body_.size()) +
                     "\r\nContent-Disposition: attachment; filename=\"discordnx-logs.txt\"\r\nCache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n";
        answering_ = true;
        sent_ = 0;
    }
    const size_t total = head_.size() + (good_ && !only_head_ ? body_.size() : 0);
    while (sent_ < total) {
        const bool h = sent_ < head_.size();
        const char* p = h ? head_.data() + sent_ : body_.data() + (sent_ - head_.size());
        const size_t left = h ? head_.size() - sent_ : total - sent_;
        const ssize_t n = send(conn_, p, left < 8192 ? left : 8192, MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        if (n <= 0) { drop(); return; }
        sent_ += size_t(n);
    }
    if (good_ && !only_head_) ++served_;
    drop();
}

} // namespace dnx
