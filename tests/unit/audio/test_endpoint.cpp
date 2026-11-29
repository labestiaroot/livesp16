// audio/Endpoint: rate first (44.1 > 88.2 > 48 > 96, high rates only when asked), then the channels and the format
// the device offers at that rate. The AudioFuse model: 18 in / 18 out at 44.1–96 kHz, 10 / 10 at 176.4/192 kHz,
// S24_3LE only (an altsetting per rate group).
#include "audio/Endpoint.h"

#include <catch_amalgamated.hpp>

using audio::chooseEndpoint;
using audio::EndpointPolicy;
using hal::SampleFormat;

namespace
{
hal::AudioDeviceInfo audioFuse()
{
    hal::AudioDeviceInfo d;
    d.id = "usb:AudioFuse|1c75:af02";
    d.name = "AudioFuse";
    d.kind = hal::AudioDeviceKind::Usb;
    for (const double r : {44100.0, 48000.0, 88200.0, 96000.0})
        d.layouts.push_back({r, 18, 18, {SampleFormat::S24_3LE}});
    for (const double r : {176400.0, 192000.0})
        d.layouts.push_back({r, 10, 10, {SampleFormat::S24_3LE}});
    return d;
}
} // namespace

TEST_CASE("endpoint: the AudioFuse opens at 44.1 kHz with all 18 channels, S24_3LE", "[audio][endpoint]")
{
    const auto e = chooseEndpoint(audioFuse());
    REQUIRE(e.has_value());
    CHECK(e->request.rate == 44100.0);
    CHECK(e->inputChannels == 18);
    CHECK(e->outputChannels == 18);
    CHECK(e->format == SampleFormat::S24_3LE);
    CHECK(e->request.periodFrames == 128);
    CHECK(e->request.periods == 4);
    CHECK(e->request.id == "usb:AudioFuse|1c75:af02");
    CHECK(e->request.secondary); // its own period thread (Role::UsbAudio)
}

TEST_CASE("endpoint: the rate order, one rate per attempt", "[audio][endpoint]")
{
    auto d = audioFuse();
    EndpointPolicy p;
    p.excludeRate = 44100.0; // 44.1 failed last time
    CHECK(chooseEndpoint(d, p)->request.rate == 88200.0);
    p.excludeRate = 0.0;
    d.layouts.erase(d.layouts.begin()); // no 44.1
    CHECK(chooseEndpoint(d, p)->request.rate == 88200.0);
    d.layouts = {{48000.0, 2, 2, {SampleFormat::S16, SampleFormat::S24_3LE}}, {96000.0, 2, 2, {}}};
    const auto e = chooseEndpoint(d, p);
    CHECK(e->request.rate == 48000.0);
    CHECK(e->format == SampleFormat::S24_3LE); // 24-bit packed before 16-bit
}

TEST_CASE("endpoint: 176.4 / 192 kHz only when asked, with that altsetting's channels", "[audio][endpoint]")
{
    hal::AudioDeviceInfo d = audioFuse();
    d.layouts.erase(d.layouts.begin(), d.layouts.begin() + 4); // only the high-rate altsetting is left
    CHECK_FALSE(chooseEndpoint(d).has_value());
    EndpointPolicy p;
    p.allowHighRates = true;
    const auto e = chooseEndpoint(d, p);
    REQUIRE(e.has_value());
    CHECK(e->request.rate == 176400.0);
    CHECK(e->inputChannels == 10); // the channel count belongs to the rate, not to the device
}

TEST_CASE("endpoint: channel limits, output-only devices, formats", "[audio][endpoint]")
{
    EndpointPolicy p;
    p.maxInputs = 4;
    const auto e = chooseEndpoint(audioFuse(), p);
    CHECK(e->inputChannels == 4);
    CHECK(e->request.inputChannels == 4);
    CHECK(e->outputChannels == 18);
    hal::AudioDeviceInfo dac;
    dac.layouts = {{44100.0, 0, 2, {SampleFormat::S16, SampleFormat::S32}}};
    const auto o = chooseEndpoint(dac);
    REQUIRE(o.has_value());
    CHECK(o->inputChannels == 0);
    CHECK(o->format == SampleFormat::S32);
    CHECK(audio::preferredFormat({}) == SampleFormat::S16);
    CHECK(audio::preferredFormat({SampleFormat::S16, SampleFormat::F32}) == SampleFormat::F32);
}
