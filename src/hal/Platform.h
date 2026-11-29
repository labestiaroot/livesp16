// The platform: everything the program needs from the machine it runs on (plan §13). Exactly one implementation is
// compiled into a build (APP_PLATFORM: imx6 | linux | headless); app/ creates it with hal::createPlatform().
// Optional devices return null (a desktop has no Strip; headless has no Display unless asked for one).
#pragma once

#include "hal/Audio.h"
#include "hal/Board.h"
#include "hal/Clock.h"
#include "hal/Display.h"
#include "hal/Input.h"
#include "hal/Midi.h"
#include "hal/System.h"

#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace hal
{
// key=value settings the platform reads (freesp16.conf on the unit, the command line / config file on the desktop).
using PlatformSettings = std::map<std::string, std::string>;

class Platform
{
public:
    virtual ~Platform() = default;

    virtual std::string_view id() const noexcept = 0; // "imx6", "linux", "headless"
    virtual std::string describe() const = 0;         // one line for the log
    virtual Capabilities caps() const noexcept = 0;
    virtual const BoardProfile& board() const noexcept = 0;

    virtual Clock& clock() noexcept = 0;
    virtual AudioSystem& audio() noexcept = 0;
    virtual MidiSystem& midi() noexcept = 0;
    virtual Storage& storage() noexcept = 0;
    virtual Power& power() noexcept = 0;
    virtual Sensors& sensors() noexcept = 0;
    virtual SystemTuning& tuning() noexcept = 0;
    // The thread map every thread of the program is spawned with, the platform's own device threads included. Starts
    // as tuning().threadMap(); app/ passes it to tuning().apply() once before any thread starts.
    virtual base::threads::ThreadMap& threadMap() noexcept = 0;
    virtual Display* display() noexcept { return nullptr; }
    virtual TouchInput* touch() noexcept { return nullptr; }
    virtual Panel* panel() noexcept { return nullptr; }
    virtual Strip* strip() noexcept { return nullptr; }
    virtual Network* network() noexcept { return nullptr; }
    virtual KeyBindings* keyBindings() noexcept { return nullptr; } // KEYBOARD MAP (a desktop's keyboard)

    // UI thread, once per frame: window-system events (desktop), touch debounce … False when the user asked to quit
    // (window closed).
    virtual bool pumpEvents() { return true; }
};

base::Result<std::unique_ptr<Platform>> createPlatform(const PlatformSettings& settings);
} // namespace hal
