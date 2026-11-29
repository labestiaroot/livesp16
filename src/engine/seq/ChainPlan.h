// The pattern chain the engine plays (SCN-030/031; ported from v1 core/util/chain/ChainPlan.h): an immutable plain value
// the domain builds (CHAIN: the patterns pressed in order) and installs with an ObjectSwap; engine/seq/ChainPlayer.h
// plays it (step 5). length 0 = no chain (installing it clears the chain); a chain loops until a new plan arrives or
// the player sees a switch it did not ask for (a manual selection ends it, SCN-030 "loops until changed").
#pragma once

#include <array>
#include <cstdint>
#include <type_traits>

namespace engine::seq
{
inline constexpr int kMaxChain = 64; // entries, repeats allowed (1→2→2→4)

struct ChainPlan
{
    std::uint8_t scene = 0;  // 0-based scene the chain belongs to (it plays only while that scene is current)
    std::uint8_t length = 0; // 0…kMaxChain entries; 0 = no chain
    std::array<std::uint8_t, kMaxChain> patterns {}; // 0-based patterns, in play order
};
static_assert(std::is_trivially_copyable_v<ChainPlan>, "the chain plan is a plain value");
} // namespace engine::seq
