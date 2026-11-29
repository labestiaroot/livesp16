// The desktop's ALSA side of LinuxAudioSystem: the master rate fallback order, channel names from the driver's
// channel map (the sound server's "default" PCM when there is one; opened, never started).
#include <catch_amalgamated.hpp>

#include "platform/linux/audio/LinuxAudioSystem.h"

namespace pl = platform::linux_desktop;

TEST_CASE("a master that cannot run at the asked rate is tried at the next engine-friendly one", "[platform_linux]")
{
    CHECK(pl::masterRateOrder(44100.0) == std::vector<double> {44100.0, 88200.0, 48000.0, 96000.0});
    CHECK(pl::masterRateOrder(48000.0) == std::vector<double> {48000.0, 44100.0, 88200.0, 96000.0});
    CHECK(pl::masterRateOrder(22050.0).size() == 5);
}

TEST_CASE("an ALSA device names its channels from the channel map", "[platform_linux]")
{
    auto map = base::threads::desktopThreadMap();
    pl::LinuxAudioSystem system(map, {{"jack", "off"}});
    hal::AudioRequest r;
    r.id = "default";
    auto opened = system.open(r);
    if (! opened)
        SKIP("no default PCM: " + opened.error().message);
    const auto outs = opened.value()->outputs();
    REQUIRE(outs.size() == static_cast<std::size_t>(opened.value()->format().outputChannels));
    for (const auto& c : outs)
        CHECK_FALSE(c.name.empty());
    if (outs.size() == 2)
        CHECK(((outs[0].name == "FL" && outs[1].name == "FR") || (outs[0].name == "Out 1" && outs[1].name == "Out 2")));
}
