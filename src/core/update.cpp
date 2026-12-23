#include "update.h"
#include "json.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <openssl/sha.h>

namespace dnx {

static constexpr u64 kMaxPackage = 16u << 20;
static constexpr u32 kMaxFile = 12u << 20;

bool parse_version(const std::string& s, int v[3])
{
    size_t i = !s.empty() && (s[0] == 'v' || s[0] == 'V') ? 1 : 0;
    for (int k = 0; k < 3; ++k) {
        size_t n = 0;
        v[k] = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9' && n < 4) { v[k] = v[k] * 10 + (s[i] - '0'); ++i, ++n; }
        if (!n) return false;
        if (k < 2 && (i >= s.size() || s[i++] != '.')) return false;
    }
    return i == s.size();
}

int compare_versions(const std::string& a, const std::string& b)
{
    int x[3], y[3];
    if (!parse_version(a, x) || !parse_version(b, y)) return 0;
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

static std::string net_reason(const HttpClient& h, const HttpResult& r)
{
    if (r.status == 403 || r.status == 429) return "GitHub asked us to wait. Try again later";
    if (r.status) return "GitHub had a problem (" + to_str(u64(r.status)) + ")";
    const std::string& e = h.error();
    return e.compare(0, 8, "Security") == 0 || e.compare(0, 2, "No") == 0 ? e : "GitHub didn't answer";
}

// File names as GitHub allows them. Nothing else may end up in an address.
static bool plain_name(const std::string& s)
{
    if (s.empty() || s.size() > 80 || s[0] == '.') return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    });
}

// The package is discordnx-1.0.2.zip. Phones and browsers change dots and dashes, so those don't count.
static bool is_package(const std::string& name, const std::string& version)
{
    auto flat = [](std::string s) {
        for (char& c : s) c = c == '.' || c == '-' ? '_' : c >= 'A' && c <= 'Z' ? char(c + 32) : c;
        return s;
    };
    return plain_name(name) && flat(name) == flat("discordnx-" + version + ".zip");
}

CheckResult check_release(const UpdateConfig& c, const std::string& mine, Release& out, std::string& why, const std::atomic<bool>* cancel)
{
    struct Asset { std::string name, digest, state; u64 size = 0; };
    std::vector<Asset> assets;
    std::string tag;
    bool skip = false;
    JsonReader rd([&](JsonReader& r, JType t, const std::string& v) {
        if (t == JType::ObjBegin && r.at("assets.#")) { if (assets.size() < 40) assets.emplace_back(); else skip = true; }
        else if (t == JType::Str && r.at("tag_name")) tag = v.substr(0, 40);
        else if (t == JType::True && (r.at("draft") || r.at("prerelease"))) skip = true;
        else if (!assets.empty()) {
            Asset& a = assets.back();
            if (t == JType::Str && r.at("assets.#.name")) a.name = v.substr(0, 100);
            else if (t == JType::Str && r.at("assets.#.digest")) a.digest = v.substr(0, 100);
            else if (t == JType::Str && r.at("assets.#.state")) a.state = v.substr(0, 20);
            else if (t == JType::Num && r.at("assets.#.size")) a.size = parse_u64(v.data(), v.size());
        }
    });
    HttpClient h;
    h.set_host(c.api_host, c.port);
    h.set_agent("discordnx/" DNX_VERSION);
    size_t total = 0;
    HttpResult r = h.request("GET", "/repos/" + c.repo + "/releases/latest", "", nullptr, "", nullptr, 0, "",
                             [&](const char* p, size_t n) { if ((total += n) > (4u << 20)) h.abort(); else rd.feed(p, n); }, cancel);
    if (r.status == 404) return CheckResult::Current; // nothing published yet
    if (r.status != 200) { why = net_reason(h, r); return CheckResult::Failed; }
    int v[3];
    if (!rd.done() || !parse_version(tag, v)) { why = "The newest release has no version number"; return CheckResult::Failed; }
    if (skip || compare_versions(tag, mine) <= 0) return CheckResult::Current;
    out = Release{};
    out.tag = tag;
    out.version = tag[0] == 'v' || tag[0] == 'V' ? tag.substr(1) : tag;
    why = "The new release has no update package yet";
    for (auto& a : assets) {
        if (!is_package(a.name, out.version) || a.state != "uploaded") continue;
        if (a.digest.size() != 71 || a.digest.compare(0, 7, "sha256:") != 0 ||
            a.digest.find_first_not_of("0123456789abcdef", 7) != std::string::npos || a.size < 1000 || a.size > kMaxPackage) {
            why = "The update package can't be checked";
            continue;
        }
        out.asset = a.name;
        out.sha = a.digest.substr(7);
        out.size = a.size;
        why.clear();
        return CheckResult::Newer;
    }
    return CheckResult::Failed;
}

static bool download(const UpdateConfig& c, const Release& rel, const std::string& to, std::string& why,
                     const std::function<void(int)>& progress, const std::atomic<bool>* cancel)
{
    std::string host = c.web_host, path = "/" + c.repo + "/releases/download/" + rel.tag + "/" + rel.asset;
    for (int hop = 0; hop < 4; ++hop) {
        HttpClient h;
        h.set_host(host, c.port);
        h.set_agent("discordnx/" DNX_VERSION);
        h.set_slow(true);
        FILE* f = fopen(to.c_str(), "wb");
        if (!f) { why = "Can't write to the SD card"; return false; }
        std::vector<char> buf;
        buf.reserve(0x8000);
        SHA256_CTX sha;
        SHA256_Init(&sha);
        u64 got = 0;
        bool disk = true;
        auto flush = [&] {
            if (!buf.empty() && fwrite(buf.data(), 1, buf.size(), f) != buf.size()) disk = false;
            buf.clear();
        };
        HttpResult r = h.request("GET", path, "", nullptr, "", nullptr, 0, "", [&](const char* p, size_t n) {
            if (h.status() != 200) return; // the short text that comes with a redirect
            if (got + n > rel.size) { got = rel.size + 1; h.abort(); return; }
            got += n;
            SHA256_Update(&sha, p, n);
            if (buf.size() + n > 0x8000) flush();
            buf.insert(buf.end(), p, p + n);
            if (!disk) h.abort();
            if (progress) progress(int(got * 100 / rel.size));
        }, cancel);
        flush();
        if (fclose(f) != 0) disk = false;
        if (!disk) { why = "The SD card is full or can't be written"; return false; }
        if (r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308) {
            u16 port = 0;
            if (r.location.compare(0, 8, "https://") != 0 || !split_url(r.location, host, port, path) || port != c.port ||
                (host != c.web_host && std::find(c.file_hosts.begin(), c.file_hosts.end(), host) == c.file_hosts.end())) {
                logf("update: download address refused");
                why = "The download was sent to an unknown address";
                return false;
            }
            continue;
        }
        u8 d[32];
        SHA256_Final(d, &sha);
        std::string hex;
        for (u8 x : d) { hex += "0123456789abcdef"[x >> 4]; hex += "0123456789abcdef"[x & 15]; }
        if (got > rel.size) { why = "The download isn't the published file"; return false; }
        if (r.status != 200) { why = r.status == 0 && got ? "The download was cut off" : net_reason(h, r); return false; }
        if (got != rel.size || hex != rel.sha) { why = "The download isn't the published file"; return false; }
        return true;
    }
    why = "The download was sent around in circles";
    return false;
}

// ---- package ----

static u16 le16(const u8* p) { return u16(p[0] | p[1] << 8); }
static u32 le32(const u8* p) { return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24; }

struct Closer { void operator()(FILE* f) const { fclose(f); } };
using File = std::unique_ptr<FILE, Closer>;

static bool read_at(FILE* f, long at, void* p, size_t n) { return fseek(f, at, SEEK_SET) == 0 && fread(p, 1, n, f) == n; }

// Finds the version written in an app or overlay file.
static std::string nro_version(const std::string& path)
{
    File f(fopen(path.c_str(), "rb"));
    u8 h[0x38];
    if (!f || !read_at(f.get(), 0, h, 0x20) || memcmp(h + 0x10, "NRO0", 4) != 0) return "";
    const u32 at = le32(h + 0x18);
    if (at > kMaxFile || !read_at(f.get(), long(at), h, 0x38) || memcmp(h, "ASET", 4) != 0) return "";
    const u32 off = le32(h + 0x18);
    char v[17] = {};
    if (off > kMaxFile || !read_at(f.get(), long(at + off + 0x3060), v, 16)) return "";
    return v;
}

bool unpack_release(const UpdateConfig& c, const std::string& zip, const std::string& version, SwapSet& set, std::string& why)
{
    why = "The update package is damaged";
    File f(fopen(zip.c_str(), "rb"));
    if (!f || fseek(f.get(), 0, SEEK_END) != 0) return false;
    const long len = ftell(f.get());
    if (len < 22 || u64(len) > kMaxPackage) return false;
    // The end record may be followed by a short comment.
    std::vector<u8> b(size_t(len < 1024 ? len : 1024));
    if (!read_at(f.get(), len - long(b.size()), b.data(), b.size())) return false;
    long e = long(b.size()) - 22;
    while (e >= 0 && memcmp(&b[size_t(e)], "PK\5\6", 4) != 0) --e;
    if (e < 0) return false;
    const u32 count = le16(&b[size_t(e) + 10]), dir_len = le32(&b[size_t(e) + 12]), dir_at = le32(&b[size_t(e) + 16]);
    if (count > 256 || dir_len > 0x8000 || u64(dir_at) + dir_len > u64(len)) return false;
    std::vector<u8> dir(dir_len);
    if (dir_len && !read_at(f.get(), long(dir_at), dir.data(), dir_len)) return false;

    bool seen[kSwapCount] = {};
    size_t p = 0;
    std::unique_ptr<u8[]> buf(new u8[0x4000]);
    for (u32 k = 0; k < count; ++k) {
        if (p + 46 > dir.size() || memcmp(&dir[p], "PK\1\2", 4) != 0) return false;
        const u8* d = &dir[p];
        const size_t name_len = le16(d + 28), next = 46 + name_len + le16(d + 30) + le16(d + 32);
        if (p + next > dir.size()) return false;
        const std::string name(reinterpret_cast<const char*>(d) + 46, name_len);
        p += next;
        // Only the three program files are ever taken out, each to its own fixed place.
        int i = 0;
        while (i < kSwapCount && name != kSwapItems[i].path + 1) ++i;
        if (i == kSwapCount) continue;
        const u32 size = le32(d + 24), at = le32(d + 42);
        if (seen[i]) return false;
        seen[i] = true;
        if (le16(d + 10) != 0 || le32(d + 20) != size) { why = "The update package was repacked. Copy it by hand"; return false; }
        u8 l[30];
        if (size < 64 || size > kMaxFile || !read_at(f.get(), long(at), l, 30) || memcmp(l, "PK\3\4", 4) != 0) return false;
        const u64 data = u64(at) + 30 + le16(l + 26) + le16(l + 28);
        if (data + size > u64(len) || fseek(f.get(), long(data), SEEK_SET) != 0) return false;
        if (i < 2 && !file_exists(c.root + kSwapItems[i].path)) continue; // not used by this person
        File o(fopen(swap_new(c.root, i).c_str(), "wb"));
        SHA256_CTX sha;
        SHA256_Init(&sha);
        bool ok = o != nullptr;
        for (u32 left = size; ok && left;) {
            const size_t n = left < 0x4000 ? left : 0x4000;
            if (fread(buf.get(), 1, n, f.get()) != n) return false;
            SHA256_Update(&sha, buf.get(), n);
            ok = fwrite(buf.get(), 1, n, o.get()) == n;
            left -= u32(n);
        }
        if (o && fclose(o.release()) != 0) ok = false;
        if (!ok) { why = "The SD card is full or can't be written"; return false; }
        u8 h[32];
        SHA256_Final(h, &sha);
        set.sha[i].clear();
        for (u8 x : h) { set.sha[i] += "0123456789abcdef"[x >> 4]; set.sha[i] += "0123456789abcdef"[x & 15]; }
        set.use[i] = true;
        if (i < 2) {
            if (nro_version(swap_new(c.root, i)) != version) { why = "The update package holds another version"; return false; }
        }
        else {
            File n(fopen(swap_new(c.root, i).c_str(), "rb"));
            char m[4];
            if (!n || !read_at(n.get(), 0, m, 4) || memcmp(m, "PFS0", 4) != 0) return false;
        }
    }
    for (bool s : seen)
        if (!s) { why = "The update package is incomplete"; return false; }
    why.clear();
    return true;
}

bool install_release(const UpdateConfig& c, const Release& r, std::string& why, const std::function<void(int)>& progress,
                     const std::atomic<bool>* cancel)
{
    swap_recover(c.root);
    const std::string zip = c.root + "/config/discordnx/update/package.zip";
    SwapSet s;
    bool ok = swap_prepare(c.root);
    if (!ok) why = "Can't write to the SD card";
    ok = ok && download(c, r, zip, why, progress, cancel) && unpack_release(c, zip, r.version, s, why);
    if (ok) {
        ok = swap_commit(c.root, s);
        if (!ok) why = "Couldn't replace the files, so the old version stays";
    }
    else swap_prepare(c.root); // leaves nothing half done behind
    logf("update to %s: %s", r.version.c_str(), ok ? "installed" : why.c_str());
    return ok;
}

} // namespace dnx
