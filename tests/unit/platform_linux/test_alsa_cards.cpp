// The sound card listing and USB stream parsing (platform/shared/linux/audio/AlsaCards.h) and the PCM sample formats
// (platform/shared/audio/PcmFormat.h; S24_LE ≠ S32_LE). Ported from v1 tests/unit/platform/test_usb_audio_cards.
#include "platform/shared/audio/PcmFormat.h"
#include "platform/shared/linux/audio/AlsaCards.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <string>

using namespace platform::shared;
using namespace platform::shared::linux_alsa;

namespace
{
// /proc/asound/cards of the SP-16 with a Focusrite Scarlett 8i6 behind a hub, plus a second interface.
const std::string kCards = " 0 [ak4458audio    ]: ak4458-audio - ak4458-audio\n"
                           "                      ak4458-audio\n"
                           " 1 [ak4452audio    ]: ak4452-audio - ak4452-audio\n"
                           "                      ak4452-audio\n"
                           " 2 [USB            ]: USB-Audio - Scarlett 8i6 USB\n"
                           "                      Focusrite Scarlett 8i6 USB at usb-fsl-ehci.0-1.1, high speed\n"
                           " 3 [gmidi          ]: PIONEER DJ TSP-1g_midi - g_midi\n"
                           "                      PIONEER DJ TSP-16 MIDI\n"
                           " 4 [USB_1          ]: USB-Audio - USB Audio CODEC\n"
                           "                      Burr-Brown from TI USB Audio CODEC at usb-fsl-ehci.0-1.3, full speed\n";

// stream0 as snd-usb-audio prints it (kernel 3.0 layout).
const std::string kScarlettStream = "Focusrite Scarlett 8i6 USB at usb-fsl-ehci.0-1.1, high speed : USB Audio\n"
                                    "\n"
                                    "Playback:\n"
                                    "  Status: Stop\n"
                                    "  Interface 1\n"
                                    "    Altset 1\n"
                                    "    Format: S32_LE\n"
                                    "    Channels: 6\n"
                                    "    Endpoint: 1 OUT (ASYNC)\n"
                                    "    Rates: 44100, 48000, 88200, 96000, 176400, 192000\n"
                                    "\n"
                                    "Capture:\n"
                                    "  Status: Stop\n"
                                    "  Interface 2\n"
                                    "    Altset 1\n"
                                    "    Format: S32_LE\n"
                                    "    Channels: 10\n"
                                    "    Endpoint: 2 IN (ASYNC)\n"
                                    "    Rates: 44100, 48000, 88200, 96000, 176400, 192000\n";
const std::string kCodecStream = "Burr-Brown from TI USB Audio CODEC at usb-fsl-ehci.0-1.3, full speed : USB Audio\n"
                                 "\n"
                                 "Playback:\n"
                                 "  Interface 2\n"
                                 "    Altset 1\n"
                                 "    Format: S16_LE\n"
                                 "    Channels: 2\n"
                                 "    Rates: 32000, 48000\n"
                                 "\n"
                                 "Capture:\n"
                                 "  Interface 3\n"
                                 "    Altset 1\n"
                                 "    Format: S16_LE\n"
                                 "    Channels: 1\n"
                                 "    Rates: 8000 - 48000 (continuous)\n"
                                 "    Altset 2\n"
                                 "    Format: S16_LE\n"
                                 "    Channels: 2\n"
                                 "    Rates: 8000 - 48000 (continuous)\n";
} // namespace

namespace
{
// An interface whose channel count depends on the rate (the AudioFuse pattern: fewer channels at 176.4/192 kHz).
const std::string kFuseStream = "Arturia AudioFuse at usb-0000:00:14.0-2, high speed : USB Audio\n"
                                "\n"
                                "Playback:\n"
                                "  Interface 1\n"
                                "    Altset 1\n"
                                "    Format: S24_3LE\n"
                                "    Channels: 14\n"
                                "    Rates: 44100, 48000, 88200, 96000\n"
                                "  Interface 1\n"
                                "    Altset 2\n"
                                "    Format: S24_3LE\n"
                                "    Channels: 10\n"
                                "    Rates: 176400, 192000\n";
} // namespace

TEST_CASE("alsa cards: the listing keeps each card's id, long name and USB path")
{
    const auto cards = parseAlsaCards(kCards);
    REQUIRE(cards.size() == 5);
    CHECK(cards[2].id == "USB");
    CHECK(cards[2].name == "Scarlett 8i6 USB");
    CHECK(cards[2].usbPath() == "usb-fsl-ehci.0-1.1");
    CHECK(cards[0].usbPath().empty());
    CHECK_FALSE(cards[3].usbAudio()); // the unit's own USB MIDI gadget is not an audio interface
    CHECK(cards[4].id == "USB_1");
    CHECK(parseAlsaCards("").empty());
}

TEST_CASE("alsa cards: stream0 keeps every altsetting")
{
    const auto s = parseUsbStream(kScarlettStream);
    REQUIRE(s.playback.size() == 1);
    REQUIRE(s.capture.size() == 1);
    CHECK(s.playback[0].channels == 6);
    CHECK(s.capture[0].channels == 10);
    CHECK(s.playback[0].format == "S32_LE");
    CHECK(s.playback[0].has(44100));
    CHECK_FALSE(s.playback[0].has(32000));

    const auto c = parseUsbStream(kCodecStream);
    REQUIRE(c.capture.size() == 2);
    CHECK(c.capture[1].channels == 2);
    CHECK(c.capture[1].continuous);
    CHECK(c.capture[1].has(44100));
    CHECK_FALSE(c.playback[0].has(44100));
    CHECK(parseUsbStream("").playback.empty());
}

TEST_CASE("alsa cards: rate layouts follow the altsettings per rate")
{
    const auto fuse = rateLayouts(parseUsbStream(kFuseStream), kCandidateRates);
    REQUIRE(fuse.size() == 6);
    CHECK(fuse[0].rate == 44100);
    CHECK(fuse[0].outputChannels == 14);
    CHECK(fuse[3].outputChannels == 14);
    CHECK(fuse[4].rate == 176400);
    CHECK(fuse[4].outputChannels == 10);
    CHECK(fuse[5].outputChannels == 10);
    CHECK(fuse[0].inputChannels == 0);
    CHECK(fuse[0].formats == std::vector<hal::SampleFormat> {hal::SampleFormat::S24_3LE});

    const auto codec = rateLayouts(parseUsbStream(kCodecStream), kCandidateRates);
    REQUIRE(codec.size() == 2); // 44.1 kHz (capture only) and 48 kHz
    CHECK(codec[0].rate == 44100);
    CHECK(codec[0].outputChannels == 0);
    CHECK(codec[0].inputChannels == 2);
    CHECK(codec[1].rate == 48000);
    CHECK(codec[1].outputChannels == 2);
}

TEST_CASE("pcm formats: S24_LE and S32_LE are read as what they are")
{
    // Half scale in each container.
    const std::int32_t s24 = 0x00400000;      // 2^22 in the low three bytes
    const std::int32_t s32 = 0x40000000;      // 2^30, MSB-aligned
    CHECK(fromS24(s24) == Catch::Approx(0.5f));
    CHECK(fromS32(s32) == Catch::Approx(0.5f));
    CHECK(fromS32(s24) == Catch::Approx(0.5f / 256.0f)); // the −48 dB mistake the review warns about
    // The S24 padding byte is ignored, the sign comes from bit 23.
    CHECK(fromS24(static_cast<std::int32_t>(0xFFC00000u)) == Catch::Approx(-0.5f));
    CHECK(fromS24(static_cast<std::int32_t>(0x00C00000u)) == Catch::Approx(-0.5f));
    CHECK(fromS24(static_cast<std::int32_t>(0x7F400000u)) == Catch::Approx(0.5f));
    CHECK(fromS24(toS24(-0.25f)) == Catch::Approx(-0.25f).margin(1e-6));
    CHECK(fromS32(toS32(0.75f)) == Catch::Approx(0.75f).margin(1e-6));
    CHECK(fromS32(toS32(1.5f)) <= 1.0f); // saturates

    // Channels 3 … 5 of a 6-channel S32 period → planar.
    std::int32_t raw[4 * 6];
    for (int f = 0; f < 4; ++f)
        for (int c = 0; c < 6; ++c)
            raw[f * 6 + c] = toS32(static_cast<float>(c) / 10.0f + static_cast<float>(f) / 100.0f);
    float a[4], b[4], c[4];
    float* dst[3] = {a, b, c};
    deinterleave(raw, PcmFormat::S32, 6, 3, 3, dst, 4);
    CHECK(a[0] == Catch::Approx(0.3f).margin(1e-6));
    CHECK(c[3] == Catch::Approx(0.53f).margin(1e-6));
    std::int16_t raw16[2 * 2] = {16384, -16384, 8192, -8192};
    float l[2], r[2];
    float* d16[2] = {l, r};
    deinterleave(raw16, PcmFormat::S16, 2, 0, 2, d16, 2);
    CHECK(l[0] == Catch::Approx(0.5f));
    CHECK(r[1] == Catch::Approx(-0.25f));
}
