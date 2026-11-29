// Instance: the audio side (plan §10.2) — notes into the block's event list, start / stop processing on demand, the
// transport, the port buffers, the plug-in's output events, the sleep rules and the detach handshake of a restart.
// Real-time: no allocation, no lock, no system call (the buffers were sized by activate()).
#include "plugin/clap/Instance.h"

#include "base/rt/RealtimeContract.h"

#include <clap/ext/params.h>
#include <clap/ext/tail.h>
#include <clap/process.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace plugin::clap
{
namespace
{
clap_event_transport_t transportOf(const engine::BlockContext& ctx) noexcept
{
    clap_event_transport_t t {};
    t.header.size = sizeof(clap_event_transport_t);
    t.header.time = 0;
    t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    t.header.type = CLAP_EVENT_TRANSPORT;
    t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
              (ctx.playing ? static_cast<std::uint32_t>(CLAP_TRANSPORT_IS_PLAYING) : 0u);
    t.tempo = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    t.song_pos_beats = static_cast<clap_beattime>(std::llround(ctx.ppqStart * static_cast<double>(CLAP_BEATTIME_FACTOR)));
    t.bar_number = static_cast<std::int32_t>(std::floor(ctx.ppqStart * 0.25));
    t.bar_start = static_cast<clap_beattime>(static_cast<std::int64_t>(t.bar_number) * 4 * CLAP_BEATTIME_FACTOR);
    t.tsig_num = 4;
    t.tsig_denom = 4;
    return t;
}

bool silent(const float* p, int n) noexcept
{
    if (p == nullptr)
        return true;
    for (int i = 0; i < n; ++i)
        if (std::fabs(p[i]) > Instance::kQuiet)
            return false;
    return true;
}
} // namespace

void Instance::heldOn(std::int32_t noteId) noexcept
{
    if (held_ < static_cast<int>(heldIds_.size()))
        heldIds_[static_cast<std::size_t>(held_++)] = noteId;
}

void Instance::heldOff(std::int32_t noteId) noexcept
{
    for (int k = 0; k < held_; ++k)
        if (heldIds_[static_cast<std::size_t>(k)] == noteId)
        {
            heldIds_[static_cast<std::size_t>(k)] = heldIds_[static_cast<std::size_t>(--held_)];
            return;
        }
}

void Instance::pushNote(const engine::notes::NoteEvent& e) noexcept
{
    using engine::notes::NoteKind;
    if (audio_.load(std::memory_order_acquire) == Detached)
    {
        ++droppedNotes_;
        return;
    }
    // A release of nothing: the plug-in sleeps (it stops only with no note held) and nothing is queued for it, so
    // an Off / Choke / AllOff (a scene switch, transport stop) is not worth waking it for.
    const bool release = e.kind == NoteKind::Off || e.kind == NoteKind::Choke || e.kind == NoteKind::AllOff;
    if (release && held_ == 0 && events_.size() == 0 && ! processing_.load(std::memory_order_relaxed))
        return;
    switch (e.kind)
    {
        case NoteKind::On:
            heldOn(e.noteId);
            ++voices_;
            noteEnded_ = false;
            break;
        case NoteKind::Off: heldOff(e.noteId); break;
        case NoteKind::Choke:
            if (e.noteId > 0)
                heldOff(e.noteId);
            else
                held_ = 0;
            break;
        case NoteKind::AllOff: held_ = 0; break;
        default: break;
    }
    const bool channelMsg = e.kind == NoteKind::Bend || e.kind == NoteKind::Pressure || e.kind == NoteKind::Cc;
    const NoteDialect d = channelMsg && midiToo_ ? NoteDialect::Midi : dialect_;
    engine::notes::NoteEvent n = e;
    if (n.noteId < 0)
        n.noteId = -1;
    if (! pushNote_(n, d))
        ++droppedNotes_;
}

bool Instance::automate(clap_id id, double value, int frame) noexcept
{
    if (audio_.load(std::memory_order_acquire) == Detached)
        return false;
    const auto t = static_cast<std::uint32_t>(std::clamp(frame, 0, static_cast<int>(maxFrames_) - 1));
    if (! events_.paramValue(t, id, value, nullptr))
        return false;
    fromAudio_.push({OutputEvents::Param::Value, id, value}); // full: the cache catches up on the next rescan
    return true;
}

bool Instance::modulate(clap_id id, double amount, int frame) noexcept
{
    if (audio_.load(std::memory_order_acquire) == Detached)
        return false;
    const auto t = static_cast<std::uint32_t>(std::clamp(frame, 0, static_cast<int>(maxFrames_) - 1));
    return events_.paramMod(t, id, amount, nullptr);
}

bool Instance::pushNote_(const engine::notes::NoteEvent& e, NoteDialect d) noexcept
{
    return plugin::clap::pushNote(events_, d, notePort_, e, maxFrames_);
}

bool Instance::startProcessing() noexcept
{
    std::uint8_t s = Idle;
    if (! audio_.compare_exchange_strong(s, Running, std::memory_order_acq_rel))
        return false;
    audioToken_.store(base::rt::threadToken(), std::memory_order_release);
    if (plugin_->start_processing != nullptr && ! plugin_->start_processing(plugin_))
    {
        audio_.store(Idle, std::memory_order_release);
        return false;
    }
    processing_.store(true, std::memory_order_release);
    quietBlocks_ = 0;
    quietFrames_ = 0;
    return true;
}

void Instance::stopProcessing() noexcept
{
    checkAudio("stop_processing");
    if (plugin_->stop_processing != nullptr)
        plugin_->stop_processing(plugin_);
    processing_.store(false, std::memory_order_release);
    voices_ = 0;
    noteEnded_ = false;
    std::uint8_t s = Running;
    if (! audio_.compare_exchange_strong(s, Idle, std::memory_order_acq_rel))
        audio_.store(Detached, std::memory_order_release); // a detach was requested meanwhile
}

void Instance::sleepCheck(clap_process_status st, float peak, bool inputActive, std::uint32_t frames,
                          bool noteEnded) noexcept
{
    noteEnded_ = noteEnded_ || noteEnded;
    if (st == CLAP_PROCESS_ERROR)
    {
        processErrors_.fetch_add(1, std::memory_order_relaxed);
        stopProcessing();
        return;
    }
    if (held_ > 0 || inputActive || peak > kQuiet)
    {
        quietBlocks_ = 0;
        quietFrames_ = 0;
        return;
    }
    ++quietBlocks_;
    quietFrames_ += frames;
    bool sleep = false;
    switch (st)
    {
        case CLAP_PROCESS_SLEEP:
        case CLAP_PROCESS_CONTINUE_IF_NOT_QUIET: sleep = true; break;
        case CLAP_PROCESS_TAIL:
            sleep = tailFrames_ != UINT32_MAX && quietFrames_ >= static_cast<std::int64_t>(tailFrames_);
            break;
        default: sleep = (noteEnded_ && voices_ <= 0) || quietBlocks_ >= kIdleBlocks; break;
    }
    if (sleep)
        stopProcessing();
}

bool Instance::process(const engine::BlockContext& ctx, const float* inL, const float* inR, float* outL,
                       float* outR) noexcept
{
    const auto frames = static_cast<std::uint32_t>(std::clamp(ctx.frames, 0, static_cast<int>(maxFrames_)));
    const std::uint8_t state = audio_.load(std::memory_order_acquire);
    if (state == Detached || frames == 0)
    {
        events_.clear();
        return false;
    }
    const bool detach = state == DetachRequested;
    const bool inputActive = ports_.inChannels > 0 && (! silent(inL, ctx.frames) || ! silent(inR, ctx.frames));
    if (! processing_.load(std::memory_order_relaxed))
    {
        const bool wake = events_.size() > 0 || toAudio_.sizeApprox() != 0 ||
                          processRequested_.exchange(false, std::memory_order_acq_rel) || inputActive;
        if (detach)
        {
            audio_.store(Detached, std::memory_order_release); // (not processing: nothing to stop)
            events_.clear();
            return false;
        }
        if (! wake || ! startProcessing())
        {
            events_.clear();
            return false;
        }
    }
    else
        processRequested_.store(false, std::memory_order_relaxed);

    // Host edits at frame 0 (before this block's notes, which are at ≥ 0: the list stays sorted).
    OutputEvents::Param p {};
    while (toAudio_.pop(p))
    {
        if (p.kind == OutputEvents::Param::Value)
            events_.paramValue(0, p.id, p.value, nullptr);
        else
            events_.paramGesture(p.kind == OutputEvents::Param::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                       : CLAP_EVENT_PARAM_GESTURE_END,
                                 0, p.id);
    }
    if (tailChanged_.exchange(false, std::memory_order_acq_rel))
        tailFrames_ = tailExt_ != nullptr && tailExt_->get != nullptr ? tailExt_->get(plugin_) : 0;

    // Port buffers: the main input gets the track's audio (mono: the L+R average), every other input silence.
    for (std::size_t k = 0; k < inBufs_.size(); ++k)
    {
        auto& b = inBufs_[k];
        const bool main = static_cast<int>(k) == ports_.mainIn && inputActive;
        b.constant_mask = main ? 0u : ~0ull;
        for (std::uint32_t c = 0; c < b.channel_count; ++c)
        {
            float* d = b.data32[c];
            if (! main)
                std::memset(d, 0, frames * sizeof(float));
            else if (b.channel_count == 1)
                for (std::uint32_t i = 0; i < frames; ++i)
                    d[i] = 0.5f * (inL[i] + inR[i]);
            else
                std::memcpy(d, c == 0 ? inL : inR, frames * sizeof(float));
        }
    }
    for (auto& b : outBufs_)
        b.constant_mask = 0;
    const clap_event_transport_t transport = transportOf(ctx);
    clap_process_t proc {};
    proc.steady_time = steadyTime_;
    proc.frames_count = frames;
    proc.transport = &transport;
    proc.audio_inputs = inBufs_.empty() ? nullptr : inBufs_.data();
    proc.audio_inputs_count = static_cast<std::uint32_t>(inBufs_.size());
    proc.audio_outputs = outBufs_.empty() ? nullptr : outBufs_.data();
    proc.audio_outputs_count = static_cast<std::uint32_t>(outBufs_.size());
    proc.in_events = events_.list();
    proc.out_events = out_.list();
    checkAudio("process");
    const clap_process_status st = plugin_->process(plugin_, &proc);
    steadyTime_ += frames;
    events_.clear();

    bool noteEnded = false;
    for (std::uint32_t k = 0; k < out_.paramCount(); ++k)
        fromAudio_.push(out_.param(k)); // full: the cache catches up on the next rescan
    for (std::uint32_t k = 0; k < out_.noteEnds(); ++k)
    {
        --voices_;
        noteEnded = true;
    }
    out_.clear();

    bool wrote = false;
    float peak = 0.0f;
    if (st != CLAP_PROCESS_ERROR && ports_.mainOut >= 0)
    {
        const auto& b = outBufs_[static_cast<std::size_t>(ports_.mainOut)];
        const float* l = b.data32[0];
        const float* r = b.channel_count > 1 ? b.data32[1] : b.data32[0];
        const float n = static_cast<float>(frames);
        for (std::uint32_t i = 0; i < frames; ++i)
        {
            float g = 1.0f;
            if (fadeIn_)
                g = static_cast<float>(i + 1) / n;
            else if (detach)
                g = 1.0f - static_cast<float>(i + 1) / n;
            outL[i] = g * l[i];
            outR[i] = g * r[i];
            peak = std::max(peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
        }
        wrote = true;
        fadeIn_ = false;
    }
    if (detach)
    {
        stopProcessing(); // Running → DetachRequested: stopProcessing lands on Detached
        return wrote;
    }
    sleepCheck(st, peak, inputActive, frames, noteEnded);
    return wrote;
}
} // namespace plugin::clap
