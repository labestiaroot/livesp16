// The BROWSE preview's feed (LIB-011, UID-677; ported from v1 services/library/PreviewService without the engine):
// when the focus settles on a file (120 ms debounce, so fast scrolling stays silent) the first 30 s are decoded — or
// the pool's buffer is used when the file is resident at the engine rate — and handed to `onPlay`, which the
// composition root wires to the engine's preview slot (engine/voice/PreviewVoice; installing it starts one playback).
// A new focus cancels an in-flight decode; stop() and PREVIEW off call onPlay(nullptr). Switching PREVIEW on plays the
// focused file once, at once. An onPlay that returns false (the engine bridge's install queue momentarily full during
// rapid encoder scroll) is never a silent drop: the service holds that buffer with its own reference and retries the
// publish on the next tick(), until it succeeds or a new focus / stop() supersedes it (SSOT-09).
//
// References: onPlay's receiver takes its own reference (as EngineBridge::installSample does) and returns false when
// it could not take the buffer. Preview buffers that are not pooled belong to this service, which frees one once its
// count is back to 0 (tick(), never on the audio thread). Budget: ≤ 80 ms after the debounce for a file ≤ 5 s
// (bench_decode `decode_preview_5s`). Message thread only; the owner calls tick() once per frame.
#pragma once

#include "base/Result.h"
#include "dsp/SampleBuffer.h"
#include "services/library/SamplePool.h"
#include "services/library/Workers.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace services::library
{
class PreviewService
{
public:
    static constexpr double kDebounceMs = 120;
    static constexpr double kMaxSeconds = 30;
    static constexpr std::int64_t kLimitBytes = 256ll << 20; // a preview never takes more than this
    static constexpr int kMaxPublishRetries = 4;              // bounded retry budget when onPlay refuses (queue-full)
    using Clock = std::function<double()>;                   // milliseconds, monotonic (default: base::os)

    PreviewService(SamplePool&, Workers&, double engineRate, Clock clock = {});
    ~PreviewService();
    PreviewService(const PreviewService&) = delete;
    PreviewService& operator= (const PreviewService&) = delete;

    void setEngineRate(double rate) noexcept { rate_ = rate; }
    void focus(const std::filesystem::path& file); // the browser's focus moved to this file (a folder / none: {})
    void setEnabled(bool);                         // browse.preview (default ON)
    bool enabled() const noexcept { return enabled_; }
    void stop(); // silence now (leaving BROWSE, loading the file)
    void tick(); // frame loop: debounce, frees spent buffers

    const std::filesystem::path& focused() const noexcept { return focused_; }
    const std::filesystem::path& playing() const noexcept { return playing_; } // last file handed to onPlay
    std::size_t ownedBuffers() const noexcept { return owned_.size(); }

    std::function<bool(const dsp::SampleBuffer*)> onPlay; // nullptr = stop the preview
    std::function<void(const base::Error&)> onError;      // a file that cannot be previewed

private:
    void start(const std::filesystem::path&);
    void publish(const std::filesystem::path&, const dsp::SampleBuffer*);
    void hold(const std::filesystem::path&, const dsp::SampleBuffer*); // B4: the queue-refused buffer, held for tick()'s retry
    void clearPendingPlay() noexcept;
    double now() const;
    void supersede() noexcept;

    SamplePool& pool_;
    Workers& workers_;
    double rate_;
    Clock clock_;
    bool enabled_ = true;
    std::filesystem::path focused_, playing_;
    std::filesystem::path pendingFile_;                 // B4: the publish the full bridge queue refused
    const dsp::SampleBuffer* pendingBuffer_ = nullptr;  // held with our own reference until the retry resolves
    int publishRetries_ = 0;                             // bounded retries for a held queue-refused publish
    double focusAt_ = 0;
    bool pending_ = false;
    std::shared_ptr<std::atomic<bool>> inFlight_; // the decode in flight's cancel flag
    std::vector<const dsp::SampleBuffer*> owned_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace services::library
