// ALSA sequencer MIDI ports (platform/shared/linux/midi/SeqMidi, platform/linux LinuxMidiSystem): naming, byte round
// trips through the virtual client and through a subscribed port of another client (SysEx in chunks included), a port
// lost when its client goes, the announce watch. Needs /dev/snd/seq (snd-seq; in CI the snd-seq-dummy "Midi Through"
// client too) — skipped without it.
#include <catch_amalgamated.hpp>

#include "platform/linux/midi/LinuxMidiSystem.h"
#include "platform/shared/linux/midi/SeqMidi.h"

#include <alsa/asoundlib.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <set>
#include <string>
#include <vector>

namespace alsa = platform::shared::linux_alsa;

namespace
{
bool haveSequencer() { return ::access("/dev/snd/seq", R_OK | W_OK) == 0; }

// Another program: a client with one duplex, subscribable port.
class TestClient
{
public:
    explicit TestClient(const char* name)
    {
        if (snd_seq_open(&seq_, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0)
        {
            seq_ = nullptr;
            return;
        }
        snd_seq_set_client_name(seq_, name);
        port_ = snd_seq_create_simple_port(seq_, "port",
                                           SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ | SND_SEQ_PORT_CAP_WRITE |
                                               SND_SEQ_PORT_CAP_SUBS_WRITE,
                                           SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        snd_midi_event_new(4096, &codec_);
        snd_midi_event_no_status(codec_, 1);
    }
    ~TestClient() { close(); }
    void close()
    {
        if (codec_ != nullptr)
            snd_midi_event_free(codec_);
        codec_ = nullptr;
        if (seq_ != nullptr)
            snd_seq_close(seq_);
        seq_ = nullptr;
    }
    bool ok() const { return seq_ != nullptr && port_ >= 0; }
    int client() const { return snd_seq_client_id(seq_); }
    int port() const { return port_; }

    alsa::SeqEndpoint endpoint() const
    {
        alsa::SeqEndpoint e;
        e.client = client();
        e.port = port_;
        e.info.id = "seq:test:port";
        e.info.input = e.info.output = true;
        e.info.kind = hal::MidiPortKind::Sequencer;
        return e;
    }
    // Connects our port to/from the virtual client's ports.
    bool connectToVirtual()
    {
        const int c = findClientOfThisProcess("livesp16");
        if (c < 0)
            return false;
        return snd_seq_connect_to(seq_, port_, c, portNamed(c, "IN")) >= 0 &&
               snd_seq_connect_from(seq_, port_, c, portNamed(c, "OUT")) >= 0;
    }
    void send(const std::vector<std::uint8_t>& bytes)
    {
        snd_midi_event_reset_encode(codec_);
        for (const auto b : bytes)
        {
            snd_seq_event_t ev;
            snd_seq_ev_clear(&ev);
            if (snd_midi_event_encode_byte(codec_, b, &ev) == 1)
            {
                snd_seq_ev_set_source(&ev, static_cast<unsigned char>(port_));
                snd_seq_ev_set_subs(&ev);
                snd_seq_ev_set_direct(&ev);
                snd_seq_event_output_direct(seq_, &ev);
            }
        }
    }
    std::vector<std::uint8_t> receive(std::size_t want)
    {
        std::vector<std::uint8_t> got;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (got.size() < want && std::chrono::steady_clock::now() < deadline)
        {
            snd_seq_event_t* ev = nullptr;
            if (snd_seq_event_input(seq_, &ev) < 0 || ev == nullptr)
            {
                ::usleep(1000);
                continue;
            }
            if (ev->type == SND_SEQ_EVENT_SYSEX)
            {
                const auto* p = static_cast<const std::uint8_t*>(ev->data.ext.ptr);
                got.insert(got.end(), p, p + ev->data.ext.len);
                continue;
            }
            std::uint8_t buf[16];
            const long n = snd_midi_event_decode(codec_, buf, sizeof buf, ev);
            if (n > 0)
                got.insert(got.end(), buf, buf + n);
        }
        return got;
    }

private:
    int findClientOfThisProcess(const char* name) const
    {
        snd_seq_client_info_t* ci = nullptr;
        snd_seq_client_info_alloca(&ci);
        snd_seq_client_info_set_client(ci, -1);
        while (snd_seq_query_next_client(seq_, ci) >= 0)
            if (snd_seq_client_info_get_pid(ci) == ::getpid() && std::string(snd_seq_client_info_get_name(ci)) == name)
                return snd_seq_client_info_get_client(ci);
        return -1;
    }
    int portNamed(int client, const char* name) const
    {
        snd_seq_port_info_t* pi = nullptr;
        snd_seq_port_info_alloca(&pi);
        snd_seq_port_info_set_client(pi, client);
        snd_seq_port_info_set_port(pi, -1);
        while (snd_seq_query_next_port(seq_, pi) >= 0)
            if (std::string(snd_seq_port_info_get_name(pi)) == name)
                return snd_seq_port_info_get_port(pi);
        return -1;
    }

    snd_seq_t* seq_ = nullptr;
    snd_midi_event_t* codec_ = nullptr;
    int port_ = -1;
};

std::vector<std::uint8_t> readPort(hal::MidiPort& port, std::size_t want, std::int64_t* firstNs = nullptr)
{
    std::vector<std::uint8_t> got;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (got.size() < want && std::chrono::steady_clock::now() < deadline)
    {
        pollfd fd {port.inputHandle(), POLLIN, 0};
        ::poll(&fd, 1, 20);
        std::uint8_t buffer[100]; // small on purpose: long SysEx chunks continue in the next read
        std::int64_t t = 0;
        const int n = port.read(buffer, t);
        if (n < 0)
            break;
        if (n > 0 && got.empty() && firstNs != nullptr)
            *firstNs = t;
        got.insert(got.end(), buffer, buffer + n);
    }
    return got;
}

std::vector<std::uint8_t> sysex(std::size_t payload)
{
    std::vector<std::uint8_t> s {0xF0, 0x7D};
    for (std::size_t i = 0; i < payload; ++i)
        s.push_back(static_cast<std::uint8_t>(i & 0x7F));
    s.push_back(0xF7);
    return s;
}

void writeAll(hal::MidiPort& port, const std::vector<std::uint8_t>& bytes)
{
    std::size_t done = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (done < bytes.size() && std::chrono::steady_clock::now() < deadline)
    {
        const int n = port.write(std::span(bytes).subspan(done));
        REQUIRE(n >= 0);
        done += static_cast<std::size_t>(n);
    }
    REQUIRE(done == bytes.size());
}
} // namespace

TEST_CASE("sequencer ports are keyed and named by client and port names", "[platform_linux][seq]")
{
    CHECK(alsa::seqPortId("Midi Through", "Midi Through Port-0") == "seq:Midi Through:Midi Through Port-0");
    CHECK(alsa::seqPortName("Midi Through", "Midi Through Port-0") == "Midi Through Port-0");
    CHECK(alsa::seqPortName("Bitwig Studio", "Out 1") == "Bitwig Studio: Out 1");
    bool in = false, out = false;
    alsa::seqDirections(SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ, in, out);
    CHECK((in && ! out));
    alsa::seqDirections(SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE | SND_SEQ_PORT_CAP_READ, in, out);
    CHECK((! in && out)); // readable but not subscribable: no input for us
}

TEST_CASE("the virtual client carries bytes both ways, SysEx in chunks", "[platform_linux][seq]")
{
    if (! haveSequencer())
        SKIP("no ALSA sequencer on this machine");
    auto opened = alsa::openSeqVirtual();
    REQUIRE(opened.ok());
    auto& port = *opened.value();
    REQUIRE(port.inputHandle() >= 0);
    TestClient other("livesp16 test peer");
    REQUIRE(other.ok());
    REQUIRE(other.connectToVirtual());

    // Them → us: a note, a clock, a 600-byte SysEx (three sequencer chunks), a note off.
    std::vector<std::uint8_t> in {0x90, 0x3C, 0x64, 0xF8};
    const auto sx = sysex(600);
    in.insert(in.end(), sx.begin(), sx.end());
    in.insert(in.end(), {0x80, 0x3C, 0x00});
    other.send(in);
    std::int64_t firstNs = 0;
    const auto got = readPort(port, in.size(), &firstNs);
    CHECK(got == in);
    CHECK(firstNs > 0);

    // Us → them: running status is expanded by the sequencer; the bytes come back with their status.
    const std::vector<std::uint8_t> out {0xB0, 0x07, 0x40, 0xFA, 0xE0, 0x00, 0x40};
    writeAll(port, out);
    CHECK(other.receive(out.size()) == out);
    const auto big = sysex(1000);
    writeAll(port, big);
    CHECK(other.receive(big.size()) == big);
    CHECK_FALSE(port.lost());
}

TEST_CASE("a port of another client: subscribed input, direct output, lost when the client goes",
          "[platform_linux][seq]")
{
    if (! haveSequencer())
        SKIP("no ALSA sequencer on this machine");
    TestClient other("livesp16 test device");
    REQUIRE(other.ok());
    auto opened = alsa::openSeqPort(other.endpoint());
    REQUIRE(opened.ok());
    auto& port = *opened.value();

    const std::vector<std::uint8_t> note {0x91, 0x40, 0x7F};
    other.send(note);
    CHECK(readPort(port, note.size()) == note);
    const std::vector<std::uint8_t> back {0xC2, 0x05};
    writeAll(port, back);
    CHECK(other.receive(back.size()) == back);

    other.close();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (! port.lost() && std::chrono::steady_clock::now() < deadline)
    {
        pollfd fd {port.inputHandle(), POLLIN, 0};
        ::poll(&fd, 1, 20);
        std::uint8_t buffer[16];
        std::int64_t t = 0;
        (void) port.read(buffer, t);
    }
    CHECK(port.lost());
    std::uint8_t b = 0xF8;
    CHECK(port.write({&b, 1}) == -1);
}

TEST_CASE("the kernel's Midi Through port loops bytes back (snd-seq-dummy)", "[platform_linux][seq]")
{
    if (! haveSequencer())
        SKIP("no ALSA sequencer on this machine");
    const auto ports = alsa::listSequencer();
    const auto through = std::find_if(ports.begin(), ports.end(), [](const alsa::SeqEndpoint& e)
                                      { return e.info.id == "seq:Midi Through:Midi Through Port-0"; });
    if (through == ports.end())
        SKIP("no Midi Through client (snd-seq-dummy not loaded)");
    REQUIRE((through->info.input && through->info.output));
    auto opened = alsa::openSeqPort(*through);
    REQUIRE(opened.ok());
    const std::vector<std::uint8_t> bytes {0x90, 0x30, 0x10, 0xF8, 0x80, 0x30, 0x00};
    writeAll(*opened.value(), bytes);
    CHECK(readPort(*opened.value(), bytes.size()) == bytes);
}

TEST_CASE("the desktop MIDI system lists the virtual port first, unique ids, announce changes", "[platform_linux][seq]")
{
    if (! haveSequencer())
        SKIP("no ALSA sequencer on this machine");
    platform::linux_desktop::LinuxMidiSystem midi;
    const auto ports = midi.list();
    REQUIRE_FALSE(ports.empty());
    CHECK(ports.front().id == alsa::kSeqVirtualId);
    std::set<std::string> ids;
    for (const auto& p : ports)
    {
        CHECK(ids.insert(p.id).second);
        CHECK((p.id.starts_with("seq:") || p.id.starts_with("raw:")));
    }
    // Our own clients are not listed (other test processes running in parallel may have clients named livesp16 too:
    // only this process's count).
    std::set<std::string> ours, theirs; // a name both use is ambiguous: not checked
    {
        snd_seq_t* seq = nullptr;
        REQUIRE(snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0) == 0);
        snd_seq_client_info_t* info = nullptr;
        snd_seq_client_info_alloca(&info);
        snd_seq_client_info_set_client(info, -1);
        while (snd_seq_query_next_client(seq, info) >= 0)
            (snd_seq_client_info_get_pid(info) == ::getpid() ? ours : theirs)
                .insert(std::string("seq:") + snd_seq_client_info_get_name(info) + ":");
        snd_seq_close(seq);
    }
    for (const auto& name : theirs)
        ours.erase(name);
    for (const auto& p : ports)
        for (const auto& prefix : ours)
            CHECK_FALSE(p.id.starts_with(prefix));

    REQUIRE(midi.changeHandle() >= 0);
    const auto before = midi.changeCount();
    // Another process with a client: announced, listed, opened by its name-based id, lost when it exits.
    int ready[2], quit[2];
    REQUIRE(::pipe(ready) == 0);
    REQUIRE(::pipe(quit) == 0);
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        snd_seq_t* seq = nullptr;
        char c = 'x';
        if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0) == 0)
        {
            snd_seq_set_client_name(seq, "livesp16 test process");
            if (snd_seq_create_simple_port(seq, "port",
                                           SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ | SND_SEQ_PORT_CAP_WRITE |
                                               SND_SEQ_PORT_CAP_SUBS_WRITE,
                                           SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION) >= 0)
                c = 'r';
        }
        (void) ::write(ready[1], &c, 1);
        (void) ::read(quit[0], &c, 1);
        ::_exit(0);
    }
    char c = 0;
    REQUIRE(::read(ready[0], &c, 1) == 1);
    REQUIRE(c == 'r');
    pollfd fd {midi.changeHandle(), POLLIN, 0};
    CHECK(::poll(&fd, 1, 1000) == 1);
    CHECK(midi.changeCount() > before);
    bool listed = false;
    for (const auto& p : midi.list())
        listed = listed || p.id == "seq:livesp16 test process:port";
    CHECK(listed);
    auto foreign = midi.open("seq:livesp16 test process:port");
    REQUIRE(foreign.ok());
    CHECK(foreign.value()->info().input);
    (void) ::write(quit[1], &c, 1);
    int status = 0;
    ::waitpid(child, &status, 0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (! foreign.value()->lost() && std::chrono::steady_clock::now() < deadline)
        (void) readPort(*foreign.value(), 1);
    CHECK(foreign.value()->lost());
    for (int f : {ready[0], ready[1], quit[0], quit[1]})
        ::close(f);
    CHECK_FALSE(midi.open("seq:nobody:nothing").ok());
    auto v = midi.open("raw:virtual"); // the P1 name still opens the virtual client
    CHECK(v.ok());
}
