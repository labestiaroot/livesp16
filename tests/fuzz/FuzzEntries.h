// The bodies of the libFuzzer targets: each takes an arbitrary byte range and drives one boundary through the app's
// public API only. FuzzEntries.h is shared by the four fuzz_*.cpp targets (APP_FUZZERS=ON, Clang) and by
// test_fuzz_corpus.cpp, so the committed corpus runs on every host and sanitizer even without libFuzzer.
#pragma once

#include "midi/Parser.h"
#include "model/Project.h"
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"
#include "sync/PdjlPackets.h"
#include "sync/ProDjLink.h"

#include <cstddef>
#include <cstdint>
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
} // namespace livesp16_fuzz
