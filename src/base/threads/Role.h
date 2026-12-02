// Thread roles (plan §7.1). Every long-lived thread of the program has one; the platform's ThreadMap says what
// scheduling each role gets on that platform, and base::threads::spawn applies it before the thread does any work.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace base::threads
{
enum class Role : std::uint8_t
{
    Ui,       // main loop, domain, viewmodels
    Render,   // GL submit + present / soft raster
    Worker,   // library scan, decode, import, SceneImage build, save, render-to-disk
    Audio,    // the master device's period loop; runs the engine
    Dsp,      // fork-join helper: renders a partition of the tracks each block
    Stream,   // sample prefetch
    Recorder, // live-sampling disk writer
    Clock,    // MIDI clock out
    MidiIn,   // one per MIDI input: read, parse, stamp
    Panel,    // the unit's panel link (pad fast path)
    UsbAudio, // one per secondary audio device
    MidiOut,  // one per MIDI output: deadline writer
    Strip,    // touch strip reader
    DevMgr,   // audio device manager
    Hotplug,  // hot-plug listener
    Pdjl,     // PRO DJ LINK
    Watchdog, // heartbeat monitor
    BeatSync, // AUDIO IN sync: the input's beat tracker (app/AudioBeatSync)
    Count
};

inline constexpr std::size_t kRoleCount = static_cast<std::size_t>(Role::Count);

inline constexpr std::array<std::string_view, kRoleCount> kRoleNames {
    "ui",       "render",    "worker",  "audio",    "dsp",    "stream",  "recorder", "clock",   "midi_in",
    "panel",    "usb_audio", "midi_out", "strip",   "devmgr", "hotplug", "pdjl",     "watchdog", "beat_sync"};

constexpr std::string_view roleName(Role r) noexcept { return kRoleNames[static_cast<std::size_t>(r)]; }

constexpr std::optional<Role> roleFromName(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < kRoleCount; ++i)
        if (kRoleNames[i] == name)
            return static_cast<Role>(i);
    return std::nullopt;
}

// Roles whose threads run DSP: denormals are flushed to zero on them.
constexpr bool runsDsp(Role r) noexcept
{
    return r == Role::Audio || r == Role::Dsp || r == Role::UsbAudio ||
           r == Role::Stream || r == Role::Recorder || r == Role::BeatSync;
}
} // namespace base::threads
