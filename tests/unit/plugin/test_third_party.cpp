// Third-party Linux CLAP plug-ins (plan §16 P10): when LSP plug-ins and Cardinal are installed on the search path
// ($CLAP_PATH, ~/.clap, /usr/lib/clap, /usr/local/lib/clap), the scanner probes them, the host runs an LSP effect
// and the Cardinal synth, and their state survives a round trip into a fresh instance. Skipped when absent; the
// binaries are only read. Their own allocations on the audio thread are counted, not fatal (not ours to fix).
#include "PluginTestUtil.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/scan/Probe.h"
#include "plugin/scan/Scanner.h"

#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <optional>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugin::scan::Scanner;

namespace
{
std::string findInstalled(const std::string& fileName)
{
    for (const auto& p : Scanner::findBinaries(Scanner::defaultSearchPaths()))
        if (std::filesystem::path(p).filename() == fileName)
            return p;
    return {};
}

struct NoRtAbort
{
    NoRtAbort() { base::rt::setAbortOnViolation(false); }
    ~NoRtAbort() { base::rt::setAbortOnViolation(true); }
};

// Lets the audio thread stop processing before the instance is destroyed.
void unmount(Instance& i, plugintest::AudioThread& audio)
{
    plugintest::Block scratch;
    engine::BlockContext ctx {};
    for (int k = 0; k < 8 && ! i.detach(); ++k)
        audio.run([&] { i.process(ctx, nullptr, nullptr, scratch.l.data(), scratch.r.data()); });
}

void pump(Instance& i, int ms)
{
    for (int t = 0; t < ms; t += 10)
        i.idle(static_cast<std::uint32_t>(t));
}
} // namespace

TEST_CASE("third party: an LSP effect processes audio and restores its state", "[plugin][thirdparty]")
{
    const std::string path = findInstalled("lsp-plugins.clap");
    if (path.empty())
        SKIP("lsp-plugins.clap is not installed");
    NoRtAbort relaxed;
    auto probed = plugin::scan::probeBinary(path);
    REQUIRE(probed);
    CHECK(probed.value().size() > 100);

    const char* id = "in.lsp-plug.para_equalizer_x8_stereo";
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, path, id, Role::Effect);
    REQUIRE(made);
    auto& eq = *made.value();
    REQUIRE(eq.activate(44100.0));
    CHECK(eq.ports().inChannels == 2);
    CHECK(eq.params().size() > 10);
    {
        // No org.sixteen.screen: the encoders page through its parameters (its own remote-controls pages, if any).
        plugin::clap::RemoteControls rc(eq);
        CHECK(rc.pageCount() > 1);
        CHECK(rc.paramFor(0, false) != nullptr);
        CHECK_FALSE(plugin::clap::PluginScreen(eq).available());
    }

    plugintest::Block in, out;
    engine::BlockContext ctx {};
    float peak = 0.0f;
    std::uint64_t frame = 0;
    for (int b = 0; b < 200; ++b)
    {
        for (std::size_t i = 0; i < in.l.size(); ++i, ++frame)
            in.l[i] = in.r[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 1000.0 * frame / 44100.0));
        out = plugintest::Block {};
        audio.run([&] { out.wrote = eq.process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        if (b > 100)
            peak = std::max(peak, out.peak());
        eq.idle(static_cast<std::uint32_t>(b));
    }
    CHECK(peak > 0.3f); // a flat EQ passes the sine
    CHECK(peak < 0.7f);
    CHECK(eq.processErrors() == 0);

    auto state = eq.saveState();
    REQUIRE(state);
    CHECK(state.value().size() > 0);
    auto again = Instance::create(reg, path, id, Role::Effect);
    REQUIRE(again);
    REQUIRE(again.value()->loadState(state.value()));
    CHECK(eq.hostThreadViolations() == 0);
    unmount(eq, audio);
    INFO("audio-thread allocations by the plug-in: " << base::rt::violationCount());
}

TEST_CASE("third party: Cardinal Synth plays notes and restores its state", "[plugin][thirdparty]")
{
    const std::string path = findInstalled("CardinalSynth.clap");
    if (path.empty())
        SKIP("CardinalSynth.clap is not installed (CLAP_PATH can point at a Cardinal.clap folder)");
    NoRtAbort relaxed;
    // Cardinal writes its settings under the config directory: keep that out of the user's.
    struct ConfigHome
    {
        std::string dir = base::os::tempDirectory() + "/clap-cardinal-test";
        std::optional<std::string> saved = base::os::environment("XDG_CONFIG_HOME");
        ConfigHome()
        {
            std::filesystem::create_directories(dir);
            ::setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
        }
        ~ConfigHome()
        {
            if (saved)
                ::setenv("XDG_CONFIG_HOME", saved->c_str(), 1);
            else
                ::unsetenv("XDG_CONFIG_HOME");
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    } configHome;
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, path, "studio.kx.distrho.cardinal#synth", Role::Instrument);
    REQUIRE(made);
    auto& synth = *made.value();
    REQUIRE(synth.activate(44100.0));
    CHECK(synth.ports().outChannels == 2);
    pump(synth, 100);

    engine::BlockContext ctx {};
    plugintest::Block out;
    int wrote = 0;
    for (int b = 0; b < 100; ++b)
    {
        audio.run([&] {
            if (b == 2)
                synth.pushNote(plugintest::note(engine::notes::NoteKind::On, 0, 60, 100, 1));
            if (b == 60)
                synth.pushNote(plugintest::note(engine::notes::NoteKind::Off, 0, 60, 0, 1));
            out.wrote = synth.process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        wrote += out.wrote ? 1 : 0;
        synth.idle(static_cast<std::uint32_t>(100 + b));
    }
    CHECK(wrote > 0);
    CHECK(synth.processErrors() == 0);

    auto state = synth.saveState();
    REQUIRE(state);
    CHECK(state.value().size() > 0);
    auto again = Instance::create(reg, path, "studio.kx.distrho.cardinal#synth", Role::Instrument);
    REQUIRE(again);
    REQUIRE(again.value()->loadState(state.value()));
    pump(*again.value(), 100);
    CHECK(synth.hostThreadViolations() == 0);
    unmount(synth, audio);
}
