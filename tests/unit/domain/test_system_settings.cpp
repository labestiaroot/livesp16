// The project-stored UTILITY settings (domain/SystemSettings): MIDI switches and channel maps, the touch strip's user
// sets and PITCH RANGE through the bus, each one undo step, coalescing on the same value (SET-002, RIB-004).
#include "domain/SystemSettings.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace sys = domain::system;

TEST_CASE("system settings: MIDI switches and channels are undoable project edits")
{
    edit::CommandBus bus;
    const auto& p = bus.project();
    REQUIRE(p.midi.input.clock);
    CHECK(sys::setMidiValue(bus, {false, sys::MidiField::Clock, 0}, 0));
    CHECK_FALSE(p.midi.input.clock);
    CHECK_FALSE(sys::setMidiValue(bus, {false, sys::MidiField::Clock, 0}, 0)); // no change, no command
    CHECK(bus.undo());
    CHECK(p.midi.input.clock);

    // An encoder turned through channels: one undo step back to the start.
    for (int ch = 4; ch <= 9; ++ch)
        sys::setMidiValue(bus, {false, sys::MidiField::Channel, 2}, ch);
    CHECK(p.midi.input.channels[2] == 9);
    CHECK(bus.undo());
    CHECK(p.midi.input.channels[2] == 3);

    // IN accepts OFF (0), OUT does not (A p.48).
    sys::setMidiValue(bus, {false, sys::MidiField::Channel, 0}, -5);
    CHECK(p.midi.input.channels[0] == 0);
    sys::setMidiValue(bus, {true, sys::MidiField::Channel, 0}, 0);
    CHECK(p.midi.output.channels[0] == 1);
    sys::setMidiValue(bus, {true, sys::MidiField::Channel, 5}, 40);
    CHECK(p.midi.output.channels[5] == 16);

    // CHANNEL MAPPING RESET: one step, the other direction untouched.
    sys::setMidiValue(bus, {false, sys::MidiField::Channel, 7}, 1);
    CHECK(sys::resetMidiChannels(bus, false));
    CHECK(p.midi.input.channels == model::kDefaultChannels);
    CHECK(p.midi.output.channels[5] == 16);
    CHECK_FALSE(sys::resetMidiChannels(bus, false));
    CHECK(bus.undo());
    CHECK(p.midi.input.channels[7] == 1);
    CHECK(p.midi.input.channels[0] == 0);
}

TEST_CASE("system settings: the UTILITY keys of the project")
{
    edit::CommandBus bus;
    CHECK(sys::isProjectSetting("midi.in.noteCc"));
    CHECK(sys::isProjectSetting("ribbon.userTop"));
    CHECK_FALSE(sys::isProjectSetting("midi.syncSource"));
    CHECK(sys::projectSetting(bus.project(), "midi.out.channel", 3).value() == 4.0f);
    CHECK(sys::setProjectSetting(bus, "midi.out.songPosition", 0, 0.0f));
    CHECK_FALSE(bus.project().midi.output.songPosition);
    CHECK(sys::projectSetting(bus.project(), "midi.out.songPosition", 0).value() == 0.0f);
    CHECK_FALSE(sys::setProjectSetting(bus, "pads.velocity", 0, 1.0f));
    CHECK_FALSE(sys::projectSetting(bus.project(), "pads.velocity", 0).has_value());
}

TEST_CASE("system settings: touch strip user sets")
{
    edit::CommandBus bus;
    const auto& p = bus.project();
    CHECK(sys::ribbonItems(p, 0) == 0);
    // A place past the end appends.
    CHECK(sys::assignRibbonItem(bus, 0, 5, "playback.pitch"));
    CHECK(p.ribbon.user[0][0].target == "playback.pitch");
    CHECK(sys::assignRibbonItem(bus, 0, 1, "filter.cutoff"));
    CHECK(sys::assignRibbonItem(bus, 0, 2, "amp.level"));
    CHECK(sys::ribbonItems(p, 0) == 3);
    CHECK_FALSE(sys::assignRibbonItem(bus, 0, 1, "filter.cutoff")); // already there

    // BOTTOM / TOP VALUE: coalesced, clamped, only on places in use; reached by key with scope set × 8 + place.
    CHECK(sys::setProjectSetting(bus, "ribbon.userTop", 1, 0.7f));
    sys::setRibbonRange(bus, 0, 1, true, 0.5);
    sys::setRibbonRange(bus, 0, 1, false, -3.0);
    CHECK(p.ribbon.user[0][1].top == 0.5);
    CHECK(p.ribbon.user[0][1].bottom == 0.0);
    CHECK_FALSE(sys::setRibbonRange(bus, 0, 6, true, 0.2));
    sys::setRibbonRange(bus, 0, 1, false, 0.25);
    CHECK(sys::projectSetting(p, "ribbon.userBottom", 1).value() == 0.25f);
    CHECK(bus.undo()); // the bottom
    CHECK(p.ribbon.user[0][1].bottom == 0.0);
    CHECK(bus.undo()); // the top, one step for both turns
    CHECK(p.ribbon.user[0][1].top == 1.0);

    // DELETE: the later items move up; one undo step brings it back.
    CHECK(sys::deleteRibbonItem(bus, 0, 0));
    CHECK(p.ribbon.user[0][0].target == "filter.cutoff");
    CHECK(p.ribbon.user[0][1].target == "amp.level");
    CHECK(p.ribbon.user[0][2].target.empty());
    CHECK_FALSE(sys::deleteRibbonItem(bus, 0, 2));
    CHECK(bus.undo());
    CHECK(p.ribbon.user[0][0].target == "playback.pitch");
    CHECK(sys::assignRibbonItem(bus, 0, 1, "")); // an empty target deletes
    CHECK(sys::ribbonItems(p, 0) == 2);
    CHECK(sys::ribbonItems(p, 1) == 0);

    // PITCH RANGE: one step.
    CHECK(sys::setPitchRange(bus, -1200, 1200));
    CHECK(p.ribbon.pitchTopCents == 1200);
    CHECK(p.ribbon.pitchBottomCents == -1200);
    CHECK(bus.undo());
    CHECK(p.ribbon.pitchTopCents == 200);
    CHECK(p.ribbon.pitchBottomCents == -200);
}
