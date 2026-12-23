// TLS sockets, HTTP and WebSocket on top of BoringSSL.
#pragma once
#include "util.h"
#include <atomic>
#include <functional>
#include <openssl/base.h>

namespace dnx {

// Builds the TLS client context with the built-in root certificates. Certificate and host name
// checks are always on. extra_root_pem is only used by the tests.
bool tls_global_init(const char* extra_root_pem = nullptr);
void tls_global_exit();

class TlsConn {
public:
    TlsConn() = default;
    TlsConn(const TlsConn&) = delete;
    TlsConn& operator=(const TlsConn&) = delete;
    ~TlsConn() { close(); }

    bool connect(const std::string& host, u16 port, u32 timeout_ms, const std::atomic<bool>* cancel);
    // >0 bytes read, 0 nothing within the timeout, -1 closed or failed.
    int read(void* buf, size_t n, u32 timeout_ms);
    bool write(const void* buf, size_t n);
    void close();
    bool open() const { return ssl_ != nullptr; }
    const std::string& error() const { return err_; }

private:
    int wait(bool rd, u32 timeout_ms);
    int fd_ = -1;
    SSL* ssl_ = nullptr;
    std::string err_;
};

struct HttpResult {
    int status = 0;          // 0 when no answer arrived
    double reset_after = 0;  // seconds until the rate limit bucket refills, when it is empty
    double retry_after = 0;  // seconds, on 429
    std::string location;    // where a redirect points
};

// One keep-alive HTTPS connection to the API host.
class HttpClient {
public:
    using BodySink = std::function<void(const char*, size_t)>;
    void set_host(std::string host, u16 port) { host_ = std::move(host); port_ = port; }
    // The auth header is passed in per call and never logged.
    HttpResult request(const char* method, const std::string& path, const std::string& auth,
                       const char* content_type, const std::string& body_head, const void* blob, size_t blob_len,
                       const std::string& body_tail, const BodySink& sink, const std::atomic<bool>* cancel);
    void close() { c_.close(); }
    const std::string& error() const { return err_; }
    void set_agent(std::string a) { agent_ = std::move(a); }
    // For downloads: no limit on the whole transfer, only on the time without any data.
    void set_slow(bool s) { slow_ = s; }
    // For use inside the sink.
    void abort() { abort_ = true; }
    int status() const { return status_; }

private:
    bool try_once(const std::string& head, const std::string& body_head, const void* blob, size_t blob_len,
                  const std::string& body_tail, const BodySink& sink, HttpResult& r, bool& got_bytes,
                  const std::atomic<bool>* cancel);
    int getc_(u32 deadline_left);
    bool read_line(std::string& line, u64 deadline, const std::atomic<bool>* cancel);
    TlsConn c_;
    std::string host_, err_, agent_ = "DiscordBot (discordnx, " DNX_VERSION ")";
    bool slow_ = false, abort_ = false;
    int status_ = 0;
    u16 port_ = 443;
    char buf_[2048];
    size_t pos_ = 0, len_ = 0;
    u64 last_use_ = 0;
};

class WebSocket {
public:
    // Data arrives in pieces. first/last mark message boundaries.
    using DataFn = std::function<void(bool text, bool first, bool last, const char*, size_t)>;
    bool connect(const std::string& host, u16 port, const std::string& path, const std::atomic<bool>* cancel);
    // Handles waiting input. Returns false once the connection is gone.
    bool poll(u32 timeout_ms, const DataFn& fn);
    bool send(bool text, const void* p, size_t n);
    bool send_text(const std::string& s) { return send(true, s.data(), s.size()); }
    void close(u16 code);
    bool open() const { return c_.open(); }
    int close_code() const { return close_code_; }
    const std::string& error() const { return err_; }

private:
    bool send_frame(u8 op, const void* p, size_t n);
    bool consume(const u8* p, size_t n, const DataFn& fn);
    TlsConn c_;
    std::string err_;
    int close_code_ = 0;
    // frame parser
    u8 hdr_[14];
    size_t hdr_len_ = 0;
    u64 left_ = 0;
    bool in_payload_ = false, fin_ = false, msg_open_ = false, msg_text_ = false, first_ = false;
    u8 op_ = 0;
    u8 ctl_[125];
    size_t ctl_len_ = 0;
};

// Splits "wss://host:port/path" (scheme and path optional).
bool split_url(const std::string& url, std::string& host, u16& port, std::string& path);

} // namespace dnx
