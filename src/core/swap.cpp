#include "swap.h"
#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <openssl/sha.h>
#endif

namespace dnx {

#ifndef __SWITCH__
bool (*swap_test_hook)();
#define STEP() do { if (swap_test_hook && !swap_test_hook()) return false; } while (0)
#else
#define STEP() do {} while (0)
#endif

const SwapItem kSwapItems[kSwapCount] = {
    {"/switch/discordnx/discordnx.nro"},
    {"/switch/.overlays/discordnx.ovl"},
    {"/atmosphere/contents/4200000000D15C0D/exefs.nsp"},
};

// The work folder holds N.new (to install), N.old (what was there) and two markers:
//   go    all new files are complete and checked; carry on until every one is in place
//   undo  something went wrong; put the old files back
static std::string work(const std::string& root, const std::string& name) { return root + "/config/discordnx/update/" + name; }
static std::string old_of(const std::string& root, int i) { return work(root, std::to_string(i) + ".old"); }
std::string swap_new(const std::string& root, int i) { return work(root, std::to_string(i) + ".new"); }

bool file_exists(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

std::string file_sha256(const std::string& path)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return "";
    constexpr size_t kBuf = 0x4000;
    std::unique_ptr<u8[]> b(new u8[kBuf]);
    u8 d[32];
#ifdef __SWITCH__
    Sha256Context c;
    sha256ContextCreate(&c);
    while (size_t n = fread(b.get(), 1, kBuf, f)) sha256ContextUpdate(&c, b.get(), n);
#else
    SHA256_CTX c;
    SHA256_Init(&c);
    while (size_t n = fread(b.get(), 1, kBuf, f)) SHA256_Update(&c, b.get(), n);
#endif
    const bool bad = ferror(f) != 0;
    fclose(f);
    if (bad) return "";
#ifdef __SWITCH__
    sha256ContextGetHash(&c, d);
#else
    SHA256_Final(d, &c);
#endif
    std::string s;
    for (u8 x : d) { s += "0123456789abcdef"[x >> 4]; s += "0123456789abcdef"[x & 15]; }
    return s;
}

static bool drop(const std::string& p)
{
    if (!file_exists(p)) return true;
    STEP();
    return ::remove(p.c_str()) == 0;
}

static bool move(const std::string& a, const std::string& b)
{
    STEP();
    if (file_exists(b)) return false;
    return ::rename(a.c_str(), b.c_str()) == 0; // on the console this fails when b exists
}

static bool mark(const std::string& p, const std::string& text)
{
    STEP();
    FILE* f = fopen(p.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    return (fclose(f) == 0) && ok;
}

bool swap_prepare(const std::string& root)
{
    ::mkdir((root + "/config").c_str(), 0777);
    ::mkdir((root + "/config/discordnx").c_str(), 0777);
    ::mkdir((root + "/config/discordnx/update").c_str(), 0777);
    if (file_exists(work(root, "go")) || file_exists(work(root, "undo"))) return false; // recover first
    bool ok = drop(work(root, "package.zip"));
    for (int i = 0; i < kSwapCount; ++i) ok = drop(swap_new(root, i)) && drop(old_of(root, i)) && ok;
    return ok;
}

static void tidy(const std::string& root)
{
    drop(work(root, "package.zip"));
    for (int i = 0; i < kSwapCount; ++i) { drop(swap_new(root, i)); drop(old_of(root, i)); }
}

static bool undo(const std::string& root)
{
    if (!file_exists(work(root, "undo")) && !mark(work(root, "undo"), "1")) return false;
    for (int i = 0; i < kSwapCount; ++i) {
        const std::string t = root + kSwapItems[i].path, o = old_of(root, i);
        if (file_exists(o) && (!drop(t) || !move(o, t))) return false; // the marker stays, so the next start tries again
    }
    if (!drop(work(root, "go"))) return false;
    tidy(root);
    return drop(work(root, "undo"));
}

static bool forward(const std::string& root, const SwapSet& s)
{
    for (int i = 0; i < kSwapCount; ++i) {
        if (!s.use[i]) continue;
        const std::string t = root + kSwapItems[i].path, n = swap_new(root, i), o = old_of(root, i);
        if (file_exists(n)) {
            if (file_sha256(n) != s.sha[i]) return false;
            // With an old copy already set aside, whatever stands at the target isn't it.
            if (file_exists(t) && !(file_exists(o) ? drop(t) : move(t, o))) return false;
            if (!move(n, t)) return false;
        }
        else if (file_sha256(t) != s.sha[i]) return false;
    }
    return true;
}

static bool finish(const std::string& root, const SwapSet& s)
{
    if (!forward(root, s) || !drop(work(root, "go"))) {
        undo(root);
        return false;
    }
    tidy(root);
    return true;
}

bool swap_commit(const std::string& root, const SwapSet& s)
{
    std::string text;
    for (int i = 0; i < kSwapCount; ++i) text += (s.use[i] ? s.sha[i] : std::string(64, '-')) + "\n";
    if (!mark(work(root, "go"), text)) {
        undo(root);
        return false;
    }
    return finish(root, s);
}

bool swap_recover(const std::string& root)
{
    if (file_exists(work(root, "undo"))) {
        undo(root);
        return true;
    }
    FILE* f = fopen(work(root, "go").c_str(), "rb");
    if (!f) return false;
    char b[65 * kSwapCount + 1];
    const size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    SwapSet s;
    bool ok = n == 65 * kSwapCount;
    for (int i = 0; ok && i < kSwapCount; ++i) {
        s.sha[i].assign(b + 65 * i, 64);
        s.use[i] = s.sha[i] != std::string(64, '-');
        ok = b[65 * i + 64] == '\n' && (!s.use[i] || s.sha[i].find_first_not_of("0123456789abcdef") == std::string::npos);
    }
    if (ok) finish(root, s);
    else undo(root);
    return true;
}

} // namespace dnx
