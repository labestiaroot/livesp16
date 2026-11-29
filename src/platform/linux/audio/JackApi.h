// The part of libjack the JACK backend uses (plan §13.2, §15): loaded with dlopen at run time, so one binary runs on
// systems without JACK, and no JACK headers are needed to build. Works with jackd and with PipeWire's libjack (run
// under `pw-jack`, or point jack_library= at /usr/lib/<arch>/pipewire-0.3/jack/libjack.so.0).
//
// The declarations follow JACK's stable C ABI (jack/jack.h, jack/types.h, jack/midiport.h). Tests fill a JackApi with
// fakes instead of loading the library.
#pragma once

#include "base/Result.h"
#include "base/os/DynLib.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace platform::linux_desktop::jack
{
using nframes_t = std::uint32_t;
struct client_t;
struct port_t;

// jack_options_t / jack_status_t / JackPortFlags / jack_latency_callback_mode_t values.
inline constexpr int kNoStartServer = 0x01;
inline constexpr int kUseExactName = 0x02;
inline constexpr unsigned long kPortIsInput = 0x1;
inline constexpr unsigned long kPortIsOutput = 0x2;
inline constexpr unsigned long kPortIsPhysical = 0x4;
inline constexpr int kCaptureLatency = 0;
inline constexpr int kPlaybackLatency = 1;
inline constexpr const char* kAudioType = "32 bit float mono audio";
inline constexpr const char* kMidiType = "8 bit raw midi";

struct latency_range_t
{
    nframes_t min, max;
};

struct midi_event_t
{
    nframes_t time;
    std::size_t size;
    std::uint8_t* buffer;
};

using ProcessCallback = int (*)(nframes_t, void*);
using NframesCallback = int (*)(nframes_t, void*);
using XrunCallback = int (*)(void*);
using ShutdownCallback = void (*)(void*);
using MessageCallback = void (*)(const char*);

struct JackApi
{
    // Required.
    client_t* (*client_open)(const char* name, int options, int* status, ...) = nullptr;
    int (*client_close)(client_t*) = nullptr;
    char* (*get_client_name)(client_t*) = nullptr;
    nframes_t (*get_sample_rate)(client_t*) = nullptr;
    nframes_t (*get_buffer_size)(client_t*) = nullptr;
    port_t* (*port_register)(client_t*, const char* name, const char* type, unsigned long flags,
                             unsigned long bufferSize) = nullptr;
    void* (*port_get_buffer)(port_t*, nframes_t) = nullptr;
    const char* (*port_name)(const port_t*) = nullptr;
    int (*set_process_callback)(client_t*, ProcessCallback, void*) = nullptr;
    int (*set_buffer_size_callback)(client_t*, NframesCallback, void*) = nullptr;
    int (*set_sample_rate_callback)(client_t*, NframesCallback, void*) = nullptr;
    int (*set_xrun_callback)(client_t*, XrunCallback, void*) = nullptr;
    void (*on_shutdown)(client_t*, ShutdownCallback, void*) = nullptr;
    int (*activate)(client_t*) = nullptr;
    int (*deactivate)(client_t*) = nullptr;
    const char** (*get_ports)(client_t*, const char* namePattern, const char* typePattern,
                              unsigned long flags) = nullptr;
    int (*connect)(client_t*, const char* source, const char* destination) = nullptr;
    void (*free)(void*) = nullptr;
    // Optional (null when the library lacks them).
    void (*port_get_latency_range)(port_t*, int mode, latency_range_t*) = nullptr;
    void (*set_error_function)(MessageCallback) = nullptr;
    void (*set_info_function)(MessageCallback) = nullptr;
    std::uint32_t (*midi_get_event_count)(void* portBuffer) = nullptr;
    int (*midi_event_get)(midi_event_t*, void* portBuffer, std::uint32_t index) = nullptr;
    void (*midi_clear_buffer)(void* portBuffer) = nullptr;
    int (*midi_event_write)(void* portBuffer, nframes_t time, const std::uint8_t* data, std::size_t size) = nullptr;

    bool complete() const noexcept;      // every required function is there
    bool hasMidi() const noexcept;       // the four MIDI functions are there
    void silence() const noexcept;       // no libjack messages on stderr (a missing server is not an error here)
};

// Loads the library (`path` empty: "libjack.so.0") and resolves the functions. The DynLib keeps it loaded.
base::Result<JackApi> loadJack(base::os::DynLib& library, const std::string& path = {});
} // namespace platform::linux_desktop::jack
