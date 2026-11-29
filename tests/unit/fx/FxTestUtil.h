// Shared helpers of the FX unit tests: the slot parameter ids of the knob sets, a process context, and the process heap
// in use (for the per-instance bytes).
#pragma once

#include "fx/EffectBase.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "unit/fx/KnobRows.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

namespace fxtest
{
// Every `<slot>.<effect>.<key>` (and `.div`) the knob sets define: what v1's registry held for the effects.
inline std::vector<std::string_view> builtinIds()
{
    static const std::vector<std::string> kIds = [] {
        std::vector<std::string> ids;
        constexpr std::pair<std::string_view, std::uint8_t> kSlots[] = {
            {"fx1", fx::kSlotInsert}, {"fx2", fx::kSlotInsert}, {"send", fx::kSlotSend}, {"master", fx::kSlotMaster}};
        for (const auto& [prefix, slot] : kSlots)
            for (const auto* set : fx::effectParamSets())
            {
                if ((set->slotMask & slot) == 0)
                    continue;
                const std::string base = std::string(prefix) + "." + std::string(set->effect) + ".";
                for (const auto& d : set->params)
                {
                    ids.push_back(base + std::string(d.key));
                    if (fx::hasSync(d.family))
                        ids.push_back(base + std::string(d.key) + ".div");
                }
                for (const auto& o : set->options)
                    ids.push_back(base + std::string(o.key));
            }
        return ids;
    }();
    std::vector<std::string_view> out;
    out.reserve(kIds.size());
    for (const auto& s : kIds)
        out.push_back(s);
    return out;
}

inline fx::ProcessContext context(double fs = 44100.0, double bpm = 120.0)
{
    fx::ProcessContext c{fs, bpm, false, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

// Bytes the process heap has handed out (live allocations).
inline std::size_t heapInUse()
{
#if defined(__APPLE__)
    malloc_statistics_t s{};
    malloc_zone_statistics(nullptr, &s);
    return s.size_in_use;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    return mallinfo2().uordblks;
#else
    return 0;
#endif
}
} // namespace fxtest
