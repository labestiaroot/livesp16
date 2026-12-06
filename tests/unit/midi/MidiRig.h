// Test rig of the MIDI tests: a prepared engine whose MIDI stage is fed at exact engine frames and whose output
// queues are drained into a list, and a fake hal::MidiPort that records what a writer sends.
#pragma once

#include "engine/Engine.h"
#include "engine/midi_rt/MidiStage.h"
#include "hal/Midi.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace miditest
{
using engine::midi_rt::MidiInEvent;
using engine::midi_rt::MidiOutEvent;

struct Sent
{
    std::int64_t frame;
    int port;
    std::vector<std::uint8_t> bytes;
    double at; // the exact frame (frame + frac)
};

struct Heard // a note event the router applied, with its engine frame
{
    std::int64_t frame;
    engine::notes::NoteEvent e;
};

class Rig
{
public:
    Rig()
    {
        e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        e->midi().hub().setOutputMask(0xFF);
    }
    engine::midi_rt::MidiStage& midi() { return e->midi(); }
    std::int64_t frame() const { return static_cast<std::int64_t>(e->blocks()) * engine::kBlockFrames; }

    // A message on input `port` at engine frame `at` (its due frame: arrival + latency already applied).
    void in(std::int64_t at, std::initializer_list<std::uint8_t> bytes, int port = 0)
    {
        MidiInEvent m;
        m.port = static_cast<std::uint8_t>(port);
        m.size = static_cast<std::uint8_t>(bytes.size());
        std::size_t i = 0;
        for (auto b : bytes)
            m.bytes[i++] = b;
        e->midi().injectAt(m, static_cast<double>(at));
    }
    void blocks(int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const std::int64_t start = frame();
            e->processBlock();
            for (const auto& ev : e->router().blockEvents())
                notes.push_back({start + ev.frame, ev});
            drain();
        }
    }
    void drain()
    {
        MidiOutEvent m;
        for (int p = 0; p < engine::midi_rt::kMaxPorts; ++p)
            while (e->midi().hub().popOut(p, m))
                out.push_back({m.frame, p, std::vector<std::uint8_t>(m.bytes.begin(), m.bytes.begin() + m.size),
                               static_cast<double>(m.frame) + m.frac / 65536.0});
    }
    void setType(int track, model::TrackType type, int scene = 0)
    {
        e->router().setTrackParam(scene, track, engine::notes::TrackField::Type, static_cast<float>(type));
    }
    // The sent messages of one port whose status (high nibble for channel messages) is `status`.
    std::vector<Sent> sent(std::uint8_t status, int port = 0) const
    {
        std::vector<Sent> r;
        for (const auto& s : out)
        {
            const std::uint8_t st = s.bytes[0] < 0xF0 ? static_cast<std::uint8_t>(s.bytes[0] & 0xF0) : s.bytes[0];
            if (s.port == port && st == status)
                r.push_back(s);
        }
        return r;
    }
    // A pad / sequencer note on `track` at frame `at` of the next block.
    void press(int track, int at = 0, int velocity = 100, engine::notes::NoteSource src = engine::notes::NoteSource::Pad,
               engine::notes::NoteKind kind = engine::notes::NoteKind::On)
    {
        engine::notes::NoteEvent n;
        n.rack = static_cast<std::uint8_t>(e->router().scene());
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.kind = kind;
        n.source = src;
        n.frame = static_cast<std::uint8_t>(at);
        e->router().push(n);
    }
    std::vector<Heard> heard(int track) const
    {
        std::vector<Heard> r;
        for (const auto& h : notes)
            if (h.e.track == track)
                r.push_back(h);
        return r;
    }
    void play(double bpm = 120.0)
    {
        e->transport().setTempo(bpm);
        e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    }
    void clear()
    {
        out.clear();
        notes.clear();
        all.clear();
    }
    std::vector<engine::EngineEvent> events(engine::EngineEvent::Kind k)
    {
        std::vector<engine::EngineEvent> r;
        engine::EngineEvent ev;
        while (e->events().pop(ev))
            all.push_back(ev);
        for (const auto& x : all)
            if (x.kind == k)
                r.push_back(x);
        return r;
    }

    std::unique_ptr<engine::Engine> e;
    std::vector<Sent> out;
    std::vector<Heard> notes;
    std::vector<engine::EngineEvent> all;
};

// A port that records every byte written with the time, and takes at most `accept` bytes per write (−1 = all).
class FakePort final : public hal::MidiPort
{
public:
    FakePort() { info_.output = true; }
    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    int inputHandle() const noexcept override { return -1; }
    int read(std::span<std::uint8_t>, std::int64_t&) noexcept override { return 0; }
    int write(std::span<const std::uint8_t> b) noexcept override
    {
        const std::size_t n = accept < 0 ? b.size() : std::min<std::size_t>(b.size(), static_cast<std::size_t>(accept));
        for (std::size_t i = 0; i < n; ++i)
            bytes.push_back({b[i], now});
        return static_cast<int>(n);
    }
    bool writeRealtime(std::uint8_t b) noexcept override
    {
        realtime.push_back(b);
        return true;
    }
    bool lost() const noexcept override { return false; }

    struct Byte
    {
        std::uint8_t value;
        std::int64_t timeNs;
    };
    std::vector<Byte> bytes;
    std::vector<std::uint8_t> realtime;
    std::int64_t now = 0;
    int accept = -1;
    hal::MidiPortInfo info_;
};
} // namespace miditest
