#include <dave/logger.h>

#include <atomic>
#include <cstring>

namespace discord {
namespace dave {

std::atomic<LogSink> gLogSink = nullptr;

void SetLogSink(LogSink sink)
{
    gLogSink = sink;
}

LogStreamer::LogStreamer(LoggingSeverity severity, const char* file, int line)
  : severity_(severity)
  , file_(file)
  , line_(line)
{
}

LogStreamer::~LogStreamer()
{
    std::string logLine = std::move(text_);
    if (logLine.empty()) {
        return;
    }

    auto sink = gLogSink.load();
    if (sink) {
        sink(severity_, file_, line_, logLine);
        return;
    }

    // discordnx: without a sink nothing is printed.
}

} // namespace dave
} // namespace discord
