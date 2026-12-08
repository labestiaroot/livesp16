// The unit's codec map and conversions, the analog loop's DAC law, the MIDI hardware helpers, the USB-B gadget switch
// and the IRQ / kthread placement parsers.
#include "platform/imx6/audio/CodecGroup.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/DirectDma.h"
#include "platform/imx6/io/IrqPlan.h"
#include "platform/imx6/io/TempPathPolicy.h"
#include "platform/imx6/io/UnitMidi.h"
#include "platform/imx6/io/UsbGadget.h"
#include "platform/imx6/system/Imx6Storage.h"
#include "platform/shared/audio/PcmFormat.h"

#include <catch_amalgamated.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>

using namespace platform::imx6::io;
namespace fs = std::filesystem;

namespace
{
fs::path tempDir(const char* name)
{
    auto d = fs::path(APP_ARTIFACT_DIR) / "platform_imx6" / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}
} // namespace

TEST_CASE("imx6 codec: the TDM map puts each logical pair on its even slots, the rest is zero")
{
    constexpr int frames = 3;
    std::vector<std::vector<float>> ch(8, std::vector<float>(frames));
    std::vector<const float*> ptr;
    for (int c = 0; c < 8; ++c)
    {
        for (int i = 0; i < frames; ++i)
            ch[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(c + 1) * (i + 1);
        ptr.push_back(ch[static_cast<std::size_t>(c)].data());
    }
    std::vector<std::int16_t> out(frames * 16);
    packTdm(ptr, frames, platform::imx6::boards::kTdmMap, 1.0f, out.data());
    auto at = [&](int frame, int slot) { return out[static_cast<std::size_t>(frame * 16 + slot)]; };
    CHECK(at(0, 12) == platform::shared::toS16(0.01f)); // MAIN L
    CHECK(at(0, 14) == platform::shared::toS16(0.02f)); // MAIN R
    CHECK(at(1, 8) == platform::shared::toS16(0.06f));  // OUT 3, frame 1
    CHECK(at(2, 2) == platform::shared::toS16(0.24f));  // OUT 8, frame 2
    for (int slot : {1, 3, 5, 7, 9, 11, 13, 15})
        CHECK(at(1, slot) == 0);
    // −6 dB and silent pairs.
    ptr[2] = ptr[3] = nullptr;
    packTdm(ptr, frames, platform::imx6::boards::kTdmMap, 0.5f, out.data());
    CHECK(at(0, 12) == platform::shared::toS16(0.005f));
    CHECK(at(0, 8) == 0);
}

TEST_CASE("imx6 codec: audio_map corrects the slots; bad text leaves the map alone")
{
    auto map = platform::imx6::boards::kTdmMap;
    REQUIRE(parseTdmMap("out34:9/11,out56:5/7", map));
    CHECK(map[1].left == 9);
    CHECK(map[1].right == 11);
    CHECK(map[2].left == 5);
    CHECK(map[0].left == 12); // untouched
    for (const char* bad : {"main", "main:1", "main:1/x", "phones:1/2", "main:16/2", "main:-1/2"})
    {
        INFO(bad);
        auto m = platform::imx6::boards::kTdmMap;
        CHECK_FALSE(parseTdmMap(bad, m));
        CHECK(m[0].left == 12);
    }
    CHECK(parseTdmMap("", map));
}

TEST_CASE("imx6 codec: PHONES / LINE IN are S24_LE low-aligned round trips")
{
    const float l[] = {0.5f, -0.25f, 1.5f}, r[] = {-1.0f, 0.0f, 0.125f};
    std::int32_t inter[6];
    packS24(l, r, 3, 1.0f, inter);
    CHECK(inter[0] == platform::shared::toS24(0.5f));
    CHECK(inter[4] == 8388607); // clipped
    CHECK((static_cast<std::uint32_t>(inter[1]) & 0xff000000u) == 0xff000000u); // sign-extended negative
    float lo[3], ro[3];
    unpackS24(inter, 3, lo, ro);
    CHECK(std::abs(lo[1] + 0.25f) < 1e-6f);
    CHECK(std::abs(ro[2] - 0.125f) < 1e-6f);
    inter[2] = static_cast<std::int32_t>(0x7f000000 | (inter[2] & 0xffffff)); // garbage in the padding byte
    unpackS24(inter, 3, lo, ro);
    CHECK(std::abs(lo[1] + 0.25f) < 1e-6f);
    packS24(l, r, 3, 0.5f, inter); // the FILTER SEND's pad, then the return's makeup: the loop stays at unity
    unpackS24(inter, 3, lo, ro, 2.0f);
    CHECK(std::abs(lo[0] - 0.5f) < 1e-6f);
    CHECK(std::abs(ro[0] + 1.0f) < 1e-6f);
}

TEST_CASE("imx6 analog loop: the HP CUTOFF DAC law stays in the calibrated span")
{
    CHECK(hpCutoffDacCode(0) == 4);
    CHECK(hpCutoffDacCode(1023) == 3276);
    CHECK(hpCutoffDacCode(-5) == 4);
    CHECK(hpCutoffDacCode(5000) == 3276);
    CHECK(hpCutoffDacCode(512) == 414); // 4 + 3272·(512/1023)³
    unsigned last = 0;
    for (int v = 0; v <= 1023; ++v)
    {
        CHECK(hpCutoffDacCode(v) >= last);
        last = hpCutoffDacCode(v);
    }
    CHECK(filterSelectLevel(true) == 0);
    CHECK(filterSelectLevel(false) == 0);
    CHECK(dacWriteOk(0));
    CHECK(dacWriteOk(2));
    CHECK_FALSE(dacWriteOk(-1));
}

TEST_CASE("imx6 midi: the unit's cards, slots and the DIN realtime queue")
{
    CHECK(classifyMidiCard("snddinmidi", "") == UnitPort::Din);
    CHECK(classifyMidiCard("x", "snd-din-midi") == UnitPort::Din);
    CHECK(classifyMidiCard("gmidi", "") == UnitPort::Usb);
    CHECK(classifyMidiCard("USB", "UM-ONE") == UnitPort::None);
    CHECK(unitFixedSlot(UnitPort::Din) == 0);
    CHECK(unitFixedSlot(UnitPort::Usb) == 1);
    CHECK(unitFixedSlot(UnitPort::None) == -1);
    const std::pair<int, int> codes[] = {{0xF8, 0}, {0xFA, 1}, {0xFB, 2}, {0xFC, 3}, {0xFE, 4}, {0xFF, 5}, {0x90, -1}, {0xF9, -1}};
    for (auto [status, code] : codes)
        CHECK(dinRealtimeCode(static_cast<std::uint8_t>(status)) == code);

    static int calls;
    static int failWith;
    static int failTimes;
    auto submit = +[](int, std::uint32_t*) noexcept {
        ++calls;
        if (failTimes-- > 0)
        {
            errno = failWith;
            return -1;
        }
        return 0;
    };
    calls = 0, failTimes = 0;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::Queued);
    calls = 0, failWith = EINTR, failTimes = 2;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::Queued);
    CHECK(calls == 3);
    failWith = EAGAIN, failTimes = 1;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::RawThisTime);
    failWith = ESRCH, failTimes = 1;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::Disable);
    failWith = EINTR, failTimes = 100;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::RawThisTime);

    const auto dir = tempDir("thru");
    const auto file = (dir / "midi_through").string();
    std::ofstream(file) << "0";
    REQUIRE(setDinHardwareThru(true, file.c_str()));
    std::string text;
    std::ifstream(file) >> text;
    CHECK(text == "1");
    CHECK_FALSE(setDinHardwareThru(true, (dir / "missing" / "x").string().c_str()));
}

TEST_CASE("imx6 usb-b: the gadget probe, the host check and the switch commands")
{
    const auto root = tempDir("gadget");
    const auto modules = (root / "module").string();
    fs::create_directories(modules);
    CHECK(probeUsbGadget(modules) == hal::UsbDeviceMode::Unavailable);
    fs::create_directories(root / "module" / "g_mass_storage2");
    CHECK(probeUsbGadget(modules) == hal::UsbDeviceMode::MassStorage);
    fs::create_directories(root / "module" / "g_midi2");
    CHECK(probeUsbGadget(modules) == hal::UsbDeviceMode::Midi);

    const auto udc = root / "udc";
    fs::create_directories(udc / "s1r72v27_udc");
    std::ofstream(udc / "s1r72v27_udc" / "state") << "not attached\n";
    CHECK_FALSE(usbHostConfigured(udc.string()));
    std::ofstream(udc / "s1r72v27_udc" / "state") << "configured\n";
    CHECK(usbHostConfigured(udc.string()));
    CHECK_FALSE(usbHostConfigured((root / "none").string()));

    using M = hal::UsbDeviceMode;
    CHECK(usbGadgetCommand(M::Midi, M::Midi, true).empty());
    CHECK(usbGadgetCommand(M::Midi, M::MassStorage, true) ==
          std::vector<std::string> {kUsbGadgetScript, "midi", "probe"});
    CHECK(usbGadgetCommand(M::MassStorage, M::Midi, true) ==
          std::vector<std::string> {kUsbGadgetScript, "mass_storage", "probe"});
    CHECK(usbGadgetCommand(M::Midi, M::Unavailable, false) == std::vector<std::string> {"modprobe", "g_midi2"});
    CHECK(usbGadgetCommand(M::MassStorage, M::Midi, false).empty());
    CHECK(usbGadgetCommand(M::Unavailable, M::Midi, true).empty());
}

TEST_CASE("imx6 usb-b: commands run in their directory, time out as a group, can be abandoned")
{
    const auto dir = tempDir("run");
    CHECK(runCommand({"sh", "-c", "pwd > out.txt; exit 3"}, dir.c_str(), 5000) == 3);
    std::string text;
    std::ifstream(dir / "out.txt") >> text;
    CHECK(fs::equivalent(text, dir));
    CHECK(runCommand({"sleep", "5"}, "/", 100) == -1); // killed at the timeout
    std::atomic<bool> abandon {true};
    CHECK(runCommand({"sleep", "1"}, "/", 5000, &abandon) == kAbandoned);
    CHECK(runCommand({}, "/", 100) == -1);
}

TEST_CASE("imx6 tuning: interrupts are placed by name and number, driver kthreads are found by stat")
{
    const char* text = "           CPU0       CPU1       CPU2       CPU3       \n"
                       " 34:        100          0          0          0       GIC  sdma\n"
                       " 59:       2000          0          0          0       GIC  IMX-uart\n"
                       " 58:          5          0          0          0       GIC  IMX-uart\n"
                       " 63:        700          0          0          0       GIC  spi_imx\n"
                       " 72:        800          0          0          0       GIC  ehci_hcd:usb1\n"
                       " 71:        900          0          0          0       GIC  galcore interrupt service\n"
                       "IPI:          0          0          0          0  Timer broadcast interrupts\n"
                       "LOC:     123456     234567     345678     456789  Local timer interrupts\n"
                       "Err:          0\n";
    const auto lines = parseInterrupts(text);
    REQUIRE(lines.size() == 6);
    CHECK(lines[0].irq == 34);
    CHECK(lines[0].name == "sdma");
    CHECK(irqCore(lines[0]) == 1);
    CHECK(irqCore(lines[1]) == 2); // UART2 by number
    CHECK(irqCore(lines[2]) == 0); // another UART
    CHECK(irqCore(lines[3]) == 2);
    CHECK(irqCore(lines[4]) == 2);
    CHECK(lines[5].name == "service");
    CHECK(irqCore(lines[5]) == 0);

    // /proc/<pid>/stat: 52 fields on 3.0; rt_priority is field 40, policy 41.
    std::string stat = "812 (subucom_spi0.1) S 2 0 0 0 -1 2216722496";
    for (int f = 10; f <= 39; ++f)
        stat += " 0";
    stat += " 98 1 0 0 0";
    const auto s = parseStat(stat);
    REQUIRE(s.ok);
    CHECK(s.comm == "subucom_spi0.1");
    CHECK(s.rtPriority == 98);
    CHECK(s.policy == 1);
    CHECK(isInputDriverThread(s));
    auto other = s;
    other.comm = "kworker/0:1";
    CHECK_FALSE(isInputDriverThread(other));
    other = s;
    other.policy = 0;
    CHECK_FALSE(isInputDriverThread(other));
    CHECK_FALSE(parseStat("garbage").ok);
    CHECK(parseStat("1 (a b) S 0").comm == "a b");
}

TEST_CASE("imx6 codec: CodecOptions defaults match calibrated Prophet-6 send/return and DAC gains")
{
    const platform::imx6::CodecOptions opts;
    CHECK(opts.mainGain == 0.5f);
    CHECK(opts.phonesGain == 0.5f);
    CHECK(opts.sendGain == 0.5f);
    CHECK(opts.returnGain == Catch::Approx(2.1672f).margin(1e-4f));
}

TEST_CASE("imx6 codec: packS24, unpackS24 (plain & fused gain) and packTdm across odd/even frame counts, clamping, "
          "null pointers and S24 padding bits",
          "[imx6][codec]")
{
    constexpr std::array<int, 7> kFrameCounts = {1, 3, 5, 7, 17, 64, 256};

    for (const int frames : kFrameCounts)
    {
        INFO("frames=" << frames);
        const auto n = static_cast<std::size_t>(frames);

        // 1. Saturation clamping (±1.5f and gain-driven saturation) + normal values across odd/even counts.
        std::vector<float> srcL(n), srcR(n);
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            switch (i % 6)
            {
                case 0: srcL[ui] = 1.5f; srcR[ui] = -1.5f; break;
                case 1: srcL[ui] = -1.5f; srcR[ui] = 1.5f; break;
                case 2: srcL[ui] = 1.0f; srcR[ui] = -1.0f; break;
                case 3: srcL[ui] = 0.0f; srcR[ui] = 0.25f; break;
                case 4: srcL[ui] = -0.375f; srcR[ui] = 0.875f; break;
                default: srcL[ui] = 0.125f * static_cast<float>(i % 7) - 0.35f;
                         srcR[ui] = -0.125f * static_cast<float>(i % 5) + 0.2f; break;
            }
        }

        std::vector<std::int32_t> inter(n * 2);
        packS24(srcL.data(), srcR.data(), frames, 1.0f, inter.data());
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            const std::int32_t expL = platform::shared::toS24(srcL[ui]);
            const std::int32_t expR = platform::shared::toS24(srcR[ui]);
            REQUIRE(inter[2 * ui] == expL);
            REQUIRE(inter[2 * ui + 1] == expR);
            if (srcL[ui] >= 1.0f)
                CHECK(inter[2 * ui] == 8388607);
            if (srcL[ui] <= -1.0f)
                CHECK(inter[2 * ui] == -8388607);
            if (srcR[ui] >= 1.0f)
                CHECK(inter[2 * ui + 1] == 8388607);
            if (srcR[ui] <= -1.0f)
                CHECK(inter[2 * ui + 1] == -8388607);
        }

        // Gain-induced saturation in packS24 (±0.8f * 2.0f -> ±1.6f -> ±8388607, no wraparound).
        std::vector<std::int32_t> interGained(n * 2);
        packS24(srcL.data(), srcR.data(), frames, 2.0f, interGained.data());
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            REQUIRE(interGained[2 * ui] == platform::shared::toS24(srcL[ui] * 2.0f));
            REQUIRE(interGained[2 * ui + 1] == platform::shared::toS24(srcR[ui] * 2.0f));
        }

        // 2. Null left or right pointer in packS24 produces 0 in that channel cleanly.
        packS24(nullptr, srcR.data(), frames, 1.0f, interGained.data());
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            REQUIRE(interGained[2 * ui] == 0);
            REQUIRE(interGained[2 * ui + 1] == platform::shared::toS24(srcR[ui]));
        }
        packS24(srcL.data(), nullptr, frames, 1.0f, interGained.data());
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            REQUIRE(interGained[2 * ui] == platform::shared::toS24(srcL[ui]));
            REQUIRE(interGained[2 * ui + 1] == 0);
        }
        packS24(nullptr, nullptr, frames, 1.0f, interGained.data());
        for (std::int32_t s : interGained)
            REQUIRE(s == 0);

        // 3. unpackS24 with dirty upper padding bits (sign extension from bit 23) + fused gain overload.
        std::vector<std::int32_t> dirtyS24(n * 2);
        constexpr std::uint32_t kDirtyPads[4] = {0x00000000u, 0x7F000000u, 0xA5000000u, 0xFF000000u};
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            const std::uint32_t lowL = static_cast<std::uint32_t>(inter[2 * ui]) & 0x00FFFFFFu;
            const std::uint32_t lowR = static_cast<std::uint32_t>(inter[2 * ui + 1]) & 0x00FFFFFFu;
            dirtyS24[2 * ui] = static_cast<std::int32_t>(lowL | kDirtyPads[ui % 4]);
            dirtyS24[2 * ui + 1] = static_cast<std::int32_t>(lowR | kDirtyPads[(ui + 1) % 4]);
        }

        std::vector<float> plainL(n), plainR(n);
        unpackS24(dirtyS24.data(), frames, plainL.data(), plainR.data());
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            REQUIRE(plainL[ui] == platform::shared::fromS24(inter[2 * ui]));
            REQUIRE(plainR[ui] == platform::shared::fromS24(inter[2 * ui + 1]));
        }

        for (const float gain : {2.1672f, 0.5f})
        {
            std::vector<float> fusedL(n), fusedR(n);
            unpackS24(dirtyS24.data(), frames, gain, fusedL.data(), fusedR.data());
            for (int i = 0; i < frames; ++i)
            {
                const auto ui = static_cast<std::size_t>(i);
                const float expL = plainL[ui] * gain;
                const float expR = plainR[ui] * gain;
                REQUIRE(static_cast<double>(fusedL[ui]) ==
                        Catch::Approx(static_cast<double>(expL)).margin(1e-6));
                REQUIRE(static_cast<double>(fusedR[ui]) ==
                        Catch::Approx(static_cast<double>(expR)).margin(1e-6));
            }
        }

        // 4. packTdm across odd/even frame counts, saturation clamping (±1.5f -> ±32767) and null left/right pointers.
        std::array<std::vector<float>, 8> logicalBufs;
        for (auto& buf : logicalBufs)
            buf.resize(n);
        for (int c = 0; c < 8; ++c)
            for (int i = 0; i < frames; ++i)
            {
                const auto uc = static_cast<std::size_t>(c);
                const auto ui = static_cast<std::size_t>(i);
                logicalBufs[uc][ui] = (c % 2 == 0 ? srcL[ui] : srcR[ui]) * (1.0f - 0.05f * static_cast<float>(c));
            }
        logicalBufs[0][0] = 1.5f;
        logicalBufs[1][0] = -1.5f;

        // Leave logical[2] (out34 L) and logical[5] (out56 R) null to verify null channels stay 0.
        std::array<const float*, 8> logicalPtrs {
            logicalBufs[0].data(), logicalBufs[1].data(), nullptr, logicalBufs[3].data(),
            logicalBufs[4].data(), nullptr,               logicalBufs[6].data(), logicalBufs[7].data(),
        };
        std::vector<std::int16_t> tdm(n * platform::imx6::boards::kMainPcmChannels, -1);
        packTdm(logicalPtrs, frames, platform::imx6::boards::kTdmMap, 1.0f, tdm.data());

        CHECK(tdm[static_cast<std::size_t>(platform::imx6::boards::kTdmMap[0].left)] == 32767);
        CHECK(tdm[static_cast<std::size_t>(platform::imx6::boards::kTdmMap[0].right)] == -32767);
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            const std::size_t base = ui * static_cast<std::size_t>(platform::imx6::boards::kMainPcmChannels);
            for (int p = 0; p < kTdmPairs; ++p)
            {
                const auto& slot = platform::imx6::boards::kTdmMap[static_cast<std::size_t>(p)];
                const float* pl = logicalPtrs[static_cast<std::size_t>(2 * p)];
                const float* pr = logicalPtrs[static_cast<std::size_t>(2 * p + 1)];
                const std::int16_t expL = pl != nullptr ? platform::shared::toS16(pl[ui]) : 0;
                const std::int16_t expR = pr != nullptr ? platform::shared::toS16(pr[ui]) : 0;
                REQUIRE(tdm[base + static_cast<std::size_t>(slot.left)] == expL);
                REQUIRE(tdm[base + static_cast<std::size_t>(slot.right)] == expR);
            }
            for (int odd = 1; odd < platform::imx6::boards::kMainPcmChannels; odd += 2)
                REQUIRE(tdm[base + static_cast<std::size_t>(odd)] == 0);
        }
    }
}

TEST_CASE("imx6 temp policy: TMPFS-QUOTA-TRAP resolution and staging limits", "[imx6][temp]")
{
    constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
    struct MockFsTable
    {
        TempFsStat tmp {};
        TempFsStat bootMenuRun {};
        TempFsStat sp16Ram {};
        TempFsStat dev {};
        TempFsStat custom {};
    };
    static MockFsTable gFs;
    auto probe = +[](const std::string& p) noexcept -> TempFsStat {
        if (p == "/tmp" || (p.rfind("/tmp/", 0) == 0 && p.rfind("/tmp/bootmenu/run", 0) != 0))
            return gFs.tmp;
        if (p == "/tmp/bootmenu/run" || p.rfind("/tmp/bootmenu/run/", 0) == 0)
            return gFs.bootMenuRun;
        if (p == "/dev/sp16-ram" || p.rfind("/dev/sp16-ram/", 0) == 0)
            return gFs.sp16Ram;
        if (p == "/dev")
            return gFs.dev;
        if (p == "/custom/ram" || p == "/custom/small")
            return gFs.custom;
        return {};
    };

    // 1. explicitTempDir takes priority: dedicatedTmpfs=true on large FS, false + <= 2 MiB cap on <= 16 MiB tmpfs.
    gFs = {};
    gFs.bootMenuRun = {true, 20, 128 * kMiB, 96 * kMiB, false};
    gFs.custom = {true, 50, 128 * kMiB, 80 * kMiB, false};
    {
        const auto res = resolveUnitTempPath("/custom/ram", "app", probe);
        CHECK(res.path == "/custom/ram");
        CHECK(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes == 80 * kMiB);
    }
    gFs.custom = {true, 51, 10 * kMiB, 6 * kMiB, false};
    {
        const auto res = resolveUnitTempPath("/custom/small", "app", probe);
        CHECK(res.path == "/custom/small");
        CHECK_FALSE(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes <= kMaxStockTmpStagingBytes);
        CHECK(res.maxStagingBytes == kMaxStockTmpStagingBytes);
    }
    gFs.custom = {true, 52, kStockTmpfsQuotaLimitBytes, 1 * kMiB, false};
    {
        const auto res = resolveUnitTempPath("/custom/small", "app", probe);
        CHECK_FALSE(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes == 1 * kMiB);
    }

    // 2. /tmp/bootmenu/run with devId != tmp.devId and availBytes >= 32 MiB is chosen first.
    gFs = {};
    gFs.tmp = {true, 10, 10 * kMiB, 8 * kMiB, false};
    gFs.bootMenuRun = {true, 20, 128 * kMiB, 64 * kMiB, false};
    gFs.sp16Ram = {true, 30, 128 * kMiB, 64 * kMiB, false};
    gFs.dev = {true, 5, 64 * kMiB, 64 * kMiB, false};
    {
        const auto res = resolveUnitTempPath("", "livesp16", probe);
        CHECK(res.path == "/tmp/bootmenu/run/livesp16");
        CHECK(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes == 64 * kMiB);
    }

    // 3. /dev/sp16-ram with distinct devId from /tmp and /dev and >= 32 MiB is chosen when /tmp/bootmenu/run is
    // absent or shares devId with /tmp.
    gFs.bootMenuRun = {false, 0, 0, 0, false};
    {
        const auto res = resolveUnitTempPath("", "sampler", probe);
        CHECK(res.path == "/dev/sp16-ram/sampler");
        CHECK(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes == 64 * kMiB);
    }
    gFs.bootMenuRun = {true, gFs.tmp.devId, 128 * kMiB, 64 * kMiB, false}; // shares devId with /tmp -> skipped
    {
        const auto res = resolveUnitTempPath("", "sampler", probe);
        CHECK(res.path == "/dev/sp16-ram/sampler");
        CHECK(res.dedicatedTmpfs);
    }

    // If /dev/sp16-ram shares devId with /dev (not actually mounted), fall back to /tmp/<appId>.
    gFs.sp16Ram = {true, gFs.dev.devId, 128 * kMiB, 64 * kMiB, false};
    {
        const auto res = resolveUnitTempPath("", "sampler", probe);
        CHECK(res.path == "/tmp/sampler");
        CHECK_FALSE(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes == kMaxStockTmpStagingBytes);
    }

    // 4. Fallback to /tmp/<appId> when /tmp is stock 10 MiB tmpfs and no dedicated mount qualifies.
    gFs = {};
    gFs.tmp = {true, 10, 10 * kMiB, 7 * kMiB, false};
    {
        const auto res = resolveUnitTempPath("", "bootmenu", probe);
        CHECK(res.path == "/tmp/bootmenu");
        CHECK_FALSE(res.dedicatedTmpfs);
        CHECK(res.maxStagingBytes == kMaxStockTmpStagingBytes);
    }

    // 5. allowTempStaging(): rejects > 2 MiB on tmpfs <= 16 MiB, rejects readOnly, rejects avail < requested,
    // allows <= 2 MiB on small tmpfs and large requests on dedicated 128 MiB tmpfs.
    gFs = {};
    gFs.tmp = {true, 10, 10 * kMiB, 8 * kMiB, false};
    CHECK_FALSE(allowTempStaging("", 1024, probe));
    CHECK_FALSE(allowTempStaging("/tmp/app", kMaxStockTmpStagingBytes + 1, probe));
    CHECK(allowTempStaging("/tmp/app", kMaxStockTmpStagingBytes, probe));
    CHECK(allowTempStaging("/tmp/app", 512 * 1024, probe));

    gFs.tmp = {true, 10, kStockTmpfsQuotaLimitBytes, 8 * kMiB, false}; // exact 16 MiB boundary
    CHECK_FALSE(allowTempStaging("/tmp/app", kMaxStockTmpStagingBytes + 1, probe));

    gFs.bootMenuRun = {true, 20, 128 * kMiB, 128 * kMiB, true}; // readOnly
    CHECK_FALSE(allowTempStaging("/tmp/bootmenu/run/app", 1024, probe));

    gFs.bootMenuRun = {true, 20, 128 * kMiB, 10 * kMiB, false}; // avail < requested
    CHECK_FALSE(allowTempStaging("/tmp/bootmenu/run/app", 10 * kMiB + 1, probe));

    gFs.bootMenuRun = {true, 20, 128 * kMiB, 128 * kMiB, false}; // dedicated 128 MiB tmpfs
    CHECK(allowTempStaging("/tmp/bootmenu/run/app", 64 * kMiB, probe));

    // Real probeTempFs sanity check on host.
    CHECK_FALSE(probeTempFs("").exists);
    CHECK(probeTempFs("/tmp").exists);
}

TEST_CASE("imx6 tuning: s1r72v27 routes to core 2, galcore/IPUv3/uSDHC3/FEC route to core 0, GIC SPI check",
          "[imx6][irq]")
{
    // s1r72v27 routes to Core 2 both by name and by IRQ number 381.
    CHECK(irqCore({999, "s1r72v27_udc"}) == 2);
    CHECK(irqCore({381, "udc"}) == 2);

    // Non-audio/control IRQs (galcore, IPUv3, uSDHC3, FEC) route to Core 0.
    CHECK(irqCore({41, "galcore"}) == 0);
    CHECK(irqCore({38, "IPUv3"}) == 0);
    CHECK(irqCore({56, "uSDHC3"}) == 0);
    CHECK(irqCore({150, "FEC"}) == 0);

    const char* interruptsText =
        "           CPU0       CPU1       CPU2       CPU3       \n"
        " 38:         10          0          0          0       GIC  IPUv3\n"
        " 41:         20          0          0          0       GIC  galcore\n"
        " 56:         30          0          0          0       GIC  uSDHC3\n"
        "150:         40          0          0          0       GIC  FEC\n"
        "381:         50          0          0          0       GIC  s1r72v27_udc\n";
    const auto parsed = parseInterrupts(interruptsText);
    REQUIRE(parsed.size() == 5);
    CHECK(irqCore(parsed[0]) == 0);
    CHECK(irqCore(parsed[1]) == 0);
    CHECK(irqCore(parsed[2]) == 0);
    CHECK(irqCore(parsed[3]) == 0);
    CHECK(parsed[4].irq == 381);
    CHECK(parsed[4].name == "s1r72v27_udc");
    CHECK(irqCore(parsed[4]) == 2);

    // GICv1 SGI/PPI (IRQ < 32) are not movable; SPIs (IRQ >= 32) are movable.
    for (int irq : {-1, 0, 16, 29, 31})
    {
        INFO("irq=" << irq);
        CHECK_FALSE(isMovableSpiIrq({irq, "ppi"}));
    }
    for (int irq : {32, 34, 59, 381})
    {
        INFO("irq=" << irq);
        CHECK(isMovableSpiIrq({irq, "spi"}));
    }
}

TEST_CASE("imx6 direct-dma: slave-first close order, contiguous interleaved area checks and chunked ring transfer",
          "[imx6][dma]")
{
    // C33: RED-09 / DSI-DEADLOCK slave-first teardown order.
    REQUIRE(kSlaveFirstCloseOrder.size() == 5u);
    CHECK(kSlaveFirstCloseOrder[0] == PcmCloseSlot::Return);
    CHECK(kSlaveFirstCloseOrder[1] == PcmCloseSlot::Send);
    CHECK(kSlaveFirstCloseOrder[2] == PcmCloseSlot::LineIn);
    CHECK(kSlaveFirstCloseOrder[3] == PcmCloseSlot::Phones);
    CHECK(kSlaveFirstCloseOrder[4] == PcmCloseSlot::Main);

    // isContiguousInterleavedArea: valid single-channel & multi-channel layouts.
    std::array<std::uint8_t, 128> ringBuf {};
    CHECK(isContiguousInterleavedArea(ringBuf.data(), 0u, 16u, 1u, 16u));
    CHECK(isContiguousInterleavedArea(ringBuf.data(), 16u, 32u, 1u, 32u));
    const DmaChannelArea singleArea {ringBuf.data(), 8u, 24u};
    CHECK(isContiguousInterleavedArea(singleArea, 1u, 24u));
    CHECK(isContiguousInterleavedArea(std::span<const DmaChannelArea>(&singleArea, 1u), 1u, 24u));

    const std::array<DmaChannelArea, 2> stereo32 {{
        {ringBuf.data(), 0u, 64u},
        {ringBuf.data(), 32u, 64u},
    }};
    CHECK(isContiguousInterleavedArea(stereo32, 2u, 32u));

    const std::array<DmaChannelArea, 2> stereo32ByPtr {{
        {ringBuf.data(), 0u, 64u},
        {ringBuf.data() + 4, 0u, 64u},
    }};
    CHECK(isContiguousInterleavedArea(stereo32ByPtr, 2u, 32u));

    std::array<DmaChannelArea, 16> tdm16 {};
    for (unsigned c = 0; c < 16u; ++c)
        tdm16[c] = {ringBuf.data(), c * 16u, 256u};
    CHECK(isContiguousInterleavedArea(tdm16, 16u, 16u));

    CHECK(interleavedRingFrame(ringBuf.data(), 16u, 64u, 3u) == ringBuf.data() + 2u + 3u * 8u);
    const void* const constRingPtr = ringBuf.data();
    CHECK(interleavedRingFrame(constRingPtr, 16u, 64u, 3u) == ringBuf.data() + 2u + 3u * 8u);

    // isContiguousInterleavedArea: invalid inputs and overflow edges.
    CHECK_FALSE(isContiguousInterleavedArea(nullptr, 0u, 32u, 2u, 16u));
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 0u, 0u, 0u, 16u));
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 0u, 0u, 2u, 0u));
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 4u, 32u, 2u, 16u));  // misaligned first
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 0u, 24u, 2u, 12u));  // misaligned sampleBits
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 0u, 32u, 2u, 32u));  // wrong step (too small)
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 0u, 80u, 2u, 32u));  // wrong step (too large)
    constexpr unsigned kOverflowChannels = (std::numeric_limits<unsigned>::max() / 16u) + 1u;
    CHECK_FALSE(isContiguousInterleavedArea(ringBuf.data(), 0u, 0u, kOverflowChannels, 16u));

    CHECK_FALSE(isContiguousInterleavedArea(stereo32, 0u, 32u));
    CHECK_FALSE(isContiguousInterleavedArea(std::span<const DmaChannelArea>(stereo32.data(), 1u), 2u, 32u));

    const std::array<DmaChannelArea, 2> nonContigOffset {{
        {ringBuf.data(), 0u, 64u},
        {ringBuf.data(), 40u, 64u},
    }};
    CHECK_FALSE(isContiguousInterleavedArea(nonContigOffset, 2u, 32u));

    const std::array<DmaChannelArea, 2> mismatchedStep {{
        {ringBuf.data(), 0u, 64u},
        {ringBuf.data(), 32u, 128u},
    }};
    CHECK_FALSE(isContiguousInterleavedArea(mismatchedStep, 2u, 32u));

    const std::array<DmaChannelArea, 2> swappedOrder {{
        {ringBuf.data(), 32u, 64u},
        {ringBuf.data(), 0u, 64u},
    }};
    CHECK_FALSE(isContiguousInterleavedArea(swappedOrder, 2u, 32u));

    // isRecoverableDmaError classification.
    CHECK(isRecoverableDmaError(-EPIPE));
    CHECK(isRecoverableDmaError(-kDmaErrStrpipe));
    CHECK_FALSE(isRecoverableDmaError(-EINTR));
    CHECK_FALSE(isRecoverableDmaError(-EINVAL));
    CHECK_FALSE(isRecoverableDmaError(0));

    // runDirectDmaChunks: totalFrames == 0.
    {
        int begins = 0, commits = 0, recovers = 0;
        const DirectDmaResult res = runDirectDmaChunks(
            0u,
            [&](std::size_t, std::size_t, std::size_t&, std::size_t&) noexcept {
                ++begins;
                return 0;
            },
            [&](std::size_t, std::size_t) noexcept -> long {
                ++commits;
                return 0;
            },
            [&](int) noexcept {
                ++recovers;
                return true;
            });
        CHECK(static_cast<bool>(res));
        CHECK(res.ok);
        CHECK(res.error == 0);
        CHECK(res.transferred == 0u);
        CHECK(begins == 0);
        CHECK(commits == 0);
        CHECK(recovers == 0);
    }

    // runDirectDmaChunks: single chunk.
    {
        std::vector<std::pair<std::size_t, std::size_t>> calls;
        const DirectDmaResult res = runDirectDmaChunks(
            64u,
            [](std::size_t done, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                CHECK(done == 0u);
                CHECK(rem == 64u);
                off = 32u;
                chunk = rem;
                return 0;
            },
            [&](std::size_t off, std::size_t chunk) noexcept -> long {
                calls.emplace_back(off, chunk);
                return static_cast<long>(chunk);
            },
            [](int) noexcept { return false; });
        CHECK(res.ok);
        CHECK(res.error == 0);
        CHECK(res.transferred == 64u);
        REQUIRE(calls.size() == 1u);
        CHECK(calls[0] == std::pair<std::size_t, std::size_t> {32u, 64u});
    }

    // runDirectDmaChunks: ring-buffer wrap split across chunks + short commit handling.
    {
        constexpr std::size_t kRingSize = 128u;
        std::size_t ringPos = 96u;
        int step = 0;
        struct CommitLog
        {
            std::size_t off;
            std::size_t req;
            std::size_t ack;
        };
        std::vector<CommitLog> log;
        const DirectDmaResult res = runDirectDmaChunks(
            128u,
            [&](std::size_t /*done*/, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                off = ringPos;
                chunk = std::min(rem, kRingSize - ringPos);
                return 0;
            },
            [&](std::size_t off, std::size_t chunk) noexcept -> long {
                std::size_t ack = chunk;
                if (step == 0)
                    ack = 12u; // short commit before ring wrap
                ++step;
                ringPos = (ringPos + ack) % kRingSize;
                log.push_back({off, chunk, ack});
                return static_cast<long>(ack);
            },
            [](int) noexcept { return false; });
        CHECK(res.ok);
        CHECK(res.transferred == 128u);
        REQUIRE(log.size() == 3u);
        CHECK(log[0].off == 96u);
        CHECK(log[0].req == 32u);
        CHECK(log[0].ack == 12u);
        CHECK(log[1].off == 108u);
        CHECK(log[1].req == 20u);
        CHECK(log[1].ack == 20u);
        CHECK(log[2].off == 0u);
        CHECK(log[2].req == 96u);
        CHECK(log[2].ack == 96u);
    }

    // runDirectDmaChunks: -EINTR recovery in beginFn and commitFn without invoking recoverFn.
    {
        int beginTries = 0, commitTries = 0, recoverCalls = 0;
        const DirectDmaResult res = runDirectDmaChunks(
            32u,
            [&](std::size_t /*done*/, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                if (++beginTries <= 2)
                    return -EINTR;
                off = 0u;
                chunk = rem;
                return 0;
            },
            [&](std::size_t /*off*/, std::size_t chunk) noexcept -> long {
                if (++commitTries <= 2)
                    return -EINTR;
                return static_cast<long>(chunk);
            },
            [&](int) noexcept {
                ++recoverCalls;
                return false;
            });
        CHECK(res.ok);
        CHECK(res.error == 0);
        CHECK(res.transferred == 32u);
        CHECK(beginTries == 5);
        CHECK(commitTries == 3);
        CHECK(recoverCalls == 0);
    }

    // runDirectDmaChunks: -EPIPE and -kDmaErrStrpipe recovery callback continuation.
    {
        int phase = 0;
        std::vector<int> recoveredErrs;
        const DirectDmaResult res = runDirectDmaChunks(
            64u,
            [&](std::size_t /*done*/, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                if (phase == 0)
                {
                    phase = 1;
                    return -EPIPE;
                }
                off = 0u;
                chunk = rem;
                return 0;
            },
            [&](std::size_t /*off*/, std::size_t chunk) noexcept -> long {
                if (phase == 1)
                {
                    phase = 2;
                    return -kDmaErrStrpipe;
                }
                return static_cast<long>(chunk);
            },
            [&](int err) noexcept {
                recoveredErrs.push_back(err);
                return true;
            });
        CHECK(res.ok);
        CHECK(res.error == 0);
        CHECK(res.transferred == 64u);
        REQUIRE(recoveredErrs.size() == 2u);
        CHECK(recoveredErrs[0] == -EPIPE);
        CHECK(recoveredErrs[1] == -kDmaErrStrpipe);
    }

    // runDirectDmaChunks: recoverFn == false propagation (begin & commit), non-recoverable err, and contract guards.
    {
        int calls = 0;
        const DirectDmaResult resBeginFail = runDirectDmaChunks(
            64u,
            [&](std::size_t /*done*/, std::size_t /*rem*/, std::size_t& off, std::size_t& chunk) noexcept {
                if (calls++ == 0)
                {
                    off = 0u;
                    chunk = 16u;
                    return 0;
                }
                return -EPIPE;
            },
            [](std::size_t, std::size_t chunk) noexcept -> long { return static_cast<long>(chunk); },
            [](int err) noexcept {
                CHECK(err == -EPIPE);
                return false;
            });
        CHECK_FALSE(resBeginFail.ok);
        CHECK(resBeginFail.error == -EPIPE);
        CHECK(resBeginFail.transferred == 16u);

        int commitStep = 0;
        const DirectDmaResult resCommitFail = runDirectDmaChunks(
            64u,
            [](std::size_t done, std::size_t /*rem*/, std::size_t& off, std::size_t& chunk) noexcept {
                off = done;
                chunk = 16u;
                return 0;
            },
            [&](std::size_t, std::size_t chunk) noexcept -> long {
                return commitStep++ == 0 ? static_cast<long>(chunk) : -kDmaErrStrpipe;
            },
            [](int err) noexcept {
                CHECK(err == -kDmaErrStrpipe);
                return false;
            });
        CHECK_FALSE(resCommitFail.ok);
        CHECK(resCommitFail.error == -kDmaErrStrpipe);
        CHECK(resCommitFail.transferred == 16u);

        int recoverInvoked = 0;
        const DirectDmaResult resFatal = runDirectDmaChunks(
            32u,
            [](std::size_t, std::size_t, std::size_t&, std::size_t&) noexcept { return -ENODEV; },
            [](std::size_t, std::size_t) noexcept -> long { return 0; },
            [&](int) noexcept {
                ++recoverInvoked;
                return true;
            });
        CHECK_FALSE(resFatal.ok);
        CHECK(resFatal.error == -ENODEV);
        CHECK(resFatal.transferred == 0u);
        CHECK(recoverInvoked == 0);

        const DirectDmaResult resZeroChunk = runDirectDmaChunks(
            32u,
            [](std::size_t, std::size_t, std::size_t& off, std::size_t& chunk) noexcept {
                off = 0u;
                chunk = 0u;
                return 0;
            },
            [](std::size_t, std::size_t) noexcept -> long { return 0; },
            [](int) noexcept { return false; });
        CHECK_FALSE(resZeroChunk.ok);
        CHECK(resZeroChunk.error == -EAGAIN);

        const DirectDmaResult resOversizedChunk = runDirectDmaChunks(
            32u,
            [](std::size_t, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                off = 0u;
                chunk = rem + 1u;
                return 0;
            },
            [](std::size_t, std::size_t) noexcept -> long { return 0; },
            [](int) noexcept { return false; });
        CHECK_FALSE(resOversizedChunk.ok);
        CHECK(resOversizedChunk.error == -EINVAL);

        const DirectDmaResult resOverCommit = runDirectDmaChunks(
            32u,
            [](std::size_t, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                off = 0u;
                chunk = rem;
                return 0;
            },
            [](std::size_t, std::size_t chunk) noexcept -> long { return static_cast<long>(chunk + 1u); },
            [](int) noexcept { return false; });
        CHECK_FALSE(resOverCommit.ok);
        CHECK(resOverCommit.error == -EIO);
    }

    // runDirectDmaChunks: stall limit (16 allowed, 17th terminates) on 0-commits and -EINTR, plus reset on progress.
    {
        int zeroCommitCalls = 0;
        const DirectDmaResult resZeroStall = runDirectDmaChunks(
            16u,
            [](std::size_t, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                off = 0u;
                chunk = rem;
                return 0;
            },
            [&](std::size_t, std::size_t) noexcept -> long {
                ++zeroCommitCalls;
                return 0;
            },
            [](int) noexcept { return true; });
        CHECK_FALSE(resZeroStall.ok);
        CHECK(resZeroStall.error == -EIO);
        CHECK(resZeroStall.transferred == 0u);
        CHECK(zeroCommitCalls == 17);

        int eintrBeginCalls = 0;
        const DirectDmaResult resBeginStall = runDirectDmaChunks(
            16u,
            [&](std::size_t, std::size_t, std::size_t&, std::size_t&) noexcept {
                ++eintrBeginCalls;
                return -EINTR;
            },
            [](std::size_t, std::size_t) noexcept -> long { return 0; },
            [](int) noexcept { return true; });
        CHECK_FALSE(resBeginStall.ok);
        CHECK(resBeginStall.error == -EINTR);
        CHECK(eintrBeginCalls == 17);

        int eintrCommitCalls = 0;
        const DirectDmaResult resCommitStall = runDirectDmaChunks(
            16u,
            [](std::size_t, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                off = 0u;
                chunk = rem;
                return 0;
            },
            [&](std::size_t, std::size_t) noexcept -> long {
                ++eintrCommitCalls;
                return -EINTR;
            },
            [](int) noexcept { return true; });
        CHECK_FALSE(resCommitStall.ok);
        CHECK(resCommitStall.error == -EINTR);
        CHECK(eintrCommitCalls == 17);

        // 16 stalls -> progress -> stall counter resets -> 16 more stalls -> finishes cleanly.
        int beginAttempt = 0, commitAttempt = 0;
        const DirectDmaResult resReset = runDirectDmaChunks(
            32u,
            [&](std::size_t done, std::size_t /*rem*/, std::size_t& off, std::size_t& chunk) noexcept {
                if (done == 0u && beginAttempt < 16)
                {
                    ++beginAttempt;
                    return -EINTR;
                }
                off = done;
                chunk = 16u;
                return 0;
            },
            [&](std::size_t off, std::size_t chunk) noexcept -> long {
                if (off == 16u && commitAttempt < 16)
                {
                    ++commitAttempt;
                    return 0;
                }
                return static_cast<long>(chunk);
            },
            [](int) noexcept { return false; });
        CHECK(resReset.ok);
        CHECK(resReset.transferred == 32u);
    }
}

TEST_CASE("imx6 direct-dma: runDirectDmaChunks aborts cleanly on -ECANCELED without invoking recoverFn",
          "[imx6][dma][cancel]")
{
    CHECK_FALSE(isRecoverableDmaError(-ECANCELED));

    SECTION("immediate -ECANCELED from beginFn before any chunk (done == 0)")
    {
        int beginCount = 0;
        int commitCount = 0;
        int recoverCount = 0;

        const DirectDmaResult res = runDirectDmaChunks(
            64u,
            [&](std::size_t done, std::size_t rem, std::size_t& /*off*/, std::size_t& /*chunk*/) noexcept {
                CHECK(done == 0u);
                CHECK(rem == 64u);
                ++beginCount;
                return -ECANCELED;
            },
            [&](std::size_t, std::size_t) noexcept -> long {
                ++commitCount;
                return 0;
            },
            [&](int) noexcept {
                ++recoverCount;
                return true;
            });

        CHECK_FALSE(static_cast<bool>(res));
        CHECK_FALSE(res.ok);
        CHECK(res.error == -ECANCELED);
        CHECK(res.transferred == 0u);
        CHECK(beginCount == 1);
        CHECK(commitCount == 0);
        CHECK(recoverCount == 0);
    }

    SECTION("mid-transfer -ECANCELED from beginFn after chunk 1 (done > 0)")
    {
        constexpr std::size_t kChunk1 = 16u;
        int beginCount = 0;
        int commitCount = 0;
        int recoverCount = 0;

        const DirectDmaResult res = runDirectDmaChunks(
            64u,
            [&](std::size_t done, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept {
                ++beginCount;
                if (beginCount == 1)
                {
                    CHECK(done == 0u);
                    CHECK(rem == 64u);
                    off = 0u;
                    chunk = kChunk1;
                    return 0;
                }
                CHECK(done == kChunk1);
                CHECK(rem == 64u - kChunk1);
                return -ECANCELED;
            },
            [&](std::size_t off, std::size_t chunk) noexcept -> long {
                ++commitCount;
                CHECK(off == 0u);
                CHECK(chunk == kChunk1);
                return static_cast<long>(chunk);
            },
            [&](int) noexcept {
                ++recoverCount;
                return true;
            });

        CHECK_FALSE(static_cast<bool>(res));
        CHECK_FALSE(res.ok);
        CHECK(res.error == -ECANCELED);
        CHECK(res.transferred == kChunk1);
        CHECK(beginCount == 2);
        CHECK(commitCount == 1);
        CHECK(recoverCount == 0);
    }
}

TEST_CASE("imx6 codec: packTdm undithered parity and TpdfDitherState determinism, LSB bound, and digital zero "
          "preservation",
          "[imx6][codec][dither]")
{
    constexpr std::array<int, 6> kCounts {1, 3, 4, 15, 64, 67};
    constexpr int kCh = platform::imx6::boards::kMainPcmChannels;

    for (const int frames : kCounts)
    {
        INFO("frames=" << frames);
        const auto n = static_cast<std::size_t>(frames);

        std::array<std::vector<float>, 8> bufs;
        for (int c = 0; c < 8; ++c)
        {
            bufs[static_cast<std::size_t>(c)].resize(n);
            for (int i = 0; i < frames; ++i)
            {
                const double phase = 0.13 * static_cast<double>(i + 1) + 0.41 * static_cast<double>(c + 1);
                float v = 0.7f * static_cast<float>(std::sin(phase));
                if (i == 0 && c == 0)
                    v = 1.25f;
                else if (i == 0 && c == 1)
                    v = -1.25f;
                else if ((i % 9) == 4)
                    v = 0.0f;
                bufs[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] = v;
            }
        }

        // Leave pair 2 (out56) null to verify null channel handling alongside active pairs.
        const std::array<const float*, 8> ptrs {
            bufs[0].data(), bufs[1].data(), bufs[2].data(), bufs[3].data(),
            nullptr,        nullptr,        bufs[6].data(), bufs[7].data(),
        };

        // 1. Undithered packTdm(..., nullptr) parity against scalar toS16(src[i] * gain).
        for (const float gain : {1.0f, 0.75f, 0.0f})
        {
            std::vector<std::int16_t> tdm(n * static_cast<std::size_t>(kCh), -1);
            packTdm(ptrs, frames, platform::imx6::boards::kTdmMap, gain, tdm.data(), nullptr);

            for (int i = 0; i < frames; ++i)
            {
                const std::size_t base = static_cast<std::size_t>(i) * static_cast<std::size_t>(kCh);
                for (int p = 0; p < kTdmPairs; ++p)
                {
                    const auto& slot = platform::imx6::boards::kTdmMap[static_cast<std::size_t>(p)];
                    const float* pl = ptrs[static_cast<std::size_t>(2 * p)];
                    const float* pr = ptrs[static_cast<std::size_t>(2 * p + 1)];
                    const std::int16_t expL =
                        pl != nullptr ? platform::shared::toS16(pl[static_cast<std::size_t>(i)] * gain) : 0;
                    const std::int16_t expR =
                        pr != nullptr ? platform::shared::toS16(pr[static_cast<std::size_t>(i)] * gain) : 0;
                    REQUIRE(tdm[base + static_cast<std::size_t>(slot.left)] == expL);
                    REQUIRE(tdm[base + static_cast<std::size_t>(slot.right)] == expR);
                }
                for (int odd = 1; odd < kCh; odd += 2)
                    REQUIRE(tdm[base + static_cast<std::size_t>(odd)] == 0);
            }
        }

        // 2. Dithered packTdm(..., &dither): deterministic repeatability on fixed seed & bounded <= 1 LSB perturbation.
        constexpr float kDitherGain = 0.75f;
        std::vector<std::int16_t> undithered(n * static_cast<std::size_t>(kCh));
        packTdm(ptrs, frames, platform::imx6::boards::kTdmMap, kDitherGain, undithered.data(), nullptr);

        TpdfDitherState ditherA {0xCAFEBABEu};
        TpdfDitherState ditherB {0xCAFEBABEu};
        std::vector<std::int16_t> outA(n * static_cast<std::size_t>(kCh));
        std::vector<std::int16_t> outB(n * static_cast<std::size_t>(kCh));
        packTdm(ptrs, frames, platform::imx6::boards::kTdmMap, kDitherGain, outA.data(), &ditherA);
        packTdm(ptrs, frames, platform::imx6::boards::kTdmMap, kDitherGain, outB.data(), &ditherB);

        REQUIRE(std::memcmp(outA.data(), outB.data(), outA.size() * sizeof(std::int16_t)) == 0);
        CHECK(ditherA.state == ditherB.state);

        int diffCount = 0;
        for (std::size_t idx = 0; idx < outA.size(); ++idx)
        {
            const int diff = std::abs(static_cast<int>(outA[idx]) - static_cast<int>(undithered[idx]));
            REQUIRE(diff <= 1);
            if (diff != 0)
                ++diffCount;
        }
        if (frames >= 64)
            CHECK(diffCount > 0);

        // 3. Exact digital silence preservation: 0.0f / -0.0f input stays 0 even with active dither & gain != 0.
        std::vector<float> posZero(n, 0.0f);
        std::vector<float> negZero(n, -0.0f);
        const std::array<const float*, 8> zeroPtrs {
            posZero.data(), negZero.data(), posZero.data(), negZero.data(),
            posZero.data(), negZero.data(), posZero.data(), negZero.data(),
        };
        constexpr std::uint32_t kSeed = 0x13572468u;
        TpdfDitherState zeroDither {kSeed};
        std::vector<std::int16_t> zeroOut(n * static_cast<std::size_t>(kCh), -1);
        packTdm(zeroPtrs, frames, platform::imx6::boards::kTdmMap, 1.0f, zeroOut.data(), &zeroDither);
        for (const std::int16_t s : zeroOut)
            REQUIRE(s == 0);
        CHECK(zeroDither.state == kSeed);
    }
}

TEST_CASE("imx6 analog loop: kStockDac7811Lut and stockDac7811Code match stock exponential law across 1024 entries",
          "[imx6][dac]")
{
    auto evalStockDac7811Lut = [](int i) -> int {
        if (i <= 56)
            return 4;
        const double t = static_cast<double>(i - 56) / static_cast<double>(1023 - 56);
        const double raw = 4.0 * std::pow(3276.0 / 4.0, t);
        const int rounded = static_cast<int>(raw + 0.5);
        return std::clamp(rounded, 4, 3276);
    };

    REQUIRE(kStockDac7811Lut.size() == 1024u);
    REQUIRE(stockDac7811Lut().size() == 1024u);

    for (int i = 0; i <= 1023; ++i)
    {
        INFO("i=" << i);
        const int expected = evalStockDac7811Lut(i);
        CHECK(kStockDac7811Lut[static_cast<std::size_t>(i)] == expected);
        CHECK(stockDac7811Lut()[static_cast<std::size_t>(i)] == expected);
        CHECK(stockDac7811Code(i) == static_cast<unsigned>(expected));
    }

    CHECK(stockDac7811Code(-5) == 4u);
    CHECK(stockDac7811Code(-1) == 4u);
    CHECK(stockDac7811Code(1024) == 3276u);
    CHECK(stockDac7811Code(2000) == 3276u);
}

TEST_CASE("imx6 audio: kUnitLatencyProfiles, findLatencyProfile aliases and audioLatencyMs guards", "[imx6][latency]")
{
    REQUIRE(kUnitLatencyProfiles.size() == 4u);

    const auto* ultra = findLatencyProfile("64x3");
    REQUIRE(ultra != nullptr);
    CHECK(ultra == &kUnitLatencyProfiles[0]);
    CHECK(findLatencyProfile("ultra-low") == ultra);
    CHECK(ultra->periodFrames == 64);
    CHECK(ultra->periods == 3);
    CHECK(ultra->roundTripMs == Catch::Approx(64.0 * 3.0 * 1000.0 / 44100.0).margin(1e-4));

    const auto* low = findLatencyProfile("128x3");
    REQUIRE(low != nullptr);
    CHECK(low == &kUnitLatencyProfiles[1]);
    CHECK(findLatencyProfile("low") == low);
    CHECK(low->periodFrames == 128);
    CHECK(low->periods == 3);
    CHECK(low->roundTripMs == Catch::Approx(128.0 * 3.0 * 1000.0 / 44100.0).margin(1e-4));

    const auto* balanced = findLatencyProfile("256x3");
    REQUIRE(balanced != nullptr);
    CHECK(balanced == &kUnitLatencyProfiles[2]);
    CHECK(findLatencyProfile("balanced") == balanced);
    CHECK(balanced->periodFrames == 256);
    CHECK(balanced->periods == 3);
    CHECK(balanced->roundTripMs == Catch::Approx(256.0 * 3.0 * 1000.0 / 44100.0).margin(1e-4));

    const auto* safe = findLatencyProfile("512x3");
    REQUIRE(safe != nullptr);
    CHECK(safe == &kUnitLatencyProfiles[3]);
    CHECK(findLatencyProfile("safe") == safe);
    CHECK(safe->periodFrames == 512);
    CHECK(safe->periods == 3);
    CHECK(safe->roundTripMs == Catch::Approx(512.0 * 3.0 * 1000.0 / 44100.0).margin(1e-4));

    for (const char* unknown : {"", "32x3", "1024x3", "medium", "64x2", "ULTRA-LOW"})
    {
        INFO("unknown=" << unknown);
        CHECK(findLatencyProfile(unknown) == nullptr);
    }

    // Zero/negative guards.
    CHECK(audioLatencyMs(0, 3) == 0.0f);
    CHECK(audioLatencyMs(-64, 3) == 0.0f);
    CHECK(audioLatencyMs(64, 0) == 0.0f);
    CHECK(audioLatencyMs(64, -3) == 0.0f);
    CHECK(audioLatencyMs(64, 3, 0) == 0.0f);
    CHECK(audioLatencyMs(64, 3, -44100) == 0.0f);
    CHECK(audioLatencyMs(64, 3, 48000) == Catch::Approx(4.0f).margin(1e-5f));
}

TEST_CASE("imx6 midi: fstat(155:0) char device guard and verified DIN realtime queue", "[imx6][midi]")
{
    CHECK(isDinMidiCharDevice(S_IFCHR | 0666u, 155u, 0u));
    CHECK_FALSE(isDinMidiCharDevice(S_IFCHR | 0666u, 156u, 0u)); // /dev/backlight collision guard
    CHECK_FALSE(isDinMidiCharDevice(S_IFCHR | 0666u, 155u, 1u));
    CHECK_FALSE(isDinMidiCharDevice(S_IFREG | 0666u, 155u, 0u));
    CHECK_FALSE(isDinMidiCharDevice(S_IFDIR | 0755u, 155u, 0u));
    CHECK_FALSE(isDinMidiCharDevice(0u, 155u, 0u));

    const auto dir = tempDir("din_guard");
    const auto regPath = (dir / "not_a_char_dev").string();
    const int regFd = ::open(regPath.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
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
    auto countingSubmit = +[](int, std::uint32_t*) noexcept -> int {
        ++submitCalls;
        return 0;
    };
    auto rejectVerify = +[](int) noexcept -> bool { return false; };
    auto acceptVerify = +[](int) noexcept -> bool { return true; };

    submitCalls = 0;
    errno = 0;
    CHECK(queueDinRealtimeVerified(regFd, 0, countingSubmit, rejectVerify) == QueueResult::Disable);
    CHECK(errno == ENODEV);
    CHECK(submitCalls == 0);

    submitCalls = 0;
    CHECK(queueDinRealtimeVerified(regFd, 0, countingSubmit, acceptVerify) == QueueResult::Queued);
    CHECK(submitCalls == 1);

    ::close(regFd);
}

TEST_CASE("imx6 storage: unitVolumes marks BOOTMENU_STICK as system=true and keeps other /media sticks removable",
          "[imx6][storage][d1.5]")
{
    using platform::shared::linux_sys::MountEntry;
    const std::vector<MountEntry> mounts {
        {179, 1, "/mnt/emmc", "rw,relatime", "ext4", "/dev/mmcblk0p1"},
        {8, 1, "/media/usb1", "rw,relatime", "vfat", "/dev/sda1"},
        {8, 17, "/media/usb2", "rw,relatime", "vfat", "/dev/sdb1"},
    };

    // Trailing slash on BOOTMENU_STICK is normalized and still marks /media/usb1 as system=true.
    const auto vols = platform::imx6::unitVolumes(mounts, "/mnt/emmc", "/media/usb1/");
    REQUIRE(vols.size() == 3);
    CHECK(vols[0].id == "internal");
    CHECK_FALSE(vols[0].removable);
    CHECK_FALSE(vols[0].system);

    CHECK(vols[1].mountPoint == "/media/usb1");
    CHECK(vols[1].removable);
    CHECK(vols[1].system);

    CHECK(vols[2].mountPoint == "/media/usb2");
    CHECK(vols[2].removable);
    CHECK_FALSE(vols[2].system);

    // Without bootStick specified, no removable stick is marked system.
    const auto noBoot = platform::imx6::unitVolumes(mounts, "/mnt/emmc", "");
    REQUIRE(noBoot.size() == 3);
    CHECK_FALSE(noBoot[1].system);
    CHECK_FALSE(noBoot[2].system);
}
