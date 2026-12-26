// PR-E1E-1 HW guardrails as compiled behaviour (P0-1A INV-MS-BL, P1-1B Trap C,
// P2-1 analog retry): the panel's Trap C timing and final standby frame, the
// ERR-11 filter-select hold at 0, the analog retry-cooldown contract, and the
// backlight value guards behind the strict /dev/backlight allowlist.
//
// NOTE on P0-1A: the allowlist itself (strict /dev/backlight, ENOENT-only
// fallback to pwm-backlight.1, every other sysfs backlight* node refused) is
// enforced inside Imx6Display.cpp's file-local helpers, so no test can link
// against it; this file pins every linkable side of the same fix — the TX
// frame layout the shutdown relies on, the Trap C hold, and the brightness
// value law — without reading source text.
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "platform/imx6/audio/AnalogLoop.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/PanelCodec.h"
#include "platform/imx6/io/PanelLink.h"
#include "platform/imx6/io/ScreenMath.h"
#include "platform/imx6/system/Imx6Power.h"

#include <catch_amalgamated.hpp>

#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

using namespace platform::imx6::io;

namespace
{
constexpr std::int64_t kMs = 1'000'000;
constexpr unsigned long kForbiddenResetIoctl = 0x40017006UL;

struct Sink final : hal::TriggerSink
{
    void padHit(base::PadIndex, int, std::int64_t) noexcept override {}
    void padRelease(base::PadIndex, std::int64_t) noexcept override {}
};

struct FakeDriver
{
    std::mutex mutex;
    std::vector<std::pair<unsigned long, std::uint32_t>> calls;
    std::vector<std::array<std::uint8_t, kFrameBytes>> tx;
    bool timerOn = true;
};
FakeDriver gTrapDriver;

int fakeTrapIoctl(int, unsigned long req, void* arg) noexcept
{
    std::lock_guard lock(gTrapDriver.mutex);
    std::uint32_t v = 0;
    if (req == kReqTransfer)
    {
        const auto* t = static_cast<const SpiTransfer*>(arg);
        std::array<std::uint8_t, kFrameBytes> f {};
        std::memcpy(f.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(t->txBuf)), kFrameBytes);
        gTrapDriver.tx.push_back(f);
        v = t->bytes;
    }
    else if (req == kReqSetTimer || req == kReqSetEndian || req == kForbiddenResetIoctl)
        v = *static_cast<std::uint8_t*>(arg);
    else if (req == kReqSetBits)
        v = *static_cast<std::uint16_t*>(arg);
    else
        v = *static_cast<std::uint32_t*>(arg);
    gTrapDriver.calls.push_back({req, v});
    if (req == kReqSetTimer)
    {
        gTrapDriver.timerOn = v != 0;
        return 0;
    }
    if (req != kReqTransfer && gTrapDriver.timerOn)
    {
        errno = EBUSY;
        return -1;
    }
    return 0;
}

struct Pair
{
    int dev = -1, test = -1;
    Pair()
    {
        int fds[2];
        REQUIRE(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) == 0);
        dev = fds[0];
        test = fds[1];
    }
    ~Pair()
    {
        if (test >= 0)
            ::close(test);
    }
};

template <typename F>
bool waitFor(F f)
{
    for (int i = 0; i < 400; ++i)
    {
        if (f())
            return true;
        base::os::sleepForNs(5 * kMs);
    }
    return false;
}
} // namespace

TEST_CASE("imx6 trapc: the hold is 20 ms and the 4 Hz resend is bounded", "[imx6][panel]")
{
    CHECK(platform::imx6::io::PanelLink::kTrapCHoldNs == 20 * kMs);
    CHECK(platform::imx6::io::PanelLink::kTrapCHoldNs >= 12 * kMs);
    CHECK(platform::imx6::Imx6Power::kTrapCHoldNs == 20 * kMs);
    CHECK(platform::imx6::Imx6Power::kTrapCHoldNs >= 12 * kMs);
    CHECK(platform::imx6::Imx6Power::kTrapCResendIntervalNs == 250 * kMs);
    CHECK(1'000'000'000LL / platform::imx6::Imx6Power::kTrapCResendIntervalNs == 4);
    CHECK(platform::imx6::Imx6Power::kTrapCResendCycles == 4);
    CHECK(platform::imx6::Imx6Power::kTrapCResendCycles > 0);
}

TEST_CASE("imx6 trapc: the standby frame carries HardMute, Standby and the 0xAA marker", "[imx6][panel]")
{
    CHECK(kTxHardMuteOffset == 102);
    CHECK(kTxStandbyOffset == 103);
    CHECK(kTxBrightnessOffset == 110);
    CHECK(kTxMarkerOffset == 119);
    CHECK(kTxMarker == 0xAA);
    CHECK(kRgbFullScale == 0x4A);
    TxFrame f;
    f.setHardMute(true);
    f.setStandby(true);
    f.finish();
    CHECK(f.standby());
    CHECK(f.hardMuted());
    const auto& b = f.bytes();
    CHECK((b[static_cast<std::size_t>(kTxStandbyOffset)] & 1) == 1);
    CHECK((b[static_cast<std::size_t>(kTxHardMuteOffset)] & 1) == 1);
    CHECK(b[static_cast<std::size_t>(kTxMarkerOffset)] == 0xAA);
    const std::uint16_t stored =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(b[static_cast<std::size_t>(kCrcOffset)]) |
                                   (static_cast<std::uint16_t>(b[static_cast<std::size_t>(kCrcOffset) + 1]) << 8));
    CHECK(crcX25(f.data(), kCrcOffset) == stored);
    // Full-scale lamps clamp to 0x4A (Trap C requires TX[1..96] within 0..74).
    TxFrame lamps;
    REQUIRE(lamps.setLamp(hal::pad(1), {255, 0, 0}, 255));
    lamps.finish();
    CHECK(lamps.bytes()[static_cast<std::size_t>(rgbOffset(0x10))] == kRgbFullScale);
}

TEST_CASE("imx6 trapc: stopping a standby link emits a final standby frame (Trap C)", "[imx6][panel]")
{
    {
        std::lock_guard lock(gTrapDriver.mutex);
        gTrapDriver.calls.clear();
        gTrapDriver.tx.clear();
        gTrapDriver.timerOn = true;
    }
    Pair pair;
    const auto map = base::threads::desktopThreadMap();
    PanelLinkOptions o;
    o.ioctl = &fakeTrapIoctl;
    o.adoptFd = pair.dev;
    PanelLink link(map, o);
    Sink sink;
    REQUIRE(link.start(&sink));
    REQUIRE(waitFor([] {
        std::lock_guard lock(gTrapDriver.mutex);
        return ! gTrapDriver.tx.empty();
    }));
    REQUIRE(link.enterStandby());
    link.stop();
    CHECK_FALSE(link.running());
    std::lock_guard lock(gTrapDriver.mutex);
    REQUIRE(! gTrapDriver.tx.empty());
    const auto& last = gTrapDriver.tx.back();
    CHECK((last[static_cast<std::size_t>(kTxStandbyOffset)] & 1) == 1);
    CHECK((last[static_cast<std::size_t>(kTxHardMuteOffset)] & 1) == 1);
    CHECK(last[static_cast<std::size_t>(kTxMarkerOffset)] == 0xAA);
    const std::uint16_t stored =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(last[static_cast<std::size_t>(kCrcOffset)]) |
                                   (static_cast<std::uint16_t>(last[static_cast<std::size_t>(kCrcOffset) + 1]) << 8));
    CHECK(crcX25(last.data(), kCrcOffset) == stored);
    CHECK_FALSE(gTrapDriver.timerOn); // the SPI timer went off after the >= 12 ms hold
}

TEST_CASE("imx6 analog: ERR-11 holds the filter select at 0 and the retry cooldown is 1 s", "[imx6][panel]")
{
    CHECK(filterSelectLevel() == 0);
    CHECK(filterSelectLevel(true) == 0);
    CHECK(filterSelectLevel(false) == 0);
    CHECK(platform::imx6::Imx6AnalogLoop::kSelectLine == 133);
    CHECK(platform::imx6::Imx6AnalogLoop::kLimitLine == 134);
    CHECK(platform::imx6::Imx6AnalogLoop::kRetryIntervalNs == 1'000'000'000LL);
    CHECK(platform::imx6::Imx6AnalogLoop::kDacRetries == 50);
    CHECK(stockDac7811Code(0) == 4);
    CHECK(stockDac7811Code(1023) == 3276);
    CHECK(kDacMin == 4);
    CHECK(kDacMax == 3276);
    CHECK(dacWriteOk(0));
    CHECK(dacWriteOk(2));
    CHECK_FALSE(dacWriteOk(1));
}

TEST_CASE("imx6 backlight: the value law never blacks a lit screen and clamps (INV-MS-BL)", "[imx6][panel]")
{
    CHECK(backlightValue(1.0f, 248) == 248);
    CHECK(backlightValue(0.5f, 248) == 124);
    CHECK(backlightValue(0.0f, 248) == 0);
    CHECK(backlightValue(0.001f, 248) == 1);
    CHECK(backlightValue(2.0f, 7) == 7);
    CHECK(backlightValue(-1.0f, 7) == 0);
    CHECK(backlightValue(0.5f, 0) == 0);
    // The AUTO STANDBY dim level (a tenth of the brightness) still lights the panel.
    CHECK(backlightValue(0.1f * 1.0f, 248) >= 1);
    CHECK(backlightValue(0.1f * 0.2f, 248) >= 1);
}
