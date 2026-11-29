// midi/Merge (Appendix A.2 routing, the v2 merge filter) and midi/Profiles (GM, TORAIZ AS-1; plan §9.5, A.4).
#include "midi/Merge.h"
#include "midi/Profiles.h"

#include <catch_amalgamated.hpp>

#include <string>

namespace
{
constexpr int kDin = 0, kUsb = 1;
constexpr std::uint32_t bit(int p) { return 1u << p; }
} // namespace

TEST_CASE("merge: DIN OUT carries the unit only")
{
    const auto r = midi::route(midi::DinOutMode::Out, midi::UsbOutMode::Out, kDin, kUsb, true);
    CHECK(r.unitOut == (bit(kDin) | bit(kUsb)));
    CHECK(r.from[kDin] == 0);
    CHECK(r.from[kUsb] == 0);
    CHECK(r.thru == 0);
    CHECK_FALSE(r.hardwareThru);
}

TEST_CASE("merge: DIN OUT + MIDI IN merges the DIN input into the unit's output")
{
    const auto r = midi::route(midi::DinOutMode::OutMidiIn, midi::UsbOutMode::Out, kDin, kUsb, true);
    CHECK((r.unitOut & bit(kDin)) != 0);
    CHECK(r.from[kDin] == bit(kDin));
    CHECK(r.thru == 0);
}

TEST_CASE("merge: DIN OUT + USB IN merges the USB input")
{
    const auto r = midi::route(midi::DinOutMode::OutUsbIn, midi::UsbOutMode::Out, kDin, kUsb, true);
    CHECK((r.unitOut & bit(kDin)) != 0);
    CHECK(r.from[kDin] == bit(kUsb));
}

TEST_CASE("merge: DIN THRU (MIDI IN) is the DIN input only, in hardware where the socket has it")
{
    auto r = midi::route(midi::DinOutMode::ThruMidiIn, midi::UsbOutMode::Out, kDin, kUsb, true);
    CHECK((r.unitOut & bit(kDin)) == 0);
    CHECK((r.thru & bit(kDin)) != 0);
    CHECK(r.hardwareThru);
    CHECK(r.from[kDin] == 0); // the socket passes it, no software copy
    r = midi::route(midi::DinOutMode::ThruMidiIn, midi::UsbOutMode::Out, kDin, kUsb, false);
    CHECK_FALSE(r.hardwareThru);
    CHECK(r.from[kDin] == bit(kDin)); // the desktop: software thru
}

TEST_CASE("merge: DIN THRU (USB IN) is the USB input only, in software")
{
    const auto r = midi::route(midi::DinOutMode::ThruUsbIn, midi::UsbOutMode::Out, kDin, kUsb, true);
    CHECK((r.unitOut & bit(kDin)) == 0);
    CHECK((r.thru & bit(kDin)) != 0);
    CHECK_FALSE(r.hardwareThru);
    CHECK(r.from[kDin] == bit(kUsb));
}

TEST_CASE("merge: USB-B OUT and OUT + MIDI IN")
{
    auto r = midi::route(midi::DinOutMode::Out, midi::UsbOutMode::Out, kDin, kUsb, true);
    CHECK((r.unitOut & bit(kUsb)) != 0);
    CHECK(r.from[kUsb] == 0);
    r = midi::route(midi::DinOutMode::Out, midi::UsbOutMode::OutMidiIn, kDin, kUsb, true);
    CHECK((r.unitOut & bit(kUsb)) != 0);
    CHECK(r.from[kUsb] == bit(kDin));
}

TEST_CASE("merge: further ports carry the unit's output; absent DIN / USB ports are ignored")
{
    auto r = midi::route(midi::DinOutMode::ThruMidiIn, midi::UsbOutMode::Out, kDin, kUsb, true, bit(kDin) | bit(4));
    CHECK(r.unitOut == (bit(kUsb) | bit(4))); // the DIN THRU wins over "other outputs"
    r = midi::route(midi::DinOutMode::OutMidiIn, midi::UsbOutMode::OutMidiIn, -1, -1, false, bit(3));
    CHECK(r.unitOut == bit(3));
    for (auto f : r.from)
        CHECK(f == 0);
}

TEST_CASE("merge: incoming clock and transport are filtered while the unit sends its own, FE passes")
{
    midi::OwnOutput own;
    for (std::uint8_t s : {0xF8, 0xFA, 0xFB, 0xFC, 0xF2, 0xFE, 0x90, 0xF0})
        CHECK(midi::mergePasses(s, own));
    own.clock = true;
    CHECK_FALSE(midi::mergePasses(0xF8, own));
    CHECK(midi::mergePasses(0xFA, own));
    own.startStop = true;
    for (std::uint8_t s : {0xFA, 0xFB, 0xFC})
        CHECK_FALSE(midi::mergePasses(s, own));
    CHECK(midi::mergePasses(0xF2, own));
    own.songPosition = true;
    CHECK_FALSE(midi::mergePasses(0xF2, own));
    CHECK(midi::mergePasses(0xFE, own));
    CHECK(midi::mergePasses(0xB0, own));
}

TEST_CASE("profiles: generic MIDI is GM, four notes, CC1 7/1/2/10, CC2 71-76 at 0")
{
    const auto& p = midi::genericMidi();
    CHECK(p.note2to4);
    CHECK(p.tx->maxNotes == base::kMidiNotesPerStep);
    CHECK(p.tx->numPreamble == 0);
    CHECK(p.cc1[0].cc == 7);
    CHECK(p.cc1[3].cc == 10);
    for (std::size_t i = 0; i < p.cc2.size(); ++i)
    {
        CHECK(p.cc2[i].cc == static_cast<int>(71 + i));
        CHECK(p.cc2[i].value == 0);
    }
    CHECK(midi::ccName(p, 74) == "Cutoff");
    char buf[64];
    midi::ccCaption(p, 7, buf, sizeof buf);
    CHECK(std::string(buf) == "MIDI CC #7 (Volume)");
    midi::ccCaption(p, 3, buf, sizeof buf);
    CHECK(std::string(buf) == "MIDI CC #3");
}

TEST_CASE("profiles: TORAIZ AS-1 is mono, its CC defaults, names and the NRPN 1030 preamble")
{
    const auto& p = midi::toraizAs1();
    CHECK_FALSE(p.note2to4);
    CHECK(p.tx->maxNotes == 1);
    REQUIRE(p.tx->numPreamble == 4);
    const int pre[4][2] = {{99, 8}, {98, 6}, {6, 0}, {38, 1}}; // NRPN 8·128 + 6 = 1030, value 1
    for (int i = 0; i < 4; ++i)
    {
        CHECK(p.tx->preamble[i][0] == pre[i][0]);
        CHECK(p.tx->preamble[i][1] == pre[i][1]);
    }
    const int cc1[4][2] = {{70, 64}, {71, 127}, {78, 64}, {79, 127}};
    for (std::size_t i = 0; i < 4; ++i)
    {
        CHECK(p.cc1[i].cc == cc1[i][0]);
        CHECK(p.cc1[i].value == cc1[i][1]);
    }
    const int cc2[6][2] = {{47, 64}, {54, 64}, {50, 0}, {51, 0}, {52, 0}, {53, 0}}; // lint-ok: CC2 P1-P6 table rows
    for (std::size_t i = 0; i < p.cc2.size(); ++i)
    {
        CHECK(p.cc2[i].cc == cc2[i][0]);
        CHECK(p.cc2[i].value == cc2[i][1]);
    }
    CHECK(p.bankCount == 10);
    CHECK(p.programCount == 99);
    char buf[64];
    midi::ccCaption(p, 3, buf, sizeof buf);
    CHECK(std::string(buf) == "MIDI CC #3 (Arpeggiator / Sequencer BPM)");
    for (int cc : {5, 8, 39, 40, 41, 43, 44, 45, 46, 47, 50, 51, 52, 53, 54, 58, 59, 60, 62, 65, 67, 69, 70, 71, 75, 76,
                   77, 78, 79, 102, 103, 104, 105, 106, 107, 108, 109})
        CHECK_FALSE(midi::ccName(p, cc).empty());
    CHECK(midi::ccName(p, 1).empty());
}

TEST_CASE("profiles: AS-1 BANK U1-U5 / F1-F5 and PROGRAM P01-P99")
{
    char buf[8];
    const char* banks[] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
    for (int i = 0; i < 10; ++i)
    {
        midi::as1BankName(i, buf, sizeof buf);
        CHECK(std::string(buf) == banks[i]);
    }
    midi::as1BankName(42, buf, sizeof buf);
    CHECK(std::string(buf) == "F5");
    midi::as1ProgramName(0, buf, sizeof buf);
    CHECK(std::string(buf) == "P01");
    midi::as1ProgramName(98, buf, sizeof buf);
    CHECK(std::string(buf) == "P99");
    midi::as1ProgramName(127, buf, sizeof buf);
    CHECK(std::string(buf) == "P99");
}

TEST_CASE("profiles: a type change applies the profile's defaults to the track")
{
    const auto t = midi::defaultsFor(midi::toraizAs1());
    CHECK(t.ccNumber[0] == 70);
    CHECK(t.ccValue[1] == 127);
    CHECK(t.ccNumber[4] == 47);
    CHECK(t.ccNumber[4 + base::kKnobs - 1] == 53);
    CHECK(t.bankMsb == 0);
    CHECK(t.bankLsb == 0);
    CHECK(t.program == 0);
    for (bool a : t.ccActive)
        CHECK_FALSE(a);
}
