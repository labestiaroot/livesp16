#include "surface/KeyChords.h"

#include "surface/ShellPort.h"

#include <bit>

namespace surface
{
namespace
{
bool targets(const Chord& ch, hal::Control c) noexcept
{
    switch (ch.target)
    {
    case Target::Control: return ch.control == c;
    case Target::AnyPad: return hal::isPad(c);
    case Target::AnyKnob: return hal::isKnob(c);
    }
    return false;
}

bool holds(When w, const ChordContext& ctx) noexcept
{
    using domain::PadMode;
    switch (w)
    {
    case When::Always: return true;
    case When::ScaleLit: return ctx.mode == PadMode::Scale;
    case When::SliceLit: return ctx.mode == PadMode::Slice;
    case When::MuteMode: return ctx.mode == PadMode::Mute;
    case When::NotMuteMode: return ctx.mode != PadMode::Mute;
    case When::RecFree: return (ctx.captures & kCaptureRec) == 0;
    }
    return false;
}
} // namespace

const Chord* findChord(hal::Control c, const ChordContext& ctx) noexcept
{
    const Chord* best = nullptr;
    int bestSpecificity = -1;
    for (const auto& ch : kChords)
    {
        if ((ctx.held & ch.held) == ch.held && targets(ch, c) && holds(ch.when, ctx))
        {
            const int specificity = std::popcount(ch.held);
            if (specificity > bestSpecificity)
            {
                best = &ch;
                bestSpecificity = specificity;
            }
        }
    }
    return best;
}
} // namespace surface
