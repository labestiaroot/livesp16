// Synthetic stock projects for the interop tests (clean room and data safety): every input is generated at test time
// by tools/prj-dump/prj-synth.py from a JSON description in tests/interop/synthetic/ into the test artifact folder. No
// device file is read, nothing is written to the repository. Without python3 the tests that need a fixture skip.
#pragma once

#include "base/os/File.h"
#include "base/os/Process.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace interop_test
{
namespace fs = std::filesystem;

inline fs::path sourceDir() { return APP_SOURCE_DIR; }
inline fs::path artifactDir() { return fs::path(APP_ARTIFACT_DIR) / "interop"; }

// This process's fixture folder: ctest runs every test case in its own process, in parallel, so two processes must
// never generate into (and remove) the same folder. Removed when the process exits normally.
inline fs::path runDir()
{
    struct Run
    {
        fs::path dir = artifactDir() / ("run-" + std::to_string(base::os::processId()));
        ~Run()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    };
    static const Run run;
    return run.dir;
}

// Runs a program to completion (2 min at most); its stdout+stderr in `output`.
inline bool runTool(const std::string& exe, const std::vector<std::string>& args, std::string* output = nullptr)
{
    fs::create_directories(runDir());
    const auto log = runDir() / "tool.txt";
    auto child = base::os::Child::spawn(exe, args, log.string());
    if (! child)
        return false;
    const auto status = child.value().wait(120'000'000'000LL);
    if (output != nullptr)
    {
        std::ifstream in(log);
        std::stringstream s;
        s << in.rdbuf();
        *output = s.str();
    }
    return status && *status == 0;
}

inline std::string python()
{
    for (const char* p : {"/usr/bin/python3", "/usr/local/bin/python3", "/bin/python3"})
        if (fs::exists(p))
            return p;
    return {};
}

inline bool havePython()
{
    static const bool ok = ! python().empty() && runTool(python(), {"-c", "import zlib"});
    return ok;
}

// The generated disk tree of one description: <out>/PIONEER DJ SAMPLER/{Projects/<name>.prj, Samples/…, System/…}.
struct Generated
{
    fs::path out;      // the folder passed to prj-synth
    fs::path diskRoot; // out/PIONEER DJ SAMPLER
    fs::path prj;
};

// Generates (once per process) the fixture `name` (tests/interop/synthetic/<name>.json); nullopt = python3 missing.
inline std::optional<Generated> fixture(const std::string& name)
{
    static std::map<std::string, Generated> cache;
    if (auto it = cache.find(name); it != cache.end())
        return it->second;
    if (! havePython())
        return std::nullopt;
    Generated g;
    g.out = runDir() / ("fixture-" + name);
    fs::remove_all(g.out);
    const auto desc = sourceDir() / "tests/interop/synthetic" / (name + ".json");
    std::string text;
    const bool ok = runTool(python(), {(sourceDir() / "tools/prj-dump/prj-synth.py").string(), desc.string(),
                                       g.out.string()},
                            &text);
    INFO(text);
    REQUIRE(ok);
    while (! text.empty() && (text.back() == '\n' || text.back() == ' '))
        text.pop_back();
    g.prj = text.substr(text.rfind('\n') == std::string::npos ? 0 : text.rfind('\n') + 1);
    REQUIRE(fs::is_regular_file(g.prj));
    g.diskRoot = g.prj.parent_path().parent_path();
    cache.emplace(name, g);
    return g;
}

inline std::vector<std::byte> bytesOf(const fs::path& f)
{
    auto r = base::os::readFile(f.string());
    REQUIRE(r.ok());
    return std::move(r.value());
}

// A stock tree as a version 1 file: versionNo 1, every Steps blob in the 112-byte record layout (13 main words + 12
// FX; main slots 13–22 are not in the file).
inline void toVersion1(services::interop::sp16::Node& root)
{
    using namespace services::interop::sp16;
    for (auto& [name, v] : root.props)
        if (name == "versionNo")
            v = Var::ofInt(1);
    const auto& v1 = kStepLayouts[0];
    for (auto& scene : root.children)
        for (auto& pattern : scene.children)
            for (auto& [name, v] : pattern.props)
                if (name == "Steps")
                {
                    auto rec = decodeSteps(v.bin);
                    REQUIRE(rec);
                    std::vector<std::byte> raw(v1.blobBytes());
                    auto put = [&](std::size_t at, std::uint32_t w)
                    {
                        for (int k = 0; k < 4; ++k)
                            raw[at + static_cast<std::size_t>(k)] = static_cast<std::byte>((w >> (8 * k)) & 0xffu);
                    };
                    for (std::size_t k = 0; k < rec.value().size(); ++k)
                    {
                        const auto& r = rec.value()[k];
                        const auto at = k * v1.recordBytes;
                        put(at, static_cast<std::uint32_t>(r.trigger));
                        put(at + 4, static_cast<std::uint32_t>(r.value2));
                        put(at + 8, static_cast<std::uint32_t>(r.typeFlags));
                        for (int w = 0; w < v1.keptMain; ++w)
                            put(at + 12 + 4 * static_cast<std::size_t>(w), r.slots[static_cast<std::size_t>(w)].pack());
                        for (int f = 0; f < kStepFxWords; ++f)
                            put(at + 12 + 4 * static_cast<std::size_t>(v1.mainWordsInFile + f),
                                r.slots[static_cast<std::size_t>(kLockWords - kStepFxWords + f)].pack());
                    }
                    v = Var::ofBinary(deflateZlib(raw, kInnerLevel));
                }
}

#define INTEROP_FIXTURE(var, name)                                                                                     \
    const auto var##Opt = ::interop_test::fixture(name);                                                               \
    if (! var##Opt)                                                                                                    \
        SKIP("python3 not available: the synthetic fixtures cannot be generated");                                    \
    const auto& var = *var##Opt
} // namespace interop_test
