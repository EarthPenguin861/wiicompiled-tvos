// Profile-guided optimization, collection side (docs/building-tvos.md, "Profile-guided optimization").
//
// A build configured with MKW_TVOS_PGO=generate compiles the game code with -fprofile-instr-generate
// and defines MKW_PGO_GENERATE. Such a build never exits normally on the Apple TV (the system kills
// it), so the profile runtime's write at exit never happens. MKW_PGO_WINDOW=<start>:<end> (seconds
// after launch) clears the counters at <start>, once loading is over, and writes them at <end> to
// Logs/pgo-<pid>.profraw, so the profile covers the race alone.
//
// The game keeps running while the counters are cleared and copied, so a few increments in flight
// can land on either side of the window. Optimization only uses the counts as relative weights, and
// a handful out of billions changes none of them. __llvm_profile_dump writes once and stops the
// profile runtime from writing again at exit.

#include "platform/apple_target.h"

#if MKW_HOST_TVOS && defined(MKW_PGO_GENERATE)

#include "runtime_config.h"
#include "runtime_log.h"

#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

extern "C" {
int __llvm_profile_dump(void);
void __llvm_profile_set_filename(const char* name);
void __llvm_profile_reset_counters(void);
}

namespace {

// "<start>:<end>": plain decimal seconds, nothing else, start < end <= 3600.
bool ParseWindow(const char* text, unsigned& start, unsigned& end) {
    unsigned* field = &start;
    unsigned digits = 0;
    start = end = 0;
    for (const char* c = text;; ++c) {
        if (*c >= '0' && *c <= '9') {
            if (*field > 3600 || ++digits > 5) {
                return false;
            }
            *field = *field * 10 + static_cast<unsigned>(*c - '0');
        } else if (*c == ':' && field == &start && digits > 0) {
            field = &end;
            digits = 0;
        } else if (*c == '\0' && field == &end && digits > 0) {
            return start < end && end <= 3600;
        } else {
            return false;
        }
    }
}

struct PgoWindow {
    PgoWindow() {
        const char* value = std::getenv("MKW_PGO_WINDOW");
        unsigned start = 0;
        unsigned end = 0;
        if (value == nullptr || !ParseWindow(value, start, end)) {
            if (value != nullptr) {
                RT_LOGF("pgo", "ignoring MKW_PGO_WINDOW=%s (want <start>:<end> seconds, start < end <= 3600)\n", value);
            }
            return;
        }
        std::thread([start, end] {
            std::this_thread::sleep_for(std::chrono::seconds(start));
            __llvm_profile_reset_counters();
            RT_LOGF("pgo", "counters cleared at %u s\n", start);
            std::this_thread::sleep_for(std::chrono::seconds(end - start));
            const auto directory = RuntimeConfigFile::ApplicationDataDirectory() / "Logs";
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            static std::string path;
            path = (directory / ("pgo-" + std::to_string(getpid()) + ".profraw")).string();
            __llvm_profile_set_filename(path.c_str());
            const int result = __llvm_profile_dump();
            RT_LOGF("pgo", "profile written at %u s to %s (result %d)\n", end, path.c_str(), result);
        }).detach();
    }
};

const PgoWindow g_pgoWindow;

} // namespace

#endif
