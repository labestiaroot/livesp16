// Instance: the audio side (plan §10.2) — notes into the block's event list, start / stop processing on demand, the
// transport, the port buffers, the plug-in's output events, the sleep rules and the detach handshake of a restart.
// Real-time: no allocation, no lock, no system call (the buffers were sized by activate()).
#include "plugin/clap/Instance.h"

#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"

#include <clap/ext/params.h>
#include <clap/ext/tail.h>
#include <clap/process.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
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
    constexpr double kMaxPpq = 1.0e9; // 250M bars: fits safely in int32_t bar_number and int64_t clap_beattime
    const double ppq = std::isfinite(ctx.ppqStart) ? std::clamp(ctx.ppqStart, -kMaxPpq, kMaxPpq) : 0.0;
    t.tempo = (std::isfinite(ctx.bpm) && ctx.bpm > 0.0) ? ctx.bpm : 120.0;
    t.song_pos_beats = static_cast<clap_beattime>(std::llround(ppq * static_cast<double>(CLAP_BEATTIME_FACTOR)));
    t.bar_number = static_cast<std::int32_t>(std::floor(ppq * 0.25));
    t.bar_start = static_cast<clap_beattime>(static_cast<std::int64_t>(t.bar_number) * 4 * CLAP_BEATTIME_FACTOR);
    t.tsig_num = 4;
    t.tsig_denom = 4;
    return t;
}

// A call into a plug-in on the audio side. One in CLAP's offline render mode may allocate there (clap/ext/render.h: no
// real-time constraint), so APP_RT_CHECKS' allocation check is lifted for that call only; the host's code around it is
// still checked. A plug-in that changes the thread's float mode (flush-to-zero, default NaN) has it put back.
template <class Call> decltype(auto) call(bool offline, Call&& c) noexcept
{
    const base::os::KeepDenormalMode keepDenormals;
    if (! offline)
        return c();
    base::rt::ScopedAllowAllocation offlineCall;
    return c();
}

struct ScopedAudioCall
{
    std::atomic<std::uint32_t>& depth;
    explicit ScopedAudioCall(std::atomic<std::uint32_t>& d) noexcept : depth(d)
    {
        depth.fetch_add(1, std::memory_order_seq_cst);
    }
    ~ScopedAudioCall() noexcept { depth.fetch_sub(1, std::memory_order_seq_cst); }
    ScopedAudioCall(const ScopedAudioCall&) = delete;
    ScopedAudioCall& operator= (const ScopedAudioCall&) = delete;
};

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
    // A single note-off of nothing: the plug-in sleeps (it stops only with no note held) and nothing is queued for it.
    // Choke and AllOff are NEVER swallowed even when held_ == 0 (synths with latch/arp may hold internal voices).
    if (e.kind == NoteKind::Off && held_ == 0 && events_.size() == 0 && ! processing_.load(std::memory_order_relaxed))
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
            if (e.noteId > engine::notes::kNoNote)
                heldOff(e.noteId);
            else
                held_ = 0;
            break;
        case NoteKind::AllOff: held_ = 0; break;
        default: break;
    }
    const bool channelMsg = e.kind == NoteKind::Bend || e.kind == NoteKind::Pressure || e.kind == NoteKind::Cc;
    const NoteDialect d = channelMsg && midiToo_ ? NoteDialect::Midi : dialect_;
    if (! pushNote_(e, d))
        ++droppedNotes_;
}

bool Instance::automate(clap_id id, double value, int frame) noexcept
{
    if (audio_.load(std::memory_order_acquire) == Detached || ! std::isfinite(value))
        return false;
    const auto t = static_cast<std::uint32_t>(std::clamp(frame, 0, static_cast<int>(maxFrames_) - 1));
    RtParamView info {}; // SSOT-03: the published snapshot, never params_/values_/paramIndex_
    const bool known = rtParam(id, info);
    if (! events_.paramValue(t, id, value, known ? info.cookie : nullptr))
        return false;
    if (! fromAudio_.push({OutputEvents::Param::Value, id, value}))
    {
        droppedFromAudio_.fetch_add(1, std::memory_order_relaxed);
        rescanParams_.store(true, std::memory_order_release);
    }
    return true;
}

bool Instance::modulate(clap_id id, double amount, int frame) noexcept
{
    if (audio_.load(std::memory_order_acquire) == Detached || ! std::isfinite(amount))
        return false;
    const auto t = static_cast<std::uint32_t>(std::clamp(frame, 0, static_cast<int>(maxFrames_) - 1));
    RtParamView info {}; // SSOT-03: the published snapshot, never params_/values_/paramIndex_
    const bool known = rtParam(id, info);
    return events_.paramMod(t, id, amount, known ? info.cookie : nullptr);
}

bool Instance::rtParam(clap_id id, RtParamView& out) const noexcept
{
    // Guard first, then the Detached check (the same shape as process()): a read that passes the check is inside
    // inAudioCall_, so deactivate()/destruction's wait covers it; one that starts after their wait sees Detached
    // and stops before touching a snapshot they may free.
    ScopedAudioCall callGuard(inAudioCall_);
    if (audio_.load(std::memory_order_seq_cst) == Detached)
        return false; // torn down or between activations: nothing to read (automate/modulate bail the same way)
    const ParamSnapshot* const s = snapshotPub_.load(std::memory_order_seq_cst);
    if (s == nullptr)
        return false;
    const std::uint32_t* const ord = s->order.data(); // sorted by id (publishSnapshot)
    std::size_t lo = 0;
    std::size_t hi = s->order.size();
    while (lo < hi)
    {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (s->entries[ord[mid]].id < id)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo >= s->order.size() || s->entries[ord[lo]].id != id)
        return false; // unknown id: the caller keeps its default view (a null cookie, as before)
    const ParamSnapshot::Entry& e = s->entries[ord[lo]];
    out.cookie = e.cookie;
    out.minValue = e.minValue;
    out.maxValue = e.maxValue;
    out.defaultValue = e.defaultValue;
    out.flags = e.flags;
    out.value = s->values[ord[lo]].load(std::memory_order_relaxed); // the main thread's mirror store
    return true;
}

bool Instance::pushNote_(const engine::notes::NoteEvent& e, NoteDialect d) noexcept
{
    return plugin::clap::pushNote(events_, d, notePort_, e, maxFrames_);
}

bool Instance::startProcessing() noexcept
{
    if (plugin_->start_processing != nullptr &&
        ! call(offline_.load(std::memory_order_acquire), [this] { return plugin_->start_processing(plugin_); }))
    {
        startFailed_.store(true, std::memory_order_release); // not asked again until it is activated again
        return false;
    }
    processing_.store(true, std::memory_order_release);
    quietBlocks_ = 0;
    quietFrames_ = 0;
    return true;
}

void Instance::flushInstead() noexcept
{
    if (plugin_ == nullptr || ! activated_ || audio_.load(std::memory_order_acquire) == Detached)
        return;
    checkAudio("params.flush");
    OutputEvents::Param p = {};
    for (bool more = true; more;)
    {
        events_.clear(); // its notes are dropped
        std::uint32_t n = 0;
        while (n < InputEvents::kCapacity && toAudio_.pop(p))
        {
            ++n;
            if (p.kind == OutputEvents::Param::Value)
            {
                RtParamView info {}; // SSOT-03: the published snapshot, never params_/values_/paramIndex_
                const bool known = rtParam(p.id, info);
                events_.paramValue(0, p.id, p.value, known ? info.cookie : nullptr);
            }
            else
                events_.paramGesture(p.kind == OutputEvents::Param::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                          : CLAP_EVENT_PARAM_GESTURE_END,
                                     0, p.id);
        }
        more = n == InputEvents::kCapacity;
        if (paramsExt_ != nullptr && paramsExt_->flush != nullptr)
            call(offline_.load(std::memory_order_acquire),
                 [this] { paramsExt_->flush(plugin_, events_.list(), out_.list()); });
        delivered_.fetch_add(n, std::memory_order_release); // in the plug-in's state now (Instance.h "State")
        for (std::uint32_t k = 0; k < out_.paramCount(); ++k)
        {
            if (! fromAudio_.push(out_.param(k)))
            {
                droppedFromAudio_.fetch_add(1, std::memory_order_relaxed);
                rescanParams_.store(true, std::memory_order_release);
            }
            if (out_.param(k).kind == OutputEvents::Param::Value)
                pluginEdited_.store(true, std::memory_order_relaxed);
        }
        out_.clear();
    }
    events_.clear();
}

void Instance::dropEvents() noexcept
{
    // The notes pushed for this block never reach it, so none of them is held; nor is an earlier one (the block that
    // detached a running plug-in choked what it held; one that cannot start was given none).
    events_.clear();
    held_ = 0;
    voices_ = 0;
}

void Instance::stopProcessing() noexcept
{
    checkAudio("stop_processing");
    if (plugin_->stop_processing != nullptr)
        call(offline_.load(std::memory_order_acquire), [this] { plugin_->stop_processing(plugin_); });
    processing_.store(false, std::memory_order_release);
    dropEvents();
    noteEnded_ = false;
    letGo();
}

void Instance::letGo() noexcept
{
    std::uint8_t s = Running;
    if (! audio_.compare_exchange_strong(s, Idle, std::memory_order_acq_rel))
        audio_.store(Detached, std::memory_order_release); // a detach was requested meanwhile
}

void Instance::resetNow() noexcept
{
    ScopedAudioCall callGuard(inAudioCall_);
    if (audio_.load(std::memory_order_seq_cst) == Detached || ! processing_.load(std::memory_order_relaxed) ||
        plugin_->reset == nullptr)
        return;
    checkAudio("reset");
    call(offline_.load(std::memory_order_acquire), [this] { plugin_->reset(plugin_); });
}

void Instance::stopNow() noexcept
{
    ScopedAudioCall callGuard(inAudioCall_);
    if (audio_.load(std::memory_order_seq_cst) != Detached && processing_.load(std::memory_order_relaxed))
        stopProcessing();
}

void Instance::sleepCheck(clap_process_status st, float peak, bool inputActive, std::uint32_t frames,
                          bool noteEnded) noexcept
{
    noteEnded_ = noteEnded_ || noteEnded;
    if (st == CLAP_PROCESS_ERROR)
    {
        processErrors_.fetch_add(1, std::memory_order_relaxed);
        restartRequested_.store(true, std::memory_order_release);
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
            // sp16plugins 11.3: a tail of INT32_MAX frames or more is infinite (CLAP names INT32_MAX; more is no less).
            sleep = tailFrames_ < static_cast<std::uint32_t>(INT32_MAX) &&
                    quietFrames_ >= static_cast<std::int64_t>(tailFrames_);
            break;
        default: sleep = (noteEnded_ && voices_ <= 0) || quietBlocks_ >= kIdleBlocks; break;
    }
    if (sleep)
        stopProcessing();
}

bool Instance::process(const engine::BlockContext& ctx, const float* inL, const float* inR, float* outL,
                       float* outR) noexcept
{
    ScopedAudioCall callGuard(inAudioCall_);
    const auto frames = static_cast<std::uint32_t>(std::clamp(ctx.frames, 0, static_cast<int>(maxFrames_)));
    const std::uint8_t state = audio_.load(std::memory_order_seq_cst);
    if (state == Detached)
    {
        dropEvents();
        return false;
    }
    if (frames == 0)
    {
        events_.clear();
        return false;
    }
    const bool detach = state == DetachRequested;
    const bool inputActive = ports_.inChannels > 0 &&
                             (! silent(inL, static_cast<int>(frames)) || ! silent(inR, static_cast<int>(frames)));
    if (! processing_.load(std::memory_order_relaxed))
    {
        const bool edits = toAudio_.sizeApprox() != 0;
        const bool asked = processRequested_.exchange(false, std::memory_order_acq_rel);
        // sp16plugins 11.5: the transport starting wakes it too (a plug-in that plays along with it, an arpeggiator).
        const bool wake = events_.size() > 0 || edits || asked || inputActive || ctx.startedThisBlock;
        if (detach)
        {
            audio_.store(Detached, std::memory_order_release); // (not processing: nothing to stop)
            dropEvents();
            return false;
        }
        if (! wake)
        {
            events_.clear();
            return false;
        }
        // Claimed (Idle → Running) for what runs now, start_processing or a flush, so the main thread cannot detach and
        // deactivate it until this block lets go. A failed claim: the main thread detached it since this block began.
        std::uint8_t s = Idle;
        if (! audio_.compare_exchange_strong(s, Running, std::memory_order_acq_rel))
        {
            dropEvents();
            return false;
        }
        audioToken_.store(base::rt::threadToken(), std::memory_order_release);
        if (startFailed_.load(std::memory_order_relaxed) || ! startProcessing())
        {
            // It cannot process: no notes, no audio; what was asked of it arrives by a flush on this thread.
            if (edits || asked)
                flushInstead();
            dropEvents();
            letGo();
            return false;
        }
    }
    else
        processRequested_.store(false, std::memory_order_relaxed);

    // Host edits at frame 0 (before this block's notes, which are at ≥ 0: the list stays sorted), as many as the list
    // has room for (one kept for a detach's choke); the rest stay queued for the next block, which they keep awake.
    OutputEvents::Param p {};
    std::uint64_t taken = 0;
    const std::uint32_t room = InputEvents::kCapacity - (detach && held_ > 0 ? 1u : 0u);
    while (events_.size() < room && toAudio_.pop(p))
    {
        ++taken;
        if (p.kind == OutputEvents::Param::Value)
        {
            RtParamView info {}; // SSOT-03: the published snapshot, never params_/values_/paramIndex_
            const bool known = rtParam(p.id, info);
            events_.paramValue(0, p.id, p.value, known ? info.cookie : nullptr);
        }
        else
            events_.paramGesture(p.kind == OutputEvents::Param::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                       : CLAP_EVENT_PARAM_GESTURE_END,
                                 0, p.id);
    }
    if (detach && held_ > 0)
    {
        // It lets go of the audio thread (a restart, an unmount): what it holds is choked after this block's own
        // events (the block fades out), or a note-off dropped while it is detached would leave the note held.
        engine::notes::NoteEvent choke;
        choke.kind = engine::notes::NoteKind::Choke; // (no note id: every note)
        choke.frame = static_cast<std::uint8_t>(std::min<std::uint32_t>(frames - 1, UINT8_MAX));
        if (! pushNote_(choke, dialect_))
            ++droppedNotes_;
        held_ = 0;
    }
    if (tailChanged_.exchange(false, std::memory_order_acq_rel))
        tailFrames_ = tailExt_ != nullptr && tailExt_->get != nullptr
                          ? call(offline_.load(std::memory_order_acquire), [this] { return tailExt_->get(plugin_); })
                          : 0;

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
    const clap_process_status st =
        call(offline_.load(std::memory_order_acquire), [&] { return plugin_->process(plugin_, &proc); });
    delivered_.fetch_add(taken, std::memory_order_release); // the plug-in has them now (Instance.h "State")
    steadyTime_ += frames;
    events_.clear();

    bool noteEnded = false;
    for (std::uint32_t k = 0; k < out_.paramCount(); ++k)
    {
        if (! fromAudio_.push(out_.param(k)))
        {
            droppedFromAudio_.fetch_add(1, std::memory_order_relaxed);
            rescanParams_.store(true, std::memory_order_release);
        }
        if (out_.param(k).kind == OutputEvents::Param::Value)
            pluginEdited_.store(true, std::memory_order_relaxed);
    }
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
