// The unit's codec map and conversions, the analog loop's DAC law, the MIDI hardware helpers, the USB-B gadget switch
// and the IRQ / kthread placement parsers.
#include "platform/imx6/audio/CodecGroup.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/IrqPlan.h"
#include "platform/imx6/io/UnitMidi.h"
#include "platform/imx6/io/UsbGadget.h"
#include "platform/shared/audio/PcmFormat.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
