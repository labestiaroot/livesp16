// services::store RibbonItem CBOR persistence: tags 4..9 round-trip, legacy without
// 4..9 loads with defaults, warnings/unknown handling. Runtime codec only.
#include "model/Project.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

using services::store::DecodeReport;
using services::store::fromCbor;
using services::store::toCbor;
namespace cbor = services::store::cbor;

TEST_CASE("ribbon.services: RibbonSettings with extended items round-trips", "[services][ribbon][cbor]")
{
    model::RibbonSettings src;
    auto& u0 = src.user[0][0];
    u0.target = "clap.track.9";
    u0.kind = 1;
    u0.clapId = 9;
    u0.flags = 1u;
    auto& u1 = src.user[1][3];
    u1.target = "midi.cc.10";
    u1.kind = 3;
    u1.ccNo = 10;
    u1.flags = 2u;
    const auto bytes = cbor::encode(toCbor(src));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    model::RibbonSettings back;
    DecodeReport report;
    fromCbor(decoded.value(), back, report, "ribbon");
    CHECK(report.warnings.empty());
    CHECK(back == src);
    CHECK(cbor::encode(toCbor(back)) == bytes);
}

TEST_CASE("ribbon.services: legacy RibbonSettings without extended tags", "[services][ribbon][legacy]")
{
    // Only USER targets (tag 1 of each item) with top/bottom; kind etc. default to 0.
    cbor::Value legacy(cbor::Map {});
    // user[0][0] = {1: "playback.pitch", 2: 1.0, 3: 0.0}
    cbor::Value item(cbor::Map {});
    item.set(1, "playback.pitch");
    item.set(2, 1.0);
    item.set(3, 0.0);
    cbor::Value user0(cbor::Map {});
    user0.set(0, item);
    cbor::Value user(cbor::Map {});
    user.set(0, user0);
    legacy.set(1, user);
    model::RibbonSettings back;
    DecodeReport report;
    fromCbor(legacy, back, report, "ribbon");
    CHECK(back.user[0][0].target == "playback.pitch");
    CHECK(back.user[0][0].kind == 0);
    CHECK(back.user[0][0].clapId == 0);
}

namespace
{
model::RibbonItem makeNativeItem()
{
    model::RibbonItem it;
    it.target = "playback.pitch";
    it.top = 0.8;
    it.bottom = 0.2;
    it.kind = 0;
    return it;
}
model::RibbonItem makeClapTrackItem()
{
    model::RibbonItem it;
    it.target = "clap.track.42";
    it.top = 1.0;
    it.bottom = 0.0;
    it.kind = 1;
    it.clapId = 42;
    it.flags = 1u;
    return it;
}
model::RibbonItem makeClapFxItem()
{
    model::RibbonItem it;
    it.target = "clap.fx.100.7";
    it.top = 0.9;
    it.bottom = 0.1;
    it.kind = 2;
    it.clapId = 7;
    it.scope = 100;
    it.flags = 2u;
    return it;
}
model::RibbonItem makeMidiCcItem()
{
    model::RibbonItem it;
    it.target = "midi.cc.74";
    it.top = 1.0;
    it.bottom = 0.0;
    it.kind = 3;
    it.ccNo = 74;
    it.channel = 0;
    it.flags = 2u;
    return it;
}
} // namespace

TEST_CASE("ribbon.services: RibbonItem kinds round-trip with tags 4..9", "[services][ribbon][cbor]")
{
    // All tags 4..9 populated non-default must serialize under tags 4..9 explicitly.
    {
        model::RibbonItem full;
        full.target = "clap.fx.100.7";
        full.top = 0.9;
        full.bottom = 0.1;
        full.kind = 2;
        full.clapId = 7;
        full.scope = 100;
        full.ccNo = 74;
        full.channel = 5;
        full.flags = 3u;
        const auto v = toCbor(full);
        REQUIRE(v.isMap());
        for (int tag : {1, 2, 3, 4, 5, 6, 7, 8, 9})
            CHECK(v.find(tag) != nullptr);
        CHECK(v.find(4)->asInt() == 2);
        CHECK(v.find(5)->asInt() == 7);
        CHECK(v.find(6)->asInt() == 100);
        CHECK(v.find(7)->asInt() == 74);
        CHECK(v.find(8)->asInt() == 5);
        CHECK(v.find(9)->asInt() == 3);
        const auto bytes = cbor::encode(v);
        auto decoded = cbor::decode(bytes);
        REQUIRE(decoded.ok());
        model::RibbonItem back;
        DecodeReport report;
        fromCbor(decoded.value(), back, report, "ribbon");
        CHECK(report.warnings.empty());
        CHECK(back == full);
    }
    for (auto make : {makeNativeItem, makeClapTrackItem, makeClapFxItem, makeMidiCcItem})
    {
        const auto src = make();
        const auto v = toCbor(src);
        REQUIRE(v.isMap());
        if (src.kind != 0)
        {
            CHECK(v.find(4) != nullptr);
            CHECK(v.find(4)->asInt() == src.kind);
        }
        const auto bytes = cbor::encode(v);
        auto decoded = cbor::decode(bytes);
        REQUIRE(decoded.ok());
        model::RibbonItem back;
        DecodeReport report;
        fromCbor(decoded.value(), back, report, "ribbon");
        CHECK(report.warnings.empty());
        CHECK(back == src);
        CHECK(cbor::encode(toCbor(back)) == bytes);
    }
    {
        auto it = makeClapFxItem();
        it.scope = 173;
        model::RibbonItem back;
        DecodeReport report;
        fromCbor(toCbor(it), back, report);
        CHECK(back.scope == 173);
        CHECK(back == it);
    }
    for (int cc : {0, 119})
    {
        auto it = makeMidiCcItem();
        it.ccNo = static_cast<std::uint8_t>(cc);
        model::RibbonItem back;
        DecodeReport report;
        fromCbor(toCbor(it), back, report);
        CHECK(back.ccNo == cc);
    }
}

TEST_CASE("ribbon.services: RibbonItem legacy load without tags 4..9 keeps defaults and unknown tags",
          "[services][ribbon][legacy]")
{
    cbor::Value legacy(cbor::Map {});
    legacy.set(1, "playback.pitch");
    legacy.set(2, 0.8);
    legacy.set(3, 0.2);
    model::RibbonItem back;
    DecodeReport report;
    fromCbor(legacy, back, report, "ribbon");
    CHECK(report.warnings.empty());
    CHECK(back.target == "playback.pitch");
    CHECK(back.top == Catch::Approx(0.8));
    CHECK(back.bottom == Catch::Approx(0.2));
    CHECK(back.kind == 0);
    CHECK(back.clapId == 0);
    CHECK(back.scope == 0);
    CHECK(back.ccNo == 0);
    CHECK(back.channel == 0);
    CHECK(back.flags == 0);

    cbor::Value future = toCbor(makeClapTrackItem());
    future.set(99, 1234);
    model::RibbonItem withUnknown;
    DecodeReport rep2;
    fromCbor(future, withUnknown, rep2, "ribbon");
    CHECK(rep2.unknownFields == 1);
    CHECK(withUnknown.kind == 1);
    CHECK(withUnknown.clapId == 42);
}
