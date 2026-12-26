// PR-D2 behavioral safety net (committed in 95f13ec3): the RED-09 audio-drain-first
// standby order, the standalone Trap C fallback next to the receipt-gated rc=76
// boot-menu handoff, the PanelLink idle-vs-torn-frame backoff, the 0x40047000UL
// 155:0 DIN-MIDI guard against 156:0 backlight fds, and the refused-IRQ id
// telemetry. Every case invokes compiled production symbols and asserts runtime
// state. No source-text scans, no /dev/watchdog, no /sys/class/backlight reads,
// no /dev/gpiodrv reads.
#include "app/StandbyHandoff.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "hal/System.h"
#include "platform/imx6/display/Imx6Display.h"
#include "platform/imx6/io/PanelCodec.h"
#include "platform/imx6/io/PanelLink.h"
#include "platform/imx6/io/SpiDevice.h"
#include "platform/imx6/io/UnitMidi.h"
#include "platform/imx6/system/Imx6Power.h"
#include "platform/imx6/system/Imx6Tuning.h"
#include "unit/platform_imx6/PanelTestFrames.h"

#include <catch_amalgamated.hpp>

#include <sys/socket.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace platform::imx6::io;

// Link seam (never called: these tests always pass a null display, headless has
// no panel frame buffer): satisfies Imx6Power.cpp without pulling the
// fb/X11 Imx6Display.cpp TU into this host test binary.
void platform::imx6::Imx6Display::setDimmed(bool) {}
void platform::imx6::Imx6Display::restore() noexcept {}

namespace
{
namespace fs = std::filesystem;

constexpr std::int64_t kMs = 1'000'000;
constexpr unsigned long kForbiddenResetIoctl = 0x40017006UL;

fs::path scratch(const char* name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "platform" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

void writeFile(const fs::path& path, const std::string& text)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out);
    out << text;
    out.flush();
    REQUIRE(out);
}

// The fake SPI driver: records every request and the TX frames, like the panel
// tests' driver (timer off for configuration, timer on last, transfers always
// accepted).
struct FakeDriver
{
    std::mutex mutex;
    std::vector<std::pair<unsigned long, std::uint32_t>> calls;
    std::vector<std::array<std::uint8_t, kFrameBytes>> tx;
    bool timerOn = true;
    void reset()
    {
        std::lock_guard lock(mutex);
        calls.clear();
        tx.clear();
        timerOn = true;
    }
};
FakeDriver gDriver;

int fakeIoctl(int, unsigned long req, void* arg) noexcept
{
    std::lock_guard lock(gDriver.mutex);
    std::uint32_t v = 0;
    if (req == kReqTransfer)
    {
        const auto* t = static_cast<const SpiTransfer*>(arg);
        std::array<std::uint8_t, kFrameBytes> f {};
        std::memcpy(f.data(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(t->txBuf)), kFrameBytes);
        gDriver.tx.push_back(f);
        v = t->bytes;
    }
    else if (req == kReqSetTimer || req == kReqSetEndian || req == kForbiddenResetIoctl)
        v = *static_cast<std::uint8_t*>(arg);
    else if (req == kReqSetBits)
        v = *static_cast<std::uint16_t*>(arg);
    else
        v = *static_cast<std::uint32_t*>(arg);
    gDriver.calls.push_back({req, v});
    if (req == kReqSetTimer)
    {
        gDriver.timerOn = v != 0;
        return 0;
    }
    if (req != kReqTransfer && gDriver.timerOn)
    {
        errno = EBUSY;
        return -1;
    }
    return 0;
}

int alwaysOkIoctl(int, unsigned long, void*) noexcept { return 0; }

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

struct Sink final : hal::TriggerSink
{
    void padHit(base::PadIndex, int, std::int64_t) noexcept override {}
    void padRelease(base::PadIndex, std::int64_t) noexcept override {}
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

TEST_CASE("d2 imx6 power: the stock hal::Power refuses standalone standby and drops the drain hook",
          "[d2][power][standby]")
{
    hal::Power power;
    int drains = 0;
    power.setAudioDrain([&] { ++drains; });
    const auto r = power.enterStandbyStandalone();
    CHECK_FALSE(r.ok()); // safe refusal on desktop/headless: never cuts power
    CHECK(drains == 0);  // the base hook stores nothing, so Bootstrap's drain never fires here
}

TEST_CASE("d2 imx6 power: RED-09 drains audio before the Trap-C standby (Imx6Power order)",
          "[d2][power][standby]")
{
    // The null-panel probe: the drain runs even though the Trap-C stage refuses,
    // so the drain precedes (and never depends on) the panel/Trap-C stage.
    {
        int drains = 0;
        platform::imx6::Imx6Power withoutPanel(nullptr, nullptr);
        withoutPanel.setAudioDrain([&] { ++drains; });
        const auto r = withoutPanel.enterStandbyStandalone();
        CHECK_FALSE(r.ok());
        CHECK(drains == 1);
    }
    // The full path over a live link: one drain, an ok result, and the panel
    // carries the Trap-C standby frame (HardMute + Standby + 0xAA marker).
    gDriver.reset();
    Pair pair;
    const auto map = base::threads::desktopThreadMap();
    PanelLinkOptions o;
    o.ioctl = &fakeIoctl;
    o.adoptFd = pair.dev;
    PanelLink link(map, o);
    Sink sink;
    REQUIRE(link.start(&sink));
    int drains = 0;
    platform::imx6::Imx6Power power(&link, nullptr);
    power.setAudioDrain([&] { ++drains; });
    const auto r = power.enterStandbyStandalone((scratch("power") / "stick").string(), 0);
    CHECK(r.ok());
    CHECK(drains == 1);
    link.stop();
    CHECK_FALSE(link.running());
    std::lock_guard lock(gDriver.mutex);
    REQUIRE(! gDriver.tx.empty());
    const auto& back = gDriver.tx.back();
    CHECK((back[static_cast<std::size_t>(kTxStandbyOffset)] & 1) == 1);
    CHECK((back[static_cast<std::size_t>(kTxHardMuteOffset)] & 1) == 1);
    CHECK(back[static_cast<std::size_t>(kTxMarkerOffset)] == kTxMarker);
}

TEST_CASE("d2 imx6 standby: prepareStandalone runs Trap C without a handoff, receipt-gated rc=76 with one",
          "[d2][standby]")
{
    CHECK(app::StandbyHandoff::kExitCode == 76);
    // No BOOTMENU_STANDBY_READY: persist first, then the standalone Trap C
    // shutdown, in that order.
    {
        app::StandbyHandoff h("");
        CHECK_FALSE(h.offered());
        int persistAt = 0, downAt = 0, step = 0;
        const auto r = h.prepareStandalone(
            [&] {
                persistAt = ++step;
                return base::Result<void> {};
            },
            [&] {
                downAt = ++step;
                return base::Result<void> {};
            });
        CHECK(r.ok());
        CHECK(h.ready());
        CHECK(persistAt == 1);
        CHECK(downAt == 2);
    }
    // A failing persist never reaches the Trap C shutdown.
    {
        app::StandbyHandoff h("");
        int downs = 0;
        const auto r = h.prepareStandalone(
            [] { return base::Result<void>::failure("Could not write the unsaved changes", "disk full"); },
            [&] {
                ++downs;
                return base::Result<void> {};
            });
        CHECK_FALSE(r.ok());
        CHECK_FALSE(h.ready());
        CHECK(downs == 0);
    }
    // A missing Trap C handler is a clean refusal.
    {
        app::StandbyHandoff h("");
        CHECK_FALSE(h.prepareStandalone([] { return base::Result<void> {}; }, {}).ok());
        CHECK_FALSE(h.ready());
    }
    // Offered handoff: the boot-menu receipt path, the Trap C fallback untouched.
    {
        const fs::path receipt = scratch("handoff") / "ready";
        app::StandbyHandoff h(receipt.string());
        REQUIRE(h.offered());
        int downs = 0;
        const auto r = h.prepareStandalone([] { return base::Result<void> {}; },
                                           [&] {
                                               ++downs;
                                               return base::Result<void> {};
                                           });
        CHECK(r.ok());
        CHECK(h.ready());
        CHECK(downs == 0);
        CHECK(fs::is_regular_file(receipt));
    }
}

TEST_CASE("d2 imx6 spi: idle reads stay silent, torn frames and errors raise shortReads", "[d2][spi][panel]")
{
#if APP_RT_CHECKS
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
#endif
    // SpiDevice return classes over real descriptors (no hardware).
    {
        int fds[2];
        REQUIRE(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0);
        SpiDevice dev("d2test", "/dev/null", &alwaysOkIoctl, fds[0]);
        const std::span<const SpiStep> noSteps;
        REQUIRE(dev.open(noSteps));
        std::array<std::uint8_t, kFrameBytes> buf {};
        CHECK(dev.read(buf.data(), kFrameBytes) == 0); // EAGAIN idle
        REQUIRE(::write(fds[1], buf.data(), 10) == 10);
        CHECK(dev.read(buf.data(), kFrameBytes) == 10); // torn frame
        CHECK(dev.read(buf.data(), kFrameBytes) == 0);  // drained: idle again
        ::close(fds[1]);
    }
    {
        std::array<std::uint8_t, kFrameBytes> buf {};
        SpiDevice neverOpened("d2bad", "/dev/null");
        CHECK(neverOpened.read(buf.data(), kFrameBytes) == -1); // EBADF, not idle
    }
    // PanelLink classification: an idle link never counts; a torn frame and a
    // hung-up link count, and the link recovers for the next good frame.
    gDriver.reset();
    Pair pair;
    const auto map = base::threads::desktopThreadMap();
    PanelLinkOptions o;
    o.ioctl = &fakeIoctl;
    o.adoptFd = pair.dev;
    PanelLink link(map, o);
    Sink sink;
    REQUIRE(link.start(&sink));
    base::os::sleepForNs(50 * kMs);
    CHECK(link.stats().shortReads == 0);
    CHECK(link.stats().frames == 0);
    const std::uint8_t runt[5] = {1, 2, 3, 4, 5};
    REQUIRE(::write(pair.test, runt, sizeof runt) == static_cast<ssize_t>(sizeof runt));
    REQUIRE(waitFor([&] { return link.stats().shortReads >= 1; }));
    paneltest::RxFrame good;
    REQUIRE(::write(pair.test, good.finish(), kFrameBytes) == kFrameBytes);
    REQUIRE(waitFor([&] { return link.stats().frames >= 1; }));
    CHECK(link.stats().shortReads == 1); // the torn frame counted once, the good one not at all
    CHECK(link.stats().badCrc == 0);
    // M-D-02 killer: a 0-byte SOCK_SEQPACKET datagram raises POLLIN without
    // POLLHUP/POLLERR and read() == 0. Correct code treats it as idle (no
    // shortReads); the mutant (idle n==0 counted as torn) would raise shortReads to 2.
    REQUIRE(::send(pair.test, "", 0, 0) == 0);
    paneltest::RxFrame afterIdle;
    REQUIRE(::write(pair.test, afterIdle.finish(), kFrameBytes) == kFrameBytes);
    REQUIRE(waitFor([&] { return link.stats().frames >= 2; }));
    CHECK(link.stats().shortReads == 1); // idle n==0 is silent, only the torn frame counted
    ::close(pair.test);
    pair.test = -1;
    REQUIRE(waitFor([&] { return link.stats().shortReads >= 2; }));
    link.stop();
    CHECK_FALSE(link.running());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

TEST_CASE("d2 imx6 midi: the 0x40047000 ioctl stays on 155:0 and refuses 156:0 backlight fds", "[d2][midi]")
{
    CHECK(isDinMidiCharDevice(S_IFCHR | 0600u, 155u, 0u));
    CHECK_FALSE(isDinMidiCharDevice(S_IFCHR | 0600u, 156u, 0u)); // /dev/backlight is 156:0: refused
    CHECK_FALSE(isDinMidiCharDevice(S_IFCHR | 0600u, 155u, 1u));
    CHECK_FALSE(isDinMidiCharDevice(S_IFREG | 0600u, 155u, 0u));

    const auto dir = scratch("midi");
    const std::string regPath = (dir / "node").string();
    const int regFd = ::open(regPath.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    REQUIRE(regFd >= 0);
    CHECK_FALSE(verifyDinMidiFd(regFd));
    CHECK_FALSE(verifyDinMidiFd(-1));

    std::uint32_t code = 0;
    errno = 0;
    CHECK(dinIoctlSubmit(regFd, &code) == -1);
    CHECK(errno == ENODEV);
    errno = 0;
    CHECK(dinIoctlSubmit(-1, &code) == -1);
    CHECK(errno == ENODEV);

    static int submitCalls = 0;
    auto rejectVerify = +[](int) noexcept -> bool { return false; }; // simulated 156:0 fstat
    auto acceptVerify = +[](int) noexcept -> bool { return true; };  // simulated 155:0 fstat
    auto countingSubmit = +[](int, std::uint32_t*) noexcept -> int {
        ++submitCalls;
        return 0;
    };
    submitCalls = 0;
    errno = 0;
    CHECK(queueDinRealtimeVerified(regFd, 0, countingSubmit, rejectVerify) == QueueResult::Disable);
    CHECK(errno == ENODEV);
    CHECK(submitCalls == 0); // refused before touching the ioctl
    submitCalls = 0;
    CHECK(queueDinRealtimeVerified(regFd, 0, countingSubmit, acceptVerify) == QueueResult::Queued);
    CHECK(submitCalls == 1);
    ::close(regFd);
}

TEST_CASE("d2 imx6 tuning: refused IRQ ids are recorded and listed in the summary", "[d2][tuning]")
{
    const fs::path root = scratch("tuning");
    const fs::path proc = root / "proc";
    const fs::path sys = root / "sys";
    // irq 16 is not movable (< 32); irq 59 (UART2, core 2) refuses its
    // affinity write; irq 68 (spi_imx, core 2) moves.
    writeFile(proc / "interrupts", " 16:        1        2  GIC  16  timer\n"
                                   " 59:       10       20  GIC  59  UART2\n"
                                   " 68:        0        0  GIC  68  spi_imx0\n");
    std::error_code ec;
    fs::create_directories(proc / "irq" / "59" / "smp_affinity", ec); // a directory: writes fail
    writeFile(proc / "irq" / "68" / "smp_affinity", "0\n");
    fs::create_directories(sys, ec);

    const hal::PlatformSettings settings {{"realtime", "0"}, {"irq_pinning", "1"}, {"lock_memory", "0"}};
    platform::imx6::Imx6Tuning tuning(settings, proc.string(), sys.string());
    auto map = base::threads::desktopThreadMap();
    const hal::TuningReport r = tuning.apply(map);

    const auto& refused = tuning.refusedIrqs();
    REQUIRE(refused.size() == 1);
    CHECK(refused[0] == 59);
    CHECK(r.text.find("1 refused") != std::string::npos);
    CHECK(r.text.find("(irqs: 59)") != std::string::npos);
    CHECK(r.text.find("1 placed beside their threads") != std::string::npos);
    CHECK(r.text.find("(irqs: 59,") == std::string::npos); // exactly the refused id, nothing else

    tuning.restore();
    fs::remove_all(root, ec);
    CHECK_FALSE(fs::exists(root, ec));
}
