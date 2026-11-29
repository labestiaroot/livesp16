// IRQ and kthread placement (see IrqPlan.h). Pure.
#include "platform/imx6/io/IrqPlan.h"

#include <charconv>
#include <cctype>

namespace platform::imx6::io
{
std::vector<IrqLine> parseInterrupts(std::string_view text)
{
    std::vector<IrqLine> lines;
    while (! text.empty())
    {
        const auto nl = text.find('\n');
        std::string_view line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
        std::size_t i = 0;
        while (i < line.size() && line[i] == ' ')
            ++i;
        int irq = -1;
        const auto r = std::from_chars(line.data() + i, line.data() + line.size(), irq);
        if (r.ec != std::errc {} || r.ptr >= line.data() + line.size() || *r.ptr != ':')
            continue;
        // After the per-CPU counts and the controller name come the action names, the last field(s).
        std::string_view rest = line.substr(static_cast<std::size_t>(r.ptr - line.data()) + 1);
        while (! rest.empty() && (rest.back() == ' ' || rest.back() == '\r'))
            rest.remove_suffix(1);
        const auto space = rest.find_last_of(' ');
        const auto name = space == std::string_view::npos ? rest : rest.substr(space + 1);
        lines.push_back({irq, std::string(name)});
    }
    return lines;
}

int irqCore(const IrqLine& line) noexcept
{
    for (const auto& r : kIrqRules)
        if ((r.match != nullptr && line.name.find(r.match) != std::string::npos) || (r.irq >= 0 && r.irq == line.irq))
            return r.core;
    return 0;
}

ThreadStat parseStat(std::string_view s)
{
    ThreadStat t;
    const auto open = s.find('('), close = s.rfind(')');
    if (open == std::string_view::npos || close == std::string_view::npos || close < open)
        return t;
    t.comm = std::string(s.substr(open + 1, close - open - 1));
    // Fields after the name, 1-based from "state" (field 3): rt_priority is field 40, policy field 41.
    std::string_view rest = s.substr(close + 1);
    int field = 2;
    while (! rest.empty())
    {
        while (! rest.empty() && rest.front() == ' ')
            rest.remove_prefix(1);
        if (rest.empty())
            break;
        const auto end = rest.find(' ');
        const auto token = rest.substr(0, end);
        ++field;
        int v = 0;
        if (field == 40 || field == 41)
        {
            std::from_chars(token.data(), token.data() + token.size(), v);
            (field == 40 ? t.rtPriority : t.policy) = v;
        }
        if (field == 41)
        {
            t.ok = true;
            break;
        }
        rest = end == std::string_view::npos ? std::string_view {} : rest.substr(end);
    }
    return t;
}

bool isInputDriverThread(const ThreadStat& s) noexcept
{
    if (! s.ok || (s.policy != 1 && s.policy != 2))
        return false;
    for (const char* name : {"subucom", "cdc_spi", "cdc-spi"})
        if (s.comm.find(name) != std::string::npos)
            return true;
    return false;
}
} // namespace platform::imx6::io
