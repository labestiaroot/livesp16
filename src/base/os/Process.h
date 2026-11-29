// Child processes (the CLAP probe process, helper scripts) and facts about our own process.
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace base::os
{
class Child
{
public:
    Child() noexcept = default;
    ~Child(); // kills and reaps a child still running
    Child(const Child&) = delete;
    Child& operator= (const Child&) = delete;
    Child(Child&& o) noexcept;
    Child& operator= (Child&& o) noexcept;

    // Starts `exe` with `args` (args[0] is not the program name: it is added). stdout/stderr go to `outputPath`
    // when given (truncated), else are inherited.
    static Result<Child> spawn(const std::string& exe, const std::vector<std::string>& args,
                               const std::string& outputPath = {});

    // Waits up to timeoutNs (< 0 = no limit). The exit status, or nullopt when still running at the timeout.
    // A child killed by a signal reports 128 + signal.
    std::optional<int> wait(std::int64_t timeoutNs = -1) noexcept;
    void kill() noexcept;
    std::int64_t pid() const noexcept { return pid_; }

private:
    std::int64_t pid_ = -1;
    bool reaped_ = false;
};

std::string executablePath(); // absolute path of the running program
std::int64_t processId() noexcept;
std::optional<std::string> environment(const char* name);
// Every environment variable whose name starts with `prefix`, as (name, value) pairs in the environment's order.
std::vector<std::pair<std::string, std::string>> environmentWithPrefix(std::string_view prefix);

// The process's standard input as a pollable handle, whether it is an interactive terminal, and one line read from it
// (without the newline; nullopt at end of input). readStandardInputLine blocks: poll the handle first.
int standardInputHandle() noexcept;
bool standardInputIsTerminal() noexcept;
std::optional<std::string> readStandardInputLine();
} // namespace base::os
