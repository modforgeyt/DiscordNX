// Puts downloaded files in place of the installed ones so that all of them change or none does,
// also when the console is switched off halfway.
#pragma once
#include "util.h"

namespace dnx {

struct SwapItem { const char* path; }; // from the root of the SD card
static constexpr int kSwapCount = 3;
extern const SwapItem kSwapItems[kSwapCount];

struct SwapSet {
    bool use[kSwapCount] = {};             // an app or overlay the person removed stays removed
    std::string sha[kSwapCount];           // lower case hex of the new file
};

// Where the new copy of a file is written before the swap.
std::string swap_new(const std::string& root, int i);
bool file_exists(const std::string& path);
// Lower case hex, "" when the file can't be read.
std::string file_sha256(const std::string& path);

// Empties the work folder. Call before writing new copies.
bool swap_prepare(const std::string& root);
// True when every file is in place. False means that the old files are in use again.
bool swap_commit(const std::string& root, const SwapSet& s);
// Finishes or undoes a swap that was cut off. Returns true when it had to do something.
bool swap_recover(const std::string& root);

#ifndef __SWITCH__
extern bool (*swap_test_hook)();           // called before each change of a file; false makes it fail
#endif

} // namespace dnx
