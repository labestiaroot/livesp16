// Shared steps of the per-screen snapshot tests: v1's default track data the screens show beyond the HOME tiles.
#pragma once

#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <string_view>

namespace snapshot
{
// v1's PLAYBACK LENGTH default: 2^24 − 1 frames ("the whole sample", v1 core/params/catalogue playback.length), where
// v2's catalogue starts at 0. Set for track 1 of scene 1 (the screen v1's capture opened).
inline void v1PlaybackDefaults(ShellFixture& fx)
{
    fx.values.set("playback.length", fx.shell->state().trackScope(1), 16777215.0f);
}

// Opens `id` from HOME (as v1's capture did), settles and compares with golden `name`.
inline void checkScreen(ShellFixture& fx, std::string_view id, std::string_view name)
{
    REQUIRE(fx.shell->open(id));
    const auto d = fx.against(name);
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}
} // namespace snapshot
