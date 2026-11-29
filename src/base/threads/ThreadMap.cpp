#include "base/threads/ThreadMap.h"

#include <algorithm>
#include <charconv>
#include <vector>

namespace base::threads
{
namespace
{
std::string_view trim(std::string_view s) noexcept
{
    while (! s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (! s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.remove_suffix(1);
    return s;
}

bool parseInt(std::string_view s, int lo, int hi, int& out) noexcept
{
    int v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc {} || r.ptr != s.data() + s.size() || v < lo || v > hi)
        return false;
    out = v;
    return true;
}

bool parseCores(std::string_view s, std::uint64_t& out) noexcept
{
    if (s == "-")
    {
        out = 0;
        return true;
    }
    if (s == "*")
    {
        out = ~0ull;
        return true;
    }
    std::uint64_t mask = 0;
    while (! s.empty())
    {
        const auto plus = s.find('+');
        int core = 0;
        if (! parseInt(s.substr(0, plus), 0, 63, core))
            return false;
        mask |= 1ull << core;
        s = plus == std::string_view::npos ? std::string_view {} : s.substr(plus + 1);
    }
    out = mask;
    return mask != 0;
}

std::string coresText(std::uint64_t mask)
{
    if (mask == 0)
        return "-";
    if (mask == ~0ull)
        return "*";
    std::string out;
    for (int c = 0; c < 64; ++c)
        if ((mask >> c & 1u) != 0)
            out += (out.empty() ? "" : "+") + std::to_string(c);
    return out;
}

RoleSpec fifo(int prio, std::uint64_t cores) { return {true, prio, cores}; }
RoleSpec normal(int nice, std::uint64_t cores) { return {false, nice, cores}; }
} // namespace

bool ThreadMap::apply(std::string_view text, std::string& note)
{
    bool ok = true;
    while (! text.empty())
    {
        const auto comma = text.find(',');
        const std::string_view entry = trim(text.substr(0, comma));
        text = comma == std::string_view::npos ? std::string_view {} : text.substr(comma + 1);
        if (entry.empty())
            continue;
        const auto colon = entry.find(':');
        const auto role = colon == std::string_view::npos ? std::nullopt : roleFromName(trim(entry.substr(0, colon)));
        bool good = role.has_value();
        if (good)
        {
            std::string_view rest = trim(entry.substr(colon + 1));
            const auto at = rest.find('@');
            RoleSpec s = (*this)[*role];
            good = parseCores(trim(rest.substr(0, at)), s.cores);
            if (good && at != std::string_view::npos)
                good = s.realtime ? parseInt(trim(rest.substr(at + 1)), 1, 98, s.priority)
                                  : parseInt(trim(rest.substr(at + 1)), -20, 19, s.priority);
            if (good)
                (*this)[*role] = s;
        }
        if (! good)
        {
            note += (note.empty() ? "" : ", ") + std::string(entry);
            ok = false;
        }
    }
    return ok;
}

std::string ThreadMap::describe() const
{
    std::string out;
    for (std::size_t i = 0; i < kRoleCount; ++i)
    {
        const RoleSpec& s = specs_[i];
        out += (out.empty() ? "" : " ") + std::string(kRoleNames[i]) + ":" + coresText(s.cores) + "@"
             + (s.realtime ? "" : "nice") + std::to_string(s.priority);
    }
    return out;
}

void ThreadMap::fitToLimit(int limit)
{
    if (limit <= 0)
    {
        for (auto& s : specs_)
            if (s.realtime)
                s = {false, -11, s.cores, s.stackBytes}; // best effort: high normal priority
        return;
    }
    std::vector<int> levels;
    for (const auto& s : specs_)
        if (s.realtime)
            levels.push_back(s.priority);
    std::sort(levels.begin(), levels.end(), std::greater<> {});
    levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
    if (levels.empty() || levels.front() <= limit)
        return; // everything fits as planned
    // Highest priority → limit, next → limit − 1, …; the rest share 1.
    for (auto& s : specs_)
    {
        if (! s.realtime)
            continue;
        const auto rank = static_cast<int>(std::find(levels.begin(), levels.end(), s.priority) - levels.begin());
        s.priority = std::max(1, limit - rank);
    }
}

void ThreadMap::clearCores()
{
    for (auto& s : specs_)
        s.cores = 0;
}

ThreadMap unitThreadMap()
{
    constexpr std::uint64_t c0 = 1u << 0, c1 = 1u << 1, c2 = 1u << 2, c3 = 1u << 3;
    ThreadMap m;
    m[Role::Ui] = normal(-2, c0);
    m[Role::Render] = normal(-2, c0);
    m[Role::Worker] = normal(10, c0 | c2);
    m[Role::Audio] = fifo(80, c1);
    m[Role::Dsp] = fifo(79, c3);
    m[Role::Stream] = fifo(45, c3);
    m[Role::Recorder] = fifo(40, c3);
    m[Role::Clock] = fifo(85, c2);
    m[Role::MidiIn] = fifo(75, c2);
    m[Role::Panel] = fifo(72, c2);
    m[Role::MidiOut] = fifo(70, c2);
    m[Role::UsbAudio] = fifo(68, c2);
    m[Role::Strip] = fifo(65, c2);
    m[Role::DevMgr] = normal(0, c2);
    m[Role::Hotplug] = normal(0, c2);
    m[Role::Pdjl] = normal(0, c2);
    m[Role::Watchdog] = fifo(90, c0 | c2 | c3);
    m[Role::BeatSync] = normal(0, c2); // ~1 % of a core; its beats are time-stamped, so lateness costs nothing
    return m;
}

ThreadMap desktopThreadMap()
{
    ThreadMap m = unitThreadMap();
    m.clearCores();
    m[Role::Ui] = normal(0, 0);
    m[Role::Render] = normal(0, 0);
    return m;
}
} // namespace base::threads
