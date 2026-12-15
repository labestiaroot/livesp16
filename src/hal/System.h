// Storage, power, sensors, network, system tuning and the platform's capabilities (plan §13).
#pragma once

#include "base/Result.h"
#include "base/os/Socket.h"
#include "base/threads/ThreadMap.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace hal
{
struct StoragePaths
{
    std::string data;    // projects, samples, rendered audio (the unit: <stick>/freesp16-data; desktop: XDG data)
    std::string config;  // machine settings, controller profiles
    std::string cache;   // plugin scan cache, waveform peaks
    std::string logs;
    std::string temp;
    std::string shared; // Plugins/, shared by every app on the stick (platform/shared/system/SharedFolder.h); "" = data
};

struct Volume
{
    std::string id;         // stable key
    std::string label;      // shown ("USB", "INTERNAL", the stick's label)
    std::string mountPoint;
    std::string fileSystem; // "vfat", "ext4", …
    bool removable = false;
    bool readOnly = false;
    bool system = false;    // hosts the boot menu / live data (USB STOP keeps it mounted)
};

class Storage
{
public:
    virtual ~Storage() = default;
    virtual StoragePaths paths() const = 0;
    virtual std::vector<Volume> volumes() = 0;
    virtual int changeHandle() const noexcept { return -1; }
    // USB STOP: flush and unmount so the volume can be removed safely (capability safeEject).
    virtual base::Result<void> eject(const std::string& /*volumeId*/)
    {
        return base::Result<void>::failure("Not available on this system");
    }
    // Flushes everything written so far to the media (before power-off).
    virtual void syncAll() noexcept {}
};

// The standby itself is no platform call: on the unit the boot menu that started the program switches it off once the
// program has saved and quit (app/StandbyHandoff.h), so nothing here can cut the power with the stick still mounted.
class Power
{
public:
    virtual ~Power() = default;
    // Silences every output at once (the unit: hardware mute; before a standby's exit, so the power cut is silent).
    // [any]
    virtual void muteOutputs(bool /*on*/) noexcept {}
    virtual void setScreenDimmed(bool /*on*/) {}
    // Keeps the desktop's screensaver / idle suspend away while playing.
    virtual void inhibitIdle(bool /*on*/) {}
    // Registers the audio-drain callback invoked before standby (RED-09 slave-first ALSA teardown on SP-16).
    virtual void setAudioDrain(std::function<void()> /*drainAudio*/) {}
    // Standalone Trap C shutdown when BOOTMENU_STANDBY_READY is absent (SP-16 only; refused elsewhere).
    virtual base::Result<void> enterStandbyStandalone()
    {
        return base::Result<void>::failure("Update Boot menu to enable safe power-off",
                                           "standalone standby is not available on this platform");
    }
};

class Sensors
{
public:
    virtual ~Sensors() = default;
    virtual std::optional<float> socTemperatureC() { return std::nullopt; }
    virtual std::optional<float> cpuFrequencyMHz(int /*core*/) { return std::nullopt; }
    // Passive read-only USB-A overcurrent fault check (GPIO 110 active-LOW; never opens /dev/gpiodrv).
    virtual bool usbOvercurrent() { return false; }
};

class Network
{
public:
    virtual ~Network() = default;
    virtual std::vector<base::os::NetInterface> interfaces() { return base::os::networkInterfaces(); }
};

struct TuningReport
{
    std::string text;           // one line per step, for DIAGNOSTICS and the log
    bool realtimeGranted = false;
    int realtimeLimit = 0;      // highest FIFO priority available
};

class SystemTuning
{
public:
    virtual ~SystemTuning() = default;
    virtual base::threads::ThreadMap threadMap() const = 0;
    // Process-wide tuning before threads start (affinity widening, IRQ placement, memory locking …). The map passed
    // in may be adjusted (priorities fitted to what is granted).
    virtual TuningReport apply(base::threads::ThreadMap& map) = 0;
    virtual void restore() noexcept {}
};

struct Capabilities
{
    bool keyboard = false;          // a computer keyboard is the panel (shortcuts shown)
    bool pointer = false;           // mouse/pen as touch
    bool lamps = false;             // panel LEDs
    bool analogLoop = false;        // hardware filter send/return
    bool touchCalibration = false;
    bool massStorage = false;       // MASS STORAGE MODE
    bool usbHost = false;           // USB audio/MIDI interfaces can be plugged
    bool hardwareMidiThru = false;
    bool multiDevice = false;       // more than one audio device at once (hybrid)
    bool standby = false;           // the POWER key and AUTO STANDBY switch the machine off (app/StandbyHandoff.h)
    bool backlight = false;         // LCD BRIGHTNESS
    bool safeEject = false;         // USB STOP
    bool network = false;           // PRO DJ LINK possible
};
} // namespace hal
