// Streaming JSON reader. It never holds a whole document, so a server list of several megabytes
// costs the same memory as a short message.
#pragma once
#include "util.h"
#include <functional>

namespace dnx {

enum class JType : u8 { Str, Num, True, False, Null, ObjBegin, ObjEnd, ArrBegin, ArrEnd };

class JsonReader {
public:
    static constexpr int kMaxDepth = 32;
    static constexpr size_t kMaxStr = 8192;

    // Called for each value. val is only valid during the call.
    using Handler = std::function<void(JsonReader&, JType, const std::string& val)>;

    explicit JsonReader(Handler h) : h_(std::move(h)) { reset(); }
    void reset();
    // Returns false once the input is not valid JSON; later input is ignored.
    bool feed(const char* p, size_t n);
    bool done() const { return st_ == St::Done; }
    bool failed() const { return st_ == St::Fail; }

    // Path of the current value: "d.guilds.#.id", where # stands for any array index.
    bool at(const char* pattern) const;
    // Same, with a leading part given separately: at("d", "author.id").
    bool at(const char* base, const char* pattern) const;
    // True when the current path starts with the pattern.
    bool under(const char* pattern) const;
    int depth() const { return depth_; }

private:
    enum class St : u8 { Value, FirstKeyOrEnd, Key, Colon, CommaOrEnd, FirstValueOrEnd, InStr, InEsc, InHex, InLit, Done, Fail };
    struct Frame { bool obj; char key[28]; };
    bool step(char c);
    void emit(JType t);
    void after_value();
    bool finish_literal();
    int match(const char* pattern, int from = 0) const;

    Handler h_;
    std::string buf_;
    Frame fr_[kMaxDepth];
    int depth_ = 0;
    St st_ = St::Value;
    bool str_is_key_ = false;
    int hex_n_ = 0;
    u32 hex_ = 0, hi_ = 0;
};

// Runs the handler over a complete document.
bool json_parse(const char* p, size_t n, const JsonReader::Handler& h);

} // namespace dnx
