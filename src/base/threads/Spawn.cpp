#include "base/threads/Spawn.h"

#include "base/os/Fpu.h"

namespace base::threads
{
os::ThreadSpec specFor(const ThreadMap& map, Role role, std::string name)
{
    const RoleSpec& r = map[role];
    os::ThreadSpec s;
    s.name = name.empty() ? std::string(roleName(role)) : std::move(name);
    s.stackBytes = r.stackBytes;
    s.sched = r.realtime ? os::SchedClass::Realtime : os::SchedClass::Normal;
    s.priority = r.priority;
    s.cores = r.cores;
    s.prefaultStack = r.realtime;
    return s;
}

Result<os::Thread> spawn(const ThreadMap& map, Role role, std::function<void()> body, std::string name,
                         std::function<void(const os::Applied&)> onApplied)
{
    auto wrapped = [role, body = std::move(body)]() {
        if (runsDsp(role))
            os::setDenormalsFlushToZero(true);
        body();
    };
    return os::Thread::start(specFor(map, role, std::move(name)), std::move(wrapped), std::move(onApplied));
}

os::Applied adopt(const ThreadMap& map, Role role, const char* name) noexcept
{
    os::ThreadSpec s;
    const RoleSpec& r = map[role];
    if (name != nullptr)
        os::setCurrentThreadName(name);
    s.sched = r.realtime ? os::SchedClass::Realtime : os::SchedClass::Normal;
    s.priority = r.priority;
    s.cores = r.cores;
    if (runsDsp(role))
        os::setDenormalsFlushToZero(true);
    return os::applyToCurrentThread(s);
}
} // namespace base::threads
