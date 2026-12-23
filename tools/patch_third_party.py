#!/usr/bin/env python3
"""Changes to third-party code: leaves out parts a call never uses (JSON web keys, UserInfo credentials,
stream-based logging). This saves about half a megabyte in the background service and gives other
call participants less code to attack. Encryption itself is untouched. Safe to run twice."""
import re, sys
T = sys.argv[1] if len(sys.argv) > 1 else "third_party"
def edit(path, f):
    s = open(f"{T}/{path}").read()
    if "discordnx" in s: return
    n = f(s)
    assert n != s, path
    open(f"{T}/{path}", "w").write(n)

def logger_h(s):
    a = s.index("class LogStreamer {"); b = s.index("};", a) + 2
    s = s[:a] + """// discordnx: messages are built without iostreams, and only from warnings up.
class LogStreamer {
public:
    LogStreamer(LoggingSeverity severity, const char* file, int line);
    ~LogStreamer();
    LogStreamer& operator<<(const char* s) { text_ += s; return *this; }
    LogStreamer& operator<<(const std::string& s) { text_ += s; return *this; }
    template <typename T>
    LogStreamer& operator<<(const T& value)
    {
        if constexpr (std::is_arithmetic_v<T>) text_ += std::to_string(value);
        else text_ += "?";
        return *this;
    }

private:
    LoggingSeverity severity_;
    const char* file_;
    int line_;
    std::string text_;
};
struct LogVoid { void operator&(const LogStreamer&) {} };""" + s[b:]
    s = s.replace("#include <sstream>", "#include <string>\n#include <type_traits>")
    return s.replace("#define DISCORD_LOG(sev) DISCORD_LOG_FILE_LINE(::discord::dave::sev, __FILE__, __LINE__)",
        "#define DISCORD_LOG(sev) (::discord::dave::sev < ::discord::dave::LS_WARNING) ? (void)0 : \\\n    ::discord::dave::LogVoid() & DISCORD_LOG_FILE_LINE(::discord::dave::sev, __FILE__, __LINE__)")
edit("libdave/cpp/includes/dave/logger.h", logger_h)
def logger_c(s):
    a = s.index("    switch (severity_) {"); b = s.index("}\n\n} // namespace dave", a)
    s = s[:a].replace("stream_.str()", "std::move(text_)").replace("#include <iostream>\n", "") + "    // discordnx: without a sink nothing is printed.\n" + s[b:]
    return s
edit("libdave/cpp/src/logger.cpp", logger_c)

def bytes_c(s):
    a = s.index("  std::stringstream hex("); b = s.index("}\n\nbytes\nfrom_hex", a)
    s = s[:a] + """  // discordnx: no iostreams
  static const char digits[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(data.size() * 2);
  for (const auto& byte : data) {
    hex += digits[byte >> 4];
    hex += digits[byte & 15];
  }
  return hex;
""" + s[b:]
    a = s.index("std::ostream&\noperator<<"); b = s.index("}\n", s.index('"..."', a)) + 2
    s = s[:a] + s[b:]
    return s.replace("#include <iostream>\n", "").replace("#include <sstream>\n", "").replace("#include <iomanip>\n", "")
edit("mlspp/lib/bytes/src/bytes.cpp", bytes_c)
edit("mlspp/lib/bytes/include/bytes/bytes.h", lambda s: s.replace("  friend std::ostream& operator<<(std::ostream& out, const bytes& data);\n", "  // discordnx: stream output left out\n"))
edit("mlspp/include/mls/common.h", lambda s: s.replace("#include <sstream>", "#include <stdexcept> // discordnx: was sstream\n#include <string>"))
edit("mlspp/src/treekem.cpp", lambda s: s.replace("#include <iostream>", "// discordnx: tree printing and iostream left out").replace("        dump();", "        // discordnx: no dump"))

edit("mlspp/include/mls/treekem.h", lambda s: s.replace("#define ENABLE_TREE_DUMP 1", "#define ENABLE_TREE_DUMP 0 // discordnx: off"))

def signature_c(s):
    s = s.replace("#include <nlohmann/json.hpp>\n", "// discordnx: JSON web keys left out\n").replace("using nlohmann::json;\n", "")
    no = '\n  {\n    throw std::runtime_error("JWK not supported");\n  }\n'
    for name in ("import_jwk_private", "import_jwk", "export_jwk", "export_jwk_private"):
        a = re.search(r" " + name + r"\(\s*const [\w:&]+ \w+\) const override", s)
        o = s.index("{", a.end()); e = s.index("\n  }\n", o) + 5
        head = re.sub(r"(const [\w:]+&) \w+\) const", r"\1) const", s[a.start():a.end()])
        s = s[:a.start()] + head + no + s[e:]
    a = s.index("  json validate_jwk_json("); b = s.index("};\n", s.index("    return jwk;\n", s.index("export_jwk_json(const Group::PublicKey& pk) const", a)))
    s = s[:a] + s[b:]
    a = s.index("static const Signature&\nsig_from_jwk"); b = s.rindex("} // namespace")
    return s[:a] + """Signature::PrivateJWK
Signature::parse_jwk_private(const std::string&)
{
  throw std::runtime_error("JWK not supported");
}

Signature::PublicJWK
Signature::parse_jwk(const std::string&)
{
  throw std::runtime_error("JWK not supported");
}

""" + s[b:]
edit("mlspp/lib/hpke/src/signature.cpp", signature_c)

def userinfo(s):
    return """// discordnx: calls only use basic credentials, so every other kind is refused here.
#include <hpke/userinfo_vc.h>
#include <namespace.h>
#include <stdexcept>

namespace MLS_NAMESPACE::hpke {

struct UserInfoVC::ParsedCredential
{};

[[noreturn]] static void
refuse()
{
  throw std::runtime_error("UserInfo credentials are not supported");
}

UserInfoClaims
UserInfoClaims::from_json(const std::string&)
{
  refuse();
}

UserInfoVC::UserInfoVC(std::string)
{
  refuse();
}

const Signature&
UserInfoVC::signature_algorithm() const
{
  refuse();
}

std::string
UserInfoVC::issuer() const
{
  refuse();
}

std::optional<std::string>
UserInfoVC::key_id() const
{
  refuse();
}

bool
UserInfoVC::valid_from(const Signature::PublicKey&) const
{
  return false;
}

const std::string&
UserInfoVC::raw_credential() const
{
  return raw;
}

const UserInfoClaims&
UserInfoVC::subject() const
{
  refuse();
}

std::chrono::system_clock::time_point
UserInfoVC::not_before() const
{
  refuse();
}

std::chrono::system_clock::time_point
UserInfoVC::not_after() const
{
  refuse();
}

const Signature::PublicJWK&
UserInfoVC::public_key() const
{
  refuse();
}

bool
operator==(const UserInfoVC& lhs, const UserInfoVC& rhs)
{
  return lhs.raw == rhs.raw;
}

} // namespace MLS_NAMESPACE::hpke
"""
edit("mlspp/lib/hpke/src/userinfo_vc.cpp", userinfo)
