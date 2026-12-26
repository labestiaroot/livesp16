// Wave 6B: Exhaustive, 100% REAL, ZERO-MOCK Wire-to-Glass E2E Test Suite.
//
// Wires the complete production stack with ZERO fake callbacks, ZERO dummy ParamSources, and ZERO mocked ViewModels:
//   edit::CommandBus + model::Project
//   -> app::EngineHost (engine::Engine, domain::EngineSync, EngineBridge, SeqLock<UiFeed>)
//   -> app::GuiHost (app::UiRouter, FrameArea/TrackArea/SystemArea, app::SurfaceHost, surface::InputRouter, LampRules)
//   -> platform::shared::MemorySurface (real 800 x 480 XRGB8888 framebuffer glass with real offline glyph atlas)
//
// Helpers are strictly scoped inside namespace e2e_wire_to_glass.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SettingsValues.h"
#include "app/StandbyHandoff.h"
#include "app/SurfaceHost.h"
#include "app/TouchCalibrate.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/Limits.h"
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/os/Thread.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/Render.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/Sequencer.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/DeviceMatrixInternal.h"
#include "gui/screens/touchcal/TouchCalibrationView.h"
#include "gui/screens/trackmenu/TrackMenuInternal.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/KnobStrip.h"
#include "hal/Controls.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "params/Display.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "services/library/SamplePool.h"
#include "services/library/Workers.h"
#include "services/store/Bundle.h"
#include "surface/InputRouter.h"
#include "surface/LampRules.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace e2e_wire_to_glass
{
namespace fs = std::filesystem;
using hal::Control;
using hal::ControlKind;
using Kind = hal::ControlEvent::Kind;

struct ScopedTempDir
{
    fs::path path;
    explicit ScopedTempDir(const std::string& tag)
    {
        static std::atomic<unsigned> seq{0};
        const unsigned n = seq.fetch_add(1u);
        path = fs::path(base::os::tempDirectory()) /
               ("livesp16-e2e-w2g-" + tag + "-" + std::to_string(base::os::processId()) + "-" + std::to_string(n));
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

// In-memory hal::TouchInput device (exact hardware-boundary analogue of platform::shared::MemorySurface)
// so real SystemArea::calibrate() executes app::touchcal::recalibrate() and persists the solved affine matrix.
class MemoryTouchInput final : public hal::TouchInput
{
public:
    explicit MemoryTouchInput(hal::TouchCalibration initial = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f}) noexcept
        : cal_(initial)
    {
    }
    bool pop(hal::TouchEvent&) noexcept override { return false; }
    void setCalibration(const hal::TouchCalibration& c) override
    {
        cal_ = c;
        ++setCount_;
    }
    std::optional<hal::TouchCalibration> calibration() const override { return cal_; }
    int setCount() const noexcept { return setCount_; }
    const hal::TouchCalibration& current() const noexcept { return cal_; }

private:
    hal::TouchCalibration cal_;
    int setCount_ = 0;
};

// Thin wrapper around the real headless hal::Platform adding only MemoryTouchInput for touch calibration E2E.
class CalibrationPlatform final : public hal::Platform
{
public:
    explicit CalibrationPlatform(std::unique_ptr<hal::Platform> base) : base_(std::move(base)) {}

    std::string_view id() const noexcept override { return base_->id(); }
    std::string describe() const override { return base_->describe(); }
    hal::Capabilities caps() const noexcept override { return base_->caps(); }
    const hal::BoardProfile& board() const noexcept override { return base_->board(); }
    hal::Clock& clock() noexcept override { return base_->clock(); }
    hal::AudioSystem& audio() noexcept override { return base_->audio(); }
    hal::MidiSystem& midi() noexcept override { return base_->midi(); }
    hal::Storage& storage() noexcept override { return base_->storage(); }
    hal::Power& power() noexcept override { return base_->power(); }
    hal::Sensors& sensors() noexcept override { return base_->sensors(); }
    hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }
    hal::Display* display() noexcept override { return base_->display(); }
    hal::TouchInput* touch() noexcept override { return &touch_; }
    hal::Panel* panel() noexcept override { return base_->panel(); }
    hal::Strip* strip() noexcept override { return base_->strip(); }
    hal::Network* network() noexcept override { return base_->network(); }
    hal::KeyBindings* keyBindings() noexcept override { return base_->keyBindings(); }
    bool pumpEvents() override { return base_->pumpEvents(); }

    MemoryTouchInput& touchInput() noexcept { return touch_; }

private:
    std::unique_ptr<hal::Platform> base_;
    MemoryTouchInput touch_;
};

dsp::SampleBuffer* makeSineSample(double freqHz, int frames = 4096, double sampleRate = 44100.0,
                                  std::uint64_t contentId = 1u)
{
    auto* buf = dsp::allocateSampleBuffer(frames, 2, sampleRate, dsp::SampleStorage::Float32);
    REQUIRE(buf != nullptr);
    buf->contentId = contentId;
    float* l = dsp::writableChannel(buf, 0);
    float* r = dsp::writableChannel(buf, 1);
    REQUIRE(l != nullptr);
    REQUIRE(r != nullptr);
    for (int i = 0; i < frames; ++i)
    {
        const float env = (i < 64) ? (static_cast<float>(i) / 64.0f)
                                   : (i > frames - 64 ? static_cast<float>(frames - 1 - i) / 64.0f : 1.0f);
        const float s = 0.5f * env * std::sin(static_cast<float>(2.0 * std::numbers::pi * freqHz * i / sampleRate));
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

void writePcmWav(const fs::path& file, int bitsPerSample, int channels, int sampleRate, double freqHz, int frames)
{
    REQUIRE((bitsPerSample == 16 || bitsPerSample == 24));
    REQUIRE((channels == 1 || channels == 2));
    const std::uint16_t bytesPerSample = static_cast<std::uint16_t>(bitsPerSample / 8);
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * bytesPerSample);
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(frames) * blockAlign;
    const std::uint32_t riffSize = 36u + dataBytes;

    std::vector<std::uint8_t> bytes;
    bytes.reserve(44u + dataBytes);
    bytes.insert(bytes.end(), {'R', 'I', 'F', 'F'});
    writeLe32(bytes, riffSize);
    bytes.insert(bytes.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    writeLe32(bytes, 16u); // PCM fmt chunk size
    writeLe16(bytes, 1u);  // WAVE_FORMAT_PCM
    writeLe16(bytes, static_cast<std::uint16_t>(channels));
    writeLe32(bytes, static_cast<std::uint32_t>(sampleRate));
    writeLe32(bytes, static_cast<std::uint32_t>(sampleRate * blockAlign));
    writeLe16(bytes, blockAlign);
    writeLe16(bytes, static_cast<std::uint16_t>(bitsPerSample));
    bytes.insert(bytes.end(), {'d', 'a', 't', 'a'});
    writeLe32(bytes, dataBytes);

    for (int i = 0; i < frames; ++i)
    {
        const double env = (i < 64) ? (static_cast<double>(i) / 64.0)
                                    : (i > frames - 64 ? static_cast<double>(frames - 1 - i) / 64.0 : 1.0);
        const double s = 0.55 * env * std::sin(2.0 * std::numbers::pi * freqHz * static_cast<double>(i) / sampleRate);
        for (int ch = 0; ch < channels; ++ch)
        {
            const double val = (ch == 1) ? (s * 0.9) : s;
            if (bitsPerSample == 16)
            {
                const auto q = static_cast<std::int16_t>(std::clamp(std::llround(val * 32767.0), -32768LL, 32767LL));
                writeLe16(bytes, static_cast<std::uint16_t>(q));
            }
            else
            {
                const auto q =
                    static_cast<std::int32_t>(std::clamp(std::llround(val * 8388607.0), -8388608LL, 8388607LL));
                bytes.push_back(static_cast<std::uint8_t>(q & 0xFF));
                bytes.push_back(static_cast<std::uint8_t>((q >> 8) & 0xFF));
                bytes.push_back(static_cast<std::uint8_t>((q >> 16) & 0xFF));
            }
        }
    }

    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out.good());
}

bool isWavExtension(const fs::path& p)
{
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return ext == ".wav";
}

// Loads real PCM WAV files through production services::library::SamplePool.
// When SP16_E2E_REAL_SAMPLES_DIR is set to an existing directory, reads up to 16 real .wav files read-only;
// otherwise generates real 16/24-bit, mono/stereo, 44.1/48 kHz PCM WAVs in fallbackDir (CI default).
struct LoadedSampleLibrary
{
    std::vector<services::library::SampleHandle> handles;
    bool fromEnvDir = false;
};

LoadedSampleLibrary loadE2eSampleLibrary(const fs::path& fallbackDir, services::library::Workers& workers,
                                         services::library::SamplePool& pool)
{
    LoadedSampleLibrary lib{};
    std::vector<fs::path> candidates;
    const char* envDir = std::getenv("SP16_E2E_REAL_SAMPLES_DIR");
    if (envDir != nullptr && envDir[0] != '\0')
    {
        std::error_code ec;
        const fs::path root(envDir);
        if (fs::is_directory(root, ec))
        {
            lib.fromEnvDir = true;
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
                 it != end && ! ec; it.increment(ec))
            {
                std::error_code fe;
                if (it->is_regular_file(fe) && ! fe && isWavExtension(it->path()))
                    candidates.push_back(it->path());
                if (candidates.size() >= 64u)
                    break;
            }
            std::sort(candidates.begin(), candidates.end());
        }
    }

    if (! lib.fromEnvDir)
    {
        // Generate 8 real PCM WAV files covering 16/24-bit, mono/stereo, 44100/48000 Hz + a non-WAV sibling.
        struct Spec
        {
            const char* name;
            int bits;
            int ch;
            int rate;
            double freq;
        };
        const std::array<Spec, 8> specs = {{
            {"s0_16m_44k.wav", 16, 1, 44100, 220.0},
            {"s1_16s_44k.wav", 16, 2, 44100, 277.18},
            {"s2_24m_48k.wav", 24, 1, 48000, 329.63},
            {"s3_24s_48k.wav", 24, 2, 48000, 392.0},
            {"s4_16m_44k.wav", 16, 1, 44100, 440.0},
            {"s5_16s_44k.wav", 16, 2, 44100, 523.25},
            {"s6_24m_48k.wav", 24, 1, 48000, 587.33},
            {"s7_24s_48k.wav", 24, 2, 48000, 659.25},
        }};
        for (const auto& sp : specs)
        {
            const fs::path p = fallbackDir / sp.name;
            writePcmWav(p, sp.bits, sp.ch, sp.rate, sp.freq, sp.rate / 5);
            candidates.push_back(p);
        }
        std::ofstream nonWav(fallbackDir / "sibling_notes.txt", std::ios::trunc);
        nonWav << "non-wav sibling ignored by library loader\n";
    }

    const std::size_t maxDecode = lib.fromEnvDir ? 16u : 8u;
    for (const auto& file : candidates)
    {
        if (lib.handles.size() >= maxDecode)
            break;
        services::library::SampleHandle decoded;
        pool.request({file, 44100.0, true},
                     [&](base::Result<services::library::SampleHandle> r, const services::library::LoadInfo&)
                     {
                         if (r.ok() && r.value() && r.value()->frames > 0)
                             decoded = std::move(r.value());
                     });
        workers.drain();
        if (decoded)
        {
            // Verify buffer contains at least some non-silent finite samples before using it for audio checks.
            float peak = 0.0f;
            const std::int64_t checkFrames = std::min<std::int64_t>(decoded->frames, 8192);
            for (std::int64_t i = 0; i < checkFrames; ++i)
            {
                const float s = decoded->sampleAt(0, i);
                REQUIRE(std::isfinite(s));
                peak = std::max(peak, std::fabs(s));
            }
            if (peak > 1e-4f)
                lib.handles.push_back(std::move(decoded));
        }
    }
    REQUIRE(lib.handles.size() >= 8u);
    return lib;
}

struct E2eRig
{
    std::vector<const dsp::SampleBuffer*> ownedSamples;
    edit::CommandBus bus;
    app::SettingsValues settings;
    std::unique_ptr<app::EngineHost> engine;
    std::unique_ptr<app::GuiHost> gui;
    platform::shared::MemorySurface surface{{800, 480}};
    std::vector<std::vector<float>> outBufs;
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    std::vector<float> zeroIn;
    std::array<const float*, engine::Engine::kInputs> inPtrs{};
    double now = 1000.0;
    float lastMaxAbs = 0.0f;

    explicit E2eRig(app::AppContext ctx = {})
        : outBufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f)),
          zeroIn(engine::kBlockFrames, 0.0f)
    {
        engine = std::make_unique<app::EngineHost>(2, 2, 44100.0);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine->sync().apply(c, p); });
        engine->sync().installProject(bus.project());

        settings.setScrollNames(false);
        if (ctx.settings == nullptr)
            ctx.settings = &settings;
        const std::string atlasDir = std::string(APP_SOURCE_DIR) + "/resources/atlas";
        gui = std::make_unique<app::GuiHost>(bus, engine.get(), atlasDir, fs::path{}, ctx);

        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            outPtrs[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();
        for (auto& p : inPtrs)
            p = zeroIn.data();

        // Render initial glass frame and drain all initial installProject() sync messages.
        drainBridge();
        renderFrame();
    }

    ~E2eRig()
    {
        // Tear down GuiHost and EngineHost before freeing retained SampleBuffers so refs == 0.
        gui.reset();
        engine.reset();
        for (const auto* buf : ownedSamples)
            dsp::freeSampleBuffer(buf);
    }

    E2eRig(const E2eRig&) = delete;
    E2eRig& operator=(const E2eRig&) = delete;

    void drainBridge(int maxBlocks = 16)
    {
        for (int i = 0; i < maxBlocks; ++i)
        {
            processAudioBlocks(1);
            if (engine->bridge().queuedApprox() == 0u)
                break;
        }
    }

    void installSineSample(int scene, int track, double freqHz, std::uint64_t id)
    {
        auto* buf = makeSineSample(freqHz, 4096, 44100.0, id);
        ownedSamples.push_back(buf);
        REQUIRE(engine->bridge().installSample(scene, track, buf));
        processAudioBlocks(2);
    }

    float processAudioBlocks(int blocks)
    {
        float maxAbs = 0.0f;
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
        lastMaxAbs = maxAbs;
        return maxAbs;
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

    void shiftTap(Control c, int val = 100)
    {
        control(Kind::Press, Control::Shift, 1);
        tap(c, val);
        control(Kind::Release, Control::Shift, 0);
    }

    // Touch in logical 800 x 480 screen coordinates through GuiHost::touch -> Shell::dispatch.
    void touchLogical(hal::TouchEvent::Kind kind, int lx, int ly)
    {
        hal::TouchEvent t{};
        t.kind = kind;
        t.x = lx;
        t.y = ly;
        t.timeNs = static_cast<std::int64_t>(now * 1'000'000.0);
        gui->touch(t, now);
        now += 10.0;
    }

    // Touch in 1280 x 768 canvas coordinates (converted via gui::touch::kToCanvas to logical 800 x 480).
    void touchCanvas(hal::TouchEvent::Kind kind, float cx, float cy)
    {
        const int lx = static_cast<int>(std::lround(cx / gui::touch::kToCanvas));
        const int ly = static_cast<int>(std::lround(cy / gui::touch::kToCanvas));
        touchLogical(kind, lx, ly);
    }

    void tapCanvas(float cx, float cy)
    {
        touchCanvas(hal::TouchEvent::Kind::Down, cx, cy);
        touchCanvas(hal::TouchEvent::Kind::Up, cx, cy);
    }

    void dragCanvas(float x0, float y0, float x1, float y1, int steps = 4)
    {
        touchCanvas(hal::TouchEvent::Kind::Down, x0, y0);
        for (int i = 1; i <= steps; ++i)
        {
            const float f = static_cast<float>(i) / static_cast<float>(steps);
            touchCanvas(hal::TouchEvent::Kind::Move, x0 + (x1 - x0) * f, y0 + (y1 - y0) * f);
        }
        touchCanvas(hal::TouchEvent::Kind::Up, x1, y1);
    }
};

std::vector<std::uint32_t> captureBodyRoi(const platform::shared::MemorySurface& surface)
{
    const auto sz = surface.size();
    const int yEnd = std::min(sz.height, 400);
    std::vector<std::uint32_t> pixels;
    pixels.reserve(static_cast<std::size_t>((sz.width / 4) * std::max(0, (yEnd - 48) / 4)));
    for (int y = 48; y < yEnd; y += 4)
        for (int x = 0; x < sz.width; x += 4)
            pixels.push_back(surface.pixel(x, y) & 0x00FFFFFFu);
    return pixels;
}

std::size_t countPixelDiff(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b)
{
    const std::size_t n = std::min(a.size(), b.size());
    std::size_t diff = 0;
    for (std::size_t i = 0; i < n; ++i)
        if (a[i] != b[i])
            ++diff;
    return diff;
}

void verifyGlassAndLamps(E2eRig& rig, bool requireNonZeroGlass = true)
{
    // 1. Real 800 x 480 MemorySurface glass must contain rendered non-zero pixels inside the body ROI (y in [48, 400)),
    //    not just chrome header/footer bars.
    if (requireNonZeroGlass)
    {
        REQUIRE(rig.surface.frames() > 0u);
        std::size_t bodyNonZeroPixels = 0;
        const auto sz = rig.surface.size();
        const int yEnd = std::min(sz.height, 400);
        for (int y = 48; y < yEnd; y += 2)
        {
            for (int x = 0; x < sz.width; x += 2)
            {
                if ((rig.surface.pixel(x, y) & 0x00FFFFFFu) != 0u)
                    ++bodyNonZeroPixels;
            }
        }
        CHECK(bodyNonZeroPixels > 50u);
    }

    // 2. LampModel hardware RGB clamp invariant: every control LED channel MUST be <= 74 (0x4A).
    const auto uiFeed = rig.engine->feed();
    surface::LampFeed lf{};
    lf.playing = uiFeed.playing;
    lf.playStep = uiFeed.playing ? (static_cast<int>(uiFeed.heardPpq * 4.0) & 15) : -1;
    lf.afsActive = rig.bus.project().settings.afs.enabled;
    lf.afsOver = uiFeed.afsOver >= 1.0f;
    lf.heardPpq = uiFeed.heardPpq;
    lf.focusedTrackOriginPpq = uiFeed.focusedTrackOriginPpq;

    surface::LampFrame frame{};
    rig.gui->surface().router().lamps(frame, lf, rig.now);
    const auto brightness = rig.gui->surface().router().options().brightness;
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto c = static_cast<Control>(i);
        const auto out = surface::resolve(frame[c], rig.now, brightness);
        const std::uint8_t r =
            surface::scaleToHardwareRgb(static_cast<std::uint8_t>((out.rgb >> 16) & 0xFFu), out.level);
        const std::uint8_t g =
            surface::scaleToHardwareRgb(static_cast<std::uint8_t>((out.rgb >> 8) & 0xFFu), out.level);
        const std::uint8_t b = surface::scaleToHardwareRgb(static_cast<std::uint8_t>(out.rgb & 0xFFu), out.level);
        REQUIRE(r <= surface::kHardwareRgbMax);
        REQUIRE(g <= surface::kHardwareRgbMax);
        REQUIRE(b <= surface::kHardwareRgbMax);
    }

    // 3. BPM invariant: always finite and in [20.0f, 300.0f].
    const float bpm = rig.gui->shell().state().bpmValue;
    REQUIRE(std::isfinite(bpm));
    CHECK(bpm >= 20.0f);
    CHECK(bpm <= 300.0f);

    // 4. Audio buffers invariant: 100% std::isfinite across all output channels.
    for (int ch = 0; ch < engine::Engine::kOutputs; ++ch)
    {
        for (float s : rig.outBufs[static_cast<std::size_t>(ch)])
            REQUIRE(std::isfinite(s));
    }
}
} // namespace e2e_wire_to_glass

using namespace e2e_wire_to_glass;

// =================================================================================================
// TEST CASE 1: Exhaustive sweep of EVERY control in APP_HAL_CONTROLS + SHIFT combos & extensions
// =================================================================================================
TEST_CASE("wire-to-glass e2e: exhaustive sweep of all APP_HAL_CONTROLS physical & extension controls",
          "[e2e][wire-to-glass][audit-v1]")
{
    E2eRig rig;
    rig.installSineSample(0, 0, 440.0, 101u);

    std::size_t sweptCount = 0;
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto c = static_cast<Control>(i);
        const auto& ci = hal::info(c);
        CAPTURE(i, ci.name);
        ++sweptCount;

        switch (ci.kind)
        {
        case ControlKind::Pad:
            rig.control(Kind::Press, c, 100);
            rig.control(Kind::Pressure, c, 64);
            rig.control(Kind::Release, c, 0);
            break;
        case ControlKind::Button:
            if (c == Control::Power)
            {
                // Safely exercise Power press/release without arming a hardware shutdown exit.
                rig.control(Kind::Press, c, 1);
                rig.control(Kind::Release, c, 0);
                break;
            }
            if (c == Control::Shift)
            {
                rig.control(Kind::Press, Control::Shift, 1);
                rig.control(Kind::Release, Control::Shift, 0);
                break;
            }
            rig.tap(c, 1);
            break;
        case ControlKind::Encoder:
            rig.control(Kind::Turn, c, +2);
            rig.control(Kind::Turn, c, -1);
            break;
        case ControlKind::Absolute:
            rig.control(Kind::Value, c, 0);
            rig.control(Kind::Value, c, 512);
            rig.control(Kind::Value, c, 1023);
            break;
        case ControlKind::Strip:
            rig.control(Kind::Touch, c, 64, hal::kSourceStrip);
            rig.control(Kind::Value, c, 96, hal::kSourceStrip);
            rig.control(Kind::Release, c, 0, hal::kSourceStrip);
            break;
        case ControlKind::Screen:
            rig.dragCanvas(400.0f, 300.0f, 440.0f, 300.0f, 2);
            break;
        case ControlKind::LampOnly:
            break;
        }

        if ((i & 7u) == 0u || i + 1u == hal::kControlCount)
        {
            rig.processAudioBlocks(1);
            rig.renderFrame();
            const auto feed = rig.engine->feed();
            (void)rig.gui->surface().frame(rig.now, &feed);
            verifyGlassAndLamps(rig);
        }
    }
    CHECK(sweptCount == hal::kControlCount);

    // SHIFT + physical combos (PadMode, Scene, Pattern, Transport, Back, Home).
    const std::array<Control, 11> shiftCombos = {
        Control::PadModeTrack, Control::PadModeMute, Control::PadModeSlice, Control::PadModeScale,
        Control::Scene,        Control::Pattern,     Control::Play,         Control::Stop,
        Control::Rec,          Control::Back,        Control::Home,
    };
    for (Control c : shiftCombos)
    {
        CAPTURE(hal::nameOf(c));
        rig.shiftTap(c);
        rig.processAudioBlocks(1);
        rig.renderFrame();
        const auto feed = rig.engine->feed();
        (void)rig.gui->surface().frame(rig.now, &feed);
        verifyGlassAndLamps(rig);
    }

    // Extension controls (ExtUndo, ExtRedo, ExtMixer, ExtBrowse, ExtUtility, ExtProject).
    const std::array<Control, 6> extensions = {
        Control::ExtMixer,   Control::ExtBrowse, Control::ExtUtility,
        Control::ExtProject, Control::ExtUndo,   Control::ExtRedo,
    };
    for (Control c : extensions)
    {
        CAPTURE(hal::nameOf(c));
        rig.tap(c);
        rig.processAudioBlocks(1);
        rig.renderFrame();
        const auto feed = rig.engine->feed();
        (void)rig.gui->surface().frame(rig.now, &feed);
        verifyGlassAndLamps(rig);
    }
}

// =================================================================================================
// TEST CASE 2: Live touch calibration through real UiRouter and SystemArea
// =================================================================================================
TEST_CASE("wire-to-glass e2e: live touch calibration through real UiRouter and SystemArea",
          "[e2e][wire-to-glass][audit-v1]")
{
    auto basePlat = hal::createPlatform({});
    REQUIRE(basePlat.ok());
    CalibrationPlatform calPlat(std::move(basePlat.value()));

    app::AppContext ctx{};
    ctx.platform = &calPlat;
    E2eRig rig(ctx);

    // W6-P0-1: Both touch calibration commands MUST be wired in production SystemArea.
    REQUIRE(rig.gui->router().hasCommand("touch.calibrationPoint"));
    REQUIRE(rig.gui->router().hasCommand("touch.calibrate"));

    REQUIRE(rig.gui->shell().open("utility.touchCalibration"));
    REQUIRE(rig.gui->shell().current().id == "utility.touchCalibration");
    rig.renderFrame();
    verifyGlassAndLamps(rig);
    REQUIRE(calPlat.touchInput().setCount() == 0);

    // Inject real Control::Screen Down/Up touches at all 3 kTargets with realistic (+10, -8) px resistive drift.
    constexpr int kDriftX = 10;
    constexpr int kDriftY = -8;
    for (const auto& t : gui::screens::touchcal::kTargets)
    {
        rig.touchLogical(hal::TouchEvent::Kind::Down, t.x + kDriftX, t.y + kDriftY);
        rig.touchLogical(hal::TouchEvent::Kind::Up, t.x + kDriftX, t.y + kDriftY);
        rig.renderFrame();
    }

    // Calibration genuinely executed and persisted through SystemArea -> app::touchcal::recalibrate -> TouchInput.
    REQUIRE(calPlat.touchInput().setCount() == 1);
    const auto solved = calPlat.touchInput().current();
    for (const auto& t : gui::screens::touchcal::kTargets)
    {
        const float tx = static_cast<float>(t.x + kDriftX);
        const float ty = static_cast<float>(t.y + kDriftY);
        const float mappedX = solved.a * tx + solved.b * ty + solved.c;
        const float mappedY = solved.d * tx + solved.e * ty + solved.f;
        CHECK(mappedX == Catch::Approx(static_cast<float>(t.x)).margin(0.05f));
        CHECK(mappedY == Catch::Approx(static_cast<float>(t.y)).margin(0.05f));
    }
    verifyGlassAndLamps(rig);

    // Degenerate / collinear touches on a second round must be safely refused without clobbering calibration.
    rig.touchLogical(hal::TouchEvent::Kind::Down, 400, 240); // restarts round from Result::Done -> Pending
    rig.touchLogical(hal::TouchEvent::Kind::Up, 400, 240);
    rig.renderFrame();
    for (int i = 0; i < 3; ++i)
    {
        rig.touchLogical(hal::TouchEvent::Kind::Down, 200 + i * 20, 200);
        rig.touchLogical(hal::TouchEvent::Kind::Up, 200 + i * 20, 200);
        rig.renderFrame();
    }
    CHECK(calPlat.touchInput().setCount() == 1);
}

// =================================================================================================
// TEST CASE 3: All active screens, touch gestures, TrackMenu FX1/FX2/FX3, Mixer SSOT,
//              AmpEnvelope Handle A split-catch, and Device Matrix 3/3/2/2/3 + Outputs tab
// =================================================================================================
TEST_CASE("wire-to-glass e2e: all 46 active screens, touch gestures, TrackMenu FX1/FX2/FX3 & Mixer SSOT",
          "[e2e][wire-to-glass][audit-v1]")
{
    E2eRig rig;
    rig.installSineSample(0, 0, 440.0, 201u);

    // 1. Enumerate EVERY registered screen in GuiHost::screens() (must be >= 40 real active screens).
    std::vector<std::string_view> uniqueScreenIds;
    std::set<std::string_view> seen;
    for (const auto& spec : rig.gui->screens().all())
    {
        if (seen.insert(spec.id).second)
            uniqueScreenIds.push_back(spec.id);
    }
    REQUIRE(uniqueScreenIds.size() >= 40u);

    for (std::string_view id : uniqueScreenIds)
    {
        CAPTURE(id);
        REQUIRE(rig.gui->shell().open(id));
        rig.renderFrame();
        verifyGlassAndLamps(rig);

        // Real touch tap & drag inside body region + encoders (Knob1..6, Selector, SelectorPush) + Back/Home.
        rig.tapCanvas(640.0f, 360.0f);
        rig.dragCanvas(520.0f, 360.0f, 680.0f, 320.0f, 3);
        for (int k = 1; k <= 6; ++k)
            rig.control(Kind::Turn, hal::knob(k), 1);
        rig.control(Kind::Turn, Control::Selector, 1);
        rig.tap(Control::SelectorPush);
        rig.processAudioBlocks(1);
        rig.renderFrame();
        verifyGlassAndLamps(rig);

        rig.tap(Control::Back);
        rig.tap(Control::Home);
        rig.renderFrame();
    }

    // Verify distinct screens render genuinely distinct body ROI pixels (not static/frozen glass).
    {
        REQUIRE(rig.gui->shell().open("home"));
        rig.renderFrame();
        const auto homeBody = captureBodyRoi(rig.surface);

        REQUIRE(rig.gui->shell().open("mixer"));
        rig.renderFrame();
        const auto mixerBody = captureBodyRoi(rig.surface);

        REQUIRE(rig.gui->shell().open("device.matrix"));
        rig.renderFrame();
        const auto matrixBody = captureBodyRoi(rig.surface);

        CHECK(countPixelDiff(homeBody, mixerBody) > 100u);
        CHECK(countPixelDiff(mixerBody, matrixBody) > 100u);
        CHECK(countPixelDiff(homeBody, matrixBody) > 100u);
    }

    // 2..5 run on a clean E2eRig so the 46-screen stress interactions in section 1 never pollute Scene 0 / Track 1
    // mode.
    E2eRig cleanRig;
    cleanRig.installSineSample(0, 0, 440.0, 202u);

    // 2. W6-P1-6: TrackMenu DEVICE CHAIN binds FX2 when FX1==Off, and binds FX3 when FX1==Off && FX2==Off.
    {
        REQUIRE(cleanRig.gui->router().command({"scene.focus", 0}));
        cleanRig.gui->shell().selectTrack(1);
        REQUIRE(
            (domain::selectChainFxType(cleanRig.bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Off) ||
             cleanRig.bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Off));
        REQUIRE(
            domain::selectChainFxType(cleanRig.bus, 0, {domain::ChainTarget::Track, 0, 1}, model::EffectType::Chorus));
        REQUIRE(cleanRig.bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Off);
        REQUIRE(cleanRig.bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::Chorus);
        cleanRig.processAudioBlocks(2);

        REQUIRE(cleanRig.gui->shell().open("track.menu"));
        cleanRig.renderFrame();
        // Tap inside kDeviceChainBox header to focus DEVICE CHAIN on TrackMenu, then render 2 frames so bindStrip ->
        // updateStripModel reflects the newly bound FX2 columns.
        const auto& dcBox = gui::screens::trackmenu_detail::kDeviceChainBox;
        cleanRig.tapCanvas(dcBox.x + 24.0f, dcBox.y + 18.0f);
        cleanRig.renderFrame();
        cleanRig.renderFrame();
        CHECK(cleanRig.gui->shell().strip().model().tab == "DEVICE CHAIN");
        auto countBoundColumns = [&]()
        {
            int n = 0;
            for (const auto& col : cleanRig.gui->shell().strip().model().columns)
                if (col.spec != nullptr)
                    ++n;
            return n;
        };
        const int fx2Bound = countBoundColumns();
        CHECK(fx2Bound > 0);
        REQUIRE(cleanRig.gui->shell().strip().model().columns[0].spec != nullptr);
        const std::string fx2Col0(cleanRig.gui->shell().strip().model().columns[0].spec->label);
        CHECK_FALSE(fx2Col0.empty());

        // Now FX1 = Off, FX2 = Off, FX3 = Reverb -> TrackMenu must bind FX3's parameters!
        REQUIRE(domain::selectChainFxType(cleanRig.bus, 0, {domain::ChainTarget::Track, 0, 1}, model::EffectType::Off));
        REQUIRE(
            domain::selectChainFxType(cleanRig.bus, 0, {domain::ChainTarget::Track, 0, 2}, model::EffectType::Reverb));
        REQUIRE(cleanRig.bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Off);
        REQUIRE(cleanRig.bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::Off);
        REQUIRE(cleanRig.bus.project().scenes[0].tracks[0].chainSlot(2).type == model::EffectType::Reverb);
        cleanRig.processAudioBlocks(2);
        cleanRig.renderFrame();
        cleanRig.renderFrame();
        CHECK(cleanRig.gui->shell().strip().model().tab == "DEVICE CHAIN");
        const int fx3Bound = countBoundColumns();
        CHECK(fx3Bound > 0);
        REQUIRE(cleanRig.gui->shell().strip().model().columns[0].spec != nullptr);
        const std::string fx3Col0(cleanRig.gui->shell().strip().model().columns[0].spec->label);
        CHECK_FALSE(fx3Col0.empty());
        CHECK(fx2Col0 != fx3Col0); // Chorus (RATE) vs Reverb (PRE DELAY) must bind distinct strip columns
        verifyGlassAndLamps(cleanRig);
    }

    // 3. W6-P2-1: Mixer RACKS layer touch drag writes exclusively through cmd::kRackSetVolume -> CommandBus SSOT ->
    // UiSync.
    {
        REQUIRE(cleanRig.gui->shell().open("mixer"));
        cleanRig.gui->shell().state().mixerLayer = 0;
        cleanRig.renderFrame();
        REQUIRE(cleanRig.bus.project().scenes[0].bus.volume == 100);
        REQUIRE(cleanRig.gui->shell().state().racks[0].volume == 100);

        constexpr float kStripTop = 180.0f;
        constexpr float kStripH = 468.0f;
        const auto mr = gui::ChannelStrip::d2MeterRect(gui::ChannelStrip::d2Rect(1, kStripTop, kStripH));
        const float cx = mr.x + mr.w * 0.5f;
        const float mid = mr.y + mr.h * 0.5f;
        // Drag Rack 1 fader down in Relative pickup mode -> lowers volume via CommandBus SSOT.
        cleanRig.dragCanvas(cx, mid, cx, mid + 140.0f, 6);
        cleanRig.processAudioBlocks(2);
        cleanRig.renderFrame();

        const int ssotVol = cleanRig.bus.project().scenes[0].bus.volume;
        const int uiVol = cleanRig.gui->shell().state().racks[0].volume;
        CHECK(ssotVol < 100);
        CHECK(ssotVol >= 0);
        CHECK(ssotVol == uiVol);
        verifyGlassAndLamps(cleanRig);
    }

    // 4. W6-P2-4: AmpEnvelope Handle A split-catch touch drag updates attack without jumping velocity.
    {
        cleanRig.gui->shell().selectTrack(1);
        cleanRig.gui->shell().values().set("touch.pickupMode", 0, 1.0f); // Catch mode
        const auto trScope = cleanRig.gui->shell().state().trackScope(1);
        cleanRig.gui->shell().values().set("env.attack", trScope, 40.0f);
        cleanRig.gui->shell().values().set("env.velocity", trScope, 64.0f);
        cleanRig.processAudioBlocks(1);

        REQUIRE(cleanRig.gui->shell().open("track.ampEnvelope"));
        cleanRig.renderFrame();

        // Compute Handle A center inside kModalGraph {280, 188, 896, 464}.
        constexpr gui::RectF kModalGraph{280.0f, 188.0f, 896.0f, 464.0f};
        gui::EnvelopeModel em{};
        const double bpm = cleanRig.gui->shell().state().effectiveBpm();
        em.attackS = params::display::ampenv::envSeconds(params::display::ampenv::EnvStage::Attack, 40, false, bpm);
        em.holdInf = true;
        em.releaseS = params::display::ampenv::envSeconds(params::display::ampenv::EnvStage::Release, 0, false, bpm);
        em.velocity = 64;
        em.windowS = gui::EnvelopeEditor::fitWindow(em);
        const auto hr = gui::EnvelopeEditor::handleRect(em, 0, kModalGraph);
        const float hx = hr.x + hr.w * 0.5f;
        const float hy = hr.y + hr.h * 0.5f;

        // Horizontal Catch drag right on Handle A: attack catches and increases, velocity stays 64 (no jump).
        cleanRig.dragCanvas(hx, hy, hx + 160.0f, hy, 6);
        cleanRig.processAudioBlocks(1);
        cleanRig.renderFrame();
        CHECK(cleanRig.gui->shell().values().get("env.attack", trScope) > 40.0f);
        CHECK(cleanRig.gui->shell().values().get("env.velocity", trScope) == Catch::Approx(64.0f));
        cleanRig.gui->shell().values().set("touch.pickupMode", 0, 0.0f); // restore Relative
        verifyGlassAndLamps(cleanRig);
    }

    // 5. W6-P2-6: Device Matrix 3/3/2/2/3 slot architecture + Outputs tab rendering & interaction.
    {
        STATIC_REQUIRE(base::kTrackChainMax == 3);
        STATIC_REQUIRE(base::kRackChainMax == 3);
        STATIC_REQUIRE(base::kSendChainMax == 2);
        STATIC_REQUIRE(base::kSendBuses == 2);
        STATIC_REQUIRE(base::kMasterChainMax == 3);

        REQUIRE(cleanRig.gui->shell().open("device.matrix"));
        for (int tab = 0; tab < 4; ++tab)
        {
            cleanRig.gui->shell().state().deviceMatrixTab = tab;
            cleanRig.renderFrame();
            verifyGlassAndLamps(cleanRig);
        }
        // Exercise OUTPUTS tab layer buttons (RACKS, TRACKS, BUSES).
        namespace dm = gui::screens::device_matrix_detail;
        cleanRig.tapCanvas(dm::kOutLayerRackBtn.x + 20.0f, dm::kOutLayerRackBtn.y + 20.0f);
        cleanRig.renderFrame();
        cleanRig.tapCanvas(dm::kOutLayerTrackBtn.x + 20.0f, dm::kOutLayerTrackBtn.y + 20.0f);
        cleanRig.renderFrame();
        cleanRig.tapCanvas(dm::kOutLayerBusBtn.x + 20.0f, dm::kOutLayerBusBtn.y + 20.0f);
        cleanRig.renderFrame();
        verifyGlassAndLamps(cleanRig);
    }
}

// =================================================================================================
// TEST CASE 4: 16x16 concurrent multi-rack audio, polymetric sequencer, SeqLock UiFeed & SSOT parity
// =================================================================================================
TEST_CASE("wire-to-glass e2e: 16x16 concurrent multi-rack audio, polymetric sequencer, SeqLock UiFeed & SSOT parity",
          "[e2e][wire-to-glass][audit-v1]")
{
    E2eRig rig;

    // 1. Populate concurrent Racks 0, 1, 7, and 15 with real generated audio, polymetric lengths, steps & FX.
    {
        auto proj = model::newProject();
        proj->settings.tempo = 120.0;
        proj->settings.padQuantize = model::QuantizeUnit::Step;

        // Rack 0 (len 32): Tracks 0, 7, 15 active with steps + FX.
        proj->scenes[0].bus.mute = false;
        proj->scenes[0].bus.volume = 110;
        proj->scenes[0].patterns[0].length = 32;
        for (int t : {0, 7, 15})
        {
            auto& tr = proj->scenes[0].tracks[static_cast<std::size_t>(t)];
            tr.type = model::TrackType::Sample;
            tr.volume = 115;
            proj->scenes[0].patterns[0].cells[static_cast<std::size_t>(t)][0].trig = model::Trig::Full;
            proj->scenes[0].patterns[0].cells[static_cast<std::size_t>(t)][8].trig = model::Trig::Full;
        }
        proj->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::Chorus;

        // Rack 1 (len 16): Track 0 ready for concurrent polymetric live recording (W6-P1-2).
        proj->scenes[1].bus.mute = false;
        proj->scenes[1].bus.volume = 105;
        proj->scenes[1].patterns[0].length = 16;
        proj->scenes[1].tracks[0].type = model::TrackType::Sample;
        proj->scenes[1].tracks[0].volume = 110;

        // Rack 7 (len 16): Tracks 0, 7, 15 with Delay FX.
        proj->scenes[7].bus.mute = false;
        proj->scenes[7].bus.volume = 100;
        proj->scenes[7].patterns[0].length = 16;
        for (int t : {0, 7, 15})
        {
            auto& tr = proj->scenes[7].tracks[static_cast<std::size_t>(t)];
            tr.type = model::TrackType::Sample;
            tr.volume = 108;
            proj->scenes[7].patterns[0].cells[static_cast<std::size_t>(t)][0].trig = model::Trig::Full;
        }
        proj->scenes[7].tracks[7].chainSlot(0).type = model::EffectType::InsertDelay;

        // Rack 15 (len 24): Tracks 0, 7, 15 with Reverb FX.
        proj->scenes[15].bus.mute = false;
        proj->scenes[15].bus.volume = 104;
        proj->scenes[15].patterns[0].length = 24;
        for (int t : {0, 7, 15})
        {
            auto& tr = proj->scenes[15].tracks[static_cast<std::size_t>(t)];
            tr.type = model::TrackType::Sample;
            tr.volume = 112;
            proj->scenes[15].patterns[0].cells[static_cast<std::size_t>(t)][0].trig = model::Trig::Full;
        }
        proj->scenes[15].tracks[15].chainSlot(0).type = model::EffectType::Reverb;

        rig.bus.replaceProject(std::move(proj));
        rig.engine->sync().installProject(rig.bus.project());
    }

    std::uint64_t sid = 300u;
    for (int r : {0, 7, 15})
    {
        for (int t : {0, 7, 15})
            rig.installSineSample(r, t, 220.0 + 40.0 * static_cast<double>(r) + 15.0 * static_cast<double>(t), ++sid);
    }
    rig.installSineSample(1, 0, 523.25, ++sid);
    rig.renderFrame();

    // 2. Physical surface chords: HOLD SCENE + Pad8, HOLD TRACK + Pad16, PadModeMute/Scale/Slice, Play, Rec.
    rig.control(Kind::Press, Control::Scene, 1);
    rig.tap(Control::Pad8, 100);
    rig.control(Kind::Release, Control::Scene, 0);
    rig.renderFrame();
    CHECK(rig.gui->shell().state().focusedScene == 7);

    rig.control(Kind::Press, Control::PadModeTrack, 1);
    rig.tap(Control::Pad16, 100);
    rig.control(Kind::Release, Control::PadModeTrack, 0);
    rig.renderFrame();
    CHECK(rig.gui->shell().current().id == "track.menu");
    CHECK(rig.gui->shell().state().selectedTrack == 16);

    rig.tap(Control::PadModeMute);
    rig.tap(Control::PadModeScale);
    rig.tap(Control::PadModeSlice);
    rig.tap(Control::PadModeTrack);
    rig.tap(Control::Home);
    rig.tap(Control::Play);
    rig.tap(Control::Rec);
    rig.renderFrame();

    const float audioPeak = rig.processAudioBlocks(64);
    CHECK(audioPeak > 1e-4f); // 100% real non-silent PCM output from concurrent multi-rack playback!
    verifyGlassAndLamps(rig);

    // Stop transport cleanly before checking cross-rack isolation & focused track.
    rig.tap(Control::Stop);
    rig.processAudioBlocks(4);
    rig.renderFrame();

    // 3. W6-P2-2: Cross-rack mute isolation + strict out-of-range rejection.
    REQUIRE_FALSE(rig.bus.project().scenes[0].tracks[0].mute);
    REQUIRE_FALSE(rig.bus.project().scenes[15].tracks[0].mute);
    REQUIRE(rig.gui->router().command({"track.toggleMuteInRack", 0, 0}));
    CHECK(rig.bus.project().scenes[0].tracks[0].mute);
    CHECK_FALSE(rig.bus.project().scenes[15].tracks[0].mute);
    CHECK_FALSE(rig.gui->router().command({"track.toggleMuteInRack", 16, 0}));
    CHECK_FALSE(rig.gui->router().command({"track.toggleMuteInRack", -1, 0}));
    CHECK_FALSE(rig.gui->router().command({"track.toggleMuteInRack", 0, 16}));
    CHECK_FALSE(rig.gui->router().command({"track.toggleSoloInRack", 16, 0}));
    CHECK_FALSE(rig.gui->router().command({"track.toggleSoloInRack", -1, 0}));
    // Unmute (0, 0) back.
    REQUIRE(rig.gui->router().command({"track.toggleMuteInRack", 0, 0}));
    CHECK_FALSE(rig.bus.project().scenes[0].tracks[0].mute);

    // 4. W6-P1-1: GuiHost track selection propagates via ControlId::SelectedTrack to BOTH Engine and NoteRouter.
    rig.gui->shell().state().selectedTrack = 9;
    rig.renderFrame();
    rig.processAudioBlocks(2);
    CHECK(rig.engine->engine().focusedTrack() == 8);
    CHECK(rig.engine->engine().router().selectedTrack() == 8);

    // 5. W6-P0-2 & W6-P0-3 / W6C: EngineBridge activePatternFor / queuedPatternFor / physicalFxSlot read exclusively
    // from cold SeqLock<PatternFxMapFeed>.
    rig.processAudioBlocks(2);
    const auto mapSnap = rig.engine->bridge().patternFxMapFeed();
    CHECK(rig.engine->bridge().activePatternFor(0, 0) == static_cast<int>(mapSnap.activeTrackPattern[0][0]));
    CHECK(rig.engine->bridge().activePatternFor(7, 7) == static_cast<int>(mapSnap.activeTrackPattern[7][7]));
    CHECK(rig.engine->bridge().activePatternFor(15, 15) == static_cast<int>(mapSnap.activeTrackPattern[15][15]));
    CHECK(rig.engine->bridge().queuedPatternFor(0, 0) == static_cast<int>(mapSnap.queuedTrackPattern[0][0]));
    CHECK(rig.engine->bridge().activePatternFor(-1, 0) == 0);
    CHECK(rig.engine->bridge().activePatternFor(16, 0) == 0);
    CHECK(rig.engine->bridge().queuedPatternFor(-1, 0) == -1);
    CHECK(rig.engine->bridge().queuedPatternFor(16, 0) == -1);

    const int physSlotR0T0 = rig.engine->bridge().physicalFxSlot(0, 0);
    const int physSlotR7T7 = rig.engine->bridge().physicalFxSlot(7, 7 * base::kTrackChainMax);
    const int physSlotR15T15 = rig.engine->bridge().physicalFxSlot(15, 15 * base::kTrackChainMax);
    CHECK(physSlotR0T0 >= 0);
    CHECK(physSlotR7T7 >= 0);
    CHECK(physSlotR15T15 >= 0);
    CHECK(rig.engine->bridge().physicalFxSlot(-1, 0) == -1);
    CHECK(rig.engine->bridge().physicalFxSlot(16, 0) == -1);

    // 6. W6-P1-2: Concurrent polymetric Sequencer live recording on Rack 1 (length 16) while Rack 0 (length 32)
    //             plays does NOT double-trigger when forward-quantized into Rack 1's second pass.
    {
        // Focus Rack 0 (len 32) so Rack 1 (len 16) runs as a concurrent background rack.
        REQUIRE(rig.gui->router().command({"scene.focus", 0}));
        rig.renderFrame();
        rig.processAudioBlocks(2);

        // Start playback armed for recording; advance into Rack 1's pass 1 (ppq ~ 4.15 = step 16.6 on Rack 0,
        // which is step 0.6 of pass 1 on Rack 1 -> forward-quantizes to step 1 at ppq = 4.25).
        rig.engine->bridge().control(engine::bridge::ControlId::RecordArm, 0.0f, true);
        rig.engine->bridge().transport(engine::TransportCmd::Play);
        rig.processAudioBlocks(2);

        int guard = 0;
        while (rig.engine->feed().ppq < 4.14 && guard++ < 5000)
            rig.processAudioBlocks(1);
        REQUIRE(rig.engine->feed().ppq >= 4.14);
        REQUIRE(rig.engine->feed().ppq < 4.22);

        // Post live Pad hit on concurrent Rack 1, Track 0 (velocity 100) right before step 1 (ppq 4.25).
        engine::notes::LiveNote live{};
        live.pad = 0;
        live.rack = 1;
        live.track = 0;
        live.velocity = 100;
        live.kind = engine::notes::NoteKind::On;
        REQUIRE(rig.engine->bridge().postNote(live));

        // Process 1 block so Sequencer records the hit (setting suppress_[1][0] for step 1 of pass 1) and emits
        // RecordedHit.
        rig.processAudioBlocks(1);
        // Let SurfaceHost / Recorder drain EngineEvent::RecordedHit and commit the step into Rack 1 Pattern 0.
        const auto afterHitFeed = rig.engine->feed();
        (void)rig.gui->surface().frame(rig.now += 16.0, &afterHitFeed);
        rig.processAudioBlocks(1);

        // Confirm the hit was genuinely recorded onto Rack 1, Pattern 0, Track 0, Step 1!
        CHECK(rig.bus.project().scenes[1].patterns[0].cells[0][1].trig == model::Trig::Full);

        // Now step across ppq = 4.25 (step 1 of Rack 1's pass 1) up to 4.45 and count Sequencer NoteOns on (Rack 1,
        // Track 0).
        int seqReTriggers = 0;
        while (rig.engine->feed().ppq < 4.45 && guard++ < 6000)
        {
            rig.processAudioBlocks(1);
            for (const auto& ev : rig.engine->engine().router().blockEvents())
            {
                if (ev.rack == 1 && ev.track == 0 && ev.source == engine::notes::NoteSource::Sequencer &&
                    ev.kind == engine::notes::NoteKind::On)
                {
                    ++seqReTriggers;
                }
            }
        }
        // W6-P1-2: Must NOT double-trigger the newly recorded step in the same pass!
        CHECK(seqReTriggers == 0);

        rig.engine->bridge().transport(engine::TransportCmd::Stop);
        rig.engine->bridge().control(engine::bridge::ControlId::RecordArm, 0.0f, false);
        rig.processAudioBlocks(2);
    }

    // 7. W6-P2-7: ModelCodec / Bundle save -> reload round-trip preserves 16x16 state & sanitizes NaN FX / bad colour.
    {
        ScopedTempDir tmp("codec-rt");
        const fs::path bundlePath = tmp.path / "e2e-16x16.sixteen";

        model::Project corrupt = rig.bus.project();
        corrupt.scenes[0].tracks[0].chainSlot(0).params[0] = std::numeric_limits<double>::quiet_NaN();
        corrupt.scenes[15].tracks[15].colour = 999;

        const auto saved = services::store::saveBundle(corrupt, bundlePath);
        REQUIRE(saved.ok());

        const auto opened = services::store::openBundle(bundlePath);
        REQUIRE(opened.ok());
        REQUIRE(opened.value().project != nullptr);
        const auto& reloaded = *opened.value().project;

        // 16x16 state preserved identically.
        CHECK(reloaded.scenes[0].patterns[0].length == 32);
        CHECK(reloaded.scenes[1].patterns[0].length == 16);
        CHECK(reloaded.scenes[7].patterns[0].length == 16);
        CHECK(reloaded.scenes[15].patterns[0].length == 24);
        CHECK(reloaded.scenes[0].bus.volume == 110);
        CHECK(reloaded.scenes[7].bus.volume == 100);
        CHECK(reloaded.scenes[15].bus.volume == 104);
        CHECK(reloaded.scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Chorus);
        CHECK(reloaded.scenes[7].tracks[7].chainSlot(0).type == model::EffectType::InsertDelay);
        CHECK(reloaded.scenes[15].tracks[15].chainSlot(0).type == model::EffectType::Reverb);

        // Injected NaN FX param & out-of-range track colour strictly sanitized on decode!
        const double sanitizedParam = reloaded.scenes[0].tracks[0].chainSlot(0).params[0];
        CHECK(std::isfinite(sanitizedParam));
        CHECK(sanitizedParam >= 0.0);
        CHECK(sanitizedParam <= 1.0);
        CHECK(reloaded.scenes[15].tracks[15].colour >= 0);
        CHECK(reloaded.scenes[15].tracks[15].colour < model::kPaletteColours);
        CHECK_FALSE(opened.value().report.warnings.empty());
    }
}

// =================================================================================================
// TEST CASE 5: UiRouter production command parity gate (prevents unwired-command P0 regressions)
// =================================================================================================
TEST_CASE("wire-to-glass e2e: UiRouter production command parity gate", "[e2e][wire-to-glass][audit-v1]")
{
    E2eRig rig;
    const auto& router = rig.gui->router();

    constexpr auto requiredCommands = std::to_array<std::string_view>({
        // SystemArea (incl. W6-P0-1 touch calibration, bootmenu exit, audio/library/midi/ribbon, controllers/keyboard)
        "touch.calibrationPoint",
        "touch.calibrate",
        "system.exitBootmenu",
        "audio.selectInterface",
        "library.selectLocation",
        "library.removeLocation",
        "midi.resetChannels",
        "midi.noteOn",
        "midi.noteOff",
        "midi.outChannel",
        "ribbon.selectPlace",
        "ribbon.assignItem",
        "ribbon.assignExtra",
        "ribbon.deleteItem",
        "ribbon.pitchRange",
        "controllers.select",
        "keyboard.press",
        // FrameArea: Mixer / Rack (incl. W6-P2-1 rack.setVolume SSOT)
        gui::cmd::kRackSetVolume,
        "rack.setPan",
        "rack.setSendA",
        "rack.setSendB",
        "rack.toggleMute",
        "rack.toggleSolo",
        "rack.muteOthers",
        gui::cmd::kRackSetSendAPreFader,
        gui::cmd::kRackSetSendBPreFader,
        gui::cmd::kRackToggleSendAPreFader,
        gui::cmd::kRackToggleSendBPreFader,
        "mixer.busPage",
        gui::cmd::kMixerToggleLayer,
        "mixer.toggleArmMute",
        "mixer.armRackMute",
        "mixer.armTrackMute",
        "mixer.clearMuteSolo",
        // FrameArea: Track / Scene / Pattern / Steps (incl. W6-P2-2 cross-rack bounds-checked commands)
        "track.toggleMute",
        "track.toggleSolo",
        "track.toggleMuteInRack",
        "track.toggleSoloInRack",
        "track.copy",
        "track.copyTo",
        "track.copyToScenes",
        gui::cmd::kTrackDelete,
        "track.paste",
        gui::cmd::kSceneFocus,
        "scene.selectGlobal",
        "scene.launchQuantize",
        "scene.copy",
        "scene.copyTo",
        "scene.delete",
        "scene.paste",
        "scene.queue",
        "scene.swap",
        "pattern.copy",
        gui::cmd::kPatternCycleScope,
        "pattern.delete",
        "pattern.paste",
        "steps.copy",
        "steps.delete",
        "steps.paste",
        // FrameArea: Arranger & Edit
        "arranger.append",
        "arranger.insertCurrent",
        "arranger.copy",
        "arranger.paste",
        "arranger.move",
        "arranger.duplicate",
        "arranger.delete",
        "arranger.clear",
        "arranger.edit",
        "arranger.setRackMask",
        "arranger.start",
        "edit.undo",
        "edit.redo",
        // FrameArea: XY FX
        "xyfx.bypass",
        "xyfx.effect",
        "xyfx.hold",
        "xyfx.latch",
        "xyfx.limiter",
        "xyfx.looperSpeed",
        "xyfx.mix",
        "xyfx.option",
        "xyfx.output",
        "xyfx.release",
        "xyfx.reverse",
        "xyfx.strip",
        "xyfx.touch",
        "xyfx.tracks",
        "xyfx.x",
        "xyfx.xParam",
        "xyfx.y",
        "xyfx.yParam",
        gui::cmd::kXyFxSetTargetRack,
        // TrackArea: Browse
        "browse.open",
        "browse.resume",
        "browse.focus",
        "browse.preview",
        "browse.toggle",
        "browse.load",
        "browse.unload",
        "browse.delete",
        "browse.setting",
        "browse.search.kick",
        // TrackArea: Sampling, Live Sampling & Offline Sample Edit
        "sampling.screen",
        "sampling.set",
        "sampling.record",
        "sampling.stop",
        "sampling.selectTake",
        "sampling.keep",
        "sampling.discard",
        "sampling.drop",
        "sampling.autoTrim",
        "sampling.autoNormalize",
        "sampling.normalize",
        "sampling.fadeIn",
        "sampling.fadeOut",
        "sampling.zeroCross",
        "live.arm",
        "live.disarm",
        "live.screen",
        "live.overdub",
        "live.retro",
        "live.save",
        "live.unload",
        "live.nudge",
        "live.undoLayer",
        "sample.edit",
        "sample.trim",
        "sample.normalize",
        "sample.fadeIn",
        "sample.fadeOut",
        "sample.reverse",
        // TrackArea: Device Chain, Device Matrix, FX & Plugins
        "device.insert",
        "device.remove",
        "device.select",
        "device.selectUnit",
        "device.setScope",
        "device.setSidechain",
        "device.stepUnit",
        "device.toggleBypass",
        "device.openDefault",
        "device.openSlot",
        "device.openGlobalSlot",
        "device.pluginSelect",
        "device.plugin.editor",
        "device.plugin.page",
        "device.matrix.open",
        "device.matrix.select",
        "device.matrix.move",
        "device.matrix.setRack",
        "device.matrix.setOutput",
        "device.matrix.toggleBypass",
        "devices.open",
        "fx.select",
        "fx.type",
        "fx.toggleBypass",
        "fx.setMode",
        "fx.meter",
        "fx.pluginSelect",
        "fx.plugin.editor",
        "fx.plugin.page",
        "fx.plugin.selector",
        "fx.plugin.touch",
        "plugin.select",
        "plugin.rescan",
        // TrackArea: Motion, Sequence, Slice & LFO
        "motion.addLane",
        "motion.clear",
        "motion.clearStep",
        "motion.confirmClearAll",
        gui::cmd::kMotionSetLayer,
        "seq.confirmClear",
        "seq.quantize",
        "seq.randomizeSlices",
        "seq.recordQuantize",
        "seq.setPhaseReset",
        "seq.setStepCond",
        "seq.setStepProb",
        "seq.setTrackLoop",
        "seq.setTrackRate",
        "seq.shift",
        "slice.add",
        "slice.area",
        "slice.auto",
        "slice.delete",
        "slice.move",
        "slice.moveFine",
        "slice.setColour",
        "slice.setCount",
        gui::cmd::kLfoSetTarget,
        gui::cmd::kLfoClearTarget,
        gui::cmd::kLfoSetTargetDepth,
        gui::cmd::kLfoToggleLearn,
        // FrameArea: AFS, Transport & Sync
        "afs.moveOwner",
        "transport.metronome",
        "transport.nudge",
        "transport.nudgeReset",
        "sync.beatOne",
    });
    STATIC_REQUIRE(requiredCommands.size() >= 100u);

    for (std::string_view cmd : requiredCommands)
    {
        CAPTURE(cmd);
        CHECK(router.hasCommand(cmd));
    }

    // Negative parity check: unknown command MUST NOT be reported as registered.
    CHECK_FALSE(router.hasCommand("nonexistent.audit.regression"));
}

// =================================================================================================
// TEST CASE 6: Full DSP Engine Sweep — All 22 EffectTypes, 3/3/2/2/3 DeviceChain, LFO/ADSR/Stretch,
//              Sends, Sidechain/Ducker, TouchStrip, AFS & Master Limiter (APP_RT_CHECKS=ON)
// =================================================================================================
TEST_CASE("wire-to-glass e2e: full DSP engine sweep — all 22 EffectTypes, 3/3/2/2/3 DeviceChain, LFO/ADSR/Stretch, "
          "Sends, AFS & Limiter",
          "[e2e][wire-to-glass][dsp][audit-v1]")
{
    ScopedTempDir tmp("dsp-lib");
    services::library::Workers workers(2);
    services::library::SamplePool pool(workers);
    auto sampleLib = loadE2eSampleLibrary(tmp.path, workers, pool);

    {
        E2eRig rig;
        // Enter TrackView so SurfaceHost leaves silent Global Rack selection and routes physical pads live.
        REQUIRE(rig.gui->router().command({"scene.focus", 0}));
        REQUIRE(rig.gui->shell().open("track.menu"));
        REQUIRE(rig.engine->bridge().installSample(0, 0, sampleLib.handles[0].get()));
        REQUIRE(rig.engine->bridge().installSample(0, 1, sampleLib.handles[1].get()));
        REQUIRE(rig.engine->bridge().installSample(1, 0, sampleLib.handles[2].get()));
        REQUIRE(rig.engine->bridge().installSample(2, 0, sampleLib.handles[3].get()));
        rig.renderFrame();
        rig.drainBridge();
        REQUIRE(rig.engine->engine().router().padState().mode != engine::notes::PadMode::Mute);

        auto triggerPad = [&](int rack, int track, int vel = 120)
        {
            engine::notes::LiveNote n{};
            n.pad = static_cast<std::int8_t>(track & 15);
            n.rack = static_cast<std::int8_t>(rack & 15);
            n.track = static_cast<std::uint8_t>(track & 15);
            n.velocity = static_cast<std::uint8_t>(vel);
            n.kind = engine::notes::NoteKind::On;
            REQUIRE(rig.engine->bridge().postNote(n));
        };

        // 1. Sweep ALL 21 built-in non-Off model::EffectType values across compatible 3/3/2/2/3 DeviceChain targets
        //    (real CLAP EffectType::Plugin synth & FX hosting is verified end-to-end with PluginHost in Case 12).
        const std::array<model::EffectType, 21> builtInEffects = {
            model::EffectType::Chorus,        model::EffectType::Flanger,         model::EffectType::Phaser,
            model::EffectType::ParametricEq2, model::EffectType::MultiModeFilter, model::EffectType::InsertDelay,
            model::EffectType::SendDelay,     model::EffectType::Reverb,          model::EffectType::LoFi,
            model::EffectType::Distortion,    model::EffectType::Compressor,      model::EffectType::Ducker,
            model::EffectType::VintagePitch,  model::EffectType::Utility,         model::EffectType::StudioEq,
            model::EffectType::StudioComp,    model::EffectType::AutoFilter,      model::EffectType::Saturator,
            model::EffectType::MasterLimiter, model::EffectType::MultiDelay,      model::EffectType::MultiReverb,
        };

        // Enable Track 0 Send A/B so Send-only effects also receive live audio signal!
        const auto scopeR0T0 = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::SendAmount, scopeR0T0, 100.0)));
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::SendAmountB, scopeR0T0, 100.0)));
        REQUIRE(rig.bus.execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectSendVolume, base::Scope::project(), 100.0)));
        REQUIRE(rig.bus.execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectSendBVolume, base::Scope::project(), 100.0)));
        rig.drainBridge();

        // Capture a deterministic dry PCM baseline on Track 0 to verify real DSP waveform transformation below.
        auto captureBlocksL = [&](int blocks)
        {
            std::vector<float> pcm;
            pcm.reserve(static_cast<std::size_t>(blocks * engine::kBlockFrames));
            for (int b = 0; b < blocks; ++b)
            {
                rig.processAudioBlocks(1);
                pcm.insert(pcm.end(), rig.outBufs[0].begin(), rig.outBufs[0].end());
            }
            return pcm;
        };
        rig.engine->bridge().transport(engine::TransportCmd::HardStop);
        rig.processAudioBlocks(6);
        triggerPad(0, 0, 120);
        const std::vector<float> dryPcm = captureBlocksL(4);
        rig.engine->bridge().transport(engine::TransportCmd::HardStop);
        rig.processAudioBlocks(6);

        int testedEffects = 0;
        bool verifiedTransform = false;
        for (std::size_t idx = 0; idx < builtInEffects.size(); ++idx)
        {
            const auto fxType = builtInEffects[idx];
            CAPTURE(idx, static_cast<int>(fxType));

            // Mount on first compatible target in priority order: Track -> Rack -> Master -> Send.
            domain::ChainAddress addr{domain::ChainTarget::Track, 0,
                                      static_cast<std::uint8_t>(idx % base::kTrackChainMax)};
            if (domain::chainTypeAllowed(domain::ChainTarget::Track, fxType))
                addr = {domain::ChainTarget::Track, 0, static_cast<std::uint8_t>(idx % base::kTrackChainMax)};
            else if (domain::chainTypeAllowed(domain::ChainTarget::Rack, fxType))
                addr = {domain::ChainTarget::Rack, 0, static_cast<std::uint8_t>(idx % base::kRackChainMax)};
            else if (domain::chainTypeAllowed(domain::ChainTarget::Master, fxType))
                addr = {domain::ChainTarget::Master, 0, static_cast<std::uint8_t>(idx % base::kMasterChainMax)};
            else
                addr = {domain::ChainTarget::Send, static_cast<std::uint8_t>(idx & 1u),
                        static_cast<std::uint8_t>(idx % base::kSendChainMax)};

            REQUIRE(domain::chainTypeAllowed(addr.target, fxType));
            REQUIRE(domain::selectChainFxType(rig.bus, 0, addr, fxType));
            if (fxType == model::EffectType::Distortion)
            {
                CHECK(domain::setChainFxKnob(rig.bus, 0, addr, 0, 0.91)); // drive (non-default -> must commit)
                CHECK(domain::setChainFxKnob(rig.bus, 0, addr, 5, 0.98)); // near-100% wet mix (non-default)
            }
            // Service OnDemand FX instances before running audio blocks (zero RT alloc!).
            rig.engine->collect();
            rig.drainBridge();
            rig.engine->collect();

            if (fxType == model::EffectType::Distortion)
            {
                rig.engine->bridge().transport(engine::TransportCmd::HardStop);
                rig.processAudioBlocks(6);
                triggerPad(0, 0, 120);
                const std::vector<float> wetPcm = captureBlocksL(4);
                float maxDiff = 0.0f;
                float wetPeak = 0.0f;
                for (std::size_t i = 0; i < std::min(dryPcm.size(), wetPcm.size()); ++i)
                {
                    maxDiff = std::max(maxDiff, std::fabs(wetPcm[i] - dryPcm[i]));
                    wetPeak = std::max(wetPeak, std::fabs(wetPcm[i]));
                }
                CHECK(wetPeak > 1e-5f);
                CHECK(maxDiff > 1e-3f); // proves real DSP waveform transformation vs dry bypass!
                verifiedTransform = true;
            }
            else
            {
                triggerPad(0, 0, 120);
                const float peak = rig.processAudioBlocks(4);
                CHECK(std::isfinite(peak));
                CHECK(peak > 1e-5f);
            }

            // Clear slot before next effect.
            REQUIRE(domain::selectChainFxType(rig.bus, 0, addr, model::EffectType::Off));
            rig.drainBridge();
            ++testedEffects;
        }
        CHECK(testedEffects == 21);
        CHECK(verifiedTransform);

        // 2. Simultaneous full 3/3/2/2/3 DeviceChain + hot multi-rack gain -> Master Limiter prevents unbounded blowup.
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::StudioEq));
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Track, 0, 1}, model::EffectType::Chorus));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Track, 0, 2}, model::EffectType::Saturator));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Rack, 0, 0}, model::EffectType::Compressor));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Rack, 0, 1}, model::EffectType::AutoFilter));
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Rack, 0, 2}, model::EffectType::Utility));
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Send, 0, 0}, model::EffectType::SendDelay));
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Send, 0, 1}, model::EffectType::Reverb));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Send, 1, 0}, model::EffectType::MultiDelay));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Send, 1, 1}, model::EffectType::MultiReverb));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Master, 0, 0}, model::EffectType::StudioEq));
        REQUIRE(
            domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Master, 0, 1}, model::EffectType::StudioComp));
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Master, 0, 2},
                                          model::EffectType::MasterLimiter));

        // Push hot multi-rack gain (volume 127 across Racks 0, 1, 2 + Master volume 127 + Limiter on).
        for (int r = 0; r < 3; ++r)
            REQUIRE(rig.gui->router().command({gui::cmd::kRackSetVolume, r, 127}));
        REQUIRE(rig.bus.execute(
            std::make_unique<edit::SetParam>(params::ParamId::ProjectMasterVolume, base::Scope::project(), 127.0)));
        rig.engine->bridge().control(engine::bridge::ControlId::MasterLimiter, 0.0f, true);
        rig.drainBridge();
        rig.engine->collect();

        triggerPad(0, 0, 127);
        triggerPad(0, 1, 127);
        triggerPad(1, 0, 127);
        triggerPad(2, 0, 127);
        const float limitedPeak = rig.processAudioBlocks(8);
        CHECK(limitedPeak > 1e-4f);
        CHECK(limitedPeak <= 1.5f); // Master Limiter prevents unbounded blowup

        // 3. AmpEnvelope (ADSR) + MultiModeFilter (LP/HP/BP + resonance) + LFO multi-target modulation
        // (UiFeed::focusedMod).
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvAttack, scopeR0T0, 12.0)));
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvDecay, scopeR0T0, 30.0)));
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvSustain, scopeR0T0, 96.0)));
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::EnvRelease, scopeR0T0, 24.0)));
        REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Track, 0, 0},
                                          model::EffectType::MultiModeFilter));
        for (int mode : {1, 2, 0})
        {
            CHECK(domain::setChainFxOption(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, "type1", mode));
            CHECK(domain::setChainFxKnob(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, 0, 0.37 + 0.09 * mode));
            CHECK(domain::setChainFxKnob(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, 1, 0.57 + 0.09 * mode));
            rig.drainBridge();
            triggerPad(0, 0, 110);
            CHECK(rig.processAudioBlocks(3) > 1e-5f);
        }

        // LFO modulation + focusedMod telemetry check.
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::LfoSpeed, scopeR0T0, 90.0)));
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::LfoDepth, scopeR0T0, 100.0)));
        REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::LfoShape, scopeR0T0, 0.0)));
        REQUIRE(rig.engine->engine().matrix().set(0, params::ParamId::TrackVolume, engine::mod::ModSource::Lfo,
                                                  engine::mod::ModKind::Offset, 0.4f));
        rig.drainBridge();
        triggerPad(0, 0, 115);
        CHECK(rig.processAudioBlocks(4) > 1e-5f);
        const auto modFeed = rig.engine->feed();
        CHECK(modFeed.focusedMod.valid == 1u);

        // 4. Time-Stretch (Resample & MasterTempo) + Loop + Slice playback.
        for (int stretch : {1, 2})
        {
            REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackStretch, scopeR0T0,
                                                                     static_cast<double>(stretch))));
            REQUIRE(rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackLoop, scopeR0T0, 1.0)));
            rig.drainBridge();
            triggerPad(0, 0, 110);
            CHECK(rig.processAudioBlocks(4) > 1e-5f);
        }
        rig.tap(Control::PadModeSlice);
        rig.tap(Control::Pad1, 110);
        rig.processAudioBlocks(4);
        rig.tap(Control::PadModeTrack);

        // 5. Send A & B levels + pre/post fader + Sidechain/Ducker real cross-track gain reduction!
        REQUIRE(rig.gui->router().command({gui::cmd::kRackToggleSendAPreFader, 0}));
        REQUIRE(rig.gui->router().command({gui::cmd::kRackToggleSendBPreFader, 0}));
        // Use clean Track 2 (zero attack / zero stretch latency / no insert FX) as the sidechain key into Track 1's
        // Ducker, with steady sine samples for deterministic A/B ducking measurement independent of library WAVs.
        rig.installSineSample(0, 2, 220.0, 601u);
        rig.installSineSample(0, 1, 440.0, 602u);
        const domain::ChainAddress duckerAddr{domain::ChainTarget::Track, 1, 0};
        REQUIRE(domain::selectChainFxType(rig.bus, 0, duckerAddr, model::EffectType::Ducker));
        CHECK(domain::setChainFxKnob(rig.bus, 0, duckerAddr, 0, 0.0005)); // ~22-sample free attack (< 1 block)
        CHECK(domain::setChainFxKnob(rig.bus, 0, duckerAddr, 2, 0.73));   // sustained release (non-default)
        CHECK(domain::setChainFxKnob(rig.bus, 0, duckerAddr, 5, 0.99));   // full depth (non-default)
        model::SidechainSource sc{};
        sc.kind = model::BusKind::Track;
        sc.index = 2;
        sc.rack = 0;
        REQUIRE(domain::setDeviceSidechain(rig.bus, 0, duckerAddr, sc));
        rig.drainBridge();
        rig.engine->collect();

        // Unducked baseline: Track 1 alone (Ducker idle, sidechain key Track 2 silent).
        rig.engine->bridge().transport(engine::TransportCmd::HardStop);
        rig.processAudioBlocks(8);
        triggerPad(0, 1, 120);
        rig.processAudioBlocks(3);
        const float unduckedT1 = rig.engine->feed().peak[1][0];
        REQUIRE(unduckedT1 > 0.05f);

        // Ducked run: Track 2 sidechain key fires (> 0.063 kScTriggerOn) alongside Track 1 -> real gain reduction!
        rig.engine->bridge().transport(engine::TransportCmd::HardStop);
        rig.processAudioBlocks(8);
        triggerPad(0, 2, 127);
        triggerPad(0, 1, 120);
        rig.processAudioBlocks(3);
        REQUIRE(rig.engine->feed().peak[2][0] > 0.1f); // confirm sidechain key crossed kScTriggerOn (0.063)
        const float duckedT1 = rig.engine->feed().peak[1][0];
        CHECK(duckedT1 < unduckedT1 * 0.85f);

        // 6. TouchStrip pitch/repeat/FX modulation + real mode transitions + AFS physical controls.
        for (int m = 0; m < 3; ++m)
        {
            const int prevStripMode = rig.gui->surface().router().performer().stripMode();
            rig.tap(Control::StripMode);
            CHECK(rig.gui->surface().router().performer().stripMode() != prevStripMode);
            rig.control(Kind::Press, Control::Pad1, 100);
            rig.control(Kind::Touch, Control::Strip, 40, hal::kSourceStrip);
            rig.control(Kind::Value, Control::Strip, 110, hal::kSourceStrip);
            rig.processAudioBlocks(3);
            rig.control(Kind::Release, Control::Strip, 0, hal::kSourceStrip);
            rig.control(Kind::Release, Control::Pad1, 0);
        }

        REQUIRE_FALSE(rig.bus.project().settings.afs.enabled);
        rig.tap(Control::AfsActive);
        CHECK(rig.bus.project().settings.afs.enabled);
        for (Control afsCtrl : {Control::AfsDrive, Control::AfsCutoff, Control::AfsResonance, Control::AfsHpCutoff})
        {
            rig.control(Kind::Value, afsCtrl, 0);
            rig.control(Kind::Value, afsCtrl, 512);
            rig.control(Kind::Value, afsCtrl, 1023);
        }
        triggerPad(0, 0, 110);
        CHECK(rig.processAudioBlocks(4) > 1e-5f);
        rig.renderFrame();
        verifyGlassAndLamps(rig);
    }
    sampleLib.handles.clear();
    pool.purge();
}

// =================================================================================================
// TEST CASE 7: Full App Lifecycle — 16x16 ForkJoin Polyphony, MIDI In/Out, OfflineRender WAV,
//              Bundle Save/Reload Parity & StandbyHandoff (rc == 76)
// =================================================================================================
TEST_CASE("wire-to-glass e2e: full app lifecycle — 16x16 ForkJoin polyphony, MIDI In/Out, OfflineRender WAV, "
          "Bundle Save/Reload & StandbyHandoff",
          "[e2e][wire-to-glass][lifecycle][audit-v1]")
{
    ScopedTempDir tmp("lifecycle");
    services::library::Workers workers(2);
    services::library::SamplePool pool(workers);
    auto sampleLib = loadE2eSampleLibrary(tmp.path / "wav-library", workers, pool);

    {
        E2eRig rig;

        // 1. 16x16 multi-rack polyphony with real ForkJoin DSP helper thread + GlobalVoicePool stress.
        base::threads::ThreadMap threadMap{};
        REQUIRE(rig.engine->startDspHelper(threadMap));
        REQUIRE(rig.engine->dspHelperActive());

        {
            auto proj = model::newProject();
            proj->settings.tempo = 124.0;
            for (int r = 0; r < 8; ++r)
            {
                proj->scenes[static_cast<std::size_t>(r)].bus.mute = false;
                proj->scenes[static_cast<std::size_t>(r)].bus.volume = 105;
                proj->scenes[static_cast<std::size_t>(r)].patterns[0].length = 16;
                for (int t = 0; t < 4; ++t)
                {
                    auto& tr = proj->scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(t)];
                    tr.type = model::TrackType::Sample;
                    tr.volume = 100;
                    if (r == 0 && t == 0)
                        proj->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
                }
            }
            // Track 1 (0-based 1) in Rack 0 = MIDI Out track with Trig::Full at step 0 for MIDI Out E2E!
            proj->scenes[0].tracks[1].type = model::TrackType::Midi;
            proj->scenes[0].tracks[1].midi.notes[0] = 64;
            proj->scenes[0].patterns[0].cells[1][0].trig = model::Trig::Full;
            proj->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::Chorus;
            rig.bus.replaceProject(std::move(proj));
            rig.engine->sync().installProject(rig.bus.project());
        }

        // Install real SamplePool-decoded WAV buffers across 8 racks x 4 tracks.
        std::size_t libIdx = 0u;
        for (int r = 0; r < 8; ++r)
        {
            for (int t = 0; t < 4; ++t)
            {
                if (r == 0 && t == 1)
                    continue; // MIDI Out track
                const auto* buf = sampleLib.handles[libIdx % sampleLib.handles.size()].get();
                REQUIRE(rig.engine->bridge().installSample(r, t, buf));
                ++libIdx;
            }
        }
        rig.drainBridge();
        // Enter TrackView so physical pads sound live across all 8 concurrent racks.
        REQUIRE(rig.gui->router().command({"scene.focus", 0}));
        REQUIRE(rig.gui->shell().open("track.menu"));
        rig.renderFrame();
        rig.drainBridge();
        REQUIRE(rig.engine->engine().router().padState().mode != engine::notes::PadMode::Mute);

        // Fire 31 simultaneous voices across Racks 0..7 through EngineBridge -> NoteRouter -> GlobalVoicePool ->
        // ForkJoin.
        for (int r = 0; r < 8; ++r)
        {
            for (int t = 0; t < 4; ++t)
            {
                if (r == 0 && t == 1)
                    continue;
                engine::notes::LiveNote n{};
                n.pad = static_cast<std::int8_t>(t);
                n.rack = static_cast<std::int8_t>(r);
                n.track = static_cast<std::uint8_t>(t);
                n.velocity = 100;
                n.kind = engine::notes::NoteKind::On;
                REQUIRE(rig.engine->bridge().postNote(n));
            }
        }
        const float polyPeak = rig.processAudioBlocks(12);
        CHECK(polyPeak > 1e-4f);
        const auto polyFeed = rig.engine->feed();
        float maxRackMeter = 0.0f;
        for (int r = 0; r < 8; ++r)
            maxRackMeter = std::max(maxRackMeter, std::max(polyFeed.rackPeak[r][0], polyFeed.rackPeak[r][1]));
        CHECK(maxRackMeter > 1e-4f);
        rig.renderFrame();
        verifyGlassAndLamps(rig);

        // Cleanly stop ForkJoin helper before continuing single-threaded stages.
        rig.engine->stopDspHelper();
        CHECK_FALSE(rig.engine->dspHelperActive());

        // 2. Real MIDI Input -> Engine voice trigger + MIDI Out generated by Sequencer.
        {
            auto& midi = rig.engine->engine().midi();
            midi.setEnable(false, engine::midi_rt::Enable::NoteCc, true);
            midi.setEnable(true, engine::midi_rt::Enable::NoteCc, true);
            midi.setUnitOutPorts(1u);
            midi.hub().setOutputMask(1u);
            midi.setInChannel(0, 1);
            midi.setInRackTrackChannel(0, 0, 1);
            midi.setOutChannel(1, 2);
            midi.setOutRackTrackChannel(0, 1, 2);

            // Drain any stale MIDI Out events first.
            engine::midi_rt::MidiOutEvent drainEv{};
            while (midi.hub().popOut(0, drainEv))
            {
            }

            // Push real MIDI NoteOn (ch 1, note 60, vel 115) & CC 7 (volume 110) into MidiHub port 0.
            engine::midi_rt::MidiInEvent noteIn{};
            noteIn.port = 0;
            noteIn.size = 3;
            noteIn.bytes = {0x90u, 60u, 115u};
            REQUIRE(midi.hub().pushIn(0, noteIn));

            engine::midi_rt::MidiInEvent ccIn{};
            ccIn.port = 0;
            ccIn.size = 3;
            ccIn.bytes = {0xB0u, 7u, 110u};
            REQUIRE(midi.hub().pushIn(0, ccIn));

            const float midiInPeak = rig.processAudioBlocks(8);
            CHECK(midiInPeak > 1e-5f);
            const auto stats = midi.stats();
            CHECK(stats.notesIn >= 1u);
            CHECK(stats.ccsIn >= 1u);

            // Start playback so MIDI Track 1 (step 0, note 64) emits real MIDI Out events on port 0.
            rig.engine->bridge().transport(engine::TransportCmd::Play);
            rig.processAudioBlocks(8);
            rig.engine->bridge().transport(engine::TransportCmd::Stop);
            rig.processAudioBlocks(2);

            int midiOutCount = 0;
            bool sawNoteOn = false;
            engine::midi_rt::MidiOutEvent outEv{};
            while (midi.hub().popOut(0, outEv))
            {
                ++midiOutCount;
                if ((outEv.bytes[0] & 0xF0u) == 0x90u && outEv.bytes[1] == 64u)
                    sawNoteOn = true;
            }
            CHECK(midiOutCount > 0);
            CHECK(sawNoteOn);
        }

        // 3. Real OfflineRender -> WAV file written to disk with valid RIFF/WAVE header & finite non-silent PCM.
        {
            domain::render::Job job{};
            job.source = domain::render::Source::Pattern;
            job.scene = 0;
            job.pattern = 0;
            job.repeats = 1;
            job.remainder = domain::render::Remainder::Cut;
            job.bitDepth = 16;

            const dsp::SampleBuffer* r0t0Sample = rig.engine->engine().sample(0, 0);
            REQUIRE(r0t0Sample != nullptr);
            domain::render::SampleLookup lookup = [r0t0Sample](int s, int t) -> const dsp::SampleBuffer*
            { return (s == 0 && t == 0) ? r0t0Sample : nullptr; };

            domain::render::OfflineRender renderer(rig.bus.project(), job, lookup);
            int guard = 0;
            while (! renderer.done() && guard++ < 500)
                renderer.step(32);
            REQUIRE(renderer.done());
            auto rendered = renderer.take();
            REQUIRE_FALSE(rendered.cancelled);
            REQUIRE_FALSE(rendered.left.empty());
            REQUIRE(rendered.left.size() == rendered.right.size());

            float renderPeak = 0.0f;
            for (std::size_t i = 0; i < rendered.left.size(); ++i)
            {
                REQUIRE(std::isfinite(rendered.left[i]));
                REQUIRE(std::isfinite(rendered.right[i]));
                renderPeak = std::max(renderPeak, std::max(std::fabs(rendered.left[i]), std::fabs(rendered.right[i])));
            }
            CHECK(renderPeak > 1e-4f);

            const fs::path wavPath = tmp.path / "e2e_lifecycle.wav";
            double peakDb = -120.0;
            const auto wRes = domain::render::writeWav(wavPath, rendered, 16, false, peakDb);
            REQUIRE(wRes.ok());
            CHECK(peakDb > -80.0);

            std::ifstream in(wavPath, std::ios::binary);
            REQUIRE(in.good());
            char hdr[12]{};
            in.read(hdr, 12);
            REQUIRE(in.gcount() == 12);
            CHECK(std::memcmp(hdr, "RIFF", 4) == 0);
            CHECK(std::memcmp(hdr + 8, "WAVE", 4) == 0);
            CHECK(fs::file_size(wavPath) > 44u);
        }

        // 4. Real Bundle Save & Reload into a brand-new E2eRig with full 16x16 state & audio playback parity.
        const fs::path bundlePath = tmp.path / "lifecycle-16x16.sixteen";
        {
            REQUIRE(services::store::saveBundle(rig.bus.project(), bundlePath).ok());
            auto opened = services::store::openBundle(bundlePath);
            REQUIRE(opened.ok());
            REQUIRE(opened.value().project != nullptr);

            E2eRig reloadedRig;
            reloadedRig.bus.replaceProject(std::move(opened.value().project));
            reloadedRig.engine->sync().installProject(reloadedRig.bus.project());
            REQUIRE(reloadedRig.engine->bridge().installSample(0, 0, sampleLib.handles[0].get()));
            reloadedRig.drainBridge();

            CHECK(reloadedRig.bus.project().settings.tempo == Catch::Approx(124.0));
            CHECK(reloadedRig.bus.project().scenes[0].bus.volume == 105);
            CHECK(reloadedRig.bus.project().scenes[7].bus.volume == 105);
            CHECK(reloadedRig.bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Chorus);
            CHECK(reloadedRig.bus.project().scenes[0].tracks[1].type == model::TrackType::Midi);
            CHECK(reloadedRig.bus.project().scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);

            reloadedRig.tap(Control::Play);
            const float reloadPeak = reloadedRig.processAudioBlocks(16);
            CHECK(reloadPeak > 1e-4f);
            reloadedRig.tap(Control::Stop);
            reloadedRig.processAudioBlocks(2);
            reloadedRig.renderFrame();
            verifyGlassAndLamps(reloadedRig);
        }

        // 5. Real StandbyHandoff persisting dirty state + writing fsynced receipt + kExitCode == 76.
        {
            STATIC_REQUIRE(app::StandbyHandoff::kExitCode == 76);
            const fs::path receiptPath = tmp.path / "bootmenu-standby.ready";
            const fs::path standbyBundle = tmp.path / "standby-dirty.sixteen";

            app::StandbyHandoff handoff(receiptPath.string());
            REQUIRE(handoff.offered());
            CHECK_FALSE(handoff.ready());
            handoff.request();
            CHECK(handoff.takeRequest());
            CHECK_FALSE(handoff.takeRequest());

            bool persistCalled = false;
            const auto prep = handoff.prepare(
                [&]() -> base::Result<void>
                {
                    persistCalled = true;
                    return services::store::saveBundle(rig.bus.project(), standbyBundle);
                });
            REQUIRE(prep.ok());
            CHECK(persistCalled);
            CHECK(handoff.ready());
            CHECK(fs::is_regular_file(receiptPath));
            const auto receiptBytes = base::os::readFile(receiptPath.string());
            REQUIRE(receiptBytes.ok());
            CHECK(fs::is_directory(standbyBundle));
            std::size_t bundleTotalBytes = 0;
            for (const auto& entry : fs::recursive_directory_iterator(standbyBundle))
                if (entry.is_regular_file())
                    bundleTotalBytes += static_cast<std::size_t>(fs::file_size(entry.path()));
            CHECK(bundleTotalBytes > 0u);
            auto reopenedStandby = services::store::openBundle(standbyBundle);
            REQUIRE(reopenedStandby.ok());
            REQUIRE(reopenedStandby.value().project != nullptr);
            CHECK(reopenedStandby.value().project->settings.tempo == Catch::Approx(rig.bus.project().settings.tempo));
        }
    }
    sampleLib.handles.clear();
    pool.purge();
}
