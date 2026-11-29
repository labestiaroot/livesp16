#include "platform/shared/system/DesktopTuning.h"

#include "base/os/Memory.h"
#include "base/os/Thread.h"
#include "platform/shared/Settings.h"

#include <algorithm>

namespace platform::shared
{
base::threads::ThreadMap DesktopTuning::threadMap() const { return base::threads::desktopThreadMap(); }

hal::TuningReport DesktopTuning::apply(base::threads::ThreadMap& map)
{
    hal::TuningReport r;
    const bool wantRealtime = settingBool(settings_, "realtime", true);
    const int limit = wantRealtime ? std::min(base::os::realtimePriorityLimit(), 98) : 0;
    map.fitToLimit(limit);
    r.realtimeGranted = limit > 0;
    r.realtimeLimit = limit;
    const char* how = base::os::realtimeByOwnRights() ? "" : " (granted per thread by the system's broker, rtkit)";
    r.text += wantRealtime ? (limit > 0 ? "real-time priorities up to " + std::to_string(limit) + how + "\n"
                                        : "no real-time rights (RLIMIT_RTPRIO 0, no rtkit): every thread runs normal\n")
                           : "real-time off (setting)\n";
    if (const auto custom = setting(settings_, "thread_map"); ! custom.empty())
    {
        std::string note;
        map.apply(custom, note);
        r.text += "thread_map: " + (note.empty() ? std::string("applied") : note) + "\n";
    }
    if (settingBool(settings_, "lock_memory", false))
        r.text += base::os::lockAllMemory() ? "memory locked\n" : "memory lock refused (RLIMIT_MEMLOCK)\n";
    return r;
}
} // namespace platform::shared
