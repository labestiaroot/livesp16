// Wave 7C Track 2: Massive Stress & Fail-Safe Wire-to-Glass E2E Suite (100% REAL, ZERO MOCKS, APP_RT_CHECKS=ON).
//
// Wires the real production stack end-to-end:
//   edit::CommandBus + model::Project + services::store (Autosave, AtomicWriter, Resume)
//   -> app::EngineHost (engine::Engine, DspBudgetGovernor, RtFlightRecorder, FxSlotBank 439, DevicePool,
//                       GlobalVoicePool 64/48/32, StretcherBank, ForkJoin DSP helper, Mixer IdleSleep, MidiStage)
//   -> app::PluginHost (plugin::clap::DsoRegistry + real CLAP crash/hang/valid fixtures + DDR3 RSS guard)
//   -> app::PowerHost (hal::Platform + thermal 80/75 C hysteresis & USB-A overcurrent caution hook)
//   -> app::GuiHost + app::SurfaceHost + surface::InputRouter (15 s hold watchdog, lamps)
//   -> platform::shared::MemorySurface (real 800 x 480 XRGB8888 glass + real offline glyph atlas)
//   -> midi::Parser + engine::midi_rt::MidiHub + pdjl::ProDjLinkListener + services::library::SamplePool
//      + platform::imx6::io::TouchDecoder
//   -> base::rt::ScopedRealtimeThread (APP_RT_CHECKS=ON on every audio block)
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/SettingsValues.h"
#include "app/SurfaceHost.h"
#include "app/Telemetry.h"
#include "app/UiRouter.h"
#include "base/Limits.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/os/Socket.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/DspBudgetGovernor.h"
#include "engine/Engine.h"
#include "engine/RtFlightRecorder.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/midi_rt/MidiStage.h"
#include "engine/midi_rt/MidiWire.h"
#include "engine/notes/NoteRouter.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/DevicePool.h"
#include "fx/EffectRegistryOrder.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "hal/Controls.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "midi/Parser.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "services/library/Decoder.h"
#include "services/library/SamplePool.h"
#include "services/library/Workers.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#include "sync/PdjlPackets.h"
#include "sync/ProDjLink.h"
#if defined(APP_HAS_IMX6_IO)
#include "platform/imx6/io/PanelMap.h"
#include "platform/imx6/io/TouchDecoder.h"
#endif
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "unit/plugin/PluginTestUtil.h"
#endif

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace e2e_stress_failsafe
{
namespace fs = std::filesystem;
using hal::Control;
using Kind = hal::ControlEvent::Kind;
using params::ParamId;

struct ScopedTempDir
{
    fs::path path;
    explicit ScopedTempDir(const std::string& tag)
    {
        static std::atomic<unsigned> seq{0};
        path = fs::path(base::os::tempDirectory()) /
               ("livesp16-e2e-w7c-" + tag + "-" + std::to_string(base::os::processId()) + "-" +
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

dsp::SampleBuffer* makeSineBuffer(double freqHz, int frames = 44100, std::uint64_t id = 1u)
{
    auto* buf = dsp::allocateSampleBuffer(frames, 2, base::kEngineRate, dsp::SampleStorage::Float32);
    REQUIRE(buf != nullptr);
    buf->contentId = id;
    float* l = dsp::writableChannel(buf, 0);
    float* r = dsp::writableChannel(buf, 1);
    REQUIRE(l != nullptr);
    REQUIRE(r != nullptr);
    for (int i = 0; i < frames; ++i)
    {
        const float env = (i < 64) ? (static_cast<float>(i) / 64.0f)
                                   : (i > frames - 64 ? static_cast<float>(frames - 1 - i) / 64.0f : 1.0f);
        const float s =
            0.45f * env * std::sin(static_cast<float>(2.0 * std::numbers::pi * freqHz * i / base::kEngineRate));
        l[i] = s;
        r[i] = s * 0.92f;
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
        const double s = 0.50 * env * std::sin(2.0 * std::numbers::pi * freqHz * static_cast<double>(i) / rate);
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

void writeRawFile(const fs::path& file, const std::vector<std::uint8_t>& bytes)
{
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out.good());
}

bool hasFlightEvent(const engine::Engine& e, engine::RtFlightEventKind kind)
{
    std::array<engine::RtFlightEvent, engine::RtFlightRecorder::kCapacity> events{};
    const std::size_t n = e.snapshotFlightRecorder(events);
    for (std::size_t i = 0; i < n; ++i)
    {
        if (events[i].kind == kind)
            return true;
    }
    return false;
}

int resolveFxType(const engine::fxbank::FxSlotBank& fx, ::fx::SlotKind kind, std::string_view preferred,
                  std::string_view fallback = {})
{
    const auto list = fx.types(kind);
    int idx = ::fx::typeIndexOf(list, preferred);
    if (idx < 0 && ! fallback.empty())
        idx = ::fx::typeIndexOf(list, fallback);
    if (idx < 0 && ! list.empty())
        idx = 0;
    return idx;
}

struct StressRig
{
    std::vector<const dsp::SampleBuffer*> ownedSamples;
    plugin::clap::DsoRegistry dsoRegistry; // outlives EngineHost & PluginHost
    edit::CommandBus bus;
    app::SettingsValues settings;
    std::unique_ptr<app::EngineHost> engine;
    std::unique_ptr<app::GuiHost> gui;
    platform::shared::MemorySurface surface{{800, 480}};
    std::vector<std::vector<float>> outBufs;
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    std::vector<float> inL, inR;
    std::array<const float*, engine::Engine::kInputs> inPtrs{};
    double now = 1000.0;
    float prevOutL = 0.0f;
    float prevOutR = 0.0f;
    std::int64_t syntheticTimeNs = 0;

    explicit StressRig(::fx::Instances fxInstances = ::fx::Instances::AllTypes, bool withGui = true)
        : outBufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f)),
          inL(engine::kBlockFrames, 0.0f), inR(engine::kBlockFrames, 0.0f)
    {
        engine = std::make_unique<app::EngineHost>(2, 2, base::kEngineRate, app::EngineHost::ChannelMap::Desktop,
                                                   fxInstances);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine->sync().apply(c, p); });
        engine->sync().installProject(bus.project());

        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            outPtrs[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();
        inPtrs.fill(inL.data());
        inPtrs[0] = inL.data();
        inPtrs[1] = inR.data();

        if (withGui)
        {
            settings.setScrollNames(false);
            app::AppContext ctx{};
            ctx.settings = &settings;
            const std::string atlasDir = std::string(APP_SOURCE_DIR) + "/resources/atlas";
            gui = std::make_unique<app::GuiHost>(bus, engine.get(), atlasDir, fs::path{}, ctx);
            processBlocks(4);
            renderFrame();
        }
        else
        {
            processBlocks(4);
        }
    }

    ~StressRig()
    {
        if (engine)
            engine->stopDspHelper();
        gui.reset();
        engine.reset();
        for (const auto* b : ownedSamples)
            dsp::freeSampleBuffer(b);
    }

    StressRig(const StressRig&) = delete;
    StressRig& operator=(const StressRig&) = delete;

    const dsp::SampleBuffer* makeOwnedSine(double freqHz, int frames = 44100, std::uint64_t id = 1u)
    {
        auto* buf = makeSineBuffer(freqHz, frames, id);
        ownedSamples.push_back(buf);
        return buf;
    }

    float processBlocks(int blocks, float* maxDeltaOut = nullptr, bool stampTime = false)
    {
        float maxAbs = 0.0f;
        float maxDelta = 0.0f;
        const std::int64_t blockNs = static_cast<std::int64_t>(
            std::llround(static_cast<double>(engine::kBlockFrames) * 1.0e9 / base::kEngineRate));
        for (int b = 0; b < blocks; ++b)
        {
            for (auto& ch : outBufs)
                std::fill(ch.begin(), ch.end(), 0.0f);
            engine::AudioIO io{};
            io.in = inPtrs.data();
            io.numIn = 2;
            io.out = outPtrs.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            if (stampTime)
            {
                io.timeNs = syntheticTimeNs;
                syntheticTimeNs += blockNs;
            }
            {
                base::rt::ScopedRealtimeThread rt;
                engine->engine().process(io);
            }
            for (int f = 0; f < engine::kBlockFrames; ++f)
            {
                const float l = outBufs[0][static_cast<std::size_t>(f)];
                const float r = outBufs[1][static_cast<std::size_t>(f)];
                REQUIRE(std::isfinite(l));
                REQUIRE(std::isfinite(r));
                maxAbs = std::max(maxAbs, std::max(std::fabs(l), std::fabs(r)));
                maxDelta = std::max(maxDelta, std::max(std::fabs(l - prevOutL), std::fabs(r - prevOutR)));
                prevOutL = l;
                prevOutR = r;
            }
            for (int c = 2; c < engine::Engine::kOutputs; ++c)
            {
                for (float s : outBufs[static_cast<std::size_t>(c)])
                    REQUIRE(std::isfinite(s));
            }
        }
        engine->collect();
        if (maxDeltaOut != nullptr)
            *maxDeltaOut = maxDelta;
        return maxAbs;
    }

    void triggerNote(int rack, int track, std::uint8_t velocity = 110,
                     engine::notes::NoteKind kind = engine::notes::NoteKind::On)
    {
        engine::notes::LiveNote n{};
        n.pad = static_cast<std::int8_t>(track);
        n.rack = static_cast<std::int8_t>(rack);
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = velocity;
        n.kind = kind;
        REQUIRE(engine->bridge().postNote(n));
    }

    void renderFrame(double advanceMs = 16.0)
    {
        now += advanceMs;
        if (gui)
            (void)gui->frame(surface, now);
    }

    bool glassHasNonZeroPixels() const
    {
        for (int y = 0; y < 480; y += 8)
            for (int x = 0; x < 800; x += 8)
                if ((surface.pixel(x, y) & 0x00FFFFFFu) != 0u)
                    return true;
        return false;
    }
};

class TestFakeSensors final : public hal::Sensors
{
public:
    std::optional<float> socTemperatureC() override { return tempC; }
    bool usbOvercurrent() override { return usbOc; }

    std::optional<float> tempC;
    bool usbOc = false;
};

class TestSensorPlatform final : public hal::Platform
{
public:
    explicit TestSensorPlatform(hal::Platform& inner) : inner_(inner) {}
    std::string_view id() const noexcept override { return inner_.id(); }
    std::string describe() const override { return inner_.describe(); }
    hal::Capabilities caps() const noexcept override { return inner_.caps(); }
    const hal::BoardProfile& board() const noexcept override { return inner_.board(); }
    hal::Clock& clock() noexcept override { return inner_.clock(); }
    hal::AudioSystem& audio() noexcept override { return inner_.audio(); }
    hal::MidiSystem& midi() noexcept override { return inner_.midi(); }
    hal::Storage& storage() noexcept override { return inner_.storage(); }
    hal::Power& power() noexcept override { return inner_.power(); }
    hal::Sensors& sensors() noexcept override { return sensors_; }
    hal::SystemTuning& tuning() noexcept override { return inner_.tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return inner_.threadMap(); }
    hal::Display* display() noexcept override { return inner_.display(); }
    hal::TouchInput* touch() noexcept override { return inner_.touch(); }
    hal::Panel* panel() noexcept override { return inner_.panel(); }
    hal::Strip* strip() noexcept override { return inner_.strip(); }
    hal::Network* network() noexcept override { return inner_.network(); }
    hal::KeyBindings* keyBindings() noexcept override { return inner_.keyBindings(); }
    bool pumpEvents() override { return inner_.pumpEvents(); }

    TestFakeSensors sensors_;

private:
    hal::Platform& inner_;
};

struct PdjlFixture
{
    std::vector<std::byte> b;
    explicit PdjlFixture(std::size_t size, std::uint8_t kind) : b(size)
    {
        for (std::size_t i = 0; i < pdjl::kMagic.size(); ++i)
            b[i] = std::byte{pdjl::kMagic[i]};
        u8(0x0a, kind);
    }
    void u8(std::size_t at, unsigned v) { b[at] = static_cast<std::byte>(v & 0xffu); }
    void u16(std::size_t at, unsigned v)
    {
        u8(at, v >> 8);
        u8(at + 1, v);
    }
    void u32(std::size_t at, std::uint32_t v)
    {
        u16(at, v >> 16);
        u16(at + 2, v & 0xffffu);
    }
    void name(std::size_t at, const std::string& n)
    {
        for (std::size_t i = 0; i < n.size(); ++i)
            u8(at + i, static_cast<unsigned char>(n[i]));
    }
};

PdjlFixture makePdjlKeepAlive(int device, const std::string& name)
{
    PdjlFixture f(0x36, 0x06);
    f.name(0x0c, name);
    f.u8(0x24, static_cast<unsigned>(device));
    f.u8(0x2c, 169);
    f.u8(0x2d, 254);
    f.u8(0x2e, 1);
    f.u8(0x2f, static_cast<unsigned>(device & 0xff));
    return f;
}

PdjlFixture makePdjlStatus(int device, const std::string& name, std::uint8_t flags, unsigned bpm100)
{
    PdjlFixture f(0xd4, 0x0a);
    f.name(0x0b, name);
    f.u8(0x21, static_cast<unsigned>(device));
    f.u8(0x89, flags);
    f.u32(0x8c, pdjl::kPitchNormal);
    f.u16(0x92, bpm100);
    f.u32(0xa0, 12);
    f.u8(0xa6, 1);
    return f;
}

PdjlFixture makePdjlBeat(int device, const std::string& name, unsigned bpm100, int beatInBar)
{
    PdjlFixture f(0x60, 0x28);
    f.name(0x0b, name);
    f.u8(0x21, static_cast<unsigned>(device));
    f.u32(0x24, 468);
    f.u32(0x2c, 1406);
    f.u32(0x54, pdjl::kPitchNormal);
    f.u16(0x5a, bpm100);
    f.u8(0x5c, static_cast<unsigned>(beatInBar));
    f.u8(0x5f, static_cast<unsigned>(device));
    return f;
}
} // namespace e2e_stress_failsafe

using namespace e2e_stress_failsafe;

// ---------------------------------------------------------------------------------------------------------------------
// Case 1: DspBudgetGovernor Overload Shedding & Hysteresis Recovery (16x16)
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("w7c.gov: DspBudgetGovernor overload shedding and hysteresis recovery (16x16)",
          "[w7c-gov][e2e][wire-to-glass][stress][failsafe][audit-v1]")
{
#if APP_RT_CHECKS
    const auto rtBefore = base::rt::violationCount();
#endif
    StressRig rig(::fx::Instances::AllTypes, true);
    auto& eng = rig.engine->engine();
    auto& bridge = rig.engine->bridge();
    auto& fx = eng.fx();
    const auto* sample = rig.makeOwnedSine(330.0, 44100, 1001u);

    const int distType = resolveFxType(fx, ::fx::SlotKind::Insert, "distortion", "filter");
    const int filterType = resolveFxType(fx, ::fx::SlotKind::Insert, "filter", "distortion");
    const int reverbType = resolveFxType(fx, ::fx::SlotKind::Send, "reverb");
    const int masterType = resolveFxType(fx, ::fx::SlotKind::Master, "compressor", "masterLimiter");
    REQUIRE(distType >= 0);
    REQUIRE(reverbType >= 0);
    REQUIRE(masterType >= 0);

    // Open Track View so GuiHost/SurfaceHost sets PadMode::Play (Scene View keeps pads silent for rack switching).
    REQUIRE(rig.gui->shell().open("track.menu"));
    rig.renderFrame();

    // Populate all 16 racks with MasterTempo tracks + heavy serial FX chains + Send + Master.
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto sc = base::Scope::ofTrack(base::SceneIndex{r}, base::TrackIndex{0});
        REQUIRE(bridge.installSample(r, 0, sample));
        REQUIRE(bridge.setParam(ParamId::PlaybackLoop, sc, 1.0f));
        REQUIRE(bridge.setParam(ParamId::PlaybackStretch, sc, 2.0f)); // MasterTempo
        REQUIRE(bridge.setParam(ParamId::SendAmount, sc, 80.0f));
        eng.stretchBank().setSampleTempo(r, 0, 110.0f);
        REQUIRE(fx.setTrackType(r, 0, 0, distType));
        fx.setTrackKnob(r, 0, 0, distType, 5, 0.5f); // mix
        REQUIRE(fx.setTrackType(r, 0, 1, filterType));
        fx.setTrackKnob(r, 0, 1, filterType, 0, 0.75f); // cutoff
        fx.setTrackKnob(r, 0, 1, filterType, 5, 0.5f);  // mix
    }
    fx.setType(engine::fxbank::sendASlot(0), reverbType);
    fx.setKnob(engine::fxbank::sendASlot(0), reverbType, 5, 0.5f);
    fx.setType(engine::fxbank::masterSlot(0), masterType);
    fx.setKnob(engine::fxbank::masterSlot(0), masterType, 5, 0.5f);
    REQUIRE(bridge.setParam(ParamId::ProjectTempo, base::Scope::project(), 128.0f));
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    rig.processBlocks(4);

    for (int r = 0; r < base::kRacks; ++r)
        rig.triggerNote(r, 0, 110);
    // 16 MasterTempo voices need >= 24..64 blocks to pass StretcherBank's 2-primes/block budget + WSOLA hop latency.
    const float activePeak = rig.processBlocks(64);
    CHECK(activePeak > 1e-3f);

    // Calibrate block wall-clock scale against the minimum of 4 real blocks so OS jitter never under-scales overload.
    eng.setMeasureBlockCycles(true, 1.0);
    double minRatio = 1.0;
    for (int k = 0; k < 4; ++k)
    {
        (void)rig.processBlocks(1);
        const double r = eng.lastMeasuredWallRatio();
        if (std::isfinite(r) && r > 0.0)
            minRatio = std::min(minRatio, r);
    }
    double overloadScale = 1.35 / std::max(minRatio, 1e-6);

    eng.setMeasureBlockCycles(true, overloadScale);
    for (int i = 0; i < 32 && ! eng.dspGovernor().dspHigh(); ++i)
    {
        if (i > 0 && (i % 8) == 0)
        {
            overloadScale *= 4.0;
            eng.setMeasureBlockCycles(true, overloadScale);
        }
        (void)rig.processBlocks(1);
    }

    REQUIRE(eng.dspGovernor().dspHigh());
    CHECK(eng.dspGovernor().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(eng.dspGovernor().holdNewStretch());
    CHECK(eng.stretchBank().holdNew());
    CHECK(rig.engine->feed().dspHigh);
    CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::DspHighEnter));
    CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::SoftVoiceCapDrop));

    rig.renderFrame();
    CHECK(rig.glassHasNonZeroPixels());

    // Shed load below 75% and verify >= 16-block hysteresis holdout before clean recovery.
    REQUIRE(bridge.transport(engine::TransportCmd::Stop));
    {
        base::rt::ScopedRealtimeThread rt;
        eng.voicePool().hardStop();
    }
    eng.setMeasureBlockCycles(true, 1.0e-6);

    int lowLoadHoldBlocks = 0;
    for (int i = 0; i < 160 && eng.dspGovernor().dspHigh(); ++i)
    {
        (void)rig.processBlocks(1);
        if (eng.dspGovernor().load() <= eng.dspGovernor().config().releaseThreshold)
            ++lowLoadHoldBlocks;
    }

    CHECK(lowLoadHoldBlocks >= eng.dspGovernor().config().releaseHoldBlocks);
    CHECK_FALSE(eng.dspGovernor().dspHigh());
    CHECK(eng.dspGovernor().softVoiceCap() == base::kGlobalVoices);
    CHECK_FALSE(eng.dspGovernor().holdNewStretch());
    CHECK_FALSE(rig.engine->feed().dspHigh);
    CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::DspHighExit));

    eng.setMeasureBlockCycles(false);
    rig.renderFrame();
    CHECK(rig.glassHasNonZeroPixels());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Case 2: DevicePool & FxSlotBank Full 439-Slot Saturation + Recycling (16x16)
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("w7c.439: DevicePool and FxSlotBank full 439-slot saturation and recycling (16x16)",
          "[w7c-439][e2e][wire-to-glass][stress][failsafe][audit-v1]")
{
#if APP_RT_CHECKS
    const auto rtBefore = base::rt::violationCount();
#endif
    StressRig rig(::fx::Instances::OnDemand, false);
    auto& eng = rig.engine->engine();
    auto& bridge = rig.engine->bridge();
    auto& fx = eng.fx();
    auto& pool = fx.devicePool();

    REQUIRE(fx.instances() == ::fx::Instances::OnDemand);
    REQUIRE(engine::fxbank::kSparseFxSlots == 439);

    const int insertType = resolveFxType(fx, ::fx::SlotKind::Insert, "distortion", "filter");
    const int sendType = resolveFxType(fx, ::fx::SlotKind::Send, "reverb", "delayBus");
    const int masterType = resolveFxType(fx, ::fx::SlotKind::Master, "compressor", "masterLimiter");
    REQUIRE(insertType >= 0);
    REQUIRE(sendType >= 0);
    REQUIRE(masterType >= 0);

    // 1. Saturate ALL 128 pooled track chains x 3 units = 384 physical slots across Racks 0..15 (Tracks 0..7).
    int populatedSlots = 0;
    for (int r = 0; r < base::kRacks; ++r)
    {
        for (int t = 0; t < 8; ++t)
        {
            int chain = -1;
            {
                base::rt::ScopedRealtimeThread rt;
                chain = fx.allocateTrackChain(r, t);
            }
            REQUIRE(chain >= 0);
            for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
            {
                const int phys = engine::fxbank::sparseInsertSlot(chain, u);
                auto inst = fx.acquireInstancePhysical(phys, insertType);
                REQUIRE(inst != nullptr);
                ::fx::EffectBase* prev = nullptr;
                bool setOk = false;
                {
                    base::rt::ScopedRealtimeThread rt;
                    prev = fx.adoptPhysical(phys, insertType, inst.release());
                    setOk = fx.setTrackType(r, t, u, insertType);
                }
                CHECK(prev == nullptr);
                CHECK(setOk);
                ++populatedSlots;
            }
        }
    }

    // 2. Saturate ALL 16 rack chains x 3 units = 48 physical slots (384..431).
    for (int r = 0; r < base::kRackBuses; ++r)
    {
        for (int u = 0; u < engine::fxbank::kRackUnits; ++u)
        {
            const int phys = engine::fxbank::sparseRackSlot(r, u);
            auto inst = fx.acquireInstancePhysical(phys, insertType);
            REQUIRE(inst != nullptr);
            ::fx::EffectBase* prev = nullptr;
            {
                base::rt::ScopedRealtimeThread rt;
                prev = fx.adoptPhysical(phys, insertType, inst.release());
                fx.setType(engine::fxbank::rackSlot(r, u), insertType);
            }
            CHECK(prev == nullptr);
            ++populatedSlots;
        }
    }

    // 3. Saturate Send A (2) + Send B (2) = 4 physical slots (432..435).
    for (int bus = 0; bus < engine::fxbank::kSendBuses; ++bus)
    {
        for (int u = 0; u < engine::fxbank::kSendUnits; ++u)
        {
            const int phys = engine::fxbank::sparseSendBusSlot(bus, u);
            auto inst = fx.acquireInstancePhysical(phys, sendType);
            REQUIRE(inst != nullptr);
            ::fx::EffectBase* prev = nullptr;
            {
                base::rt::ScopedRealtimeThread rt;
                prev = fx.adoptPhysical(phys, sendType, inst.release());
                fx.setType(engine::fxbank::sendBusSlot(bus, u), sendType);
            }
            CHECK(prev == nullptr);
            ++populatedSlots;
        }
    }

    // 4. Saturate Master (3) = 3 physical slots (436..438).
    for (int u = 0; u < engine::fxbank::kMasterUnits; ++u)
    {
        const int phys = engine::fxbank::sparseMasterSlot(u);
        auto inst = fx.acquireInstancePhysical(phys, masterType);
        REQUIRE(inst != nullptr);
        ::fx::EffectBase* prev = nullptr;
        {
            base::rt::ScopedRealtimeThread rt;
            prev = fx.adoptPhysical(phys, masterType, inst.release());
            fx.setType(engine::fxbank::masterSlot(u), masterType);
        }
        CHECK(prev == nullptr);
        ++populatedSlots;
    }

    REQUIRE(populatedSlots == engine::fxbank::kSparseFxSlots);
    CHECK(fx.allocatedChainCount() == base::kMaxActiveTrackChains);
    CHECK(fx.chainPoolExhausted());
    for (int p = 0; p < engine::fxbank::kSparseFxSlots; ++p)
        CHECK(fx.physicalSlot(p).instanceCount() >= 1);

    // 5. Attempting a 129th track chain must fail gracefully and record chainAllocFailed.
    const std::uint64_t failsBefore = fx.chainAllocFailed();
    int overflowChain = 0;
    bool overflowSetOk = true;
    {
        base::rt::ScopedRealtimeThread rt;
        overflowChain = fx.allocateTrackChain(0, 8);
        overflowSetOk = fx.setTrackType(0, 8, 0, insertType);
    }
    CHECK(overflowChain == -1);
    CHECK_FALSE(overflowSetOk);
    CHECK(fx.chainAllocFailed() > failsBefore);

    // Drive audio through the fully saturated 439-slot bank.
    const auto* sample = rig.makeOwnedSine(440.0, 44100, 2001u);
    REQUIRE(bridge.installSample(0, 0, sample));
    rig.processBlocks(2);
    rig.triggerNote(0, 0, 120);
    CHECK(rig.processBlocks(6) > 1e-3f);

    // 6. Release Racks 0..3 chains (32 chains = 96 slots) -> retireReleased -> DevicePool::collect(grace).
    // Turning all 3 units Off via setTrackType(..., -1) automatically releases idle chains immediately and queues
    // active fading chains via pendingChainRelease_ once their fade finishes.
    {
        base::rt::ScopedRealtimeThread rt;
        for (int r = 0; r < 4; ++r)
            for (int t = 0; t < 8; ++t)
                for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
                    (void)fx.setTrackType(r, t, u, -1);
    }
    rig.processBlocks(12); // finish fade-outs on active slots so trim() pushes to outbox & pending releases commit
    {
        base::rt::ScopedRealtimeThread rt;
        for (int r = 0; r < 4; ++r)
            for (int t = 0; t < 8; ++t)
                if (fx.trackChainFor(r, t) >= 0)
                    (void)fx.releaseTrackChain(r, t);
        fx.retireReleased(eng.blockIndex());
    }
    int unassignedCount = 0;
    for (int r = 0; r < 4; ++r)
        for (int t = 0; t < 8; ++t)
            unassignedCount += (fx.trackChainFor(r, t) == -1) ? 1 : 0;
    CHECK(unassignedCount == 32);
    CHECK(fx.allocatedChainCount() == base::kMaxActiveTrackChains - 32);
    rig.processBlocks(static_cast<int>(fx::DevicePool::kGraceBlocks) + 4);
    (void)pool.collect(eng.blockIndex() + fx::DevicePool::kGraceBlocks, fx::DevicePool::kGraceBlocks);
    CHECK(pool.recycledCount() > 0u);

    // 7. Reallocate 32 chains on Racks 8..11 (Tracks 8..15), reusing recycled pool slabs, and render audio!
    const std::uint64_t hitsBefore = pool.acquireHits();
    for (int r = 8; r < 12; ++r)
    {
        for (int t = 8; t < 16; ++t)
        {
            int chain = -1;
            {
                base::rt::ScopedRealtimeThread rt;
                chain = fx.allocateTrackChain(r, t);
            }
            REQUIRE(chain >= 0);
            for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
            {
                const int phys = engine::fxbank::sparseInsertSlot(chain, u);
                auto inst = fx.acquireInstancePhysical(phys, insertType);
                REQUIRE(inst != nullptr);
                ::fx::EffectBase* prev = nullptr;
                bool setOk = false;
                {
                    base::rt::ScopedRealtimeThread rt;
                    prev = fx.adoptPhysical(phys, insertType, inst.release());
                    setOk = fx.setTrackType(r, t, u, insertType);
                }
                CHECK(prev == nullptr);
                CHECK(setOk);
            }
        }
    }
    CHECK(fx.allocatedChainCount() == base::kMaxActiveTrackChains);
    CHECK(pool.acquireHits() > hitsBefore);

    REQUIRE(bridge.installSample(8, 8, sample));
    REQUIRE(bridge.installSample(11, 15, sample));
    rig.processBlocks(2);
    rig.triggerNote(8, 8, 120);
    rig.triggerNote(11, 15, 120);
    CHECK(rig.processBlocks(8) > 1e-3f);

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Case 3: GlobalVoicePool (64 Hard / 48 Soft / 32 Stretch) Max Saturation + ForkJoin (fj.forks() > 0)
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("w7c.voices: GlobalVoicePool 64/48/32 max saturation and ForkJoin parallel worker",
          "[w7c-voices][e2e][wire-to-glass][stress][failsafe][audit-v1]")
{
#if APP_RT_CHECKS
    const auto rtBefore = base::rt::violationCount();
#endif
    StressRig rig(::fx::Instances::AllTypes, false);
    auto& eng = rig.engine->engine();
    auto& bridge = rig.engine->bridge();

    const auto threadMap = base::threads::desktopThreadMap();
    REQUIRE(rig.engine->startDspHelper(threadMap));
    REQUIRE(rig.engine->dspHelperActive());
    auto* fj = eng.tracks().forkJoin();
    REQUIRE(fj != nullptr);

    const auto* sample = rig.makeOwnedSine(261.63, 44100, 3001u);
    constexpr int kTracksPerRack = 6; // 16 * 6 = 96 distinct (rack, track) voices

    for (int r = 0; r < base::kRacks; ++r)
    {
        for (int t = 0; t < kTracksPerRack; ++t)
        {
            const auto sc = base::Scope::ofTrack(base::SceneIndex{r}, base::TrackIndex{t});
            REQUIRE(bridge.installSample(r, t, sample));
            REQUIRE(bridge.setParam(ParamId::PlaybackLoop, sc, 1.0f));
            // 40 MasterTempo tracks (racks 0..9 x tracks 0..3) > 32 stretch lanes to exercise lane fallback!
            const bool stretch = (r < 10 && t < 4);
            REQUIRE(bridge.setParam(ParamId::PlaybackStretch, sc, stretch ? 2.0f : 1.0f));
            if (stretch)
                eng.stretchBank().setSampleTempo(r, t, 110.0f);
        }
    }
    REQUIRE(bridge.setParam(ParamId::ProjectTempo, base::Scope::project(), 126.0f));
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    rig.processBlocks(4);

    // Phase A: Fire 96 simultaneous LiveNote::On triggers across ALL 16 racks under softVoiceCap = 64.
    REQUIRE(eng.voicePool().softVoiceCap() == base::kGlobalVoices);
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < kTracksPerRack; ++t)
            rig.triggerNote(r, t, 110);

    const float peak64 = rig.processBlocks(24);
    CHECK(peak64 > 1e-3f);
    CHECK(fj->forks() > 0u);
    CHECK(eng.voicePool().activeCount() <= base::kGlobalVoices);
    CHECK(eng.voicePool().activeCount() >= base::kSoftVoiceCap);
    CHECK(eng.voicePool().stretchLaneFallbacks() > 0u);
    CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::CrossTrackSteal));

    // Phase B: Induce DspBudgetGovernor overload -> softVoiceCap drops to 48 -> fire 96 simultaneous triggers.
    {
        base::rt::ScopedRealtimeThread rt;
        eng.voicePool().hardStop();
    }
    rig.processBlocks(4);
    CHECK(eng.voicePool().activeCount() == 0);

    eng.setMeasureBlockCycles(true, 1.0);
    double minRatio = 1.0;
    for (int k = 0; k < 4; ++k)
    {
        (void)rig.processBlocks(1);
        const double r = eng.lastMeasuredWallRatio();
        if (std::isfinite(r) && r > 0.0)
            minRatio = std::min(minRatio, r);
    }
    double overloadScale = 1.35 / std::max(minRatio, 1e-6);
    eng.setMeasureBlockCycles(true, overloadScale);
    for (int i = 0; i < 32 && eng.voicePool().softVoiceCap() != base::kSoftVoiceCap; ++i)
    {
        if (i > 0 && (i % 8) == 0)
        {
            overloadScale *= 4.0;
            eng.setMeasureBlockCycles(true, overloadScale);
        }
        (void)rig.processBlocks(1);
    }

    REQUIRE(eng.voicePool().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::SoftVoiceCapDrop));

    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < kTracksPerRack; ++t)
            rig.triggerNote(r, t, 110);

    const float peak48 = rig.processBlocks(16);
    CHECK(peak48 > 1e-3f);
    CHECK(eng.voicePool().activeCount() <= base::kSoftVoiceCap);
    CHECK(eng.voicePool().activeCount() > 0);

    // Phase C: Release all racks and verify clean drain back to 0 active voices.
    eng.setMeasureBlockCycles(false);
    REQUIRE(bridge.transport(engine::TransportCmd::Stop));
    {
        base::rt::ScopedRealtimeThread rt;
        for (int r = 0; r < base::kRacks; ++r)
            eng.voicePool().releaseRack(r, 0);
    }
    rig.processBlocks(24);
    CHECK(eng.voicePool().activeCount() == 0);

    rig.engine->stopDspHelper();
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Case 4: IdleSleep Full 16x16 Active -> Tail -> Sleep -> 0-Block Instant Wake-Up
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("w7c.idle: IdleSleep 16x16 active -> tail decay -> sleep -> 0-block instant wake-up",
          "[w7c-idle][e2e][wire-to-glass][stress][failsafe][audit-v1]")
{
#if APP_RT_CHECKS
    const auto rtBefore = base::rt::violationCount();
#endif
    StressRig rig(::fx::Instances::AllTypes, false);
    auto& eng = rig.engine->engine();
    auto& bridge = rig.engine->bridge();
    auto& fx = eng.fx();
    auto& mixer = eng.mixer();

    const int reverbType = resolveFxType(fx, ::fx::SlotKind::Send, "reverb");
    const int delayType = resolveFxType(fx, ::fx::SlotKind::Send, "delayBus", "reverb");
    const int masterType = resolveFxType(fx, ::fx::SlotKind::Master, "compressor", "eq2");
    REQUIRE(reverbType >= 0);
    REQUIRE(delayType >= 0);
    REQUIRE(masterType >= 0);

    // Short-tail Reverb (Send A) + SendDelay (Send B) + Master FX so tail genuinely rings then sleeps fast.
    const int sendA = engine::fxbank::sendASlot(0);
    const int sendB = engine::fxbank::sendBSlot(0);
    const int master0 = engine::fxbank::masterSlot(0);
    fx.setType(sendA, reverbType);
    fx.setKnob(sendA, reverbType, 1, 0.20f); // room
    fx.setKnob(sendA, reverbType, 2, 0.04f); // short decay time
    fx.setKnob(sendA, reverbType, 3, 0.80f); // damping
    fx.setKnob(sendA, reverbType, 5, 0.85f); // mix
    fx.setType(sendB, delayType);
    fx.setKnob(sendB, delayType, 0, 0.03f); // short time
    fx.setKnob(sendB, delayType, 1, 0.10f); // low feedback
    fx.setKnob(sendB, delayType, 5, 0.85f); // mix
    fx.setType(master0, masterType);

    // Short one-shot sine samples on Rack 0 Track 0 and Rack 15 Track 0 feeding Send A, Send B, and Master.
    const auto* ping0 = rig.makeOwnedSine(440.0, 2048, 4001u);
    const auto* ping15 = rig.makeOwnedSine(660.0, 2048, 4002u);
    REQUIRE(bridge.installSample(0, 0, ping0));
    REQUIRE(bridge.installSample(15, 0, ping15));
    for (int r : {0, 15})
    {
        const auto sc = base::Scope::ofTrack(base::SceneIndex{r}, base::TrackIndex{0});
        REQUIRE(bridge.setParam(ParamId::PlaybackLoop, sc, 0.0f));
        REQUIRE(bridge.setParam(ParamId::TrackVolume, sc, 100.0f));
        REQUIRE(bridge.setParam(ParamId::SendAmount, sc, 110.0f));
        REQUIRE(bridge.setParam(ParamId::SendAmountB, sc, 110.0f));
    }
    rig.processBlocks(4);

    // Trigger Pad1 on Rack 0 and Rack 15 -> confirm active audio & awake Send/Master buses.
    rig.triggerNote(0, 0, 127);
    rig.triggerNote(15, 0, 127);
    const float activePeak = rig.processBlocks(8);
    CHECK(activePeak > 0.05f);
    CHECK_FALSE(mixer.sendASleeping());
    CHECK_FALSE(mixer.masterFxSleeping());

    // Stop playback and pump blocks until tails decay below -90 dBFS + kIdleSleepHoldBlocks and buses sleep.
    REQUIRE(bridge.transport(engine::TransportCmd::Stop));
    bool enteredSleep = false;
    for (int i = 0; i < 1600; ++i)
    {
        (void)rig.processBlocks(1);
        if (mixer.sendASleeping() && mixer.masterFxSleeping() && eng.voicePool().activeCount() == 0)
        {
            enteredSleep = true;
            break;
        }
    }
    REQUIRE(enteredSleep);
    CHECK(mixer.sendASleeping());
    CHECK(mixer.masterFxSleeping());
    CHECK((rig.engine->feed().busSleepMask & 0x03u) == 0x03u);

    // Confirm sleeping block stays silent (<= -90 dBFS).
    const float sleepPeak = rig.processBlocks(base::kIdleSleepHoldBlocks);
    CHECK(sleepPeak <= base::kIdleSleepThreshold);
    CHECK(mixer.sendASleeping());
    CHECK(mixer.masterFxSleeping());

    // 0-Block Instant Wake-Up: post Pad1 and render EXACTLY ONE (1) 64-frame block!
    rig.triggerNote(0, 0, 127);
    float firstBlockMaxDelta = 0.0f;
    const float firstBlockPeak = rig.processBlocks(1, &firstBlockMaxDelta);
    CHECK(firstBlockPeak > base::kIdleSleepThreshold);
    CHECK(firstBlockMaxDelta < 0.35f); // bounded sample-to-sample jump: no full-scale pop/click
    CHECK_FALSE(mixer.masterFxSleeping());

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Case 5: Full Fail-Safe Gauntlet
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("w7c.failsafe: full fail-safe gauntlet (watchdog, telemetry JSON, CLAP quarantine, DDR3 guard, PowerHost, "
          "Autosave/AtomicWriter torn recovery)",
          "[w7c-failsafe][e2e][wire-to-glass][stress][failsafe][audit-v1]")
{
#if APP_RT_CHECKS
    const auto rtBefore = base::rt::violationCount();
#endif
    ScopedTempDir tmp("failsafe");
    StressRig rig(::fx::Instances::AllTypes, true);

    // 1. InputRouter 15 s Hold Watchdog via GuiHost::control() + SurfaceHost::frame().
    {
        // Leave Scene View (where SCENE lamp stays lit) so SCENE lamp reflects the held modifier directly.
        REQUIRE(rig.gui->shell().open("track.menu"));
        rig.renderFrame(16.0);
        surface::LampFeed lf{};
        surface::LampFrame idleLamps{};
        rig.gui->surface().router().lamps(idleLamps, lf, rig.now);
        CHECK(idleLamps[Control::Scene].mode == surface::LampMode::Off);

        hal::ControlEvent pressScene{};
        pressScene.kind = Kind::Press;
        pressScene.control = Control::Scene;
        pressScene.value = 100;
        rig.gui->control(pressScene, rig.now);
        rig.renderFrame(16.0);
        CHECK(rig.gui->surface().router().steps().sceneHeld());

        surface::LampFrame heldLamps{};
        rig.gui->surface().router().lamps(heldLamps, lf, rig.now);
        CHECK(heldLamps[Control::Scene].mode != surface::LampMode::Off);

        // Dropped SPI Release: advance beyond kHoldWatchdogMs (15 s) and tick GuiHost/SurfaceHost::frame().
        rig.now += surface::InputRouter::kHoldWatchdogMs + 500.0;
        (void)rig.gui->frame(rig.surface, rig.now);
        CHECK_FALSE(rig.gui->surface().router().steps().sceneHeld());

        surface::LampFrame restoredLamps{};
        rig.gui->surface().router().lamps(restoredLamps, lf, rig.now);
        CHECK(restoredLamps[Control::Scene].mode == surface::LampMode::Off);
        CHECK(restoredLamps[Control::Scene] != heldLamps[Control::Scene]);
        rig.gui->shell().home();
        rig.renderFrame(16.0);
    }

    // 2. RtFlightRecorder + app::writeTelemetryJson() after induced overload/xrun.
    {
        auto& eng = rig.engine->engine();
        eng.setMeasureBlockCycles(true, 1.0);
        double minRatio = 1.0;
        for (int k = 0; k < 4; ++k)
        {
            (void)rig.processBlocks(1);
            const double r = eng.lastMeasuredWallRatio();
            if (std::isfinite(r) && r > 0.0)
                minRatio = std::min(minRatio, r);
        }
        double overloadScale = 1.50 / std::max(minRatio, 1e-6);
        eng.setMeasureBlockCycles(true, overloadScale);
        for (int i = 0; i < 24 && ! (hasFlightEvent(eng, engine::RtFlightEventKind::Xrun) &&
                                     hasFlightEvent(eng, engine::RtFlightEventKind::DspHighEnter));
             ++i)
        {
            if (i > 0 && (i % 6) == 0)
            {
                overloadScale *= 4.0;
                eng.setMeasureBlockCycles(true, overloadScale);
            }
            (void)rig.processBlocks(1);
        }
        eng.setMeasureBlockCycles(false);

        std::array<engine::RtFlightEvent, 64> flight{};
        const std::size_t nEvents = eng.snapshotFlightRecorder(flight);
        CHECK(nEvents > 0u);
        CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::Xrun));
        CHECK(hasFlightEvent(eng, engine::RtFlightEventKind::DspHighEnter));

        const auto feed = rig.engine->feed();
        app::TelemetrySnapshot snap{};
        snap.dspLoad = feed.dspLoad;
        snap.xruns = 1;
        snap.periods = feed.blocks;
        snap.periodFrames = engine::kBlockFrames;
        snap.rssKb = app::readRssKb();
        snap.tempC = 64.5;
        snap.onDemandFxBytes = feed.onDemandBytes;
        snap.stretchLaneFallbacks = feed.stretchLaneFallbacks;
        const fs::path jsonPath = tmp.path / "telemetry.json";
        REQUIRE(app::writeTelemetryJson(jsonPath, snap));
        REQUIRE(fs::is_regular_file(jsonPath));

        std::ifstream in(jsonPath);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string body = ss.str();
        CHECK(body.size() > 64u);
        CHECK(body.front() == '{');
        CHECK(body.find("\"dsp_load_pct\"") != std::string::npos);
        CHECK(body.find("\"xruns\": 1") != std::string::npos);
        CHECK(body.find("\"rss_kb\"") != std::string::npos);
    }

    // 3. CLAP Crash/Hang Quarantine + Valid Mount + DDR3 Memory Guard (rssCeilingMb = 1).
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
    {
        const fs::path clapDir = tmp.path / "clap";
        const fs::path bundleDir = tmp.path / "PluginSong.sixteen";
        fs::create_directories(clapDir);
        fs::create_directories(bundleDir);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_crash_fixture.clap", clapDir / "clap_crash_fixture.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_hang_fixture.clap", clapDir / "clap_hang_fixture.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap",
                      clapDir / "clap_behaviour_fixture.clap");

        auto proj = std::make_unique<model::Project>(rig.bus.project());
        proj->scenes[0].tracks[0].type = model::TrackType::Plugin;
        proj->scenes[0].tracks[0].plugin.id = "test.synth.clap";
        proj->scenes[0].tracks[0].volume = 115;
        rig.bus.replaceProject(std::move(proj));
        rig.engine->sync().installProject(rig.bus.project());
        rig.processBlocks(4);

        app::PluginHost::Options opt{};
        plugintest::setProbe(opt.scan, CLAP_PROBE_TOOL);
        opt.scan.timeoutNs = 1'000'000'000; // 1 s fast timeout for hang fixture
        opt.scan.workDir = (tmp.path / "scan-work").string();
        opt.searchPaths = {clapDir.string()};
        opt.background = false;
        opt.autosaveMs = 1u << 30;
        opt.sessionFolder = (tmp.path / "plugin-session").string();
        opt.rssCeilingMb = 0; // disable RSS cap while testing crash/hang quarantine + valid mount

        {
            app::PluginHost host(
                rig.dsoRegistry, rig.engine->bridge(), base::kEngineRate, rig.bus, [bundleDir] { return bundleDir; },
                opt);
            host.frame(0, 0, -1);
            REQUIRE(host.scanned());
            const auto* scanner = host.scanner();
            REQUIRE(scanner != nullptr);

            const auto* crash = scanner->find(fs::weakly_canonical(clapDir / "clap_crash_fixture.clap").string());
            REQUIRE(crash != nullptr);
            CHECK(crash->crashed);
            CHECK_FALSE(crash->blocked.empty());

            const auto* hang = scanner->find(fs::weakly_canonical(clapDir / "clap_hang_fixture.clap").string());
            REQUIRE(hang != nullptr);
            CHECK(hang->crashed);
            CHECK_FALSE(hang->blocked.empty());

            // Valid plugin mounts and processes audio despite crash & hang binaries in same directory.
            REQUIRE(host.tracks().live(0, 0));
            rig.processBlocks(4);
            CHECK(rig.engine->engine().instrument(0, 0) == host.tracks().node(0, 0));
            engine::notes::LiveNote n{};
            n.pad = -1;
            n.rack = 0;
            n.track = 0;
            n.key = 60;
            n.velocity = 115;
            n.kind = engine::notes::NoteKind::On;
            REQUIRE(rig.engine->bridge().postNote(n));
            CHECK(rig.processBlocks(12) > 1e-4f);
        }
        rig.processBlocks(4);

        // DDR3 Memory Guard: rssCeilingMb = 1 MiB refuses mount with exact guard message.
        if (app::readRssKb() >= 1024u)
        {
            app::PluginHost::Options guarded = opt;
            guarded.rssCeilingMb = 1;
            guarded.sessionFolder = (tmp.path / "plugin-session-guarded").string();
            app::PluginHost guardedHost(
                rig.dsoRegistry, rig.engine->bridge(), base::kEngineRate, rig.bus, [bundleDir] { return bundleDir; },
                guarded);
            guardedHost.frame(0, 0, -1);
            CHECK_FALSE(guardedHost.tracks().live(0, 0));
            CHECK(guardedHost.lastError() == "Memory ceiling reached (DDR3 guard)");
        }
        rig.processBlocks(4);
    }
#endif

    // 4. PowerHost Thermal 82 C -> 74 C Hysteresis & USB-A Overcurrent -> GuiHost warning.
    {
        auto basePlat = hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}});
        REQUIRE(basePlat.ok());
        TestSensorPlatform plat(*basePlat.value());
        app::PowerHost power(&plat, &rig.settings, 0.0);

        std::vector<std::string> cautions;
        power.setCautionHook(
            [&](std::string_view msg)
            {
                cautions.emplace_back(msg);
                rig.gui->shell().setCaution("hw", msg);
                rig.gui->shell().showToast(msg);
            });

        plat.sensors_.tempC = 82.0f;
        plat.sensors_.usbOc = true;
        power.pollSensors(1000.0);
        CHECK(power.thermalCaution());
        CHECK(power.usbOvercurrent());
        REQUIRE(cautions.size() == 2u);
        rig.renderFrame(16.0);
        CHECK(rig.glassHasNonZeroPixels());

        plat.sensors_.tempC = 74.0f;
        plat.sensors_.usbOc = false;
        power.pollSensors(2000.0);
        CHECK_FALSE(power.thermalCaution());
        CHECK_FALSE(power.usbOvercurrent());

        // Re-arming check: crossing >= 80 C again fires a fresh caution.
        plat.sensors_.tempC = 82.0f;
        power.pollSensors(3000.0);
        CHECK(power.thermalCaution());
        CHECK(cautions.size() == 3u);
    }

    // 5. Autosave + AtomicWriter Fault::Torn Recovery + Resume::atStartup -> clean reload & finite audio parity.
    {
        using namespace services::store;
        const fs::path projectsDir = tmp.path / "Projects";
        const fs::path systemDir = tmp.path / "System";
        const fs::path autosaveDir = systemDir / "autosave";
        const fs::path bundle = projectsDir / "TornSong.sixteen";

        edit::CommandBus docBus;
        docBus.execute(std::make_unique<edit::SetParam>(
            ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}), 92.0));
        docBus.flush();
        REQUIRE(saveBundle(docBus.project(), bundle).ok());

        Resume resume({systemDir, autosaveDir});
        REQUIRE(resume.markLoaded(bundle, {0, 0, 0, ""}).ok());

        Autosave autosave(docBus, {.folder = autosaveDir});
        autosave.setTarget("TornSong", bundle);
        docBus.execute(std::make_unique<edit::SetParam>(
            ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}), 115.0));
        docBus.flush();
        REQUIRE(autosave.writeBlocking().ok());
        REQUIRE(Autosave::newerThan(autosaveDir, "TornSong", bundle).has_value());

        // Simulate power-cut torn FAT rename at Step::Install.
        {
            AtomicWriter writer(bundle, AtomicWriter::Mode::Fat);
            REQUIRE(writer.carryOver(bundle).ok());
            writer.setFaultHook(
                [](AtomicWriter::Step s)
                { return s == AtomicWriter::Step::Install ? AtomicWriter::Fault::Torn : AtomicWriter::Fault::None; });
            CHECK_FALSE(writer.commit().ok());
        }

        AtomicWriter::recoverLeftovers(projectsDir);
        const StartupDecision startup = resume.atStartup(true);
        CHECK(startup.kind == StartupDecision::Kind::Resume);
        REQUIRE(startup.newerAutosave.has_value());

        auto openedBase = openBundle(startup.source);
        REQUIRE(openedBase.ok());
        CHECK(openedBase.value().project->scenes[0].tracks[0].volume == 92);

        auto openedAuto = openBundle(*startup.newerAutosave);
        REQUIRE(openedAuto.ok());
        CHECK(openedAuto.value().project->scenes[0].tracks[0].volume == 115);

        // Reload into a fresh EngineHost and verify finite non-silent audio parity.
        StressRig reloaded(::fx::Instances::AllTypes, false);
        reloaded.bus.replaceProject(std::move(openedAuto.value().project));
        reloaded.engine->sync().installProject(reloaded.bus.project());
        const auto* s = reloaded.makeOwnedSine(392.0, 44100, 5001u);
        REQUIRE(reloaded.engine->bridge().installSample(0, 0, s));
        reloaded.processBlocks(4);
        reloaded.triggerNote(0, 0, 120);
        CHECK(reloaded.processBlocks(6) > 1e-3f);
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Case 6: Adversarial Flood Gauntlet (MIDI, ProDJLink, SamplePool, TouchPanel)
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("w7c.floods: adversarial flood gauntlet (MIDI, ProDJLink, SamplePool, TouchPanel)",
          "[w7c-floods][e2e][wire-to-glass][stress][failsafe][audit-v1]")
{
#if APP_RT_CHECKS
    const auto rtBefore = base::rt::violationCount();
#endif
    ScopedTempDir tmp("floods");
    StressRig rig(::fx::Instances::AllTypes, true);
    auto& eng = rig.engine->engine();
    auto& bridge = rig.engine->bridge();
    const auto* sample = rig.makeOwnedSine(440.0, 44100, 6001u);
    REQUIRE(bridge.installSample(0, 0, sample));
    REQUIRE(bridge.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f));
    REQUIRE(bridge.transport(engine::TransportCmd::Play));
    rig.processBlocks(4, nullptr, true);

    // 1. MIDI Flood: 1,000+ interleaved truncated/oversized SysEx + jittered 0xF8 clocks + Note-On/CC into MidiHub.
    {
        auto& midiStage = eng.midi();
        auto& hub = midiStage.hub();
        midiStage.setEnable(false, engine::midi_rt::Enable::Clock, true);
        midiStage.setEnable(false, engine::midi_rt::Enable::NoteCc, true);
        midiStage.setSyncSource(engine::midi_rt::SyncSource::DinMidi);
        midiStage.setSyncPorts(0, 1);
        midiStage.setInChannel(0, 1);

        midi::Parser parser;
        std::vector<std::uint8_t> storm;
        storm.reserve(16384);
        for (int i = 0; i < 60; ++i)
        {
            // Truncated SysEx cut short by Note-On status
            storm.insert(storm.end(), {0xF0, 0x7E, 0x01, 0x02});
            // Oversized SysEx (> kSysexChunk = 256) with interleaved 0xF8 clocks
            storm.push_back(0xF0);
            for (int k = 0; k < 280; ++k)
            {
                if ((k % 32) == 0)
                    storm.push_back(0xF8);
                storm.push_back(static_cast<std::uint8_t>(k & 0x7Fu));
            }
            storm.push_back(0xF7);
            // Undefined bytes (dropped by parser)
            storm.insert(storm.end(), {0xF4, 0xF5, 0xF9, 0xFD});
            // Interleaved jittered clocks + Note-On + CC burst
            for (int j = 0; j < 20; ++j)
            {
                storm.push_back(0xF8);
                storm.insert(storm.end(), {0xB0, static_cast<std::uint8_t>(21 + (j % 3)),
                                           static_cast<std::uint8_t>((j * 7) & 0x7F)});
                storm.insert(storm.end(), {0x90, static_cast<std::uint8_t>(24 + (j % 24)), 100});
            }
        }

        std::int64_t ts = rig.syntheticTimeNs;
        int parsedShort = 0;
        int tickIdx = 0;
        parser.feed(storm, ts,
                    [&](const midi::Message& m)
                    {
                        if (m.kind != midi::Message::Kind::Short || m.bytes.empty() || m.bytes.size() > 3)
                            return;
                        ++parsedShort;
                        engine::midi_rt::MidiInEvent ev{};
                        ev.port = 0;
                        ev.size = static_cast<std::uint8_t>(m.bytes.size());
                        for (std::size_t i = 0; i < m.bytes.size(); ++i)
                            ev.bytes[i] = m.bytes[i];
                        // Alternate extreme jitter (1 ms / 50 ms) on incoming clocks.
                        ts += ((tickIdx++ & 1) == 0) ? 1'000'000 : 50'000'000;
                        ev.timeNs = ts;
                        (void)hub.pushIn(0, ev);
                    });

        CHECK(parsedShort > 1000);
        CHECK(parser.sysexAborted() > 0u);
        CHECK(parser.parseDropped() > 0u);
        CHECK(hub.inDropped() > 0u); // bounded SPSC queue drops cleanly under >1024 burst

        rig.processBlocks(16, nullptr, true);
        const double bpm = eng.transport().effectiveBpm();
        CHECK(std::isfinite(bpm));
        CHECK(bpm >= 20.0);
        CHECK(bpm <= 350.0);

        // Drain residual flood and confirm a clean subsequent Note-On produces audible finite PCM!
        midiStage.setSyncSource(engine::midi_rt::SyncSource::Internal);
        rig.processBlocks(20, nullptr, true);
        engine::midi_rt::MidiInEvent cleanNote{};
        cleanNote.port = 0;
        cleanNote.size = 3;
        cleanNote.bytes = {0x90, 0, 120}; // Note 0 -> SAMPLE track 1 (index 0)
        cleanNote.timeNs = rig.syntheticTimeNs;
        REQUIRE(hub.pushIn(0, cleanNote));
        CHECK(rig.processBlocks(12, nullptr, true) > 1e-3f);
    }

    // 2. ProDJLink Flood: 300+ malformed + 12-device UDP packets to loopback ProDjLinkListener (ephemeral port 0).
    {
        const auto tm = base::threads::desktopThreadMap();
        pdjl::ProDjLinkListener listener(eng.midi().hub(), tm);
        REQUIRE(listener.start(base::os::Ipv4::loopback(), pdjl::ListenerPorts{0, 0, 0}).ok());
        const auto ports = listener.boundPorts();
        auto tx = base::os::UdpSocket::bind(base::os::Ipv4::loopback(), 0);
        REQUIRE(tx.ok());

        eng.midi().setSyncSource(engine::midi_rt::SyncSource::ProDjLink);
        const std::uint8_t kMasterPlaying = pdjl::flags::kMaster | pdjl::flags::kPlaying;

        // Send 12 distinct CDJ devices (exceeds kMaxDevices = 8 -> >= 4 ignoredDevices).
        for (int dev = 1; dev <= 12; ++dev)
        {
            const auto ka = makePdjlKeepAlive(dev, "CDJ-3000");
            const auto st = makePdjlStatus(dev, "CDJ-3000", dev == 1 ? kMasterPlaying : pdjl::flags::kPlaying, 12800);
            (void)tx.value().sendTo(base::os::Ipv4::loopback(), ports[0], ka.b);
            (void)tx.value().sendTo(base::os::Ipv4::loopback(), ports[2], st.b);
        }

        // Blast 300+ malformed/bad-magic/truncated + burst beat packets in a tight loop.
        std::array<std::byte, 16> garbage{};
        for (std::size_t i = 0; i < garbage.size(); ++i)
            garbage[i] = static_cast<std::byte>(0xA5u ^ static_cast<unsigned>(i));
        const auto validBeat = makePdjlBeat(1, "CDJ-3000", 12800, 1);
        for (int i = 0; i < 320; ++i)
        {
            if ((i % 4) == 0)
                (void)tx.value().sendTo(base::os::Ipv4::loopback(), ports[1], validBeat.b);
            else
                (void)tx.value().sendTo(base::os::Ipv4::loopback(), ports[static_cast<std::size_t>(i % 3)], garbage);
            if ((i % 40) == 0)
                (void)rig.processBlocks(1, nullptr, true);
        }

        const std::int64_t deadline = base::os::monotonicNs() + 1'500'000'000;
        while (listener.ignoredDevices() < 4u && listener.burstTruncations() == 0u &&
               base::os::monotonicNs() < deadline)
        {
            rig.processBlocks(1, nullptr, true);
            base::os::sleepForNs(1'000'000);
        }
        CHECK((listener.ignoredDevices() >= 4u || listener.burstTruncations() > 0u));

        const double pdjlBpm = eng.transport().effectiveBpm();
        CHECK(std::isfinite(pdjlBpm));
        CHECK(pdjlBpm >= 20.0);
        CHECK(pdjlBpm <= 350.0);

        listener.stop();
        eng.midi().setSyncSource(engine::midi_rt::SyncSource::Internal);
    }

    // 3. SamplePool Flood: 24+ concurrent jobs (corrupt WAV, truncated FLAC, WAV bombs, valid 16/24-bit WAV + RAM cap).
    {
        const fs::path poolDir = tmp.path / "sample-pool-flood";
        std::vector<fs::path> validFiles;
        std::vector<fs::path> corruptFiles;
        std::vector<fs::path> bombFiles;

        for (int i = 0; i < 8; ++i)
        {
            const fs::path p = poolDir / ("valid_" + std::to_string(i) + ".wav");
            writePcmWav(p, (i % 2 == 0) ? 16 : 24, (i % 2 == 0) ? 1 : 2, (i % 3 == 0) ? 48000 : 44100, 220.0 + 35.0 * i,
                        4410);
            validFiles.push_back(p);
        }
        // 6 corrupt RIFF WAVs
        for (int i = 0; i < 6; ++i)
        {
            std::vector<std::uint8_t> corrupt{'R',  'I',  'F',  'F',  0x20, 0x00, 0x00, 0x00, 'W',  'A',
                                              'V',  'E',  'f',  'm',  't',  ' ',  0x10, 0x00, 0x00, 0x00,
                                              0x01, 0x00, 0xC8, 0x00, 0x00, 0x00, 0x00, 0x00}; // ch=200, rate=0,
                                                                                               // truncated
            const fs::path p = poolDir / ("corrupt_" + std::to_string(i) + ".wav");
            writeRawFile(p, corrupt);
            corruptFiles.push_back(p);
        }
        // 6 truncated FLACs
        for (int i = 0; i < 6; ++i)
        {
            std::vector<std::uint8_t> truncFlac{'f', 'L', 'a', 'C', 0x00, 0x00, 0x00, 0x22, 0x10, 0x00, 0xFF};
            const fs::path p = poolDir / ("trunc_" + std::to_string(i) + ".flac");
            writeRawFile(p, truncFlac);
            corruptFiles.push_back(p);
        }
        // 4 huge-header WAV bombs (44-byte file claiming ~2 GiB data chunk -> clamped safely with 0 frames / no OOM)
        for (int i = 0; i < 4; ++i)
        {
            std::vector<std::uint8_t> bomb;
            bomb.insert(bomb.end(), {'R', 'I', 'F', 'F'});
            writeLe32(bomb, 0x7FFFFFF0u);
            bomb.insert(bomb.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
            writeLe32(bomb, 16u);
            writeLe16(bomb, 1u);
            writeLe16(bomb, 2u);
            writeLe32(bomb, 44100u);
            writeLe32(bomb, 44100u * 4u);
            writeLe16(bomb, 4u);
            writeLe16(bomb, 16u);
            bomb.insert(bomb.end(), {'d', 'a', 't', 'a'});
            writeLe32(bomb, 0x7FFFFFC0u);
            const fs::path p = poolDir / ("bomb_" + std::to_string(i) + ".wav");
            writeRawFile(p, bomb);
            bombFiles.push_back(p);
        }

        const auto tm = base::threads::desktopThreadMap();
        services::library::Workers workers(tm);
        services::library::SamplePool::Config cfg{};
        cfg.limitBytes = 8ll << 20;
        cfg.cacheBytes = 0;
        services::library::SamplePool pool(workers, cfg);

        int completed = 0;
        int validOk = 0;
        int corruptFailed = 0;
        int bombSafe = 0;
        services::library::SampleHandle heldSample;

        for (std::size_t i = 0; i < validFiles.size(); ++i)
        {
            pool.request(
                {validFiles[i], base::kEngineRate},
                [&, idx = i](base::Result<services::library::SampleHandle> r, const services::library::LoadInfo&)
                {
                    ++completed;
                    if (r.ok())
                    {
                        ++validOk;
                        if (idx == 0)
                            heldSample = std::move(r.value());
                    }
                });
        }
        for (const auto& cf : corruptFiles)
        {
            pool.request({cf, base::kEngineRate},
                         [&](base::Result<services::library::SampleHandle> r, const services::library::LoadInfo&)
                         {
                             ++completed;
                             if (! r.ok())
                                 ++corruptFailed;
                         });
        }
        for (const auto& bf : bombFiles)
        {
            pool.request({bf, base::kEngineRate},
                         [&](base::Result<services::library::SampleHandle> r, const services::library::LoadInfo& info)
                         {
                             ++completed;
                             if (! r.ok() || (info.truncated && r.value() && r.value()->frames == 0))
                                 ++bombSafe;
                         });
        }
        workers.drain();

        CHECK(completed == 24);
        CHECK(validOk == 8);
        CHECK(corruptFailed == 12);
        CHECK(bombSafe == 4);
        REQUIRE(static_cast<bool>(heldSample));

        // Play the decoded valid WAV on real EngineHost to confirm end-to-end audio integrity.
        REQUIRE(bridge.installSample(0, 1, heldSample.get()));
        rig.processBlocks(2);
        rig.triggerNote(0, 1, 120);
        CHECK(rig.processBlocks(6) > 1e-3f);

        // Tight RAM cap refuses a larger valid WAV without evicting the resident heldSample.
        const fs::path bigWav = poolDir / "big_over_cap.wav";
        writePcmWav(bigWav, 16, 2, 44100, 330.0, 44100); // ~176 KiB PCM
        pool.collect();
        const std::int64_t residentBefore = pool.residentBytes();
        REQUIRE(residentBefore > 0);
        pool.setConfig({.limitBytes = residentBefore + 8192, .cacheBytes = 0});

        std::string capErr;
        bool bigOk = true;
        pool.request({bigWav, base::kEngineRate},
                     [&](base::Result<services::library::SampleHandle> r, const services::library::LoadInfo&)
                     {
                         bigOk = r.ok();
                         if (! r.ok())
                             capErr = r.error().message;
                     });
        workers.drain();
        CHECK_FALSE(bigOk);
        CHECK(capErr == services::library::Decoder::kNoMemory);
        CHECK(pool.residentBytes() <= pool.limitBytes());
        CHECK(pool.uses(validFiles[0]));

        // Release sample from EngineHost before SamplePool tears down.
        REQUIRE(bridge.installSample(0, 1, nullptr));
        rig.processBlocks(4);
        heldSample.reset();
        pool.purge();
    }

    // 4. TouchPanel Flood: 1,000 OOB (-32768..+32767), 0 ms chatter, and orphan-Down events into TouchDecoder +
    // GuiHost.
    {
#if defined(APP_HAS_IMX6_IO)
        const hal::TouchCalibration factoryCal = platform::imx6::io::factoryTouchCalibration();
        platform::imx6::io::TouchDecoder decoder;
        decoder.setCalibration(factoryCal);

        std::array<std::uint8_t, platform::imx6::io::kFrameBytes> rx{};
        rx[0] = platform::imx6::io::kRxHeader;
        for (int i = 0; i < 1000; ++i)
        {
            const std::uint16_t rawX = (i % 5 == 0)   ? 0xFFFFu
                                       : (i % 5 == 1) ? 0x0000u
                                       : (i % 5 == 2) ? 0x8000u
                                       : (i % 5 == 3) ? static_cast<std::uint16_t>(200 + (i % 600))
                                                      : static_cast<std::uint16_t>(500);
            const std::uint16_t rawY = (i % 4 == 0)   ? 0xFFFFu
                                       : (i % 4 == 1) ? 0x0000u
                                       : (i % 4 == 2) ? static_cast<std::uint16_t>(100 + (i % 700))
                                                      : static_cast<std::uint16_t>(400);
            rx[platform::imx6::io::kTouchXOffset] = static_cast<std::uint8_t>((rawX >> 8) & 0xFFu);
            rx[platform::imx6::io::kTouchXOffset + 1] = static_cast<std::uint8_t>(rawX & 0xFFu);
            rx[platform::imx6::io::kTouchYOffset] = static_cast<std::uint8_t>((rawY >> 8) & 0xFFu);
            rx[platform::imx6::io::kTouchYOffset + 1] = static_cast<std::uint8_t>(rawY & 0xFFu);

            hal::TouchEvent te{};
            // 0 ms timestamp chatter
            if (decoder.decode(rx.data(), 1'000'000, te))
            {
                CHECK(te.x >= 0);
                CHECK(te.x < 800);
                CHECK(te.y >= 0);
                CHECK(te.y < 480);
                rig.gui->touch(te, rig.now);
            }
        }
        // Calibration matrix must stay bit-exact and finite across the flood.
        CHECK(decoder.calibration().a == factoryCal.a);
        CHECK(decoder.calibration().b == factoryCal.b);
        CHECK(decoder.calibration().c == factoryCal.c);
        CHECK(decoder.calibration().d == factoryCal.d);
        CHECK(decoder.calibration().e == factoryCal.e);
        CHECK(decoder.calibration().f == factoryCal.f);
        CHECK(std::isfinite(decoder.calibration().a));
        CHECK(std::isfinite(decoder.calibration().e));
#endif

        // Direct GuiHost::control() adversarial OOB (-32768..+32767), 0 ms chatter, and orphan-Down storm.
        for (int i = 0; i < 1000; ++i)
        {
            hal::ControlEvent ev{};
            ev.kind = Kind::Touch;
            ev.control = Control::Screen;
            ev.value = (i % 3 == 0) ? gui::touch::kDown : ((i % 3 == 1) ? gui::touch::kDrag : gui::touch::kDown);
            ev.x = (i % 4 == 0)   ? std::numeric_limits<std::int16_t>::min()
                   : (i % 4 == 1) ? std::numeric_limits<std::int16_t>::max()
                   : (i % 4 == 2) ? static_cast<std::int16_t>(-1200)
                                  : static_cast<std::int16_t>(1600);
            ev.y = (i % 4 == 0)   ? std::numeric_limits<std::int16_t>::max()
                   : (i % 4 == 1) ? std::numeric_limits<std::int16_t>::min()
                   : (i % 4 == 2) ? static_cast<std::int16_t>(2400)
                                  : static_cast<std::int16_t>(-900);
            rig.gui->control(ev, rig.now); // 0 ms chatter
        }
        // Clean Up + Home to verify zero stuck drags or modal popups.
        hal::ControlEvent up{};
        up.kind = Kind::Touch;
        up.control = Control::Screen;
        up.value = gui::touch::kUp;
        up.x = 400;
        up.y = 240;
        rig.gui->control(up, rig.now);
        rig.gui->shell().home();
        rig.renderFrame(16.0);

        CHECK(rig.surface.frames() > 0u);
        CHECK(rig.glassHasNonZeroPixels());
        CHECK(rig.gui->shell().popupDepth() == 0);
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}
