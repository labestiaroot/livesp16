// PR-B7A-R3 app devices & model SSOT forensic QA suite (tests/unit/app):
//   - FrameSceneManager.cpp + EffectsDevice.cpp: single unconditional SSOT owner of `devices.open`
//     (FrameSceneManager no longer registers it; EffectsDevice overwrites any pre-existing command, ignores
//     command args and never delegates to `device.openDefault`, resets activeScope/pinnedRack/activeBus/activeUnit
//     for both non-null GuiHost and null host paths).
//   - model/Project.h: `normalizeMidiPortSettings()` clamps every `rackTrackChannels[r][t]` to [0, kMidiChannels]
//     and strictly mirrors Rack 0 into legacy `channels[]`.
//   - model/Track.h: `normalizeLfo()` covers legacy promote (clamped depth), targets[0] mirror, secondary target
//     blocking promotion, all-empty, and per-target depth/fxUnit clamping across all kLfoTargets.
//   - services/store/ModelCodec.h: `decodeStruct<MidiPortSettings>` and `sanitizeProject()` reconciliation,
//     clamping, mirroring, warning emission, and idempotent CBOR encode->decode->sanitize round-trip.
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameAreaInternal.h"
#include "app/views/track/EffectsInternal.h"

#include "base/Limits.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "model/Project.h"
#include "model/Track.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace
{
constexpr std::int64_t kMidiChannelsTag = 5;
constexpr std::int64_t kMidiRackTrackChannelsTag = 8;

services::store::cbor::Value makeChannelsArray(const std::array<int, base::kTracks>& ch)
{
    services::store::cbor::Array a;
    a.reserve(base::kTracks);
    for (int v : ch)
        a.emplace_back(v);
    return services::store::cbor::Value(std::move(a));
}

services::store::cbor::Value makeByteRowArray(const std::array<std::uint8_t, base::kTracks>& ch)
{
    services::store::cbor::Array a;
    a.reserve(base::kTracks);
    for (std::uint8_t v : ch)
        a.emplace_back(static_cast<int>(v));
    return services::store::cbor::Value(std::move(a));
}

bool hasWarningContaining(const services::store::DecodeReport& report, std::string_view needle)
{
    return std::any_of(report.warnings.begin(), report.warnings.end(),
                       [needle](const std::string& w) { return w.find(needle) != std::string::npos; });
}

model::MidiPortSettings decodeMidiPort(const services::store::cbor::Value& value, services::store::DecodeReport& report,
                                       std::string root = "midi.input")
{
    model::MidiPortSettings out{};
    services::store::fromCbor(value, out, report, std::move(root));
    return out;
}

std::unique_ptr<model::Project> roundTripProject(const model::Project& src, services::store::DecodeReport& report)
{
    const auto bytes = services::store::cbor::encode(services::store::toCbor(src));
    auto decoded = services::store::cbor::decode(bytes);
    REQUIRE(decoded.ok());
    auto dst = model::newProject();
    services::store::fromCbor(decoded.value(), *dst, report);
    services::store::sanitizeProject(*dst, report);
    return dst;
}
} // namespace

TEST_CASE("b7a.r3.app: EffectsDevice is the single unconditional SSOT owner of devices.open",
          "[b7a-r3][app][device][ssot]")
{
    SECTION("FrameSceneManager no longer registers devices.open")
    {
        edit::CommandBus bus;
        app::AppContext ctx{};
        ctx.bus = &bus;
        auto fs = std::make_shared<app::FrameState>(ctx);
        app::UiRouter frameRouter;
        app::registerFrameSceneManager(frameRouter, fs);
        CHECK_FALSE(frameRouter.hasCommand("devices.open"));
    }

    SECTION("GuiHost devices.open resets dirty Scene scope, pinned rack, and unit without calling device.openDefault")
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        auto& st = gui.shell().state();
        st.focusedScene = 0;
        gui.shell().selectTrack(1); // sh.track() == 0

        REQUIRE(gui.router().hasCommand("devices.open"));

        // Replace device.openDefault with a sentinel to prove devices.open does not delegate to it.
        bool openDefaultCalled = false;
        gui.router().addCommand("device.openDefault",
                                [&openDefaultCalled](const gui::UiCommand&)
                                {
                                    openDefaultCalled = true;
                                    return true;
                                });

        // Dirty activeScope = Scene (Rack scope), pinnedRack = 3, activeUnit = 2 via device.openSlot.
        const int sceneScope = static_cast<int>(gui::screens::DeviceScope::Scene);
        REQUIRE(gui.shell().command({"device.openSlot", sceneScope, 2, 4})); // c.c = 4 -> rack/pinnedRack = 3
        REQUIRE(st.deviceMatrixRack == 3);
        const auto* dirtySlot = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dirtySlot != nullptr);
        CHECK(dirtySlot->scope == sceneScope);
        CHECK(dirtySlot->rack == 3);
        CHECK(dirtySlot->unit == 2);

        REQUIRE(gui.shell().open("home"));
        REQUIRE(gui.shell().command({"devices.open", static_cast<int>(gui::screens::DeviceScope::SendA), 2, 9}));
        CHECK_FALSE(openDefaultCalled);
        CHECK(gui.shell().current().id == "device.fx");
        CHECK(st.deviceMatrixRack == -1);

        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(dv->rack == 0);
        CHECK(dv->bus == 0);
        CHECK(dv->unit == 0);

        const auto* mv = static_cast<const gui::screens::DeviceMatrixView*>(gui.router().view("device.matrix"));
        REQUIRE(mv != nullptr);
        CHECK(mv->targetScope == gui::screens::DeviceScope::Track);
        CHECK(mv->targetRack == 0);
        CHECK(mv->targetBus == 0);
        CHECK(mv->targetUnit == 0);
    }

    SECTION("GuiHost devices.open resets dirty SendA bus scope and Track activeBus/pinnedRack/activeUnit")
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        auto& st = gui.shell().state();
        st.focusedScene = 0;
        gui.shell().selectTrack(1); // sh.track() == 0

        bool openDefaultCalled = false;
        gui.router().addCommand("device.openDefault",
                                [&openDefaultCalled](const gui::UiCommand&)
                                {
                                    openDefaultCalled = true;
                                    return true;
                                });

        // Case A: SendA (bus scope), pinnedRack = 3, activeUnit = 1.
        const int sendAScope = static_cast<int>(gui::screens::DeviceScope::SendA);
        REQUIRE(gui.shell().command({"device.openSlot", sendAScope, 1, 4}));
        REQUIRE(st.deviceMatrixRack == 3);
        const auto* dirtySend = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dirtySend != nullptr);
        CHECK(dirtySend->scope == sendAScope);
        CHECK(dirtySend->rack == 3);
        CHECK(dirtySend->unit == 1);

        REQUIRE(gui.shell().open("home"));
        REQUIRE(gui.shell().command({"devices.open", sendAScope, 1, 7}));
        CHECK_FALSE(openDefaultCalled);
        CHECK(gui.shell().current().id == "device.fx");
        CHECK(st.deviceMatrixRack == -1);
        const auto* cleanSend = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(cleanSend != nullptr);
        CHECK(cleanSend->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(cleanSend->rack == 0);
        CHECK(cleanSend->bus == 0);
        CHECK(cleanSend->unit == 0);

        // Case B: Track scope with pinned activeBus = 4 ( != sh.track() 0 ), pinnedRack = 3, activeUnit = 2.
        const int globalTrack4Unit2 = domain::toGlobalFxSlot({domain::ChainTarget::Track, 4, 2});
        REQUIRE(gui.shell().command({"device.openGlobalSlot", globalTrack4Unit2, 0, 4}));
        REQUIRE(st.deviceMatrixRack == 3);
        const auto* dirtyTrack = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dirtyTrack != nullptr);
        CHECK(dirtyTrack->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(dirtyTrack->rack == 3);
        CHECK(dirtyTrack->bus == 4);
        CHECK(dirtyTrack->unit == 2);

        REQUIRE(gui.shell().open("home"));
        REQUIRE(gui.shell().command({"devices.open", static_cast<int>(gui::screens::DeviceScope::SendB), 1, 8}));
        CHECK_FALSE(openDefaultCalled);
        CHECK(gui.shell().current().id == "device.fx");
        CHECK(st.deviceMatrixRack == -1);
        const auto* cleanTrack = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(cleanTrack != nullptr);
        CHECK(cleanTrack->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(cleanTrack->rack == 0);
        CHECK(cleanTrack->bus == 0);
        CHECK(cleanTrack->unit == 0);
    }

    SECTION("registerEffects unconditionally overwrites prior devices.open and resets state with null host")
    {
        edit::CommandBus bus;
        app::AppContext ctx{};
        ctx.bus = &bus;
        ctx.host = nullptr;
        app::track::Shared sh{ctx};
        app::UiRouter router;

        bool sentinelCalled = false;
        router.addCommand("devices.open",
                          [&sentinelCalled](const gui::UiCommand&)
                          {
                              sentinelCalled = true;
                              return true;
                          });

        app::track::registerEffects(router, sh);
        REQUIRE(router.hasCommand("devices.open"));

        // Dirty Scene scope and activeUnit = 2 via device.selectUnit.
        REQUIRE(router.command({"device.selectUnit", static_cast<int>(gui::screens::DeviceScope::Scene), 2, 0}));
        const auto* dirtyScene = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(dirtyScene != nullptr);
        CHECK(dirtyScene->scope == static_cast<int>(gui::screens::DeviceScope::Scene));
        CHECK(dirtyScene->unit == 2);

        CHECK_FALSE(router.command({"devices.open", 1, 2, 3}));
        CHECK_FALSE(sentinelCalled);
        const auto* cleanScene = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(cleanScene != nullptr);
        CHECK(cleanScene->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(cleanScene->bus == sh.track());
        CHECK(cleanScene->unit == 0);

        // Dirty Track scope with activeBus = 5 and activeUnit = 2 via device.matrix.select.
        REQUIRE(router.command({"device.matrix.select", static_cast<int>(gui::screens::DeviceScope::Track), 5, 2}));
        const auto* dirtyTrack = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(dirtyTrack != nullptr);
        CHECK(dirtyTrack->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(dirtyTrack->bus == 5);
        CHECK(dirtyTrack->unit == 2);

        CHECK_FALSE(router.command({"devices.open", 4, 1, 6}));
        CHECK_FALSE(sentinelCalled);
        const auto* cleanTrack = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(cleanTrack != nullptr);
        CHECK(cleanTrack->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(cleanTrack->bus == sh.track());
        CHECK(cleanTrack->unit == 0);
    }
}

TEST_CASE("b7a.r3.model: normalizeMidiPortSettings clamps all racks and mirrors Rack 0 into legacy channels",
          "[b7a-r3][model][midi][ssot]")
{
    model::MidiPortSettings m{};
    constexpr std::array<std::uint8_t, 5> kSamples{0u, 1u, 16u, 17u, 255u};
    std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks> expected{};

    for (std::size_t r = 0; r < base::kRacks; ++r)
    {
        for (std::size_t t = 0; t < base::kTracks; ++t)
        {
            const std::uint8_t raw = kSamples[(r + t) % kSamples.size()];
            m.rackTrackChannels[r][t] = raw;
            expected[r][t] = std::min<std::uint8_t>(raw, static_cast<std::uint8_t>(base::kMidiChannels));
        }
    }
    // Explicitly reinforce boundary values on Rack 0, Rack 5, and Rack 15.
    m.rackTrackChannels[0][0] = 0u;
    m.rackTrackChannels[0][1] = 1u;
    m.rackTrackChannels[0][2] = 16u;
    m.rackTrackChannels[0][3] = 17u;
    m.rackTrackChannels[0][4] = 255u;
    expected[0][0] = 0u;
    expected[0][1] = 1u;
    expected[0][2] = 16u;
    expected[0][3] = 16u;
    expected[0][4] = 16u;

    m.rackTrackChannels[5][0] = 17u;
    m.rackTrackChannels[5][1] = 255u;
    m.rackTrackChannels[5][2] = 0u;
    expected[5][0] = 16u;
    expected[5][1] = 16u;
    expected[5][2] = 0u;

    m.rackTrackChannels[15][0] = 255u;
    m.rackTrackChannels[15][1] = 16u;
    m.rackTrackChannels[15][2] = 1u;
    expected[15][0] = 16u;
    expected[15][1] = 16u;
    expected[15][2] = 1u;

    // Populate legacy channels[] with stale, negative, and out-of-range values.
    constexpr std::array<int, base::kTracks> kStaleLegacy{-5, 0,  99, -1, 17, 12, 200, -100,
                                                          7,  16, 42, 0,  -9, 88, 3,   255};
    m.channels = kStaleLegacy;

    model::normalizeMidiPortSettings(m);

    for (std::size_t r = 0; r < base::kRacks; ++r)
        for (std::size_t t = 0; t < base::kTracks; ++t)
            CHECK(m.rackTrackChannels[r][t] == expected[r][t]);

    for (std::size_t t = 0; t < base::kTracks; ++t)
        CHECK(m.channels[t] == static_cast<int>(m.rackTrackChannels[0][t]));

    // Ensure Rack 0 (0, 1, 16, 16, 16) drove channels[], unaffected by Rack 5/15.
    CHECK(m.channels[0] == 0);
    CHECK(m.channels[1] == 1);
    CHECK(m.channels[2] == 16);
    CHECK(m.channels[3] == 16);
    CHECK(m.channels[4] == 16);

    const auto snapshot = m;
    model::normalizeMidiPortSettings(m);
    CHECK(m == snapshot);
}

TEST_CASE("b7a.r3.model: normalizeLfo covers promote, mirror, secondary block, empty, and clamping",
          "[b7a-r3][model][lfo][ssot]")
{
    SECTION("Branch A: legacy destination promotes into targets[0] with clamped depth")
    {
        for (const auto& [rawDepth, expectedDepth] :
             std::array<std::pair<int, std::int8_t>, 3>{{{150, 100}, {-150, -100}, {42, 42}}})
        {
            model::Lfo lfo{};
            lfo.destination = "filter.cutoff";
            lfo.depth = rawDepth;
            lfo.targets[0].depth = 5;

            model::normalizeLfo(lfo);

            CHECK(lfo.targets[0].destination == "filter.cutoff");
            CHECK(lfo.targets[0].depth == expectedDepth);
            CHECK(lfo.destination == "filter.cutoff");
            for (std::size_t k = 1; k < model::kLfoTargets; ++k)
                CHECK(lfo.targets[k].destination.empty());
        }
    }

    SECTION("Branch B: non-empty targets[0] mirrors into legacy destination without overwriting targets[0].depth")
    {
        model::Lfo lfoEmptyLegacy{};
        lfoEmptyLegacy.destination.clear();
        lfoEmptyLegacy.depth = 99;
        lfoEmptyLegacy.targets[0].destination = "pitch";
        lfoEmptyLegacy.targets[0].depth = -35;
        model::normalizeLfo(lfoEmptyLegacy);
        CHECK(lfoEmptyLegacy.destination == "pitch");
        CHECK(lfoEmptyLegacy.targets[0].depth == -35);

        model::Lfo lfoStaleLegacy{};
        lfoStaleLegacy.destination = "amp.level";
        lfoStaleLegacy.depth = 12;
        lfoStaleLegacy.targets[0].destination = "pan";
        lfoStaleLegacy.targets[0].depth = 71;
        model::normalizeLfo(lfoStaleLegacy);
        CHECK(lfoStaleLegacy.destination == "pan");
        CHECK(lfoStaleLegacy.targets[0].destination == "pan");
        CHECK(lfoStaleLegacy.targets[0].depth == 71);
    }

    SECTION("Branch C: secondary target non-empty blocks legacy promotion and mirrors empty targets[0]")
    {
        model::Lfo lfo{};
        lfo.destination = "filter.cutoff";
        lfo.depth = 88;
        lfo.targets[0].destination.clear();
        lfo.targets[0].depth = 15;
        lfo.targets[1].destination = "pan";
        lfo.targets[1].depth = -44;

        model::normalizeLfo(lfo);

        CHECK(lfo.targets[0].destination.empty());
        CHECK(lfo.targets[0].depth == 15);
        CHECK(lfo.targets[1].destination == "pan");
        CHECK(lfo.targets[1].depth == -44);
        CHECK(lfo.destination.empty());
    }

    SECTION("Branch D: all empty stays empty and preserves in-range target values")
    {
        model::Lfo lfo{};
        lfo.destination.clear();
        lfo.targets[0].depth = 23;
        model::normalizeLfo(lfo);
        CHECK(lfo.destination.empty());
        CHECK(lfo.targets[0].depth == 23);
        for (std::size_t k = 0; k < model::kLfoTargets; ++k)
            CHECK(lfo.targets[k].destination.empty());
    }

    SECTION("Per-target depth and fxUnit clamping across all kLfoTargets")
    {
        model::Lfo lfo{};
        lfo.targets[0].depth = -128;
        lfo.targets[0].fxUnit = 0u;
        lfo.targets[1].depth = -101;
        lfo.targets[1].fxUnit = static_cast<std::uint8_t>(base::kTrackChainMax - 1);
        lfo.targets[2].depth = 101;
        lfo.targets[2].fxUnit = static_cast<std::uint8_t>(base::kTrackChainMax);
        lfo.targets[3].depth = 127;
        lfo.targets[3].fxUnit = 255u;

        model::normalizeLfo(lfo);

        CHECK(lfo.targets[0].depth == -100);
        CHECK(lfo.targets[0].fxUnit == 0u);
        CHECK(lfo.targets[1].depth == -100);
        CHECK(lfo.targets[1].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));
        CHECK(lfo.targets[2].depth == 100);
        CHECK(lfo.targets[2].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));
        CHECK(lfo.targets[3].depth == 100);
        CHECK(lfo.targets[3].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));

        // In-range boundaries preserved.
        lfo.targets[0].depth = -100;
        lfo.targets[1].depth = 0;
        lfo.targets[2].depth = 37;
        lfo.targets[3].depth = 100;
        lfo.targets[0].fxUnit = 1u;
        model::normalizeLfo(lfo);
        CHECK(lfo.targets[0].depth == -100);
        CHECK(lfo.targets[1].depth == 0);
        CHECK(lfo.targets[2].depth == 37);
        CHECK(lfo.targets[3].depth == 100);
        CHECK(lfo.targets[0].fxUnit == 1u);
    }
}

TEST_CASE("b7a.r3.codec: ModelCodec MidiPortSettings decode reconciliation and sanitizeProject round-trip",
          "[b7a-r3][codec][midi][lfo][ssot]")
{
    SECTION("decodeStruct<MidiPortSettings>: hasLegacyChannels && !hasRackTrackChannels clamps negative and >16")
    {
        auto legacy = model::kDefaultChannels;
        legacy[0] = -5;
        legacy[1] = 0;
        legacy[2] = 16;
        legacy[3] = 17;
        legacy[4] = 99;

        services::store::cbor::Value doc(services::store::cbor::Map{});
        doc.map().emplace_back(kMidiChannelsTag, makeChannelsArray(legacy));

        services::store::DecodeReport report;
        const auto decoded = decodeMidiPort(doc, report);
        CHECK(decoded.rackTrackChannels[0][0] == 0u);
        CHECK(decoded.rackTrackChannels[0][1] == 0u);
        CHECK(decoded.rackTrackChannels[0][2] == 16u);
        CHECK(decoded.rackTrackChannels[0][3] == 16u);
        CHECK(decoded.rackTrackChannels[0][4] == 16u);
        for (std::size_t t = 5; t < base::kTracks; ++t)
            CHECK(decoded.rackTrackChannels[0][t] == static_cast<std::uint8_t>(legacy[t]));

        // Passing the decoded port through sanitizeProject clamps and mirrors legacy channels[] too.
        auto proj = model::newProject();
        proj->midi.input = decoded;
        services::store::DecodeReport sanReport;
        services::store::sanitizeProject(*proj, sanReport);
        CHECK(hasWarningContaining(sanReport, "midi.input.channels[0]"));
        CHECK(hasWarningContaining(sanReport, "midi.input.channels[3]"));
        CHECK(hasWarningContaining(sanReport, "midi.input.channels[4]"));
        for (std::size_t t = 0; t < base::kTracks; ++t)
            CHECK(proj->midi.input.channels[t] == static_cast<int>(proj->midi.input.rackTrackChannels[0][t]));
    }

    SECTION("decodeStruct<MidiPortSettings>: hasRackTrackChannels && !hasLegacyChannels clamps and mirrors Rack 0")
    {
        auto rack0 = model::kDefaultRackTrackChannels[0];
        rack0[0] = 0u;
        rack0[1] = 25u;
        rack0[2] = 200u;
        rack0[3] = 16u;

        auto rack5 = model::kDefaultRackTrackChannels[5];
        rack5[0] = 255u;
        rack5[1] = 17u;
        rack5[2] = 0u;

        services::store::cbor::Value table(services::store::cbor::Map{});
        table.map().emplace_back(0, makeByteRowArray(rack0));
        table.map().emplace_back(5, makeByteRowArray(rack5));

        services::store::cbor::Value doc(services::store::cbor::Map{});
        doc.map().emplace_back(kMidiRackTrackChannelsTag, std::move(table));

        services::store::DecodeReport report;
        const auto decoded = decodeMidiPort(doc, report);
        CHECK(decoded.rackTrackChannels[0][0] == 0u);
        CHECK(decoded.rackTrackChannels[0][1] == 16u);
        CHECK(decoded.rackTrackChannels[0][2] == 16u);
        CHECK(decoded.rackTrackChannels[0][3] == 16u);
        CHECK(decoded.rackTrackChannels[5][0] == 16u);
        CHECK(decoded.rackTrackChannels[5][1] == 16u);
        CHECK(decoded.rackTrackChannels[5][2] == 0u);
        for (std::size_t t = 0; t < base::kTracks; ++t)
            CHECK(decoded.channels[t] == static_cast<int>(decoded.rackTrackChannels[0][t]));
    }

    SECTION("decodeStruct<MidiPortSettings>: both present reconciles legacy promote vs Rack 0 precedence")
    {
        // Legacy non-default + Rack 0 default -> legacy promotes into Rack 0 (both clamped first), Rack 9 clamped.
        {
            auto legacy = model::kDefaultChannels;
            legacy[0] = -5;
            legacy[1] = 99;
            legacy[2] = 11;

            auto rack9 = model::kDefaultRackTrackChannels[9];
            rack9[0] = 200u;
            rack9[1] = 17u;

            services::store::cbor::Value table(services::store::cbor::Map{});
            table.map().emplace_back(0, makeByteRowArray(model::kDefaultRackTrackChannels[0]));
            table.map().emplace_back(9, makeByteRowArray(rack9));

            services::store::cbor::Value doc(services::store::cbor::Map{});
            doc.map().emplace_back(kMidiChannelsTag, makeChannelsArray(legacy));
            doc.map().emplace_back(kMidiRackTrackChannelsTag, std::move(table));

            services::store::DecodeReport report;
            const auto decoded = decodeMidiPort(doc, report);
            CHECK(decoded.rackTrackChannels[0][0] == 0u);
            CHECK(decoded.rackTrackChannels[0][1] == 16u);
            CHECK(decoded.rackTrackChannels[0][2] == 11u);
            CHECK(decoded.rackTrackChannels[9][0] == 16u);
            CHECK(decoded.rackTrackChannels[9][1] == 16u);
            for (std::size_t t = 0; t < base::kTracks; ++t)
                CHECK(decoded.channels[t] == static_cast<int>(decoded.rackTrackChannels[0][t]));
        }

        // Legacy non-default + Rack 0 non-default (with out-of-range 200) -> Rack 0 wins and mirrors into channels.
        {
            std::array<int, base::kTracks> legacy{};
            legacy.fill(5);

            auto rack0 = model::kDefaultRackTrackChannels[0];
            rack0[0] = 0u;
            rack0[1] = 200u;
            rack0[2] = 12u;

            auto rack14 = model::kDefaultRackTrackChannels[14];
            rack14[0] = 250u;
            rack14[1] = 18u;

            services::store::cbor::Value table(services::store::cbor::Map{});
            table.map().emplace_back(0, makeByteRowArray(rack0));
            table.map().emplace_back(14, makeByteRowArray(rack14));

            services::store::cbor::Value doc(services::store::cbor::Map{});
            doc.map().emplace_back(kMidiChannelsTag, makeChannelsArray(legacy));
            doc.map().emplace_back(kMidiRackTrackChannelsTag, std::move(table));

            services::store::DecodeReport report;
            const auto decoded = decodeMidiPort(doc, report);
            CHECK(decoded.rackTrackChannels[0][0] == 0u);
            CHECK(decoded.rackTrackChannels[0][1] == 16u);
            CHECK(decoded.rackTrackChannels[0][2] == 12u);
            CHECK(decoded.rackTrackChannels[14][0] == 16u);
            CHECK(decoded.rackTrackChannels[14][1] == 16u);
            for (std::size_t t = 0; t < base::kTracks; ++t)
                CHECK(decoded.channels[t] == static_cast<int>(decoded.rackTrackChannels[0][t]));
        }

        // Legacy default + Rack 0 non-default -> Rack 0 wins and mirrors into channels.
        {
            auto rack0 = model::kDefaultRackTrackChannels[0];
            rack0[0] = 8u;
            rack0[1] = 0u;

            services::store::cbor::Value table(services::store::cbor::Map{});
            table.map().emplace_back(0, makeByteRowArray(rack0));

            services::store::cbor::Value doc(services::store::cbor::Map{});
            doc.map().emplace_back(kMidiChannelsTag, makeChannelsArray(model::kDefaultChannels));
            doc.map().emplace_back(kMidiRackTrackChannelsTag, std::move(table));

            services::store::DecodeReport report;
            const auto decoded = decodeMidiPort(doc, report);
            CHECK(decoded.rackTrackChannels[0][0] == 8u);
            CHECK(decoded.rackTrackChannels[0][1] == 0u);
            CHECK(decoded.channels[0] == 8);
            CHECK(decoded.channels[1] == 0);
        }
    }

    SECTION("sanitizeProject repairs midi.input, midi.output, and track.lfo and warns on out-of-range fields")
    {
        auto proj = model::newProject();

        // midi.input: default Rack 0 + non-default legacy (negative & >16) promotes; Rack 6 clamped.
        proj->midi.input.channels[0] = -5;
        proj->midi.input.channels[1] = 99;
        proj->midi.input.channels[2] = 7;
        proj->midi.input.rackTrackChannels[6][0] = 25u;
        proj->midi.input.rackTrackChannels[6][1] = 255u;

        // midi.output: non-default Rack 0 (with out-of-range 200) + non-default legacy -> Rack 0 wins; Rack 15 clamped.
        proj->midi.output.channels[0] = -3;
        proj->midi.output.channels[1] = 55;
        proj->midi.output.rackTrackChannels[0][0] = 200u;
        proj->midi.output.rackTrackChannels[0][1] = 0u;
        proj->midi.output.rackTrackChannels[15][0] = 17u;
        proj->midi.output.rackTrackChannels[15][1] = 255u;

        // Track 0 LFO: all targets empty + legacy destination + high depth -> promotes clamped to 100.
        auto& lfo0 = proj->scenes[0].tracks[0].lfo;
        lfo0.destination = "filter.cutoff";
        lfo0.depth = 150;

        // Track 1 LFO: all targets empty + legacy destination + low depth -> promotes clamped to -100.
        auto& lfo1 = proj->scenes[0].tracks[1].lfo;
        lfo1.destination = "pitch";
        lfo1.depth = -150;

        // Track 2 LFO: targets[0] populated with OOB depth/fxUnit + stale legacy destination.
        auto& lfo2 = proj->scenes[0].tracks[2].lfo;
        lfo2.destination = "stale.dest";
        lfo2.targets[0].destination = "pan";
        lfo2.targets[0].depth = 120;
        lfo2.targets[0].fxUnit = 5u;

        // Track 3 LFO: targets[0] empty, targets[1] populated with OOB negative depth/fxUnit blocks promotion.
        auto& lfo3 = proj->scenes[0].tracks[3].lfo;
        lfo3.destination = "filter.cutoff";
        lfo3.targets[0].destination.clear();
        lfo3.targets[1].destination = "amp.level";
        lfo3.targets[1].depth = -120;
        lfo3.targets[1].fxUnit = 9u;

        services::store::DecodeReport report;
        services::store::sanitizeProject(*proj, report);

        CHECK(hasWarningContaining(report, "midi.input.channels[0]"));
        CHECK(hasWarningContaining(report, "midi.input.channels[1]"));
        CHECK(hasWarningContaining(report, "midi.input.rackTrackChannels[6][0]"));
        CHECK(hasWarningContaining(report, "midi.input.rackTrackChannels[6][1]"));
        CHECK(proj->midi.input.rackTrackChannels[0][0] == 0u);
        CHECK(proj->midi.input.rackTrackChannels[0][1] == 16u);
        CHECK(proj->midi.input.rackTrackChannels[0][2] == 7u);
        CHECK(proj->midi.input.rackTrackChannels[6][0] == 16u);
        CHECK(proj->midi.input.rackTrackChannels[6][1] == 16u);
        for (std::size_t t = 0; t < base::kTracks; ++t)
            CHECK(proj->midi.input.channels[t] == static_cast<int>(proj->midi.input.rackTrackChannels[0][t]));

        CHECK(hasWarningContaining(report, "midi.output.channels[0]"));
        CHECK(hasWarningContaining(report, "midi.output.channels[1]"));
        CHECK(hasWarningContaining(report, "midi.output.rackTrackChannels[0][0]"));
        CHECK(hasWarningContaining(report, "midi.output.rackTrackChannels[15][0]"));
        CHECK(hasWarningContaining(report, "midi.output.rackTrackChannels[15][1]"));
        CHECK(proj->midi.output.rackTrackChannels[0][0] == 16u);
        CHECK(proj->midi.output.rackTrackChannels[0][1] == 0u);
        CHECK(proj->midi.output.rackTrackChannels[15][0] == 16u);
        CHECK(proj->midi.output.rackTrackChannels[15][1] == 16u);
        for (std::size_t t = 0; t < base::kTracks; ++t)
            CHECK(proj->midi.output.channels[t] == static_cast<int>(proj->midi.output.rackTrackChannels[0][t]));

        CHECK(lfo0.targets[0].destination == "filter.cutoff");
        CHECK(lfo0.targets[0].depth == 100);
        CHECK(lfo0.destination == "filter.cutoff");

        CHECK(lfo1.targets[0].destination == "pitch");
        CHECK(lfo1.targets[0].depth == -100);
        CHECK(lfo1.destination == "pitch");

        CHECK(hasWarningContaining(report, "scenes[0].tracks[2].lfo.targets[0].depth"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[2].lfo.targets[0].fxUnit"));
        CHECK(lfo2.targets[0].destination == "pan");
        CHECK(lfo2.targets[0].depth == 100);
        CHECK(lfo2.targets[0].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));
        CHECK(lfo2.destination == "pan");

        CHECK(hasWarningContaining(report, "scenes[0].tracks[3].lfo.targets[1].depth"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[3].lfo.targets[1].fxUnit"));
        CHECK(lfo3.targets[0].destination.empty());
        CHECK(lfo3.destination.empty());
        CHECK(lfo3.targets[1].destination == "amp.level");
        CHECK(lfo3.targets[1].depth == -100);
        CHECK(lfo3.targets[1].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));

        // Full encode -> decode -> sanitizeProject round-trip is idempotent with zero warnings.
        services::store::DecodeReport rt1Report;
        auto rt1 = roundTripProject(*proj, rt1Report);
        CHECK(rt1Report.warnings.empty());
        CHECK(rt1->midi == proj->midi);
        CHECK(rt1->scenes[0].tracks[0].lfo == lfo0);
        CHECK(rt1->scenes[0].tracks[1].lfo == lfo1);
        CHECK(rt1->scenes[0].tracks[2].lfo == lfo2);
        CHECK(rt1->scenes[0].tracks[3].lfo == lfo3);

        services::store::DecodeReport rt2Report;
        auto rt2 = roundTripProject(*rt1, rt2Report);
        CHECK(rt2Report.warnings.empty());
        CHECK(*rt2 == *rt1);
    }
}
