// audio/RoutingMatrix: input references (keyed and legacy), the v1 default output map per interface, stored maps,
// and the per-device BridgeRoute with its channel masks.
#include "audio/RoutingMatrix.h"
#include "model/InputCodes.h"

#include <catch_amalgamated.hpp>

using audio::formatInputRef;
using audio::parseInputRef;
using audio::RoutingMatrix;
using engine::OutPort;

static_assert(audio::kEngineUsbFirst == model::input::kInUsbFirst);
static_assert(audio::kEngineUsbInputs == model::input::kMaxUsbInputs);

TEST_CASE("routing: input references round-trip, the key may contain ':'", "[audio][routing]")
{
    const auto a = parseInputRef("usb:AudioFuse|1c75:af02:3-4");
    REQUIRE(a.has_value());
    CHECK(a->device == "AudioFuse|1c75:af02");
    CHECK(a->first == 3);
    CHECK(a->last == 4);
    CHECK(formatInputRef(*a) == "usb:AudioFuse|1c75:af02:3-4");
    const auto mono = parseInputRef("usb:AudioFuse|1c75:af02:7");
    REQUIRE(mono.has_value());
    CHECK(mono->first == 7);
    CHECK(mono->last == 7);
    const auto legacy = parseInputRef("usb:3-4"); // the current interface
    REQUIRE(legacy.has_value());
    CHECK(legacy->device.empty());
    CHECK(formatInputRef(*legacy) == "usb:3-4");
    CHECK_FALSE(parseInputRef("usb:3-5").has_value()); // not a pair
    CHECK_FALSE(parseInputRef("usb:x:0").has_value());
    CHECK_FALSE(parseInputRef("line").has_value());
    CHECK_FALSE(parseInputRef("usb::3").has_value());
}

TEST_CASE("routing: the v1 default output map, as far as the interface has channels", "[audio][routing]")
{
    RoutingMatrix m;
    const auto r = m.routeFor("usb:Duo|1234:0001", false, 0, 2, 4);
    CHECK(r.outputs[0].engineOutput == 0); // USB 1/2 = MAIN L/R
    CHECK(r.outputs[1].engineOutput == 1);
    CHECK(r.outputs[2].engineOutput == 2); // USB 3/4 = OUT 3-4
    CHECK(r.outputs[3].engineOutput == 3);
    CHECK(r.outputs[4].engineOutput == -1); // the device has no 5/6
    CHECK(r.outputMask() == 0xF);
    CHECK(r.inputCount == 0); // not the current interface: no engine inputs
    const auto fuse = m.routeFor("usb:AudioFuse", false, 0, 18, 18);
    CHECK(fuse.outputMask() == 0xFF); // MAIN, 3-4, 5-6, 7-8; never PHONES or the filter send by default
}

TEST_CASE("routing: stored maps per interface and the routed inputs", "[audio][routing]")
{
    RoutingMatrix m;
    m.setOutputs("usb:AudioFuse", OutPort::Main, {{9, 10, 0.5f}});
    m.setOutputs("usb:AudioFuse", OutPort::Phones, {{1, 2}});
    CHECK(m.hasOutputMap("usb:AudioFuse"));
    const auto r = m.routeFor("usb:AudioFuse", true, 0b1100, 18, 18); // USB 3 and 4 are used
    CHECK(r.outputs[8].engineOutput == 0);
    CHECK(r.outputs[8].gain == 0.5f);
    CHECK(r.outputs[9].engineOutput == 1);
    CHECK(r.outputs[0].engineOutput == 2 * static_cast<int>(OutPort::Phones));
    CHECK(r.outputs[2].engineOutput == -1); // a stored map replaces the default entirely
    REQUIRE(r.inputCount == 2);
    CHECK(r.inputs[0].deviceChannel == 2);
    CHECK(r.inputs[0].engineInput == model::input::kInUsbFirst + 2);
    CHECK(r.inputs[1].deviceChannel == 3);
    // A used input beyond what the device has is skipped (absent: the project keeps its routing).
    const auto small = m.routeFor("usb:Duo", true, 0b1100, 2, 2);
    CHECK(small.inputCount == 0);
}
