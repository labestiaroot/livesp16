// The sound cards the kernel lists in /proc/asound/cards, and what a USB audio interface among them offers per rate
// (/proc/asound/cardN/stream0). Ported from v1 platform/common/audio/AlsaCards; the stream parser now keeps each
// altsetting, because channel counts differ per rate (the AudioFuse: 14 ch up to 96 kHz, 10 ch at 176.4/192 kHz).
//
//   " 2 [USB            ]: USB-Audio - Scarlett 8i6 USB"
//   "                      Focusrite Scarlett 8i6 USB at usb-fsl-ehci.0-1.1, high speed"
//
// A card is addressed by its id (the bracketed name), never by its number: the number depends on the order cards
// came up in, the id does not. Two identical USB interfaces are told apart by name + usbid, then the USB path.
// Pure text parsing: no ALSA library, host-testable.
#pragma once

#include "hal/Audio.h"

#include <string>
#include <string_view>
#include <vector>

namespace platform::shared::linux_alsa
{
struct AlsaCard
{
    int index = -1;
    std::string id;       // "USB"
    std::string driver;   // "USB-Audio"
    std::string name;     // "Scarlett 8i6 USB"
    std::string longName; // "Focusrite Scarlett 8i6 USB at usb-fsl-ehci.0-1.1, high speed"
    bool usbAudio() const noexcept { return driver == "USB-Audio"; }
    std::string usbPath() const; // "usb-fsl-ehci.0-1.1" ("" = none)
};

// The cards of a /proc/asound/cards text, in listing order.
std::vector<AlsaCard> parseAlsaCards(std::string_view procAsoundCards);

// One altsetting of one direction of a USB stream.
struct UsbAltset
{
    unsigned channels = 0;
    std::string format;          // "S32_LE", "S24_3LE", …
    std::vector<unsigned> rates; // discrete rates
    bool continuous = false;     // "Rates: 8000 - 96000 (continuous)"
    unsigned minRate = 0, maxRate = 0;
    bool has(unsigned rate) const noexcept;
};

struct UsbStream
{
    std::vector<UsbAltset> playback, capture;
};
UsbStream parseUsbStream(std::string_view procStream0);

// Per rate in `candidates`: the most channels any altsetting offers there, in each direction (rates neither direction
// offers are left out).
std::vector<hal::RateLayout> rateLayouts(const UsbStream& stream, std::span<const unsigned> candidates);

// The usual engine-compatible rates to probe.
inline constexpr unsigned kCandidateRates[] = {44100, 48000, 88200, 96000, 176400, 192000};

// A /proc text file ("" when unreadable).
std::string readProcText(const std::string& path);
} // namespace platform::shared::linux_alsa
