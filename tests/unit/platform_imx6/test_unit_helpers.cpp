// The unit's codec map and conversions, the analog loop's DAC law, the MIDI hardware helpers, the USB-B gadget switch
// and the IRQ / kthread placement parsers.
#include "hal/Audio.h"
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

// Reference 32-bit TDM word (SSOT-10): mirrors the packTdm contract for test expectations.
// +1.0f -> 2147483520 (0x7FFFFF80), -1.0f -> -2147483520 (0x80000080), NaN -> 0.
std::int32_t refTdmWord(float sample, float gain) noexcept
{
    if (sample != sample)
        return 0;
    float v = sample * gain;
    v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    float s = v * 2147483648.0f;
    s = s > 2147483520.0f ? 2147483520.0f : (s < -2147483520.0f ? -2147483520.0f : s);
    return static_cast<std::int32_t>(s + (s >= 0.0f ? 0.5f : -0.5f));
}

std::int16_t refTdmHi(float sample, float gain) noexcept
{
    return static_cast<std::int16_t>(refTdmWord(sample, gain) >> 16);
}

std::int16_t refTdmLo(float sample, float gain) noexcept
{
    return static_cast<std::int16_t>(refTdmWord(sample, gain)); // low 16 bits (truncated)
}
} // namespace

TEST_CASE("imx6 codec: the TDM map puts each logical pair on its even slots as 32-bit HI/LO words (SSOT-10)")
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
    auto expectPair = [&](int frame, int slot, float sample, float gain) {
        CHECK(at(frame, slot) == refTdmHi(sample, gain));
        CHECK(at(frame, slot + 1) == refTdmLo(sample, gain));
    };

    // MAIN L/R at slots 12/14 (even) with LO16 at 13/15.
    expectPair(0, 12, 0.01f, 1.0f);
    expectPair(0, 14, 0.02f, 1.0f);
    // OUT 3 (pair 1 left, ch index 2) frame 1 -> slot 8.
    expectPair(1, 8, 0.06f, 1.0f);
    // OUT 8 (pair 3 right, ch index 7) frame 2 -> slot 2.
    expectPair(2, 2, 0.24f, 1.0f);

    // Every mapped even slot's odd neighbor carries the low half (no free odd slots in default map).
    for (int frame = 0; frame < frames; ++frame)
    {
        for (int p = 0; p < kTdmPairs; ++p)
        {
            const auto& slot = platform::imx6::boards::kTdmMap[static_cast<std::size_t>(p)];
            const float* pl = ptr[static_cast<std::size_t>(2 * p)];
            const float* pr = ptr[static_cast<std::size_t>(2 * p + 1)];
            const auto base = static_cast<std::size_t>(frame * 16);
            const auto fl = pl[static_cast<std::size_t>(frame)];
            const auto fr = pr[static_cast<std::size_t>(frame)];
            CHECK(out[base + static_cast<std::size_t>(slot.left)] == refTdmHi(fl, 1.0f));
            CHECK(out[base + static_cast<std::size_t>(slot.left + 1)] == refTdmLo(fl, 1.0f));
            CHECK(out[base + static_cast<std::size_t>(slot.right)] == refTdmHi(fr, 1.0f));
            CHECK(out[base + static_cast<std::size_t>(slot.right + 1)] == refTdmLo(fr, 1.0f));
        }
    }

    // -6 dB and silent pairs: null channel keeps its even/odd slot pair at 0.
    ptr[2] = ptr[3] = nullptr;
    packTdm(ptr, frames, platform::imx6::boards::kTdmMap, 0.5f, out.data());
    expectPair(0, 12, 0.01f, 0.5f); // MAIN L scaled
    CHECK(at(0, 8) == 0);            // OUT 3-4 L slot (null) high
    CHECK(at(0, 9) == 0);            // OUT 3-4 L slot (null) low
    CHECK(at(0, 10) == 0);           // OUT 3-4 R slot (null) high
    CHECK(at(0, 11) == 0);           // OUT 3-4 R slot (null) low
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

        // 4. packTdm across odd/even frame counts: 32-bit HI/LO word contract (SSOT-10).
        // Even mapped slot stores word >> 16; odd slot stores low 16 bits when the next slot is unmapped.
        // +FS -> 0x7FFF/0xFF80 (2147483520), -FS -> 0x8000/0x0080 (-2147483520), NaN -> 0.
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
        logicalBufs[0][0] = 1.5f;  // saturates to +FS
        logicalBufs[1][0] = -1.5f; // saturates to -FS
        if (frames > 1)
        {
            logicalBufs[0][1] = std::numeric_limits<float>::quiet_NaN();
            logicalBufs[1][1] = std::numeric_limits<float>::infinity();
        }

        // Leave logical[2] (out34 L) and logical[5] (out56 R) null to verify null channels stay 0.
        std::array<const float*, 8> logicalPtrs {
            logicalBufs[0].data(), logicalBufs[1].data(), nullptr, logicalBufs[3].data(),
            logicalBufs[4].data(), nullptr,               logicalBufs[6].data(), logicalBufs[7].data(),
        };
        std::vector<std::int16_t> tdm(n * platform::imx6::boards::kMainPcmChannels, -1);
        packTdm(logicalPtrs, frames, platform::imx6::boards::kTdmMap, 1.0f, tdm.data());

        const auto& mainLSlot = platform::imx6::boards::kTdmMap[0].left;
        const auto& mainRSlot = platform::imx6::boards::kTdmMap[0].right;
        CHECK(tdm[static_cast<std::size_t>(mainLSlot)] == static_cast<std::int16_t>(0x7FFF)); // +FS hi
        CHECK(tdm[static_cast<std::size_t>(mainLSlot + 1)] == static_cast<std::int16_t>(0xFF80)); // +FS lo
        CHECK(tdm[static_cast<std::size_t>(mainRSlot)] == static_cast<std::int16_t>(-32768)); // -FS hi (0x8000)
        CHECK(tdm[static_cast<std::size_t>(mainRSlot + 1)] == static_cast<std::int16_t>(0x0080)); // -FS lo
        if (frames > 1)
        {
            const std::size_t base1 = 1 * static_cast<std::size_t>(platform::imx6::boards::kMainPcmChannels);
            CHECK(tdm[base1 + static_cast<std::size_t>(mainLSlot)] == 0);     // NaN -> 0 hi
            CHECK(tdm[base1 + static_cast<std::size_t>(mainLSlot + 1)] == 0); // NaN -> 0 lo
            CHECK(tdm[base1 + static_cast<std::size_t>(mainRSlot)] == static_cast<std::int16_t>(0x7FFF)); // +Inf clamps +FS
            CHECK(tdm[base1 + static_cast<std::size_t>(mainRSlot + 1)] == static_cast<std::int16_t>(0xFF80));
        }
        for (int i = 0; i < frames; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            const std::size_t base = ui * static_cast<std::size_t>(platform::imx6::boards::kMainPcmChannels);
            for (int p = 0; p < kTdmPairs; ++p)
            {
                const auto& slot = platform::imx6::boards::kTdmMap[static_cast<std::size_t>(p)];
                const float* pl = logicalPtrs[static_cast<std::size_t>(2 * p)];
                const float* pr = logicalPtrs[static_cast<std::size_t>(2 * p + 1)];
                const std::int32_t wl = pl != nullptr ? refTdmWord(pl[ui], 1.0f) : 0;
                const std::int32_t wr = pr != nullptr ? refTdmWord(pr[ui], 1.0f) : 0;
                REQUIRE(tdm[base + static_cast<std::size_t>(slot.left)] == static_cast<std::int16_t>(wl >> 16));
                REQUIRE(tdm[base + static_cast<std::size_t>(slot.right)] == static_cast<std::int16_t>(wr >> 16));
                // No explicit mapping occupies slot+1 in the default map, so low half is stored.
                REQUIRE(tdm[base + static_cast<std::size_t>(slot.left + 1)] == static_cast<std::int16_t>(wl));
                REQUIRE(tdm[base + static_cast<std::size_t>(slot.right + 1)] == static_cast<std::int16_t>(wr));
            }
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

        // 1. Undithered packTdm(..., nullptr) parity against the 32-bit HI/LO contract.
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
                    const std::int32_t wl = pl != nullptr ? refTdmWord(pl[static_cast<std::size_t>(i)], gain) : 0;
                    const std::int32_t wr = pr != nullptr ? refTdmWord(pr[static_cast<std::size_t>(i)], gain) : 0;
                    REQUIRE(tdm[base + static_cast<std::size_t>(slot.left)] == static_cast<std::int16_t>(wl >> 16));
                    REQUIRE(tdm[base + static_cast<std::size_t>(slot.right)] == static_cast<std::int16_t>(wr >> 16));
                    // Default map: even slots only, so slot+1 is unmapped and receives the low 16 bits.
                    REQUIRE(tdm[base + static_cast<std::size_t>(slot.left + 1)] == static_cast<std::int16_t>(wl));
                    REQUIRE(tdm[base + static_cast<std::size_t>(slot.right + 1)] == static_cast<std::int16_t>(wr));
                }
            }
        }

        // 2. Dithered packTdm(..., &dither): deterministic repeatability on fixed seed and bounded <= 2 LSB
        // perturbation at the 32-bit word level (non-zero samples only): TPDF in [-1,+1] LSB plus
        // round-half-away (+/-0.5) can shift the rounded word by up to 2 LSB vs undithered.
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

        auto wordFromHiLo = [](std::int16_t hi, std::int16_t lo) -> std::int32_t {
            return (static_cast<std::int32_t>(static_cast<std::uint16_t>(hi)) << 16)
                   | static_cast<std::int32_t>(static_cast<std::uint16_t>(lo));
        };
        int diffCount = 0;
        for (int i = 0; i < frames; ++i)
        {
            const std::size_t base = static_cast<std::size_t>(i) * static_cast<std::size_t>(kCh);
            for (int p = 0; p < kTdmPairs; ++p)
            {
                const auto& slot = platform::imx6::boards::kTdmMap[static_cast<std::size_t>(p)];
                const float* pl = ptrs[static_cast<std::size_t>(2 * p)];
                const float* pr = ptrs[static_cast<std::size_t>(2 * p + 1)];
                for (int lr = 0; lr < 2; ++lr)
                {
                    const float* src = (lr == 0) ? pl : pr;
                    const int s = (lr == 0) ? slot.left : slot.right;
                    const std::int32_t wA = wordFromHiLo(outA[base + static_cast<std::size_t>(s)],
                                                         outA[base + static_cast<std::size_t>(s + 1)]);
                    const std::int32_t wU = wordFromHiLo(undithered[base + static_cast<std::size_t>(s)],
                                                         undithered[base + static_cast<std::size_t>(s + 1)]);
                    if (src == nullptr || src[static_cast<std::size_t>(i)] == 0.0f)
                    {
                        REQUIRE(wA == 0);
                        continue;
                    }
                    const std::int64_t diff = static_cast<std::int64_t>(wA) - static_cast<std::int64_t>(wU);
                    REQUIRE(std::llabs(diff) <= 2);
                    if (diff != 0)
                        ++diffCount;
                }
            }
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

namespace
{
std::int32_t refPhonesWord(float sample, float gain) noexcept
{
    if (sample != sample)
        return 0;
    float v = sample * gain;
    v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    float s = v * 8388608.0f;
    s = s + (s >= 0.0f ? 0.5f : -0.5f);
    const int w = static_cast<int>(s);
    return w > 8388607 ? 8388607 : (w < -8388608 ? -8388608 : w);
}
} // namespace

TEST_CASE("imx6 codec: PhonesOutput 64-frame delay, silence, wrap, clamp, NaN and reset", "[imx6][codec][phones]")
{
    constexpr int kDelay = platform::imx6::io::PhonesOutput::kDelayFrames;
    STATIC_REQUIRE(kDelay == 64);

    platform::imx6::io::PhonesOutput phones;

    // 1) Initial 64 frames: outputs exactly 64 frames of silence while history fills.
    std::array<float, 64> inL {};
    std::array<float, 64> inR {};
    for (int i = 0; i < 64; ++i)
    {
        inL[static_cast<std::size_t>(i)] = 0.25f + 0.001f * static_cast<float>(i);
        inR[static_cast<std::size_t>(i)] = -0.25f - 0.001f * static_cast<float>(i);
    }
    std::array<std::int32_t, 64 * 2> out {};
    phones.pack(inL.data(), inR.data(), 64, 1.0f, out.data());
    for (int i = 0; i < 64; ++i)
    {
        INFO("initial silence frame " << i);
        CHECK(out[static_cast<std::size_t>(2 * i)] == 0);
        CHECK(out[static_cast<std::size_t>(2 * i + 1)] == 0);
    }

    // 2) Next 64 frames: exact delayed output of the previous input.
    std::array<float, 64> in2L {};
    std::array<float, 64> in2R {};
    std::array<std::int32_t, 64 * 2> out2 {};
    phones.pack(in2L.data(), in2R.data(), 64, 1.0f, out2.data());
    for (int i = 0; i < 64; ++i)
    {
        INFO("delayed frame " << i);
        CHECK(out2[static_cast<std::size_t>(2 * i)] == refPhonesWord(inL[static_cast<std::size_t>(i)], 1.0f));
        CHECK(out2[static_cast<std::size_t>(2 * i + 1)] == refPhonesWord(inR[static_cast<std::size_t>(i)], 1.0f));
    }

    // 3) Wrap-around across multiple chunk sizes (17 + 47 + 64) with continuous delay.
    platform::imx6::io::PhonesOutput phones2;
    constexpr int total = 17 + 47 + 64;
    std::array<float, total> seqL {};
    std::array<float, total> seqR {};
    for (int i = 0; i < total; ++i)
    {
        seqL[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>((i % 17) - 8);
        seqR[static_cast<std::size_t>(i)] = -0.02f * static_cast<float>((i % 9) - 4);
    }
    std::array<std::int32_t, total * 2> delayed {};
    int produced = 0;
    for (const int chunk : {17, 47, 64})
    {
        phones2.pack(seqL.data() + produced, seqR.data() + produced, chunk, 1.0f,
                     delayed.data() + 2 * produced);
        produced += chunk;
    }
    REQUIRE(produced == total);
    for (int i = 0; i < total; ++i)
    {
        INFO("chunked frame " << i);
        const std::int32_t expL = (i < kDelay) ? 0 : refPhonesWord(seqL[static_cast<std::size_t>(i - kDelay)], 1.0f);
        const std::int32_t expR = (i < kDelay) ? 0 : refPhonesWord(seqR[static_cast<std::size_t>(i - kDelay)], 1.0f);
        CHECK(delayed[static_cast<std::size_t>(2 * i)] == expL);
        CHECK(delayed[static_cast<std::size_t>(2 * i + 1)] == expR);
    }

    // 4) Clamping at +/-1.0f and >1.0f to [-8388608, 8388607], NaN -> 0.
    platform::imx6::io::PhonesOutput phones3;
    const std::array<float, 8> clampL {1.0f, -1.0f, 1.5f, -1.5f, std::numeric_limits<float>::quiet_NaN(),
                                       std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 0.5f};
    const std::array<float, 8> clampR {-1.0f, 1.0f, -2.0f, 2.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, -0.5f};
    std::array<std::int32_t, 8 * 2> warmup {};
    phones3.pack(clampL.data(), clampR.data(), 8, 1.0f, warmup.data());
    for (auto s : warmup)
        CHECK(s == 0); // first 8 frames were silence (delay not yet elapsed)

    // Push 56 more silent frames to complete the 64-frame delay, then read the clamped frame.
    std::array<float, 56> zero56 {};
    std::array<std::int32_t, 56 * 2> pad {};
    phones3.pack(zero56.data(), zero56.data(), 56, 1.0f, pad.data());
    for (auto s : pad)
        CHECK(s == 0);

    std::array<float, 8> tail {};
    std::array<std::int32_t, 8 * 2> got {};
    phones3.pack(tail.data(), tail.data(), 8, 1.0f, got.data());
    CHECK(got[0] == 8388607);   // +1.0f
    CHECK(got[1] == -8388608);  // -1.0f (R[0])
    CHECK(got[2] == -8388608);  // -1.0f
    CHECK(got[3] == 8388607);   // +1.0f
    CHECK(got[4] == 8388607);   // +1.5f clamped
    CHECK(got[5] == -8388608);  // -2.0f clamped
    CHECK(got[6] == -8388608);  // -1.5f clamped
    CHECK(got[7] == 8388607);   // +2.0f clamped
    CHECK(got[8] == 0);         // NaN
    CHECK(got[9] == 0);         // NaN
    CHECK(got[10] == 8388607);  // +Inf -> clamp +1.0
    CHECK(got[11] == 0);        // 0.0
    CHECK(got[12] == -8388608); // -Inf -> clamp -1.0
    CHECK(got[13] == 0);        // 0.0
    CHECK(got[14] == refPhonesWord(0.5f, 1.0f));
    CHECK(got[15] == refPhonesWord(-0.5f, 1.0f));

    // 5) reset() clears history so next output is silence again.
    phones3.reset();
    std::array<float, 4> impulse {1.0f, 1.0f, 1.0f, 1.0f};
    std::array<std::int32_t, 4 * 2> afterReset {};
    phones3.pack(impulse.data(), impulse.data(), 4, 1.0f, afterReset.data());
    for (auto s : afterReset)
        CHECK(s == 0);
}

TEST_CASE("imx6 codec: softClipDacUnit and softClip pack mode (C1 DAC limiter)", "[imx6][codec][softclip]")
{
    // |v| <= 0.95f: identity (bit-exact linear, no rounding).
    CHECK(softClipDacUnit(-0.9f) == -0.9f);
    CHECK(softClipDacUnit(0.0f) == 0.0f);
    CHECK(softClipDacUnit(0.95f) == 0.95f);
    CHECK(softClipDacUnit(-0.95f) == -0.95f);

    // NaN / +/-Inf -> 0.
    CHECK(softClipDacUnit(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    CHECK(softClipDacUnit(std::numeric_limits<float>::infinity()) == 0.0f);
    CHECK(softClipDacUnit(-std::numeric_limits<float>::infinity()) == 0.0f);

    // Extreme overload: strictly monotonic inside knee transition; at extreme overload
    // float32 tanh((a-0.95)/0.049) saturates to 1.0f above a~1.4f, so v=-2.0f and
    // v=-5.0f both yield -0.999f. Assert non-decreasing (<=) there and strictly inside
    // full-scale (not hard-clipped flat-top).
    const float o96 = softClipDacUnit(-0.96f);  // sample=1.92f, gain=-0.5f -> v=-0.96f (just above knee)
    const float o100 = softClipDacUnit(-1.00f); // sample=2.0f,  gain=-0.5f -> v=-1.00f (knee transition)
    const float o105 = softClipDacUnit(-1.05f); // sample=2.1f,  gain=-0.5f -> v=-1.05f (knee transition)
    const float o5 = softClipDacUnit(-5.0f);    // sample=10.0f, gain=-0.5f -> v=-5.0f (extreme overload)
    CHECK(o105 < o100);     // strictly monotonic inside knee transition
    CHECK(o100 < o96);
    CHECK(o96 < -0.95f);
    CHECK(o5 <= o105);      // non-decreasing at extreme overload (float32 tanh saturation)
    CHECK(o5 > -0.9995f);   // strictly inside full-scale (not hard-clipped flat-top)
    CHECK(std::fabs(o5) < 1.0f);

    auto tdmWord = [](const std::array<std::int16_t, 16>& fr, int slot) -> std::int32_t {
        return (static_cast<std::int32_t>(static_cast<std::uint16_t>(fr[static_cast<std::size_t>(slot)])) << 16)
               | static_cast<std::int32_t>(static_cast<std::uint16_t>(fr[static_cast<std::size_t>(slot + 1)]));
    };

    // TDM pack: in-knee (v=-0.9f) softClip=true is bit-exact identical to softClip=false.
    {
        std::array<float, 1> sL {1.8f};  // gain -0.5 -> v=-0.9f
        std::array<float, 1> sR {0.0f};
        std::array<const float*, 8> ptrs {sL.data(), sR.data(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
        std::array<std::int16_t, 16> hard {};
        std::array<std::int16_t, 16> soft {};
        packTdm(ptrs, 1, platform::imx6::boards::kTdmMap, -0.5f, hard.data(), nullptr, false);
        packTdm(ptrs, 1, platform::imx6::boards::kTdmMap, -0.5f, soft.data(), nullptr, true);
        CHECK(soft == hard);
    }

    // TDM pack: strict monotonicity inside knee transition; extreme overload saturates
    // in float32 tanh but must stay non-decreasing and strictly inside full-scale.
    {
        std::array<float, 1> s192 {1.92f}; // v=-0.96f, just above knee
        std::array<float, 1> s20 {2.0f};   // v=-1.00f, knee transition
        std::array<float, 1> s21 {2.1f};   // v=-1.05f, knee transition
        std::array<float, 1> s10 {10.0f};  // v=-5.0f, extreme overload (float32 tanh saturation)
        std::array<float, 1> s0 {0.0f};
        auto packOne = [&](float* samp) {
            std::array<const float*, 8> ptrs {samp, s0.data(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
            std::array<std::int16_t, 16> out {};
            packTdm(ptrs, 1, platform::imx6::boards::kTdmMap, -0.5f, out.data(), nullptr, true);
            return out;
        };
        const auto w96 = tdmWord(packOne(s192.data()), platform::imx6::boards::kTdmMap[0].left);
        const auto w100 = tdmWord(packOne(s20.data()), platform::imx6::boards::kTdmMap[0].left);
        const auto w105 = tdmWord(packOne(s21.data()), platform::imx6::boards::kTdmMap[0].left);
        const auto w10 = tdmWord(packOne(s10.data()), platform::imx6::boards::kTdmMap[0].left);
        const std::int32_t hardFullNeg = refTdmWord(10.0f, -0.5f); // hard clamp -> -2147483520
        CHECK(w105 < w100);              // strictly monotonic inside knee transition
        CHECK(w100 < w96);
        CHECK(w10 <= w105);              // non-decreasing at extreme overload (float32 tanh saturation)
        CHECK(w10 > hardFullNeg);        // NOT flat-top hard-clip at -FS
        CHECK(w10 < 0x7fffffff);         // strictly below full-scale ceiling
        CHECK(w10 > -2147483647 - 1);    // sane range
    }

    // TDM pack: NaN/+Inf/-Inf with softClip=true -> 0.
    {
        std::array<float, 1> sNan {std::numeric_limits<float>::quiet_NaN()};
        std::array<float, 1> sPInf {std::numeric_limits<float>::infinity()};
        std::array<float, 1> sNInf {-std::numeric_limits<float>::infinity()};
        std::array<float, 1> s0 {0.0f};
        auto packOne = [&](float* l, float* r) {
            std::array<const float*, 8> ptrs {l, r, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
            std::array<std::int16_t, 16> out {};
            packTdm(ptrs, 1, platform::imx6::boards::kTdmMap, 1.0f, out.data(), nullptr, true);
            return out;
        };
        const auto nanOut = packOne(sNan.data(), s0.data());
        const auto infOut = packOne(sPInf.data(), sNInf.data());
        CHECK(tdmWord(nanOut, platform::imx6::boards::kTdmMap[0].left) == 0);
        CHECK(tdmWord(infOut, platform::imx6::boards::kTdmMap[0].left) == 0);
        CHECK(tdmWord(infOut, platform::imx6::boards::kTdmMap[0].right) == 0);
    }

    // PhonesOutput: in-knee (v=-0.9f) softClip=true bit-exact identical to softClip=false.
    {
        platform::imx6::io::PhonesOutput phHard;
        platform::imx6::io::PhonesOutput phSoft;
        std::array<float, 64> inL {};
        std::array<float, 64> inR {};
        inL.fill(1.8f); // gain -0.5 -> v=-0.9f
        inR.fill(1.8f);
        std::array<std::int32_t, 64 * 2> warmH {}, warmS {};
        phHard.pack(inL.data(), inR.data(), 64, -0.5f, warmH.data(), false);
        phSoft.pack(inL.data(), inR.data(), 64, -0.5f, warmS.data(), true);
        std::array<float, 64> tail {};
        std::array<std::int32_t, 64 * 2> outH {}, outS {};
        phHard.pack(tail.data(), tail.data(), 64, -0.5f, outH.data(), false);
        phSoft.pack(tail.data(), tail.data(), 64, -0.5f, outS.data(), true);
        CHECK(outH == outS);
        CHECK(outH[0] == refPhonesWord(1.8f, -0.5f));
    }

    // PhonesOutput: strict monotonicity inside knee transition; extreme overload saturates
    // in float32 tanh but must stay non-decreasing and strictly inside full-scale.
    {
        platform::imx6::io::PhonesOutput ph96;
        platform::imx6::io::PhonesOutput ph100;
        platform::imx6::io::PhonesOutput ph105;
        platform::imx6::io::PhonesOutput ph10;
        std::array<float, 64> in96 {}; in96.fill(1.92f); // v=-0.96f
        std::array<float, 64> in100 {}; in100.fill(2.0f); // v=-1.00f
        std::array<float, 64> in105 {}; in105.fill(2.1f); // v=-1.05f
        std::array<float, 64> in10 {}; in10.fill(10.0f);  // v=-5.0f, extreme overload
        std::array<float, 64> z {};
        std::array<std::int32_t, 64 * 2> warm96 {}, warm100 {}, warm105 {}, warm10 {};
        std::array<std::int32_t, 64 * 2> out96 {}, out100 {}, out105 {}, out10 {};
        ph96.pack(in96.data(), z.data(), 64, -0.5f, warm96.data(), true);
        ph100.pack(in100.data(), z.data(), 64, -0.5f, warm100.data(), true);
        ph105.pack(in105.data(), z.data(), 64, -0.5f, warm105.data(), true);
        ph10.pack(in10.data(), z.data(), 64, -0.5f, warm10.data(), true);
        ph96.pack(z.data(), z.data(), 64, -0.5f, out96.data(), true);
        ph100.pack(z.data(), z.data(), 64, -0.5f, out100.data(), true);
        ph105.pack(z.data(), z.data(), 64, -0.5f, out105.data(), true);
        ph10.pack(z.data(), z.data(), 64, -0.5f, out10.data(), true);
        const std::int32_t hardFullNeg = refPhonesWord(10.0f, -0.5f); // -8388608
        CHECK(out105[0] < out100[0]);    // strictly monotonic inside knee transition
        CHECK(out100[0] < out96[0]);
        CHECK(out10[0] <= out105[0]);    // non-decreasing at extreme overload (float32 tanh saturation)
        CHECK(out10[0] > hardFullNeg);   // NOT flat-top hard-clip
        CHECK(out10[0] < 8388607);       // strictly below full-scale ceiling
    }

    // PhonesOutput: NaN/+Inf/-Inf with softClip=true -> 0.
    {
        platform::imx6::io::PhonesOutput ph;
        std::array<float, 64> badL {};
        std::array<float, 64> badR {};
        badL.fill(std::numeric_limits<float>::quiet_NaN());
        badR.fill(std::numeric_limits<float>::infinity());
        badR[1] = -std::numeric_limits<float>::infinity();
        std::array<std::int32_t, 64 * 2> warm {}, out {};
        ph.pack(badL.data(), badR.data(), 64, 1.0f, warm.data(), true);
        std::array<float, 64> z {};
        ph.pack(z.data(), z.data(), 64, 1.0f, out.data(), true);
        CHECK(out[0] == 0); // NaN
        CHECK(out[1] == 0); // +Inf
        CHECK(out[3] == 0); // -Inf (R channel of frame 1)
    }
}

TEST_CASE("imx6 codec: AudioStats defaults auxDrops/captureGaps to 0 (W6)", "[imx6][codec][telemetry]")
{
    hal::AudioStats s;
    CHECK(s.periods == 0);
    CHECK(s.xruns == 0);
    CHECK(s.auxDrops == 0);
    CHECK(s.captureGaps == 0);
}
