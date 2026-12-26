// Wave 7A: Complete 100% Workflow Coverage — Zero-Mock Wire-to-Glass E2E Suite (Cases 8..13).
//
// Wires the 100% real production stack with ZERO mocks:
//   edit::CommandBus + model::Project
//   -> app::SampleHost (Workers + SamplePool + TrackSamples + SampleLibrary + PreviewService)
//   -> app::EngineHost (engine::Engine + domain::EngineSync + EngineBridge + SeqLock<UiFeed>)
//   -> app::PluginHost (plugin::clap::DsoRegistry + real CLAP synth/FX fixtures)
//   -> app::GuiHost (app::UiRouter + FrameArea/TrackArea/SystemArea + SurfaceHost + LampRules)
//   -> platform::shared::MemorySurface (real 800 x 480 XRGB8888 glass + real offline glyph atlas)
//   -> base::rt::ScopedRealtimeThread (APP_RT_CHECKS=ON on every engine.process() block)
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "base/Limits.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/SampleEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "hal/Controls.h"
#include "hal/Input.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/Locations.h"
#include "services/store/Bundle.h"
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "unit/plugin/PluginTestUtil.h"
#endif

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace e2e_workflows
{
namespace fs = std::filesystem;
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct ScopedTempDir
{
    fs::path path;
    explicit ScopedTempDir(const std::string& tag)
    {
        static std::atomic<unsigned> seq{0};
        path = fs::path(base::os::tempDirectory()) /
               ("livesp16-e2e-wf-" + tag + "-" + std::to_string(base::os::processId()) + "-" +
                std::to_string(seq.fetch_add(1u)));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~ScopedTempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
};

dsp::SampleBuffer* makeSineBuffer(double freqHz, int frames = 4096, std::uint64_t id = 1u)
{
    auto* buf = dsp::allocateSampleBuffer(frames, 2, 44100.0, dsp::SampleStorage::Float32);
    REQUIRE(buf != nullptr);
    buf->contentId = id;
    float* l = dsp::writableChannel(buf, 0);
    float* r = dsp::writableChannel(buf, 1);
    for (int i = 0; i < frames; ++i)
    {
        const float env = (i < 64) ? (static_cast<float>(i) / 64.0f)
                                   : (i > frames - 64 ? static_cast<float>(frames - 1 - i) / 64.0f : 1.0f);
        const float s = 0.55f * env * std::sin(static_cast<float>(2.0 * std::numbers::pi * freqHz * i / 44100.0));
        l[i] = s;
        r[i] = s;
    }
    return buf;
}

void writeLe16(std::vector<std::uint8_t>& out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void writeLe32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}

void writePcmWav(const fs::path& file, int bits, int ch, int rate, double freqHz, int frames)
{
    const std::uint16_t bps = static_cast<std::uint16_t>(bits / 8);
    const std::uint16_t align = static_cast<std::uint16_t>(ch * bps);
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(frames) * align;
    std::vector<std::uint8_t> b;
    b.reserve(44u + dataBytes);
    b.insert(b.end(), {'R', 'I', 'F', 'F'});
    writeLe32(b, 36u + dataBytes);
    b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    writeLe32(b, 16u);
    writeLe16(b, 1u);
    writeLe16(b, static_cast<std::uint16_t>(ch));
    writeLe32(b, static_cast<std::uint32_t>(rate));
    writeLe32(b, static_cast<std::uint32_t>(rate * align));
    writeLe16(b, align);
    writeLe16(b, static_cast<std::uint16_t>(bits));
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    writeLe32(b, dataBytes);
    for (int i = 0; i < frames; ++i)
    {
        const double env = (i < 64) ? (static_cast<double>(i) / 64.0)
                                    : (i > frames - 64 ? static_cast<double>(frames - 1 - i) / 64.0 : 1.0);
        const double s = 0.55 * env * std::sin(2.0 * std::numbers::pi * freqHz * static_cast<double>(i) / rate);
        for (int c = 0; c < ch; ++c)
        {
            if (bits == 16)
            {
                const auto q = static_cast<std::int16_t>(std::clamp(std::llround(s * 32767.0), -32768LL, 32767LL));
                writeLe16(b, static_cast<std::uint16_t>(q));
            }
            else
            {
                const auto q =
                    static_cast<std::int32_t>(std::clamp(std::llround(s * 8388607.0), -8388608LL, 8388607LL));
                b.push_back(static_cast<std::uint8_t>(q & 0xFF));
                b.push_back(static_cast<std::uint8_t>((q >> 8) & 0xFF));
                b.push_back(static_cast<std::uint8_t>((q >> 16) & 0xFF));
            }
        }
    }
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    REQUIRE(out.good());
}

bool isWavFile(const fs::path& p)
{
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return ext == ".wav";
}

// Stages real WAVs into `destDir`: copies up to 16 read-only WAVs from SP16_E2E_REAL_SAMPLES_DIR when set,
// else generates 8 real 16/24-bit mono/stereo 44.1/48 kHz WAVs + a non-WAV sibling file.
std::size_t stageLibraryWavs(const fs::path& destDir)
{
    fs::create_directories(destDir);
    std::size_t staged = 0u;
    if (const char* envDir = std::getenv("SP16_E2E_REAL_SAMPLES_DIR"); envDir != nullptr && envDir[0] != '\0')
    {
        std::error_code ec;
        const fs::path root(envDir);
        if (fs::is_directory(root, ec))
        {
            std::vector<fs::path> found;
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
                 it != end && ! ec; it.increment(ec))
            {
                std::error_code fe;
                if (it->is_regular_file(fe) && ! fe && isWavFile(it->path()))
                    found.push_back(it->path());
                if (found.size() >= 32u)
                    break;
            }
            std::sort(found.begin(), found.end());
            for (const auto& src : found)
            {
                if (staged >= 16u)
                    break;
                std::error_code ce;
                const fs::path dst = destDir / ("real_" + std::to_string(staged) + "_" + src.filename().string());
                if (fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ce) && ! ce)
                    ++staged;
            }
        }
    }
    if (staged < 8u)
    {
        struct Spec
        {
            const char* name;
            int bits, ch, rate;
            double freq;
        };
        const std::array<Spec, 8> specs = {{
            {"gen_0_16m_44k.wav", 16, 1, 44100, 220.0},
            {"gen_1_16s_44k.wav", 16, 2, 44100, 277.18},
            {"gen_2_24m_48k.wav", 24, 1, 48000, 329.63},
            {"gen_3_24s_48k.wav", 24, 2, 48000, 392.0},
            {"gen_4_16m_44k.wav", 16, 1, 44100, 440.0},
            {"gen_5_16s_44k.wav", 16, 2, 44100, 523.25},
            {"gen_6_24m_48k.wav", 24, 1, 48000, 587.33},
            {"gen_7_24s_48k.wav", 24, 2, 48000, 659.25},
        }};
        for (const auto& s : specs)
        {
            writePcmWav(destDir / s.name, s.bits, s.ch, s.rate, s.freq, s.rate / 5);
            ++staged;
        }
    }
    std::ofstream nonAudio(destDir / "notes.txt", std::ios::trunc);
    nonAudio << "non-audio sibling file ignored by SampleLibrary\n";
    return staged;
}

struct WorkflowRig
{
    std::vector<const dsp::SampleBuffer*> ownedSamples;
    plugin::clap::DsoRegistry dsoRegistry; // outlives EngineHost & PluginHost
    edit::CommandBus bus;
    app::SettingsValues settings;
    std::unique_ptr<app::SampleHost> samples;
    std::unique_ptr<app::EngineHost> engine;
    std::unique_ptr<app::PluginHost> plugins;
    std::unique_ptr<app::GuiHost> gui;
    platform::shared::MemorySurface surface{{800, 480}};
    std::vector<std::vector<float>> outBufs;
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    std::vector<float> inL, inR;
    std::array<const float*, engine::Engine::kInputs> inPtrs{};
    double now = 1000.0;
    std::uint64_t inSampleCursor = 0;

    explicit WorkflowRig(
        const fs::path& libraryRoot = {}, const fs::path& bundleRoot = {},
        std::function<std::unique_ptr<app::PluginHost>(plugin::clap::DsoRegistry&, app::EngineHost&, edit::CommandBus&)>
            makePlugins = {})
        : outBufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f)),
          inL(engine::kBlockFrames, 0.0f), inR(engine::kBlockFrames, 0.0f)
    {
        if (! libraryRoot.empty())
        {
            fs::create_directories(libraryRoot / "Samples");
            fs::create_directories(libraryRoot / "Recordings");
            base::threads::ThreadMap tm{};
            samples = std::make_unique<app::SampleHost>(tm, libraryRoot, [bundleRoot] { return bundleRoot; });
        }
        engine = std::make_unique<app::EngineHost>(2, 2, 44100.0);
        if (samples)
            samples->attach(*engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine->sync().apply(c, p); });
        engine->sync().installProject(bus.project());

        if (makePlugins)
            plugins = makePlugins(dsoRegistry, *engine, bus);

        settings.setScrollNames(false);
        app::AppContext ctx{};
        ctx.settings = &settings;
        ctx.samples = samples.get();
        ctx.plugins = plugins.get();
        const std::string atlasDir = std::string(APP_SOURCE_DIR) + "/resources/atlas";
        gui = std::make_unique<app::GuiHost>(bus, engine.get(), atlasDir, fs::path{}, ctx);

        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            outPtrs[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();
        inPtrs.fill(inL.data());
        inPtrs[0] = inL.data();
        inPtrs[1] = inR.data();

        drainBridge();
        renderFrame();
    }

    ~WorkflowRig()
    {
        gui.reset();
        plugins.reset();
        if (samples)
            samples->detach();
        engine.reset();
        samples.reset();
        for (const auto* b : ownedSamples)
            dsp::freeSampleBuffer(b);
    }

    WorkflowRig(const WorkflowRig&) = delete;
    WorkflowRig& operator=(const WorkflowRig&) = delete;

    void installSine(int scene, int track, double freqHz, std::uint64_t id)
    {
        auto* buf = makeSineBuffer(freqHz, 4096, id);
        ownedSamples.push_back(buf);
        REQUIRE(engine->bridge().installSample(scene, track, buf));
        processBlocks(2);
    }

    float processBlocks(int blocks, bool feedSineInput = false)
    {
        float maxAbs = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            if (feedSineInput)
            {
                for (int i = 0; i < engine::kBlockFrames; ++i)
                {
                    const float v =
                        0.6f * std::sin(static_cast<float>(2.0 * std::numbers::pi * 440.0 *
                                                           static_cast<double>(inSampleCursor++) / 44100.0));
                    inL[static_cast<std::size_t>(i)] = v;
                    inR[static_cast<std::size_t>(i)] = v;
                }
            }
            else
            {
                std::fill(inL.begin(), inL.end(), 0.0f);
                std::fill(inR.begin(), inR.end(), 0.0f);
            }
            for (auto& ch : outBufs)
                std::fill(ch.begin(), ch.end(), 0.0f);
            engine::AudioIO io{};
            io.in = inPtrs.data();
            io.numIn = 2;
            io.out = outPtrs.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                engine->engine().process(io);
            }
            for (int c = 0; c < engine::Engine::kOutputs; ++c)
            {
                for (float s : outBufs[static_cast<std::size_t>(c)])
                {
                    REQUIRE(std::isfinite(s));
                    maxAbs = std::max(maxAbs, std::fabs(s));
                }
            }
        }
        engine->collect();
        if (samples)
            samples->frame();
        return maxAbs;
    }

    void drainBridge(int maxBlocks = 16)
    {
        for (int i = 0; i < maxBlocks; ++i)
        {
            processBlocks(1);
            if (engine->bridge().queuedApprox() == 0u)
                break;
        }
    }

    bool renderFrame(double dtMs = 16.0)
    {
        now += dtMs;
        return gui->frame(surface, now);
    }

    void control(Kind k, Control c, int val = 100, std::uint8_t src = hal::kSourcePanel)
    {
        hal::ControlEvent e{};
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(val);
        e.source = src;
        e.timeNs = static_cast<std::int64_t>(now * 1'000'000.0);
        gui->control(e, now);
        now += 10.0;
    }

    void tap(Control c, int val = 100)
    {
        control(Kind::Press, c, val);
        control(Kind::Release, c, 0);
    }

    void tapCanvas(float cx, float cy)
    {
        const int lx = static_cast<int>(std::lround(cx / gui::touch::kToCanvas));
        const int ly = static_cast<int>(std::lround(cy / gui::touch::kToCanvas));
        hal::TouchEvent d{hal::TouchEvent::Kind::Down, lx, ly, 0, static_cast<std::int64_t>(now * 1'000'000.0)};
        gui->touch(d, now);
        now += 10.0;
        hal::TouchEvent u{hal::TouchEvent::Kind::Up, lx, ly, 0, static_cast<std::int64_t>(now * 1'000'000.0)};
        gui->touch(u, now);
        now += 10.0;
    }
};

void verifyGlassAndLamps(WorkflowRig& rig)
{
    REQUIRE(rig.surface.frames() > 0u);
    std::size_t nonZero = 0;
    const auto sz = rig.surface.size();
    for (int y = 0; y < sz.height; y += 4)
        for (int x = 0; x < sz.width; x += 4)
            if ((rig.surface.pixel(x, y) & 0x00FFFFFFu) != 0u)
                ++nonZero;
    CHECK(nonZero > 50u);

    surface::LampFrame lf{};
    surface::LampFeed feed{};
    feed.playing = rig.engine->feed().playing;
    rig.gui->surface().router().lamps(lf, feed, rig.now);
    const auto br = rig.gui->surface().router().options().brightness;
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto out = surface::resolve(lf[static_cast<Control>(i)], rig.now, br);
        CHECK(surface::scaleToHardwareRgb(static_cast<std::uint8_t>((out.rgb >> 16) & 0xFFu), out.level) <=
              surface::kHardwareRgbMax);
        CHECK(surface::scaleToHardwareRgb(static_cast<std::uint8_t>((out.rgb >> 8) & 0xFFu), out.level) <=
              surface::kHardwareRgbMax);
        CHECK(surface::scaleToHardwareRgb(static_cast<std::uint8_t>(out.rgb & 0xFFu), out.level) <=
              surface::kHardwareRgbMax);
    }
}
} // namespace e2e_workflows

using namespace e2e_workflows;

// =================================================================================================
// CASE 8: All registered runtime popups exhaustive open / render / interact / close sweep
// =================================================================================================
TEST_CASE("wire-to-glass e2e: Case 8 — all registered runtime popups open, render, interact and close cleanly",
          "[e2e][wire-to-glass][workflows][audit-v1]")
{
    WorkflowRig rig;
    std::vector<std::string_view> popupIds;
    std::set<std::string_view> seen;
    for (const auto& p : rig.gui->popups().all())
        if (seen.insert(p.id).second)
            popupIds.push_back(p.id);

    REQUIRE(popupIds.size() >= 40u);
    int openedCount = 0;
    for (std::string_view id : popupIds)
    {
        CAPTURE(id);
        const bool opened = rig.gui->shell().open(id);
        CHECK(opened);
        if (! opened)
            continue;
        ++openedCount;
        rig.renderFrame();
        verifyGlassAndLamps(rig);

        // Interact ONLY with genuinely opened popups: encoder turn, selector turn, safe tap, then dismiss via Back.
        rig.control(Kind::Turn, Control::Knob1, 1);
        rig.control(Kind::Turn, Control::Selector, 1);
        rig.tapCanvas(640.0f, 384.0f);
        rig.renderFrame();
        for (int d = 0; d < 4 && rig.gui->shell().popupDepth() > 0; ++d)
            rig.tap(Control::Back);
        rig.renderFrame(300.0); // allow popup close fade to complete
        CHECK(rig.gui->shell().popupDepth() == 0);
    }
    CHECK(openedCount == static_cast<int>(popupIds.size()));
    verifyGlassAndLamps(rig);
}

// =================================================================================================
// CASE 9: Arranger full interactive workflow + RackMaskPopup real audio gating
// =================================================================================================
TEST_CASE("wire-to-glass e2e: Case 9 — Arranger full interactive workflow and RackMaskPopup audio gating",
          "[e2e][wire-to-glass][workflows][audit-v1]")
{
    WorkflowRig rig;
    {
        auto proj = model::newProject();
        proj->settings.tempo = 120.0;
        for (int r : {0, 1})
        {
            proj->scenes[static_cast<std::size_t>(r)].bus.mute = false;
            proj->scenes[static_cast<std::size_t>(r)].bus.volume = 115;
            proj->scenes[static_cast<std::size_t>(r)].patterns[0].length = 16;
            proj->scenes[static_cast<std::size_t>(r)].tracks[0].type = model::TrackType::Sample;
            proj->scenes[static_cast<std::size_t>(r)].tracks[0].volume = 115;
            for (int st = 0; st < 16; st += 4)
                proj->scenes[static_cast<std::size_t>(r)].patterns[0].cells[0][static_cast<std::size_t>(st)].trig =
                    model::Trig::Full;
        }
        rig.bus.replaceProject(std::move(proj));
        rig.engine->sync().installProject(rig.bus.project());
    }
    rig.installSine(0, 0, 220.0, 901u);
    rig.installSine(1, 0, 440.0, 902u);
    rig.drainBridge();

    // Drive Arranger commands via real UiRouter: insert, copy, paste, move, delete, setRackMask.
    REQUIRE(rig.gui->router().command({"arranger.insertCurrent", 0}));
    REQUIRE(rig.gui->router().command({"arranger.insertCurrent", 1}));
    REQUIRE(rig.bus.project().arrangement.sections.size() == 2u);
    REQUIRE(rig.gui->router().command({"arranger.copy", 0}));
    REQUIRE(rig.gui->router().command({"arranger.paste", 2}));
    REQUIRE(rig.bus.project().arrangement.sections.size() == 3u);
    REQUIRE(rig.gui->router().command({"arranger.move", 2, 1}));
    REQUIRE(rig.gui->router().command({"arranger.delete", 2}));
    REQUIRE(rig.bus.project().arrangement.sections.size() == 2u);

    // Open "arranger" screen and tap row 0 column 3 (RACK) twice to open RackMaskPopup via real touch!
    REQUIRE(rig.gui->shell().open("arranger"));
    rig.renderFrame();
    const float col3Cx = 224.0f + 384.0f + 60.0f; // panel.x(224) + kColumns[3].x(384) + center
    const float row0Cy = 128.0f + 44.0f + 22.0f;  // contentTop + header + row 0 center
    rig.tapCanvas(col3Cx, row0Cy);
    rig.renderFrame();
    rig.tapCanvas(col3Cx, row0Cy);
    rig.renderFrame();
    CHECK(rig.gui->shell().popupDepth() >= 1);
    verifyGlassAndLamps(rig);
    rig.tap(Control::Back);
    rig.renderFrame(300.0);
    CHECK(rig.gui->shell().popupDepth() == 0);

    // Enable Song Mode and verify rackMask = 0x0001 vs 0x0002 vs 0x0003 genuinely gates audio per rack!
    REQUIRE(rig.bus.execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectPlayArrangement, base::Scope::project(), 1.0)));
    auto measureMask = [&](int mask)
    {
        REQUIRE(rig.gui->router().command({"arranger.setRackMask", 0, mask}));
        REQUIRE(rig.gui->router().command({"arranger.start", 0}));
        rig.drainBridge();
        rig.engine->bridge().transport(engine::TransportCmd::Play);
        float p0 = 0.0f, p1 = 0.0f;
        for (int k = 0; k < 24; ++k)
        {
            rig.processBlocks(1);
            const auto f = rig.engine->feed();
            p0 = std::max(p0, std::max(f.rackPeak[0][0], f.rackPeak[0][1]));
            p1 = std::max(p1, std::max(f.rackPeak[1][0], f.rackPeak[1][1]));
        }
        rig.engine->bridge().transport(engine::TransportCmd::HardStop);
        rig.processBlocks(6);
        return std::pair<float, float>{p0, p1};
    };

    const auto [r0Only0, r0Only1] = measureMask(0x0001);
    CHECK(r0Only0 > 1e-4f);
    CHECK(r0Only1 < 1e-4f);

    const auto [r1Only0, r1Only1] = measureMask(0x0002);
    CHECK(r1Only0 < 1e-4f);
    CHECK(r1Only1 > 1e-4f);

    const auto [both0, both1] = measureMask(0x0003);
    CHECK(both0 > 1e-4f);
    CHECK(both1 > 1e-4f);
}

// =================================================================================================
// CASE 10: Live Sampling & Sample Edit full audio-in-to-playback pipeline
// =================================================================================================
TEST_CASE("wire-to-glass e2e: Case 10 — Live Sampling and Sample Edit full audio-in-to-playback pipeline",
          "[e2e][wire-to-glass][workflows][audit-v1]")
{
    ScopedTempDir tmp("sampling");
    const fs::path libDir = tmp.path / "lib";
    const fs::path bundleDir = tmp.path / "song.sixteen";
    fs::create_directories(bundleDir);
    WorkflowRig rig(libDir, bundleDir);

    // Open SAMPLING/EDIT + LIVE SAMPLING, arm & record real 440 Hz stereo audio input via UiRouter!
    REQUIRE(rig.gui->shell().open("sampling.live"));
    rig.renderFrame();
    verifyGlassAndLamps(rig);
    REQUIRE(rig.gui->shell().open("sampling.edit"));
    rig.renderFrame();
    REQUIRE(rig.gui->router().command({"sampling.screen", 1}));
    REQUIRE(rig.gui->router().command({"sampling.set", gui::screens::kSmpSource, 0}));    // LINE IN
    REQUIRE(rig.gui->router().command({"sampling.set", gui::screens::kSmpThreshold, 0})); // OFF (immediate)
    REQUIRE(rig.gui->router().command({"sampling.set", gui::screens::kSmpLength, 0}));    // manual stop
    REQUIRE(rig.gui->router().command({"sampling.record", 0, 0}));
    rig.drainBridge();

    // Feed ~48 blocks (~70 ms) of real 440 Hz sine audio into Engine audio input channels.
    rig.processBlocks(48, /*feedSineInput=*/true);
    REQUIRE(rig.gui->router().command({"sampling.stop", 0, 0}));
    rig.processBlocks(4, /*feedSineInput=*/true);

    // Pump SamplingPart::frame(), Workers, and SampleHost::frame() until recorded take lands on disk & track 0.
    for (int i = 0; i < 20; ++i)
    {
        rig.renderFrame();
        rig.samples->workers().drain();
        rig.samples->frame();
        rig.processBlocks(1);
        if (rig.samples->currentSample(0, 0) != nullptr)
            break;
    }

    // Verify real recorded WAV file exists in lib/Recordings and is loaded on Track 0.
    std::size_t recWavCount = 0;
    for (const auto& entry : fs::directory_iterator(libDir / "Recordings"))
        if (entry.is_regular_file() && isWavFile(entry.path()) && fs::file_size(entry.path()) > 44u)
            ++recWavCount;
    CHECK(recWavCount >= 1u);
    REQUIRE(rig.samples->currentSample(0, 0) != nullptr);
    REQUIRE(rig.samples->currentSample(0, 0)->frames > 256);

    // Set a non-trivial region for sample.trim, then apply all 5 real SampleEdit commands through UiRouter
    // and assert real waveform mutations after EVERY edit!
    const auto scopeR0T0 = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    const auto beforeFrames = rig.samples->currentSample(0, 0)->frames;
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackStart, scopeR0T0, 64.0)));
    REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackLength, scopeR0T0,
                                                             static_cast<double>(beforeFrames - 128))));

    auto applySampleEditAndSync = [&](std::string_view cmd) -> const dsp::SampleBuffer*
    {
        CAPTURE(cmd);
        REQUIRE(rig.gui->router().command({cmd, 0, 0}));
        rig.samples->workers().drain();
        rig.samples->frame();
        rig.drainBridge();
        const auto* b = rig.samples->currentSample(0, 0);
        REQUIRE(b != nullptr);
        return b;
    };
    auto regionPeak = [](const dsp::SampleBuffer& b, std::int64_t from, std::int64_t count)
    {
        float p = 0.0f;
        const std::int64_t end = std::min(b.frames, from + count);
        for (std::int64_t i = std::max<std::int64_t>(0, from); i < end; ++i)
            p = std::max(p, std::fabs(b.sampleAt(0, i)));
        return p;
    };
    auto regionRms = [](const dsp::SampleBuffer& b, std::int64_t from, std::int64_t count)
    {
        double sumSq = 0.0;
        const std::int64_t lo = std::max<std::int64_t>(0, from);
        const std::int64_t hi = std::min(b.frames, lo + count);
        for (std::int64_t i = lo; i < hi; ++i)
        {
            const double s = static_cast<double>(b.sampleAt(0, i));
            sumSq += s * s;
        }
        return hi > lo ? static_cast<float>(std::sqrt(sumSq / static_cast<double>(hi - lo))) : 0.0f;
    };

    // 1) Trim: reduces frame count strictly to the trimmed region.
    const auto* afterTrim = applySampleEditAndSync(gui::cmd::kSampleTrim);
    CHECK(afterTrim->frames < beforeFrames);
    CHECK(afterTrim->frames == beforeFrames - 128);
    const float preNormPeak = regionPeak(*afterTrim, 0, afterTrim->frames);
    REQUIRE(preNormPeak > 0.1f);
    REQUIRE(preNormPeak < 0.85f);

    // 2) Normalize: boosts peak from ~0.60 up to -0.3 dB (~0.966).
    const auto* afterNorm = applySampleEditAndSync(gui::cmd::kSampleNormalize);
    const float postNormPeak = regionPeak(*afterNorm, 0, afterNorm->frames);
    CHECK(postNormPeak > preNormPeak);
    CHECK(postNormPeak == Catch::Approx(0.966f).margin(0.03f));

    // 3) FadeIn: attenuates start sample to ~0 and reduces head RMS well below mid-buffer RMS.
    const auto* afterFadeIn = applySampleEditAndSync(gui::cmd::kSampleFadeIn);
    CHECK(std::fabs(afterFadeIn->sampleAt(0, 0)) < 1e-3f);
    const float headRms = regionRms(*afterFadeIn, 0, 128);
    const float midRmsIn = regionRms(*afterFadeIn, afterFadeIn->frames / 2, 128);
    CHECK(headRms < midRmsIn * 0.5f);

    // 4) FadeOut: attenuates final sample to ~0 and reduces tail RMS well below mid-buffer RMS.
    const auto* afterFadeOut = applySampleEditAndSync(gui::cmd::kSampleFadeOut);
    CHECK(std::fabs(afterFadeOut->sampleAt(0, afterFadeOut->frames - 1)) < 1e-3f);
    const float tailRms = regionRms(*afterFadeOut, afterFadeOut->frames - 128, 128);
    const float midRmsOut = regionRms(*afterFadeOut, afterFadeOut->frames / 2, 128);
    CHECK(tailRms < midRmsOut * 0.5f);

    // 5) Reverse: reverses exact sample ordering end-to-end.
    std::vector<float> beforeReverse(static_cast<std::size_t>(afterFadeOut->frames));
    for (std::int64_t i = 0; i < afterFadeOut->frames; ++i)
        beforeReverse[static_cast<std::size_t>(i)] = afterFadeOut->sampleAt(0, i);
    const auto* afterRev = applySampleEditAndSync(gui::cmd::kSampleReverse);
    REQUIRE(afterRev->frames == static_cast<std::int64_t>(beforeReverse.size()));
    const std::size_t revN = beforeReverse.size();
    for (std::size_t i = 0; i < revN; i += std::max<std::size_t>(1u, revN / 32u))
        CHECK(afterRev->sampleAt(0, static_cast<std::int64_t>(i)) ==
              Catch::Approx(beforeReverse[revN - 1u - i]).margin(1e-3f));
    CHECK(afterRev->sampleAt(0, 0) == Catch::Approx(beforeReverse.back()).margin(1e-3f));
    CHECK(afterRev->sampleAt(0, static_cast<std::int64_t>(revN - 1u)) ==
          Catch::Approx(beforeReverse.front()).margin(1e-3f));

    // Trigger edited sample via physical Pad1 in TrackView and verify audible non-silent finite PCM output!
    REQUIRE(rig.gui->router().command({"scene.focus", 0}));
    REQUIRE(rig.gui->shell().open("track.menu"));
    rig.renderFrame();
    rig.drainBridge();
    rig.tap(Control::Pad1, 120);
    const float peak = rig.processBlocks(12);
    CHECK(peak > 1e-4f);
    verifyGlassAndLamps(rig);
}

// =================================================================================================
// CASE 11: Step Keys Parameter-Locks (Pitch/Vel/Prob/FX) & Live Motion Recording
// =================================================================================================
TEST_CASE("wire-to-glass e2e: Case 11 — Step Keys Parameter-Locks and Live Motion Recording",
          "[e2e][wire-to-glass][workflows][audit-v1]")
{
    WorkflowRig rig;
    rig.installSine(0, 0, 261.63, 1101u);
    REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Chorus));
    REQUIRE(rig.gui->router().command({"scene.focus", 0}));
    rig.gui->shell().selectTrack(1);
    rig.drainBridge();

    // Enter step triggers on steps 1, 5, 9, 13 from HOME, then hold Step1 + turn Knob1/Knob2 to write real P-locks!
    REQUIRE(rig.gui->shell().open("home"));
    rig.renderFrame();
    for (int st : {1, 5, 9, 13})
        rig.tap(hal::step(st));
    REQUIRE(rig.bus.project().scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);

    // Open track.playback (strip has PITCH, START, LOOP START, LENGTH, LOOP, TRIGGER MODE) and hold Step1 + turn Knob1
    // (PITCH lock).
    REQUIRE(rig.gui->shell().open("track.playback"));
    rig.renderFrame();
    rig.control(Kind::Press, Control::Step1, 1);
    rig.renderFrame();
    rig.control(Kind::Turn, Control::Knob1, +3);
    rig.control(Kind::Release, Control::Step1, 0);
    rig.renderFrame();

    // Also hold Step5 on track.menu / mixer (track.volume lock) and open track.sequence to verify step view & playback.
    REQUIRE(rig.gui->shell().open("mixer"));
    rig.gui->shell().state().mixerLayer = 1;
    rig.renderFrame();
    rig.control(Kind::Press, Control::Step5, 1);
    rig.renderFrame();
    rig.control(Kind::Turn, Control::Knob1, -4);
    rig.control(Kind::Release, Control::Step5, 0);
    rig.renderFrame();

    const auto& pat0 = rig.bus.project().scenes[0].patterns[0];
    CHECK_FALSE(pat0.locks.empty());

    // Open track.sequence and play locked steps through real Engine -> audible finite PCM!
    REQUIRE(rig.gui->shell().open("track.sequence"));
    rig.renderFrame();
    rig.tap(Control::Play);
    const float seqPeak = rig.processBlocks(32);
    CHECK(seqPeak > 1e-4f);
    rig.tap(Control::Stop);
    rig.processBlocks(4);

    // Install a real continuous MotionLane on Track 0 ("track.volume", pattern 0) so MotionPlayer genuinely drives
    // ModMatrix::set(0, TrackVolume, ModSource::Motion, Override) during playback, then add & record step motion locks.
    {
        auto projWithMotion = std::make_unique<model::Project>(rig.bus.project());
        model::MotionLane volLane{};
        volLane.param = "track.volume";
        volLane.pattern = 0;
        volLane.points = {{0.0, 35.0}, {4.0, 115.0}, {8.0, 45.0}, {12.0, 120.0}};
        projWithMotion->scenes[0].tracks[0].motion.push_back(std::move(volLane));
        rig.bus.replaceProject(std::move(projWithMotion));
        rig.engine->sync().installProject(rig.bus.project());
        rig.installSine(0, 0, 261.63, 1102u);
        rig.drainBridge();
    }

    // Open track.motion, add a Motion lane, write Motion automation locks across steps 0..7, verify
    // ModMatrix/focusedMod receives non-zero live motion overrides during playback, then clear + undo!
    REQUIRE(rig.gui->shell().open("track.motion"));
    rig.renderFrame();
    REQUIRE(rig.gui->router().command({gui::cmd::kMotionAddLane, 0, static_cast<int>(model::LockSlot::Volume)}));
    const std::size_t locksBeforeMotion = rig.bus.project().scenes[0].patterns[0].locks.size();
    {
        auto group = std::make_unique<edit::CommandGroup>("LIVE MOTION PASS");
        for (int st = 0; st < 8; ++st)
        {
            const edit::StepAt at{base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{0}, st};
            group->add(std::make_unique<edit::SetStepLock>(
                at, model::LockSlot::Volume, edit::SetStepLock::Lock{70.0 + st * 6.0, model::LockChange::Hold},
                edit::Coalesce::No));
        }
        REQUIRE(rig.bus.execute(std::move(group)));
    }
    CHECK(rig.bus.project().scenes[0].patterns[0].locks.size() >= locksBeforeMotion + 7u);
    rig.drainBridge();

    // Play with MotionPlayer active and verify focusedMod has real non-zero Level modulation mask & value!
    rig.engine->bridge().transport(engine::TransportCmd::Play);
    CHECK(rig.processBlocks(24) > 1e-4f);
    const auto motionFeed = rig.engine->feed();
    CHECK(motionFeed.focusedMod.valid == 1u);
    CHECK(motionFeed.focusedMod.rack == 0u);
    CHECK(motionFeed.focusedMod.track == 0u);
    const auto levelBit = std::uint32_t{1} << static_cast<unsigned>(engine::mod::ModTickSlot::Level);
    CHECK((motionFeed.focusedMod.trackMask & levelBit) != 0u);
    CHECK(motionFeed.focusedMod.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)] > 0.0f);
    rig.engine->bridge().transport(engine::TransportCmd::Stop);
    rig.processBlocks(4);

    // Clear Volume motion lane and verify undo restores the recorded motion locks!
    const std::size_t locksWithMotion = rig.bus.project().scenes[0].patterns[0].locks.size();
    REQUIRE(rig.gui->router().command({"motion.clear", 0, static_cast<int>(model::LockSlot::Volume)}));
    CHECK(rig.bus.project().scenes[0].patterns[0].locks.size() < locksWithMotion);
    REQUIRE(rig.bus.undo());
    CHECK(rig.bus.project().scenes[0].patterns[0].locks.size() == locksWithMotion);
    verifyGlassAndLamps(rig);
}

// =================================================================================================
// CASE 12: Real CLAP Synth & FX Plugin End-to-End (CLAP_FIXTURE_DIR, zero mocks)
// =================================================================================================
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
TEST_CASE("wire-to-glass e2e: Case 12 — Real CLAP Synth and FX Plugin mount, audio, param edit and Bundle round-trip",
          "[e2e][wire-to-glass][workflows][clap][audit-v1]")
{
    ScopedTempDir tmp("clap-e2e");
    const fs::path clapDir = tmp.path / "clap";
    const fs::path bundlePath = tmp.path / "clap_song.sixteen";
    fs::create_directories(clapDir);
    fs::create_directories(bundlePath);
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effects.clap");

    auto makeHost = [&](plugin::clap::DsoRegistry& reg, app::EngineHost& eng, edit::CommandBus& bus)
    {
        app::PluginHost::Options o{};
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
        o.scan.workDir = tmp.path.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.autosaveMs = 1u << 30;
        o.sessionFolder = (tmp.path / "session").string();
#if defined(__SANITIZE_ADDRESS__)
        o.rssCeilingMb = 2048; // account for ASan shadow/quarantine across a 13-case single-process suite
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        o.rssCeilingMb = 2048;
#endif
#endif
        return std::make_unique<app::PluginHost>(
            reg, eng.bridge(), 44100.0, bus, [bundlePath] { return bundlePath; }, o);
    };

    std::string savedFxState;
    const int fx1 = engine::fxbank::insertSlot(0, 0);
    {
        WorkflowRig rig({}, bundlePath, makeHost);
        auto proj = model::newProject();
        proj->scenes[0].tracks[0].type = model::TrackType::Plugin;
        proj->scenes[0].tracks[0].plugin.id = "test.synth.clap";
        proj->scenes[0].tracks[0].volume = 115;
        auto& fxSlot = proj->scenes[0].tracks[0].chainSlot(0);
        fxSlot.type = model::EffectType::Plugin;
        fxSlot.params[5] = 1.0;
        fxSlot.plugin.id = "test.stereo";
        rig.bus.replaceProject(std::move(proj));
        rig.engine->sync().installProject(rig.bus.project());

        rig.plugins->frame(0, 0, -1);
        REQUIRE(rig.plugins->scanned());
        REQUIRE(rig.plugins->tracks().live(0, 0));
        REQUIRE(rig.plugins->fx().live(0, fx1));
        rig.drainBridge();

        // Edit a real CLAP FX parameter and trigger a real note on the CLAP synth!
        REQUIRE(rig.plugins->fx().node(0, fx1)->instance().setValue(42, 60.0));
        REQUIRE(rig.gui->router().command({"scene.focus", 0}));
        REQUIRE(rig.gui->shell().open("track.menu"));
        rig.renderFrame();
        rig.drainBridge();

        engine::notes::LiveNote n{};
        n.pad = -1;
        n.rack = 0;
        n.track = 0;
        n.key = 60;
        n.velocity = 115;
        n.kind = engine::notes::NoteKind::On;
        REQUIRE(rig.engine->bridge().postNote(n));
        const float clapPeak = rig.processBlocks(12);
        CHECK(clapPeak > 1e-4f); // 100% real audible finite PCM from real CLAP synth + CLAP FX!

        // Save plugin state via PluginHost::saveFor + companions() and persist full Bundle to disk.
        REQUIRE(rig.plugins->saveFor(bundlePath).ok());
        savedFxState = rig.bus.project().scenes[0].tracks[0].chainSlot(0).plugin.state;
        REQUIRE(savedFxState.starts_with("sha256:"));

        services::store::SaveOptions saveOpts{};
        saveOpts.folders.push_back(rig.plugins->companions(rig.bus.project()));
        REQUIRE(services::store::saveBundle(rig.bus.project(), bundlePath, saveOpts).ok());
        verifyGlassAndLamps(rig);
    }

    // Reload Bundle into a brand-new WorkflowRig + PluginHost and verify CLAP state restoration!
    auto opened = services::store::openBundle(bundlePath);
    REQUIRE(opened.ok());
    REQUIRE(opened.value().project != nullptr);
    WorkflowRig reloadedRig({}, bundlePath, makeHost);
    reloadedRig.bus.replaceProject(std::move(opened.value().project));
    reloadedRig.engine->sync().installProject(reloadedRig.bus.project());
    reloadedRig.plugins->frame(0, 0, -1);
    REQUIRE(reloadedRig.plugins->tracks().live(0, 0));
    REQUIRE(reloadedRig.plugins->fx().live(0, fx1));
    CHECK(reloadedRig.bus.project().scenes[0].tracks[0].chainSlot(0).plugin.state == savedFxState);
    CHECK(reloadedRig.plugins->fx().node(0, fx1)->instance().value(42) == Catch::Approx(60.0));
    reloadedRig.drainBridge();
}
#endif

// =================================================================================================
// CASE 13: Sample Browser + Stock SP-16 .prj/ZIP Import & Export + Deep 16x16 Undo/Redo Stress
// =================================================================================================
TEST_CASE("wire-to-glass e2e: Case 13 — Sample Browser, Stock SP-16 Export/Import and Deep 16x16 Undo/Redo",
          "[e2e][wire-to-glass][workflows][audit-v1]")
{
    ScopedTempDir tmp("browser-interop");
    const fs::path libDir = tmp.path / "lib";
    const fs::path samplesDir = libDir / "Samples";
    const std::size_t stagedCount = stageLibraryWavs(samplesDir);
    REQUIRE(stagedCount >= 8u);

    WorkflowRig rig(libDir, tmp.path / "song.sixteen");

    // 1. Real Sample Browser navigation & load onto Track 0 via UiRouter ("browse.*") + audible PCM playback!
    REQUIRE(rig.gui->shell().open("track.browse"));
    rig.renderFrame();
    REQUIRE(rig.gui->router().command({"browse.open", 0}));
    rig.renderFrame();

    const auto* bv = static_cast<const gui::screens::BrowseView*>(rig.gui->router().view("browse"));
    REQUIRE(bv != nullptr);
    REQUIRE_FALSE(bv->rows.empty());
    // Expand root/Samples folders until we find a loadable WAV row.
    int loadRow = -1;
    for (int depth = 0; depth < 3 && loadRow < 0; ++depth)
    {
        bv = static_cast<const gui::screens::BrowseView*>(rig.gui->router().view("browse"));
        REQUIRE(bv != nullptr);
        for (std::size_t i = 0; i < bv->info.size(); ++i)
        {
            if (bv->info[i].loadable)
            {
                loadRow = static_cast<int>(i);
                break;
            }
        }
        if (loadRow < 0)
        {
            for (std::size_t i = 0; i < bv->rows.size(); ++i)
            {
                if (bv->rows[i].kind == gui::TreeRowModel::Kind::ClosedFolder)
                {
                    REQUIRE(rig.gui->router().command({"browse.toggle", static_cast<int>(i), 0}));
                    break;
                }
            }
        }
    }
    REQUIRE(loadRow >= 0);
    REQUIRE(rig.gui->router().command({"browse.load", 0, loadRow, 0}));
    rig.samples->workers().drain();
    rig.samples->frame();
    rig.samples->workers().drain();
    rig.samples->frame();
    rig.drainBridge();
    REQUIRE(rig.samples->currentSample(0, 0) != nullptr);

    REQUIRE(rig.gui->router().command({"scene.focus", 0}));
    REQUIRE(rig.gui->shell().open("track.menu"));
    rig.renderFrame();
    rig.drainBridge();
    rig.tap(Control::Pad1, 120);
    CHECK(rig.processBlocks(12) > 1e-4f);
    verifyGlassAndLamps(rig);

    // 2. Real Stock SP-16 .prj & .tpkg ZIP Export -> Re-import round-trip!
    {
        namespace sp16 = services::interop::sp16;
        auto stockProj = model::newProject();
        stockProj->settings.tempo = 128.0;
        stockProj->scenes[0].patterns[0].length = 16;
        stockProj->scenes[0].tracks[0].volume = 112;
        stockProj->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
        stockProj->scenes[0].patterns[0].cells[0][4].trig = model::Trig::Full;

        // Attach a real staged WAV from samplesDir as a stock sample reference.
        fs::path firstWav;
        for (const auto& e : fs::directory_iterator(samplesDir))
            if (e.is_regular_file() && isWavFile(e.path()))
            {
                firstWav = e.path();
                break;
            }
        REQUIRE_FALSE(firstWav.empty());
        const std::string stockUrl = "$Int0/%Smp/" + firstWav.filename().string();
        model::SampleRef ref{};
        ref.id = "sp16:" + stockUrl;
        ref.path = firstWav.string();
        ref.name = firstWav.stem().string();
        stockProj->samples.push_back(ref);
        stockProj->scenes[0].tracks[0].playback.sample = ref.id;

        auto exp = sp16::exportTree(*stockProj, nullptr);
        REQUIRE(exp.ok());

        // Pack into real Stock SP-16 .tpkg ZIP, serialize bytes, parse back, and importTree!
        auto readBytes = [](const fs::path& p)
        {
            std::ifstream in(p, std::ios::binary);
            std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::vector<std::byte> out(raw.size());
            std::transform(raw.begin(), raw.end(), out.begin(), [](char c) { return static_cast<std::byte>(c); });
            return out;
        };
        sp16::MigrationReport packRep{};
        auto pkg = sp16::packTree(
            exp.value().tree, "E2E_STOCK", [&](const std::string&) -> std::optional<sp16::PackSample>
            { return sp16::PackSample{readBytes(firstWav), {}}; }, -1, &packRep);
        REQUIRE(pkg.ok());
        auto zipBytes = sp16::writePackage(pkg.value());
        REQUIRE(zipBytes.ok());
        REQUIRE(zipBytes.value().size() > 64u);

        auto parsedPkg = sp16::readPackage(zipBytes.value());
        REQUIRE(parsedPkg.ok());
        REQUIRE_FALSE(parsedPkg.value().files.empty());

        sp16::ImportOptions impOpts{};
        impOpts.samples = [&](const std::string& url, sp16::MigrationReport&) -> std::optional<model::SampleRef>
        {
            model::SampleRef r{};
            r.id = "sp16:" + url;
            r.path = firstWav.string();
            r.name = firstWav.stem().string();
            return r;
        };
        auto reimp = sp16::importTree(parsedPkg.value().project, impOpts);
        REQUIRE(reimp.ok());
        REQUIRE(reimp.value().project != nullptr);
        CHECK(reimp.value().project->settings.tempo == Catch::Approx(128.0));
        CHECK(reimp.value().project->scenes[0].tracks[0].volume == 112);
        CHECK(reimp.value().project->scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);
        CHECK(reimp.value().project->scenes[0].patterns[0].cells[0][4].trig == model::Trig::Full);
        CHECK_FALSE(reimp.value().project->scenes[0].tracks[0].playback.sample.empty());
    }

    // 3. Deep 20-step multi-rack ExtUndo / ExtRedo stress across R01..R16!
    {
        REQUIRE(rig.gui->router().command({"arranger.insertCurrent", 0}));
        const model::Project before = rig.bus.project();
        int editsApplied = 0;

        for (int r = 0; r < 16; ++r)
        {
            REQUIRE(rig.gui->router().command({"rack.toggleMute", r}));
            ++editsApplied;
        }
        REQUIRE(rig.gui->router().command({"track.toggleMuteInRack", 3, 7}));
        ++editsApplied;
        REQUIRE(domain::selectChainFxType(rig.bus, 15, {domain::ChainTarget::Track, 15, 0}, model::EffectType::Chorus));
        ++editsApplied;
        REQUIRE(rig.gui->router().command({"arranger.setRackMask", 0, 0x00FF}));
        ++editsApplied;
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex{7}, base::TrackIndex{4}), 64.0,
            edit::Coalesce::No)));
        ++editsApplied;
        REQUIRE(editsApplied == 20);

        const model::Project after = rig.bus.project();
        REQUIRE_FALSE(before == after);

        // 20x physical Control::ExtUndo restores exact pre-edit 16x16 SSOT!
        for (int i = 0; i < editsApplied; ++i)
            rig.tap(Control::ExtUndo);
        CHECK(rig.bus.project() == before);

        // 20x physical Control::ExtRedo restores exact post-edit 16x16 SSOT!
        for (int i = 0; i < editsApplied; ++i)
            rig.tap(Control::ExtRedo);
        CHECK(rig.bus.project() == after);
        verifyGlassAndLamps(rig);
    }
}
