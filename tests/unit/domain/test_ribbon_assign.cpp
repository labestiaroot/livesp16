// domain::system::assignRibbonItem validation: rejects invalid kind/clap scope,
// ccNo>119, channel>16, NaN/Inf ranges; accepts Native/ClapTrack/ClapFx/MidiCc.
#include "domain/SystemSettings.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>

namespace sys = domain::system;

namespace
{
model::RibbonItem spec(std::uint8_t kind)
{
    model::RibbonItem s;
    s.target = "x";
    s.top = 1.0;
    s.bottom = 0.0;
    s.kind = kind;
    return s;
}
} // namespace

TEST_CASE("ribbon.domain: assignRibbonItem typed validation", "[domain][ribbon][assign]")
{
    edit::CommandBus bus;

    // Native catalogue.
    {
        auto s = spec(0);
        s.target = "playback.pitch";
        CHECK(sys::assignRibbonItem(bus, 0, 0, s));
        CHECK(bus.project().ribbon.user[0][0].target == "playback.pitch");
    }
    // ClapTrack valid.
    {
        auto s = spec(1);
        s.target = "clap.track.5";
        s.clapId = 5;
        s.flags = 1u;
        CHECK(sys::assignRibbonItem(bus, 0, 1, s));
        CHECK(bus.project().ribbon.user[0][1].clapId == 5);
    }
    // ClapFx valid scope 0..173.
    {
        auto s = spec(2);
        s.target = "clap.fx.10.3";
        s.clapId = 3;
        s.scope = 10;
        CHECK(sys::assignRibbonItem(bus, 0, 2, s));
        auto bad = s;
        bad.scope = 174;
        CHECK_FALSE(sys::assignRibbonItem(bus, 0, 3, bad));
        bad.scope = 999;
        CHECK_FALSE(sys::assignRibbonItem(bus, 0, 3, bad));
    }
    // MidiCc 0..119 valid, >119 rejected.
    {
        auto s = spec(3);
        s.target = "midi.cc.0";
        s.ccNo = 0;
        CHECK(sys::assignRibbonItem(bus, 1, 0, s));
        s.target = "midi.cc.119";
        s.ccNo = 119;
        CHECK(sys::assignRibbonItem(bus, 1, 1, s));
        auto bad = s;
        bad.target = "midi.cc.120";
        bad.ccNo = 120;
        CHECK_FALSE(sys::assignRibbonItem(bus, 1, 2, bad));
        // channel 0..16 valid, 17 rejected.
        auto ch = s;
        ch.channel = 16;
        CHECK(sys::assignRibbonItem(bus, 1, 2, ch));
        ch.channel = 17;
        CHECK_FALSE(sys::assignRibbonItem(bus, 1, 3, ch));
    }
    // kind >3 rejected.
    {
        auto s = spec(4);
        CHECK_FALSE(sys::assignRibbonItem(bus, 0, 4, s));
    }
    // NaN/Inf ranges rejected.
    {
        auto s = spec(1);
        s.target = "clap.track.1";
        s.top = std::numeric_limits<double>::quiet_NaN();
        CHECK_FALSE(sys::assignRibbonItem(bus, 0, 5, s));
        s.top = 1.0;
        s.bottom = std::numeric_limits<double>::infinity();
        CHECK_FALSE(sys::assignRibbonItem(bus, 0, 5, s));
        s.bottom = -std::numeric_limits<double>::infinity();
        CHECK_FALSE(sys::assignRibbonItem(bus, 0, 5, s));
    }
    // Empty target deletes (not rejected).
    {
        auto s = spec(0);
        s.target = "";
        // Place 0 in use: deletes and shifts.
        CHECK(sys::assignRibbonItem(bus, 0, 0, s));
    }
    // Undo restores.
    CHECK(bus.undo());
}
