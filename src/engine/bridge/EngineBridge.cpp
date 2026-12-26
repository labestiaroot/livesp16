#include "engine/bridge/EngineBridge.h"

#include "base/rt/CaptureHub.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/ParamApply.h"
#include "engine/mod/StripPluginMod.h"
#include "engine/scene/SceneImage.h"

namespace engine::bridge
{
namespace
{
void drainThunk(void* user, Engine& e) noexcept
{
    static_cast<EngineBridge*>(user)->drain(e);
}

bool validScene(int s) noexcept
{
    return s >= 0 && s < kScenes;
}

bool dispatchLiveNote(Engine& e, notes::LiveNote& n) noexcept
{
    n.recordFrames = e.heardOffset(n.timeNs);
    if (! e.router().pushLive(n))
        return false;
    if (n.kind == notes::NoteKind::Pressure && n.pad >= 0 && n.pad < base::kPads)
        e.ribbon().onPadPressure(n.pad, n.velocity, e.router().padState());
    return true;
}
} // namespace

EngineBridge::EngineBridge(Engine& engine) noexcept : engine_(engine)
{
    unallocTrackSent_.fill(-1);
    engine_.setDrainHook(&drainThunk, this);
    mod::StripPlugModRegistry::registerBus(this, &engine_.stripModBus());
}

EngineBridge::~EngineBridge() // rt-ok: message thread (the engine is stopped)
{
    mod::StripPlugModRegistry::unregisterBus(this);
    engine_.setDrainHook(nullptr, nullptr);
    if (hasPending_)
        freeMsg(pending_.msg);
    // The audio thread was this queue's consumer; it is stopped, so the message thread drains what it left.
    msgs_.releaseOwnership();
    SeqMsg m;
    while (msgs_.pop(m))
        freeMsg(m.msg);
    auto drop = [](Held& h) noexcept
    {
        if (h.object != nullptr && h.destroy != nullptr)
            h.destroy(h.object);
        h = {};
    };
    // The engine's stages still point at what we hold: clear them first.
    for (int s = 0; s < kScenes; ++s)
        for (int p = 0; p < base::kPatterns; ++p)
        {
            engine_.sequencer().install(s, p, nullptr);
            engine_.motion().install(s, p, nullptr);
            drop(patterns_[static_cast<std::size_t>(s)][static_cast<std::size_t>(p)]);
            drop(motion_[static_cast<std::size_t>(s)][static_cast<std::size_t>(p)]);
        }
    for (int s = 0; s < kScenes; ++s)
        for (int t = 0; t < kTracks; ++t)
        {
            engine_.setSliceMap(s, t, nullptr);
            engine_.setInstrument(s, t, nullptr);
            drop(slices_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
            drop(instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
        }
    engine_.clearFxPlugins();
    for (auto& scene : fxPlugins_)
        for (auto& h : scene)
            drop(h);
    engine_.sampling().install(nullptr);
    engine_.setChainPlan(nullptr);
    engine_.setArrangementPlan(nullptr);
    drop(hub_);
    drop(chain_);
    drop(arrangement_);
    engine_.fx().devicePool().clear();
    retired_.collect(UINT64_MAX, 0);
}

bool EngineBridge::post(const EngineMsg& m) noexcept
{
    const std::uint64_t seq = postSeq_.fetch_add(1, std::memory_order_relaxed);
    if (msgs_.push(SeqMsg{m, seq}))
        return true;
    cmdDropped_.fetch_add(1, std::memory_order_relaxed);
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool EngineBridge::requestPatternForScope(model::PatternScope scope, int scene, int track, int pattern) noexcept
{
    SwitchMsg m;
    m.op = SwitchOp::RequestForScope;
    m.scene = static_cast<std::uint8_t>(scene & (kScenes - 1));
    m.pattern = static_cast<std::uint8_t>(pattern & (base::kPatterns - 1));
    m.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    m.scope = scope;
    return post(m);
}

bool EngineBridge::cancelPatternForScope(model::PatternScope scope, int scene, int track) noexcept
{
    SwitchMsg m;
    m.op = SwitchOp::CancelScope;
    m.scene = static_cast<std::uint8_t>(scene & (kScenes - 1));
    m.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    m.scope = scope;
    return post(m);
}

bool EngineBridge::setRackBus(int scene, int rack, const mix::RackBusParams& params) noexcept
{
    RackMsg m;
    m.op = RackOp::Params;
    m.scene = static_cast<std::uint8_t>(scene & (kScenes - 1));
    m.rack = static_cast<std::uint8_t>(rack & (kRackBuses - 1));
    m.volume = params.volume;
    m.send = params.send;
    m.sendB = params.sendB;
    m.outAssign = params.outAssign;
    m.pan = params.pan;
    m.mute = params.mute;
    m.solo = params.solo;
    m.sendAPreFader = params.sendAPreFader;
    m.sendBPreFader = params.sendBPreFader;
    return post(m);
}

bool EngineBridge::setTrackRackBus(int scene, int track, int rackBus) noexcept
{
    RackMsg m;
    m.op = RackOp::TrackAssign;
    m.scene = static_cast<std::uint8_t>(scene & (kScenes - 1));
    m.rack = static_cast<std::uint8_t>(track & (kTracks - 1));
    m.rackBus = static_cast<std::int8_t>((rackBus >= 0 && rackBus < kRackBuses) ? rackBus : -1);
    return post(m);
}

bool EngineBridge::setFxSidechain(int scene, int slot, model::SidechainSource source) noexcept
{
    if (slot < 0 || slot >= fxbank::kFxSlots)
        return false;
    const auto clamped = source.clamped();
    FxMsg m;
    m.op = FxOp::Sidechain;
    m.scene = static_cast<std::uint8_t>(scene & (kScenes - 1));
    m.slot = static_cast<std::uint8_t>(slot);
    m.scKind = static_cast<std::uint8_t>(clamped.kind);
    m.scIndex = clamped.index;
    m.scTap = static_cast<std::uint8_t>(clamped.tap);
    m.scRack = static_cast<std::int8_t>(clamped.rack);
    return post(m);
}

void EngineBridge::setArmedMutes(std::uint16_t rackMask,
                                 const std::array<std::uint16_t, base::kRacks>& trackMask) noexcept
{
    const std::uint64_t s = armedMutesSeq_.load(std::memory_order_relaxed);
    armedMutesSeq_.store(s + 1u, std::memory_order_relaxed); // odd: write in progress
    std::atomic_thread_fence(std::memory_order_release);
    armedRackMask_.store(rackMask, std::memory_order_relaxed);
    for (std::size_t r = 0; r < base::kRacks; ++r)
        armedTrackMask_[r].store(trackMask[r], std::memory_order_relaxed);
    armedMutesSeq_.store(s + 2u, std::memory_order_release); // even: published
}

void EngineBridge::setFocusedTrack(int track) noexcept
{
    engine_.setFocusedTrack(track);
}

PatternFxMapFeed EngineBridge::patternFxMapFeed() const noexcept
{
    return engine_.patternFxMapFeed();
}

int EngineBridge::activePatternFor(int scene, int track) const noexcept
{
    if (scene < 0 || scene >= base::kRacks || track < 0 || track >= base::kTracks)
        return 0;
    const auto map = engine_.patternFxMapFeed();
    return static_cast<int>(map.activeTrackPattern[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)]);
}

int EngineBridge::queuedPatternFor(int scene, int track) const noexcept
{
    if (scene < 0 || scene >= base::kRacks || track < 0 || track >= base::kTracks)
        return -1;
    const auto map = engine_.patternFxMapFeed();
    return static_cast<int>(map.queuedTrackPattern[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)]);
}

int EngineBridge::physicalFxSlot(int scene, int logicalSlot) const noexcept
{
    if (! validScene(scene) || logicalSlot < 0 || logicalSlot >= fxbank::kFxSlots)
        return -1;
    if (logicalSlot >= fxbank::kMasterSlotBase)
        return fxbank::kSparseMasterSlotBase + (logicalSlot - fxbank::kMasterSlotBase);
    if (logicalSlot >= fxbank::kSendASlotBase)
        return fxbank::kSparseSendASlotBase + (logicalSlot - fxbank::kSendASlotBase);
    if (logicalSlot >= fxbank::kRackSlotBase)
        return fxbank::kSparseRackSlotBase + (logicalSlot - fxbank::kRackSlotBase);
    const int track = logicalSlot / fxbank::kInsertUnits;
    const int unit = logicalSlot % fxbank::kInsertUnits;
    const auto map = engine_.patternFxMapFeed();
    const int chain = static_cast<int>(map.fxMap[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)]);
    return chain >= 0 ? fxbank::sparseInsertSlot(chain, unit) : -1;
}

bool EngineBridge::installRaw(InstallKind kind, int scene, int index, const void* object,
                              void (*destroy)(const void*) noexcept) noexcept
{
    const std::uint64_t seq = postSeq_.fetch_add(1, std::memory_order_relaxed);
    const InstallMsg m{kind,   static_cast<std::uint8_t>(scene), static_cast<std::uint8_t>(index), 0xFFFFu, object,
                       destroy};
    if (msgs_.push(SeqMsg{m, seq}))
        return true;
    installDropped_.fetch_add(1, std::memory_order_relaxed);
    dropped_.fetch_add(1, std::memory_order_relaxed);
    freeMsg(m);
    return false;
}

bool EngineBridge::installSample(int scene, int track, const dsp::SampleBuffer* buffer) noexcept
{
    if (buffer != nullptr)
        dsp::retain(buffer);
    return installRaw(InstallKind::Sample, scene, track, buffer, nullptr);
}

bool EngineBridge::installPreview(const dsp::SampleBuffer* buffer) noexcept
{
    if (buffer != nullptr)
        dsp::retain(buffer);
    return installRaw(InstallKind::Preview, 0, 0, buffer, nullptr);
}

std::size_t EngineBridge::collect() // rt-ok: message thread
{
    serviceFx();
    engine_.stretchBank().collect();
    const std::uint64_t b = block_.load(std::memory_order_acquire);
    return retired_.collect(b) + engine_.fx().devicePool().collect(b);
}

bool EngineBridge::selectStretchBackend(std::string_view backend) // rt-ok: message thread
{
    auto& bank = engine_.stretchBank();
    if (bank.selected() == backend)
        return true;
    return bank.select(backend);
}

void EngineBridge::refreshFxSent(int physSlot, std::uint64_t presentMask, int missing) noexcept
{
    auto& sent = fxSent_[static_cast<std::size_t>(physSlot)];
    if (sent.type < 0)
        return;
    const std::uint64_t handled = fxHandled_[static_cast<std::size_t>(physSlot)].load(std::memory_order_acquire);
    const bool arrived = sent.type < 64 && ((presentMask >> sent.type) & 1u) != 0;
    const bool superseded = missing >= 0 && missing != sent.type;
    if (handled >= sent.seq || arrived || superseded)
        sent = {};
}

bool EngineBridge::sendFxPhysical(int physSlot, int type) // rt-ok: message thread (allocates and prepares the instance)
{
    if (physSlot < 0 || physSlot >= fxbank::kSparseFxSlots)
        return false;
    auto e = engine_.fx().acquireInstancePhysical(physSlot, type);
    if (! e)
        return false;
    const std::uint64_t seq = fxSentCount_[static_cast<std::size_t>(physSlot)] + 1;
    auto destroy = [](const void* p) noexcept
    {
        delete static_cast<const ::fx::EffectBase*>(p); // rt-ok: message thread (collect)
    };
    const InstallMsg m{InstallKind::FxInstance,
                       0,
                       static_cast<std::uint8_t>(type),
                       static_cast<std::uint16_t>(physSlot),
                       e.release(),
                       destroy};
    const std::uint64_t postSeq = postSeq_.fetch_add(1, std::memory_order_relaxed);
    if (! msgs_.push(SeqMsg{m, postSeq}))
    {
        installDropped_.fetch_add(1, std::memory_order_relaxed);
        dropped_.fetch_add(1, std::memory_order_relaxed);
        freeMsg(m);
        return false;
    }
    fxSentCount_[static_cast<std::size_t>(physSlot)] = seq;
    fxSent_[static_cast<std::size_t>(physSlot)] = {type, block_.load(std::memory_order_acquire), seq};
    return true;
}

bool EngineBridge::prefetchFxPhysical(int physSlot, int type) // rt-ok: message thread
{
    if (physSlot < 0 || physSlot >= fxbank::kSparseFxSlots || type < 0 || type >= 64)
        return false;
    const auto& p = engine_.fx().physicalSlot(physSlot);
    if (p.instances() != ::fx::Instances::OnDemand || type >= p.typeCount() || ((p.presentMask() >> type) & 1u) != 0)
        return false;
    refreshFxSent(physSlot, p.presentMask(), p.missing());
    const auto& sent = fxSent_[static_cast<std::size_t>(physSlot)];
    if (sent.type == type && block_.load(std::memory_order_acquire) < sent.block + kFxResendBlocks)
        return false;
    return sendFxPhysical(physSlot, type);
}

bool EngineBridge::prefetchFxForRack(int rack, int slot, int type) // rt-ok: message thread
{
    if (slot < 0 || slot >= fxbank::kFxSlots || type < 0 || type >= 64)
        return false;
    if (slot >= fxbank::kRackSlotBase)
        return prefetchFxPhysical(fxbank::kSparseRackSlotBase + (slot - fxbank::kRackSlotBase), type);
    const int r = rack & (base::kRacks - 1);
    const int track = slot / fxbank::kInsertUnits;
    const int unit = slot % fxbank::kInsertUnits;
    const int phys = engine_.fx().insertSlotForRack(r, track, unit);
    const auto uIdx = static_cast<std::size_t>(r * fxbank::kInsertSlots + slot);
    if (phys >= 0)
    {
        unallocTrackSent_[uIdx] = -1;
        return prefetchFxPhysical(phys, type);
    }
    if (engine_.fx().instances() != ::fx::Instances::OnDemand)
        return false;
    if (unallocTrackSent_[uIdx] == static_cast<std::int8_t>(type))
        return false;
    auto e = engine_.fx().acquireInstance(slot, type);
    if (! e)
        return false;
    auto destroy = [](const void* p) noexcept
    {
        delete static_cast<const ::fx::EffectBase*>(p); // rt-ok: message thread (collect)
    };
    const std::uint16_t tag = static_cast<std::uint16_t>(0x8000u | (r << 8) | slot);
    const InstallMsg m{InstallKind::FxInstance, 0, static_cast<std::uint8_t>(type), tag, e.release(), destroy};
    const std::uint64_t postSeq = postSeq_.fetch_add(1, std::memory_order_relaxed);
    if (! msgs_.push(SeqMsg{m, postSeq}))
    {
        installDropped_.fetch_add(1, std::memory_order_relaxed);
        dropped_.fetch_add(1, std::memory_order_relaxed);
        freeMsg(m);
        return false;
    }
    unallocTrackSent_[uIdx] = static_cast<std::int8_t>(type);
    return true;
}

bool EngineBridge::prefetchFx(int slot, int type) // rt-ok: message thread
{
    return prefetchFxForRack(engine_.fx().focusedRack(), slot, type);
}

int EngineBridge::prefetchFxScene(const fxbank::FxSlotState& scene) // rt-ok: message thread
{
    int sent = 0;
    const int rack = scene.scene & (base::kRacks - 1);
    for (int s = 0; s < fxbank::kFxSlots; ++s)
    {
        const int t = scene.slot[static_cast<std::size_t>(s)].type;
        if (t >= 0)
            sent += prefetchFxForRack(rack, s, t) ? 1 : 0;
    }
    return sent;
}

int EngineBridge::serviceFx() // rt-ok: message thread
{
    int posted = 0;
    for (int p = 0; p < fxbank::kSparseFxSlots; ++p)
    {
        const auto& proc = engine_.fx().physicalSlot(p);
        if (proc.instances() != ::fx::Instances::OnDemand)
            continue;
        refreshFxSent(p, proc.presentMask(), proc.missing());
        const int want = proc.missing();
        if (want < 0)
            continue;
        posted += prefetchFxPhysical(p, want) ? 1 : 0;
    }
    return posted;
}

bool EngineBridge::postNote(const notes::LiveNote& n) noexcept
{
    const std::uint64_t seq = postSeq_.fetch_add(1, std::memory_order_relaxed);
    if (notes_.push(SeqNote{n, seq}))
        return true;
    noteDropped_.fetch_add(1, std::memory_order_relaxed);
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

void EngineBridge::freeMsg(const EngineMsg& m) noexcept
{
    if (const auto* i = std::get_if<InstallMsg>(&m))
    {
        if (i->kind == InstallKind::Sample || i->kind == InstallKind::Preview)
        {
            if (i->object != nullptr)
                dsp::release(static_cast<const dsp::SampleBuffer*>(i->object));
        }
        else if (i->object != nullptr && i->destroy != nullptr)
            i->destroy(i->object);
    }
}

// ---- audio thread ----

void EngineBridge::drainReleasedFx(Engine& e) noexcept
{
    const std::uint64_t b = block_.load(std::memory_order_relaxed);
    e.fx().retireReleased(b);
}

void EngineBridge::drain(Engine& e) noexcept
{
    block_.store(e.blocks(), std::memory_order_release);

    // D7: drain instances released on previous blocks before applying bursts, then again at exit.
    drainReleasedFx(e);

    // Chronological merge-drain of msgs_ and notes_ via postSeq_ (P2): same-block messages posted prior to a
    // pad/MIDI hit apply first, while pad/MIDI hits posted prior to a later state change still see their own state.
    int budget = kMaxPerBlock;
    int sceneInstallsApplied = 0;
    bool msgStalled = false;
    bool noteStalled = false;
    for (;;)
    {
        if (! hasPending_ && ! msgStalled && budget > 0)
            hasPending_ = msgs_.pop(pending_);
        if (! hasPendingNote_ && ! noteStalled)
            hasPendingNote_ = notes_.pop(pendingNote_);

        const bool canMsg = hasPending_ && ! msgStalled && budget > 0;
        const bool canNote = hasPendingNote_ && ! noteStalled;
        if (! canMsg && ! canNote)
            break;

        const bool runMsg = canMsg && (! canNote || static_cast<std::int64_t>(pending_.seq - pendingNote_.seq) <= 0);
        if (runMsg)
        {
            if (const auto* p = std::get_if<ParamMsg>(&pending_.msg)) [[likely]]
            {
                applied_.store(applied_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
                if (! applyParam(e, p->id, p->scope, p->value))
                    ignored_.store(ignored_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
                hasPending_ = false;
                --budget;
            }
            else
            {
                const auto* im = std::get_if<InstallMsg>(&pending_.msg);
                const bool isSceneInstall = im != nullptr && im->kind == InstallKind::Scene;
                if (isSceneInstall && e.transport().playing() && sceneInstallsApplied >= 2)
                {
                    deferred_.store(deferred_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
                    msgStalled = true;
                }
                else if (! apply(e, pending_.msg))
                {
                    deferred_.store(deferred_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
                    msgStalled = true;
                }
                else
                {
                    if (isSceneInstall)
                        ++sceneInstallsApplied;
                    hasPending_ = false;
                    --budget;
                }
            }
        }
        else
        {
            if (! dispatchLiveNote(e, pendingNote_.note))
            {
                deferred_.store(deferred_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
                noteStalled = true;
            }
            else
            {
                hasPendingNote_ = false;
            }
        }
    }

    const std::uint64_t armedSeq1 = armedMutesSeq_.load(std::memory_order_acquire);
    if (armedSeq1 != drainedArmedMutesSeq_ && (armedSeq1 & 1u) == 0u)
    {
        const std::uint16_t rMask = armedRackMask_.load(std::memory_order_relaxed);
        std::array<std::uint16_t, base::kRacks> tMask{};
        for (std::size_t r = 0; r < base::kRacks; ++r)
            tMask[r] = armedTrackMask_[r].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (armedMutesSeq_.load(std::memory_order_relaxed) == armedSeq1)
        {
            drainedArmedMutesSeq_ = armedSeq1;
            e.switcher().setArmedMutes(rMask, tMask);
        }
    }

    drainReleasedFx(e);
}

bool EngineBridge::apply(Engine& e, const EngineMsg& m) noexcept
{
    applied_.store(applied_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
    static_assert(std::variant_size_v<EngineMsg> == 9);
    if (const auto* p = std::get_if<ParamMsg>(&m))
    {
        if (! applyParam(e, p->id, p->scope, p->value))
            ignored_.store(ignored_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
        return true;
    }
    if (const auto* p = std::get_if<LfoDestMsg>(&m))
    {
        applyLfoTarget(e, *p);
        return true;
    }
    if (const auto* c = std::get_if<TransportCmd>(&m))
    {
        // Following a MIDI clock with IN START/STOP: only the clock's Start / Continue start the transport (the
        // domain shows PLAY armed, plan §9.3); STOP still stops it.
        if (e.midi().clockStarts() && (c->kind == TransportCmd::Play || c->kind == TransportCmd::Continue))
        {
            ignored_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        e.transport().command(*c);
        return true;
    }
    if (const auto* s = std::get_if<SwitchMsg>(&m))
    {
        applySwitch(e, *s);
        return true;
    }
    if (const auto* r = std::get_if<RackMsg>(&m))
    {
        applyRack(e, *r);
        return true;
    }
    if (const auto* f = std::get_if<FxMsg>(&m))
    {
        applyFx(e, *f);
        return true;
    }
    if (const auto* c = std::get_if<ControlMsg>(&m))
    {
        applyControl(e, *c);
        return true;
    }
    if (const auto* i = std::get_if<InstallMsg>(&m))
        return applyInstall(e, *i);
    if (const auto* rt = std::get_if<RibbonTargetMsg>(&m))
    {
        auto item = e.ribbon().item(rt->set, rt->place);
        item.plugKind = static_cast<mod::RibbonPlugKind>(rt->kind <= 3 ? rt->kind : 0);
        item.target = (item.plugKind == mod::RibbonPlugKind::Catalogue && rt->paramId >= 0 &&
                       rt->paramId < static_cast<int>(params::ParamId::Count_))
                          ? static_cast<params::ParamId>(rt->paramId)
                          : mod::kNoDest;
        item.clapId = rt->clapId;
        item.scope = rt->scope;
        item.ccNo = rt->ccNo;
        item.channel = rt->channel;
        item.flags = rt->flags;
        e.ribbon().setItem(rt->set, rt->place, item);
        return true;
    }
    return true;
}

bool EngineBridge::swapHeld(Held& slot, const InstallMsg& m) noexcept
{
    if (slot.object != nullptr && ! retired_.canRetire())
        return false;
    if (slot.object != nullptr)
        retired_.retire(slot.object, slot.destroy, block_.load(std::memory_order_relaxed));
    slot = {m.object, m.destroy};
    return true;
}

bool EngineBridge::applyInstall(Engine& e, const InstallMsg& m) noexcept
{
    const int s = m.scene;
    const int i = m.index;
    switch (m.kind)
    {
    case InstallKind::Scene:
    {
        if (! retired_.canRetire())
            return false;
        if (m.object != nullptr)
            e.installScene(*static_cast<const scene::SceneImage*>(m.object));
        retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed)); // copied: done with it
        return true;
    }
    case InstallKind::Pattern:
    case InstallKind::Motion:
    {
        if (! validScene(s) || i < 0 || i >= base::kPatterns)
        {
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
        const bool pattern = m.kind == InstallKind::Pattern;
        auto& slot = (pattern ? patterns_ : motion_)[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)];
        if (! swapHeld(slot, m))
            return false;
        if (pattern)
            e.sequencer().install(s, i, static_cast<const seq::PatternData*>(m.object));
        else
            e.motion().install(s, i, static_cast<const mod::MotionSet*>(m.object));
        return true;
    }
    case InstallKind::Sample:
        if (! validScene(s) || i < 0 || i >= kTracks)
        {
            if (m.object != nullptr)
                dsp::release(static_cast<const dsp::SampleBuffer*>(m.object));
            return true;
        }
        e.setSample(s, i, static_cast<const dsp::SampleBuffer*>(m.object)); // adopts the poster's reference
        return true;
    case InstallKind::Preview:
    {
        const auto* buf = static_cast<const dsp::SampleBuffer*>(m.object);
        e.preview().install(buf); // the voice's head takes its own reference
        if (buf != nullptr)
            dsp::release(buf); // the poster's (RT-safe: the pool frees at refs 0 off the audio thread)
        return true;
    }
    case InstallKind::SliceMap:
    {
        if (! validScene(s) || i < 0 || i >= kTracks)
        {
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
        if (! swapHeld(slices_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m))
            return false;
        e.setSliceMap(s, i, static_cast<const voice::SliceMap*>(m.object));
        return true;
    }
    case InstallKind::Instrument:
    {
        if (! validScene(s) || i < 0 || i >= kTracks)
        {
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
        if (! swapHeld(instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m))
            return false;
        e.setInstrument(s, i,
                        const_cast<sources::InstrumentSource*>( // lint-ok: the track renders it
                            static_cast<const sources::InstrumentSource*>(m.object)));
        return true;
    }
    case InstallKind::FxPlugin:
    {
        if (! validScene(s) || i < 0 || i >= fxbank::kFxSlots)
        {
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
        if (! retired_.canRetire())
            return false;
        auto* plugin = const_cast<fxbank::FxPlugin*>( // lint-ok: the slot runs it
            static_cast<const fxbank::FxPlugin*>(m.object));
        if (! e.setFxPlugin(s, i, plugin))
        {
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
        swapHeld(fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m);
        return true;
    }
    case InstallKind::CaptureHub:
        if (! swapHeld(hub_, m))
            return false;
        // The hub is shared with the services (refcounted); the stage writes its ring.
        e.sampling().install(const_cast<base::capture::CaptureHub*>( // lint-ok: the stage writes the shared ring
            static_cast<const base::capture::CaptureHub*>(m.object)));
        return true;
    case InstallKind::Chain:
        if (! swapHeld(chain_, m))
            return false;
        e.setChainPlan(static_cast<const seq::ChainPlan*>(m.object));
        return true;
    case InstallKind::Arrangement:
        if (! swapHeld(arrangement_, m))
            return false;
        e.setArrangementPlan(static_cast<const seq::ArrangementPlan*>(m.object));
        return true;
    case InstallKind::FxInstance:
    {
        if (! retired_.canRetire())
            return false;
        auto* inst = const_cast<::fx::EffectBase*>( // lint-ok: the slot runs the instance it adopts
            static_cast<const ::fx::EffectBase*>(m.object));
        if ((m.physSlot & 0x8000u) != 0)
        {
            const int rack = (m.physSlot >> 8) & (base::kRacks - 1);
            const int logicalSlot = m.physSlot & 0xFF;
            if (auto* rejected = e.fx().adoptForRack(rack, logicalSlot, i, inst))
                retired_.retire(rejected, m.destroy, block_.load(std::memory_order_relaxed));
            const int phys =
                e.fx().insertSlotForRack(rack, logicalSlot / fxbank::kInsertUnits, logicalSlot % fxbank::kInsertUnits);
            if (phys >= 0 && phys < fxbank::kSparseFxSlots)
                fxHandled_[static_cast<std::size_t>(phys)].fetch_add(1, std::memory_order_release);
        }
        else
        {
            const int phys = static_cast<int>(m.physSlot);
            if (auto* rejected = e.fx().adoptPhysical(phys, i, inst))
                retired_.retire(rejected, m.destroy, block_.load(std::memory_order_relaxed));
            if (phys >= 0 && phys < fxbank::kSparseFxSlots)
                fxHandled_[static_cast<std::size_t>(phys)].fetch_add(1, std::memory_order_release);
        }
        return true;
    }
    }
    return true;
}

void EngineBridge::applySwitch(Engine& e, const SwitchMsg& m) noexcept
{
    auto& sw = e.switcher();
    switch (m.op)
    {
    case SwitchOp::Request:
        if (e.arranger().refusesSwitch(0.0f))
        {
            ignored_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        sw.request(m.scene, m.pattern, m.flag);
        break;
    case SwitchOp::RequestAtPassEnd:
        if (e.arranger().refusesSwitch(0.0f))
        {
            ignored_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        sw.requestAtPassEnd(m.scene, m.pattern);
        break;
    case SwitchOp::RequestForScope:
        if (e.arranger().refusesSwitch(0.0f))
        {
            ignored_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        sw.requestForScope(m.scope, m.scene, m.track, m.pattern);
        break;
    case SwitchOp::CancelScope:
        sw.cancelScoped(m.scope, m.scene, m.track);
        break;
    case SwitchOp::Cancel:
        sw.cancel();
        break;
    case SwitchOp::Queue:
        if (e.arranger().refusesSwitch(m.value))
        {
            ignored_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        sw.applyQueue(m.value);
        break;
    case SwitchOp::Switchable:
        sw.setSwitchable(m.flag);
        break;
    case SwitchOp::Unit:
        sw.setUnit(static_cast<seq::SwitchUnit>(m.value));
        break;
    case SwitchOp::Continue:
        sw.setContinue(m.flag);
        break;
    case SwitchOp::FollowSceneBpm:
        sw.setFollowSceneBpm(m.flag);
        break;
    case SwitchOp::SongMode:
        e.arranger().setSongMode(m.flag);
        break;
    case SwitchOp::ArrangerStart:
        e.arranger().startFrom(static_cast<int>(m.value));
        break;
    case SwitchOp::ArrangementLoop:
        e.arranger().setLoop(m.flag);
        break;
    }
    switchSeq_.fetch_add(1, std::memory_order_release);
    if (m.op == SwitchOp::Request || m.op == SwitchOp::RequestAtPassEnd || m.op == SwitchOp::RequestForScope ||
        m.op == SwitchOp::Queue)
        e.transport().transport().bumpTransportSeq();
}

void EngineBridge::applyRack(Engine& e, const RackMsg& m) noexcept
{
    switch (m.op)
    {
    case RackOp::Params:
    {
        mix::RackBusParams p;
        p.volume = m.volume;
        p.send = m.send;
        p.sendB = m.sendB;
        p.pan = m.pan;
        p.mute = m.mute;
        p.solo = m.solo;
        p.outAssign = m.outAssign;
        p.sendAPreFader = m.sendAPreFader;
        p.sendBPreFader = m.sendBPreFader;
        e.mixer().setRackBus(m.scene, m.rack, p, 0);
        break;
    }
    case RackOp::TrackAssign:
        e.mixer().setTrackRackBus(m.scene, m.rack, m.rackBus);
        break;
    }
}

void EngineBridge::applyFx(Engine& e, const FxMsg& m) noexcept
{
    switch (m.op)
    {
    case FxOp::Type:
        e.setFxType(m.scene, m.slot, m.type);
        break;
    case FxOp::Bypass:
        e.setFxBypass(m.scene, m.slot, m.value >= 0.5f);
        break;
    case FxOp::Knob:
        e.setFxKnob(m.scene, m.slot, m.type, m.index, m.value);
        break;
    case FxOp::Option:
        e.setFxOption(m.scene, m.slot, m.type, m.index, static_cast<int>(m.value));
        break;
    case FxOp::Sidechain:
        e.setFxSidechain(m.scene, m.slot,
                         model::SidechainSource{static_cast<model::BusKind>(m.scKind), m.scIndex,
                                                static_cast<model::SidechainTap>(m.scTap), m.scRack});
        break;
    }
}

void EngineBridge::applyControl(Engine& e, const ControlMsg& m) noexcept
{
    const int v = static_cast<int>(m.value);
    auto& smp = e.sampling();
    switch (m.id)
    {
    case ControlId::PadMode:
        e.router().setPadMode(static_cast<notes::PadMode>(v));
        break;
    case ControlId::SelectedTrack:
        e.router().setSelected(m.a);
        e.setFocusedTrack(m.a);
        break;
    case ControlId::Shift:
        e.router().setShift(m.flag);
        break;
    case ControlId::Erase:
        e.sequencer().setErase(m.a, m.flag);
        break;
    case ControlId::RecordArm:
        e.sequencer().setRecordArmed(m.flag);
        break;
    case ControlId::Metronome:
        e.transport().setMetronome(m.flag);
        break;
    case ControlId::MetronomeVolume:
        e.transport().setMetronomeVolume(v);
        break;
    case ControlId::MetronomeMonitor:
        e.setMetronomeMonitor(v);
        break;
    case ControlId::Nudge:
        e.transport().setNudge(v);
        break;
    case ControlId::NudgeAmount:
        e.transport().setNudgeAmount(m.value);
        break;
    case ControlId::LfoSyncTable:
        e.lfos().setSyncTable(static_cast<model::lfo::SyncTable>(v));
        break;
    case ControlId::OutputTrim:
        e.outputs().setOutputTrim(m.value);
        break;
    case ControlId::MasterLimiter:
        e.mixer().setGlobal(mix::GlobalParam::MasterLimiter, m.flag ? 1.0f : 0.0f);
        break;
    case ControlId::Monitor:
        e.outputs().set(mix::RoutingParam::Monitor, base::Scope::project(), m.flag ? 1.0f : 0.0f);
        break;
    case ControlId::MainKnob:
        e.outputs().set(mix::RoutingParam::MainKnob, base::Scope::project(), m.value);
        break;
    case ControlId::AfsDrive:
        e.analogFilter().setDrive(v);
        break;
    case ControlId::AfsPing:
        e.analogFilter().ping();
        break;
    case ControlId::FxQuirkProfile:
        e.fx().setQuirkProfile(static_cast<std::uint32_t>(v));
        break;
    case ControlId::FxMeteredSlot:
        if (m.flag)
            e.fx().setMeteredSlotForRack(m.a, v);
        else
            e.fx().setMeteredSlot(v);
        break;
    case ControlId::FxRestartLfos:
        e.fx().setRestartLfosOnPlay(m.flag);
        break;
    case ControlId::RibbonMode:
    {
        constexpr int maxMode = static_cast<int>(mod::RibbonMode::Scratch);
        const int clamped = v < 0 ? 0 : (v > maxMode ? maxMode : v);
        e.ribbon().setMode(static_cast<mod::RibbonMode>(clamped));
        break;
    }
    case ControlId::RibbonHold:
        e.ribbon().setHold(m.flag);
        break;
    case ControlId::RibbonApplyTo:
        e.ribbon().setApplyTo(static_cast<mod::RibbonApplyTo>(v));
        break;
    case ControlId::RibbonRepeatZones:
        e.ribbon().setRepeatZones(static_cast<mod::RibbonRepeatZones>(v));
        break;
    case ControlId::RibbonRepeatPriority:
        e.ribbon().setRepeatPriority(static_cast<mod::RibbonRepeatPriority>(v));
        break;
    case ControlId::RibbonStrip:
        e.ribbon().onStrip(v, m.flag);
        break;
    case ControlId::RibbonItemTarget:
    case ControlId::RibbonItemRange:
    {
        auto item = e.ribbon().item(m.a, m.b);
        if (m.id == ControlId::RibbonItemRange)
            (m.flag ? item.top01 : item.bottom01) = m.value;
        else
        {
            item.target = v >= 0 && v < static_cast<int>(params::ParamId::Count_) ? static_cast<params::ParamId>(v)
                                                                                  : mod::kNoDest;
            item.plugKind = mod::RibbonPlugKind::Catalogue;
            item.clapId = 0;
            item.scope = 0;
            item.ccNo = 0;
            item.channel = 0;
            item.flags = 0;
        }
        e.ribbon().setItem(m.a, m.b, item);
        break;
    }
    case ControlId::RibbonScratchLaw:
        e.ribbon().setScratchLaw(m.flag);
        break;
    case ControlId::SamplingSource:
        smp.setSource(v);
        break;
    case ControlId::SamplingThreshold:
        smp.setThreshold(v);
        break;
    case ControlId::SamplingLength:
        smp.setLengthBars(v);
        break;
    case ControlId::SamplingPreRoll:
        smp.setPreRollMs(v);
        break;
    case ControlId::SamplingQuantize:
        smp.setQuantize(v);
        break;
    case ControlId::SamplingLatency:
        smp.setInputLatency(v);
        break;
    case ControlId::SamplingScreen:
        smp.setScreenOpen(m.flag);
        break;
    case ControlId::SamplingRec:
        smp.rec(m.flag, m.a, m.b);
        break;
    case ControlId::SamplingDrop:
        smp.drop(m.a, m.b);
        break;
    case ControlId::MidiInEnable:
    case ControlId::MidiOutEnable:
        if (m.a < 4)
            e.midi().setEnable(m.id == ControlId::MidiOutEnable, static_cast<midi_rt::Enable>(m.a), m.flag);
        break;
    case ControlId::MidiInChannel:
        e.midi().setInChannel(m.a, v);
        break;
    case ControlId::MidiOutChannel:
        e.midi().setOutChannel(m.a, v);
        break;
    case ControlId::MidiInMapMode:
        e.midi().setMapMode(false, v != 0 ? 1u : 0u);
        break;
    case ControlId::MidiOutMapMode:
        e.midi().setMapMode(true, v != 0 ? 1u : 0u);
        break;
    case ControlId::MidiInRackChannel:
        e.midi().setInRackChannel(m.a, v);
        break;
    case ControlId::MidiOutRackChannel:
        e.midi().setOutRackChannel(m.a, v);
        break;
    case ControlId::MidiInRackTrackChannel:
        e.midi().setInRackTrackChannel(m.a, m.b, v);
        break;
    case ControlId::MidiOutRackTrackChannel:
        e.midi().setOutRackTrackChannel(m.a, m.b, v);
        break;
    case ControlId::MidiSyncSource:
        e.midi().setSyncSource(static_cast<midi_rt::SyncSource>(v < 0 ? 0 : (v > 4 ? 4 : v)));
        break;
    case ControlId::MidiSyncPorts:
        e.midi().setSyncPorts(m.a, m.b);
        break;
    case ControlId::MidiUnitOutPorts:
        e.midi().setUnitOutPorts(static_cast<std::uint32_t>(v));
        break;
    case ControlId::MidiClockLoss:
        e.midi().setClockLoss(v != 0 ? midi_rt::ClockLoss::Stop : midi_rt::ClockLoss::KeepTempo);
        break;
    case ControlId::MidiClockWhileStopped:
        e.midi().setClockWhileStopped(m.flag);
        break;
    case ControlId::MidiCcResend:
        e.midi().setCcResend(v != 0 ? midi_rt::CcResend::OnChange : midi_rt::CcResend::EveryTrigger);
        break;
    case ControlId::MidiOutLatency:
        e.midi().setOutLatencyMs(v);
        break;
    case ControlId::MidiNudgeReset:
        e.transport().setNudge(0);
        e.midi().resetNudge();
        break;
    case ControlId::MidiBankProgram:
        e.midi().requestBankProgram();
        break;
    case ControlId::PreviewGain:
        e.preview().setGain(m.value);
        break;
    case ControlId::PreviewPhonesOnly:
        e.setPreviewPhonesOnly(m.flag);
        break;
    case ControlId::MetronomePhonesOnly:
        e.setMetronomePhonesOnly(m.flag);
        break;
    case ControlId::Xy:
    {
        const auto field = static_cast<fxbank::XyField>(m.a);
        if (field == fxbank::XyField::StripTouch)
            e.xyFx().onStrip(static_cast<int>(m.value), m.flag);
        else
            e.xyFx().onField(field, m.value, m.b);
        break;
    }
    case ControlId::LiveMode:
        smp.live().setMode(m.flag);
        break;
    case ControlId::LiveArm:
        smp.live().arm(m.a, m.b);
        break;
    case ControlId::LiveDisarm:
        smp.live().disarm();
        break;
    case ControlId::LiveLength:
        smp.live().setLengthIndex(v);
        break;
    case ControlId::LiveLoopAfterRec:
        smp.live().setLoopAfterRec(m.flag);
        break;
    case ControlId::LiveRetro:
        smp.live().setRetro(m.flag);
        break;
    case ControlId::LiveOverdub:
        smp.live().overdub(m.flag, m.a, m.b);
        break;
    case ControlId::LiveNudge:
        smp.live().setNudge(v);
        break;
    case ControlId::LiveTakeReady:
        smp.live().takeReady(m.a, static_cast<std::uint32_t>(m.value));
        break;
    case ControlId::LiveUnload:
        smp.live().unload(m.a);
        break;
    case ControlId::FocusedRack:
        e.setFocusedRack(m.a);
        break;
    case ControlId::ResetDspGovernor:
        e.dspGovernor().reset();
        break;
    case ControlId::Count:
        break;
    }
}
} // namespace engine::bridge
