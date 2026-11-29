// Playback parameters: the PLAYBACK catalogue rows, parameter-change targets per [scene][track], step-lock
// resolution (SEQ-021 Revert / Hold) and the grid ↔ frame helper (PLY-004, model/PlaybackGrid.h).
#include "engine/voice/PlaybackParams.h"
#include "model/PlaybackGrid.h"
#include "params/Params.h"

#include "VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <string>

namespace pb = model::playback;
using engine::voice::PlaybackField;

TEST_CASE("voice.params: every PLAYBACK parameter of the catalogue maps to its voice field", "[voice][params]")
{
    using params::ParamId;
    namespace slot = engine::voice::lockslot;
    const struct
    {
        ParamId id;
        PlaybackField field;
        int lock; // the lock slot the voice resolves, -1 = not lockable
    } rows[] = {{ParamId::PlaybackPitch, PlaybackField::Pitch, slot::Pitch},
                {ParamId::PlaybackStart, PlaybackField::Start, slot::Start},
                {ParamId::PlaybackLoopStart, PlaybackField::LoopStart, slot::LoopStart},
                {ParamId::PlaybackLength, PlaybackField::Length, slot::Length},
                {ParamId::PlaybackLoop, PlaybackField::Loop, slot::Loop},
                {ParamId::PlaybackStretch, PlaybackField::TimeStretch, slot::TimeStretch},
                {ParamId::PlaybackReverse, PlaybackField::Reverse, slot::Reverse},
                {ParamId::PlaybackBypass, PlaybackField::Bypass, -1}};
    for (const auto& r : rows)
    {
        const auto& s = params::spec(r.id);
        INFO(std::string(s.key));
        CHECK(s.group == "PLAYBACK");
        CHECK(engine::voice::playbackFieldOf(r.id) == r.field);
        if (r.lock >= 0)
        {
            REQUIRE(s.lockSlot.has_value());
            CHECK(static_cast<int>(*s.lockSlot) == r.lock);
        }
    }
    CHECK(params::spec(ParamId::PlaybackPitch).unit == "st"); // kPitchCentsPerUnit converts to cents
    CHECK(engine::voice::playbackFieldOf(ParamId::SliceNumber) == PlaybackField::Count);
    CHECK(engine::voice::playbackFieldOf(ParamId::EnvAttack) == PlaybackField::Count);
}

TEST_CASE("voice.params: ParamChange values land in their [scene][track] slot in voice units", "[voice][params]")
{
    auto block = std::make_unique<engine::voice::PlaybackParamBlock>();
    const std::uint16_t scope = (3 << 4) | 9; // scene 4, track 10
    CHECK(block->set(PlaybackField::Pitch, scope, 7.5f));
    CHECK(block->set(PlaybackField::Start, scope, 1000.0f));
    CHECK(block->set(PlaybackField::LoopStart, scope, 1500.0f));
    CHECK(block->set(PlaybackField::Length, scope, 16777215.0f));
    CHECK(block->set(PlaybackField::Loop, scope, 1.0f));
    CHECK(block->set(PlaybackField::Reverse, scope, 1.0f));
    CHECK(block->set(PlaybackField::TimeStretch, scope, 2.0f));
    CHECK(block->set(PlaybackField::Bypass, scope, 1.0f));
    CHECK_FALSE(block->set(PlaybackField::Count, scope, 1.0f));
    CHECK_FALSE(block->set(PlaybackField::Pitch, 0xFFFF, 1.0f)); // project scope: not a track value
    const auto& p = block->at(3, 9);
    CHECK(p.pitchCents == 750.0f);
    CHECK(p.region.start == 1000);
    CHECK(p.region.loopStart == 1500);
    CHECK(p.region.length == 16777215);
    CHECK(p.region.loop);
    CHECK(p.region.reverse);
    CHECK(p.stretch == model::StretchMode::MasterTempo);
    CHECK(p.bypass);
    CHECK(block->at(0, 9).pitchCents == 0.0f); // other scenes untouched
    CHECK(block->at(3, 8).region.start == 0);
    block->set(PlaybackField::Pitch, scope, 99.0f);
    CHECK(block->at(3, 9).pitchCents == engine::voice::kMaxPitchCents);
}

TEST_CASE("voice.locks: locked values apply to one note and revert, Hold keeps them", "[voice][locks]")
{
    namespace slot = engine::voice::lockslot;
    engine::voice::PlaybackLocks locks;
    engine::voice::PlaybackParams base;
    base.region.start = 10;
    base.pitchCents = 100;
    float values[35] {};
    std::uint8_t change[35] {};
    values[slot::Start] = 500;
    values[slot::Pitch] = -12; // semitones (the ParamSpec unit)
    values[slot::Reverse] = 1;
    change[slot::Pitch] = static_cast<std::uint8_t>(engine::voice::LockChange::Hold);
    const std::uint64_t mask = (1ull << slot::Start) | (1ull << slot::Pitch) | (1ull << slot::Reverse) | (1ull << 0);
    auto p = locks.resolve(base, mask, values, change);
    CHECK(p.region.start == 500);
    CHECK(p.pitchCents == -1200.0f);
    CHECK(p.region.reverse);
    // The next trigger without locks: Start and Reverse revert, the held pitch stays.
    p = locks.resolve(base, 0, nullptr, nullptr);
    CHECK(p.region.start == 10);
    CHECK_FALSE(p.region.reverse);
    CHECK(p.pitchCents == -1200.0f);
    // A Revert lock of the slot ends the hold after its note.
    values[slot::Pitch] = 3;
    change[slot::Pitch] = 0;
    p = locks.resolve(base, 1ull << slot::Pitch, values, change);
    CHECK(p.pitchCents == 300.0f);
    CHECK(locks.resolve(base, 0, nullptr, nullptr).pitchCents == 100.0f);
}

TEST_CASE("voice.grid: grid positions and frames (PLY-004), coarse steps (PLY-002), CC mapping (PLY-003)",
          "[voice][grid]")
{
    static_assert(pb::gridFrame(1, 16, 1600) == 0);
    static_assert(pb::gridFrame(16, 16, 1600) == 1500);
    static_assert(pb::gridFrame(99, 16, 1600) == 1500); // clamped to N
    static_assert(pb::gridPosition(0, 16, 1600) == 1);
    static_assert(pb::gridPosition(149, 16, 1600) == 2);
    static_assert(pb::gridPosition(150, 16, 1600) == 2); // a tie goes to the earlier position
    static_assert(pb::gridPosition(151, 16, 1600) == 3);
    static_assert(pb::gridPosition(1600, 16, 1600) == 16);
    static_assert(pb::snapToGrid(1234, 16, 1600) == 1200);
    static_assert(pb::coarseStep(44100) == 344);
    static_assert(pb::coarseStep(50) == 1);
    static_assert(pb::ccToFrame(0, 1000) == 0);
    static_assert(pb::ccToFrame(127, 1000) == 1000);
    static_assert(pb::ccToFrame(64, 1000) == 504);
    for (int count : {1, 3, 16, 64})
        for (std::int64_t frames : {1LL, 7LL, 1000LL, 44100LL * 60 * 10})
            for (int n = 1; n <= count; ++n)
            {
                INFO(count << " " << frames << " " << n);
                if (frames >= count)
                    REQUIRE(pb::gridPosition(pb::gridFrame(n, count, frames), count, frames) == n); // round trip
                REQUIRE(pb::gridFrame(n, count, frames) < frames);
            }
    CHECK(pb::clampGridCount(0) == 1);
    CHECK(pb::clampGridCount(100) == pb::kMaxGridCount);
}
