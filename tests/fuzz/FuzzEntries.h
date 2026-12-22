// The bodies of the libFuzzer targets: each takes an arbitrary byte range and drives one boundary through the app's
// public API only. FuzzEntries.h is shared by the four fuzz_*.cpp targets (APP_FUZZERS=ON, Clang) and by
// test_fuzz_corpus.cpp, so the committed corpus runs on every host and sanitizer even without libFuzzer.
#pragma once

#include "midi/Parser.h"
#include "model/Project.h"
#include "plugin/clap/Events.h"
#include "services/interop/sp16/Importer.h"
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"
#include "sync/PdjlPackets.h"
#include "sync/ProDjLink.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>

namespace livesp16_fuzz
{
inline void fuzzAudioFile(const std::uint8_t* data, std::size_t size)
{
    services::library::MemorySource source(data, size);
    if (services::library::probeAudio(source).ok())
    {
        services::library::DecodeReport report;
        services::library::DecodeOptions options;
        options.maxSeconds = 0.25;
        options.limitBytes = 256 * 1024;
        (void)services::library::Decoder::decode(source, 44100.0, report, options);
    }
    if (size > 0)
    {
        const std::size_t nameLen = size < 32 ? size : 32;
        (void)services::library::isAudioFileName(std::string_view(reinterpret_cast<const char*>(data), nameLen));
    }
}

inline void fuzzCborAndModel(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    (void)services::store::crc32c(bytes);
    services::store::cbor::Limits limits;
    limits.depth = 32;
    limits.maxMapEntries = 512;
    limits.maxArrayEntries = 512;
    limits.maxTotalValues = 4096;
    const auto decoded = services::store::cbor::decode(bytes, limits);
    if (! decoded.ok())
        return;
    const services::store::cbor::Value& value = decoded.value();
    (void)services::store::cbor::encode(value);
    const auto project = model::newProject();
    services::store::codec::Path path{};
    services::store::DecodeReport report;
    services::store::codec::decodeStruct(value, *project, path, report);
    services::store::sanitizeProject(*project, report);
    (void)services::store::toCbor(*project);
}

inline void fuzzMidiParser(const std::uint8_t* data, std::size_t size)
{
    const auto sink = [](const midi::Message& msg)
    {
        (void)msg.kind;
        (void)msg.bytes.size();
        (void)msg.first;
        (void)msg.last;
        (void)msg.aborted;
    };
    midi::Parser whole;
    whole.feed(std::span<const std::uint8_t>(data, size), 0, sink);

    midi::Parser chunked;
    if (size <= 1)
        return;
    const std::size_t step = static_cast<std::size_t>((data[0] & 0x0F) + 1);
    std::int64_t timeNs = 0;
    for (std::size_t offset = 1; offset < size; offset += step)
    {
        const std::size_t remaining = size - offset;
        const std::size_t chunk = remaining < step ? remaining : step;
        chunked.feed(std::span<const std::uint8_t>(data + offset, chunk), timeNs, sink);
        timeNs += 1'000'000;
    }
}

inline void fuzzPdjlPacket(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::byte> datagram(reinterpret_cast<const std::byte*>(data), size);
    pdjl::ProDjLinkFollower follower;
    std::int64_t nowNs = 0;
    for (const std::uint16_t port : {pdjl::kPortAnnounce, pdjl::kPortBeat, pdjl::kPortStatus})
    {
        const pdjl::Packet packet = pdjl::parse(datagram, port);
        (void)packet.deviceName();
        (void)packet.effectiveBpm();
        (void)packet.master();
        (void)packet.playing();
        if (packet.kind != pdjl::PacketKind::None)
        {
            (void)follower.onPacket(packet, nowNs);
            nowNs += 1'000'000;
        }
    }
}

// A stock .prj / data.rsm container: the importer's container reader, StockIR and the semantic passes. A successful
// import is also sanitized and re-encoded, so the model side of the parser sees the same bytes.
inline void fuzzSp16Prj(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    auto imported = services::interop::sp16::importPrj(bytes);
    if (! imported.ok())
        return;
    auto& project = *imported.value().project;
    services::store::DecodeReport report;
    services::store::sanitizeProject(project, report);
    (void)services::store::toCbor(project);
    (void)imported.value().report.toText();
}

// CLAP event lists: the bytes are read as raw CLAP event records (malformed declared sizes included) and as a compact
// script for the note translation. Every NoteKind goes through pushNote in both dialects with the byte-derived
// velocity, frame, channel, port and expression value (including a non-finite bend).
inline void fuzzClapEvents(const std::uint8_t* data, std::size_t size)
{
    using engine::notes::NoteEvent;
    using engine::notes::NoteKind;
    using plugin::clap::InputEvents;
    using plugin::clap::NoteDialect;
    using plugin::clap::OutputEvents;
    using plugin::clap::pushNote;

    const auto byte = [&](std::size_t i) -> std::uint8_t { return i < size ? data[i] : 0u; };

    OutputEvents out;
    InputEvents in;
    std::size_t at = 0;
    while (at < size)
    {
        clap_event_header_t h{};
        const std::size_t avail = size - at;
        const std::size_t copy = avail < sizeof h ? avail : sizeof h;
        std::memcpy(&h, data + at, copy);

        // OutputEvents sees the header with its declared size bounded to a local buffer (a plug-in can declare any).
        alignas(clap_event_header_t) std::byte buffer[128]{};
        const std::size_t intoBuffer = avail < sizeof buffer ? avail : sizeof buffer;
        std::memcpy(buffer, data + at, intoBuffer);
        clap_event_header_t bounded{};
        std::memcpy(&bounded, buffer, sizeof bounded);
        if (bounded.size > sizeof buffer)
            bounded.size = static_cast<std::uint32_t>(sizeof buffer);
        std::memcpy(buffer, &bounded, sizeof bounded);
        (void)out.list()->try_push(out.list(),
                                   static_cast<const clap_event_header_t*>(static_cast<const void*>(buffer)));

        // A record that really fits is dispatched to the typed input list.
        if (h.size >= sizeof h && h.size <= avail)
        {
            const std::uint8_t* record = data + at;
            switch (h.type)
            {
            case CLAP_EVENT_NOTE_ON:
            case CLAP_EVENT_NOTE_OFF:
            case CLAP_EVENT_NOTE_CHOKE:
            {
                clap_event_note_t n{};
                if (h.size >= sizeof n)
                {
                    std::memcpy(&n, record, sizeof n);
                    (void)in.note(h.type, h.time, n.note_id, n.port_index, n.channel, n.key, n.velocity);
                }
                break;
            }
            case CLAP_EVENT_NOTE_EXPRESSION:
            {
                clap_event_note_expression_t x{};
                if (h.size >= sizeof x)
                {
                    std::memcpy(&x, record, sizeof x);
                    (void)in.expression(x.expression_id, h.time, x.note_id, x.port_index, x.channel, x.key, x.value);
                }
                break;
            }
            case CLAP_EVENT_MIDI:
            {
                clap_event_midi_t m{};
                if (h.size >= sizeof m)
                {
                    std::memcpy(&m, record, sizeof m);
                    (void)in.midi(h.time, m.port_index, m.data[0], m.data[1], m.data[2]);
                }
                break;
            }
            case CLAP_EVENT_PARAM_VALUE:
            {
                clap_event_param_value_t p{};
                if (h.size >= sizeof p)
                {
                    std::memcpy(&p, record, sizeof p);
                    (void)in.paramValue(h.time, p.param_id, p.value, p.cookie);
                }
                break;
            }
            case CLAP_EVENT_PARAM_GESTURE_BEGIN:
            case CLAP_EVENT_PARAM_GESTURE_END:
            {
                clap_event_param_gesture_t g{};
                if (h.size >= sizeof g)
                {
                    std::memcpy(&g, record, sizeof g);
                    (void)in.paramGesture(h.type, h.time, g.param_id);
                }
                break;
            }
            case CLAP_EVENT_PARAM_MOD:
            {
                clap_event_param_mod_t m{};
                if (h.size >= sizeof m)
                {
                    std::memcpy(&m, record, sizeof m);
                    (void)in.paramMod(h.time, m.param_id, m.amount, m.cookie);
                }
                break;
            }
            default:
                break;
            }
        }
        at += h.size >= sizeof h ? h.size : sizeof h;
    }
    for (std::uint32_t i = 0; i < in.size(); ++i)
        if (const auto* e = in.at(i))
            (void)e->type;

    // Every note kind, both dialects, adversarial fields.
    for (int k = 0; k <= static_cast<int>(NoteKind::Expr); ++k)
    {
        NoteEvent e{};
        e.kind = static_cast<NoteKind>(k);
        e.velocity = byte(static_cast<std::size_t>(k) * 7 + 1);
        e.semitones = static_cast<std::int8_t>(byte(static_cast<std::size_t>(k) * 5 + 2));
        e.frame = byte(static_cast<std::size_t>(k) * 3 + 3);
        e.channel = byte(static_cast<std::size_t>(k) * 11 + 4);
        e.port = byte(static_cast<std::size_t>(k) * 13 + 5);
        e.key = byte(static_cast<std::size_t>(k) * 17 + 6);
        e.noteId = static_cast<std::int32_t>(byte(static_cast<std::size_t>(k) * 19 + 7)) - 128;
        e.value = static_cast<float>(static_cast<std::int32_t>(byte(static_cast<std::size_t>(k) * 23 + 8)) - 128);
        if (e.kind == NoteKind::Bend && (byte(static_cast<std::size_t>(k)) & 1u) != 0u)
            e.value = std::numeric_limits<float>::quiet_NaN();
        const auto port = static_cast<std::int16_t>(static_cast<int>(byte(9)) - 128);
        const auto frames = static_cast<std::uint32_t>(byte(10)) * 4u;
        InputEvents clap;
        (void)pushNote(clap, NoteDialect::Clap, port, e, frames);
        InputEvents midi;
        (void)pushNote(midi, NoteDialect::Midi, port, e, frames);
        (void)pushNote(midi, NoteDialect::None, port, e, frames);
    }
    (void)in.dropped();
    (void)out.dropped();
}

// The native bundle's stored payloads: CBOR chunks decoded into a Project, sanitized and re-encoded, plus the bundle's
// checksum and chunk naming on the same bytes. JSON text is a valid input too: it simply fails the CBOR reader.
inline void fuzzStoreBundle(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    (void)services::store::crc32c(bytes);
    services::store::cbor::Limits limits;
    limits.depth = 32;
    limits.maxMapEntries = 512;
    limits.maxArrayEntries = 512;
    limits.maxTotalValues = 4096;
    const auto decoded = services::store::cbor::decode(bytes, limits);
    if (! decoded.ok())
        return;
    const services::store::cbor::Value& value = decoded.value();
    (void)services::store::cbor::encode(value);
    const auto project = model::newProject();
    services::store::codec::Path path{};
    services::store::DecodeReport report;
    services::store::codec::decodeStruct(value, *project, path, report);
    services::store::sanitizeProject(*project, report);
    (void)services::store::toCbor(*project);
    if (size >= 2)
    {
        (void)services::store::sceneChunkName(static_cast<int>(data[0] % 32u) - 16);
        (void)services::store::rackChunkName(static_cast<int>(data[1] % 32u) - 16);
    }
}
} // namespace livesp16_fuzz
