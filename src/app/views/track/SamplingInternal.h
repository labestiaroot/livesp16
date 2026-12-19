// Private internal header for Sampling decomposition (SamplingSession, SamplingTakes, SamplingEdit, SamplingCommands).
#pragma once

#include "app/views/track/TrackShared.h"
#include "base/rt/CaptureHub.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/taps/SamplingStage.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace app::track
{
struct SampleBufferRelease
{
    void operator()(const dsp::SampleBuffer* b) const noexcept { dsp::release(b); }
};
using RetainedSamplePtr = std::shared_ptr<const dsp::SampleBuffer>;

inline RetainedSamplePtr retainShared(const dsp::SampleBuffer* b)
{
    if (b == nullptr)
        return {};
    dsp::retain(b);
    return RetainedSamplePtr(b, SampleBufferRelease {});
}

struct OverdubLayer
{
    RetainedSamplePtr buffer;
    std::uint32_t seq = 0;
};

struct TakeSnapshot
{
    std::uint32_t takeSeq = 0;
    int scene = 0;
    int track = 0;
    RetainedSamplePtr buffer;
    std::int64_t durationFrames = 0;
    bool normalized = false;
    bool trimmed = false;
    bool live = false;
    std::string label;
    std::string sampleId;
    std::filesystem::path file;
};

struct Take
{
    int scene = 0, track = 0;
    std::filesystem::path file;
    model::Playback playback; // the track before the take (DISCARD)
    model::SliceSettings slices;
    bool live = false;
    std::string sample; // the take's sample id once it is on its track ("" = not yet)
};

struct SamplingPart : std::enable_shared_from_this<SamplingPart>
{
    static constexpr int kChunk = 4096;
    static constexpr int kMaxOverdubUndoLayers = 8;
    static constexpr int kMaxRecordedTakes = 8;
    // Ring length: the longest take plus room for PRE-ROLL, the input latency and a live take's margins.
    static constexpr double kRingSeconds = engine::taps::kMaxTakeSeconds + 8.0;
    // LIVE SAMPLING's REC LENGTH (bars, live.length) → the LiveSampler's length index (beats; 8 bars clamps to 16 beats).
    static constexpr std::array<int, 6> kLiveLengthIndex {2, 3, 4, 5, 6, 6};

    enum class Edit
    {
        Save,
        Normalize,
        FadeIn,
        FadeOut
    };

    explicit SamplingPart(Shared& s);
    ~SamplingPart();
    SamplingPart(const SamplingPart&) = delete;
    SamplingPart& operator= (const SamplingPart&) = delete;

    Shared& sh;
    base::capture::CaptureHub* hub = nullptr; // our reference (the engine's slot holds its own)
    bool installed = false;
    std::array<float, gui::screens::kSamplingSettings> settings = gui::screens::kSamplingDefaults;
    std::uint32_t builtSeq = 0, builtLiveSeq = 0;
    std::vector<Take> takes; // unsaved, one per (scene, track) at most
    int liveTrack = -1, liveScene = 0;
    bool liveUnsaved = false;
    std::string liveSample;       // the live take's sample id once on its track ("" = not yet)
    model::Playback livePlayback; // its track before the take (UNLOAD)
    model::SliceSettings liveSlices;
    bool armRequested = false; // LIVE ARM sent, the engine not armed on it yet
    int armScene = 0, armTrack = 0;
    bool liveRetro = false;
    bool overdubRequested = false;
    int overdubJobsInFlight = 0;
    std::vector<OverdubLayer> overdubUndo_;
    std::vector<TakeSnapshot> takeHistory_;
    int activeTakeIndex_ = -1;
    bool samplingOpen = false, liveOpen = false;
    gui::screens::SamplingView view;
    edit::Subscription opened; // the bus: a new project
    edit::ChangeSet exchanged; // the guard's scratch

    // SamplingSession.cpp
    engine::bridge::EngineBridge* bridge() const noexcept;
    void control(engine::bridge::ControlId id, float value, bool flag = false, int a = 0, int b = 0) const;
    int setting(gui::screens::SamplingSetting s) const noexcept;
    bool ensureHub();
    void installHub();
    bool ready();
    void send(gui::screens::SamplingSetting s) const;
    void sendAll() const;
    void monitor() const;
    Take* takeOf(int scene, int track);
    const Take* takeOf(int scene, int track) const;
    bool plays(int scene, int track, const std::string& id) const;
    bool unsaved(const Take& t) const;
    bool unsavedAt(int scene, int track) const;
    bool pendingAt(int scene, int track) const;
    bool protects(int scene, int track) const;
    bool pendingAny() const;
    bool refuses(const edit::Command& c);
    std::string projectChangeBlocked() const;
    void projectReplaced();
    void forgetLive();

    // `frames` frames from `fetch(at, n, l, r)` (false = lost) → a 16-bit WAV of `channels` (1: the left side) at
    // `file`, written as a part file and renamed. False = failed (nothing left behind).
    template <class Fetch>
    static bool writeWav(const std::filesystem::path& file, double rate, int channels, std::int64_t frames,
                         Fetch&& fetch)
    {
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        auto part = file;
        part += ".part";
        platform::shared::WavWriter w;
        if (frames <= 0 ||
            ! w.open(part.string(), static_cast<int>(rate), channels, platform::shared::WavSampleFormat::Pcm16))
            return false;
        std::vector<float> l(kChunk), r(kChunk);
        std::vector<std::int16_t> out(static_cast<std::size_t>(kChunk * channels));
        const auto pcm = [](float x) {
            return static_cast<std::int16_t>(std::lround(std::clamp(x, -1.0f, 1.0f) * 32767.0f));
        };
        bool ok = true;
        for (std::int64_t at = 0; ok && at < frames; at += kChunk)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(kChunk, frames - at));
            ok = fetch(at, n, l.data(), r.data());
            for (int i = 0; ok && i < n; ++i)
            {
                out[static_cast<std::size_t>(i * channels)] = pcm(l[static_cast<std::size_t>(i)]);
                if (channels > 1)
                    out[static_cast<std::size_t>(i * channels + 1)] = pcm(r[static_cast<std::size_t>(i)]);
            }
            ok = ok && w.write(std::span<const std::int16_t>(out.data(), static_cast<std::size_t>(n * channels)));
        }
        ok = w.close() && ok;
        if (ok)
            std::filesystem::rename(part, file, ec);
        if (! ok || ec)
        {
            std::filesystem::remove(part, ec);
            return false;
        }
        return true;
    }

    // SamplingTakes.cpp
    std::filesystem::path recordings() const;
    std::filesystem::path freeName(const std::filesystem::path& dir, int scene, int track) const;
    std::filesystem::path writeTake(int scene, int track, std::int64_t from, std::int64_t frames, int channels);
    void loadTake(int scene, int track, const std::filesystem::path& file, bool live, std::uint32_t seq);
    void assignFile(int scene, int track, const std::filesystem::path& file, bool resetSlices, bool keepRegion,
                    bool live, std::uint32_t seq);
    void frame();

    // SamplingEdit.cpp
    static std::string safeName(std::string_view name);
    static std::filesystem::path freeFile(const std::filesystem::path& dir, const std::string& stem);
    bool edit(int scene, int track, Edit op, std::string_view name = {}, bool replace = false);
    const gui::screens::SamplingView* fill();
    bool resolveTarget(int& outScene, int& outTrack) const;
    void setPlaybackRegion(int scene, int track, std::int64_t start, std::int64_t length, std::int64_t loopStart,
                           std::string_view label);
    bool autoTrim(float thresholdDb, bool snapZero);
    bool autoNormalize(float targetDb);
    bool zeroCross(int flag);
    bool selectTake(int index);
    bool discard(int track, int scene);
};
} // namespace app::track
