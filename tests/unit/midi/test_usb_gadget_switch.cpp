// SPEC-MID-02: UsbMidiMode refuses g_mass_storage2 switch while hostConfigured()==true; switches cleanly when
// disconnected.
#if defined(__linux__)
#include "platform/common/midi/UsbMidiMode.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace platform::unitmidi;

TEST_CASE("midi: UsbMidiMode blocks gadget switch while USB host is configured and switches when disconnected",
          "[midi][mid02]")
{
    bool hostBusy = true;
    UsbGadget current = UsbGadget::Midi;
    std::vector<std::vector<std::string>> ranCommands;

    UsbMidiMode::Env env{
        .probe = [&] { return current; },
        .exists = [](const char*) { return true; },
        .hostAttached = [&] { return hostBusy; },
        .run =
            [&](const std::vector<std::string>& argv, const std::atomic<bool>&)
        {
            ranCommands.push_back(argv);
            return 0;
        },
        .log = [](const std::string&) {},
    };

    UsbMidiMode mode(std::move(env));
    std::string reason;

    // While hostAttached() == true, switching to g_mass_storage2 must fail safely without invoking script.
    CHECK_FALSE(mode.switchToMassStorage(reason));
    CHECK_FALSE(reason.empty());
    CHECK(ranCommands.empty());

    // Switching to MIDI from Storage while hostAttached() == true is also blocked to avoid yanking mounted disk.
    current = UsbGadget::Storage;
    reason.clear();
    CHECK_FALSE(mode.switchToMidi(reason));
    CHECK_FALSE(reason.empty());
    CHECK(ranCommands.empty());

    // Once host disconnects, switching to Storage runs usb_gadget.sh storage cleanly.
    hostBusy = false;
    current = UsbGadget::Midi;
    reason.clear();
    REQUIRE(mode.switchToMassStorage(reason));
    mode.wait();
    CHECK(mode.settled());
    REQUIRE(ranCommands.size() == 1);
    CHECK(ranCommands[0] == storageModeCommand(UsbGadget::Midi, true));

    // And back to MIDI when host is detached.
    current = UsbGadget::Storage;
    REQUIRE(mode.switchToMidi(reason));
    mode.wait();
    REQUIRE(ranCommands.size() == 2);
    CHECK(ranCommands[1] == midiModeCommand(UsbGadget::Storage, true));
}
#endif
