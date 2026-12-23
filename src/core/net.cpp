#include "net.h"
#include "roots.h"
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <strings.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/base64.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <algorithm>
#include <openssl/x509.h>

namespace dnx {

static SSL_CTX* g_ctx;
static BIO_METHOD* g_bio;

// A plain socket BIO that reports would-block correctly on every platform.
static int bio_write(BIO* b, const char* p, int n)
{
    BIO_clear_retry_flags(b);
    int fd = int(intptr_t(BIO_get_data(b)));
#ifdef MSG_NOSIGNAL
    ssize_t r = ::send(fd, p, size_t(n), MSG_NOSIGNAL);
#else
    ssize_t r = ::send(fd, p, size_t(n), 0);
#endif
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) BIO_set_retry_write(b);
    return int(r);
}
static int bio_read(BIO* b, char* p, int n)
{
    BIO_clear_retry_flags(b);
    int fd = int(intptr_t(BIO_get_data(b)));
    ssize_t r = ::recv(fd, p, size_t(n), 0);
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) BIO_set_retry_read(b);
    return int(r);
}
static long bio_ctrl(BIO*, int cmd, long, void*) { return cmd == BIO_CTRL_FLUSH ? 1 : 0; }

// The full root list is large, so a root is only unpacked when a server's certificate names it.
// The normal check then runs on the whole chain, dates and host name included.
static void need_root(X509_STORE* store, X509* cert)
{
    const u8* want;
    size_t want_len;
    if (!cert || !X509_NAME_get0_der(X509_get_issuer_name(cert), &want, &want_len) || !want_len) return;
    const u8* p = kRootsDer;
    for (size_t i = 0; i < kRootCount; p += kRootSizes[i++]) {
        // Quick look first: the name has to be somewhere inside.
        if (std::search(p, p + kRootSizes[i], want, want + want_len) == p + kRootSizes[i]) continue;
        const u8* q = p;
        X509* x = d2i_X509(nullptr, &q, long(kRootSizes[i]));
        const u8* have;
        size_t have_len;
        if (x && X509_NAME_get0_der(X509_get_subject_name(x), &have, &have_len) && have_len == want_len && memcmp(have, want, want_len) == 0)
            X509_STORE_add_cert(store, x); // adding one twice does nothing
        X509_free(x);
    }
}

static int verify_chain(X509_STORE_CTX* c, void*)
{
    X509_STORE* store = X509_STORE_CTX_get0_store(c);
    need_root(store, X509_STORE_CTX_get0_cert(c));
    STACK_OF(X509)* more = X509_STORE_CTX_get0_untrusted(c);
    for (size_t i = 0; more && i < sk_X509_num(more) && i < 10; ++i) need_root(store, sk_X509_value(more, i));
    ERR_clear_error();
    return X509_verify_cert(c);
}

bool tls_global_init(const char* extra)
{
    if (g_ctx) return true;
    g_bio = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "sock");
    if (!g_bio) return false;
    BIO_meth_set_write(g_bio, bio_write);
    BIO_meth_set_read(g_bio, bio_read);
    BIO_meth_set_ctrl(g_bio, bio_ctrl);
    g_ctx = SSL_CTX_new(TLS_client_method());
    if (!g_ctx) return false;
    SSL_CTX_set_min_proto_version(g_ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(g_ctx, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_mode(g_ctx, SSL_MODE_RELEASE_BUFFERS | SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    SSL_CTX_set_session_cache_mode(g_ctx, SSL_SESS_CACHE_OFF);
    X509_STORE* store = SSL_CTX_get_cert_store(g_ctx);
    SSL_CTX_set_cert_verify_callback(g_ctx, verify_chain, nullptr);
    if (extra) {
        BIO* b = BIO_new_mem_buf(extra, -1);
        while (X509* x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr)) {
            X509_STORE_add_cert(store, x);
            X509_free(x);
        }
        BIO_free(b);
    }
    ERR_clear_error();
    return true;
}

void tls_global_exit()
{
    if (g_ctx) SSL_CTX_free(g_ctx);
    if (g_bio) BIO_meth_free(g_bio);
    g_ctx = nullptr;
    g_bio = nullptr;
}

int TlsConn::wait(bool rd, u32 ms)
{
    pollfd p{fd_, short(rd ? POLLIN : POLLOUT), 0};
    int r = ::poll(&p, 1, int(ms));
    if (r < 0) return errno == EINTR ? 0 : -1;
    return r > 0 ? 1 : 0;
}

bool TlsConn::connect(const std::string& host, u16 port, u32 timeout, const std::atomic<bool>* cancel)
{
    close();
    err_.clear();
    if (!g_ctx) { err_ = "TLS is not ready"; return false; }
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), to_str(port).c_str(), &hints, &res) != 0 || !res) {
        err_ = "No internet connection";
        return false;
    }
    const u64 end = now_ms() + timeout;
    for (addrinfo* a = res; a && fd_ < 0 && now_ms() < end; a = a->ai_next) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) break;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        fd_ = fd;
        bool ok = ::connect(fd, a->ai_addr, a->ai_addrlen) == 0;
        if (!ok && errno == EINPROGRESS) {
            const u64 step = now_ms() + 5000 < end ? now_ms() + 5000 : end;
            while (now_ms() < step && !(cancel && *cancel)) {
                int w = wait(false, 100);
                if (w < 0) break;
                if (w == 0) continue;
                int e = 0;
                socklen_t l = sizeof e;
                ok = getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) == 0 && e == 0;
                break;
            }
        }
        if (!ok) {
            ::close(fd);
            fd_ = -1;
        }
        if (cancel && *cancel) break;
    }
    freeaddrinfo(res);
    if (fd_ < 0) { err_ = "Could not reach Discord"; return false; }

    ssl_ = SSL_new(g_ctx);
    BIO* bio = ssl_ ? BIO_new(g_bio) : nullptr;
    if (!bio) { close(); err_ = "Out of memory"; return false; }
    BIO_set_data(bio, reinterpret_cast<void*>(intptr_t(fd_)));
    BIO_set_init(bio, 1);
    SSL_set_bio(ssl_, bio, bio);
    if (!SSL_set_tlsext_host_name(ssl_, host.c_str()) || !SSL_set1_host(ssl_, host.c_str())) {
        close();
        err_ = "Bad host name";
        return false;
    }
    while (now_ms() < end && !(cancel && *cancel)) {
        ERR_clear_error();
        int r = SSL_connect(ssl_);
        if (r == 1) {
            if (SSL_get_verify_result(ssl_) != X509_V_OK) break;
            return true;
        }
        int e = SSL_get_error(ssl_, r);
        if (e == SSL_ERROR_WANT_READ) { if (wait(true, 100) < 0) break; }
        else if (e == SSL_ERROR_WANT_WRITE) { if (wait(false, 100) < 0) break; }
        else break;
    }
    long v = SSL_get_verify_result(ssl_);
    if (v == X509_V_ERR_CERT_NOT_YET_VALID || v == X509_V_ERR_CERT_HAS_EXPIRED)
        err_ = "Security check failed: set the date and time in System Settings";
    else if (v != X509_V_OK && v != X509_V_ERR_INVALID_CALL) // that one means: cut off before there was a certificate
        err_ = "Security check failed: the server's certificate isn't trusted";
    else
        err_ = "Secure connection failed";
    logf("tls to %s failed, verify result %ld", host.c_str(), v);
    ERR_clear_error();
    std::string keep = err_;
    close();
    err_ = keep;
    return false;
}

int TlsConn::read(void* buf, size_t n, u32 timeout)
{
    if (!ssl_) return -1;
    const u64 end = now_ms() + timeout;
    for (;;) {
        ERR_clear_error();
        int r = SSL_read(ssl_, buf, int(n));
        if (r > 0) return r;
        int e = SSL_get_error(ssl_, r);
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) return -1;
        u64 t = now_ms();
        if (t >= end) return 0;
        int w = wait(e == SSL_ERROR_WANT_READ, u32(end - t));
        if (w < 0) return -1;
        if (w == 0) return 0;
    }
}

bool TlsConn::write(const void* buf, size_t n)
{
    if (!ssl_) return false;
    const char* p = static_cast<const char*>(buf);
    const u64 end = now_ms() + 15000 + n / 32;
    while (n > 0) {
        ERR_clear_error();
        int r = SSL_write(ssl_, p, int(n > 8192 ? 8192 : n));
        if (r > 0) { p += r; n -= size_t(r); continue; }
        int e = SSL_get_error(ssl_, r);
        if ((e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) || now_ms() > end) return false;
        if (wait(e == SSL_ERROR_WANT_READ, 200) < 0) return false;
    }
    return true;
}

void TlsConn::close()
{
    if (ssl_) SSL_free(ssl_);
    ssl_ = nullptr;
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

// ---- HTTP ----

int HttpClient::getc_(u32 ms)
{
    if (pos_ == len_) {
        int r = c_.read(buf_, sizeof buf_, ms);
        if (r <= 0) return r == 0 ? -2 : -1;
        pos_ = 0;
        len_ = size_t(r);
    }
    return u8(buf_[pos_++]);
}

bool HttpClient::read_line(std::string& line, u64 deadline, const std::atomic<bool>* cancel)
{
    line.clear();
    size_t seen = 0;
    for (;;) {
        if (cancel && *cancel) return false;
        u64 t = now_ms();
        if (t >= deadline) return false;
        int c = getc_(u32(deadline - t < 200 ? deadline - t : 200));
        if (c == -2) continue;
        if (c < 0) return false;
        if (c == '\n') {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        if (++seen > 32768) return false;
        if (line.size() < 4096) line += char(c); // the rest of a very long header is never needed
    }
}

bool HttpClient::try_once(const std::string& head, const std::string& bh, const void* blob, size_t bl,
                          const std::string& bt, const BodySink& sink, HttpResult& r, bool& got, const std::atomic<bool>* cancel)
{
    got = false;
    if (!c_.write(head.data(), head.size()) || !c_.write(bh.data(), bh.size()) ||
        (bl && !c_.write(blob, bl)) || !c_.write(bt.data(), bt.size()))
        return false;
    u64 deadline = now_ms() + 20000;
    std::string line;
    if (!read_line(line, deadline, cancel)) return false;
    got = true;
    if (line.compare(0, 7, "HTTP/1.") != 0 || line.size() < 12) return false;
    r.status = status_ = atoi(line.c_str() + 9);
    bool chunked = false, keep = true, have_len = false;
    u64 length = 0;
    int headers = 0;
    std::string remaining;
    double reset = 0;
    for (;;) {
        if (!read_line(line, deadline, cancel) || ++headers > 100) return false;
        if (line.empty()) break;
        size_t c = line.find(':');
        if (c == std::string::npos) continue;
        size_t v = c + 1;
        while (v < line.size() && line[v] == ' ') ++v;
        const char* k = line.c_str();
        const char* val = line.c_str() + v;
        auto is = [&](const char* name) { return strlen(name) == c && strncasecmp(k, name, c) == 0; };
        if (is("content-length")) { length = strtoull(val, nullptr, 10); have_len = true; }
        else if (is("transfer-encoding")) chunked = strcasecmp(val, "chunked") == 0;
        else if (is("connection")) keep = strcasecmp(val, "close") != 0;
        else if (is("x-ratelimit-remaining")) remaining = val;
        else if (is("x-ratelimit-reset-after")) reset = atof(val);
        else if (is("location") && line.size() < 4096) r.location = val;
        else if (is("retry-after")) r.retry_after = atof(val);
    }
    if (remaining == "0") r.reset_after = reset;

    auto body = [&](u64 n) {
        while (n > 0) {
            if (abort_ || (cancel && *cancel) || now_ms() > deadline) return false;
            if (pos_ == len_) {
                int g = c_.read(buf_, sizeof buf_, 200);
                if (g < 0) return false;
                if (g == 0) continue;
                pos_ = 0;
                len_ = size_t(g);
                if (slow_) deadline = now_ms() + 20000;
            }
            size_t take = len_ - pos_;
            if (take > n) take = size_t(n);
            if (sink) sink(buf_ + pos_, take);
            pos_ += take;
            n -= take;
        }
        return true;
    };

    if (r.status == 204 || r.status == 304) {}
    else if (chunked) {
        for (;;) {
            if (!read_line(line, deadline, cancel) || line.empty()) return false;
            char* endp;
            u64 n = strtoull(line.c_str(), &endp, 16);
            if (endp == line.c_str() || n > (64ull << 20)) return false;
            if (n == 0) break;
            if (!body(n) || !read_line(line, deadline, cancel) || !line.empty()) return false;
        }
        do {
            if (!read_line(line, deadline, cancel)) return false;
        } while (!line.empty());
    }
    else if (have_len) {
        if (length > (64ull << 20) || !body(length)) return false;
    }
    else keep = false;
    if (!keep) c_.close();
    last_use_ = now_ms();
    return true;
}

HttpResult HttpClient::request(const char* method, const std::string& path, const std::string& auth, const char* ct,
                               const std::string& bh, const void* blob, size_t bl, const std::string& bt,
                               const BodySink& sink, const std::atomic<bool>* cancel)
{
    std::string head = std::string(method) + " " + path + " HTTP/1.1\r\nHost: " + host_ +
                       "\r\nUser-Agent: " + agent_ + "\r\nAccept: */*\r\n"
                       "Accept-Encoding: identity\r\n";
    if (!auth.empty()) head += "Authorization: " + auth + "\r\n";
    size_t total = bh.size() + bl + bt.size();
    if (ct) head += std::string("Content-Type: ") + ct + "\r\n";
    if (total || strcmp(method, "GET") != 0) head += "Content-Length: " + to_str(total) + "\r\n";
    head += "\r\n";

    err_.clear();
    abort_ = false;
    HttpResult r;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool reused = c_.open() && now_ms() - last_use_ < 45000;
        if (!reused) {
            pos_ = len_ = 0;
            if (!c_.connect(host_, port_, 12000, cancel)) {
                err_ = c_.error();
                return HttpResult{};
            }
        }
        bool got = false;
        r = HttpResult{};
        if (try_once(head, bh, blob, bl, bt, sink, r, got, cancel)) return r;
        c_.close();
        err_ = "Discord did not answer";
        // Only a stale kept-open connection is worth a second try.
        if (!reused || got) break;
    }
    r.status = 0;
    return r;
}

// ---- WebSocket ----

bool split_url(const std::string& url, std::string& host, u16& port, std::string& path)
{
    size_t s = url.find("://");
    s = s == std::string::npos ? 0 : s + 3;
    size_t slash = url.find('/', s);
    std::string hp = url.substr(s, slash == std::string::npos ? std::string::npos : slash - s);
    path = slash == std::string::npos ? "/" : url.substr(slash);
    size_t colon = hp.rfind(':');
    port = 443;
    if (colon != std::string::npos) {
        u64 p = parse_u64(hp.c_str() + colon + 1, hp.size() - colon - 1);
        if (p == 0 || p > 65535) return false;
        port = u16(p);
        hp.resize(colon);
    }
    if (hp.empty() || hp.size() > 253) return false;
    for (char c : hp)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    for (char c : path)
        if (u8(c) <= 0x20 || u8(c) >= 0x7F) return false;
    host = hp;
    return true;
}

bool WebSocket::connect(const std::string& host, u16 port, const std::string& path, const std::atomic<bool>* cancel)
{
    close_code_ = 0;
    hdr_len_ = 0;
    in_payload_ = msg_open_ = false;
    ctl_len_ = 0;
    if (!c_.connect(host, port, 12000, cancel)) { err_ = c_.error(); return false; }
    u8 key[16];
    RAND_bytes(key, sizeof key);
    char k64[32];
    size_t kn = EVP_EncodeBlock(reinterpret_cast<u8*>(k64), key, sizeof key);
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                      "Sec-WebSocket-Key: " + std::string(k64, kn) + "\r\nUser-Agent: DiscordBot (discordnx, " DNX_VERSION ")\r\n\r\n";
    err_ = "Discord refused the connection";
    if (!c_.write(req.data(), req.size())) { c_.close(); return false; }
    std::string acc = std::string(k64, kn) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    u8 dig[20];
    SHA1(reinterpret_cast<const u8*>(acc.data()), acc.size(), dig);
    char want[32];
    size_t wn = EVP_EncodeBlock(reinterpret_cast<u8*>(want), dig, sizeof dig);

    // Read byte by byte so that nothing after the headers is swallowed.
    std::string h;
    const u64 end = now_ms() + 10000;
    while (h.size() < 8192 && now_ms() < end && !(cancel && *cancel)) {
        char c;
        int r = c_.read(&c, 1, 200);
        if (r < 0) break;
        if (r == 0) continue;
        h += c;
        if (h.size() >= 4 && h.compare(h.size() - 4, 4, "\r\n\r\n") == 0) {
            bool ok = h.compare(0, 12, "HTTP/1.1 101") == 0, key_ok = false;
            size_t p = 0;
            while ((p = h.find("\r\n", p)) != std::string::npos) {
                p += 2;
                static const char name[] = "sec-websocket-accept:";
                if (strncasecmp(h.c_str() + p, name, sizeof name - 1) == 0) {
                    size_t v = p + sizeof name - 1;
                    while (h[v] == ' ') ++v;
                    key_ok = h.compare(v, wn, want, wn) == 0 && h[v + wn] == '\r';
                }
            }
            if (ok && key_ok) { err_.clear(); return true; }
            break;
        }
    }
    c_.close();
    return false;
}

bool WebSocket::send_frame(u8 op, const void* p, size_t n)
{
    if (!c_.open()) return false;
    std::string f;
    f.reserve(n + 14);
    f += char(0x80 | op);
    if (n < 126) f += char(0x80 | n);
    else if (n < 65536) { f += char(0x80 | 126); f += char(n >> 8); f += char(n); }
    else return false; // nothing this client sends is that large
    u8 mask[4];
    RAND_bytes(mask, 4);
    f.append(reinterpret_cast<char*>(mask), 4);
    const u8* s = static_cast<const u8*>(p);
    for (size_t i = 0; i < n; ++i) f += char(s[i] ^ mask[i & 3]);
    if (c_.write(f.data(), f.size())) return true;
    c_.close();
    return false;
}

bool WebSocket::send(bool text, const void* p, size_t n) { return send_frame(text ? 1 : 2, p, n); }

void WebSocket::close(u16 code)
{
    if (c_.open()) {
        u8 b[2];
        wr16be(b, code);
        send_frame(8, b, 2);
    }
    c_.close();
}

bool WebSocket::consume(const u8* p, size_t n, const DataFn& fn)
{
    while (n > 0) {
        if (!in_payload_) {
            hdr_[hdr_len_++] = *p++;
            --n;
            if (hdr_len_ < 2) continue;
            if (hdr_[1] & 0x80) return false; // servers must not mask
            size_t l7 = hdr_[1] & 0x7F, need = 2 + (l7 == 126 ? 2 : l7 == 127 ? 8 : 0);
            if (hdr_len_ < need) continue;
            left_ = l7;
            if (l7 == 126) left_ = rd16be(hdr_ + 2);
            else if (l7 == 127) left_ = u64(rd32be(hdr_ + 2)) << 32 | rd32be(hdr_ + 6);
            if (left_ > (64ull << 20) || (hdr_[0] & 0x70)) return false;
            fin_ = hdr_[0] & 0x80;
            op_ = hdr_[0] & 0x0F;
            hdr_len_ = 0;
            if (op_ >= 8) {
                if (!fin_ || left_ > 125) return false;
                ctl_len_ = 0;
            }
            else if (op_ == 0) { if (!msg_open_) return false; }
            else if (op_ <= 2) {
                if (msg_open_) return false;
                msg_open_ = true;
                msg_text_ = op_ == 1;
                first_ = true;
            }
            else return false;
            in_payload_ = true;
            if (left_ > 0) continue;
        }
        size_t take = left_ < n ? size_t(left_) : n;
        left_ -= take;
        if (op_ >= 8) {
            memcpy(ctl_ + ctl_len_, p, take);
            ctl_len_ += take;
        }
        else {
            bool last = fin_ && left_ == 0;
            if (take || last) {
                fn(msg_text_, first_, last, reinterpret_cast<const char*>(p), take);
                first_ = false;
            }
            if (last) msg_open_ = false;
        }
        p += take;
        n -= take;
        if (left_ == 0) {
            in_payload_ = false;
            if (op_ == 9) send_frame(10, ctl_, ctl_len_);
            if (op_ == 8) {
                close_code_ = ctl_len_ >= 2 ? rd16be(ctl_) : 1005;
                return false;
            }
        }
    }
    return true;
}

bool WebSocket::poll(u32 timeout, const DataFn& fn)
{
    char buf[2048];
    for (int i = 0; i < 64; ++i) {
        int r = c_.read(buf, sizeof buf, i == 0 ? timeout : 0);
        if (r == 0) return c_.open();
        if (r < 0 || !consume(reinterpret_cast<u8*>(buf), size_t(r), fn)) {
            c_.close();
            return false;
        }
    }
    return true;
}

} // namespace dnx
