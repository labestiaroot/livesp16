// In-process headless LV2 plugin host adapter (0 liblilv, 0 unshare -m, closes Pitfalls #4, #5, #6, #7).
//
// - Resolves plugin bundles and data paths deterministically via ZynCatalog + ZynthianPathResolver
//   (<PREFIX>_ZYN_DATA_DIR + state:mapPath, blocking CWE-22 traversal).
// - Loads .so binaries via dlopen(RTLD_LOCAL | RTLD_NOW) + lv2_descriptor(index).
// - Initializes every lv2:ControlPort to its .ttl/catalog default (jalv -D) and exposes boundedBlockLength
//   (64..256), urid:map/unmap, state:makePath/mapPath/freePath, options:options, and time:Position atoms.
// - Executes LV2_Worker_Schedule off-thread on Core 1 (SCHED_OTHER) via lock-free SPSC queues and applies
//   a 2 ms (88 samples @ 44.1 kHz) micro-fade on state/preset swaps.
#pragma once

#include "core/audio/PluginNode.h"
#include "core/model/Track.h"
#include "core/util/SpscQueue.h"
#include "engine/EngineApi.h"
#include "services/plugin/ZynCatalog.h"
#include "services/plugin/ZynthianPathResolver.h"

#include <lv2/atom/atom.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/options/options.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>
#include <lv2/worker/worker.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace core
{
class ChangeSet;
struct TrackSwap;
namespace model
{
struct Project;
}
} // namespace core

namespace services::plugin
{
struct Lv2PortLayout
{
    std::vector<int> audioInPorts{};
    std::vector<int> audioOutPorts{};
    std::vector<int> sidechainInPorts{};
    int atomInPort = -1;
    int atomOutPort = -1;
    int latencyOutPort = -1;
};

struct Lv2ScannedBundle
{
    std::string uri{};
    std::string name{};
    std::string bundlePath{};
    std::string soPath{};
    std::string category{};
    Lv2PortLayout portLayout{};
    std::vector<ZynControlPort> controlPorts{};
    bool isInstrument = false;
    bool isEffect = false;
    bool isMidiFx = false;
};

struct Lv2CreateConfig
{
    std::string soPath{};
    std::string bundlePath{};
    std::string uri{};
    double sampleRate = 44100.0;
    ZynPluginEntry catalogEntry{};
    Lv2PortLayout portLayout{};
    bool effect = false;
    bool midiEffect = false;
    bool polyphonic = true;
    ZynthianPathResolver pathResolver = ZynthianPathResolver::fromEnvironment();
};

struct Lv2KnobReadout
{
    bool active = false;
    bool stepped = false;
    bool bipolar = false;
    int portIndex = -1;
    float norm = 0.0f;
    char label[24]{};
    char valueText[24]{};
};

class Lv2UridRegistry
{
public:
    Lv2UridRegistry();

    LV2_URID map(const char* uri);
    const char* unmap(LV2_URID urid) const noexcept;

    // Pre-populated standard URIDs (lock-free read on audio thread).
    LV2_URID atomSequence = 0;
    LV2_URID atomEventTransfer = 0;
    LV2_URID atomFrameTime = 0;
    LV2_URID atomObject = 0;
    LV2_URID atomBlank = 0;
    LV2_URID atomInt = 0;
    LV2_URID atomLong = 0;
    LV2_URID atomFloat = 0;
    LV2_URID atomDouble = 0;
    LV2_URID atomBool = 0;
    LV2_URID atomString = 0;
    LV2_URID atomChunk = 0;
    LV2_URID atomPath = 0;
    LV2_URID atomUrid = 0;
    LV2_URID midiEvent = 0;
    LV2_URID timePosition = 0;
    LV2_URID timeFrame = 0;
    LV2_URID timeBpm = 0;
    LV2_URID timeSpeed = 0;
    LV2_URID timeBar = 0;
    LV2_URID timeBeat = 0;
    LV2_URID timeBarBeat = 0;
    LV2_URID timeBeatUnit = 0;
    LV2_URID timeBeatsPerBar = 0;
    LV2_URID bufMinBlock = 0;
    LV2_URID bufMaxBlock = 0;
    LV2_URID bufNominalBlock = 0;
    LV2_URID bufSeqSize = 0;

private:
    mutable std::mutex mutex_;
    std::vector<std::string> idToUri_;
    std::unordered_map<std::string, LV2_URID> uriToId_;
};

class Lv2AudioNode final : public core::audio::PluginAudioNode
{
public:
    static constexpr std::size_t kAtomBufferBytes = 8192;
    static constexpr std::size_t kMaxWorkerPayload = 2048;
    static constexpr std::size_t kWorkerQueueCap = 64;
    static constexpr std::size_t kParamQueueSize = 256;

    static Lv2AudioNode* create(const Lv2CreateConfig& cfg, std::string& errorOut);
    ~Lv2AudioNode() override;

    Lv2AudioNode(const Lv2AudioNode&) = delete;
    Lv2AudioNode& operator=(const Lv2AudioNode&) = delete;

    // ---- audio thread (strictly RT-safe) ----
    void noteOn(int frame, int note, float velocity) noexcept override;
    void noteOff(int frame, int note) noexcept override;
    void allNotesOff(int frame) noexcept override;
    bool process(const core::audio::PluginProcessContext& ctx, float* outL, float* outR) noexcept override;
    void resetEffect() noexcept override;
    int effectLatency() const noexcept override { return latencySamples_; }
    void processEffect(const core::audio::PluginProcessContext& ctx, float* left, float* right) noexcept override;
    void processMidi(const core::audio::PluginProcessContext& ctx,
                     core::audio::PluginMidiBuffer& ioEvents) noexcept override;
    void requestMicroFade() noexcept override;
    bool active() const noexcept override;

    bool supportsSidechain() const noexcept override { return hasSidechain_; }
    bool isMidiEffect() const noexcept override { return isMidiFx_; }
    int cpuTierHint() const noexcept override { return static_cast<int>(cpuTier_); }
    bool allowInRack64() const noexcept override { return allowInRack64_; }
    bool isPolyphonic() const noexcept override { return polyphonic_; }

    // ---- message thread ----
    const std::string& uri() const noexcept { return uri_; }
    const std::string& name() const noexcept { return name_; }
    const std::string& soPath() const noexcept { return soPath_; }
    double sampleRate() const noexcept { return sampleRate_; }
    engine::PluginCpuTier cpuTier() const noexcept { return cpuTier_; }

    bool bypassed() const noexcept { return bypassed_.load(std::memory_order_acquire); }
    void setBypassed(bool on) noexcept;

    std::size_t controlPortCount() const noexcept { return controlPorts_.size(); }
    const std::vector<ZynControlPort>& controlPorts() const noexcept { return controlPorts_; }
    double controlValue(int portIndex) const noexcept;
    bool setControlValue(int portIndex, double value) noexcept;
    void resetControlsToDefaults() noexcept;

    int pageCount() const noexcept;
    int currentPage() const noexcept { return page_; }
    void setPage(int page) noexcept;
    bool readKnobs(std::array<Lv2KnobReadout, 6>& out, char outTab[24]) const noexcept;
    bool turnKnob(int col0, int detents, bool fine) noexcept;
    bool pushKnob(int col0) noexcept;

    std::string saveStateBase64() const;
    bool loadStateBase64(std::string_view b64);

    // Feature inspection for diagnostics/testing.
    std::vector<std::string> advertisedFeatureUris() const;
    bool hasWorkerInterface() const noexcept { return workerExt_ != nullptr; }
    std::uint64_t workerJobsExecuted() const noexcept { return workerJobsExecuted_.load(std::memory_order_relaxed); }

private:
    Lv2AudioNode() = default;

    struct ControlParamEv
    {
        int slotIndex = 0;
        float value = 0.0f;
    };

    struct WorkerPacket
    {
        std::uint32_t size = 0;
        std::array<std::uint8_t, kMaxWorkerPayload> data{};
    };

    struct ControlSlot
    {
        ZynControlPort meta{};
        float rtValue = 0.0f;
        double shadowValue = 0.0;
    };

    bool runAudioBlock(const core::audio::PluginProcessContext& ctx, float* outL, float* outR, const float* inL,
                       const float* inR) noexcept;
    void prepareAtomInput(const core::audio::PluginProcessContext& ctx,
                          const core::audio::PluginMidiBuffer* midiOverride) noexcept;
    void drainControlQueue() noexcept;
    void drainWorkerResponses() noexcept;
    void applyMicroFade(float* outL, float* outR, int frames) noexcept;
    void startWorkerThread();
    void stopWorkerThread() noexcept;
    void workerThreadLoop();

    // LV2 host feature callbacks
    static LV2_URID uridMapCb(LV2_URID_Map_Handle handle, const char* uri) noexcept;
    static const char* uridUnmapCb(LV2_URID_Unmap_Handle handle, LV2_URID urid) noexcept;
    static char* stateMakePathCb(LV2_State_Make_Path_Handle handle, const char* path) noexcept;
    static char* stateMapAbstractCb(LV2_State_Map_Path_Handle handle, const char* absolutePath) noexcept;
    static char* stateMapAbsoluteCb(LV2_State_Map_Path_Handle handle, const char* abstractPath) noexcept;
    static void stateFreePathCb(LV2_State_Free_Path_Handle handle, char* path) noexcept;
    static LV2_Worker_Status workerScheduleCb(LV2_Worker_Schedule_Handle handle, std::uint32_t size,
                                              const void* data) noexcept;
    static LV2_Worker_Status workerRespondCb(LV2_Worker_Respond_Handle handle, std::uint32_t size,
                                             const void* data) noexcept;

    void* dlHandle_ = nullptr;
    const LV2_Descriptor* desc_ = nullptr;
    LV2_Handle instance_ = nullptr;
    const LV2_State_Interface* stateExt_ = nullptr;
    const LV2_Worker_Interface* workerExt_ = nullptr;
    bool activated_ = false;

    std::string uri_;
    std::string name_;
    std::string soPath_;
    std::string bundlePath_;
    double sampleRate_ = 44100.0;
    engine::PluginCpuTier cpuTier_ = engine::PluginCpuTier::S;
    bool allowInRack64_ = true;
    bool polyphonic_ = true;
    bool isEffect_ = false;
    bool isMidiFx_ = false;
    bool hasSidechain_ = false;
    int latencySamples_ = 0;

    ZynthianPathResolver pathResolver_;
    Lv2UridRegistry urids_;

    LV2_URID_Map uridMapFeat_{};
    LV2_URID_Unmap uridUnmapFeat_{};
    LV2_State_Make_Path stateMakePathFeat_{};
    LV2_State_Map_Path stateMapPathFeat_{};
    LV2_State_Free_Path stateFreePathFeat_{};
    LV2_Worker_Schedule workerScheduleFeat_{};

    std::int32_t optMinBlock_ = engine::kBlockFrames;
    std::int32_t optMaxBlock_ = 256;
    std::int32_t optNominalBlock_ = 128;
    std::int32_t optSeqSize_ = static_cast<std::int32_t>(kAtomBufferBytes);
    std::array<LV2_Options_Option, 5> optionsArray_{};

    LV2_Feature featUridMap_{};
    LV2_Feature featUridUnmap_{};
    LV2_Feature featBoundedBlock_{};
    LV2_Feature featOptions_{};
    LV2_Feature featStateMakePath_{};
    LV2_Feature featStateMapPath_{};
    LV2_Feature featStateFreePath_{};
    LV2_Feature featWorkerSchedule_{};
    std::array<const LV2_Feature*, 9> featuresList_{};

    // Port wiring
    std::vector<ControlSlot> controlSlots_;
    std::vector<ZynControlPort> controlPorts_;
    std::vector<ZynUiPage> pages_;
    std::unordered_map<int, std::size_t> portToControlSlot_;
    int page_ = 0;

    std::vector<int> audioInPorts_;
    std::vector<int> audioOutPorts_;
    std::vector<int> sidechainInPorts_;
    int atomInPort_ = -1;
    int atomOutPort_ = -1;
    int latencyOutPort_ = -1;
    float latencyReport_ = 0.0f;

    // Audio-thread fixed scratch buffers (zero heap alloc in RT)
    alignas(16) std::array<float, engine::kBlockFrames> zeroInL_{};
    alignas(16) std::array<float, engine::kBlockFrames> zeroInR_{};
    alignas(16) std::array<float, engine::kBlockFrames> scratchOutL_{};
    alignas(16) std::array<float, engine::kBlockFrames> scratchOutR_{};
    alignas(16) std::array<float, engine::kBlockFrames> scratchScL_{};
    alignas(16) std::array<float, engine::kBlockFrames> scratchScR_{};
    alignas(8) std::array<std::uint8_t, kAtomBufferBytes> atomInBuf_{};
    alignas(8) std::array<std::uint8_t, kAtomBufferBytes> atomOutBuf_{};

    core::audio::PluginMidiBuffer pendingNotes_{};
    int heldNotes_ = 0;
    int silentBlocks_ = 0;
    std::int64_t totalFrames_ = 0;

    std::atomic<bool> bypassed_{false};
    std::atomic<bool> sleeping_{false};
    std::atomic<bool> wakeAudio_{true};
    std::atomic<bool> microFadePending_{false};
    int microFadeTotal_ = 88;
    int microFadePos_ = 88;

    core::SpscQueue<ControlParamEv, kParamQueueSize> paramQueue_;

    // Pitfall #5: SPSC audio <-> Core 1 worker thread queues
    core::SpscQueue<WorkerPacket, kWorkerQueueCap> workerReqQueue_;
    core::SpscQueue<WorkerPacket, kWorkerQueueCap> workerRespQueue_;
    std::atomic<bool> workerStop_{false};
    std::atomic<std::uint64_t> workerNotifySeq_{0};
    std::atomic<std::uint64_t> workerJobsExecuted_{0};
    std::mutex workerWakeMutex_;
    std::condition_variable workerWakeCv_;
    std::thread workerThread_;
};

// Manages mounted LV2 plugins across 16 scenes x (16 tracks + 34 FX + 3x16 MIDI FX).
class Lv2HostService
{
public:
    Lv2HostService(engine::EngineBridge& bridge, ZynCatalog catalog, ZynthianPathResolver resolver, double sampleRate,
                   std::function<void(const std::string&)> log = {});
    ~Lv2HostService();

    Lv2HostService(const Lv2HostService&) = delete;
    Lv2HostService& operator=(const Lv2HostService&) = delete;

    const ZynCatalog& catalog() const noexcept { return catalog_; }
    const ZynthianPathResolver& resolver() const noexcept { return resolver_; }
    void reloadCatalog(ZynCatalog catalog) { catalog_ = std::move(catalog); }
    std::size_t scanLv2Paths();
    const std::unordered_map<std::string, Lv2ScannedBundle>& scannedBundles() const noexcept { return scannedBundles_; }
    bool isBundleInstalled(std::string_view uri) const noexcept;

    bool mount(int scene0, int track0, const core::model::PluginTrack& spec);
    bool mountEffect(int scene0, int slot, const core::model::PluginTrack& spec);
    bool mountMidiFx(int scene0, int track0, int unit, std::string_view uri);
    void unmount(int scene0, int track0);
    void unmountEffect(int scene0, int slot);
    void unmountMidiFx(int scene0, int track0, int unit);
    void unmountAll();
    void detachFromEngine() noexcept { bridge_ = nullptr; }

    Lv2AudioNode* mounted(int scene0, int track0) const noexcept;
    Lv2AudioNode* mountedEffect(int scene0, int slot) const noexcept;
    Lv2AudioNode* mountedMidiFx(int scene0, int track0, int unit) const noexcept;
    const core::model::PluginTrack& mountedSpec(int scene0, int track0,
                                                std::optional<int> effectSlot = {}) const noexcept;

    bool moveTrackPlugins(const core::TrackSwap& swap);
    void syncFromProject(const core::model::Project& project);
    void syncChanges(const core::ChangeSet& changes, const core::model::Project& project);
    void snapshotStates(core::model::Project& project) const;
    void pollMainThread();

    std::uint32_t changes() const noexcept { return changes_; }
    void bumpChanges() noexcept { ++changes_; }

private:
    struct PendingMount
    {
        std::unique_ptr<Lv2AudioNode> node;
        core::model::PluginTrack spec;
    };
    struct Slot
    {
        std::unique_ptr<PendingMount> pending;
        bool pendingClear = false;
        Lv2AudioNode* node = nullptr;
        core::model::PluginTrack spec{};
    };

    static std::size_t idx(int scene0, int track0) noexcept
    {
        return static_cast<std::size_t>(scene0 & 15) * 16 + static_cast<std::size_t>(track0 & 15);
    }
    static std::size_t midiIdx(int scene0, int track0, int unit) noexcept
    {
        return (static_cast<std::size_t>(scene0 & 15) * 16 + static_cast<std::size_t>(track0 & 15)) *
                   engine::kMidiFxSlots +
               static_cast<std::size_t>(unit % engine::kMidiFxSlots);
    }

    bool mountSlot(Slot&, engine::SwapSlot, const core::model::PluginTrack&, bool effect, bool midiFx, bool recall);
    bool postMount(Slot&, engine::SwapSlot, PendingMount&);
    void clearSlot(Slot&, engine::SwapSlot);
    void syncTrack(const core::model::Project&, int s, int t, bool fresh);
    void syncEffect(const core::model::Project&, int s, int slot, bool fresh);
    std::string resolveBundleSo(std::string_view uriOrPath, std::string& bundleOut) const;

    engine::EngineBridge* bridge_;
    ZynCatalog catalog_;
    ZynthianPathResolver resolver_;
    double sampleRate_ = 44100.0;
    std::function<void(const std::string&)> log_;
    std::unordered_map<std::string, Lv2ScannedBundle> scannedBundles_{};
    std::array<Slot, 256> slots_{};
    std::vector<Slot> effects_ = std::vector<Slot>(16 * engine::kPluginFxSlots);
    std::vector<Slot> midiFx_ = std::vector<Slot>(16 * 16 * engine::kMidiFxSlots);
    std::uint32_t changes_ = 0;
};
} // namespace services::plugin
