#include "domain/Render.h"

#include "base/Log.h"
#include "base/rt/RealtimeContract.h"
#include "domain/Arrangement.h"
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "edit/ChangeSet.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/host/OfflinePlugins.h"
#include "plugin/host/PluginRef.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <system_error>

namespace domain::render
{
namespace
{
using engine::Engine;
namespace eb = engine::bridge;

std::size_t at(int i) noexcept
{
    return static_cast<std::size_t>(i);
}

engine::OutPort toOutPort(OutputBus bus) noexcept
{
    switch (bus)
    {
    case OutputBus::Main:
        return engine::OutPort::Main;
    case OutputBus::Out34:
        return engine::OutPort::Out34;
    case OutputBus::Out56:
        return engine::OutPort::Out56;
    case OutputBus::Out78:
        return engine::OutPort::Out78;
    }
    return engine::OutPort::Main;
}

constexpr float kSilence = 3.1622776e-5f;               // −90 dBFS
constexpr double kNormalizeTarget = 0.8912509381337456; // −1 dBFS (REN-011)
constexpr int kSettleBlocks = 16; // the project's messages (≤ 512 a block) and sample swaps are in before PLAY

bool validBitDepth(int bitDepth) noexcept // lint-ok: bit depths, not track counts
{
    return bitDepth == 16 || bitDepth == 24 || bitDepth == 32; // lint-ok: bit depths
}

double tempoOf(const model::Project& p, int scene) noexcept
{
    if (scene >= 0 && scene < base::kScenes)
    {
        const auto& sc = p.scenes[static_cast<std::size_t>(scene)];
        if (sc.bus.launchMode == model::LaunchMode::Exclusive && sc.bpm.has_value())
        {
            const double b = *sc.bpm;
            if (std::isfinite(b) && b > 0.0 && b < 1000.0)
                return b;
        }
    }
    return p.settings.tempo;
}

std::int64_t framesOf(double sixteenths, double bpm, double rate) noexcept
{
    return static_cast<std::int64_t>(std::llround(sixteenths * 15.0 / std::max(bpm, 1.0) * rate)); // 1/16 = 15/bpm s
}

// The scenes the job plays (bit s): its own, or the arrangement's rows'.
std::uint32_t scenesOf(const model::Project& p, const Job& job) noexcept
{
    if (job.source != Source::Arrangement)
        return 1u << (job.scene & (base::kScenes - 1));
    std::uint32_t m = 0;
    for (const auto& row : p.arrangement.sections)
        m |= (1u << (row.scene & (base::kScenes - 1))) | row.rackMask;
    return m;
}

void clearTrackChain(model::Track& tr) noexcept
{
    for (int u = 0; u < model::Track::chainSlotCount(); ++u)
        tr.chainSlot(u) = {};
}

void clearRackBusChain(model::RackBus& bus) noexcept
{
    for (int u = 0; u < model::RackBus::chainSlotCount(); ++u)
        bus.chainSlot(u) = {};
}

void put16(std::vector<std::byte>& b, std::uint32_t v)
{
    b.push_back(static_cast<std::byte>(v & 0xFFu));
    b.push_back(static_cast<std::byte>((v >> 8) & 0xFFu));
}
void put32(std::vector<std::byte>& b, std::uint32_t v)
{
    put16(b, v & 0xFFFFu);
    put16(b, v >> 16);
}
void tag(std::vector<std::byte>& b, const char (&t)[5])
{
    for (int i = 0; i < 4; ++i) // lint-ok: a RIFF tag has four characters
        b.push_back(static_cast<std::byte>(t[i]));
}

// Where a plug-in sits, as the render's report names it (1-based).
std::string placeOf(int scene, int track, int fxSlot)
{
    static constexpr const char* kSlots[] = {"FX1", "FX2", "SEND FX", "MASTER FX"};
    std::string w = "scene " + std::to_string(scene + 1);
    if (fxSlot < 2)
        w += " track " + std::to_string(track + 1);
    if (fxSlot >= 0)
        w += std::string(" ") + kSlots[std::clamp(fxSlot, 0, 3)];
    return w;
}

std::string placeOf(int scene, const ChainAddress& addr)
{
    std::string w = "scene " + std::to_string(scene + 1);
    const int unit = static_cast<int>(addr.unitIndex) + 1;
    switch (addr.target)
    {
    case ChainTarget::Track:
        w += " track " + std::to_string(static_cast<int>(addr.busIndex) + 1) + " FX" + std::to_string(unit);
        break;
    case ChainTarget::Rack:
        w += " rack " + std::to_string(static_cast<int>(addr.busIndex) + 1) + " FX" + std::to_string(unit);
        break;
    case ChainTarget::Send:
        w += unit == 1 ? " SEND FX" : " SEND FX" + std::to_string(unit);
        break;
    case ChainTarget::Master:
        w += unit == 1 ? " MASTER FX" : " MASTER FX" + std::to_string(unit);
        break;
    }
    return w;
}
} // namespace

// The project as the job hears it.
std::unique_ptr<model::Project> prepareProject(const model::Project& source, const Job& job)
{
    auto p = std::make_unique<model::Project>(source);
    const int s = job.scene & (base::kScenes - 1);
    p->settings.currentScene = s;
    p->settings.currentPattern = job.pattern & (base::kPatterns - 1);
    p->settings.playArrangement = job.source == Source::Arrangement;
    if (job.source != Source::Arrangement)
        p->settings.tempo = tempoOf(source, s); // the scene's BPM from the first block on

    const std::uint32_t activeScenes = scenesOf(*p, job);
    for (int sc = 0; sc < base::kScenes; ++sc)
    {
        if (((activeScenes >> sc) & 1u) != 0)
            continue;
        // Clear unused scenes' FX chains so they cannot exhaust the 64-chain sparse pool before target scenes allocate.
        auto& unused = p->scenes[at(sc)];
        for (auto& tr : unused.tracks)
            clearTrackChain(tr);
        clearRackBusChain(unused.bus);
    }

    if (job.source == Source::Track)
    {
        auto& scene = p->scenes[at(s)];
        const int keep = job.track & (base::kTracks - 1);
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& tr = scene.tracks[at(t)];
            tr.solo = false;
            tr.mute = t != keep;
            if (t == keep)
            {
                tr.send.amount = 0;                      // no send A FX on a direct stem
                tr.send.amountB = 0;                     // no send B FX on a direct stem
                tr.output = model::OutputAssign::Master; // single-track stems always tap on Main
            }
            else
            {
                clearTrackChain(tr);
            }
        }
        for (auto& pat : scene.patterns)
            for (int t = 0; t < base::kTracks; ++t)
            {
                pat.trackSolos[at(t)] = false;
                pat.trackMutes[at(t)] = t != keep;
            }
        for (int u = 0; u < p->sendChainCount(); ++u)
            p->sendChainSlot(u) = {};
        for (int u = 0; u < p->sendBChainCount(); ++u)
            p->sendBChainSlot(u) = {};
        for (int u = 0; u < p->masterChainCount(); ++u)
            p->masterChainSlot(u) = {};
        for (int sc = 0; sc < base::kScenes; ++sc)
        {
            auto& bus = p->scenes[at(sc)].bus;
            bus.sendA = 0;
            bus.sendB = 0;
            clearRackBusChain(bus);
        }
    }
    return p;
}

struct OfflineRender::Rig
{
    std::unique_ptr<Engine> engine;
    std::unique_ptr<eb::EngineBridge> bridge;
    std::unique_ptr<EngineSync> sync;
    std::unique_ptr<plugin::host::OfflinePlugins> plugins; // the job's CLAP instances (null = none hosted)
    std::unique_ptr<model::Project> project;
    std::vector<std::vector<float>> bufs;
    std::array<float*, Engine::kOutputs> out{};
    std::array<const float*, Engine::kInputs> in{};
    std::vector<float> silence;
    std::uint64_t blocks = 0;
    std::size_t setupDrains = 0;
    std::size_t peakSetupQueued = 0;

    ~Rig()
    {
        sync.reset();
        bridge.reset();  // the engine is not running: frees what it holds (its plug-in references too)
        plugins.reset(); // the last references: each instance is stopped (if processing), deactivated, destroyed here
        engine.reset();
    }

    void block()
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = Engine::kInputs;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt; // the plug-ins' audio thread for this block (offline: they may allocate)
            engine->process(io);
        }
        ++blocks;
        if (plugins) // between blocks: their main-thread work, on the render's clock
            plugins->idle(static_cast<std::uint32_t>(static_cast<double>(blocks * engine::kBlockFrames) * 1000.0 /
                                                     engine->sampleRate()));
    }

    void drainSetup()
    {
        const std::size_t queued = bridge->queuedApprox();
        if (queued == 0)
            return;
        ++setupDrains;
        peakSetupQueued = std::max(peakSetupQueued, queued);
        while (bridge->queuedApprox() > 0)
        {
            bridge->drain(*engine);
            bridge->collect();
        }
    }
};

OfflineRender::OfflineRender(const model::Project& project, const Job& job, const SampleLookup& samples,
                             const Plugins& plugins)
    : rig_(std::make_unique<Rig>()), job_(job)
{
    auto& r = *rig_;
    r.project = prepareProject(project, job);
    r.engine = std::make_unique<Engine>();
    engine::EngineConfig cfg;
    cfg.topology.outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Out34) |
                           engine::bit(engine::OutPort::Out56) | engine::bit(engine::OutPort::Out78);
    // EngineSync::installProject prefetches used FX and kSettleBlocks drains collect() before Play, avoiding >110 MiB
    // unused AllTypes slots.
    cfg.fxInstances = ::fx::Instances::OnDemand;
    cfg.measureBlockCycles = false; // deterministic offline render: never feed host wall-clock timing to DSP governor
    r.engine->prepare(cfg);
    r.engine->sequencer().setRenderSeed(0x53503136u, true);
    r.bridge = std::make_unique<eb::EngineBridge>(*r.engine);
    r.sync = std::make_unique<EngineSync>(*r.bridge, r.engine->fx());
    r.bufs.assign(Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    for (int c = 0; c < Engine::kOutputs; ++c)
        r.out[at(c)] = r.bufs[at(c)].data();
    r.silence.assign(engine::kBlockFrames, 0.0f);
    for (auto& i : r.in)
        i = r.silence.data();
    if (samples)
        r.sync->setSampleHook([&r, samples](const model::Project&, int s, int t)
                              { r.bridge->installSample(s, t, samples(s, t)); });
    r.sync->installProject(*r.project, [&r] { r.drainSetup(); });
    hostPlugins(plugins);
    r.drainSetup();
    setupDrains_ = r.setupDrains;
    peakSetupQueued_ = r.peakSetupQueued;

    const auto& p = *r.project;
    out_.sampleRate = r.engine->sampleRate();
    if (job.source == Source::Arrangement)
    {
        eb::SwitchMsg m;
        m.op = eb::SwitchOp::ArrangerStart;
        m.value = 0;
        r.bridge->post(m);
        for (const auto& row : p.arrangement.sections)
            out_.sixteenths += static_cast<double>(arrangement::length16(p, row));
    }
    else
    {
        eb::SwitchMsg m;
        m.op = eb::SwitchOp::Request;
        m.scene = static_cast<std::uint8_t>(job.scene & (base::kScenes - 1));
        m.pattern = static_cast<std::uint8_t>(job.pattern & (base::kPatterns - 1));
        r.bridge->post(m);
        const auto& pat = p.scenes[at(m.scene)].patterns[at(m.pattern)];
        out_.sixteenths =
            static_cast<double>(std::max(job.repeats, 1)) * std::clamp(pat.length, 1, base::kStepsPerPattern);
        nominal_ = framesOf(out_.sixteenths, p.settings.tempo, out_.sampleRate);
    }
}

OfflineRender::~OfflineRender() = default;

void OfflineRender::hostPlugins(const Plugins& with)
{
    auto& r = *rig_;
    const auto& p = *r.project;
    if (with.registry != nullptr)
        r.plugins = std::make_unique<plugin::host::OfflinePlugins>(*with.registry, *r.bridge, r.engine->sampleRate());
    const int keep = job_.source == Source::Track ? (job_.track & (base::kTracks - 1)) : -1; // a stem: its track only
    // A slot's state: a state that cannot be read leaves the plug-in its defaults, as the live host does.
    const auto stateOf = [&](const plugin::host::PluginRef& ref, const std::string& where)
    {
        std::vector<std::byte> bytes;
        if (ref.stateFile.empty())
            return bytes;
        auto st = with.state ? with.state(ref.stateFile)
                             : base::Result<std::vector<std::byte>>::failure("The plug-in state is missing");
        if (st)
            bytes = std::move(st.value());
        else
            APP_LOG_WARN("render", "%s %s: %s (%s): defaults", where.c_str(), ref.pluginId.c_str(),
                         st.error().message.c_str(), ref.stateFile.c_str());
        return bytes;
    };
    // One slot: its binary, its state, then `add`; one that cannot be hosted is reported.
    const auto host = [&](const plugin::host::PluginRef& ref, const std::string& where, const auto& add)
    {
        base::Result<void> added = base::Result<void>::failure("Plug-ins are not available here");
        if (r.plugins != nullptr)
        {
            auto path = with.binary ? with.binary(ref)
                                    : base::Result<std::string>::failure("The plug-in is not installed", ref.pluginId);
            added = path ? add(path.value(), stateOf(ref, where)) : base::Result<void>(path.error());
        }
        if (r.bridge->queuedApprox() >= eb::EngineBridge::kMaxPerBlock)
            r.drainSetup();
        if (added)
            return;
        out_.missing.push_back(where + " " + ref.pluginId + ": " + added.error().message);
        APP_LOG_WARN("render", "%s: rendered as missing", out_.missing.back().c_str());
    };
    const auto hostFxSlot = [&](int s, int e, const ChainAddress& addr)
    {
        const auto& fx = chainSlotOf(p, s, addr);
        if (fx.type != model::EffectType::Plugin || fx.plugin.id.empty())
            return;
        plugin::host::PluginRef ref;
        ref.pluginId = fx.plugin.id;
        ref.pathHint = fx.plugin.path;
        ref.stateFile = fx.plugin.state;
        ref.presetRef = fx.plugin.preset;
        host(ref, placeOf(s, addr), [&](const std::string& path, const std::vector<std::byte>& state)
             { return r.plugins->addEffect(s, e, path, ref.pluginId, state, ref.presetRef); });
    };
    const std::uint32_t scenes = scenesOf(p, job_);
    for (int s = 0; s < base::kScenes; ++s)
    {
        if (((scenes >> s) & 1u) == 0)
            continue;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& tr = p.scenes[at(s)].tracks[at(t)];
            if (tr.type != model::TrackType::Plugin || tr.plugin.id.empty() || (keep >= 0 && t != keep))
                continue;
            plugin::host::PluginRef ref;
            ref.pluginId = tr.plugin.id;
            ref.stateFile = tr.plugin.state;
            ref.presetRef = tr.plugin.preset;
            ref.bypass = tr.plugin.bypass;
            host(ref, placeOf(s, t, -1), [&](const std::string& path, const std::vector<std::byte>& state)
                 { return r.plugins->addInstrument(s, t, path, ref.pluginId, state, ref.bypass, ref.presetRef); });
        }
        // Per-scene Track inserts only (RackBus, Send A/B, and Master are shared across scenes and hosted once below).
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (keep >= 0 && t != keep)
                continue;
            for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
            {
                const int e = engine::fxbank::insertSlot(t, u);
                hostFxSlot(s, e, fromGlobalFxSlot(e));
            }
        }
    }
    if (keep < 0)
    {
        for (int rb = 0; rb < base::kRackBuses; ++rb)
        {
            if (((scenes >> rb) & 1u) == 0)
                continue;
            for (int u = 0; u < engine::fxbank::kRackUnits; ++u)
            {
                const int e = engine::fxbank::rackSlot(rb, u);
                hostFxSlot(rb, e, fromGlobalFxSlot(e));
            }
        }
        const int globalScene = ((scenes & (1u << p.settings.currentScene)) != 0)
                                    ? p.settings.currentScene
                                    : (scenes != 0 ? static_cast<int>(std::countr_zero(scenes)) : 0);
        for (int e = engine::fxbank::kSendASlotBase; e < engine::fxbank::kFxSlots; ++e)
            hostFxSlot(globalScene, e, fromGlobalFxSlot(e));
    }
}

bool OfflineRender::step(int blocks)
{
    if (done_ || ! rig_)
        return false;
    auto& r = *rig_;
    for (int k = 0; k < blocks && ! done_; ++k)
    {
        if (cancelled_)
        {
            out_.cancelled = true;
            done_ = true;
            break;
        }
        if (settle_ < kSettleBlocks)
        {
            r.block(); // stopped: the messages and sample swaps land, nothing is recorded
            r.bridge->collect();
            if (++settle_ == kSettleBlocks)
                r.bridge->transport(engine::TransportCmd::Play);
            continue;
        }
        if (! tail_ && nominal_ > 0 && frames_ + engine::kBlockFrames > nominal_ && job_.remainder != Remainder::Cut)
        {
            r.bridge->transport(engine::TransportCmd::Pause); // nothing new starts in the block holding the end
            tail_ = true;
        }
        r.block();
        if ((frames_ / engine::kBlockFrames) % 16 == 0) // lint-ok: collect every 16 blocks, not a count
            r.bridge->collect();
        const int port =
            static_cast<int>(job_.source == Source::Track ? engine::OutPort::Main : toOutPort(job_.outputBus));
        const auto& l = r.bufs[at(2 * port)];
        const auto& rr = r.bufs[at(2 * port + 1)];
        out_.left.insert(out_.left.end(), l.begin(), l.end());
        out_.right.insert(out_.right.end(), rr.begin(), rr.end());
        frames_ += engine::kBlockFrames;
        started_ = true;

        if (job_.source == Source::Arrangement && nominal_ == 0)
        {
            const bool stopped = ! r.engine->transport().playing();
            if (stopped || static_cast<double>(frames_) >= kMaxSeconds * out_.sampleRate)
            {
                nominal_ = frames_;
                if (job_.remainder == Remainder::Cut)
                    finish();
                else
                    tail_ = true;
            }
            continue;
        }
        if (nominal_ > 0 && frames_ >= nominal_)
        {
            if (job_.remainder == Remainder::Cut)
            {
                finish();
                continue;
            }
            // The tail runs until the last 50 ms are below −90 dBFS (or the limit).
            tailFrames_ = frames_ - nominal_;
            const auto window = static_cast<std::int64_t>(0.05 * out_.sampleRate);
            bool quiet = frames_ - nominal_ >= window;
            for (std::int64_t i = std::max<std::int64_t>(nominal_, frames_ - window); quiet && i < frames_; ++i)
                quiet = std::fabs(out_.left[static_cast<std::size_t>(i)]) < kSilence &&
                        std::fabs(out_.right[static_cast<std::size_t>(i)]) < kSilence;
            if (quiet || static_cast<double>(tailFrames_) >= kMaxTailSeconds * out_.sampleRate)
                finish();
        }
    }
    if (done_)
        rig_.reset(); // the job ended (or was cancelled): the engine and its plug-ins go now
    return ! done_;
}

void OfflineRender::finish()
{
    done_ = true;
    const auto n = static_cast<std::size_t>(nominal_);
    out_.nominalFrames = nominal_;
    auto& L = out_.left;
    auto& R = out_.right;
    if (job_.remainder == Remainder::Cut || L.size() <= n)
    {
        L.resize(n, 0.0f);
        R.resize(n, 0.0f);
    }
    else if (job_.remainder == Remainder::Wrap && n > 0)
    {
        for (std::size_t i = n; i < L.size(); ++i)
        {
            L[(i - n) % n] += L[i];
            R[(i - n) % n] += R[i];
        }
        L.resize(n);
        R.resize(n);
    }
    else // LEAVE: up to the last sample above −90 dBFS
    {
        std::size_t end = L.size();
        while (end > n && std::fabs(L[end - 1]) < kSilence && std::fabs(R[end - 1]) < kSilence)
            --end;
        L.resize(end);
        R.resize(end);
    }
    const double seconds = static_cast<double>(nominal_) / out_.sampleRate;
    out_.bpm = seconds > 0 ? 240.0 * (out_.sixteenths / 16.0) / seconds : 0.0; // lint-ok: sixteenths per bar
}

float OfflineRender::fraction() const noexcept
{
    if (done_)
        return 1.0f;
    double total = static_cast<double>(nominal_);
    if (nominal_ == 0 && rig_) // a song: its rows at their tempo
    {
        const auto& p = *rig_->project;
        for (const auto& row : p.arrangement.sections)
            total += static_cast<double>(framesOf(static_cast<double>(arrangement::length16(p, row)),
                                                  row.bpm ? *row.bpm : p.settings.tempo, out_.sampleRate));
    }
    if (total <= 0)
        return 0.0f;
    return static_cast<float>(std::min(0.99, static_cast<double>(frames_) / total));
}

Rendered OfflineRender::take()
{
    return std::move(out_);
}

std::vector<std::byte> encodeWav(const Rendered& r, int bitDepth, bool normalize, double& peakDb)
{
    if (! validBitDepth(bitDepth))
    {
        peakDb = -120.0;
        return {};
    }
    const std::size_t n = std::min(r.left.size(), r.right.size());
    float peak = 0;
    for (std::size_t i = 0; i < n; ++i)
        peak = std::max({peak, std::fabs(r.left[i]), std::fabs(r.right[i])});
    const double gain = normalize && peak > 0 ? kNormalizeTarget / static_cast<double>(peak) : 1.0;
    const double written = static_cast<double>(peak) * gain;
    peakDb = written > 0 ? 20.0 * std::log10(written) : -120.0;

    const bool isFloat = bitDepth >= 32;                    // lint-ok: bit depths
    const int bytes = isFloat ? 4 : bitDepth == 16 ? 2 : 3; // lint-ok: bytes per sample of the bit depths
    const auto dataBytes = static_cast<std::uint32_t>(n * 2 * static_cast<std::size_t>(bytes));
    std::vector<std::byte> b;
    b.reserve(44 + dataBytes); // lint-ok: the canonical WAV header size
    tag(b, "RIFF");
    put32(b, 36 + dataBytes); // lint-ok: header bytes after the RIFF size
    tag(b, "WAVE");
    tag(b, "fmt ");
    put32(b, 16);                // lint-ok: the fmt chunk's size
    put16(b, isFloat ? 3u : 1u); // IEEE float / PCM
    put16(b, 2);                 // stereo
    const auto rate = static_cast<std::uint32_t>(std::lround(r.sampleRate));
    put32(b, rate);
    put32(b, rate * 2 * static_cast<std::uint32_t>(bytes));
    put16(b, static_cast<std::uint32_t>(2 * bytes));
    put16(b, static_cast<std::uint32_t>(isFloat ? 32 : bitDepth)); // lint-ok: bits per sample
    tag(b, "data");
    put32(b, dataBytes);
    const auto sample = [&](float v)
    {
        const double x = static_cast<double>(v) * gain;
        if (isFloat)
        {
            const float f = static_cast<float>(x);
            std::uint32_t u = 0;
            std::memcpy(&u, &f, sizeof u);
            put32(b, u);
            return;
        }
        const double full = bytes == 2 ? 32767.0 : 8388607.0;
        const auto q = static_cast<std::int32_t>(std::lround(std::clamp(x, -1.0, 1.0) * full));
        const auto u = static_cast<std::uint32_t>(q);
        b.push_back(static_cast<std::byte>(u & 0xFFu));
        b.push_back(static_cast<std::byte>((u >> 8) & 0xFFu));
        if (bytes == 3)
            b.push_back(static_cast<std::byte>((u >> 16) & 0xFFu)); // lint-ok: the third byte
    };
    for (std::size_t i = 0; i < n; ++i)
    {
        sample(r.left[i]);
        sample(r.right[i]);
    }
    return b;
}

base::Result<void> writeWav(const std::filesystem::path& file, const Rendered& r, int bitDepth, bool normalize,
                            double& peakDb)
{
    if (! validBitDepth(bitDepth))
    {
        peakDb = -120.0;
        return base::Result<void>::failure("Unsupported bit depth");
    }
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const auto bytes = encodeWav(r, bitDepth, normalize, peakDb);
    return services::store::AtomicWriter::writeFileAtomically(file, bytes);
}

std::filesystem::path fileFor(const std::filesystem::path& dir, std::string_view project, const Job& job)
{
    std::string stem = services::library::safeFileName(project.empty() ? std::string_view("Untitled") : project);
    char buf[48];
    if (job.source == Source::Arrangement)
        std::snprintf(buf, sizeof buf, "_ARR");
    else if (job.source == Source::Track)
        std::snprintf(buf, sizeof buf, "_%02d_%02d_T%02d", job.scene + 1, job.pattern + 1, job.track + 1);
    else
        std::snprintf(buf, sizeof buf, "_%02d_%02d", job.scene + 1, job.pattern + 1);
    stem += buf;
    if (job.source != Source::Track)
    {
        switch (job.outputBus)
        {
        case OutputBus::Main:
            break;
        case OutputBus::Out34:
            stem += "_OUT34";
            break;
        case OutputBus::Out56:
            stem += "_OUT56";
            break;
        case OutputBus::Out78:
            stem += "_OUT78";
            break;
        }
    }
    std::error_code ec;
    for (int n = 1; n < 1000; ++n) // lint-ok: file index bound, not a track count
    {
        auto f = dir / (stem + "_" + std::to_string(n) + ".wav");
        if (! std::filesystem::exists(f, ec))
            return f;
    }
    return dir / (stem + "_1000.wav");
}

namespace
{
// The sample pool, replaced whole (its own inverse holds the pool before): a project-wide sample change.
class SetPool final : public edit::Command
{
public:
    explicit SetPool(std::vector<model::SampleRef> pool) : Command(edit::CommandKind::Other), pool_(std::move(pool)) {}
    std::string_view label() const override { return "SAMPLE POOL"; }
    void apply(model::Project& p) override { p.samples = pool_; }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetPool>(before.samples);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{edit::Structure::Sample, base::Scope::project(), {}});
    }
    std::size_t sizeBytes() const override
    {
        std::size_t n = sizeof(*this);
        for (const auto& r : pool_)
            n += sizeof(r) + r.id.size() + r.path.size() + r.name.size();
        return n;
    }

private:
    std::vector<model::SampleRef> pool_;
};
} // namespace

std::vector<int> freeTracks(const model::Project& p, int scene)
{
    std::vector<int> out;
    if (scene < 0 || scene >= base::kScenes)
        return out;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& tr = p.scenes[at(scene)].tracks[at(t)];
        if (tr.type == model::TrackType::Sample && tr.playback.sample.empty())
            out.push_back(t);
    }
    return out;
}

std::unique_ptr<edit::Command> placeOnTracks(const model::Project& p, int scene,
                                             const std::vector<model::SampleRef>& refs)
{
    const auto free = freeTracks(p, scene);
    if (refs.empty() || free.size() < refs.size())
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("RENDER TO TRACK");
    auto pool = p.samples;
    for (const auto& r : refs)
        if (p.sample(r.id) == nullptr &&
            std::none_of(pool.begin(), pool.end(), [&](const auto& x) { return x.id == r.id; }))
            pool.push_back(r);
    if (pool != p.samples)
        g->add(std::make_unique<SetPool>(std::move(pool)));
    for (std::size_t i = 0; i < refs.size(); ++i)
    {
        const int t = free[i];
        auto next = std::make_unique<model::Track>(p.scenes[at(scene)].tracks[at(t)]);
        next->playback.sample = refs[i].id;
        g->add(edit::makeExchange("RENDER TO TRACK", edit::trackSlot(base::SceneIndex{scene}, base::TrackIndex{t}),
                                  std::move(next)));
    }
    return g;
}
} // namespace domain::render
