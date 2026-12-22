// PR-B3D Pass 2 QA (Services): ModelCodec CBOR round-trip, legacy migration, and clamping for
// Lfo 4-target array (tag 12) and XyFxState::targetRack (tag 19).
#include "model/Project.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <memory>
#include <string>

using namespace services::store;
namespace cbor = services::store::cbor;

namespace
{
cbor::Value makeTargetMap(const char* dest, long long depth, long long fxUnit, long long clapParamId)
{
    cbor::Value m(cbor::Map{});
    m.set(1, cbor::Value(std::string(dest)));
    m.set(2, cbor::Value(depth));
    m.set(3, cbor::Value(fxUnit));
    m.set(4, cbor::Value(clapParamId));
    return m;
}
} // namespace

TEST_CASE("b3d.codec.lfo 4-target Project CBOR round-trip", "[services][codec][b3d][lfo]")
{
    auto p = model::newProject();
    auto& lfo = p->scenes[1].tracks[2].lfo;
    lfo.targets[0] = model::LfoTarget{"track.volume", static_cast<std::int8_t>(100), 0, 0u, {}};
    lfo.targets[1] = model::LfoTarget{"fx3.p2", static_cast<std::int8_t>(-100), 2, 0u, {}};
    lfo.targets[2] = model::LfoTarget{"clap.fx:1:77", static_cast<std::int8_t>(-37), 1, 77u, {}};
    lfo.targets[3] = model::LfoTarget{"clap.inst:99", static_cast<std::int8_t>(0), 0, 99u, {}};

    DecodeReport report;
    const auto bytes = cbor::encode(toCbor(*p));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    auto back = std::make_unique<model::Project>();
    fromCbor(decoded.value(), *back, report);
    sanitizeProject(*back, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[1].tracks[2].lfo.targets == lfo.targets);
}

TEST_CASE("b3d.codec.lfo raw CBOR clamps depth/fxUnit with warnings", "[services][codec][b3d][lfo]")
{
    cbor::Value lfoMap(cbor::Map{});
    cbor::Value targets(cbor::Map{});
    targets.set(0, makeTargetMap("track.volume", -128, 3, 0));
    targets.set(1, makeTargetMap("track.pan", 127, 255, 0));
    targets.set(2, makeTargetMap("fx3.p1", -101, 2, 0));
    targets.set(3, makeTargetMap("clap.fx:0:7", 101, 0, 7));
    lfoMap.set(12, std::move(targets));

    const auto bytes = cbor::encode(lfoMap);
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());

    auto p = model::newProject();
    DecodeReport report;
    fromCbor(decoded.value(), p->scenes[0].tracks[0].lfo, report, "lfo");
    CHECK(report.warnings.empty());

    sanitizeProject(*p, report);
    const auto& t = p->scenes[0].tracks[0].lfo.targets;
    CHECK(t[0].depth == -100);
    CHECK(t[0].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));
    CHECK(t[1].depth == 100);
    CHECK(t[1].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));
    CHECK(t[2].depth == -100);
    CHECK(t[2].fxUnit == 2);
    CHECK(t[3].depth == 100);
    CHECK(t[3].fxUnit == 0);
    CHECK(t[3].clapParamId == 7u);
    CHECK(report.warnings.size() >= 6);
}

TEST_CASE("b3d.codec.lfo legacy migration and target precedence", "[services][codec][b3d][lfo]")
{
    // Legacy map ONLY tag 4 track.pan and tag 2 80 migrates into targets[0] via sanitizeProject.
    {
        cbor::Value lfoMap(cbor::Map{});
        lfoMap.set(4, cbor::Value(std::string("track.pan")));
        lfoMap.set(2, cbor::Value(80LL));
        const auto bytes = cbor::encode(lfoMap);
        auto decoded = cbor::decode(bytes);
        REQUIRE(decoded.ok());

        auto p = model::newProject();
        DecodeReport report;
        fromCbor(decoded.value(), p->scenes[0].tracks[0].lfo, report, "lfo");
        sanitizeProject(*p, report);
        const auto& lfo = p->scenes[0].tracks[0].lfo;
        CHECK(lfo.targets[0].destination == "track.pan");
        CHECK(lfo.targets[0].depth == 80);
        CHECK(lfo.targets[1].destination.empty());
        CHECK(lfo.targets[2].destination.empty());
        CHECK(lfo.targets[3].destination.empty());
    }

    // Legacy depth 127 clamps to 100 on migration.
    {
        cbor::Value lfoMap(cbor::Map{});
        lfoMap.set(4, cbor::Value(std::string("track.volume")));
        lfoMap.set(2, cbor::Value(127LL));
        auto p = model::newProject();
        DecodeReport report;
        fromCbor(lfoMap, p->scenes[0].tracks[0].lfo, report, "lfo");
        sanitizeProject(*p, report);
        CHECK(p->scenes[0].tracks[0].lfo.targets[0].destination == "track.volume");
        CHECK(p->scenes[0].tracks[0].lfo.targets[0].depth == 100);
    }

    // Populated targets[0] is not overwritten by legacy tags.
    {
        cbor::Value lfoMap(cbor::Map{});
        cbor::Value targets(cbor::Map{});
        targets.set(0, makeTargetMap("send.amountB", -25, 0, 0));
        lfoMap.set(12, std::move(targets));
        lfoMap.set(4, cbor::Value(std::string("track.pan")));
        lfoMap.set(2, cbor::Value(80LL));
        auto p = model::newProject();
        DecodeReport report;
        fromCbor(lfoMap, p->scenes[0].tracks[0].lfo, report, "lfo");
        sanitizeProject(*p, report);
        CHECK(p->scenes[0].tracks[0].lfo.targets[0].destination == "send.amountB");
        CHECK(p->scenes[0].tracks[0].lfo.targets[0].depth == -25);
    }
}

TEST_CASE("b3d.codec.xyfx tag 19 targetRack round-trip and clamping", "[services][codec][b3d][xyfx]")
{
    // Round-trip -1/0/15 directly on XyFxState (tag 19 omitted for default -1, present for 0/15).
    for (const int rack : {-1, 0, 15})
    {
        model::XyFxState src{};
        src.targetRack = static_cast<std::int8_t>(rack);
        const cbor::Value encoded = toCbor(src);
        CHECK((encoded.find(19) != nullptr) == (rack != -1));

        const auto bytes = cbor::encode(encoded);
        auto decoded = cbor::decode(bytes);
        REQUIRE(decoded.ok());
        model::XyFxState back{};
        DecodeReport report;
        fromCbor(decoded.value(), back, report, "xyFx");
        CHECK(report.warnings.empty());
        CHECK(back.targetRack == static_cast<std::int8_t>(rack));
    }

    // Missing tag 19 defaults to -1 with zero warnings.
    {
        cbor::Value xyMap(cbor::Map{});
        xyMap.set(1, cbor::Value(0LL));
        model::XyFxState out{};
        DecodeReport report;
        fromCbor(xyMap, out, report, "xyFx");
        CHECK(out.targetRack == -1);
        CHECK(report.warnings.empty());
    }

    // Raw CBOR tag 19 {-100, -2, 16, 127} clamps via sanitizeProject to {-1, -1, 15, 15} with warnings.
    for (const long long raw : {-100LL, -2LL, 16LL, 127LL})
    {
        cbor::Value map(cbor::Map{});
        map.set(19, cbor::Value(raw));
        const auto bytes = cbor::encode(map);
        auto decoded = cbor::decode(bytes);
        REQUIRE(decoded.ok());

        auto p = model::newProject();
        DecodeReport report;
        fromCbor(decoded.value(), p->xyFx, report, "xyFx");
        sanitizeProject(*p, report);
        const int expected = (raw < -1) ? -1 : 15;
        CHECK(p->xyFx.targetRack == static_cast<std::int8_t>(expected));
        CHECK_FALSE(report.warnings.empty());
    }
}
