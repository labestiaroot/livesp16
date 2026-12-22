// PR-B3B Pass 2 QA: ModelCodec CBOR round-trips, legacy compat, clamping & single-owner AFS consistency.
#include "model/Project.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <memory>

using namespace services::store;
namespace cbor = services::store::cbor;

namespace
{
template <typename T> T roundTrip(const T& in, DecodeReport& report)
{
    const auto bytes = cbor::encode(toCbor(in));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    T out{};
    fromCbor(decoded.value(), out, report);
    return out;
}
} // namespace

TEST_CASE("b3b codec: MidiPortSettings two-layer CBOR round-trip, legacy compat and clamping", "[services][codec][b3b]")
{
    SECTION("full two-layer round-trip preserves mapMode, rackChannels and rackTrackChannels")
    {
        model::MidiPortSettings src{};
        src.mapMode = 1u;
        for (std::size_t r = 0; r < base::kRacks; ++r)
        {
            src.rackChannels[r] = static_cast<std::uint8_t>((r + 3) % (base::kMidiChannels + 1));
            for (std::size_t t = 0; t < base::kTracks; ++t)
                src.rackTrackChannels[r][t] = static_cast<std::uint8_t>((r * 3 + t) % (base::kMidiChannels + 1));
        }
        src.channels[0] = static_cast<int>(src.rackTrackChannels[0][0]);
        DecodeReport report;
        const auto back = roundTrip(src, report);
        CHECK(report.warnings.empty());
        CHECK(back.mapMode == 1u);
        CHECK(back.rackChannels == src.rackChannels);
        CHECK(back.rackTrackChannels == src.rackTrackChannels);
    }

    SECTION("legacy channels[16] tag 5 without tag 8 migrates into rackTrackChannels[0]")
    {
        cbor::Value legacyMap(cbor::Map{});
        cbor::Array chArr;
        for (int t = 0; t < base::kTracks; ++t)
            chArr.emplace_back(static_cast<long long>((t == 2) ? 99 : ((t == 3) ? -4 : (16 - t))));
        legacyMap.set(5, cbor::Value(std::move(chArr)));

        model::MidiPortSettings decoded{};
        DecodeReport report;
        fromCbor(legacyMap, decoded, report, "midi.input");
        CHECK(decoded.rackTrackChannels[0][0] == 16);
        CHECK(decoded.rackTrackChannels[0][1] == 15);
        CHECK(decoded.rackTrackChannels[0][2] == 16); // 99 clamped to 16
        CHECK(decoded.rackTrackChannels[0][3] == 0);  // -4 clamped to 0
        CHECK(decoded.rackTrackChannels[0][15] == 1);
        // Other racks retain default 1..16 mapping.
        CHECK(decoded.rackTrackChannels[1] == model::kDefaultRackTrackChannels[1]);
        // Legacy channels[2]/channels[3] sanitized via sanitizeProject.
        auto p = model::newProject();
        p->midi.input = decoded;
        DecodeReport san;
        sanitizeProject(*p, san);
        CHECK(p->midi.input.channels[2] == 16);
        CHECK(p->midi.input.channels[3] == 0);
        CHECK(p->midi.input.rackTrackChannels[0][2] == 16);
        CHECK(p->midi.input.rackTrackChannels[0][3] == 0);
        CHECK_FALSE(san.warnings.empty());
    }

    SECTION("tag 8 rackTrackChannels without tag 5 mirrors rack 0 back into legacy channels[16]")
    {
        cbor::Value map(cbor::Map{});
        cbor::Value rtMap(cbor::Map{});
        cbor::Array r0;
        for (int t = 0; t < base::kTracks; ++t)
            r0.emplace_back(static_cast<long long>(t == 0 ? 12 : (t == 1 ? 0 : t + 1)));
        rtMap.set(0, cbor::Value(std::move(r0)));
        map.set(8, std::move(rtMap));

        model::MidiPortSettings decoded{};
        DecodeReport report;
        fromCbor(map, decoded, report, "midi.output");
        CHECK(report.warnings.empty());
        CHECK(decoded.channels[0] == 12);
        CHECK(decoded.channels[1] == 0);
        CHECK(decoded.channels[2] == 3);
    }

    SECTION("sanitizeProject clamps invalid mapMode, rackChannels, rackTrackChannels and syncs default mismatch")
    {
        auto p = model::newProject();
        p->midi.input.mapMode = 7u;
        p->midi.input.rackChannels[0] = 25u;
        p->midi.input.rackChannels[15] = 200u;
        p->midi.input.rackTrackChannels[4][9] = 33u;
        p->midi.output.channels[5] = -2;
        p->midi.output.channels[6] = 42;
        // Legacy channels edited while rackTrackChannels[0] still default -> legacy propagates to rack 0.
        p->midi.output.channels[0] = 11;

        DecodeReport report;
        sanitizeProject(*p, report);
        CHECK(p->midi.input.mapMode == 0u);
        CHECK(p->midi.input.rackChannels[0] == base::kMidiChannels);
        CHECK(p->midi.input.rackChannels[15] == base::kMidiChannels);
        CHECK(p->midi.input.rackTrackChannels[4][9] == base::kMidiChannels);
        CHECK(p->midi.output.channels[5] == 0);
        CHECK(p->midi.output.channels[6] == base::kMidiChannels);
        CHECK(p->midi.output.rackTrackChannels[0][0] == 11);
        CHECK(p->midi.output.rackTrackChannels[0][5] == 0);
        CHECK(p->midi.output.rackTrackChannels[0][6] == base::kMidiChannels);
        CHECK_FALSE(report.warnings.empty());

        // When rackTrackChannels[0] is non-default, it wins over legacy channels.
        auto p2 = model::newProject();
        p2->midi.input.rackTrackChannels[0][3] = 14u;
        p2->midi.input.channels[3] = 9;
        DecodeReport report2;
        sanitizeProject(*p2, report2);
        CHECK(p2->midi.input.channels[3] == 14);
        CHECK(p2->midi.input.rackTrackChannels[0][3] == 14u);
    }
}

TEST_CASE("b3b codec: sanitizeProject enforces AFS single-owner consistency and clamping",
          "[services][codec][afs][b3b]")
{
    SECTION("out-of-range targetRack, sendTrack, sendMode, targetKind and routeMode are clamped/reset")
    {
        auto p = model::newProject();
        p->settings.afs.targetRack = 99;
        p->settings.afs.sendTrack = 77;
        p->settings.afs.sendMode = 9;
        p->settings.afs.targetKind = static_cast<model::AfsTargetKind>(250);
        p->settings.afs.routeMode = static_cast<model::AfsRouteMode>(200);
        p->settings.afs.enabled = false;
        DecodeReport report;
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.targetRack == base::kRacks - 1);
        CHECK(p->settings.afs.sendTrack == base::kTracks - 1);
        CHECK(p->settings.afs.sendMode == 1);
        CHECK(p->settings.afs.targetKind == model::AfsTargetKind::Master);
        CHECK(p->settings.afs.routeMode == model::AfsRouteMode::Off);
        CHECK(report.warnings.size() >= 5);

        p->settings.afs.targetRack = -5;
        p->settings.afs.sendTrack = -9;
        p->settings.afs.sendMode = -3;
        DecodeReport reportNeg;
        sanitizeProject(*p, reportNeg);
        CHECK(p->settings.afs.targetRack == 0);
        CHECK(p->settings.afs.sendTrack == -1);
        CHECK(p->settings.afs.sendMode == 0);
        CHECK(reportNeg.warnings.size() >= 3);
    }

    SECTION("enabled active Master clears lower-layer targetRack and sendTrack")
    {
        auto p = model::newProject();
        p->settings.afs.enabled = true;
        p->settings.afs.routeMode = model::AfsRouteMode::Master;
        p->settings.afs.targetKind = model::AfsTargetKind::Master;
        p->settings.afs.targetRack = 6;
        p->settings.afs.sendTrack = 4;
        DecodeReport report;
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.targetRack == 0);
        CHECK(p->settings.afs.sendTrack == -1);
        CHECK(report.warnings.size() == 2);
    }

    SECTION("enabled active Rack clears sendTrack and normalizes sendMode with Pre/Post routeMode")
    {
        auto p = model::newProject();
        p->settings.afs.enabled = true;
        p->settings.afs.routeMode = model::AfsRouteMode::Post;
        p->settings.afs.targetKind = model::AfsTargetKind::Rack;
        p->settings.afs.targetRack = 5;
        p->settings.afs.sendTrack = 3;
        p->settings.afs.sendMode = 0;
        DecodeReport report;
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.targetRack == 5);
        CHECK(p->settings.afs.sendTrack == -1);
        CHECK(p->settings.afs.sendMode == 1);
        CHECK(report.warnings.size() == 2);

        p->settings.afs.routeMode = model::AfsRouteMode::Pre;
        p->settings.afs.sendMode = 1;
        DecodeReport reportPre;
        sanitizeProject(*p, reportPre);
        CHECK(p->settings.afs.sendMode == 0);
        CHECK(reportPre.warnings.size() == 1);
    }

    SECTION("enabled active Track preserves rack & track and normalizes sendMode with Pre/Post routeMode")
    {
        auto p = model::newProject();
        p->settings.afs.enabled = true;
        p->settings.afs.routeMode = model::AfsRouteMode::Pre;
        p->settings.afs.targetKind = model::AfsTargetKind::Track;
        p->settings.afs.targetRack = 11;
        p->settings.afs.sendTrack = 14;
        p->settings.afs.sendMode = 1;
        DecodeReport report;
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.targetKind == model::AfsTargetKind::Track);
        CHECK(p->settings.afs.targetRack == 11);
        CHECK(p->settings.afs.sendTrack == 14);
        CHECK(p->settings.afs.sendMode == 0);
        CHECK(report.warnings.size() == 1);
    }
}

TEST_CASE("b3b codec: Send Pre/Post, RackBus Send Pre/Post and Send A/B OutputAssign round-trip and clamping",
          "[services][codec][b3b]")
{
    auto p = model::newProject();
    p->settings.sendAOutput = model::OutputAssign::Out34;
    p->settings.sendBOutput = model::OutputAssign::Out78;
    p->scenes[2].bus.sendAPreFader = true;
    p->scenes[2].bus.sendBPreFader = true;
    p->scenes[2].tracks[5].send.preFader = true;
    p->scenes[2].tracks[5].send.preFaderB = true;
    p->scenes[9].bus.sendAPreFader = false;
    p->scenes[9].bus.sendBPreFader = true;

    DecodeReport report;
    const auto bytes = cbor::encode(toCbor(*p));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    auto back = std::make_unique<model::Project>();
    fromCbor(decoded.value(), *back, report);
    CHECK(report.warnings.empty());
    CHECK(back->settings.sendAOutput == model::OutputAssign::Out34);
    CHECK(back->settings.sendBOutput == model::OutputAssign::Out78);
    CHECK(back->scenes[2].bus.sendAPreFader);
    CHECK(back->scenes[2].bus.sendBPreFader);
    CHECK(back->scenes[2].tracks[5].send.preFader);
    CHECK(back->scenes[2].tracks[5].send.preFaderB);
    CHECK_FALSE(back->scenes[9].bus.sendAPreFader);
    CHECK(back->scenes[9].bus.sendBPreFader);
    // Defaults stay false (Post-Fader).
    CHECK_FALSE(back->scenes[0].bus.sendAPreFader);
    CHECK_FALSE(back->scenes[0].bus.sendBPreFader);
    CHECK_FALSE(back->scenes[0].tracks[0].send.preFader);
    CHECK_FALSE(back->scenes[0].tracks[0].send.preFaderB);

    // Invalid Send A/B OutputAssign (Out12 / Mono1 / out-of-range) reset to Master.
    back->settings.sendAOutput = model::OutputAssign::Out12;
    back->settings.sendBOutput = model::OutputAssign::Mono4;
    DecodeReport san;
    sanitizeProject(*back, san);
    CHECK(back->settings.sendAOutput == model::OutputAssign::Master);
    CHECK(back->settings.sendBOutput == model::OutputAssign::Master);
    CHECK(san.warnings.size() == 2);
}
