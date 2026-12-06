// Comparisons for the interop tests, with failure messages that name the first difference: two stock trees, two
// patterns, two projects without what an export cannot change by design.
#pragma once

#include "model/Project.h"
#include "services/interop/sp16/PropDesc.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>

namespace interop_test
{
using services::interop::sp16::describe;
using services::interop::sp16::Node;

// The first difference of two trees, for the failure message ("" when equal).
inline std::string firstDiff(const Node& a, const Node& b, const std::string& where = "")
{
    const auto w = where + "/" + a.type;
    if (a.type != b.type)
        return w + ": type " + a.type + " vs " + b.type;
    for (std::size_t k = 0; k < std::max(a.props.size(), b.props.size()); ++k)
    {
        if (k >= a.props.size())
            return w + ": extra property " + b.props[k].first;
        if (k >= b.props.size())
            return w + ": missing property " + a.props[k].first;
        if (a.props[k].first != b.props[k].first)
            return w + ": property " + a.props[k].first + " vs " + b.props[k].first;
        if (! (a.props[k].second == b.props[k].second))
            return w + "." + a.props[k].first + ": " + describe(a.props[k].second) + " vs " +
                   describe(b.props[k].second);
    }
    for (std::size_t k = 0; k < std::max(a.children.size(), b.children.size()); ++k)
    {
        if (k >= a.children.size())
            return w + ": extra child " + b.children[k].type;
        if (k >= b.children.size())
            return w + ": missing child " + a.children[k].type;
        if (auto d = firstDiff(a.children[k], b.children[k], w); ! d.empty())
            return d;
    }
    return {};
}

inline std::string patternDiff(const model::Pattern& a, const model::Pattern& b)
{
    if (a.length != b.length || a.trackMutes != b.trackMutes || a.trackSolos != b.trackSolos)
        return "length / mutes / solos";
    for (int t = 0; t < base::kTracks; ++t)
        for (int s = 0; s < base::kStepsPerPattern; ++s)
            if (! (a.cells[t][s] == b.cells[t][s]))
                return "cell track " + std::to_string(t + 1) + " step " + std::to_string(s + 1) + ": trig " +
                       std::to_string(static_cast<int>(a.cells[t][s].trig)) + "/" +
                       std::to_string(static_cast<int>(b.cells[t][s].trig)) + " vel " +
                       std::to_string(a.cells[t][s].velocity) + "/" + std::to_string(b.cells[t][s].velocity);
    for (std::size_t k = 0; k < std::max(a.locks.size(), b.locks.size()); ++k)
    {
        if (k >= a.locks.size() || k >= b.locks.size())
            return "lock count " + std::to_string(a.locks.size()) + "/" + std::to_string(b.locks.size());
        const auto& x = a.locks[k];
        const auto& y = b.locks[k];
        if (! (x == y))
            return "lock " + std::to_string(k) + ": step " + std::to_string(x.step + 1) + "/" +
                   std::to_string(y.step + 1) + " track " + std::to_string(x.track + 1) + "/" +
                   std::to_string(y.track + 1) + " slot " + std::to_string(static_cast<int>(x.slot)) + "/" +
                   std::to_string(static_cast<int>(y.slot)) + " value " + std::to_string(x.value) + "/" +
                   std::to_string(y.value);
    }
    return {};
}

// The model without what an export cannot change by design (where the project came from).
inline void sameProject(const model::Project& a, const model::Project& b)
{
    CHECK(a.settings == b.settings);
    for (std::size_t s = 0; s < a.scenes.size(); ++s)
    {
        INFO("scene " << s + 1);
        const auto& x = a.scenes[s];
        const auto& y = b.scenes[s];
        CHECK(x.name == y.name);
        CHECK(x.colour == y.colour);
        CHECK(x.bpm == y.bpm);
        CHECK(x.routing == y.routing);
        CHECK(x.afs.value_or(a.settings.afs) == y.afs.value_or(b.settings.afs)); // none = the project's
        CHECK(x.sendFx == y.sendFx);
        CHECK(x.masterFx == y.masterFx);
        for (std::size_t t = 0; t < x.tracks.size(); ++t)
        {
            INFO("track " << t + 1);
            // Stock .prj import leaves Track::rackBus at -1 (meaning default scene bus `s`), while model::newProject()
            // initializes Track::rackBus == s. Normalize legacy -1 to `s` when comparing exported/imported tracks.
            auto xt = x.tracks[t];
            auto yt = y.tracks[t];
            if (xt.rackBus < 0)
                xt.rackBus = static_cast<std::int8_t>(s);
            if (yt.rackBus < 0)
                yt.rackBus = static_cast<std::int8_t>(s);
            CHECK(xt == yt);
        }
        for (std::size_t q = 0; q < x.patterns.size(); ++q)
        {
            INFO("pattern " << q + 1 << ": " << patternDiff(x.patterns[q], y.patterns[q]));
            CHECK(x.patterns[q] == y.patterns[q]);
        }
    }
    CHECK(a.ribbon == b.ribbon);
    CHECK(a.midi == b.midi);
}
} // namespace interop_test
