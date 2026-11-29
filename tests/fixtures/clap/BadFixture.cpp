// Test plug-in binaries that misbehave while the scanner's probe loads them: FIXTURE_CRASH aborts in
// clap_entry.init, FIXTURE_HANG never returns from it. Never loaded in the test process itself.
#include <clap/clap.h>

#include <chrono>
#include <cstdlib>
#include <thread>

namespace
{
bool init(const char*)
{
#if defined(FIXTURE_CRASH)
    std::abort();
#else
    for (;;)
        std::this_thread::sleep_for(std::chrono::seconds(1));
#endif
}
void deinit() {}
const void* getFactory(const char*) { return nullptr; }
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {CLAP_VERSION, init, deinit, getFactory};
