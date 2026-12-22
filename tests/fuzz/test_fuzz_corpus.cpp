// Corpus regression for the libFuzzer targets: every committed seed (verbatim, as a truncated prefix and with one
// bit flipped), plus the empty and one-byte inputs, goes through the same entry bodies under Catch2. The corpus thus
// runs on every host and sanitizer even when libFuzzer is not built (APP_FUZZERS=OFF).
#include "FuzzEntries.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
using FuzzFn = void (*)(const std::uint8_t*, std::size_t);

// Binary read (no std::istreambuf_iterator: GCC 13 -O3 -Werror=null-dereference false positive).
std::vector<std::uint8_t> readBinary(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    REQUIRE(in.good());
    in.seekg(0, std::ios::end);
    const std::streampos sizePos = in.tellg();
    REQUIRE(sizePos != std::streampos(-1));
    const std::streamoff end = static_cast<std::streamoff>(sizePos);
    REQUIRE(end >= 0);
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(end));
    if (! bytes.empty())
    {
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(in.gcount() == static_cast<std::streamsize>(bytes.size()));
    }
    return bytes;
}

std::vector<std::filesystem::path> corpusFiles(const std::string& target)
{
    const std::filesystem::path dir = std::filesystem::path(APP_SOURCE_DIR) / "tests" / "fuzz" / "corpus" / target;
    REQUIRE(std::filesystem::is_directory(dir));
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir))
        if (entry.is_regular_file())
            files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    REQUIRE(files.size() >= 4);
    return files;
}

void runCorpus(const std::string& target, FuzzFn fuzz)
{
    const auto files = corpusFiles(target);
    fuzz(nullptr, 0);
    const std::uint8_t oneBytes[] = {0x00, 0xFF};
    for (const std::uint8_t byte : oneBytes)
        fuzz(&byte, 1);
    std::size_t seeds = 0;
    for (const auto& file : files)
    {
        INFO(file.string());
        const std::vector<std::uint8_t> seed = readBinary(file);
        REQUIRE(! seed.empty());
        fuzz(seed.data(), seed.size());
        fuzz(seed.data(), seed.size() / 2); // truncated prefix
        std::vector<std::uint8_t> flipped = seed;
        const std::size_t at = flipped.size() / 2;
        flipped[at] = static_cast<std::uint8_t>(flipped[at] ^ 0x80u); // single-byte bit flip
        fuzz(flipped.data(), flipped.size());
        ++seeds;
    }
    CHECK(seeds >= 4);
}
} // namespace

TEST_CASE("fuzz corpus: audio file probe and decoder", "[fuzz]")
{
    runCorpus("audio_file", livesp16_fuzz::fuzzAudioFile);
}

TEST_CASE("fuzz corpus: CBOR decode, encode and model decode", "[fuzz]")
{
    runCorpus("cbor_and_model", livesp16_fuzz::fuzzCborAndModel);
}

TEST_CASE("fuzz corpus: MIDI parser and SysEx chunking", "[fuzz]")
{
    runCorpus("midi_parser", livesp16_fuzz::fuzzMidiParser);
}

TEST_CASE("fuzz corpus: PRO DJ LINK packet parse and follower", "[fuzz]")
{
    runCorpus("pdjl_packet", livesp16_fuzz::fuzzPdjlPacket);
}

TEST_CASE("fuzz corpus: SP-16 .prj importer and StockIR", "[fuzz]")
{
    runCorpus("sp16_prj", livesp16_fuzz::fuzzSp16Prj);
}

TEST_CASE("fuzz corpus: CLAP/MIDI event translation", "[fuzz]")
{
    runCorpus("clap_events", livesp16_fuzz::fuzzClapEvents);
}

TEST_CASE("fuzz corpus: store bundle / ModelCodec / sanitizeProject", "[fuzz]")
{
    runCorpus("store_bundle", livesp16_fuzz::fuzzStoreBundle);
}

TEST_CASE("fuzz corpus: stock .prj container import, sanitize and re-encode", "[fuzz]")
{
    runCorpus("sp16_prj", livesp16_fuzz::fuzzSp16Prj);
}

TEST_CASE("fuzz corpus: CLAP event lists and note translation", "[fuzz]")
{
    runCorpus("clap_events", livesp16_fuzz::fuzzClapEvents);
}

TEST_CASE("fuzz corpus: bundle payload decode, sanitize and re-encode", "[fuzz]")
{
    runCorpus("store_bundle", livesp16_fuzz::fuzzStoreBundle);
}
