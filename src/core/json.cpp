#include "json.h"
#include <cstring>

namespace dnx {

void JsonReader::reset()
{
    depth_ = 0;
    st_ = St::Value;
    buf_.clear();
    hi_ = 0;
}

bool JsonReader::feed(const char* p, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        // fast path for long strings
        if (st_ == St::InStr && hi_ == 0) {
            size_t j = i;
            while (j < n && p[j] != '"' && p[j] != '\\' && u8(p[j]) >= 0x20) ++j;
            if (j > i) {
                size_t room = buf_.size() < kMaxStr ? kMaxStr - buf_.size() : 0;
                buf_.append(p + i, j - i < room ? j - i : room);
                i = j;
                if (i == n) break;
            }
        }
        if (!step(p[i])) {
            st_ = St::Fail;
            return false;
        }
    }
    return st_ != St::Fail;
}

void JsonReader::emit(JType t)
{
    if (h_) h_(*this, t, buf_);
}

void JsonReader::after_value()
{
    st_ = depth_ == 0 ? St::Done : St::CommaOrEnd;
}

bool JsonReader::finish_literal()
{
    JType t;
    if (buf_ == "true") t = JType::True;
    else if (buf_ == "false") t = JType::False;
    else if (buf_ == "null") t = JType::Null;
    else {
        for (char c : buf_)
            if (!((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')) return false;
        t = JType::Num;
    }
    emit(t);
    after_value();
    return true;
}

bool JsonReader::step(char c)
{
    const bool ws = c == ' ' || c == '\n' || c == '\r' || c == '\t';
    switch (st_) {
    case St::Done: return ws;
    case St::Fail: return false;
    case St::FirstValueOrEnd:
        if (ws) return true;
        if (c == ']') {
            --depth_;
            buf_.clear();
            emit(JType::ArrEnd);
            after_value();
            return true;
        }
        st_ = St::Value;
        [[fallthrough]];
    case St::Value:
        if (ws) return true;
        buf_.clear();
        if (c == '{' || c == '[') {
            if (depth_ >= kMaxDepth) return false;
            emit(c == '{' ? JType::ObjBegin : JType::ArrBegin);
            fr_[depth_].obj = c == '{';
            fr_[depth_].key[0] = 0;
            ++depth_;
            st_ = c == '{' ? St::FirstKeyOrEnd : St::FirstValueOrEnd;
            return true;
        }
        if (c == '"') {
            str_is_key_ = false;
            st_ = St::InStr;
            return true;
        }
        if ((c >= '0' && c <= '9') || c == '-' || c == 't' || c == 'f' || c == 'n') {
            buf_ += c;
            st_ = St::InLit;
            return true;
        }
        return false;
    case St::InLit:
        if (c == ',' || c == ']' || c == '}' || ws) {
            if (!finish_literal()) return false;
            return step(c);
        }
        if (buf_.size() >= 40) return false;
        buf_ += c;
        return true;
    case St::FirstKeyOrEnd:
        if (ws) return true;
        if (c == '}') {
            --depth_;
            buf_.clear();
            emit(JType::ObjEnd);
            after_value();
            return true;
        }
        [[fallthrough]];
    case St::Key:
        if (ws) return true;
        if (c != '"') return false;
        buf_.clear();
        str_is_key_ = true;
        st_ = St::InStr;
        return true;
    case St::Colon:
        if (ws) return true;
        if (c != ':') return false;
        st_ = St::Value;
        return true;
    case St::CommaOrEnd: {
        if (ws) return true;
        Frame& f = fr_[depth_ - 1];
        if (c == ',') {
            st_ = f.obj ? St::Key : St::Value;
            return true;
        }
        if (c != (f.obj ? '}' : ']')) return false;
        const bool obj = f.obj;
        --depth_;
        buf_.clear();
        emit(obj ? JType::ObjEnd : JType::ArrEnd);
        after_value();
        return true;
    }
    case St::InStr:
        if (c == '\\') {
            st_ = St::InEsc;
            return true;
        }
        if (hi_) { // lone high surrogate
            if (buf_.size() < kMaxStr) append_utf8(buf_, 0xFFFD);
            hi_ = 0;
        }
        if (c == '"') {
            if (str_is_key_) {
                Frame& f = fr_[depth_ - 1];
                size_t n = buf_.size() < sizeof f.key - 1 ? buf_.size() : sizeof f.key - 1;
                memcpy(f.key, buf_.data(), n);
                f.key[n] = 0;
                st_ = St::Colon;
            }
            else {
                emit(JType::Str);
                after_value();
            }
            return true;
        }
        if (u8(c) < 0x20) return false;
        if (buf_.size() < kMaxStr) buf_ += c;
        return true;
    case St::InEsc: {
        if (c == 'u') {
            hex_ = 0;
            hex_n_ = 0;
            st_ = St::InHex;
            return true;
        }
        char o;
        switch (c) {
        case 'n': o = '\n'; break;
        case 't': o = '\t'; break;
        case 'r': o = '\r'; break;
        case 'b': o = '\b'; break;
        case 'f': o = '\f'; break;
        case '"': case '\\': case '/': o = c; break;
        default: return false;
        }
        if (hi_) {
            if (buf_.size() < kMaxStr) append_utf8(buf_, 0xFFFD);
            hi_ = 0;
        }
        if (buf_.size() < kMaxStr) buf_ += o;
        st_ = St::InStr;
        return true;
    }
    case St::InHex: {
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return false;
        hex_ = hex_ << 4 | u32(v);
        if (++hex_n_ < 4) return true;
        st_ = St::InStr;
        u32 cp = hex_;
        if (hi_ && cp >= 0xDC00 && cp < 0xE000) {
            cp = 0x10000 + ((hi_ - 0xD800) << 10) + (cp - 0xDC00);
            hi_ = 0;
        }
        else {
            if (hi_ && buf_.size() < kMaxStr) append_utf8(buf_, 0xFFFD);
            hi_ = 0;
            if (cp >= 0xD800 && cp < 0xDC00) {
                hi_ = cp;
                return true;
            }
        }
        if (buf_.size() < kMaxStr) append_utf8(buf_, cp);
        return true;
    }
    }
    return false;
}

int JsonReader::match(const char* p, int d) const
{
    while (*p) {
        const char* e = strchr(p, '.');
        size_t n = e ? size_t(e - p) : strlen(p);
        if (d >= depth_) return -1;
        const Frame& f = fr_[d];
        if (n == 1 && *p == '#') {
            if (f.obj) return -1;
        }
        else if (!f.obj || strncmp(f.key, p, n) != 0 || f.key[n] != 0) {
            return -1;
        }
        ++d;
        p += n;
        if (*p == '.') ++p;
    }
    return d;
}

bool JsonReader::at(const char* p) const { return match(p) == depth_; }
bool JsonReader::at(const char* base, const char* p) const
{
    int d = match(base);
    return d >= 0 && match(p, d) == depth_;
}
bool JsonReader::under(const char* p) const { return match(p) >= 0; }

bool json_parse(const char* p, size_t n, const JsonReader::Handler& h)
{
    JsonReader r(h);
    if (!r.feed(p, n)) return false;
    return r.done();
}

} // namespace dnx
