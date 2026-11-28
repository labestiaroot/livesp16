// The JACK backend (platform/linux/audio/Jack*): driven through a fake libjack (a JackApi of test functions), so it
// runs without a server: ports and names, auto-connection, the process callback (inputs, outputs, long periods cut
// into chunks), xrun / shutdown / rate-change callbacks, JACK MIDI both ways, the MIDI message assembler. One live
// test opens the real server when the default libjack reaches one (run the tests under `pw-jack` or with jackd up).
#include <catch_amalgamated.hpp>

#include "base/rt/RealtimeContract.h"
#include "platform/linux/audio/JackApi.h"
#include "platform/linux/audio/JackAudioDevice.h"
#include "platform/linux/audio/JackMidi.h"
#include "platform/linux/audio/LinuxAudioSystem.h"

#include <poll.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace pl = platform::linux_desktop;
namespace jk = platform::linux_desktop::jack;

namespace
{
struct FakePort
{
    FakePort(std::string n, std::string t, unsigned long f) : name(std::move(n)), type(std::move(t)), flags(f) {}
    std::string name;
    std::string type;
    unsigned long flags = 0;
    std::vector<float> audio = std::vector<float>(8192, 0.0f);
    std::vector<std::vector<std::uint8_t>> midiIn, midiOut;
    std::vector<jk::nframes_t> midiInTimes, midiOutTimes; // frame offsets (input: 0 when not given)
    std::size_t midiCapacity = 64;
};

struct FakeServer
{
    bool up = true;
    jk::nframes_t rate = 48000, buffer = 256;
    std::vector<FakePort*> ports;
    std::vector<std::pair<std::string, std::string>> connections;
    jk::ProcessCallback process = nullptr;
    void* processArg = nullptr;
    jk::NframesCallback bufferSize = nullptr, sampleRate = nullptr;
    void* bufferArg = nullptr;
    void* rateArg = nullptr;
    jk::XrunCallback xrun = nullptr;
    void* xrunArg = nullptr;
    jk::ShutdownCallback shutdown = nullptr;
    void* shutdownArg = nullptr;
    bool active = false;
    int clients = 0;
    std::vector<FakePort> system {{"system:playback_1", jk::kAudioType, jk::kPortIsPhysical | jk::kPortIsInput},
                                  {"system:playback_2", jk::kAudioType, jk::kPortIsPhysical | jk::kPortIsInput},
                                  {"system:playback_3", jk::kAudioType, jk::kPortIsPhysical | jk::kPortIsInput},
                                  {"system:capture_1", jk::kAudioType, jk::kPortIsPhysical | jk::kPortIsOutput},
                                  {"system:capture_2", jk::kAudioType, jk::kPortIsPhysical | jk::kPortIsOutput}};
    std::vector<const char*> list;

    ~FakeServer()
    {
        for (auto* p : ports)
            delete p;
    }
    FakePort* port(const std::string& shortName)
    {
        for (auto* p : ports)
            if (p->name == "livesp16:" + shortName)
                return p;
        return nullptr;
    }
    void cycle(jk::nframes_t n) { process(n, processArg); }
};

FakeServer* g = nullptr;
jk::client_t* const kClient = reinterpret_cast<jk::client_t*>(0x1234);
char kName[] = "livesp16";

jk::client_t* fOpen(const char*, int options, int* status, ...)
{
    CHECK((options & jk::kNoStartServer) != 0); // never starts a server
    if (! g->up)
    {
        *status = 0x11;
        return nullptr;
    }
    ++g->clients;
    return kClient;
}
int fClose(jk::client_t*)
{
    --g->clients;
    return 0;
}
char* fName(jk::client_t*) { return kName; }
jk::nframes_t fRate(jk::client_t*) { return g->rate; }
jk::nframes_t fBuffer(jk::client_t*) { return g->buffer; }
jk::port_t* fRegister(jk::client_t*, const char* name, const char* type, unsigned long flags, unsigned long)
{
    auto* p = new FakePort(std::string("livesp16:") + name, type, flags);
    g->ports.push_back(p);
    return reinterpret_cast<jk::port_t*>(p);
}
void* fBufferOf(jk::port_t* port, jk::nframes_t)
{
    auto* p = reinterpret_cast<FakePort*>(port);
    return p->type == jk::kMidiType ? static_cast<void*>(p) : static_cast<void*>(p->audio.data());
}
const char* fPortName(const jk::port_t* port) { return reinterpret_cast<const FakePort*>(port)->name.c_str(); }
int fSetProcess(jk::client_t*, jk::ProcessCallback cb, void* arg)
{
    g->process = cb;
    g->processArg = arg;
    return 0;
}
int fSetBuffer(jk::client_t*, jk::NframesCallback cb, void* arg)
{
    g->bufferSize = cb;
    g->bufferArg = arg;
    return 0;
}
int fSetRate(jk::client_t*, jk::NframesCallback cb, void* arg)
{
    g->sampleRate = cb;
    g->rateArg = arg;
    return 0;
}
int fSetXrun(jk::client_t*, jk::XrunCallback cb, void* arg)
{
    g->xrun = cb;
    g->xrunArg = arg;
    return 0;
}
void fOnShutdown(jk::client_t*, jk::ShutdownCallback cb, void* arg)
{
    g->shutdown = cb;
    g->shutdownArg = arg;
}
int fActivate(jk::client_t*)
{
    g->active = true;
    if (g->sampleRate)
        g->sampleRate(g->rate, g->rateArg); // JACK reports the rate once at activation
    return 0;
}
int fDeactivate(jk::client_t*)
{
    g->active = false;
    return 0;
}
const char** fGetPorts(jk::client_t*, const char*, const char*, unsigned long flags)
{
    g->list.clear();
    for (auto& p : g->system)
        if ((p.flags & flags) == flags)
            g->list.push_back(p.name.c_str());
    if (g->list.empty())
        return nullptr;
    g->list.push_back(nullptr);
    return g->list.data();
}
int fConnect(jk::client_t*, const char* a, const char* b)
{
    g->connections.emplace_back(a, b);
    return 0;
}
void fFree(void*) {}
std::uint32_t fMidiCount(void* buffer) { return static_cast<std::uint32_t>(static_cast<FakePort*>(buffer)->midiIn.size()); }
int fMidiGet(jk::midi_event_t* ev, void* buffer, std::uint32_t i)
{
    auto* p = static_cast<FakePort*>(buffer);
    auto& e = p->midiIn[i];
    ev->time = i < p->midiInTimes.size() ? p->midiInTimes[i] : 0;
    ev->size = e.size();
    ev->buffer = e.data();
    return 0;
}
void fMidiClear(void* buffer)
{
    base::rt::ScopedAllowAllocation fake;
    static_cast<FakePort*>(buffer)->midiOut.clear();
    static_cast<FakePort*>(buffer)->midiOutTimes.clear();
}
int fMidiWrite(void* buffer, jk::nframes_t time, const std::uint8_t* data, std::size_t size)
{
    auto* p = static_cast<FakePort*>(buffer);
    if (p->midiOut.size() >= p->midiCapacity)
        return -1;
    if (! p->midiOutTimes.empty() && time < p->midiOutTimes.back())
        return -1; // JACK refuses an event earlier than the last one
    base::rt::ScopedAllowAllocation fake; // the fake server's own bookkeeping
    p->midiOut.emplace_back(data, data + size);
    p->midiOutTimes.push_back(time);
    return 0;
}

jk::JackApi fakeApi()
{
    jk::JackApi a;
    a.client_open = fOpen;
    a.client_close = fClose;
    a.get_client_name = fName;
    a.get_sample_rate = fRate;
    a.get_buffer_size = fBuffer;
    a.port_register = fRegister;
    a.port_get_buffer = fBufferOf;
    a.port_name = fPortName;
    a.set_process_callback = fSetProcess;
    a.set_buffer_size_callback = fSetBuffer;
    a.set_sample_rate_callback = fSetRate;
    a.set_xrun_callback = fSetXrun;
    a.on_shutdown = fOnShutdown;
    a.activate = fActivate;
    a.deactivate = fDeactivate;
    a.get_ports = fGetPorts;
    a.connect = fConnect;
    a.free = fFree;
    a.midi_get_event_count = fMidiCount;
    a.midi_event_get = fMidiGet;
    a.midi_clear_buffer = fMidiClear;
    a.midi_event_write = fMidiWrite;
    return a;
}

// Writes input + 0.25·(channel + 1) to every output, records the frame counts it was called with.
class Echo final : public hal::AudioCallback
{
public:
    void prepare(const hal::AudioFormat& f) override { format = f; }
    void process(const hal::AudioIO& io) noexcept override
    {
        if (calls < std::size(frames))
            frames[calls] = io.frames;
        ++calls;
        for (std::size_t c = 0; c < io.outputs.size(); ++c)
            for (int i = 0; i < io.frames; ++i)
                io.outputs[c][i] = (c < io.inputs.size() ? io.inputs[c][i] : 0.0f) + 0.25f * static_cast<float>(c + 1);
    }
    void stopped() noexcept override { ++stops; }
    hal::AudioFormat format {};
    int frames[16] {};
    std::size_t calls = 0;
    int stops = 0;
};

struct Fixture
{
    Fixture() { g = &server; }
    ~Fixture() { g = nullptr; }
    FakeServer server;
    jk::JackApi api = fakeApi();
};
} // namespace

TEST_CASE("JACK ports are named by logical output and input", "[platform_linux][jack]")
{
    CHECK(pl::jackOutputName(0) == "main_L");
    CHECK(pl::jackOutputName(1) == "main_R");
    CHECK(pl::jackOutputName(2) == "out3");
    CHECK(pl::jackOutputName(7) == "out8");
    CHECK(pl::jackInputName(0) == "in_1");
    CHECK(fakeApi().complete());
    CHECK(fakeApi().hasMidi());
    CHECK_FALSE(jk::JackApi {}.complete());
}

TEST_CASE("the JACK device registers its ports, follows the server and connects MAIN", "[platform_linux][jack]")
{
    Fixture f;
    hal::AudioRequest r;
    r.id = "jack";
    r.inputChannels = -1;
    auto opened = pl::JackAudioDevice::open(f.api, r);
    REQUIRE(opened.ok());
    auto& d = *opened.value();
    CHECK(d.format().rate == 48000.0);
    CHECK(d.format().periodFrames == 256);
    CHECK(d.format().outputChannels == 8);
    CHECK(d.format().inputChannels == 2);
    CHECK(d.info().id == "jack");
    REQUIRE(d.outputs().size() == 8);
    CHECK(d.outputs()[0].name == "main_L");
    CHECK(d.inputs()[1].name == "in_2");
    const auto names = d.portNames();
    CHECK(names.front() == "livesp16:main_L");
    CHECK(std::find(names.begin(), names.end(), "livesp16:out8") != names.end());

    Echo echo;
    REQUIRE(d.start(echo).ok());
    CHECK(f.server.active);
    CHECK(echo.format.rate == 48000.0);
    using C = std::pair<std::string, std::string>;
    const std::vector<C> expected {{"livesp16:main_L", "system:playback_1"},
                                   {"livesp16:main_R", "system:playback_2"},
                                   {"system:capture_1", "livesp16:in_1"},
                                   {"system:capture_2", "livesp16:in_2"}};
    CHECK(f.server.connections == expected);

    // One period: inputs through to the outputs.
    std::fill_n(f.server.port("in_1")->audio.data(), 256, 0.5f);
    f.server.cycle(256);
    CHECK(f.server.port("main_L")->audio[0] == 0.75f);
    CHECK(f.server.port("main_R")->audio[255] == 0.5f);
    CHECK(f.server.port("out8")->audio[10] == 2.0f);
    CHECK(d.stats().periods == 1);

    // A buffer-size change is followed; a long period reaches the callback in chunks.
    f.server.bufferSize(5000, f.server.bufferArg);
    CHECK(d.bufferFrames() == 5000);
    f.server.cycle(5000);
    CHECK(echo.calls == 4);
    CHECK(echo.frames[1] == pl::JackAudioDevice::kMaxChunk);
    CHECK(echo.frames[2] == pl::JackAudioDevice::kMaxChunk);
    CHECK(echo.frames[3] == 5000 - 2 * pl::JackAudioDevice::kMaxChunk);
    CHECK(f.server.port("main_L")->audio[4999] == 0.25f); // the last chunk wrote the end of the buffer

    f.server.xrun(f.server.xrunArg);
    CHECK(d.stats().xruns == 1);
    CHECK_FALSE(d.lost());
    d.stop();
    CHECK_FALSE(f.server.active);
}

TEST_CASE("the JACK device is lost when the server goes or changes rate; no server, no device", "[platform_linux][jack]")
{
    Fixture f;
    hal::AudioRequest r;
    r.id = "jack";
    pl::JackOptions o;
    o.autoConnect = false;
    {
        auto d = pl::JackAudioDevice::open(f.api, r, o).value();
        Echo echo;
        REQUIRE(d->start(echo).ok());
        CHECK(f.server.connections.empty());
        CHECK_FALSE(d->lost());
        f.server.shutdown(f.server.shutdownArg);
        CHECK(d->lost());
        CHECK(echo.stops == 1);
        f.server.cycle(256); // a late callback after the shutdown writes silence
        CHECK(f.server.port("main_L")->audio[0] == 0.0f);
    }
    CHECK(f.server.clients == 0); // closed with the device
    {
        auto d = pl::JackAudioDevice::open(f.api, r, o).value();
        Echo echo;
        REQUIRE(d->start(echo).ok());
        f.server.sampleRate(96000, f.server.rateArg);
        CHECK(d->lost());
    }
    f.server.up = false;
    const auto none = pl::JackAudioDevice::open(f.api, r, o);
    REQUIRE_FALSE(none.ok());
    CHECK(none.error().message == "No JACK server running");
    CHECK_FALSE(pl::probeJack(f.api).has_value());
    f.server.up = true;
    const auto probed = pl::probeJack(f.api);
    REQUIRE(probed.has_value());
    CHECK(probed->id == "jack");
    CHECK(probed->layouts.front().rate == 48000.0);
    CHECK(f.server.clients == 0);
}

TEST_CASE("MIDI bytes are assembled into whole messages", "[platform_linux][jack]")
{
    pl::MidiAssembler a;
    const auto feed = [&](std::initializer_list<int> bytes)
    {
        std::vector<std::vector<std::uint8_t>> out;
        for (int b : bytes)
            if (const int n = a.feed(static_cast<std::uint8_t>(b)); n > 0)
                out.emplace_back(a.message(), a.message() + n);
        return out;
    };
    using V = std::vector<std::vector<std::uint8_t>>;
    CHECK(feed({0x90, 0x3C, 0x64, 0x3E, 0x50}) == V {{0x90, 0x3C, 0x64}, {0x90, 0x3E, 0x50}}); // running status
    CHECK(feed({0xC1, 0x05, 0x06}) == V {{0xC1, 0x05}, {0xC1, 0x06}});
    CHECK(feed({0xF0, 0x7D, 0x01, 0xF8, 0x02, 0xF7}) == V {{0xF8}, {0xF0, 0x7D, 0x01, 0x02, 0xF7}});
    CHECK(feed({0xF2, 0x10, 0x20, 0x05}) == V {{0xF2, 0x10, 0x20}}); // no running status after system common
    CHECK(feed({0xF6, 0xFA}) == V {{0xF6}, {0xFA}});
    CHECK(feed({0xF0, 0x01, 0x90, 0x40, 0x7F}) == V {{0x90, 0x40, 0x7F}}); // a cut SysEx is dropped
}

TEST_CASE("JACK MIDI ports carry bytes both ways inside the process callback", "[platform_linux][jack]")
{
    Fixture f;
    hal::AudioRequest r;
    r.id = "jack";
    pl::JackOptions o;
    o.autoConnect = false;
    o.midi = true;
    auto d = pl::JackAudioDevice::open(f.api, r, o).value();
    auto ports = d->midi();
    REQUIRE(ports != nullptr);
    auto port = pl::JackMidiPorts::openPort(ports);
    CHECK(port->info().id == pl::kJackMidiId);
    CHECK(port->info().kind == hal::MidiPortKind::Jack);
    Echo echo;
    REQUIRE(d->start(echo).ok());

    auto* in = f.server.port("midi_in");
    auto* out = f.server.port("midi_out");
    REQUIRE(in != nullptr);
    REQUIRE(out != nullptr);
    in->midiIn = {{0x90, 0x40, 0x7F}, {0xF8}};
    f.server.cycle(256);
    pollfd fd {port->inputHandle(), POLLIN, 0};
    CHECK(::poll(&fd, 1, 0) == 1);
    std::uint8_t buffer[16];
    std::int64_t t = 0;
    REQUIRE(port->read(buffer, t) == 3); // one event per read, each with its own time
    CHECK(std::vector<std::uint8_t>(buffer, buffer + 3) == std::vector<std::uint8_t> {0x90, 0x40, 0x7F});
    CHECK(t > 0);
    REQUIRE(port->read(buffer, t) == 1);
    CHECK(buffer[0] == 0xF8);
    CHECK(port->read(buffer, t) == 0);
    in->midiIn.clear();

    const std::vector<std::uint8_t> bytes {0xB0, 0x07, 0x40, 0x0A, 0x20, 0xFC};
    CHECK(port->write(bytes) == static_cast<int>(bytes.size()));
    f.server.cycle(256);
    using V = std::vector<std::vector<std::uint8_t>>;
    CHECK(out->midiOut == V {{0xB0, 0x07, 0x40}, {0xB0, 0x0A, 0x20}, {0xFC}});

    // A full period buffer: the rest waits for the next period, nothing is lost.
    out->midiCapacity = 1;
    CHECK(port->write(std::vector<std::uint8_t> {0x80, 0x40, 0x00, 0x81, 0x41, 0x00}) == 6);
    f.server.cycle(256);
    CHECK(out->midiOut == V {{0x80, 0x40, 0x00}});
    f.server.cycle(256);
    CHECK(out->midiOut == V {{0x81, 0x41, 0x00}});
    CHECK_FALSE(port->lost());
    d.reset();
    CHECK(port->lost()); // the device went: the port reports it
    std::uint8_t b = 0xF8;
    CHECK(port->write({&b, 1}) == -1);
}

TEST_CASE("JACK MIDI is placed by time: input stamped from its frame offset, output at its write time's offset",
          "[platform_linux][jack]")
{
    auto api = fakeApi();
    FakePort in("midi_in", jk::kMidiType, jk::kPortIsInput), out("midi_out", jk::kMidiType, jk::kPortIsOutput);
    pl::JackMidiPorts ports(api, reinterpret_cast<jk::port_t*>(&in), reinterpret_cast<jk::port_t*>(&out));
    constexpr double kRate = 48000;
    constexpr jk::nframes_t kFrames = 480;            // 10 ms periods
    constexpr std::int64_t kPeriodNs = 10'000'000;
    const std::int64_t t0 = 1'000'000'000;

    // Input: offsets 0 and 240 of the period that ended at the wake-up at t0 + 10 ms.
    in.midiIn = {{0x90, 0x40, 0x7F}, {0x80, 0x40, 0x00}};
    in.midiInTimes = {0, 240};
    ports.process(kFrames, t0 + kPeriodNs, kRate);
    std::uint8_t buffer[16];
    std::int64_t t = 0;
    REQUIRE(ports.read(buffer, t) == 3);
    CHECK(t == t0);
    REQUIRE(ports.read(buffer, t) == 3);
    CHECK(t == t0 + 5'000'000);
    in.midiIn.clear();
    in.midiInTimes.clear();

    // Output: written 2.5 ms and 7.5 ms after the wake-up at t0 + 10 ms → offsets 120 and 360 in the next period.
    const std::int64_t wake = t0 + kPeriodNs;
    CHECK(ports.write(std::vector<std::uint8_t> {0x90, 0x30, 0x64}, wake + 2'500'000) == 3);
    CHECK(ports.write(std::vector<std::uint8_t> {0x30, 0x00}, wake + 7'500'000) == 2); // running status
    ports.process(kFrames, wake + kPeriodNs, kRate);
    using V = std::vector<std::vector<std::uint8_t>>;
    CHECK(out.midiOut == V {{0x90, 0x30, 0x64}, {0x90, 0x30, 0x00}});
    CHECK(out.midiOutTimes == std::vector<jk::nframes_t> {120, 360});

    // Written long before the period (queued), or late: frame 0 / the last frame, never out of order.
    const std::int64_t wake2 = wake + kPeriodNs;
    CHECK(ports.write(std::vector<std::uint8_t> {0xF8}, wake2 - 1'000'000) == 1);
    CHECK(ports.write(std::vector<std::uint8_t> {0xFA}, wake2 + 50'000'000) == 1);
    CHECK(ports.write(std::vector<std::uint8_t> {0xFC}, wake2 + 1'000'000) == 1);
    ports.process(kFrames, wake2 + kPeriodNs, kRate);
    CHECK(out.midiOut == V {{0xF8}, {0xFA}, {0xFC}});
    CHECK(out.midiOutTimes == std::vector<jk::nframes_t> {0, kFrames - 1, kFrames - 1});
}

TEST_CASE("jack=off keeps libjack unloaded; a live server is used when one runs", "[platform_linux][jack]")
{
    base::threads::ThreadMap map = base::threads::desktopThreadMap();
    {
        pl::LinuxAudioSystem off(map, {{"jack", "off"}});
        for (const auto& d : off.list())
            CHECK(d.id != "jack");
        hal::AudioRequest r;
        r.id = "jack";
        CHECK_FALSE(off.open(r).ok());
    }
    pl::LinuxAudioSystem system(map, {{"jack_connect", "0"}, {"jack_client", "livesp16-test"}});
    bool listed = false;
    for (const auto& d : system.list())
        listed = listed || d.id == "jack";
    if (! listed)
        SKIP("no JACK server reachable through the default libjack (run under pw-jack or start jackd)");
    hal::AudioRequest r;
    r.id = "jack";
    auto opened = system.open(r);
    REQUIRE(opened.ok());
    Echo echo;
    REQUIRE(opened.value()->start(echo).ok());
    for (int i = 0; i < 200 && opened.value()->stats().periods < 3; ++i)
        ::poll(nullptr, 0, 10);
    CHECK(opened.value()->stats().periods >= 3);
    CHECK(system.jackMidi() != nullptr);
    opened.value()->stop();
}
