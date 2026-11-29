// The only way the program creates a long-lived thread (plan §7.2): the role's scheduling (from the ThreadMap),
// its name, stack prefaulting for real-time roles and denormal flushing for DSP roles are applied on the new thread
// before `body` runs. The returned Thread joins on destruction.
#pragma once

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"

#include <functional>
#include <string>

namespace base::threads
{
// `name` defaults to the role name; it is truncated to 15 characters by the OS.
Result<os::Thread> spawn(const ThreadMap& map, Role role, std::function<void()> body, std::string name = {},
                         std::function<void(const os::Applied&)> onApplied = {});

// Applies a role to the calling thread (threads created by others, e.g. a JACK process callback thread).
os::Applied adopt(const ThreadMap& map, Role role, const char* name = nullptr) noexcept;

os::ThreadSpec specFor(const ThreadMap& map, Role role, std::string name);
} // namespace base::threads
