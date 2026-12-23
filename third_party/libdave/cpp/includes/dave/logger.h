#pragma once

#include <string>
#include <type_traits>

#include <dave/dave_interfaces.h>

#if !defined(DISCORD_LOG)
#define DISCORD_LOG_FILE_LINE(sev, file, line) ::discord::dave::LogStreamer(sev, file, line)
#define DISCORD_LOG(sev) (::discord::dave::sev < ::discord::dave::LS_WARNING) ? (void)0 : \
    ::discord::dave::LogVoid() & DISCORD_LOG_FILE_LINE(::discord::dave::sev, __FILE__, __LINE__)
#endif
namespace discord {
namespace dave {

using LogSink = void (*)(LoggingSeverity severity,
                         const char* file,
                         int line,
                         const std::string& message);
void SetLogSink(LogSink sink);

// discordnx: messages are built without iostreams, and only from warnings up.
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
struct LogVoid { void operator&(const LogStreamer&) {} };

} // namespace dave
} // namespace discord
