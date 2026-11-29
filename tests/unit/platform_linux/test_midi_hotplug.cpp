// Raw MIDI naming, a byte round trip through a real ALSA raw MIDI port, and kernel uevent parsing.
#include <catch_amalgamated.hpp>

#include "platform/shared/linux/midi/RawMidi.h"
#include "platform/shared/linux/system/Uevent.h"

#include <alsa/asoundlib.h>
#include <poll.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace std::string_literals;
namespace alsa = platform::shared::linux_alsa;
namespace sys = platform::shared::linux_sys;

TEST_CASE("raw MIDI ports are named and keyed by card id", "[platform_linux]")
{
    CHECK(alsa::rawMidiDevice("UMC1820", 0, 0) == "hw:CARD=UMC1820,DEV=0,SUBDEV=0");
    CHECK(alsa::rawMidiDevice("VirMIDI", 2, 3) == "hw:CARD=VirMIDI,DEV=2,SUBDEV=3");
    // One port: the card's name.
    CHECK(alsa::rawMidiName("UMC1820", 1, 0, 0, "UMC1820 MIDI 1") == "UMC1820");
    // Several: the subdevice's name, trailing blanks off, else card + numbers from 1.
    CHECK(alsa::rawMidiName("MIDISPORT 4x4", 4, 0, 2, "MIDISPORT 4x4 MIDI 3 ") == "MIDISPORT 4x4 MIDI 3");
    CHECK(alsa::rawMidiName("Virtual MIDI", 4, 1, 0, "") == "Virtual MIDI 2-1");
    CHECK(alsa::rawMidiKind("USB-Audio") == hal::MidiPortKind::UsbHost);
    CHECK(alsa::rawMidiKind("VirMIDI") == hal::MidiPortKind::Virtual);
    CHECK(alsa::rawMidiKind("HDA-Intel") == hal::MidiPortKind::Card);
}

TEST_CASE("every listed raw MIDI port has a direction and a unique id", "[platform_linux]")
{
    const auto ports = alsa::listRawMidi();
    for (std::size_t i = 0; i < ports.size(); ++i)
    {
        CHECK((ports[i].info.input || ports[i].info.output));
        CHECK(ports[i].info.id == "raw:" + ports[i].device);
        for (std::size_t j = i + 1; j < ports.size(); ++j)
            CHECK(ports[i].info.id != ports[j].info.id);
    }
}

namespace
{
// The sequencer client of this process whose port `virtual` raw MIDI created (the newest one of our pid).
bool connectOwnVirtualPortToItself()
{
    snd_seq_t* seq = nullptr;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0) < 0)
        return false;
    snd_seq_client_info_t* client = nullptr;
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_t* port = nullptr;
    snd_seq_port_info_alloca(&port);
    const int me = snd_seq_client_id(seq);
    bool connected = false;
    snd_seq_client_info_set_client(client, -1);
    while (! connected && snd_seq_query_next_client(seq, client) >= 0)
    {
        const int c = snd_seq_client_info_get_client(client);
        if (c == me || snd_seq_client_info_get_pid(client) != ::getpid())
            continue;
        snd_seq_port_info_set_client(port, c);
        snd_seq_port_info_set_port(port, -1);
        if (snd_seq_query_next_port(seq, port) < 0)
            continue;
        const int p = snd_seq_port_info_get_port(port);
        snd_seq_port_subscribe_t* sub = nullptr;
        snd_seq_port_subscribe_alloca(&sub);
        snd_seq_addr_t addr {static_cast<unsigned char>(c), static_cast<unsigned char>(p)};
        snd_seq_port_subscribe_set_sender(sub, &addr);
        snd_seq_port_subscribe_set_dest(sub, &addr);
        connected = snd_seq_subscribe_port(seq, sub) >= 0;
    }
    snd_seq_close(seq);
    return connected;
}
} // namespace

TEST_CASE("a raw MIDI port carries bytes out and in (ALSA virtual port, looped in the sequencer)", "[platform_linux]")
{
    if (::access("/dev/snd/seq", R_OK | W_OK) != 0)
        SKIP("no ALSA sequencer on this machine");
    hal::MidiPortInfo info;
    info.id = "raw:virtual";
    info.input = info.output = true;
    auto opened = alsa::openRawMidi(info, "virtual");
    REQUIRE(opened.ok());
    auto& port = *opened.value();
    REQUIRE(port.inputHandle() >= 0);
    REQUIRE(connectOwnVirtualPortToItself());

    const std::vector<std::uint8_t> sent {0x90, 0x3C, 0x64, 0xF8, 0x80, 0x3C, 0x00};
    REQUIRE(port.write(sent) == static_cast<int>(sent.size()));

    std::vector<std::uint8_t> got;
    std::int64_t firstNs = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (got.size() < sent.size() && std::chrono::steady_clock::now() < deadline)
    {
        pollfd fd {port.inputHandle(), POLLIN, 0};
        ::poll(&fd, 1, 50);
        std::uint8_t buffer[64];
        std::int64_t t = 0;
        const int n = port.read(buffer, t);
        REQUIRE(n >= 0);
        if (n > 0 && got.empty())
            firstNs = t;
        got.insert(got.end(), buffer, buffer + n);
    }
    // The sequencer turns bytes into events and back: a running status may be used, the realtime byte keeps order.
    REQUIRE(got.size() >= 6);
    CHECK(got[0] == 0x90);
    CHECK(got[3] == 0xF8);
    CHECK(firstNs > 0);
    CHECK_FALSE(port.lost());
}

TEST_CASE("kernel uevents are parsed, udev's are not", "[platform_linux]")
{
    const auto kernel = "add@/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2:1.0/sound/card3\0"
                             "ACTION=add\0DEVPATH=/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2:1.0/sound/card3\0"
                             "SUBSYSTEM=sound\0SEQNUM=4711\0"s;
    const auto e = sys::parseUevent(kernel);
    REQUIRE(e.has_value());
    CHECK(e->action == "add");
    CHECK(e->subsystem == "sound");
    CHECK(e->devpath.ends_with("/sound/card3"));
    CHECK(e->var("SEQNUM") == "4711");
    CHECK(e->var("MISSING").empty());

    const auto udev = "libudev\0\xfe\xed\xca\xfe"s;
    CHECK_FALSE(sys::parseUevent(udev).has_value());
    CHECK_FALSE(sys::parseUevent(std::string("no header here")).has_value());
    // Truncated in the middle of a field: what is complete is kept.
    const auto cut = sys::parseUevent("remove@/devices/x\0ACTION=remove\0SUBSYS"s);
    REQUIRE(cut.has_value());
    CHECK(cut->action == "remove");
    CHECK(cut->subsystem.empty());
}

TEST_CASE("the hot-plug watch opens and counts nothing while nothing is plugged", "[platform_linux]")
{
    sys::HotplugWatch watch({"sound"});
    if (watch.handle() < 0)
        SKIP("no netlink uevents in this sandbox");
    CHECK(watch.count() == 0);
}
