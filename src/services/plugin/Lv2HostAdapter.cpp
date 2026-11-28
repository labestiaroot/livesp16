#include "services/plugin/Lv2HostAdapter.h"

#include "core/commands/Command.h"
#include "core/model/Project.h"

#include <juce_core/juce_core.h>
#include <lv2/atom/util.h>
#include <lv2/parameters/parameters.h>
#include <lv2/port-groups/port-groups.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#if defined(__linux__)
#include <sched.h>
#endif

namespace services::plugin
{
namespace
{
constexpr int kIdleSilenceBlocks = 3450; // ~5 s at 44.1 kHz / 64 frames
constexpr float kSilencePeak = 1e-6f;
constexpr std::string_view kLv2StatePrefix = "lv2-v1:";

void copyTrunc(char* dst, std::size_t dstSize, std::string_view src) noexcept
{
    if (dstSize == 0)
        return;
    const std::size_t n = std::min(dstSize - 1, src.size());
    if (n > 0)
        std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

char* dupCString(std::string_view s) noexcept
{
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (p == nullptr)
        return nullptr;
    if (! s.empty())
        std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

engine::PluginCpuTier parseCpuTier(std::string_view tier) noexcept
{
    if (tier == "A" || tier == "a")
        return engine::PluginCpuTier::A;
    if (tier == "B" || tier == "b")
        return engine::PluginCpuTier::B;
    if (tier == "C" || tier == "c")
        return engine::PluginCpuTier::C;
    return engine::PluginCpuTier::S;
}

template <class Project> auto& effectAt(Project& p, int scene, int slot)
{
    auto& sc = p.scenes[static_cast<std::size_t>(scene & 15)];
    if (slot < 2 * engine::kTracks)
        return sc.tracks[static_cast<std::size_t>(slot / 2)].insertFx[static_cast<std::size_t>(slot % 2)];
    return slot == 2 * engine::kTracks ? sc.sendFx : sc.masterFx;
}

bool takeIndex(std::string_view& rest, std::string_view prefix, int& out) noexcept
{
    if (! rest.starts_with(prefix))
        return false;
    rest.remove_prefix(prefix.size());
    int value = 0;
    std::size_t i = 0;
    while (i < rest.size() && rest[i] >= '0' && rest[i] <= '9')
    {
        value = value * 10 + (rest[i] - '0');
        ++i;
    }
    if (i == 0 || i >= rest.size() || rest[i] != ']')
        return false;
    rest.remove_prefix(i + 1);
    out = value;
    return true;
}

struct StoredAtomProperty
{
    std::string keyUri;
    std::string typeUri;
    std::uint32_t flags = 0;
    std::string bytesBase64;
};

struct StateStorageCtx
{
    const Lv2UridRegistry* urids = nullptr;
    std::vector<StoredAtomProperty> props;
};
} // namespace

// ---------------------------------------------------------------------------------------------- Lv2UridRegistry

Lv2UridRegistry::Lv2UridRegistry()
{
    idToUri_.emplace_back(""); // 0 = invalid URID
    atomSequence = map(LV2_ATOM__Sequence);
    atomEventTransfer = map(LV2_ATOM__eventTransfer);
    atomFrameTime = map(LV2_ATOM__frameTime);
    atomObject = map(LV2_ATOM__Object);
    atomBlank = map(LV2_ATOM__Blank);
    atomInt = map(LV2_ATOM__Int);
    atomLong = map(LV2_ATOM__Long);
    atomFloat = map(LV2_ATOM__Float);
    atomDouble = map(LV2_ATOM__Double);
    atomBool = map(LV2_ATOM__Bool);
    atomString = map(LV2_ATOM__String);
    atomChunk = map(LV2_ATOM__Chunk);
    atomPath = map(LV2_ATOM__Path);
    atomUrid = map(LV2_ATOM__URID);
    midiEvent = map(LV2_MIDI__MidiEvent);
    timePosition = map(LV2_TIME__Position);
    timeFrame = map(LV2_TIME__frame);
    timeBpm = map(LV2_TIME__beatsPerMinute);
    timeSpeed = map(LV2_TIME__speed);
    timeBar = map(LV2_TIME__bar);
    timeBeat = map(LV2_TIME__beat);
    timeBarBeat = map(LV2_TIME__barBeat);
    timeBeatUnit = map(LV2_TIME__beatUnit);
    timeBeatsPerBar = map(LV2_TIME__beatsPerBar);
    bufMinBlock = map(LV2_BUF_SIZE__minBlockLength);
    bufMaxBlock = map(LV2_BUF_SIZE__maxBlockLength);
    bufNominalBlock = map(LV2_BUF_SIZE__nominalBlockLength);
    bufSeqSize = map(LV2_BUF_SIZE__sequenceSize);

    // Pre-populate common parameters / port-group URIs
    map(LV2_ATOM__beatTime);
    map(LV2_ATOM__supports);
    map(LV2_PARAMETERS__gain);
    map(LV2_PARAMETERS__sampleRate);
    map(LV2_PARAMETERS__dryWetRatio);
    map(LV2_PARAMETERS__bypass);
    map(LV2_PORT_GROUPS__sideChainOf);
    map(LV2_STATE__State);
    map(LV2_WORKER__schedule);
}

LV2_URID Lv2UridRegistry::map(const char* uri)
{
    if (uri == nullptr || uri[0] == '\0')
        return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = uriToId_.find(uri);
    if (it != uriToId_.end())
        return it->second;
    const auto id = static_cast<LV2_URID>(idToUri_.size());
    idToUri_.emplace_back(uri);
    uriToId_.emplace(idToUri_.back(), id);
    return id;
}

const char* Lv2UridRegistry::unmap(LV2_URID urid) const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (urid == 0 || urid >= idToUri_.size())
        return nullptr;
    return idToUri_[urid].c_str();
}

// ---------------------------------------------------------------------------------------------- Lv2AudioNode

Lv2AudioNode* Lv2AudioNode::create(const Lv2CreateConfig& cfg, std::string& errorOut)
{
    if (cfg.soPath.empty())
    {
        errorOut = "empty LV2 binary path";
        return nullptr;
    }
    if (cfg.soPath.find("..") != std::string::npos || cfg.soPath.find('\0') != std::string::npos)
    {
        errorOut = "invalid LV2 binary path traversal";
        return nullptr;
    }

    void* handle = ::dlopen(cfg.soPath.c_str(), RTLD_LOCAL | RTLD_NOW);
    if (handle == nullptr)
    {
        const char* dlErr = ::dlerror();
        errorOut = dlErr != nullptr ? dlErr : "dlopen failed for LV2 plugin";
        return nullptr;
    }

    const auto descriptorFn = reinterpret_cast<LV2_Descriptor_Function>(::dlsym(handle, "lv2_descriptor"));
    if (descriptorFn == nullptr)
    {
        ::dlclose(handle);
        errorOut = "missing lv2_descriptor symbol";
        return nullptr;
    }

    const LV2_Descriptor* chosen = nullptr;
    for (std::uint32_t i = 0; i < 256; ++i)
    {
        const LV2_Descriptor* d = descriptorFn(i);
        if (d == nullptr)
            break;
        if (cfg.uri.empty() || (d->URI != nullptr && cfg.uri == d->URI))
        {
            chosen = d;
            break;
        }
    }
    if (chosen == nullptr || chosen->instantiate == nullptr || chosen->run == nullptr ||
        chosen->connect_port == nullptr || chosen->cleanup == nullptr)
    {
        ::dlclose(handle);
        errorOut = "requested LV2 URI not found or incomplete descriptor";
        return nullptr;
    }

    auto* node = new Lv2AudioNode();
    node->dlHandle_ = handle;
    node->desc_ = chosen;
    node->soPath_ = cfg.soPath;
    node->bundlePath_ = ! cfg.bundlePath.empty()
                            ? cfg.bundlePath
                            : juce::File(cfg.soPath).getParentDirectory().getFullPathName().toStdString();
    if (! node->bundlePath_.empty() && node->bundlePath_.back() != '/')
        node->bundlePath_.push_back('/');
    node->uri_ = chosen->URI != nullptr ? chosen->URI : cfg.uri;
    node->name_ = ! cfg.catalogEntry.name.empty() ? cfg.catalogEntry.name : node->uri_;
    node->sampleRate_ = cfg.sampleRate > 0.0 ? cfg.sampleRate : 44100.0;
    node->cpuTier_ = parseCpuTier(cfg.catalogEntry.cpuTier);
    node->allowInRack64_ = cfg.catalogEntry.allowInRack64;
    node->polyphonic_ = cfg.polyphonic;
    node->isEffect_ = cfg.effect;
    node->isMidiFx_ = cfg.midiEffect || cfg.catalogEntry.midiFxCapable;
    node->hasSidechain_ = cfg.catalogEntry.hasSidechain || ! cfg.portLayout.sidechainInPorts.empty();
    node->pathResolver_ = cfg.pathResolver;
    node->microFadeTotal_ = std::max(1, static_cast<int>(std::lround(0.002 * node->sampleRate_)));
    node->microFadePos_ = node->microFadeTotal_;

    // Wire LV2 host features (Pitfall #5 & #6)
    node->uridMapFeat_ = {node, &Lv2AudioNode::uridMapCb};
    node->uridUnmapFeat_ = {node, &Lv2AudioNode::uridUnmapCb};
    node->stateMakePathFeat_ = {node, &Lv2AudioNode::stateMakePathCb};
    node->stateMapPathFeat_ = {node, &Lv2AudioNode::stateMapAbstractCb, &Lv2AudioNode::stateMapAbsoluteCb};
    node->stateFreePathFeat_ = {node, &Lv2AudioNode::stateFreePathCb};
    node->workerScheduleFeat_ = {node, &Lv2AudioNode::workerScheduleCb};

    node->optionsArray_ = {{
        {LV2_OPTIONS_INSTANCE, 0, node->urids_.bufMinBlock, sizeof(std::int32_t), node->urids_.atomInt,
         &node->optMinBlock_},
        {LV2_OPTIONS_INSTANCE, 0, node->urids_.bufMaxBlock, sizeof(std::int32_t), node->urids_.atomInt,
         &node->optMaxBlock_},
        {LV2_OPTIONS_INSTANCE, 0, node->urids_.bufNominalBlock, sizeof(std::int32_t), node->urids_.atomInt,
         &node->optNominalBlock_},
        {LV2_OPTIONS_INSTANCE, 0, node->urids_.bufSeqSize, sizeof(std::int32_t), node->urids_.atomInt,
         &node->optSeqSize_},
        {LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr},
    }};

    node->featUridMap_ = {LV2_URID__map, &node->uridMapFeat_};
    node->featUridUnmap_ = {LV2_URID__unmap, &node->uridUnmapFeat_};
    node->featBoundedBlock_ = {LV2_BUF_SIZE__boundedBlockLength, nullptr};
    node->featOptions_ = {LV2_OPTIONS__options, node->optionsArray_.data()};
    node->featStateMakePath_ = {LV2_STATE__makePath, &node->stateMakePathFeat_};
    node->featStateMapPath_ = {LV2_STATE__mapPath, &node->stateMapPathFeat_};
    node->featStateFreePath_ = {LV2_STATE__freePath, &node->stateFreePathFeat_};
    node->featWorkerSchedule_ = {LV2_WORKER__schedule, &node->workerScheduleFeat_};
    node->featuresList_ = {{
        &node->featUridMap_,
        &node->featUridUnmap_,
        &node->featBoundedBlock_,
        &node->featOptions_,
        &node->featStateMakePath_,
        &node->featStateMapPath_,
        &node->featStateFreePath_,
        &node->featWorkerSchedule_,
        nullptr,
    }};

    node->instance_ =
        chosen->instantiate(chosen, node->sampleRate_, node->bundlePath_.c_str(), node->featuresList_.data());
    if (node->instance_ == nullptr)
    {
        errorOut = "lv2 instantiate failed";
        delete node;
        return nullptr;
    }

    if (chosen->extension_data != nullptr)
    {
        node->stateExt_ = static_cast<const LV2_State_Interface*>(chosen->extension_data(LV2_STATE__interface));
        node->workerExt_ = static_cast<const LV2_Worker_Interface*>(chosen->extension_data(LV2_WORKER__interface));
    }

    // Initialize ControlPorts with jalv -D defaults and wire all ports.
    node->controlPorts_ = cfg.catalogEntry.controlPorts;
    node->pages_ = cfg.catalogEntry.pages;
    node->controlSlots_.resize(node->controlPorts_.size());
    std::vector<bool> usedControlIndex;
    int maxPortIdx = -1;
    for (std::size_t i = 0; i < node->controlPorts_.size(); ++i)
    {
        const auto& p = node->controlPorts_[i];
        maxPortIdx = std::max(maxPortIdx, p.index);
        if (p.index >= 0)
        {
            if (static_cast<std::size_t>(p.index) >= usedControlIndex.size())
                usedControlIndex.resize(static_cast<std::size_t>(p.index) + 1, false);
            usedControlIndex[static_cast<std::size_t>(p.index)] = true;
            node->portToControlSlot_[p.index] = i;
        }
        const double defVal = std::clamp(p.defaultValue, p.minValue, p.maxValue);
        node->controlSlots_[i].meta = p;
        node->controlSlots_[i].rtValue = static_cast<float>(defVal);
        node->controlSlots_[i].shadowValue = defVal;
        if (p.index >= 0)
            chosen->connect_port(node->instance_, static_cast<std::uint32_t>(p.index), &node->controlSlots_[i].rtValue);
    }

    // Bind audio / atom / sidechain ports either from explicit layout or deterministic non-control port gaps.
    node->audioInPorts_ = cfg.portLayout.audioInPorts;
    node->audioOutPorts_ = cfg.portLayout.audioOutPorts;
    node->sidechainInPorts_ = cfg.portLayout.sidechainInPorts;
    node->atomInPort_ = cfg.portLayout.atomInPort;
    node->atomOutPort_ = cfg.portLayout.atomOutPort;
    node->latencyOutPort_ = cfg.portLayout.latencyOutPort;

    const bool hasExplicitPorts = ! node->audioInPorts_.empty() || ! node->audioOutPorts_.empty() ||
                                  node->atomInPort_ >= 0 || node->atomOutPort_ >= 0;
    if (! hasExplicitPorts)
    {
        std::vector<int> freePorts;
        const int searchLimit = std::max(maxPortIdx + 8, 12);
        for (int p = 0; p < searchLimit; ++p)
            if (static_cast<std::size_t>(p) >= usedControlIndex.size() ||
                ! usedControlIndex[static_cast<std::size_t>(p)])
                freePorts.push_back(p);

        std::size_t cursor = 0;
        if (node->isMidiFx_)
        {
            if (cursor < freePorts.size())
                node->atomInPort_ = freePorts[cursor++];
            if (cursor < freePorts.size())
                node->atomOutPort_ = freePorts[cursor++];
        }
        else if (node->isEffect_)
        {
            if (cursor + 1 < freePorts.size())
            {
                node->audioInPorts_.push_back(freePorts[cursor++]);
                node->audioInPorts_.push_back(freePorts[cursor++]);
            }
            if (cursor + 1 < freePorts.size())
            {
                node->audioOutPorts_.push_back(freePorts[cursor++]);
                node->audioOutPorts_.push_back(freePorts[cursor++]);
            }
            if (node->hasSidechain_ && cursor < freePorts.size())
                node->sidechainInPorts_.push_back(freePorts[cursor++]);
        }
        else
        {
            if (cursor < freePorts.size())
                node->atomInPort_ = freePorts[cursor++];
            if (cursor + 1 < freePorts.size())
            {
                node->audioOutPorts_.push_back(freePorts[cursor++]);
                node->audioOutPorts_.push_back(freePorts[cursor++]);
            }
        }
    }

    if (node->atomInPort_ >= 0)
        chosen->connect_port(node->instance_, static_cast<std::uint32_t>(node->atomInPort_), node->atomInBuf_.data());
    if (node->atomOutPort_ >= 0)
        chosen->connect_port(node->instance_, static_cast<std::uint32_t>(node->atomOutPort_), node->atomOutBuf_.data());
    if (node->latencyOutPort_ >= 0)
        chosen->connect_port(node->instance_, static_cast<std::uint32_t>(node->latencyOutPort_), &node->latencyReport_);

    if (node->workerExt_ != nullptr)
        node->startWorkerThread();

    if (chosen->activate != nullptr)
    {
        chosen->activate(node->instance_);
        node->activated_ = true;
    }
    return node;
}

Lv2AudioNode::~Lv2AudioNode()
{
    stopWorkerThread();
    if (desc_ != nullptr && instance_ != nullptr)
    {
        if (activated_ && desc_->deactivate != nullptr)
            desc_->deactivate(instance_);
        if (desc_->cleanup != nullptr)
            desc_->cleanup(instance_);
        instance_ = nullptr;
    }
    if (dlHandle_ != nullptr)
    {
        ::dlclose(dlHandle_);
        dlHandle_ = nullptr;
    }
}

void Lv2AudioNode::startWorkerThread()
{
    workerStop_.store(false, std::memory_order_release);
    workerThread_ = std::thread([this]() { workerThreadLoop(); });
}

void Lv2AudioNode::stopWorkerThread() noexcept
{
    if (! workerThread_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(workerWakeMutex_);
        workerStop_.store(true, std::memory_order_release);
    }
    workerWakeCv_.notify_all();
    workerThread_.join();
}

void Lv2AudioNode::workerThreadLoop()
{
#if defined(__linux__)
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(1, &cpuset); // Pitfall #5: pin LV2_Worker to Core 1 away from DSP Cores 2-3
    ::sched_setaffinity(0, sizeof(cpu_set_t), &cpuset);
#endif
    std::uint64_t seenSeq = 0;
    while (! workerStop_.load(std::memory_order_acquire))
    {
        WorkerPacket pkt{};
        bool processedAny = false;
        while (workerReqQueue_.pop(pkt))
        {
            processedAny = true;
            if (workerExt_ != nullptr && workerExt_->work != nullptr && instance_ != nullptr)
            {
                workerExt_->work(instance_, &Lv2AudioNode::workerRespondCb, this, pkt.size, pkt.data.data());
                workerJobsExecuted_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        const auto curSeq = workerNotifySeq_.load(std::memory_order_acquire);
        if (processedAny && curSeq != seenSeq)
        {
            seenSeq = curSeq;
            continue;
        }
        std::unique_lock<std::mutex> lock(workerWakeMutex_);
        workerWakeCv_.wait_for(lock, std::chrono::milliseconds(2),
                               [&] {
                                   return workerStop_.load(std::memory_order_acquire) ||
                                          workerNotifySeq_.load(std::memory_order_acquire) != seenSeq;
                               });
        seenSeq = workerNotifySeq_.load(std::memory_order_acquire);
    }
}

LV2_URID Lv2AudioNode::uridMapCb(LV2_URID_Map_Handle handle, const char* uri) noexcept
{
    if (handle == nullptr || uri == nullptr)
        return 0;
    return static_cast<Lv2AudioNode*>(handle)->urids_.map(uri);
}

const char* Lv2AudioNode::uridUnmapCb(LV2_URID_Unmap_Handle handle, LV2_URID urid) noexcept
{
    if (handle == nullptr)
        return nullptr;
    return static_cast<const Lv2AudioNode*>(handle)->urids_.unmap(urid);
}

char* Lv2AudioNode::stateMakePathCb(LV2_State_Make_Path_Handle handle, const char* path) noexcept
{
    if (handle == nullptr || path == nullptr)
        return nullptr;
    const auto* self = static_cast<const Lv2AudioNode*>(handle);
    auto r = self->pathResolver_.makeStatePath(path);
    if (! r)
        return nullptr;
    const juce::File f(r.value());
    f.getParentDirectory().createDirectory();
    return dupCString(r.value());
}

char* Lv2AudioNode::stateMapAbstractCb(LV2_State_Map_Path_Handle handle, const char* absolutePath) noexcept
{
    if (handle == nullptr || absolutePath == nullptr)
        return nullptr;
    const auto* self = static_cast<const Lv2AudioNode*>(handle);
    auto r = self->pathResolver_.makeAbstractPath(absolutePath);
    return r ? dupCString(r.value()) : nullptr;
}

char* Lv2AudioNode::stateMapAbsoluteCb(LV2_State_Map_Path_Handle handle, const char* abstractPath) noexcept
{
    if (handle == nullptr || abstractPath == nullptr)
        return nullptr;
    const auto* self = static_cast<const Lv2AudioNode*>(handle);
    auto r = self->pathResolver_.mapStatePath(abstractPath);
    return r ? dupCString(r.value()) : nullptr;
}

void Lv2AudioNode::stateFreePathCb(LV2_State_Free_Path_Handle, char* path) noexcept
{
    std::free(path);
}

LV2_Worker_Status Lv2AudioNode::workerScheduleCb(LV2_Worker_Schedule_Handle handle, std::uint32_t size,
                                                 const void* data) noexcept
{
    if (handle == nullptr || size > kMaxWorkerPayload || (size > 0 && data == nullptr))
        return LV2_WORKER_ERR_UNKNOWN;
    auto* self = static_cast<Lv2AudioNode*>(handle);
    WorkerPacket pkt{};
    pkt.size = size;
    if (size > 0)
        std::memcpy(pkt.data.data(), data, size);
    if (! self->workerReqQueue_.push(pkt))
        return LV2_WORKER_ERR_NO_SPACE;
    self->workerNotifySeq_.fetch_add(1, std::memory_order_release);
    return LV2_WORKER_SUCCESS;
}

LV2_Worker_Status Lv2AudioNode::workerRespondCb(LV2_Worker_Respond_Handle handle, std::uint32_t size,
                                                const void* data) noexcept
{
    if (handle == nullptr || size > kMaxWorkerPayload || (size > 0 && data == nullptr))
        return LV2_WORKER_ERR_UNKNOWN;
    auto* self = static_cast<Lv2AudioNode*>(handle);
    WorkerPacket pkt{};
    pkt.size = size;
    if (size > 0)
        std::memcpy(pkt.data.data(), data, size);
    return self->workerRespQueue_.push(pkt) ? LV2_WORKER_SUCCESS : LV2_WORKER_ERR_NO_SPACE;
}

void Lv2AudioNode::noteOn(int frame, int note, float velocity) noexcept
{
    const int v7 = std::clamp(static_cast<int>(std::lround(velocity * 127.0f)), 1, 127);
    pendingNotes_.push(static_cast<std::uint8_t>(std::clamp(frame, 0, engine::kBlockFrames - 1)), 0x90u,
                       static_cast<std::uint8_t>(note & 127), static_cast<std::uint8_t>(v7));
    ++heldNotes_;
    sleeping_.store(false, std::memory_order_relaxed);
    silentBlocks_ = 0;
}

void Lv2AudioNode::noteOff(int frame, int note) noexcept
{
    pendingNotes_.push(static_cast<std::uint8_t>(std::clamp(frame, 0, engine::kBlockFrames - 1)), 0x80u,
                       static_cast<std::uint8_t>(note & 127), 0u);
    if (heldNotes_ > 0)
        --heldNotes_;
}

void Lv2AudioNode::allNotesOff(int frame) noexcept
{
    pendingNotes_.push(static_cast<std::uint8_t>(std::clamp(frame, 0, engine::kBlockFrames - 1)), 0xB0u, 123u, 0u);
    heldNotes_ = 0;
}

void Lv2AudioNode::requestMicroFade() noexcept
{
    microFadePending_.store(true, std::memory_order_release);
}

bool Lv2AudioNode::active() const noexcept
{
    return ! bypassed_.load(std::memory_order_relaxed) && ! sleeping_.load(std::memory_order_relaxed);
}

void Lv2AudioNode::resetEffect() noexcept
{
    if (desc_ != nullptr && instance_ != nullptr && desc_->deactivate != nullptr && desc_->activate != nullptr)
    {
        desc_->deactivate(instance_);
        desc_->activate(instance_);
    }
    requestMicroFade();
}

void Lv2AudioNode::drainControlQueue() noexcept
{
    ControlParamEv ev{};
    while (paramQueue_.pop(ev))
        if (ev.slotIndex >= 0 && static_cast<std::size_t>(ev.slotIndex) < controlSlots_.size())
            controlSlots_[static_cast<std::size_t>(ev.slotIndex)].rtValue = ev.value;
}

void Lv2AudioNode::drainWorkerResponses() noexcept
{
    if (workerExt_ == nullptr || workerExt_->work_response == nullptr || instance_ == nullptr)
        return;
    WorkerPacket pkt{};
    while (workerRespQueue_.pop(pkt))
        workerExt_->work_response(instance_, pkt.size, pkt.data.data());
}

void Lv2AudioNode::prepareAtomInput(const core::audio::PluginProcessContext& ctx,
                                    const core::audio::PluginMidiBuffer* midiOverride) noexcept
{
    if (atomInPort_ < 0)
        return;
    auto* seq = reinterpret_cast<LV2_Atom_Sequence*>(atomInBuf_.data());
    seq->atom.type = urids_.atomSequence;
    seq->body.unit = urids_.atomFrameTime;
    seq->body.pad = 0;
    lv2_atom_sequence_clear(seq);

    // Inject time:Position atom at frame 0 (Pitfall #6)
    struct alignas(8) TimePosEvent
    {
        LV2_Atom_Event ev;
        LV2_Atom_Object_Body obj;
        struct
        {
            LV2_Atom_Property_Body p;
            std::int64_t val;
        } frameProp;
        struct
        {
            LV2_Atom_Property_Body p;
            float val;
            std::uint32_t pad;
        } bpmProp;
        struct
        {
            LV2_Atom_Property_Body p;
            float val;
            std::uint32_t pad;
        } speedProp;
        struct
        {
            LV2_Atom_Property_Body p;
            std::int64_t val;
        } barProp;
        struct
        {
            LV2_Atom_Property_Body p;
            std::int64_t val;
        } beatProp;
        struct
        {
            LV2_Atom_Property_Body p;
            float val;
            std::uint32_t pad;
        } barBeatProp;
        struct
        {
            LV2_Atom_Property_Body p;
            std::int32_t val;
            std::uint32_t pad;
        } beatUnitProp;
        struct
        {
            LV2_Atom_Property_Body p;
            float val;
            std::uint32_t pad;
        } beatsPerBarProp;
    } pos{};

    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    const double ppq = ctx.ppqStart >= 0.0 ? ctx.ppqStart : 0.0;
    const std::int64_t bar = static_cast<std::int64_t>(std::floor(ppq * 0.25));
    const std::int64_t beat = static_cast<std::int64_t>(std::floor(ppq));
    const float barBeat = static_cast<float>(ppq - static_cast<double>(bar) * 4.0);

    pos.ev.time.frames = 0;
    pos.ev.body.type = urids_.atomObject;
    pos.ev.body.size = sizeof(TimePosEvent) - sizeof(LV2_Atom_Event);
    pos.obj.id = 0;
    pos.obj.otype = urids_.timePosition;

    pos.frameProp = {{urids_.timeFrame, 0, {sizeof(std::int64_t), urids_.atomLong}}, totalFrames_};
    pos.bpmProp = {{urids_.timeBpm, 0, {sizeof(float), urids_.atomFloat}}, static_cast<float>(bpm), 0};
    pos.speedProp = {{urids_.timeSpeed, 0, {sizeof(float), urids_.atomFloat}}, ctx.playing ? 1.0f : 0.0f, 0};
    pos.barProp = {{urids_.timeBar, 0, {sizeof(std::int64_t), urids_.atomLong}}, bar};
    pos.beatProp = {{urids_.timeBeat, 0, {sizeof(std::int64_t), urids_.atomLong}}, beat};
    pos.barBeatProp = {{urids_.timeBarBeat, 0, {sizeof(float), urids_.atomFloat}}, barBeat, 0};
    pos.beatUnitProp = {{urids_.timeBeatUnit, 0, {sizeof(std::int32_t), urids_.atomInt}}, 4, 0};
    pos.beatsPerBarProp = {{urids_.timeBeatsPerBar, 0, {sizeof(float), urids_.atomFloat}}, 4.0f, 0};

    lv2_atom_sequence_append_event(seq, static_cast<std::uint32_t>(kAtomBufferBytes), &pos.ev);

    const auto& srcMidi = midiOverride != nullptr ? *midiOverride : pendingNotes_;
    for (int i = 0; i < srcMidi.count; ++i)
    {
        const auto& m = srcMidi.events[static_cast<std::size_t>(i)];
        struct alignas(8) MidiAtomEv
        {
            LV2_Atom_Event ev;
            std::uint8_t msg[3];
            std::uint8_t pad[5];
        } mev{};
        mev.ev.time.frames = static_cast<std::int64_t>(std::clamp<int>(m.frame, 0, std::max(0, ctx.frames - 1)));
        mev.ev.body.type = urids_.midiEvent;
        mev.ev.body.size = 3;
        mev.msg[0] = m.status == 0x00u ? 0xB0u : m.status;
        mev.msg[1] = m.status == 0x00u ? 123u : m.data1;
        mev.msg[2] = m.status == 0x00u ? 0u : m.data2;
        lv2_atom_sequence_append_event(seq, static_cast<std::uint32_t>(kAtomBufferBytes), &mev.ev);
    }

    if (atomOutPort_ >= 0)
    {
        auto* outSeq = reinterpret_cast<LV2_Atom_Sequence*>(atomOutBuf_.data());
        outSeq->atom.type = urids_.atomSequence;
        outSeq->atom.size = static_cast<std::uint32_t>(kAtomBufferBytes - sizeof(LV2_Atom));
        outSeq->body.unit = urids_.atomFrameTime;
        outSeq->body.pad = 0;
    }
}

void Lv2AudioNode::applyMicroFade(float* outL, float* outR, int frames) noexcept
{
    if (microFadePending_.exchange(false, std::memory_order_acq_rel))
        microFadePos_ = 0;
    if (microFadePos_ >= microFadeTotal_)
        return;
    for (int i = 0; i < frames && microFadePos_ < microFadeTotal_; ++i, ++microFadePos_)
    {
        const float g = static_cast<float>(microFadePos_ + 1) / static_cast<float>(microFadeTotal_);
        outL[i] *= g;
        outR[i] *= g;
    }
}

bool Lv2AudioNode::runAudioBlock(const core::audio::PluginProcessContext& ctx, float* outL, float* outR,
                                 const float* inL, const float* inR) noexcept
{
    if (desc_ == nullptr || instance_ == nullptr || ctx.frames <= 0 || ctx.frames > engine::kBlockFrames)
    {
        pendingNotes_.clear();
        return false;
    }

    const bool hasNotes = pendingNotes_.count > 0;
    const bool woke = wakeAudio_.exchange(false, std::memory_order_acq_rel);
    const bool bypass = bypassed_.load(std::memory_order_acquire);

    drainControlQueue();
    drainWorkerResponses();

    if (bypass)
    {
        pendingNotes_.clear();
        return false;
    }
    if (inL == nullptr && sleeping_.load(std::memory_order_relaxed) && ! hasNotes && ! woke && ! ctx.playing)
        return false;

    sleeping_.store(false, std::memory_order_relaxed);
    prepareAtomInput(ctx, nullptr);
    pendingNotes_.clear();

    zeroInL_.fill(0.0f);
    zeroInR_.fill(0.0f);
    scratchOutL_.fill(0.0f);
    scratchOutR_.fill(0.0f);

    if (audioInPorts_.size() >= 1)
        desc_->connect_port(instance_, static_cast<std::uint32_t>(audioInPorts_[0]),
                            const_cast<float*>(inL != nullptr ? inL : zeroInL_.data()));
    if (audioInPorts_.size() >= 2)
        desc_->connect_port(instance_, static_cast<std::uint32_t>(audioInPorts_[1]),
                            const_cast<float*>(inR != nullptr ? inR : zeroInR_.data()));

    if (sidechainInPorts_.size() >= 1)
    {
        if (ctx.sidechainL != nullptr)
            std::copy_n(ctx.sidechainL, ctx.frames, scratchScL_.data());
        else
            scratchScL_.fill(0.0f);
        desc_->connect_port(instance_, static_cast<std::uint32_t>(sidechainInPorts_[0]), scratchScL_.data());
    }
    if (sidechainInPorts_.size() >= 2)
    {
        if (ctx.sidechainR != nullptr)
            std::copy_n(ctx.sidechainR, ctx.frames, scratchScR_.data());
        else
            scratchScR_.fill(0.0f);
        desc_->connect_port(instance_, static_cast<std::uint32_t>(sidechainInPorts_[1]), scratchScR_.data());
    }

    if (audioOutPorts_.size() >= 1)
        desc_->connect_port(instance_, static_cast<std::uint32_t>(audioOutPorts_[0]), outL);
    if (audioOutPorts_.size() >= 2)
        desc_->connect_port(instance_, static_cast<std::uint32_t>(audioOutPorts_[1]), outR);

    std::fill_n(outL, ctx.frames, 0.0f);
    std::fill_n(outR, ctx.frames, 0.0f);

    desc_->run(instance_, static_cast<std::uint32_t>(ctx.frames));
    totalFrames_ += ctx.frames;

    if (workerExt_ != nullptr && workerExt_->end_run != nullptr)
        workerExt_->end_run(instance_);
    if (latencyOutPort_ >= 0)
        latencySamples_ = std::max(0, static_cast<int>(std::lround(latencyReport_)));

    if (audioOutPorts_.size() == 1)
        std::copy_n(outL, ctx.frames, outR);

    applyMicroFade(outL, outR, ctx.frames);

    if (inL != nullptr)
        return true;

    float peak = 0.0f;
    for (int i = 0; i < ctx.frames; ++i)
    {
        peak = std::max(peak, std::fabs(outL[i]));
        peak = std::max(peak, std::fabs(outR[i]));
    }
    if (peak <= kSilencePeak && heldNotes_ == 0 && ! ctx.playing)
    {
        if (++silentBlocks_ >= kIdleSilenceBlocks)
            sleeping_.store(true, std::memory_order_relaxed);
    }
    else
        silentBlocks_ = 0;

    return peak > 0.0f;
}

bool Lv2AudioNode::process(const core::audio::PluginProcessContext& ctx, float* outL, float* outR) noexcept
{
    return runAudioBlock(ctx, outL, outR, nullptr, nullptr);
}

void Lv2AudioNode::processEffect(const core::audio::PluginProcessContext& ctx, float* left, float* right) noexcept
{
    if (ctx.frames < 1 || ctx.frames > engine::kBlockFrames)
        return;
    float wetL[engine::kBlockFrames]{};
    float wetR[engine::kBlockFrames]{};
    if (runAudioBlock(ctx, wetL, wetR, left, right))
    {
        std::copy_n(wetL, ctx.frames, left);
        std::copy_n(wetR, ctx.frames, right);
    }
}

void Lv2AudioNode::processMidi(const core::audio::PluginProcessContext& ctx,
                               core::audio::PluginMidiBuffer& ioEvents) noexcept
{
    if (desc_ == nullptr || instance_ == nullptr || ctx.frames <= 0 || ctx.frames > engine::kBlockFrames)
        return;
    if (bypassed_.load(std::memory_order_acquire))
        return;

    drainControlQueue();
    drainWorkerResponses();
    prepareAtomInput(ctx, &ioEvents);

    if (audioOutPorts_.size() >= 1)
        desc_->connect_port(instance_, static_cast<std::uint32_t>(audioOutPorts_[0]), scratchOutL_.data());
    if (audioOutPorts_.size() >= 2)
        desc_->connect_port(instance_, static_cast<std::uint32_t>(audioOutPorts_[1]), scratchOutR_.data());

    desc_->run(instance_, static_cast<std::uint32_t>(ctx.frames));
    totalFrames_ += ctx.frames;
    if (workerExt_ != nullptr && workerExt_->end_run != nullptr)
        workerExt_->end_run(instance_);

    if (atomOutPort_ < 0)
        return;
    const auto* outSeq = reinterpret_cast<const LV2_Atom_Sequence*>(atomOutBuf_.data());
    if (outSeq->atom.type != urids_.atomSequence || outSeq->atom.size < sizeof(LV2_Atom_Sequence_Body))
        return;

    ioEvents.clear();
    for (const LV2_Atom_Event* ev = lv2_atom_sequence_begin(&outSeq->body);
         ! lv2_atom_sequence_is_end(&outSeq->body, outSeq->atom.size, ev); ev = lv2_atom_sequence_next(ev))
    {
        if (ev->body.type != urids_.midiEvent || ev->body.size < 1)
            continue;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(ev + 1);
        const std::uint8_t status = bytes[0] & 0xF0u;
        const std::uint8_t d1 = ev->body.size > 1 ? bytes[1] : 0u;
        const std::uint8_t d2 = ev->body.size > 2 ? bytes[2] : 0u;
        const std::uint8_t frame =
            static_cast<std::uint8_t>(std::clamp<std::int64_t>(ev->time.frames, 0, ctx.frames - 1));
        if (status == 0xB0u && d1 == 123u)
            ioEvents.push(frame, 0x00u, 0u, 0u);
        else
            ioEvents.push(frame, status, d1, d2);
    }
}

void Lv2AudioNode::setBypassed(bool on) noexcept
{
    bypassed_.store(on, std::memory_order_release);
    if (! on)
    {
        wakeAudio_.store(true, std::memory_order_release);
        requestMicroFade();
    }
}

double Lv2AudioNode::controlValue(int portIndex) const noexcept
{
    const auto it = portToControlSlot_.find(portIndex);
    if (it == portToControlSlot_.end())
        return 0.0;
    return controlSlots_[it->second].shadowValue;
}

bool Lv2AudioNode::setControlValue(int portIndex, double value) noexcept
{
    const auto it = portToControlSlot_.find(portIndex);
    if (it == portToControlSlot_.end())
        return false;
    auto& slot = controlSlots_[it->second];
    const double clamped = std::clamp(value, slot.meta.minValue, slot.meta.maxValue);
    if (! paramQueue_.push({static_cast<int>(it->second), static_cast<float>(clamped)}))
        return false;
    slot.shadowValue = clamped;
    wakeAudio_.store(true, std::memory_order_release);
    return true;
}

void Lv2AudioNode::resetControlsToDefaults() noexcept
{
    for (const auto& p : controlPorts_)
        setControlValue(p.index, p.defaultValue);
    requestMicroFade();
}

int Lv2AudioNode::pageCount() const noexcept
{
    if (! pages_.empty())
        return static_cast<int>(pages_.size());
    return controlPorts_.empty() ? 1 : static_cast<int>((controlPorts_.size() + 5) / 6);
}

void Lv2AudioNode::setPage(int page) noexcept
{
    const int n = pageCount();
    page_ = n > 0 ? std::clamp(page, 0, n - 1) : 0;
}

bool Lv2AudioNode::readKnobs(std::array<Lv2KnobReadout, 6>& out, char outTab[24]) const noexcept
{
    out = {};
    copyTrunc(outTab, 24, "LV2");
    if (! pages_.empty() && page_ >= 0 && static_cast<std::size_t>(page_) < pages_.size())
    {
        const auto& pg = pages_[static_cast<std::size_t>(page_)];
        if (! pg.group.empty())
            copyTrunc(outTab, 24, pg.group);
        bool any = false;
        for (std::size_t i = 0; i < pg.encoders.size() && i < 6; ++i)
        {
            const auto& enc = pg.encoders[i];
            const std::size_t c = enc.slot >= 0 && enc.slot < 6 ? static_cast<std::size_t>(enc.slot) : i;
            auto& k = out[c];
            k.active = true;
            k.stepped = enc.isInt || enc.isToggle;
            k.bipolar = enc.minValue < 0.0 && enc.maxValue > 0.0;
            k.portIndex = enc.index;
            const double v = controlValue(enc.index);
            const double span = enc.maxValue - enc.minValue;
            k.norm = span > 0.0 ? static_cast<float>(std::clamp((v - enc.minValue) / span, 0.0, 1.0)) : 0.0f;
            copyTrunc(k.label, sizeof(k.label), enc.label.empty() ? enc.symbol : enc.label);
            std::snprintf(k.valueText, sizeof(k.valueText), enc.isInt || enc.isToggle ? "%.0f" : "%.2f", v);
            any = true;
        }
        return any;
    }

    const std::size_t base = static_cast<std::size_t>(std::max(0, page_)) * 6;
    bool any = false;
    for (std::size_t c = 0; c < 6; ++c)
    {
        if (base + c >= controlPorts_.size())
            break;
        const auto& p = controlPorts_[base + c];
        auto& k = out[c];
        k.active = true;
        k.stepped = p.isInt || p.isToggle;
        k.bipolar = p.minValue < 0.0 && p.maxValue > 0.0;
        k.portIndex = p.index;
        const double v = controlValue(p.index);
        const double span = p.maxValue - p.minValue;
        k.norm = span > 0.0 ? static_cast<float>(std::clamp((v - p.minValue) / span, 0.0, 1.0)) : 0.0f;
        copyTrunc(k.label, sizeof(k.label), ! p.shortLabel.empty() ? p.shortLabel : p.name);
        std::snprintf(k.valueText, sizeof(k.valueText), k.stepped ? "%.0f" : "%.2f", v);
        any = true;
    }
    return any;
}

bool Lv2AudioNode::turnKnob(int col0, int detents, bool fine) noexcept
{
    if (col0 < 0 || col0 >= 6 || detents == 0)
        return false;
    std::array<Lv2KnobReadout, 6> bank{};
    char tab[24]{};
    if (! readKnobs(bank, tab) || ! bank[static_cast<std::size_t>(col0)].active)
        return false;
    const int portIdx = bank[static_cast<std::size_t>(col0)].portIndex;
    const auto it = portToControlSlot_.find(portIdx);
    if (it == portToControlSlot_.end())
        return false;
    const auto& meta = controlSlots_[it->second].meta;
    const double cur = controlSlots_[it->second].shadowValue;
    double next = cur;
    if (meta.isInt || meta.isToggle)
        next = std::round(cur) + static_cast<double>(detents);
    else
    {
        const double span = meta.maxValue - meta.minValue;
        next = cur + static_cast<double>(detents) * span * (fine ? 0.005 : 0.025);
    }
    next = std::clamp(next, meta.minValue, meta.maxValue);
    return next != cur && setControlValue(portIdx, next);
}

bool Lv2AudioNode::pushKnob(int col0) noexcept
{
    if (col0 < 0 || col0 >= 6)
        return false;
    std::array<Lv2KnobReadout, 6> bank{};
    char tab[24]{};
    if (! readKnobs(bank, tab) || ! bank[static_cast<std::size_t>(col0)].active)
        return false;
    const int portIdx = bank[static_cast<std::size_t>(col0)].portIndex;
    const auto it = portToControlSlot_.find(portIdx);
    if (it == portToControlSlot_.end())
        return false;
    return setControlValue(portIdx, controlSlots_[it->second].meta.defaultValue);
}

std::string Lv2AudioNode::saveStateBase64() const
{
    juce::DynamicObject::Ptr root(new juce::DynamicObject());
    root->setProperty("version", 1);
    root->setProperty("uri", juce::String(uri_));

    juce::Array<juce::var> controls;
    for (const auto& s : controlSlots_)
    {
        juce::Array<juce::var> pair;
        pair.add(s.meta.index);
        pair.add(s.shadowValue);
        controls.add(juce::var(pair));
    }
    root->setProperty("controls", controls);

    if (stateExt_ != nullptr && stateExt_->save != nullptr && instance_ != nullptr)
    {
        StateStorageCtx sctx{&urids_, {}};
        auto storeFn = [](LV2_State_Handle handle, std::uint32_t key, const void* value, std::size_t size,
                          std::uint32_t type, std::uint32_t flags) -> LV2_State_Status
        {
            if (handle == nullptr || (size > 0 && value == nullptr))
                return LV2_STATE_ERR_UNKNOWN;
            auto* ctx = static_cast<StateStorageCtx*>(handle);
            const char* kUri = ctx->urids->unmap(key);
            const char* tUri = ctx->urids->unmap(type);
            if (kUri == nullptr || tUri == nullptr)
                return LV2_STATE_ERR_BAD_TYPE;
            StoredAtomProperty prop;
            prop.keyUri = kUri;
            prop.typeUri = tUri;
            prop.flags = flags;
            if (size > 0)
                prop.bytesBase64 = juce::Base64::toBase64(value, size).toStdString();
            ctx->props.push_back(std::move(prop));
            return LV2_STATE_SUCCESS;
        };
        if (stateExt_->save(instance_, storeFn, &sctx, LV2_STATE_IS_PORTABLE | LV2_STATE_IS_POD,
                            featuresList_.data()) == LV2_STATE_SUCCESS)
        {
            juce::Array<juce::var> propsArr;
            for (const auto& p : sctx.props)
            {
                juce::DynamicObject::Ptr po(new juce::DynamicObject());
                po->setProperty("key", juce::String(p.keyUri));
                po->setProperty("type", juce::String(p.typeUri));
                po->setProperty("flags", static_cast<int>(p.flags));
                po->setProperty("data", juce::String(p.bytesBase64));
                propsArr.add(juce::var(po.get()));
            }
            root->setProperty("properties", propsArr);
        }
    }

    const juce::String json = juce::JSON::toString(juce::var(root.get()), true, 17);
    return std::string(kLv2StatePrefix) +
           juce::Base64::toBase64(json.toRawUTF8(), json.getNumBytesAsUTF8()).toStdString();
}

bool Lv2AudioNode::loadStateBase64(std::string_view b64)
{
    if (! b64.starts_with(kLv2StatePrefix))
        return false;
    b64.remove_prefix(kLv2StatePrefix.size());
    juce::MemoryOutputStream decoded;
    if (! juce::Base64::convertFromBase64(decoded, juce::String::fromUTF8(b64.data(), static_cast<int>(b64.size()))))
        return false;
    const auto parsed = juce::JSON::parse(decoded.toString());
    if (! parsed.isObject())
        return false;

    if (const auto* controls = parsed["controls"].getArray())
    {
        for (const auto& item : *controls)
        {
            const auto* pair = item.getArray();
            if (pair == nullptr || pair->size() != 2)
                return false;
            const auto& idxVar = (*pair)[0];
            const auto& valVar = (*pair)[1];
            if (idxVar.isBool() || ! (idxVar.isInt() || idxVar.isInt64()) || valVar.isBool() ||
                ! (valVar.isDouble() || valVar.isInt() || valVar.isInt64()))
                return false;
            const int portIdx = static_cast<int>(idxVar);
            const double val = static_cast<double>(valVar);
            if (! std::isfinite(val))
                return false;
            setControlValue(portIdx, val);
        }
    }

    if (stateExt_ != nullptr && stateExt_->restore != nullptr && instance_ != nullptr)
    {
        if (const auto* props = parsed["properties"].getArray())
        {
            struct DecodedProp
            {
                LV2_URID key = 0;
                LV2_URID type = 0;
                std::uint32_t flags = 0;
                juce::MemoryBlock data;
            };
            std::vector<DecodedProp> decodedProps;
            for (const auto& entry : *props)
            {
                if (! entry.isObject())
                    continue;
                DecodedProp dp;
                dp.key = urids_.map(entry["key"].toString().toRawUTF8());
                dp.type = urids_.map(entry["type"].toString().toRawUTF8());
                dp.flags = static_cast<std::uint32_t>(static_cast<int>(entry["flags"]));
                const auto dataB64 = entry["data"].toString();
                if (dataB64.isNotEmpty())
                {
                    juce::MemoryOutputStream mos;
                    if (juce::Base64::convertFromBase64(mos, dataB64))
                        dp.data = mos.getMemoryBlock();
                }
                decodedProps.push_back(std::move(dp));
            }
            auto retrieveFn = [](LV2_State_Handle handle, std::uint32_t key, std::size_t* size, std::uint32_t* type,
                                 std::uint32_t* flags) -> const void*
            {
                const auto* vec = static_cast<const std::vector<DecodedProp>*>(handle);
                for (const auto& dp : *vec)
                {
                    if (dp.key == key)
                    {
                        if (size != nullptr)
                            *size = dp.data.getSize();
                        if (type != nullptr)
                            *type = dp.type;
                        if (flags != nullptr)
                            *flags = dp.flags;
                        return dp.data.getData();
                    }
                }
                return nullptr;
            };
            stateExt_->restore(instance_, retrieveFn, &decodedProps, LV2_STATE_IS_PORTABLE | LV2_STATE_IS_POD,
                               featuresList_.data());
        }
    }

    requestMicroFade(); // Pitfall #5: smooth 2 ms micro-fade on state/preset restore
    return true;
}

std::vector<std::string> Lv2AudioNode::advertisedFeatureUris() const
{
    std::vector<std::string> out;
    for (const LV2_Feature* f : featuresList_)
        if (f != nullptr && f->URI != nullptr)
            out.emplace_back(f->URI);
    return out;
}

// ---------------------------------------------------------------------------------------------- Lv2HostService

namespace
{
namespace fs = std::filesystem;

struct TtlToken
{
    enum class Kind
    {
        Iri,    // <...>
        String, // "..."
        Ident,  // prefix:local, @prefix, a, numbers, keywords
        Punct   // [ ] ; , .
    };
    Kind kind = Kind::Ident;
    std::string text{};
};

std::vector<TtlToken> tokenizeTtl(std::string_view src)
{
    std::vector<TtlToken> out;
    const std::size_t n = src.size();
    std::size_t i = 0;
    while (i < n)
    {
        const char c = src[i];
        if (std::isspace(static_cast<unsigned char>(c)))
        {
            ++i;
            continue;
        }
        if (c == '#')
        {
            while (i < n && src[i] != '\n')
                ++i;
            continue;
        }
        if (c == '<')
        {
            std::size_t j = i + 1;
            while (j < n && src[j] != '>')
                ++j;
            out.push_back({TtlToken::Kind::Iri, std::string(src.substr(i + 1, j - (i + 1)))});
            i = j < n ? j + 1 : n;
            continue;
        }
        if (c == '"')
        {
            const bool triple = (i + 2 < n && src[i + 1] == '"' && src[i + 2] == '"');
            std::string val;
            i += triple ? 3 : 1;
            while (i < n)
            {
                if (triple)
                {
                    if (i + 2 < n && src[i] == '"' && src[i + 1] == '"' && src[i + 2] == '"')
                    {
                        i += 3;
                        break;
                    }
                    val.push_back(src[i++]);
                }
                else
                {
                    if (src[i] == '\\' && i + 1 < n)
                    {
                        val.push_back(src[i + 1]);
                        i += 2;
                        continue;
                    }
                    if (src[i] == '"')
                    {
                        ++i;
                        break;
                    }
                    val.push_back(src[i++]);
                }
            }
            if (i < n && src[i] == '@')
            {
                while (i < n && ! std::isspace(static_cast<unsigned char>(src[i])) && src[i] != ';' && src[i] != ',' &&
                       src[i] != '.' && src[i] != ']')
                    ++i;
            }
            out.push_back({TtlToken::Kind::String, std::move(val)});
            continue;
        }
        if (c == '[' || c == ']' || c == ';' || c == ',')
        {
            out.push_back({TtlToken::Kind::Punct, std::string(1, c)});
            ++i;
            continue;
        }
        if (c == '.' && (i + 1 >= n || std::isspace(static_cast<unsigned char>(src[i + 1])) || src[i + 1] == '#'))
        {
            out.push_back({TtlToken::Kind::Punct, "."});
            ++i;
            continue;
        }
        const std::size_t start = i;
        while (i < n && ! std::isspace(static_cast<unsigned char>(src[i])) && src[i] != '[' && src[i] != ']' &&
               src[i] != ';' && src[i] != ',' && src[i] != '#' && src[i] != '<' && src[i] != '"')
        {
            if (src[i] == '.' &&
                (i + 1 >= n || std::isspace(static_cast<unsigned char>(src[i + 1])) || src[i + 1] == ';'))
                break;
            ++i;
        }
        if (i > start)
            out.push_back({TtlToken::Kind::Ident, std::string(src.substr(start, i - start))});
        else
            ++i;
    }
    return out;
}

std::string expandCurie(const TtlToken& tok, const std::unordered_map<std::string, std::string>& prefixes)
{
    if (tok.kind == TtlToken::Kind::Iri)
        return tok.text;
    if (tok.kind != TtlToken::Kind::Ident)
        return tok.text;
    if (tok.text == "a")
        return "http://www.w3.org/1999/02/22-rdf-syntax-ns#type";
    const auto colon = tok.text.find(':');
    if (colon == std::string::npos)
        return tok.text;
    const std::string pfx = tok.text.substr(0, colon);
    const std::string local = tok.text.substr(colon + 1);
    if (auto it = prefixes.find(pfx); it != prefixes.end())
        return it->second + local;
    return tok.text;
}

std::string readTextFileLimited(const fs::path& p, std::size_t maxBytes = 2u * 1024u * 1024u)
{
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (ec || sz > maxBytes)
        return {};
    std::ifstream ifs(p, std::ios::in | std::ios::binary);
    if (! ifs)
        return {};
    std::string data(static_cast<std::size_t>(sz), '\0');
    ifs.read(data.data(), static_cast<std::streamsize>(sz));
    data.resize(static_cast<std::size_t>(ifs.gcount()));
    return data;
}

std::string makeShortLabel(std::string_view name, std::string_view symbol)
{
    std::string_view src = ! name.empty() ? name : symbol;
    std::string out;
    out.reserve(8);
    for (char ch : src)
    {
        if (out.size() >= 8)
            break;
        if (std::isalnum(static_cast<unsigned char>(ch)))
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    if (out.empty())
        out = "PARM";
    return out;
}

bool isEffectRdfType(std::string_view typeUri) noexcept
{
    return typeUri == "http://lv2plug.in/ns/lv2core#EffectPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#CompressorPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#DynamicsPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#DelayPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#ReverbPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#FilterPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#DistortionPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#ModulatorPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#AmplifierPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#EQPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#PhaserPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#FlangerPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#ChorusPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#LimiterPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#GatePlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#UtilityPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#SpectralPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#SpatialPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#WaveshaperPlugin" ||
           typeUri == "http://lv2plug.in/ns/lv2core#ConverterPlugin";
}

struct ParsedManifestEntry
{
    std::string uri{};
    std::string binaryRel{};
    std::vector<std::string> seeAlso{};
};

void parseManifestTtl(const fs::path& bundleDir, std::vector<ParsedManifestEntry>& entries)
{
    const std::string text = readTextFileLimited(bundleDir / "manifest.ttl");
    if (text.empty())
        return;
    const auto toks = tokenizeTtl(text);
    std::unordered_map<std::string, std::string> prefixes;
    std::unordered_map<std::string, ParsedManifestEntry> byUri;

    std::size_t i = 0;
    const std::size_t n = toks.size();
    while (i < n)
    {
        if (toks[i].kind == TtlToken::Kind::Ident && (toks[i].text == "@prefix" || toks[i].text == "PREFIX"))
        {
            if (i + 2 < n && toks[i + 2].kind == TtlToken::Kind::Iri)
            {
                std::string pfx = toks[i + 1].text;
                if (! pfx.empty() && pfx.back() == ':')
                    pfx.pop_back();
                prefixes[pfx] = toks[i + 2].text;
            }
            i += 3;
            if (i < n && toks[i].text == ".")
                ++i;
            continue;
        }
        const std::string subj = expandCurie(toks[i], prefixes);
        ++i;
        std::string curPred;
        int depth = 0;
        while (i < n)
        {
            if (toks[i].kind == TtlToken::Kind::Punct)
            {
                if (toks[i].text == "[")
                    ++depth;
                else if (toks[i].text == "]" && depth > 0)
                    --depth;
                else if (toks[i].text == "." && depth == 0)
                {
                    ++i;
                    break;
                }
                else if (toks[i].text == ";" && depth == 0)
                    curPred.clear();
                ++i;
                continue;
            }
            if (depth == 0)
            {
                if (curPred.empty())
                {
                    curPred = expandCurie(toks[i], prefixes);
                }
                else
                {
                    const std::string obj = expandCurie(toks[i], prefixes);
                    if (curPred == "http://lv2plug.in/ns/lv2core#binary")
                    {
                        auto& e = byUri[subj];
                        e.uri = subj;
                        e.binaryRel = obj;
                    }
                    else if (curPred == "http://www.w3.org/2000/01/rdf-schema#seeAlso")
                    {
                        auto& e = byUri[subj];
                        e.uri = subj;
                        e.seeAlso.push_back(obj);
                    }
                }
            }
            ++i;
        }
    }
    for (auto& [u, e] : byUri)
        if (! e.binaryRel.empty() || ! e.seeAlso.empty())
            entries.push_back(std::move(e));
}

struct ScannedPortRaw
{
    int index = -1;
    bool isAudio = false;
    bool isControl = false;
    bool isAtom = false;
    bool isInput = false;
    bool isOutput = false;
    bool isSidechain = false;
    bool isLatency = false;
    bool isLog = false;
    bool isInt = false;
    bool isToggle = false;
    std::string symbol{};
    std::string name{};
    double defVal = 0.0;
    double minVal = 0.0;
    double maxVal = 1.0;
    bool hasDef = false;
};

void parsePluginTtlInto(const fs::path& ttlPath, std::unordered_map<std::string, Lv2ScannedBundle>& bundles)
{
    const std::string text = readTextFileLimited(ttlPath);
    if (text.empty())
        return;
    const auto toks = tokenizeTtl(text);
    std::unordered_map<std::string, std::string> prefixes;
    std::unordered_map<std::string, std::vector<ScannedPortRaw>> portsByUri;

    std::size_t i = 0;
    const std::size_t n = toks.size();
    while (i < n)
    {
        if (toks[i].kind == TtlToken::Kind::Ident && (toks[i].text == "@prefix" || toks[i].text == "PREFIX"))
        {
            if (i + 2 < n && toks[i + 2].kind == TtlToken::Kind::Iri)
            {
                std::string pfx = toks[i + 1].text;
                if (! pfx.empty() && pfx.back() == ':')
                    pfx.pop_back();
                prefixes[pfx] = toks[i + 2].text;
            }
            i += 3;
            if (i < n && toks[i].text == ".")
                ++i;
            continue;
        }
        const std::string subj = expandCurie(toks[i], prefixes);
        auto itBundle = bundles.find(subj);
        const bool trackSubj = (itBundle != bundles.end());
        ++i;

        std::string curPred;
        int depth = 0;
        std::string portPred;
        ScannedPortRaw curPort{};

        while (i < n)
        {
            const auto& tk = toks[i];
            if (tk.kind == TtlToken::Kind::Punct)
            {
                if (tk.text == "[")
                {
                    ++depth;
                    if (trackSubj && depth == 1 && curPred == "http://lv2plug.in/ns/lv2core#port")
                    {
                        curPort = ScannedPortRaw{};
                        portPred.clear();
                    }
                }
                else if (tk.text == "]")
                {
                    if (trackSubj && depth == 1 && curPred == "http://lv2plug.in/ns/lv2core#port")
                    {
                        if (curPort.index >= 0)
                            portsByUri[subj].push_back(std::move(curPort));
                        curPort = ScannedPortRaw{};
                        portPred.clear();
                    }
                    if (depth > 0)
                        --depth;
                }
                else if (tk.text == "." && depth == 0)
                {
                    ++i;
                    break;
                }
                else if (tk.text == ";" && depth == 0)
                {
                    curPred.clear();
                }
                else if (tk.text == ";" && depth == 1)
                {
                    portPred.clear();
                }
                ++i;
                continue;
            }

            if (depth == 0)
            {
                if (curPred.empty())
                {
                    curPred = expandCurie(tk, prefixes);
                }
                else if (trackSubj)
                {
                    if (curPred == "http://usefulinc.com/ns/doap#name" && tk.kind == TtlToken::Kind::String)
                    {
                        if (itBundle->second.name.empty())
                            itBundle->second.name = tk.text;
                    }
                    else if (curPred == "http://www.w3.org/1999/02/22-rdf-syntax-ns#type")
                    {
                        const std::string tUri = expandCurie(tk, prefixes);
                        if (tUri == "http://lv2plug.in/ns/lv2core#InstrumentPlugin")
                        {
                            itBundle->second.isInstrument = true;
                            if (itBundle->second.category.empty())
                                itBundle->second.category = "Synth";
                        }
                        else if (tUri == "http://lv2plug.in/ns/lv2core#MIDIPlugin")
                        {
                            itBundle->second.isMidiFx = true;
                            itBundle->second.category = "MidiFX";
                        }
                        else if (isEffectRdfType(tUri))
                        {
                            itBundle->second.isEffect = true;
                            if (itBundle->second.category.empty())
                                itBundle->second.category = "Effect";
                        }
                    }
                }
            }
            else if (depth == 1 && trackSubj && curPred == "http://lv2plug.in/ns/lv2core#port")
            {
                if (portPred.empty())
                {
                    portPred = expandCurie(tk, prefixes);
                }
                else
                {
                    const std::string val = expandCurie(tk, prefixes);
                    if (portPred == "http://www.w3.org/1999/02/22-rdf-syntax-ns#type")
                    {
                        if (val == "http://lv2plug.in/ns/lv2core#AudioPort")
                            curPort.isAudio = true;
                        else if (val == "http://lv2plug.in/ns/lv2core#ControlPort")
                            curPort.isControl = true;
                        else if (val == "http://lv2plug.in/ns/ext/atom#AtomPort" ||
                                 val == "http://lv2plug.in/ns/ext/event#EventPort")
                            curPort.isAtom = true;
                        else if (val == "http://lv2plug.in/ns/lv2core#InputPort")
                            curPort.isInput = true;
                        else if (val == "http://lv2plug.in/ns/lv2core#OutputPort")
                            curPort.isOutput = true;
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#index")
                    {
                        curPort.index = std::atoi(tk.text.c_str());
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#symbol")
                    {
                        curPort.symbol = tk.text;
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#name")
                    {
                        curPort.name = tk.text;
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#default")
                    {
                        curPort.defVal = std::strtod(tk.text.c_str(), nullptr);
                        curPort.hasDef = true;
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#minimum")
                    {
                        curPort.minVal = std::strtod(tk.text.c_str(), nullptr);
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#maximum")
                    {
                        curPort.maxVal = std::strtod(tk.text.c_str(), nullptr);
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#portProperty")
                    {
                        if (val == "http://lv2plug.in/ns/lv2core#toggled")
                            curPort.isToggle = true;
                        else if (val == "http://lv2plug.in/ns/lv2core#integer")
                            curPort.isInt = true;
                        else if (val == "http://lv2plug.in/ns/ext/port-props#logarithmic")
                            curPort.isLog = true;
                        else if (val == "http://lv2plug.in/ns/ext/port-props#isSideChain")
                            curPort.isSidechain = true;
                    }
                    else if (portPred == "http://lv2plug.in/ns/lv2core#designation" &&
                             val == "http://lv2plug.in/ns/lv2core#latency")
                    {
                        curPort.isLatency = true;
                    }
                }
            }
            ++i;
        }
    }

    for (auto& [uri, rawPorts] : portsByUri)
    {
        auto it = bundles.find(uri);
        if (it == bundles.end() || rawPorts.empty())
            continue;
        auto& b = it->second;
        b.portLayout = {};
        b.controlPorts.clear();
        std::sort(rawPorts.begin(), rawPorts.end(),
                  [](const ScannedPortRaw& a, const ScannedPortRaw& c) { return a.index < c.index; });
        for (const auto& rp : rawPorts)
        {
            if (rp.isAudio && rp.isInput)
            {
                if (rp.isSidechain)
                    b.portLayout.sidechainInPorts.push_back(rp.index);
                else
                    b.portLayout.audioInPorts.push_back(rp.index);
            }
            else if (rp.isAudio && rp.isOutput)
            {
                b.portLayout.audioOutPorts.push_back(rp.index);
            }
            else if (rp.isAtom && rp.isInput && b.portLayout.atomInPort < 0)
            {
                b.portLayout.atomInPort = rp.index;
            }
            else if (rp.isAtom && rp.isOutput && b.portLayout.atomOutPort < 0)
            {
                b.portLayout.atomOutPort = rp.index;
            }
            else if (rp.isControl && rp.isOutput && rp.isLatency && b.portLayout.latencyOutPort < 0)
            {
                b.portLayout.latencyOutPort = rp.index;
            }
            else if (rp.isControl && rp.isInput)
            {
                ZynControlPort cp;
                cp.index = rp.index;
                cp.symbol = rp.symbol;
                cp.name = rp.name.empty() ? rp.symbol : rp.name;
                cp.shortLabel = makeShortLabel(cp.name, cp.symbol);
                cp.minValue = rp.minVal;
                cp.maxValue = rp.maxVal > rp.minVal ? rp.maxVal : (rp.minVal + 1.0);
                cp.defaultValue = rp.hasDef ? std::clamp(rp.defVal, cp.minValue, cp.maxValue) : cp.minValue;
                cp.isLog = rp.isLog;
                cp.isInt = rp.isInt;
                cp.isToggle = rp.isToggle;
                b.controlPorts.push_back(std::move(cp));
            }
        }
        if (! b.isInstrument && ! b.isEffect && ! b.isMidiFx)
        {
            if (b.portLayout.audioInPorts.empty() && ! b.portLayout.audioOutPorts.empty() &&
                b.portLayout.atomInPort >= 0)
                b.isInstrument = true;
            else if (! b.portLayout.audioInPorts.empty() && ! b.portLayout.audioOutPorts.empty())
                b.isEffect = true;
            else if (b.portLayout.atomInPort >= 0 && b.portLayout.atomOutPort >= 0 &&
                     b.portLayout.audioOutPorts.empty())
                b.isMidiFx = true;
        }
    }
}

std::vector<ZynUiPage> buildDefaultPages(const std::vector<ZynControlPort>& ports)
{
    std::vector<ZynUiPage> pages;
    for (std::size_t i = 0; i < ports.size(); i += 6)
    {
        ZynUiPage page;
        page.pageIndex = static_cast<int>(i / 6);
        page.bank = page.pageIndex / 4;
        page.bar = (page.pageIndex % 4) + 1;
        page.group = "PARAMS";
        for (std::size_t col = 0; col < 6 && (i + col) < ports.size(); ++col)
        {
            const auto& cp = ports[i + col];
            ZynEncoderSlot slot;
            slot.slot = static_cast<int>(col);
            slot.index = cp.index;
            slot.symbol = cp.symbol;
            slot.label = cp.shortLabel.empty() ? makeShortLabel(cp.name, cp.symbol) : cp.shortLabel;
            slot.defaultValue = cp.defaultValue;
            slot.minValue = cp.minValue;
            slot.maxValue = cp.maxValue;
            slot.isLog = cp.isLog;
            slot.isInt = cp.isInt;
            slot.isToggle = cp.isToggle;
            page.encoders.push_back(std::move(slot));
        }
        pages.push_back(std::move(page));
    }
    return pages;
}
} // namespace

Lv2HostService::Lv2HostService(engine::EngineBridge& bridge, ZynCatalog catalog, ZynthianPathResolver resolver,
                               double sampleRate, std::function<void(const std::string&)> log)
    : bridge_(&bridge), catalog_(std::move(catalog)), resolver_(std::move(resolver)),
      sampleRate_(sampleRate > 0.0 ? sampleRate : 44100.0), log_(std::move(log))
{
}

Lv2HostService::~Lv2HostService()
{
    unmountAll();
}

std::size_t Lv2HostService::scanLv2Paths()
{
    scannedBundles_.clear();
    std::error_code ec;
    for (const auto& rootStr : resolver_.lv2Paths())
    {
        const fs::path root(rootStr);
        if (! fs::is_directory(root, ec))
            continue;
        for (const auto& entry : fs::directory_iterator(root, ec))
        {
            if (ec || ! entry.is_directory(ec))
                continue;
            const fs::path bundleDir = entry.path();
            if (bundleDir.extension() != ".lv2")
                continue;
            const fs::path manifest = bundleDir / "manifest.ttl";
            if (! fs::is_regular_file(manifest, ec))
                continue;

            std::vector<ParsedManifestEntry> mEntries;
            parseManifestTtl(bundleDir, mEntries);
            std::unordered_map<std::string, Lv2ScannedBundle> bundlePlugins;
            std::vector<fs::path> seeAlsoPaths;

            for (const auto& me : mEntries)
            {
                if (me.uri.empty() || me.binaryRel.empty())
                    continue;
                if (me.binaryRel.find("..") != std::string::npos || me.binaryRel.find('\0') != std::string::npos)
                    continue;
                const fs::path soPath = (bundleDir / fs::path(me.binaryRel)).lexically_normal();
                if (! fs::is_regular_file(soPath, ec))
                    continue;
                Lv2ScannedBundle sb;
                sb.uri = me.uri;
                sb.bundlePath = bundleDir.generic_string();
                sb.soPath = soPath.generic_string();
                bundlePlugins[me.uri] = std::move(sb);
                for (const auto& sa : me.seeAlso)
                {
                    if (sa.find("..") != std::string::npos || sa.find('\0') != std::string::npos)
                        continue;
                    const fs::path ttl = (bundleDir / fs::path(sa)).lexically_normal();
                    if (fs::is_regular_file(ttl, ec) &&
                        std::find(seeAlsoPaths.begin(), seeAlsoPaths.end(), ttl) == seeAlsoPaths.end())
                        seeAlsoPaths.push_back(ttl);
                }
            }
            for (const auto& ttl : seeAlsoPaths)
                parsePluginTtlInto(ttl, bundlePlugins);

            for (auto& [uri, sb] : bundlePlugins)
            {
                if (sb.name.empty())
                {
                    const auto slash = uri.find_last_of('/');
                    sb.name = slash != std::string::npos && slash + 1 < uri.size() ? uri.substr(slash + 1) : uri;
                }
                scannedBundles_[uri] = std::move(sb);
            }
        }
    }
    return scannedBundles_.size();
}

bool Lv2HostService::isBundleInstalled(std::string_view uri) const noexcept
{
    return scannedBundles_.find(std::string(uri)) != scannedBundles_.end();
}

std::string Lv2HostService::resolveBundleSo(std::string_view uriOrPath, std::string& bundleOut) const
{
    if (uriOrPath.empty())
        return {};
    if (const auto it = scannedBundles_.find(std::string(uriOrPath)); it != scannedBundles_.end())
    {
        bundleOut = it->second.bundlePath;
        return it->second.soPath;
    }
    if (auto res = resolver_.resolve(uriOrPath))
    {
        const juce::File f(res.value());
        if (f.existsAsFile() && f.hasFileExtension(".so"))
        {
            bundleOut = f.getParentDirectory().getFullPathName().toStdString();
            return f.getFullPathName().toStdString();
        }
        if (f.isDirectory())
        {
            bundleOut = f.getFullPathName().toStdString();
            for (const auto& child : f.findChildFiles(juce::File::findFiles, false, "*.so"))
                return child.getFullPathName().toStdString();
        }
    }
    return {};
}

bool Lv2HostService::mount(int scene0, int track0, const core::model::PluginTrack& spec)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return false;
    return mountSlot(
        slots_[idx(scene0, track0)],
        {engine::SwapSlot::TrackPlugin, static_cast<std::uint8_t>(scene0), static_cast<std::uint8_t>(track0)}, spec,
        false, false, false);
}

bool Lv2HostService::mountEffect(int scene0, int slot, const core::model::PluginTrack& spec)
{
    if (scene0 < 0 || scene0 >= 16 || slot < 0 || slot >= engine::kPluginFxSlots)
        return false;
    return mountSlot(effects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + slot)],
                     engine::pluginFxSwap(scene0, slot), spec, true, false, false);
}

bool Lv2HostService::mountMidiFx(int scene0, int track0, int unit, std::string_view uri)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16 || unit < 0 || unit >= engine::kMidiFxSlots)
        return false;
    auto& slot = midiFx_[midiIdx(scene0, track0, unit)];
    const auto swap = engine::midiFxSwap(scene0, track0, unit);
    if (uri.empty())
    {
        clearSlot(slot, swap);
        return true;
    }
    core::model::PluginTrack spec{};
    spec.backend = "lv2";
    spec.uri = std::string(uri);
    spec.pluginId = spec.uri;
    return mountSlot(slot, swap, spec, false, true, false);
}

bool Lv2HostService::mountSlot(Slot& slot, engine::SwapSlot swapSlot, const core::model::PluginTrack& spec, bool effect,
                               bool midiFx, bool recall)
{
    const std::string targetUri = ! spec.uri.empty() ? spec.uri : spec.pluginId;
    const ZynPluginEntry* entry = catalog_.findByUri(targetUri);
    const auto scannedIt = scannedBundles_.find(targetUri);
    const Lv2ScannedBundle* scanned = scannedIt != scannedBundles_.end() ? &scannedIt->second : nullptr;

    Lv2CreateConfig cfg{};
    cfg.uri = targetUri;
    cfg.sampleRate = sampleRate_;
    cfg.effect = effect || (scanned != nullptr && scanned->isEffect);
    cfg.midiEffect = midiFx || (scanned != nullptr && scanned->isMidiFx);
    cfg.pathResolver = resolver_;
    if (entry != nullptr)
        cfg.catalogEntry = *entry;
    else
    {
        cfg.catalogEntry.uri = targetUri;
        cfg.catalogEntry.name = ! spec.name.empty()
                                    ? spec.name
                                    : (scanned != nullptr && ! scanned->name.empty() ? scanned->name : targetUri);
        cfg.catalogEntry.cpuTier = spec.cpuTier;
        cfg.catalogEntry.allowInRack64 = spec.allowInRack64;
        cfg.catalogEntry.midiFxCapable = cfg.midiEffect;
    }
    if (scanned != nullptr)
    {
        cfg.portLayout = scanned->portLayout;
        if (cfg.catalogEntry.controlPorts.empty() && ! scanned->controlPorts.empty())
            cfg.catalogEntry.controlPorts = scanned->controlPorts;
        if (cfg.catalogEntry.name.empty() || cfg.catalogEntry.name == targetUri)
            cfg.catalogEntry.name = scanned->name;
    }
    if (cfg.catalogEntry.pages.empty() && ! cfg.catalogEntry.controlPorts.empty())
        cfg.catalogEntry.pages = buildDefaultPages(cfg.catalogEntry.controlPorts);

    std::string bundlePath;
    cfg.soPath = resolveBundleSo(! spec.path.empty() ? spec.path : targetUri, bundlePath);
    cfg.bundlePath = bundlePath;
    if (cfg.soPath.empty())
    {
        if (log_)
            log_("LV2 mount failed: cannot resolve .so for " + targetUri);
        return false;
    }

    std::string err;
    Lv2AudioNode* node = Lv2AudioNode::create(cfg, err);
    if (node == nullptr)
    {
        if (log_)
            log_("LV2 mount failed uri=" + targetUri + " err=" + err);
        return false;
    }
    if (! spec.stateBase64.empty())
        node->loadStateBase64(spec.stateBase64);
    node->setBypassed(spec.bypass);

    PendingMount prepared{std::unique_ptr<Lv2AudioNode>(node), spec};
    if (prepared.spec.name.empty())
        prepared.spec.name = node->name();
    if (postMount(slot, swapSlot, prepared))
    {
        slot.pending.reset();
        return true;
    }
    if (! recall)
        return false;
    slot.pending = std::make_unique<PendingMount>(std::move(prepared));
    slot.pendingClear = false;
    return true;
}

bool Lv2HostService::postMount(Slot& slot, engine::SwapSlot swapSlot, PendingMount& prepared)
{
    auto* node = prepared.node.get();
    const bool transferOwnership = bridge_ != nullptr && bridge_->ownsObjectSwaps();
    if (transferOwnership)
        node->retain();
    if (bridge_ == nullptr || ! bridge_->post(engine::ObjectSwap{swapSlot, node}))
    {
        if (transferOwnership)
            node->release();
        return false;
    }
    if (slot.node != nullptr)
        slot.node->release();
    slot.node = prepared.node.release();
    slot.spec = std::move(prepared.spec);
    slot.pendingClear = false;
    ++changes_;
    return true;
}

void Lv2HostService::clearSlot(Slot& slot, engine::SwapSlot swapSlot)
{
    slot.pending.reset();
    if (slot.node == nullptr && slot.spec.uri.empty() && slot.spec.path.empty() && slot.spec.pluginId.empty())
        return;
    if (bridge_ != nullptr && ! bridge_->post(engine::ObjectSwap{swapSlot, nullptr}))
    {
        slot.pendingClear = true;
        return;
    }
    slot.pendingClear = false;
    if (slot.node != nullptr)
    {
        slot.node->release();
        slot.node = nullptr;
    }
    slot.spec = {};
    ++changes_;
}

void Lv2HostService::unmount(int scene0, int track0)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return;
    clearSlot(slots_[idx(scene0, track0)],
              {engine::SwapSlot::TrackPlugin, static_cast<std::uint8_t>(scene0), static_cast<std::uint8_t>(track0)});
}

void Lv2HostService::unmountEffect(int scene0, int slot)
{
    if (scene0 < 0 || scene0 >= 16 || slot < 0 || slot >= engine::kPluginFxSlots)
        return;
    clearSlot(effects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + slot)],
              engine::pluginFxSwap(scene0, slot));
}

void Lv2HostService::unmountMidiFx(int scene0, int track0, int unit)
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16 || unit < 0 || unit >= engine::kMidiFxSlots)
        return;
    clearSlot(midiFx_[midiIdx(scene0, track0, unit)], engine::midiFxSwap(scene0, track0, unit));
}

void Lv2HostService::unmountAll()
{
    for (int s = 0; s < 16; ++s)
    {
        for (int t = 0; t < 16; ++t)
        {
            unmount(s, t);
            for (int u = 0; u < engine::kMidiFxSlots; ++u)
                unmountMidiFx(s, t, u);
        }
        for (int i = 0; i < engine::kPluginFxSlots; ++i)
            unmountEffect(s, i);
    }
}

Lv2AudioNode* Lv2HostService::mounted(int scene0, int track0) const noexcept
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return nullptr;
    const auto& s = slots_[idx(scene0, track0)];
    return s.pending || s.pendingClear ? nullptr : s.node;
}

Lv2AudioNode* Lv2HostService::mountedEffect(int scene0, int slot) const noexcept
{
    if (scene0 < 0 || scene0 >= 16 || slot < 0 || slot >= engine::kPluginFxSlots)
        return nullptr;
    const auto& s = effects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + slot)];
    return s.pending || s.pendingClear ? nullptr : s.node;
}

Lv2AudioNode* Lv2HostService::mountedMidiFx(int scene0, int track0, int unit) const noexcept
{
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16 || unit < 0 || unit >= engine::kMidiFxSlots)
        return nullptr;
    const auto& s = midiFx_[midiIdx(scene0, track0, unit)];
    return s.pending || s.pendingClear ? nullptr : s.node;
}

const core::model::PluginTrack& Lv2HostService::mountedSpec(int scene0, int track0,
                                                            std::optional<int> effectSlot) const noexcept
{
    static const core::model::PluginTrack empty;
    if (scene0 < 0 || scene0 >= 16 || track0 < 0 || track0 >= 16)
        return empty;
    if (effectSlot)
    {
        if (*effectSlot < 0 || *effectSlot >= engine::kPluginFxSlots)
            return empty;
        return effects_[static_cast<std::size_t>(scene0 * engine::kPluginFxSlots + *effectSlot)].spec;
    }
    return slots_[idx(scene0, track0)].spec;
}

bool Lv2HostService::moveTrackPlugins(const core::TrackSwap& swap)
{
    const int s = swap.scene & 15;
    const int a = swap.first & 15;
    const int b = swap.second & 15;
    bool any = false;
    auto checkSwap = [&](Slot& x, Slot& y)
    {
        if (x.node != nullptr || x.pending || y.node != nullptr || y.pending)
            any = true;
        std::swap(x, y);
    };
    checkSwap(slots_[idx(s, a)], slots_[idx(s, b)]);
    checkSwap(effects_[static_cast<std::size_t>(s * engine::kPluginFxSlots + 2 * a)],
              effects_[static_cast<std::size_t>(s * engine::kPluginFxSlots + 2 * b)]);
    checkSwap(effects_[static_cast<std::size_t>(s * engine::kPluginFxSlots + 2 * a + 1)],
              effects_[static_cast<std::size_t>(s * engine::kPluginFxSlots + 2 * b + 1)]);
    for (int u = 0; u < engine::kMidiFxSlots; ++u)
        checkSwap(midiFx_[midiIdx(s, a, u)], midiFx_[midiIdx(s, b, u)]);
    if (any)
        ++changes_;
    return any;
}

void Lv2HostService::syncTrack(const core::model::Project& project, int s, int t, bool fresh)
{
    const auto& tr = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    if (tr.mode == core::model::TrackMode::Plugin && tr.plugin.backend == "lv2" &&
        (! tr.plugin.uri.empty() || ! tr.plugin.path.empty()))
    {
        auto& slot = slots_[idx(s, t)];
        if (fresh || slot.pending || slot.pendingClear || slot.node == nullptr || slot.spec != tr.plugin)
        {
            const engine::SwapSlot swap{engine::SwapSlot::TrackPlugin, static_cast<std::uint8_t>(s),
                                        static_cast<std::uint8_t>(t)};
            if (! mountSlot(slot, swap, tr.plugin, false, false, true))
                clearSlot(slot, swap);
        }
    }
    else if (tr.mode != core::model::TrackMode::Plugin || tr.plugin.backend == "lv2")
        unmount(s, t);

    for (int u = 0; u < engine::kMidiFxSlots; ++u)
    {
        const std::string& mUri = tr.plugin.midiFxIds[static_cast<std::size_t>(u)];
        auto& mSlot = midiFx_[midiIdx(s, t, u)];
        if (tr.mode == core::model::TrackMode::Plugin && ! mUri.empty())
        {
            if (fresh || mSlot.node == nullptr || mSlot.spec.uri != mUri)
                mountMidiFx(s, t, u, mUri);
        }
        else
            unmountMidiFx(s, t, u);
    }
}

void Lv2HostService::syncEffect(const core::model::Project& project, int scene, int slot, bool fresh)
{
    const auto& fx = effectAt(project, scene, slot);
    auto& current = effects_[static_cast<std::size_t>(scene * engine::kPluginFxSlots + slot)];
    if (fx.type == core::model::EffectType::Plugin && fx.plugin.backend == "lv2")
    {
        if (! fresh && ! current.pending && current.node != nullptr && ! current.pendingClear &&
            current.spec == fx.plugin)
            return;
        if (mountSlot(current, engine::pluginFxSwap(scene, slot), fx.plugin, true, false, true))
            return;
    }
    if (fx.type != core::model::EffectType::Plugin || fx.plugin.backend == "lv2")
        clearSlot(current, engine::pluginFxSwap(scene, slot));
}

void Lv2HostService::syncFromProject(const core::model::Project& project)
{
    for (int s = 0; s < 16; ++s)
    {
        for (int i = 0; i < engine::kPluginFxSlots; ++i)
            syncEffect(project, s, i, true);
        for (int t = 0; t < 16; ++t)
            syncTrack(project, s, t, true);
    }
}

void Lv2HostService::syncChanges(const core::ChangeSet& changes, const core::model::Project& project)
{
    for (const auto& path : changes.paths())
    {
        if (path.empty() || path == "project")
        {
            syncFromProject(project);
            return;
        }
        std::string_view rest(path);
        int s = 0, t = 0, unit = 0;
        if (! takeIndex(rest, "scene[", s))
            continue;
        if (rest.empty())
        {
            for (int i = 0; i < engine::kPluginFxSlots; ++i)
                syncEffect(project, s, i, true);
            for (int track = 0; track < 16; ++track)
                syncTrack(project, s, track, true);
            continue;
        }
        if (rest == ".sendFx" || rest == ".masterFx")
        {
            syncEffect(project, s, 2 * engine::kTracks + (rest == ".masterFx" ? 1 : 0), false);
            continue;
        }
        if (! takeIndex(rest, ".track[", t))
            continue;
        if (takeIndex(rest, ".insertFx[", unit) && unit < 2)
        {
            syncEffect(project, s, 2 * t + unit, false);
            continue;
        }
        if (rest.empty())
        {
            syncEffect(project, s, 2 * t, false);
            syncEffect(project, s, 2 * t + 1, false);
        }
        else if (rest != ".plugin" && rest != ".mode")
            continue;
        syncTrack(project, s, t, false);
    }
}

void Lv2HostService::snapshotStates(core::model::Project& project) const
{
    for (int s = 0; s < 16; ++s)
    {
        for (int i = 0; i < engine::kPluginFxSlots; ++i)
        {
            auto& fx = effectAt(project, s, i);
            const auto& slot = effects_[static_cast<std::size_t>(s * engine::kPluginFxSlots + i)];
            if (fx.type == core::model::EffectType::Plugin && fx.plugin.backend == "lv2" && slot.node != nullptr)
                if (auto state = slot.node->saveStateBase64(); ! state.empty())
                    fx.plugin.stateBase64 = std::move(state);
        }
        for (int t = 0; t < 16; ++t)
        {
            const auto& slot = slots_[idx(s, t)];
            auto& tr = project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            if (tr.mode == core::model::TrackMode::Plugin && tr.plugin.backend == "lv2" && slot.node != nullptr)
                if (auto state = slot.node->saveStateBase64(); ! state.empty())
                    tr.plugin.stateBase64 = std::move(state);
        }
    }
}

void Lv2HostService::pollMainThread()
{
    for (int i = 0; i < static_cast<int>(slots_.size()); ++i)
    {
        auto& slot = slots_[static_cast<std::size_t>(i)];
        const engine::SwapSlot swap{engine::SwapSlot::TrackPlugin, static_cast<std::uint8_t>(i / 16),
                                    static_cast<std::uint8_t>(i % 16)};
        if (slot.pending)
        {
            if (postMount(slot, swap, *slot.pending))
                slot.pending.reset();
        }
        else if (slot.pendingClear)
            clearSlot(slot, swap);
    }
    for (int i = 0; i < static_cast<int>(effects_.size()); ++i)
    {
        auto& slot = effects_[static_cast<std::size_t>(i)];
        const auto swap = engine::pluginFxSwap(i / engine::kPluginFxSlots, i % engine::kPluginFxSlots);
        if (slot.pending)
        {
            if (postMount(slot, swap, *slot.pending))
                slot.pending.reset();
        }
        else if (slot.pendingClear)
            clearSlot(slot, swap);
    }
    for (int i = 0; i < static_cast<int>(midiFx_.size()); ++i)
    {
        auto& slot = midiFx_[static_cast<std::size_t>(i)];
        const int s = i / (16 * engine::kMidiFxSlots);
        const int rem = i % (16 * engine::kMidiFxSlots);
        const int t = rem / engine::kMidiFxSlots;
        const int u = rem % engine::kMidiFxSlots;
        const auto swap = engine::midiFxSwap(s, t, u);
        if (slot.pending)
        {
            if (postMount(slot, swap, *slot.pending))
                slot.pending.reset();
        }
        else if (slot.pendingClear)
            clearSlot(slot, swap);
    }
}
} // namespace services::plugin
