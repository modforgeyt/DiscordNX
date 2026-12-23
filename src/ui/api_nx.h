// Reaches the background service over the console's own messaging. Used by the app and the overlay.
#pragma once
#include "ui.h"
#include <switch.h>
#undef BIT

namespace dnx {

class NxApi : public Api {
public:
    ~NxApi() override { disconnect(); }
    bool call(Cmd c, const void* in, size_t in_len, std::string& out, uint32_t& rc) override;
    bool start_service() override;

private:
    bool connect();
    void disconnect();
    TipcService srv_{};
    bool open_ = false;
    uint64_t next_try_ = 0;
};

uint64_t nx_ms();
// Local wall clock time of a message.
bool nx_local_time(uint32_t unix_time, int& hour, int& minute);

// Connects the log files page to the console, and notices when the last run didn't end normally.
void nx_logs_begin(Ui& ui, LogShare& logs, const char* who);
void nx_logs_end(LogShare& logs, const char* who);

} // namespace dnx
