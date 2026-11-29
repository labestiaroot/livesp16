#include "app/DevConsole.h"

#include "base/os/Poller.h"
#include "base/os/Process.h"
#include "base/threads/Spawn.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace app
{
DevConsole::DevConsole()
{
    add("help", "list the commands", [this](std::string_view) {
        std::string out;
        for (const auto& c : commands_)
            out += c.name + std::string(c.name.size() < 12 ? 12 - c.name.size() : 1, ' ') + c.help + "\n";
        return out;
    });
}

DevConsole::~DevConsole() { stop(); }

void DevConsole::add(std::string name, std::string help, Handler handler)
{
    commands_.push_back({std::move(name), std::move(help), std::move(handler)});
}

base::Result<void> DevConsole::start(const base::threads::ThreadMap& map)
{
    quit_.store(false, std::memory_order_relaxed);
    auto t = base::threads::spawn(map, base::threads::Role::Worker, [this] { readLoop(); }, "console");
    if (! t)
        return t.error();
    reader_ = std::move(t.value());
    return {};
}

void DevConsole::stop()
{
    quit_.store(true, std::memory_order_relaxed);
    reader_.join();
}

void DevConsole::readLoop() noexcept
{
    base::os::Poller poller;
    if (! poller.add(base::os::standardInputHandle(), base::os::kReadable, 0))
        return;
    std::array<base::os::PollReady, 1> ready {};
    while (! quit_.load(std::memory_order_relaxed))
    {
        if (poller.wait(ready, 100'000'000) <= 0)
            continue;
        auto text = base::os::readStandardInputLine();
        if (! text)
            return; // end of input
        Line line;
        const auto n = std::min(text->size(), line.text.size() - 1);
        std::memcpy(line.text.data(), text->data(), n);
        lines_.push(line);
    }
}

std::string DevConsole::run(std::string_view line)
{
    while (! line.empty() && (line.front() == ' ' || line.front() == '\t'))
        line.remove_prefix(1);
    while (! line.empty() && (line.back() == ' ' || line.back() == '\r'))
        line.remove_suffix(1);
    if (line.empty())
        return {};
    const auto space = line.find(' ');
    const auto name = line.substr(0, space);
    auto args = space == std::string_view::npos ? std::string_view {} : line.substr(space + 1);
    for (const auto& c : commands_)
        if (c.name == name)
            return c.handler(args);
    return "unknown command: " + std::string(name) + " (try help)\n";
}

int DevConsole::poll()
{
    int n = 0;
    Line line;
    while (lines_.pop(line))
    {
        const auto out = run(line.text.data());
        std::fputs(out.c_str(), stdout);
        std::fflush(stdout);
        ++n;
    }
    return n;
}
} // namespace app
