#include "gui/screens/trackmenu/TrackMenuInternal.h"

#include "gui/core/Touch.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace gui::screens::trackmenu_detail
{
namespace
{
using Kind = hal::ControlEvent::Kind;
} // namespace

bool TrackPanel::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    // Physical Bar1..Bar4 switches shownBar for Band 3 step strip & BAR x/y readout.
    if (e.kind == Kind::Press && e.control >= hal::Control::Bar1 && e.control <= hal::Control::Bar4)
    {
        const int bar0 = static_cast<int>(e.control) - static_cast<int>(hal::Control::Bar1);
        const int bars = sequenceBarCount();
        state().shownBar = std::clamp(bar0, 0, std::max(0, bars - 1));
        return true;
    }
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        moveFocus(e.value);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        activate(focus_);
        return true;
    }
    if (touch::isTouch(e) && reorderSourceSlot_ >= 0)
    {
        const float x = touch::x(e);
        if (e.value == touch::kDrag)
        {
            const auto res = chainReorder_.move(x);
            reorderFingerX_ = x;
            reorderTargetSlot_ = res.targetSlot >= 0 ? res.targetSlot : reorderSourceSlot_;
            return true;
        }
        if (e.value == touch::kUp)
        {
            const auto res = chainReorder_.end();
            const int src = reorderSourceSlot_;
            reorderSourceSlot_ = -1;
            reorderTargetSlot_ = -1;
            if (res.committed && res.sourceSlot >= 0 && res.targetSlot >= 0 && res.sourceSlot != res.targetSlot)
            {
                host_->command({"device.move", static_cast<int>(DeviceScope::Track), res.sourceSlot, res.targetSlot});
            }
            else if (res.wasCleanTap && src >= 0)
            {
                const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
                if (! host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), track0, src}))
                    host_->open("device.fx");
                rememberReturnFocus(kFocusChain);
            }
            return true;
        }
        if (e.value == touch::kDown)
        {
            chainReorder_.cancel();
            reorderSourceSlot_ = -1;
            reorderTargetSlot_ = -1;
        }
    }
    if (! touch::isTouch(e) || e.value != touch::kDown)
        return false;

    const float x = touch::x(e), y = touch::y(e);
    if (state().shift && contains(kTrackShiftBar, x, y))
    {
        static constexpr std::string_view kOpens[3] = {"track.copyToTrack", "track.copyToScene", "confirm.deleteTrack"};
        for (int i = 0; i < 3; ++i)
            if (contains(trackShiftActionRect(i), x, y))
            {
                host_->open(kOpens[i]);
                return true;
            }
        return true;
    }

    // Band 1: vector pencil rename button
    if (contains(kRenameBtn, x, y))
    {
        openRenameDialog();
        return true;
    }
    // Band 1: MUTE MODE toggle
    if (contains(kMuteBtn, x, y))
    {
        focus_ = kFocusMute;
        toggleMuteMode();
        return true;
    }
    // Band 1: Right source actions (1-tap immediate)
    const auto& lay = layout();
    for (int i = 0; i < lay.actionCount; ++i)
    {
        if (contains(actionRect(i), x, y))
        {
            focus_ = kFocusAct0 + i;
            activateAction(i);
            return true;
        }
    }

    // Band 2: Signal Flow module cards
    for (int i = 0; i < lay.cardCount; ++i)
    {
        if (contains(cardRect(i), x, y))
        {
            const int item = kFocusCard0 + i;
            if (toggleBypass(item))
                return true;
            if (focus_ != item)
                focus_ = item; // 1st tap focuses + binds strip
            else
                activateCard(i); // 2nd tap opens module
            return true;
        }
    }

    // Band 2: DEVICE CHAIN (3 large FX cards)
    if (lay.hasDeviceChain && contains(kDeviceChainBox, x, y))
    {
        focus_ = kFocusChain;
        const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
        for (int u = 0; u < kMaxSlots; ++u)
        {
            const auto sr = fxSlotRect(u);
            if (! contains(sr, x, y))
                continue;
            const auto slot = readDeviceSlot(u);
            if (slot.occupied && (contains(fxBypassRect(u), x, y) || state().bypassMode))
            {
                if (! host_->command({"device.matrix.toggleBypass", static_cast<int>(DeviceScope::Track), track0, u}) &&
                    u < 2)
                    host_->command({"fx.toggleBypass", u, state().activeScene(), track0});
                return true;
            }
            if (slot.occupied)
            {
                chainReorder_.begin(x, u, 196.0f, kMaxSlots);
                reorderSourceSlot_ = u;
                reorderTargetSlot_ = u;
                reorderFingerX_ = x;
                reorderStartX_ = x;
                return true;
            }
            if (! host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), track0, u}))
                host_->open("device.fx");
            rememberReturnFocus(kFocusChain);
            return true;
        }
        return true;
    }

    // Band 3: Left SEQUENCE block -> 1 tap opens track.sequence
    if (lay.hasSequence && contains(kSeqBlock, x, y))
    {
        focus_ = kFocusSeq;
        if (host_->open("track.sequence"))
            rememberReturnFocus(kFocusSeq);
        return true;
    }

    // Band 3: Right MOTION block (● REC toggle + [EDIT] button)
    if (lay.hasSequence && contains(kMotionBlock, x, y))
    {
        focus_ = kFocusMotion;
        if (contains(hitArea(kMotionRecBtn), x, y))
        {
            const int t = state().selectedTrack;
            setTrackParam(*host_, "track.motionRec", t, trackFlag(*host_, "track.motionRec", t) ? 0.0f : 1.0f);
            return true;
        }
        if (contains(hitArea(kMotionEditBtn), x, y) || contains(kMotionBlock, x, y))
        {
            if (host_->open("track.motion"))
                rememberReturnFocus(kFocusMotion);
            return true;
        }
    }

    return contains(bounds(), x, y);
}

void TrackPanel::moveFocus(int d)
{
    int at = std::clamp(focus_, 0, kFocusCount - 1);
    for (int step = 0; step < std::abs(d); ++step)
    {
        int next = at;
        do
            next += d > 0 ? 1 : -1;
        while (next >= 0 && next < kFocusCount && ! focusable(next));
        if (next < 0 || next >= kFocusCount)
            break;
        at = next;
    }
    focus_ = at;
}

bool TrackPanel::toggleBypass(int item)
{
    if (! state().bypassMode || item < kFocusCard0 || item > kFocusCard3)
        return false;
    const auto id = bypassParamOfCard(item - kFocusCard0);
    if (id.empty())
        return false;
    const int t = state().selectedTrack;
    setTrackParam(*host_, id, t, trackFlag(*host_, id, t) ? 0.0f : 1.0f);
    return true;
}

void TrackPanel::toggleMuteMode()
{
    const int t = state().selectedTrack;
    const bool steps = trackFlag(*host_, "track.muteMode", t);
    setTrackParam(*host_, "track.muteMode", t, steps ? 0.0f : 1.0f);
}

void TrackPanel::openRenameDialog()
{
    const int t = state().selectedTrack;
    const int track0 = (t - 1) & (base::kTracks - 1);
    const int scene0 = state().activeScene();
    const auto& summary = state().tracks[static_cast<std::size_t>(track0)];

    DialogRequest d;
    d.title = "RENAME TRACK";
    char promptBuf[40];
    std::snprintf(promptBuf, sizeof promptBuf, "Name of track %02d:", t);
    d.prompt = promptBuf;
    d.text.assign(summary.name);
    d.hint = "1-24 characters or pick a quick chip";
    d.showQuickNames = true; // PR-D2 D-17: 8 quick-name chips (KICK..FX)
    d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"RENAME", ButtonStyle::Primary}};
    d.validate = [](std::string_view text) -> std::string
    {
        if (text.empty())
            return "Enter a track name";
        if (text.size() > 24)
            return "At most 24 characters";
        return {};
    };
    d.onResult = [h = host_, scene0, track0](int button, std::string_view text)
    {
        if (button != 1 || text.empty() || h == nullptr)
            return;
        std::string cmdId;
        cmdId.reserve(13 + text.size());
        cmdId.assign("track.rename.");
        cmdId.append(text);
        // ScreenHost::command dispatches synchronously; cmdId stays alive for the full call.
        const UiCommand cmd{cmdId, scene0, track0, 0};
        h->command(cmd);
    };
    host_->showDialog(std::move(d));
}

void TrackPanel::activateAction(int idx)
{
    const auto& lay = layout();
    if (idx < 0 || idx >= lay.actionCount)
        return;
    const auto& act = lay.actions[static_cast<std::size_t>(idx)];
    const int t = state().selectedTrack;
    if (act.kind == AK::Toggle && ! act.binds.empty())
    {
        setTrackParam(*host_, act.binds, t, trackFlag(*host_, act.binds, t) ? 0.0f : 1.0f);
        return;
    }
    if (act.opens == popups::kSourcePopup)
    {
        const int cur = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
        popups::openSourcePicker(*host_, {popups::SourceUse::Thru, cur, "THRU SOURCE", [h = host_, t](int code)
                                          { setTrackParam(*h, "track.input", t, static_cast<float>(code)); }});
        return;
    }
    if (act.opens == "plugin.presets")
    {
        host_->open("plugin.presets");
        return;
    }
    if (act.opens == "track.plugin" && ! hasPluginLoaded())
    {
        host_->open("plugin.select");
        return;
    }
    if (! act.opens.empty() && host_->open(act.opens))
        rememberReturnFocus(kFocusAct0 + idx);
}

void TrackPanel::activateCard(int idx)
{
    const auto& lay = layout();
    if (idx < 0 || idx >= lay.cardCount)
        return;
    if (cardBypassed(idx))
        return;
    const auto& cd = lay.cards[static_cast<std::size_t>(idx)];
    if (cd.opens == popups::kSourcePopup)
    {
        const int t = state().selectedTrack;
        const int cur = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
        popups::openSourcePicker(*host_, {popups::SourceUse::Thru, cur, "THRU SOURCE", [h = host_, t](int code)
                                          { setTrackParam(*h, "track.input", t, static_cast<float>(code)); }});
        return;
    }
    if (cd.opens == "track.plugin" && ! hasPluginLoaded())
    {
        host_->open("plugin.select");
        return;
    }
    if (! cd.opens.empty() && host_->open(cd.opens))
        rememberReturnFocus(kFocusCard0 + idx);
}

void TrackPanel::activate(int item)
{
    if (toggleBypass(item))
        return;
    if (item == kFocusMute)
    {
        toggleMuteMode();
        return;
    }
    if (item >= kFocusAct0 && item <= kFocusAct3)
    {
        activateAction(item - kFocusAct0);
        return;
    }
    if (item >= kFocusCard0 && item <= kFocusCard3)
    {
        activateCard(item - kFocusCard0);
        return;
    }
    if (item == kFocusChain)
    {
        const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
        if (! host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), track0, 0}))
            host_->open("device.fx");
        rememberReturnFocus(kFocusChain);
        return;
    }
    if (item == kFocusSeq)
    {
        if (host_->open("track.sequence"))
            rememberReturnFocus(kFocusSeq);
        return;
    }
    if (item == kFocusMotion)
    {
        if (host_->open("track.motion"))
            rememberReturnFocus(kFocusMotion);
    }
}
} // namespace gui::screens::trackmenu_detail
