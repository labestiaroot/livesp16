// PR-B7A-R2 Pass 2 forensic services QA suite (services):
//   - ModelCodec.h:217-252: decodeStruct<model::MidiPortSettings> covers all 6 combinations of legacy tag 5
//     (channels: cbor::Array[16]) and tag 8 (rackTrackChannels: cbor::Map rackIdx -> cbor::Array[16]), including
//     clamping [0, base::kMidiChannels], precedence, and extra non-zero rack preservation.
#include "services/store/ModelCodec.h"

#include "base/Limits.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace cbor = services::store::cbor;
using services::store::DecodeReport;
using services::store::fromCbor;

namespace
{
// Built as a local cbor::Array with in-place emplace_back (the test_model_codec.cpp pattern): pushing a temporary
// cbor::Value into the vector makes GCC 13 -O3 emit a false-positive -Wmaybe-uninitialized on the variant storage.
cbor::Array makeChannelsArray(const std::array<int, base::kTracks>& vals)
{
    cbor::Array arr;
    arr.reserve(base::kTracks);
    for (std::size_t t = 0; t < base::kTracks; ++t)
        arr.emplace_back(static_cast<std::int64_t>(vals[t]));
    return arr;
}

cbor::Map makeRackTrackMap(std::initializer_list<std::pair<int, std::array<int, base::kTracks>>> rows)
{
    cbor::Map map;
    map.reserve(rows.size());
    for (const auto& [rack, chans] : rows)
        map.emplace_back(static_cast<std::int64_t>(rack), makeChannelsArray(chans));
    return map;
}

std::array<int, base::kTracks> defaultRack0AsInt() noexcept
{
    std::array<int, base::kTracks> out{};
    for (std::size_t t = 0; t < base::kTracks; ++t)
        out[t] = static_cast<int>(model::kDefaultRackTrackChannels[0][t]);
    return out;
}
} // namespace

TEST_CASE("b7a.r2.services: MidiPortSettings ModelCodec reconciliation covers all 6 tag-5/tag-8 branches",
          "[b7a-r2][services][codec][midi]")
{
    SECTION("1. both present: legacy non-default + rack0 all-default migrates legacy with clamping and keeps rack 5")
    {
        auto legacy = model::kDefaultChannels;
        legacy[0] = -4;
        legacy[1] = 11;
        legacy[15] = 99;

        auto rack5 = defaultRack0AsInt();
        rack5[2] = 14;
        rack5[7] = 0;

        cbor::Value raw(cbor::Map{});
        raw.set(5, makeChannelsArray(legacy));
        raw.set(8, makeRackTrackMap({{0, defaultRack0AsInt()}, {5, rack5}}));

        model::MidiPortSettings out{};
        DecodeReport report;
        fromCbor(raw, out, report, "midi.input");

        CHECK(out.channels[0] == 0);
        CHECK(out.channels[1] == 11);
        CHECK(out.channels[15] == base::kMidiChannels);
        CHECK(out.rackTrackChannels[0][0] == 0u);
        CHECK(out.rackTrackChannels[0][1] == 11u);
        CHECK(out.rackTrackChannels[0][15] == static_cast<std::uint8_t>(base::kMidiChannels));
        for (std::size_t t = 2; t < 15; ++t)
        {
            CHECK(out.channels[t] == model::kDefaultChannels[t]);
            CHECK(out.rackTrackChannels[0][t] == model::kDefaultRackTrackChannels[0][t]);
        }
        CHECK(out.rackTrackChannels[5][2] == 14u);
        CHECK(out.rackTrackChannels[5][7] == 0u);
    }

    SECTION("2. both present: both non-default means rack0 wins, clamps, reconciles channels, and keeps rack 9")
    {
        auto legacy = model::kDefaultChannels;
        legacy[0] = 9;
        legacy[3] = 22;

        auto rack0 = defaultRack0AsInt();
        rack0[0] = 6;
        rack0[1] = 0;
        rack0[14] = 42;

        auto rack9 = defaultRack0AsInt();
        rack9[4] = 12;
        rack9[10] = 3;

        cbor::Value raw(cbor::Map{});
        raw.set(5, makeChannelsArray(legacy));
        raw.set(8, makeRackTrackMap({{0, rack0}, {9, rack9}}));

        model::MidiPortSettings out{};
        DecodeReport report;
        fromCbor(raw, out, report, "midi.output");

        CHECK(out.rackTrackChannels[0][0] == 6u);
        CHECK(out.rackTrackChannels[0][1] == 0u);
        CHECK(out.rackTrackChannels[0][14] == static_cast<std::uint8_t>(base::kMidiChannels));
        CHECK(out.channels[0] == 6);
        CHECK(out.channels[1] == 0);
        CHECK(out.channels[3] == model::kDefaultChannels[3]);
        CHECK(out.channels[14] == base::kMidiChannels);
        CHECK(out.rackTrackChannels[9][4] == 12u);
        CHECK(out.rackTrackChannels[9][10] == 3u);
    }

    SECTION("3. both present: legacy default + rack0 non-default keeps rack0 and updates channels")
    {
        auto rack0 = defaultRack0AsInt();
        rack0[5] = 13;
        rack0[12] = 0;

        cbor::Value raw(cbor::Map{});
        raw.set(5, makeChannelsArray(model::kDefaultChannels));
        raw.set(8, makeRackTrackMap({{0, rack0}}));

        model::MidiPortSettings out{};
        DecodeReport report;
        fromCbor(raw, out, report, "midi.input");

        CHECK(out.channels[5] == 13);
        CHECK(out.channels[12] == 0);
        CHECK(out.rackTrackChannels[0][5] == 13u);
        CHECK(out.rackTrackChannels[0][12] == 0u);
    }

    SECTION("4. both present: both default preserves defaults identically")
    {
        cbor::Value raw(cbor::Map{});
        raw.set(5, makeChannelsArray(model::kDefaultChannels));
        raw.set(8, makeRackTrackMap({{0, defaultRack0AsInt()}}));

        model::MidiPortSettings out{};
        DecodeReport report;
        fromCbor(raw, out, report, "midi.input");

        CHECK(out.channels == model::kDefaultChannels);
        CHECK(out.rackTrackChannels == model::kDefaultRackTrackChannels);
        CHECK(report.warnings.empty());
    }

    SECTION("5. legacy channels only migrates to rackTrackChannels[0] with clamping")
    {
        auto legacy = model::kDefaultChannels;
        legacy[0] = -2;
        legacy[4] = 15;
        legacy[15] = 200;

        cbor::Value raw(cbor::Map{});
        raw.set(5, makeChannelsArray(legacy));

        model::MidiPortSettings out{};
        DecodeReport report;
        fromCbor(raw, out, report, "midi.input");

        CHECK(out.rackTrackChannels[0][0] == 0u);
        CHECK(out.rackTrackChannels[0][4] == 15u);
        CHECK(out.rackTrackChannels[0][15] == static_cast<std::uint8_t>(base::kMidiChannels));
        CHECK(out.rackTrackChannels[1] == model::kDefaultRackTrackChannels[1]);
    }

    SECTION("6. rackTrackChannels only reconciles legacy channels with clamping and keeps rack 7")
    {
        auto rack0 = defaultRack0AsInt();
        rack0[0] = 0;
        rack0[6] = 10;
        rack0[15] = 55;

        auto rack7 = defaultRack0AsInt();
        rack7[0] = 8;

        cbor::Value raw(cbor::Map{});
        raw.set(8, makeRackTrackMap({{0, rack0}, {7, rack7}}));

        model::MidiPortSettings out{};
        DecodeReport report;
        fromCbor(raw, out, report, "midi.output");

        CHECK(out.channels[0] == 0);
        CHECK(out.channels[6] == 10);
        CHECK(out.channels[15] == base::kMidiChannels);
        CHECK(out.rackTrackChannels[7][0] == 8u);
    }
}
