// MidiStage, step 8: the transmit side (Appendix A.4; ported from v1 PR #13 engine/midi/MidiEngine::processOut).
#include "engine/Engine.h"
#include "engine/midi_rt/MidiStage.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::midi_rt
{
namespace
{
using model::LockSlot;
constexpr int kCcPb = 128, kCcAt = 129; // the ON CHANGE cache's slots of pitch bend and aftertouch
constexpr int kBendCentre = 8192;
constexpr std::array<LockSlot, kCcSlots> kCcLocks{LockSlot::Cc1P3, LockSlot::Cc1P4, LockSlot::Cc1P5, LockSlot::Cc1P6,
                                                  LockSlot::Cc2P1, LockSlot::Cc2P2, LockSlot::Cc2P3, LockSlot::Cc2P4,
                                                  LockSlot::Cc2P5, LockSlot::Cc2P6};
constexpr std::array<LockSlot, base::kMidiNotesPerStep> kNoteLocks{LockSlot::MidiNote, LockSlot::Note2, LockSlot::Note3,
                                                                   LockSlot::Note4};

int lockOr(const notes::NoteEvent& e, LockSlot slot, int fallback) noexcept
{
    float v = 0.0f;
    if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(static_cast<int>(slot), v) &&
        std::isfinite(v))
    {
        const double d = std::clamp(static_cast<double>(v), static_cast<double>(std::numeric_limits<int>::min()),
                                    static_cast<double>(std::numeric_limits<int>::max()));
        return static_cast<int>(std::lround(d));
    }
    return fallback;
}
float lockOr(const notes::NoteEvent& e, LockSlot slot, float fallback) noexcept
{
    float v = 0.0f;
    if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(static_cast<int>(slot), v) &&
        std::isfinite(v))
        return v;
    return fallback;
}
} // namespace

void MidiStage::send(std::uint32_t ports, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size,
                     std::int64_t at) noexcept
{
    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
        if (m & 1u)
            outSched_.message(static_cast<int>(p), b0, b1, b2, size, at);
}

// One controller value (128 = pitch bend 14-bit, 129 = aftertouch) on every port; ON CHANGE skips a repeat.
void MidiStage::sendCc(std::uint32_t ports, int ch, int cc, int value, std::int64_t at) noexcept
{
    for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
    {
        if (! (m & 1u))
            continue;
        auto& cached = ccCache_[p][static_cast<std::size_t>(ch)][static_cast<std::size_t>(cc)];
        if (ccResend_ == CcResend::OnChange && cached == value)
            continue;
        cached = static_cast<std::int16_t>(value);
        const auto c = static_cast<std::uint8_t>(ch);
        if (cc == kCcPb)
            outSched_.message(static_cast<int>(p), static_cast<std::uint8_t>(0xE0 | c),
                              static_cast<std::uint8_t>(value & 127), static_cast<std::uint8_t>((value >> 7) & 127), 3,
                              at);
        else if (cc == kCcAt)
            outSched_.message(static_cast<int>(p), static_cast<std::uint8_t>(0xD0 | c),
                              static_cast<std::uint8_t>(value), 0, 2, at);
        else
            outSched_.cc(static_cast<int>(p), ch, cc, value, at);
    }
}

void MidiStage::sendBankProgram(int scene, std::uint16_t mask, std::uint32_t ports) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (! (mask >> t & 1u))
            continue;
        const auto& s = tracks_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(t)];
        const int ch1 = effectiveOutChannel(scene, t);
        if (ch1 <= 0)
            continue; // OFF: skip transmitting
        const auto ch = static_cast<std::uint8_t>((ch1 - 1) & (kChannels - 1));
        const bool as1 = engine_->router().settings(scene, t).type == model::TrackType::As1;
        const TxProfile& prof = as1 ? kAs1Tx : kGenericTx;
        const auto cc = static_cast<std::uint8_t>(0xB0 | ch);
        for (int i = 0; i < prof.numPreamble; ++i)
            send(ports, cc, prof.preamble[static_cast<std::size_t>(i)][0],
                 prof.preamble[static_cast<std::size_t>(i)][1], 3, blockStart_);
        send(ports, cc, 0, s.bankMsb, 3, blockStart_);
        send(ports, cc, 32, s.bankLsb, 3, blockStart_); // lint-ok: CC 32 = bank select LSB
        send(ports, static_cast<std::uint8_t>(0xC0 | ch), s.program, 0, 2, blockStart_);
    }
}

void MidiStage::trackOut(const BlockContext& ctx, std::uint32_t ports) noexcept
{
    auto& router = engine_->router();
    const std::uint16_t outRacks = router.midiOutRacksMask();
    if (newlyGatedRacks_ == 0 && (ports == 0 || (outRacks == 0 && noteMaskAny_ == 0)))
        return;

    for (std::uint32_t m = newlyGatedRacks_, r = 0; m != 0; ++r, m >>= 1)
        if (m & 1u)
            outSched_.rackNotesOff(static_cast<int>(r));
    newlyGatedRacks_ = 0;

    std::array<std::uint16_t, base::kScenes> rackMask{};
    std::array<std::uint16_t, base::kScenes> rackMono{};
    std::uint16_t anyMask = 0;
    std::uint16_t nextNoteAny = 0;
    for (std::uint32_t rm = static_cast<std::uint16_t>(outRacks | noteMaskAny_); rm != 0; rm &= rm - 1)
    {
        const int r = __builtin_ctz(rm);
        const auto ri = static_cast<std::size_t>(r);
        std::uint16_t mask = 0, mono = 0;
        if (! ((gatedRacksMask_ >> r) & 1u))
        {
            mask = router.midiOutMask(r);
            mono = router.as1Mask(r);
        }
        for (std::uint32_t left = static_cast<std::uint32_t>(noteMask_[ri] & ~mask), t = 0; left != 0; ++t, left >>= 1)
            if (left & 1u)
                outSched_.rackTrackNotesOff(r, static_cast<int>(t)); // the track left MIDI / AS-1 or rack gated
        noteMask_[ri] = mask;
        if (mask != 0)
            nextNoteAny = static_cast<std::uint16_t>(nextNoteAny | (1u << r));
        rackMask[ri] = mask;
        rackMono[ri] = mono;
        anyMask = static_cast<std::uint16_t>(anyMask | mask);
    }
    noteMaskAny_ = nextNoteAny;
    if (ports == 0 || anyMask == 0)
        return;

    // BANK / PROGRAM: on a scene change, the first Start, and on request (popup, type change, project load). Not
    // gated by OUT NOTE/CC (plan §9.5; to confirm on the unit, §17).
    for (int r = 0; r < base::kRacks; ++r)
        if (rackMask[static_cast<std::size_t>(r)] == 0)
            lastScene_[static_cast<std::size_t>(r)] = -1;
    bool anySceneChanged = false;
    for (std::uint32_t rm = nextNoteAny; rm != 0; rm &= rm - 1)
    {
        const int r = __builtin_ctz(rm);
        if (lastScene_[static_cast<std::size_t>(r)] != r)
            anySceneChanged = true;
    }
    const bool firstStart = ctx.startedThisBlock && ! startedOnce_;
    if (ctx.startedThisBlock)
        startedOnce_ = true;
    if (anySceneChanged || ctx.startedThisBlock)
        setCcResend(ccResend_); // the ON CHANGE cache starts over
    if (firstStart || bankPending_)
    {
        bankPending_ = false;
        for (std::uint32_t rm = nextNoteAny; rm != 0; rm &= rm - 1)
        {
            const int r = __builtin_ctz(rm);
            sendBankProgram(r, rackMask[static_cast<std::size_t>(r)], ports);
            lastScene_[static_cast<std::size_t>(r)] = r;
        }
    }
    else if (anySceneChanged)
    {
        for (std::uint32_t rm = nextNoteAny; rm != 0; rm &= rm - 1)
        {
            const int r = __builtin_ctz(rm);
            if (lastScene_[static_cast<std::size_t>(r)] != r)
            {
                lastScene_[static_cast<std::size_t>(r)] = r;
                sendBankProgram(r, rackMask[static_cast<std::size_t>(r)], ports);
            }
        }
    }
    if (! out_[static_cast<std::size_t>(Enable::NoteCc)]) // OUT NOTE/CC (A.1)
        return;

    const double framesPerStep = 0.25 * 60.0 / (ctx.bpm > 0.0 ? ctx.bpm : 120.0) * sampleRate_;
    for (const auto& e : router.blockEvents())
    {
        const int r = e.rack & (base::kScenes - 1);
        const int t = e.track & kTracksMask;
        const auto ri = static_cast<std::size_t>(r);
        if (! (rackMask[ri] >> t & 1u))
            continue;
        if (e.kind == notes::NoteKind::AllOff || e.kind == notes::NoteKind::Choke)
        {
            outSched_.rackTrackNotesOff(r, t);
            continue;
        }
        if (e.kind != notes::NoteKind::On && e.kind != notes::NoteKind::Half)
            continue; // Off: the LENGTH gate ends the note (the sequencer's gate has the same length)
        const auto& s = tracks_[ri][static_cast<std::size_t>(t)];
        const int ch1 = effectiveOutChannel(r, t);
        if (ch1 <= 0)
            continue; // OFF: skip transmitting
        const int ch = (ch1 - 1) & (kChannels - 1);
        const std::int64_t at = blockStart_ + e.frame;
        // CC1 / CC2 (A p.51: "sent when pressing pads of a MIDI track or triggered by a sequence"): the ACTIVE values,
        // unless bypassed, just before the trigger's notes. CC1 P1 / P2 are pitch bend and aftertouch.
        if (! s.cc1Bypass && s.pitchBendActive)
            sendCc(ports, ch, kCcPb, lockOr(e, LockSlot::PitchBend, static_cast<int>(s.pitchBend)) + kBendCentre, at);
        if (! s.cc1Bypass && s.aftertouchActive)
            sendCc(ports, ch, kCcAt, lockOr(e, LockSlot::Aftertouch, static_cast<int>(s.aftertouch)), at);
        for (int i = 0; i < kCcSlots; ++i)
        {
            const auto si = static_cast<std::size_t>(i);
            if (s.ccActive[si] && ! (i < 4 ? s.cc1Bypass : s.cc2Bypass))
                sendCc(ports, ch, s.ccNumber[si], lockOr(e, kCcLocks[si], static_cast<int>(s.ccValue[si])), at);
        }
        int vel = lockOr(e, LockSlot::MidiVelocity, static_cast<int>(s.velocity));
        vel = vel > 0 ? vel : (e.velocity > 0 ? e.velocity : 100); // OFF = the pad / step velocity
        const float steps = lockOr(e, LockSlot::MidiLength, s.length);
        std::int64_t length = 0;
        if (std::isfinite(steps) && steps > 0.0f && std::isfinite(framesPerStep) && framesPerStep > 0.0)
        {
            constexpr double kMaxFrames = 9223372036854774784.0; // largest double < 2^63
            const double prod = static_cast<double>(steps) * framesPerStep;
            if (std::isfinite(prod) && prod > 0.0)
                length = prod >= kMaxFrames ? std::numeric_limits<std::int64_t>::max()
                                            : static_cast<std::int64_t>(std::llround(prod));
        }
        const int root = lockOr(e, LockSlot::MidiNote, static_cast<int>(s.notes[0])) + e.semitones;
        const int chord = (rackMono[ri] >> t & 1u) ? kAs1Tx.maxNotes : kGenericTx.maxNotes;
        std::array<int, base::kMidiNotesPerStep> played{-1, -1, -1, -1};
        for (int i = 0; i < chord; ++i)
        {
            const auto ii = static_cast<std::size_t>(i);
            const int offset = i == 0 ? 0 : lockOr(e, kNoteLocks[ii], static_cast<int>(s.notes[ii]));
            if (i > 0 && offset == 0)
                continue; // NOTE2–4 OFF
            const int n = root + offset;
            if (n < 0 || n > 127)
                continue;
            bool twice = false; // two of NOTE…NOTE4 on one key send it once (a second On would end the first)
            for (int p : played)
                twice = twice || p == n;
            if (twice)
                continue;
            played[ii] = n;
            for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
                if (m & 1u)
                    outSched_.note(static_cast<int>(p), ch, n, vel, at, length, t, r);
        }
    }
}

void MidiStage::processOut(const BlockContext& ctx) noexcept
{
    if (engine_ == nullptr)
        return;
    outSched_.beginBlock(blockStart_);
    for (int p = 0; p < kMaxPorts; ++p) // a port change ends that port's sounding notes
    {
        const std::uint32_t g = hub_.generation(p);
        if (g != generation_[static_cast<std::size_t>(p)])
        {
            generation_[static_cast<std::size_t>(p)] = g;
            outSched_.allNotesOff(p);
            for (auto& ch : ccCache_[static_cast<std::size_t>(p)])
                ch.fill(-1);
        }
    }
    auto& ts = engine_->transport();
    const auto& tr = ts.transport();
    if (ctx.stoppedThisBlock || ts.hardStopThisBlock() || tr.restartedThisBlock())
        outSched_.allNotesOff(); // the hanging-note guard: stop (a restart stopped too)
    const std::uint32_t ports = unitOut_ & (kMaxPorts < 32 ? (1u << kMaxPorts) - 1u : ~0u);
    const int beforeTrackOut = outSched_.pendingCount();
    trackOut(ctx, ports);
    const int afterTrackOut = outSched_.pendingCount();
    if (afterTrackOut > beforeTrackOut)
    {
        std::uint32_t activePorts = 0;
        const MidiOutEvent* evs = outSched_.pendingBegin();
        for (int i = beforeTrackOut; i < afterTrackOut; ++i)
        {
            if (evs[i].bytes[0] != 0xF8)
                activePorts |= (1u << (evs[i].port & (kMaxPorts - 1)));
        }
        for (std::uint32_t m = activePorts, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                event(static_cast<int>(EngineEvent::Kind::MidiActivity), static_cast<int>(p), 1, 0, 0.0f);
    }
    const ClockOutSettings s{out_[static_cast<std::size_t>(Enable::Clock)],
                             out_[static_cast<std::size_t>(Enable::StartStop)],
                             out_[static_cast<std::size_t>(Enable::SongPosition)], clockWhileStopped_};
    const double at = ctx.startedThisBlock ? tr.startPpq() : ctx.ppqStart;
    const auto spp16 = static_cast<std::int64_t>(std::llround(at * 4.0));
    const ClockOutEdges edges{ts.locatedThisBlock(), tr.startFrame(), tr.startPpq(), tr.restartedThisBlock()};
    clockOut_.process(ctx, s, ports, blockStart_, tr.ppqPerFrame(), edges, spp16, outSched_);
    outSched_.endBlock();
}
} // namespace engine::midi_rt
