// The unit's internal audio device (plan §13.1 "CodecGroup", replaces v1's juce-alsa AudioOut and the codec half of
// AlsaOutput): the AK4458 TDM16 PCM is the master and paces the period thread with blocking writes; the AK4452,0
// PHONES playback (S24_LE, never linked to the master) and LINE IN capture (S24_LE, never linked: a
// linked capture's overrun stops the whole group, seen on a unit) run beside it non-blocking, one 44.1 kHz domain.
// The capture is kept one period behind, never more than two (snd_pcm_forward).
//
// The analog filter's insert loop is the AK4452,1 pair: FILTER SEND playback and FILTER RETURN capture, both
// non-blocking and unlinked like PHONES and LINE IN (v1: the loop PCM takes its clocks from the AK4452,0 streams).
//
// Logical channels (CodecMap.h): outputs MAIN L/R, OUT 3…8, PHONES L/R, FILTER SEND L/R; inputs LINE IN L/R, FILTER
// RETURN L/R. A request for fewer channels (AudioRequest: −1 = all, 0 = none) leaves the later streams closed. Fixed
// −6 dB on the DAC pairs and PHONES by default (F111), main_gain / phones_gain override. The AK4458 (MAIN TDM) and
// AK4452 (PHONES) DACs invert phase — matching stock (SSOT-10): writeMain packs the TDM with −mainGain and the
// phones writeAux packs with −phonesGain, while the FILTER SEND keeps its positive sendGain. PHONES runs exactly one
// 64-frame period behind MAIN through the phonesOut_ delay ring for stock phones latency parity. The analog loop is
// calibrated to unity round-trip gain (Prophet-6 --dsi-probe v2): the FILTER SEND is packed at sendGain (default 0.5,
// −6.02 dB: headroom for the DRIVE stage into the filter board) and the FILTER RETURN is scaled by returnGain after
// unpacking (default 2.1672 = 2.0 × 1.0836: undoes the send scaling plus the −0.697 dB passband insertion loss of the
// analog path at DAC=4); filter_send_gain / filter_return_gain override. The return's 180° inversion is the engine's
// (AudioTopology::invertAnalogReturn). The filter board's controls are analogLoop() (AnalogLoop.h).
#pragma once

#include "base/Compiler.h"
#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"
#include "platform/imx6/boards/Sp16Board.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/DirectDma.h"
#include "platform/shared/audio/PlanarBuffers.h"

#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace platform::imx6
{
class Imx6AnalogLoop;

struct CodecOptions
{
    std::string mainPcm = boards::kMainPcm;
    std::string phonesPcm = boards::kPhonesPcm; // "" = no PHONES stream
    std::string lineInPcm = boards::kPhonesPcm; // "" = no LINE IN capture
    std::string loopPcm = boards::kLoopPcm;     // "" = no FILTER SEND / RETURN streams
    boards::TdmMap map = boards::kTdmMap;
    float mainGain = 0.5f, phonesGain = 0.5f, sendGain = 0.5f; // the stock −6 dB on every DAC pair (F111)
    // Calibrated round-trip makeup (Prophet-6 --dsi-probe v2): 2.0 (undoes sendGain) × 1.0836 (undoes −0.697 dB loss).
    float returnGain = 2.1672f;
    Imx6AnalogLoop* loop = nullptr; // the filter board's controls (may be null)
    bool mmap = true;               // try SND_PCM_ACCESS_MMAP_INTERLEAVED, fall back to RW_INTERLEAVED
};

class CodecGroup final : public hal::AudioDevice
{
public:
    static base::Result<std::unique_ptr<CodecGroup>> open(hal::AudioDeviceInfo info, const hal::AudioRequest& request,
                                                          const CodecOptions& options,
                                                          const base::threads::ThreadMap& map);
    ~CodecGroup() override;

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputNames_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputNames_; }
    base::Result<void> start(hal::AudioCallback& callback) override;
    void stop() override;
    hal::AudioStats stats() const noexcept override;
    float takeLoad() noexcept override { return load_.take(); }
    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }
    hal::AnalogLoop* analogLoop() noexcept override;
    std::string describe() const;

    struct Pcm; // opaque: snd_pcm_t

private:
    CodecGroup(hal::AudioDeviceInfo info, const CodecOptions& options, const base::threads::ThreadMap& map);
    void run() noexcept;
    bool writeMain(std::span<const float* const> logical, bool silent = false) noexcept;
    void writeAux(Pcm& pcm, const float* left, const float* right, float gain,
                  std::vector<std::int32_t>& fallbackBytes, bool silent = false,
                  io::PhonesOutput* delayed = nullptr) noexcept;
    void readCapture(Pcm& pcm, std::vector<std::int32_t>& fallbackBytes, int firstInput, float gain) noexcept;
    void prefill() noexcept;
    void prefillStream(Pcm& pcm, const void* rwSilence) noexcept;
    std::unique_ptr<Pcm>& pcmSlot(io::PcmCloseSlot slot) noexcept;

    // Control / configuration (message thread; constructor initializer order preserved)
    hal::AudioDeviceInfo info_;
    CodecOptions options_;
    const base::threads::ThreadMap& map_;
    hal::AudioFormat format_;
    std::vector<hal::ChannelInfo> inputNames_, outputNames_;
    base::os::Thread thread_;
    std::string note_;

    // RT audio hot state (period thread only; isolated from cross-core atomics on Cortex-A9 SCU)
    alignas(kCacheLine) std::unique_ptr<Pcm> main_, phones_, lineIn_, send_, return_;
    std::vector<std::int16_t> tdm_;
    std::vector<std::int32_t> phonesBytes_, lineBytes_, sendBytes_, returnBytes_;
    shared::PlanarBuffers buffers_;
    std::array<float, 4> lastCap_ {};
    int sendOutIdx_ = io::kSendFirst;
    int returnInIdx_ = 2;
    bool mainWasSilent_ = false;
    bool phonesWasSilent_ = false;
    bool sendWasSilent_ = false;
    bool allOutputsSilent_ = false;
    io::TpdfDitherState mainDither_ {};
    io::PhonesOutput phonesOut_; // 64-frame PHONES delay (SSOT-10): period-thread only, reset in start()/prefill()
    hal::AudioCallback* callback_ = nullptr;

    // Cross-core lifecycle atomics (separate cache line from RT hot state and counters)
    alignas(kCacheLine) std::atomic<bool> quit_ {false}, lost_ {false};

    // Cross-core telemetry counters and load meter
    alignas(kCacheLine) std::atomic<std::uint64_t> periods_ {0}, xruns_ {0}, auxDrops_ {0}, captureGaps_ {0};
    hal::LoadMeter load_;
};
} // namespace platform::imx6
