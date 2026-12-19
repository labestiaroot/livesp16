#include "gui/core/Shell.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/core/Touch.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/Modal.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/widgets/Toast.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <string>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
using hal::Control;

// Fixed-area targets (PR-D2 D-03): [MIXER], [BUSES], [SONG], [UTILITY].
constexpr std::string_view kDeviceMatrix = "device.matrix", kDeviceFx = "device.fx";
constexpr std::string_view kProject = "project", kArranger = "arranger", kBpmQuantize = "bpmQuantize",
                           kTrackType = "track.type", kUtility = "utility", kMixer = "mixer",
                           kTrackSetting = "trackSetting";

bool stripHasColumns(const StripSpec& strip) noexcept
{
    for (const auto& col : strip.columns)
        if (! col.empty())
            return true;
    return false;
}
bool idleSleepActive(const UiState& state) noexcept
{
    return (state.busSleepMask & 1u) != 0 ||
           (state.activeRacksMask != 0 && (state.sleepingRacksMask & state.activeRacksMask) == state.activeRacksMask);
}
bool sameSceneBpmPrompt(const UiState::SceneBpmPrompt& a, const UiState::SceneBpmPrompt& b) noexcept
{
    return a.pending == b.pending && a.scene == b.scene && a.pattern == b.pattern && a.bpm == b.bpm;
}
constexpr int kMaxPopupDepth = 2; // UID-914 (a Message may stack above, errors only)
constexpr double kDspIntervalMs = 1000; // DSP USAGE: one readout per second, the average load over it
constexpr float kDspHigh = 0.8f;        // the readout turns `warn` at or above 80 % (a lasting 100 % cracks)

// UI-102, UI-403: the screen an extension jump key opens; SHIFT gives the neighbouring fixed-area screen that has no
// key of its own (SHIFT + ext.mixer = ARRANGER, SHIFT + ext.utility = TRACK SETTING). Empty = not a jump key.
std::string_view jumpTarget(Control c, bool shift) noexcept
{
    switch (c)
    {
    case Control::ExtMixer:
        return shift ? kArranger : kMixer;
    case Control::ExtUtility:
        return shift ? kTrackSetting : kUtility;
    case Control::ExtProject:
        return kProject;
    default:
        return {};
    }
}

const ScreenRegistry& required(const ScreenRegistry* r)
{
    static const ScreenRegistry empty{};
    return r != nullptr ? *r : empty;
}
const BodyRegistry& required(const BodyRegistry* r)
{
    static const BodyRegistry empty{};
    return r != nullptr ? *r : empty;
}

} // namespace

std::string_view ParamSource::label(std::string_view key, std::uint16_t scope, char* buf, int size) const
{
    const auto* s = spec(key);
    if (s == nullptr || s->kind != ColumnSpec::Kind::Enum || size <= 0)
        return {};
    const int n = s->formatValue(get(key, scope), buf, size);
    return n > 0 ? std::string_view(buf, static_cast<std::size_t>(std::min(n, size - 1))) : std::string_view{};
}

Shell::Shell(ShellConfig cfg)
    : screens_(required(cfg.screens)), bodies_(required(cfg.bodies)), popups_(cfg.popups), values_(cfg.values),
      measure_(std::move(cfg.measure)), log_(std::move(cfg.log)), commands_(std::move(cfg.commands)),
      views_(std::move(cfg.views)), nav_(screens_)
{
    nav_.setPresenter(this);
    rail_.reserve(L::railDenseMax);
    slideList_.reserve(2048, 16384);
    stack_.reserve(4);
    closing_.reserve(4);
    state_.tracks[0].hasContent = false;
    enterScreen(0);
}

Shell::~Shell()
{
    // A body may call back into the shell from its destructor (it unbinds its strip override, which walks the popup
    // stack): destroy it first, while every member it reaches is still alive.
    body_.reset();
    meter_.reset();
}

void Shell::log(const char* fmt, ...) const
{
    if (! log_)
        return;
    char line[200];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    log_(line);
}

UiContext Shell::context(const tokens::Palette& p, double nowMs)
{
    return UiContext{p, measure_, nowMs, focus_, themeStyle_};
}

bool Shell::hasBoundColumns() const noexcept
{
    for (const auto* spec : bound_)
        if (spec != nullptr)
            return true;
    return false;
}

bool Shell::stripCollapsed() const noexcept
{
    // PR-D2 D-02: STEP 1..16 p-lock hold immediately restores KnobStrip to 96 lpx.
    if (state_.effectiveStepHeldMask() != 0)
        return false;
    // Parameterless floating modal collapses KnobStrip (S4: MODAL_PASSTHROUGH, UID-913).
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
    {
        if ((*it)->closed)
            continue;
        if (! (*it)->bindings().empty())
            return false;
        if ((*it)->kind() == PopupSpec::Kind::Modal)
            return true;
        break;
    }
    return ! hasBoundColumns();
}

float Shell::effectiveStripY() const noexcept
{
    return stripCollapsed() ? L::canvasH : L::stripY;
}

RectF Shell::bodyBounds() const noexcept
{
    return stripCollapsed() ? L::bodyCollapsed : L::body;
}

RectF Shell::activeModalRect() const noexcept
{
    if (stripCollapsed())
        return L::modalPanel;
    // Clear KnobStrip (y=672) when a floating modal screen owns bound encoders (PR-D2 D-12/D-13).
    return {L::modalPanel.x, L::bodyY + L::gap, L::modalPanel.w, L::stripY - (L::bodyY + L::gap) - L::gap};
}

// --- navigation ------------------------------------------------------------------------------------------------------
void Shell::enterScreen(double nowMs)
{
    seenChanges_ = nav_.changes();
    if (! nav_.hasCurrent())
        return;
    const auto& s = nav_.current();
    screenSinceMs_ = nowMs;
    screenDirection_ = nav_.lastDirection();
    stripOverride_ = nullptr;
    focus_.screen = s.id;
    focus_.stripBound = false;
    const int remembered = nav_.focusOf(s.id);
    rail_.clear();
    const bool initialCollapsed = ! stripHasColumns(s.strip) && state_.effectiveStepHeldMask() == 0;
    const auto rects = L::bodyRects(s.body, initialCollapsed);
    const float railWidth = rects.rail.w > 0 ? rects.rail.w : L::railW;
    const std::size_t items = std::min(s.rail.size(), L::railDenseMax);
    for (std::size_t i = 0; i < items; ++i)
        rail_.emplace_back(&s.rail[i], static_cast<int>(i), items, railWidth);
    railOwner_ = nullptr;
    stripOwner_ = nullptr;
    leaveGuard_ = nullptr;
    presetOwner_ = nullptr;
    selectionKeeper_ = nullptr;
    body_.reset(); // lazy destroy on exit: 0 bytes body RAM when closed (PR-D2 D-08)
    const auto make = s.bodyComponent.empty() ? nullptr : bodies_.find(s.bodyComponent);
    const RectF modalRect = initialCollapsed
                                ? L::modalPanel
                                : RectF{L::modalPanel.x, L::bodyY + L::gap, L::modalPanel.w,
                                        L::stripY - (L::bodyY + L::gap) - L::gap};
    const RectF bodyContentRect =
        s.modal ? RectF{modalRect.x + L::pad, modalRect.y + L::modalTitleH + L::pad, modalRect.w - 2 * L::pad,
                        modalRect.h - L::modalTitleH - 2 * L::pad}
                : rects.content;
    body_ = make != nullptr ? make(s, BodyArgs{bodyContentRect, {}, this}) : nullptr;
    railOwner_ = dynamic_cast<RailOwner*>(body_.get());
    stripOwner_ = dynamic_cast<StripOwner*>(body_.get());
    leaveGuard_ = dynamic_cast<LeaveGuard*>(body_.get());
    presetOwner_ = dynamic_cast<PresetOwner*>(body_.get());
    selectionKeeper_ = dynamic_cast<SelectionKeeper*>(body_.get());
    meter_.reset();
    if (! s.meter.empty())
        meter_ = std::make_unique<Meter>(rects.meter, s.meter, &state_, &feeds_);
    touchOwner_ = TouchOwner::None;
    dragColumn_ = -1;
    closing_.clear();           // a fading popup may draw state of the screen it belonged to
    state_.bypassMode = false;  // the BYPASS mode ends with its screen (UI-221)
    state_.sceneLocked = false; // the next body says whether SCENE | PATTERN stays greyed
    state_.samplerRec = false;  // … and whether the status-row REC shows the sampler
    // Focus: the remembered one (UI-009), else the body when it has one, else the first rail item (holes skipped).
    int firstItem = -1;
    for (int i = 0; i < static_cast<int>(rail_.size()) && firstItem < 0; ++i)
        firstItem = railFocusable(i) ? i : -1;
    focus_.focused = railFocusable(remembered) ? remembered : (body_ != nullptr ? -1 : firstItem);
    boundSource_ = nullptr;
    resolveStrip();
    changedSinceFrame_ = true;
    char crumb[160];
    int n = 0;
    for (const auto t : nav_.breadcrumb())
        if (n < static_cast<int>(sizeof crumb))
            n += std::snprintf(crumb + n, sizeof crumb - static_cast<std::size_t>(n), "%s%.*s", n ? " > " : "",
                               static_cast<int>(t.size()), t.data());
    log("NAV %.*s (%s)", static_cast<int>(s.id.size()), s.id.data(), n > 0 ? crumb : "");
}

bool Shell::open(std::string_view id)
{
    // A guarded body is asked before a screen change; popups and the current screen pass.
    if (leaveGuard_ != nullptr && nav_.hasCurrent() && id != nav_.current().id && nav_.resolve(id) != nullptr &&
        ! leaveGuard_->mayLeave(id))
        return true;
    nav_.rememberFocus(focus_.focused);
    if (! nav_.open(id))
    {
        log("NAV %.*s not registered", static_cast<int>(id.size()), id.data());
        return false;
    }
    changedSinceFrame_ = true;
    return true;
}

void Shell::back()
{
    if (! popupOpen() && leaveGuard_ != nullptr && ! leaveGuard_->mayLeave({}))
        return;
    if (! popupOpen() && nav_.hasCurrent() && nav_.current().id == Navigator::kRoot && state_.focusedScene >= 0)
    {
        // BACK at root leaves the focused scene through the sole-owner domain command (PR-B single focus path).
        // Optimistic preview keeps TRACKS on the last rack for an immediate refresh; if no domain handles
        // the command (tests / no engine), the fallback owns the whole focus state, so the optimistic preview is
        // cleared with it — previewRack never stays stale after exiting focus (PR-SSOT-RACK W8).
        const int last = std::clamp(state_.focusedScene, 0, base::kScenes - 1);
        state_.previewRack = last;
        if (! command({"scene.focus", -1}))
        {
            state_.focusedScene = -1;
            state_.previewRack = -1;
        }
        changedSinceFrame_ = true;
        return;
    }
    if (! popupOpen() && nav_.hasCurrent() && nav_.current().id == kMixer && state_.mixerLayer != 0)
    {
        state_.mixerLayer = 0;
        command({"mixer.toggleLayer", 0});
        changedSinceFrame_ = true;
        return;
    }
    if (! popupOpen())
        nav_.rememberFocus(focus_.focused);
    nav_.back();
}

void Shell::home()
{
    if (const auto* top = topPopup(); top != nullptr && top->blocksHome())
        return; // a blocking progress ignores HOME until done
    if (! popupOpen() && leaveGuard_ != nullptr && nav_.hasCurrent() && nav_.current().id != Navigator::kRoot &&
        ! leaveGuard_->mayLeave(Navigator::kRoot))
        return;
    nav_.rememberFocus(focus_.focused);
    nav_.home();
}

void Shell::selectTrack(int t)
{
    if (t < 1 || t > base::kTracks || t == state_.selectedTrack)
        return;
    if (selectionKeeper_ != nullptr && selectionKeeper_->keepsSelection(t))
        return; // the pad still plays; the screen keeps its track (the PLUGIN page keeps its instrument)
    state_.selectedTrack = t; // screens follow the selection (UI-205, UI-405)
    changedSinceFrame_ = true;
}

void Shell::bindStrip(const StripSpec* strip)
{
    stripOverride_ = strip;
    focus_.stripBound = strip != nullptr;
    resolveStrip();
}

void Shell::showToast(std::string_view text)
{
    ToastRequest r;
    r.text.assign(text);
    showToast(std::move(r));
}

// --- strip binding ---------------------------------------------------------------------------------------------------
void Shell::resolveStrip()
{
    if (! nav_.hasCurrent())
        return;
    const PopupWidget* top = nullptr;
    for (auto it = stack_.rbegin(); it != stack_.rend() && top == nullptr; ++it)
        if (! (*it)->closed && ! (*it)->bindings().empty())
            top = it->get();
    popupStrip_ = top != nullptr;
    const void* source = top != nullptr              ? static_cast<const void*>(top)
                         : stripOverride_ != nullptr ? static_cast<const void*>(stripOverride_)
                                                     : static_cast<const void*>(&nav_.current());
    if (source == boundSource_)
        return;
    boundSource_ = source;
    stripRebound_ = true;
    bound_.fill(nullptr);
    boundKey_.fill({});
    touchedMs_.fill(-1e9);
    if (top != nullptr) // the popup's own columns (UID-125, PR-D2 D-13): show modal's real title in owner bar
    {
        for (const auto& b : top->bindings())
            if (b.column < base::kKnobs && values_ != nullptr)
            {
                boundKey_[b.column] = b.key;
                bound_[b.column] = values_->spec(b.key);
            }
        groupMask_ = 0;
        const auto title = top->stripTitle();
        tab_.set(title.empty() ? nav_.current().title : title);
        return;
    }
    const auto& strip = stripOverride_ != nullptr ? *stripOverride_ : nav_.current().strip;
    for (std::size_t n = 0; n < bound_.size(); ++n)
    {
        boundKey_[n] = strip.columns[n];
        const auto* own =
            stripOwner_ != nullptr && ! strip.columns[n].empty() ? stripOwner_->stripSpec(strip.columns[n]) : nullptr;
        bound_[n] = own != nullptr                                   ? own
                    : strip.columns[n].empty() || values_ == nullptr ? nullptr
                                                                     : values_->spec(strip.columns[n]);
    }
    groupMask_ = strip.groupMask;
    tab_.set(strip.tab.empty() && nav_.current().modal ? nav_.current().title : strip.tab);
}

bool Shell::knobLockable(int n0) const
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return false;
    const auto n = static_cast<std::size_t>(n0);
    const ColumnSpec* spec = bound_[n];
    std::string_view key = boundKey_[n];
    const bool pendingNav = nav_.hasCurrent() && nav_.changes() != seenChanges_;
    if (pendingNav)
    {
        const auto& strip = nav_.current().strip;
        key = strip.columns[n];
        spec = key.empty() ? nullptr : values_->spec(key);
    }
    if (spec == nullptr || ! spec->lockable)
        return false;
    if (values_->columnDisabled(key, state_.trackScope()))
        return false;
    if (! pendingNav && ! stripRebound_)
    {
        const auto& col = strip_.model().columns[n];
        if (col.readOnly || (col.disabled && state_.effectiveStepHeldMask() == 0))
            return false;
    }
    return true;
}

void Shell::turnEncoder(int n0, int detents, double nowMs)
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return;
    if (nav_.changes() != seenChanges_) // the screen changed since the strip was bound: rebind first
        resolveStrip();
    const auto n = static_cast<std::size_t>(n0);
    const auto* spec = bound_[n];
    const auto key = boundKey_[n];
    const auto& col = strip_.model().columns[n];
    if (spec == nullptr || col.disabled || col.readOnly || detents == 0)
        return; // an empty or disabled column ignores its encoder (UI-002/003)
    const auto scope = state_.trackScope();
    if (stripOwner_ != nullptr && ! popupStrip_ && stripOwner_->stripTurn(n0, *spec, detents, state_.shift))
    {
        touchedMs_[n] = nowMs;
        strip_.lastTouchMs = nowMs;
        changedSinceFrame_ = true;
        log("INPUT knob%d %+d (%.*s, screen)", n0 + 1, detents, static_cast<int>(key.size()), key.data());
        return;
    }
    const std::uint16_t heldMask = state_.effectiveStepHeldMask();
    float v = values_->get(key, scope);
    if (heldMask != 0)
    {
        if (! spec->lockable)
            return; // greyed while a step is held (UI-204)
        const int barOffset = (state_.shownBar & 3) * (base::kStepsPerPattern / 4);
        for (int k = 0; k < base::kPads; ++k)
        {
            if ((heldMask >> k & 1u) == 0)
                continue;
            const int patternStep = barOffset + k + 1;
            float cur = v;
            values_->lockOf(key, scope, patternStep, cur);
            values_->setLock(key, scope, patternStep, spec->step(cur, detents, state_.shift));
        }
    }
    else
        values_->set(key, scope, spec->step(v, detents, state_.shift));
    touchedMs_[n] = nowMs;
    strip_.lastTouchMs = nowMs;
    changedSinceFrame_ = true;
    float now = values_->get(key, scope);
    if (heldMask != 0)
        values_->lockOf(key, scope, state_.heldPatternStep(), now);
    char buf[32];
    const int len = std::clamp(spec->formatValue(now, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1);
    log("INPUT knob%d %+d (%.*s = %.*s%s)", n0 + 1, detents, static_cast<int>(key.size()), key.data(), len, buf,
        heldMask != 0 ? " lock" : "");
}

void Shell::updateStripModel(double nowMs)
{
    resolveStrip();
    stripRebound_ = false;
    auto& m = strip_.model();
    const std::uint16_t heldMask = state_.effectiveStepHeldMask();
    m.stepHeld = state_.stepHeld > 0 ? state_.stepHeld : (heldMask != 0 ? std::countr_zero(heldMask) + 1 : 0);
    m.groupMask = groupMask_;
    // "{track}" in a tab is the selected track's number (HOME: "TRACK {track}" → "TRACK 1").
    const auto t = tab_.view();
    if (const auto at = t.find("{track}"); at != std::string_view::npos)
    {
        tabShown_.format("%.*s%d%.*s", static_cast<int>(at), t.data(), state_.selectedTrack,
                         static_cast<int>(t.size() - at - 7), t.data() + at + 7);
        m.tab = tabShown_.view();
    }
    else
        m.tab = t;
    const auto scope = state_.trackScope();
    for (std::size_t n = 0; n < m.columns.size(); ++n)
    {
        auto& c = m.columns[n];
        c = {};
        const auto* spec = bound_[n];
        if (spec == nullptr)
            continue;
        const auto key = boundKey_[n];
        c.spec = spec;
        if (values_ != nullptr)
        {
            c.value = values_->get(key, scope);
            if (heldMask != 0)
            {
                float lock = 0;
                if (values_->lockOf(key, scope, state_.heldPatternStep(), lock))
                {
                    c.locked = true;
                    c.value = lock;
                }
                c.disabled = ! spec->lockable;
            }
            if (values_->columnDisabled(key, scope))
                c.disabled = true;
        }
        else if (heldMask != 0)
            c.disabled = ! spec->lockable;
        c.touched = nowMs - touchedMs_[n] < timing::recentlyTouchedMs;
        c.fine = state_.shift;
        if (stripOwner_ != nullptr && ! popupStrip_)
            stripOwner_->stripColumn(static_cast<int>(n), c);
    }
}

// The status row's MUTE badge detail: the current scene's tracks' MUTE MODE — one name when they agree, else the split.
// Cached by the values' revision (Core 0: no 16-get param storm every frame); revision 0 = no tracking, recompute.
std::string_view Shell::muteModeSummary()
{
    if (state_.padMuteView != UiState::PadMuteView::Mute || values_ == nullptr ||
        values_->spec("track.muteMode") == nullptr)
    {
        muteModeValid_ = false;
        return {};
    }
    const std::uint64_t rev = values_->revision();
    const std::uint16_t scope = state_.trackScope();
    if (rev != 0 && muteModeValid_ && rev == muteModeRev_ && scope == muteModeScope_ &&
        state_.padMuteView == muteModeView_)
    {
        if (muteModeSteps_ == 0)
            return "STOP SOUND";
        if (muteModeSteps_ == base::kTracks)
            return "STOP STEPS";
        return muteModeText_.view();
    }
    int steps = 0;
    for (int t = 1; t <= base::kTracks; ++t)
        steps += values_->get("track.muteMode", state_.trackScope(t)) >= 0.5f ? 1 : 0;
    if (rev != 0)
    {
        muteModeRev_ = rev;
        muteModeScope_ = scope;
        muteModeView_ = state_.padMuteView;
        muteModeSteps_ = steps;
        muteModeValid_ = true;
    }
    if (steps == 0)
        return "STOP SOUND";
    if (steps == base::kTracks)
        return "STOP STEPS";
    muteModeText_.format("SOUND %d \xC2\xB7 STEPS %d", base::kTracks - steps, steps); // ·
    return muteModeText_.view();
}

bool Shell::dspShown() const
{
    return values_ != nullptr && values_->spec("ui.showDsp") != nullptr && values_->get("ui.showDsp", 0) >= 0.5f;
}

void Shell::updateFrameModels(double nowMs)
{
    const auto& s = nav_.current();
    // DSP / CPU USAGE: Bootstrap populates state_.cpu ("DSP 37%", "CPU 12%", "DSP 37% CPU 12%") and state_.cpuHigh;
    // when empty and a standalone dspLoad_ source is wired, fall back to sampling it here.
    std::string_view cpuText = state_.cpu.view();
    bool cpuHigh = state_.cpuHigh;
    if (cpuText.empty() && dspLoad_ && dspShown())
    {
        if (! dspShown_)
        {
            dsp_ = dspLoad_(); // drops the load gathered while the readout was off
            dspSampledMs_ = nowMs;
            dspHigh_ = false;
            dspText_.set("--");
        }
        else if (nowMs - dspSampledMs_ >= kDspIntervalMs)
        {
            dspSampledMs_ = nowMs;
            const DspLoad d = dspLoad_();
            dspHigh_ = d.load >= kDspHigh || d.xruns != dsp_.xruns;
            dsp_ = d;
            if (d.load >= 0)
                dspText_.format("%d%%", static_cast<int>(std::lround(std::min(d.load, 9.99f) * 100.0f)));
            else
                dspText_.set("--");
        }
        dspShown_ = true;
        cpuText = dspText_.view();
        cpuHigh = dspHigh_;
    }
    else
        dspShown_ = false;
    drawnCpu_ = state_.cpu;
    drawnCpuHigh_ = state_.cpuHigh;
    const bool idleSleepNow = idleSleepActive(state_);
    drawnIdleSleep_ = idleSleepNow;
    statusRow_.set({nav_.breadcrumb(), state_.playing, state_.recArmed || state_.samplerRec, state_.midiInAtMs,
                    state_.midiOutAtMs, state_.syncBadge, state_.syncLost, cpuText, cpuHigh, state_.padMuteView,
                    muteModeSummary(), idleSleepNow});
    drawnPadMuteView_ = state_.padMuteView;
    ContextBarModel cb = contextBar_.model();
    cb.kind = s.contextBar;
    bool projectPage = false;
    for (const auto id : nav_.path())
        projectPage |= id == kProject;
    cb.back =
        s.contextBar == ContextBarKind::TrackContext || s.contextBar == ContextBarKind::TrackTypeBypass || projectPage;
    cb.bpm = state_.bpm.view();
    cb.quantize = state_.quantize.view();
    static_assert(base::kScenes <= 99, "scene labels use %02d");
    sceneText_.format("%02d", state_.scene);
    patternText_.format("%02d", state_.pattern);
    cb.scene = sceneText_.view();
    cb.pattern = patternText_.view();
    cb.position = state_.position.view();
    cb.playing = state_.playing;
    cb.patternScope = state_.patternScope;
    cb.activeDevices = state_.activeDeviceCount;
    cb.xyFxActive = state_.xyFxActive;
    cb.menuSelected = -1;
    for (const auto id : nav_.path())
    {
        if (id == kMixer)
            cb.menuSelected = 0;
        else if (id == kDeviceMatrix || id == kDeviceFx || id == "track.fx1" || id == "track.fx2" ||
                 id == "mixer.busFx" || id == "mixer.output")
            cb.menuSelected = 1;
        else if (id == kArranger)
            cb.menuSelected = 2;
        else if (id == kUtility)
            cb.menuSelected = 3;
    }
    const auto& tr = state_.selected();
    cb.track = state_.selectedTrack;
    cb.trackName = tr.name;
    cb.typeBadge = tr.typeBadge;
    // TRACK MENU (UI-225): the type's full name; the badges stay short.
    cb.trackType = tr.typeBadge == "SMPL"   ? std::string_view("SAMPLE")
                   : tr.typeBadge == "AS-1" ? std::string_view("TORAIZ AS-1")
                   : tr.typeBadge == "PLUG" ? std::string_view("PLUGIN")
                                            : tr.typeBadge;
    cb.stretchBadge = tr.hasContent ? tr.stretchBadge : std::string_view{};
    cb.loopGlyph = tr.hasContent ? tr.loopGlyph : std::string_view{};
    cb.missing = tr.missing;
    cb.bypass = state_.bypassMode;
    // A body that shows a slot with presets puts its PRESET card in slot E (gui/core/Presets.h).
    auto* presets = presetOwner_ != nullptr ? presetOwner_->presetSource() : nullptr;
    cb.preset = presets != nullptr && presets->info(presetInfo_);
    if (cb.preset)
    {
        presetCaption_ = presetCaption(presetInfo_);
        presetName_ = presetInfo_.name.empty() ? std::string("No preset") : presetInfo_.name;
        cb.presetCaption = presetCaption_;
        cb.presetName = presetName_;
        cb.presetModified = presetInfo_.modified;
        cb.presetNone = presetInfo_.name.empty();
        cb.presetOrigin = presetInfo_.origin == PresetKind::User      ? std::string_view("USER")
                          : presetInfo_.origin == PresetKind::Factory ? std::string_view("FACTORY")
                                                                      : std::string_view{}; // INIT says it
        cb.presetChip = presetInfo_.chip;
        cb.back = true; // the card replaces the menu buttons: BACK leaves
    }
    if (nowMs - pressedAtMs_ > tk::motionFastMs)
        cb.pressed = -1; // pressed state for motion.fast (UID-156)
    contextBar_.set(cb);

    // Rail items: toggles and options show their bound parameter; a RailOwner body refines the state.
    const auto scope = state_.trackScope();
    for (std::size_t i = 0; i < rail_.size(); ++i)
    {
        auto& item = rail_[i];
        auto& st = item.state();
        if (isRailHole(*item.spec()))
            continue;
        st.focused = focus_.focused == static_cast<int>(i) && ! popupOpen();
        const auto key = item.spec()->binds;
        const auto* spec = key.empty() || values_ == nullptr ? nullptr : values_->spec(key);
        st.disabled = ! item.spec()->opens.empty() && nav_.resolve(item.spec()->opens) == nullptr &&
                      ! popupKnown(item.spec()->opens);
        if (spec != nullptr)
        {
            st.on = values_->get(key, scope) >= 0.5f;
            if (item.spec()->kind == RailItemSpec::Kind::Option)
                st.value = values_->label(key, scope, railText_[i].data(), static_cast<int>(railText_[i].size()));
        }
        if (railOwner_ != nullptr)
            railOwner_->railState(static_cast<int>(i), *item.spec(), st);
    }
    updateStripModel(nowMs);
}

void Shell::frame(DrawList& dl, double nowMs)
{
    nowMs_ = nowMs;
    eraseClosedPopups();
    if (nav_.changes() != seenChanges_)
        enterScreen(nowMs);
    if (! nav_.hasCurrent())
        return;
    syncSceneBpmPrompt();
    std::uint16_t silencedMask = 0;
    for (std::size_t r = 0; r < base::kRacks; ++r)
        if (state_.racks[r].mute)
            silencedMask = static_cast<std::uint16_t>(silencedMask | (std::uint16_t {1} << r));
    feeds_.poll(nowMs, &state_, silencedMask);
    updateFrameModels(nowMs);

    const auto& base = theme::palette();
    auto ctx = context(base, nowMs);
    dl.fill(L::canvas, base.bg);

    // Body, with the screen push/pop transition: cross-fade + 16 lpx slide in the direction of travel (motion.slow).
    const double slowMs = state_.reduceMotion ? 0 : tk::motionSlowMs;
    const float t = theme::ease(theme::progress(nowMs, screenSinceMs_, slowMs));
    const auto bodyPalette = t < 1 ? theme::faded(base, t) : base;
    UiContext bodyCtx{bodyPalette, measure_, nowMs, focus_, themeStyle_};
    const bool modalScreen = nav_.current().modal;
    // For floating modal screens (PR-D2 D-12), draw static chrome behind the modal scrim/panel so L::modalPanel
    // (y=64..704 when KnobStrip collapses) is never occluded by ContextBar (y=32..112), matching Modal popups.
    if (modalScreen)
    {
        statusRow_.build(dl, ctx);
        contextBar_.build(dl, ctx);
        draw::scrim(dl, bodyPalette, L::canvas);
    }
    // During the transition the body is built into a scratch list and re-appended shifted by the slide offset (the
    // DrawList has no transform); otherwise it is built in place.
    const float slide =
        t < 1 && screenDirection_ != 0 ? L::screenSlide * (1 - t) * static_cast<float>(screenDirection_) : 0;
    auto& target = slide != 0 ? slideList_ : dl;
    if (slide != 0)
        slideList_.clear();
    if (modalScreen)
    {
        const RectF mr = activeModalRect();
        draw::panel(target, bodyPalette, themeStyle_, mr);
        draw::titleBand(target, bodyPalette, themeStyle_, mr, L::modalTitleH, nav_.current().title, false, true, true);
    }
    for (std::size_t i = 0; i < rail_.size(); ++i)
    {
        const auto& item = rail_[i];
        if (isRailHole(*item.spec()))
            continue;
        if (railOwner_ == nullptr ||
            ! railOwner_->railDraw(static_cast<int>(i), *item.spec(), item.state(), target, bodyCtx))
            item.build(target, bodyCtx);
    }
    if (meter_)
        meter_->build(target, bodyCtx);
    if (body_)
        body_->build(target, bodyCtx);
    if (slide != 0)
        for (const auto& c : slideList_.commands())
        {
            const RectF r{c.rect.x + slide, c.rect.y, c.rect.w, c.rect.h};
            if (c.op == DrawCmd::Op::Fill)
                dl.fill(r, c.argb, c.radius);
            else if (c.op == DrawCmd::Op::Stroke)
                dl.stroke(r, c.argb, c.strokeWidth, c.radius);
            else if (c.op == DrawCmd::Op::Image && c.image != nullptr)
                dl.image(r, *c.image, c.argb);
            else if (c.op == DrawCmd::Op::Text)
                dl.text(r.x, r.y, c.align, c.style, c.argb, slideList_.textOf(c));
        }

    // The frame regions never animate (UID-015: static chrome).
    if (! modalScreen)
    {
        statusRow_.build(dl, ctx);
        contextBar_.build(dl, ctx);
    }
    const bool covered = std::any_of(stack_.begin(), stack_.end(), [](const auto& p) { return p->coversStrip(); });
    // A screen that bound its strip while it was built (PluginPage: the encoders' page) is shown this frame.
    if (stripRebound_)
        updateStripModel(nowMs);
    const bool collapsed = stripCollapsed();
    if (! covered && ! collapsed && ! popupStrip_)
        strip_.build(dl, ctx);
    buildPopups(dl, base, ctx, nowMs);
    // When a Modal popup owns the KnobStrip (D-13 1:1 binding), draw the strip above the scrim so it stays crisp.
    if (! covered && ! collapsed && popupStrip_)
        strip_.build(dl, ctx);
    changedSinceFrame_ = false;
}

void Shell::buildPopups(DrawList& dl, const tokens::Palette& base, UiContext& ctx, double nowMs)
{
    // A scrim under each modal level (a nested popup dims its parent with a second scrim, UID-914).
    const double baseMs = state_.reduceMotion ? 0 : tk::motionBaseMs;
    int level = 0;
    for (const auto& p : stack_)
    {
        if (! p->modal() || ! p->visibleAt(nowMs))
            continue;
        const float e = theme::ease(theme::progress(nowMs, p->openedMs, baseMs));
        draw::scrim(dl, theme::faded(base, e), L::canvas);
        p->dx = level > 0 && p->kind() == PopupSpec::Kind::List ? L::nestedOffset : 0;
        p->dy = L::popupRise * (1 - e) + p->dx;
        const auto pal = e < 1 ? theme::faded(base, e) : base;
        UiContext pctx{pal, measure_, nowMs, focus_, themeStyle_};
        p->build(dl, pctx);
        ++level;
    }
    // Closing popups: the reverse of the open transition (fade + 8 lpx sink), scrim included.
    for (auto& p : closing_)
    {
        const float e = 1 - theme::ease(theme::progress(nowMs, p->closedMs, baseMs));
        if (e <= 0)
            continue;
        draw::scrim(dl, theme::faded(base, e), L::canvas);
        p->dy = L::popupRise * (1 - e) + p->dx;
        UiContext pctx{theme::faded(base, e), measure_, nowMs, focus_, themeStyle_};
        p->build(dl, pctx);
    }
    closing_.erase(
        std::remove_if(closing_.begin(), closing_.end(), [&](const auto& p) { return nowMs - p->closedMs >= baseMs; }),
        closing_.end());
    // Caution chips and the toast above the scrim (UID-916): at most two chips, then the newest plus "+n" (UID-909).
    if (cautionCount_ > 0)
    {
        float right = L::notifyX1;
        if (cautionCount_ > 2)
        {
            moreText_.format("+%d", static_cast<int>(cautionCount_ - 1));
            right = Toast::drawCautionChip(dl, ctx, right, moreText_.view()) - tk::space[2];
            Toast::drawCautionChip(dl, ctx, right, cautions_[cautionCount_ - 1].text);
        }
        else
            for (std::size_t i = cautionCount_; i-- > 0;)
                right = Toast::drawCautionChip(dl, ctx, right, cautions_[i].text) - tk::space[2];
    }
    if (toast_)
    {
        toast_->tick(nowMs, measure_);
        if (! toast_->closed)
            toast_->build(dl, ctx);
    }
}

bool Shell::dirty(double nowMs) const
{
    const bool idleSleepNow = idleSleepActive(state_);
    if (changedSinceFrame_ || nav_.changes() != seenChanges_ || nowMs - screenSinceMs_ < tk::motionSlowMs + 20 ||
        strip_.dirty(nowMs) || statusRow_.dirty(nowMs) || state_.padMuteView != drawnPadMuteView_ ||
        state_.cpu.view() != drawnCpu_.view() || state_.cpuHigh != drawnCpuHigh_ || idleSleepNow != drawnIdleSleep_ ||
        ! sameSceneBpmPrompt(state_.sceneBpmPrompt, drawnSceneBpmPrompt_))
        return true;
    if (state_.cpu.view().empty() && dspLoad_ &&
        (dspShown() != dspShown_ || (dspShown_ && nowMs - dspSampledMs_ >= kDspIntervalMs)))
        return true; // the DSP readout turned on or off, or is due
    if ((body_ && body_->dirty(nowMs)) || (meter_ && meter_->dirty(nowMs)) || (toast_ && ! toast_->closed))
        return true;
    for (const auto& p : stack_)
        if (nowMs - p->openedMs < tk::motionBaseMs + timing::progressDelayMs + 20 || p->dirty(nowMs))
            return true;
    return ! closing_.empty();
}

// --- input -----------------------------------------------------------------------------------------------------------
void Shell::interruptAnimations() noexcept
{
    screenSinceMs_ = -1e9; // UID-065: input applies immediately and every running transition jumps to its end
    closing_.clear();      // a close fade ends at once
    for (auto& p : stack_)
        if (p->kind() != PopupSpec::Kind::Message || p->visibleAt(nowMs_))
            p->openedMs = std::min(p->openedMs, nowMs_ - tk::motionBaseMs);
}

bool Shell::railFocusable(int i) const noexcept
{
    return i >= 0 && i < static_cast<int>(rail_.size()) && ! isRailHole(*rail_[static_cast<std::size_t>(i)].spec());
}

RectF Shell::railRect(int i) const noexcept
{
    const auto& item = rail_[static_cast<std::size_t>(i)];
    RectF r = item.bounds();
    if (railOwner_ != nullptr)
        railOwner_->railRect(i, *item.spec(), r);
    return r;
}

void Shell::moveRailFocus(int d)
{
    const int n = static_cast<int>(rail_.size());
    int first = -1, last = -1;
    for (int i = 0; i < n; ++i)
        if (railFocusable(i))
        {
            first = first < 0 ? i : first;
            last = i;
        }
    if (first < 0 || d == 0)
        return;
    if (focus_.focused < 0)
    {
        focus_.focused = d > 0 ? first : last;
        return;
    }
    // Holes are skipped; past the last item a RailOwner body may take the focus (its first element).
    const int step = d > 0 ? 1 : -1;
    int i = focus_.focused;
    for (int k = 0; k < std::abs(d); ++k)
    {
        int next = i + step;
        while (next >= 0 && next < n && ! railFocusable(next))
            next += step;
        if (next < 0 || next >= n)
        {
            if (step > 0 && railOwner_ != nullptr && railOwner_->railFocusEnter(std::abs(d) - k))
            {
                focus_.focused = -1;
                return;
            }
            break;
        }
        i = next;
    }
    focus_.focused = i;
}

void Shell::activateRail(int i, float x, float y)
{
    if (! railFocusable(i))
        return;
    const auto& spec = *rail_[static_cast<std::size_t>(i)].spec();
    focus_.focused = i;
    const auto key = spec.binds;
    const auto* p = key.empty() || values_ == nullptr ? nullptr : values_->spec(key);
    log("INPUT rail %.*s", static_cast<int>(spec.label.size()), spec.label.data());
    if (railOwner_ != nullptr && railOwner_->railActivate(i, spec, x, y))
        return; // the screen's own action (RailOwner)
    const auto scope = state_.trackScope();
    switch (spec.kind)
    {
    case RailItemSpec::Kind::Button:
        if (! spec.opens.empty())
            open(spec.opens);
        break;
    case RailItemSpec::Kind::Toggle:
        if (p != nullptr)
            values_->set(key, scope, values_->get(key, scope) >= 0.5f ? p->minValue : p->maxValue);
        else if (! spec.opens.empty())
            open(spec.opens);
        break;
    case RailItemSpec::Kind::Option:
        if (! spec.opens.empty())
            open(spec.opens);
        else if (p != nullptr && p->kind == ColumnSpec::Kind::Enum)
            presentEnum(key, scope);
        break;
    }
}

void Shell::contextAction(ContextBar::Item item)
{
    auto cb = contextBar_.model();
    cb.pressed = item;
    contextBar_.set(cb);
    pressedAtMs_ = nowMs_;
    const auto current = nav_.current().id;
    switch (item)
    {
    case ContextBar::SlotA:
        if (cb.back)
            back();
        else
            open(kProject);
        break;
    case ContextBar::Bpm:
    case ContextBar::Quantize:
        open(kBpmQuantize);
        break;
    case ContextBar::PatternScope:
        if (! command({"pattern.cycleScope", 0}))
        {
            state_.patternScope = (state_.patternScope + 1) % 3;
            changedSinceFrame_ = true;
        }
        break;
    case ContextBar::Mixer:
        if (current != kMixer)
            open(kMixer);
        break;
    case ContextBar::Buses:
        if (screens_.find(kDeviceMatrix) != nullptr)
        {
            if (current != kDeviceMatrix)
                open(kDeviceMatrix);
        }
        else if (! command({"devices.open", 0}))
            open(kDeviceFx);
        break;
    case ContextBar::Song:
        if (current != kArranger)
            open(kArranger);
        break;
    case ContextBar::XyFx:
        if (current != "xyfx")
            open("xyfx");
        break;
    case ContextBar::Utility:
        if (current != kUtility)
            open(kUtility);
        break;
    case ContextBar::TrackType:
        open(kTrackType);
        break;
    case ContextBar::PresetCard:
    case ContextBar::PresetPrev:
    case ContextBar::PresetNext:
        if (auto* src = presetOwner_ != nullptr ? presetOwner_->presetSource() : nullptr; src != nullptr)
        {
            if (item == ContextBar::PresetCard)
                openPresetBrowser(*this, src);
            else
                stepPreset(*this, *src, item == ContextBar::PresetNext ? 1 : -1);
        }
        break;
    case ContextBar::Bypass: // UI-221: a mode toggle, not a parameter
        state_.bypassMode = ! state_.bypassMode;
        log("INPUT bypass mode %s", state_.bypassMode ? "on" : "off");
        break;
    default:
        break;
    }
}

void Shell::handleTouch(const hal::ControlEvent& e, UiContext& ctx)
{
    float x = touch::x(e), y = touch::y(e);
    if (! std::isfinite(x) || ! std::isfinite(y))
        return; // NaN/Inf touch coordinates are rejected (no layout or strip arithmetic on them)
    x = std::clamp(x, 0.0f, 1280.0f); // lint-ok: the canvas size
    y = std::clamp(y, 0.0f, 768.0f);  // lint-ok: the canvas size
    if (e.value == touch::kDrag)
    {
        ++touchDrags_;
        if (dragColumn_ >= 0) // vertical drag on a column = turning, 8 lpx per detent (UI-123)
        {
            const float pixels = (dragY_ - y) / touch::kToCanvas; // logical px; ±1e-3 absorbs the ×1.6 rounding
            const int detents = static_cast<int>(pixels / 8 + (pixels > 0 ? 1e-3f : -1e-3f));
            if (detents != 0)
            {
                updateStripModel(nowMs_);
                turnEncoder(dragColumn_, detents, nowMs_);
                dragY_ -= static_cast<float>(detents) * 8 * touch::kToCanvas;
            }
            return;
        }
        if (touchOwner_ == TouchOwner::Body && body_) // the body that took the down follows the finger (UI-209)
            body_->handle(e, ctx);
        return;
    }
    if (e.value == touch::kUp)
    {
        static constexpr const char* owners[] = {"none", "frame", "strip", "body"};
        if (touchDrags_ > 0)
            log("INPUT touch up %.0f,%.0f (%s, %d drags%s)", static_cast<double>(x), static_cast<double>(y),
                owners[static_cast<int>(touchOwner_)], touchDrags_, dragColumn_ >= 0 ? ", column" : "");
        touchDrags_ = 0;
        dragColumn_ = -1;
        touchOwner_ = TouchOwner::None;
        if (body_)
            body_->handle(e, ctx);
        return;
    }
    if (e.value != touch::kDown)
        return;
    touchOwner_ = TouchOwner::Frame;
    touchY_ = y;
    touchDrags_ = 0;
    dragColumn_ = -1;
    if (y < L::statusH && cautionCount_ > 0 && x >= L::notifyX0 && x < L::notifyX1)
    {
        showCautions();
        return;
    }
    if (! stripCollapsed() && y >= L::stripY)
    {
        touchOwner_ = TouchOwner::Strip;
        dragColumn_ = strip_.columnAt(x, y);
        dragY_ = y;
        return;
    }
    if (nav_.current().modal)
    {
        const RectF mr = activeModalRect();
        if (! contains(mr, x, y))
        {
            back();
            return; // tap outside floating modal closes safely via back() (no click-through to dimmed chrome)
        }
        if (y < mr.y + L::modalTitleH)
        {
            if (x >= mr.x + mr.w - 28 - L::rowH / 2 && x < mr.x + mr.w)
                back();
            return; // absorb title-bar taps inside modal so ContextBar behind L::modalPanel is never hit
        }
    }
    else if (y >= L::contextY && y < L::bodyY)
    {
        contextAction(contextBar_.hit(x, y));
        return;
    }
    for (int i = 0; i < static_cast<int>(rail_.size()); ++i)
        if (railFocusable(i) && contains(railRect(i), x, y))
        {
            activateRail(i, x, y); // buttons, toggles and selectors act on the first tap (UID-155)
            return;
        }
    if (body_ && (y >= L::bodyY || nav_.current().modal))
    {
        if (focus_.focused >= 0 && ! rail_.empty())
            focus_.focused = -1;
        touchOwner_ = TouchOwner::Body;
        body_->handle(e, ctx);
    }
}

void Shell::dragColumn(int column0)
{
    if (column0 < 0 || column0 >= base::kKnobs || touchOwner_ != TouchOwner::Body)
        return;
    dragColumn_ = column0; // the rest of this touch turns the column (UID-163)
    dragY_ = touchY_;
}

bool Shell::jumpKey(Control c)
{
    std::string_view target = jumpTarget(c, state_.shift);
    if (c == Control::ExtBrowse)
    {
        // BROWSE of the selected track (UI-403); a track that has no BROWSE (THRU, MIDI) opens its TRACK MENU.
        const bool sample = values_ == nullptr || values_->spec("track.type") == nullptr ||
                            std::lround(values_->get("track.type", state_.trackScope())) == 0;
        target = sample ? std::string_view("track.browse") : std::string_view("track.menu");
    }
    if (target.empty())
        return false;
    const auto name = hal::nameOf(c);
    log("INPUT key %s%.*s -> %.*s", state_.shift ? "shift+" : "", static_cast<int>(name.size()), name.data(),
        static_cast<int>(target.size()), target.data());
    if (nav_.current().id != target)
        open(target);
    else
        dismissAll(); // the screen is already shown: the key still closes its popups (as HOME does)
    return true;
}

bool Shell::toggleRailFocus()
{
    // SHIFT + sel.push moves the one focus (UID-150) between a screen's body and its rail.
    if (! body_)
        return false;
    int first = -1;
    for (int i = 0; i < static_cast<int>(rail_.size()) && first < 0; ++i)
        first = railFocusable(i) ? i : -1;
    if (first < 0)
        return false;
    focus_.focused = focus_.focused >= 0 ? -1 : first;
    log("INPUT rail focus %s", focus_.focused >= 0 ? "on" : "off");
    return true;
}

void Shell::dispatch(const hal::ControlEvent& e, double nowMs)
{
    nowMs_ = std::max(nowMs_, nowMs);
    if (nav_.changes() != seenChanges_)
        enterScreen(nowMs_);
    if (! nav_.hasCurrent())
        return;
    changedSinceFrame_ = true;
    interruptAnimations();
    eraseClosedPopups();
    auto ctx = context(theme::palette(), nowMs_);

    if (e.control == Control::Shift && (e.kind == Kind::Press || e.kind == Kind::Release))
    {
        state_.shift = e.kind == Kind::Press;
        return;
    }
    // Control::Power never reaches a body: the app owns the standby (Bootstrap) when the platform offers it;
    // elsewhere nothing binds the key, so Press and Release are consumed here in all cases.
    if (e.control == Control::Power && (e.kind == Kind::Press || e.kind == Kind::Release))
        return;
    if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
    {
        const int n = hal::indexOf(e.control);
        const auto bit = static_cast<std::uint16_t>(std::uint16_t {1} << (n - 1));
        if (e.kind == Kind::Press)
        {
            state_.stepHeldMask = static_cast<std::uint16_t>(state_.stepHeldMask | bit);
            state_.stepHeld = n;
        }
        else if ((state_.stepHeldMask & bit) != 0 || state_.stepHeld == n)
        {
            state_.stepHeldMask = static_cast<std::uint16_t>(state_.stepHeldMask & ~bit);
            if (state_.stepHeldMask == 0)
                state_.stepHeld = 0; // releasing the last step returns to normal at once (UID-166)
            else if (state_.stepHeld == n)
                state_.stepHeld = std::countr_zero(state_.stepHeldMask) + 1;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    }
    if (e.control == Control::Home && e.kind == Kind::Press)
    {
        if (state_.shift)
        {
            open(kUtility); // SHIFT + HOME = UTILITY (UI-120)
            return;
        }
        log("INPUT home");
        home();
        return;
    }
    if (e.kind == Kind::Press && jumpKey(e.control))
        return;
    if (e.kind == Kind::Press && e.control == Control::ExtTap && state_.shift)
    {
        if (! popupOpen())
        {
            log("INPUT key shift+ext.tap -> %.*s", static_cast<int>(kBpmQuantize.size()), kBpmQuantize.data());
            open(kBpmQuantize);
        }
        return; // SHIFT + TAP never taps
    }
    if (popupHandle(e, ctx))
        return;

    switch (e.kind)
    {
    case Kind::Press:
        if (hal::isPad(e.control))
        {
            const int n = hal::indexOf(e.control);
            state_.tracks[static_cast<std::size_t>((n - 1) & (base::kTracks - 1))].lastHitMs = nowMs_;
            log("INPUT pad%d down velocity=%d", n, e.value);
            if (! (body_ && body_->handle(e, ctx)))
                selectTrack(n); // default pad mode: pads play and select (home.md)
            return;
        }
        if (e.control == Control::Back && state_.shift && cautionCount_ > 0)
        {
            showCautions(); // SHIFT + BACK opens the CAUTIONS list (popups-and-feedback.md)
            return;
        }
        if (e.control == Control::Back)
        {
            log("INPUT back");
            back();
            return;
        }
        if (e.control == Control::SelectorPush)
        {
            const bool bodyShiftPush = focus_.focused < 0 && railOwner_ != nullptr && railOwner_->ownsShiftPush();
            if (state_.shift && ! bodyShiftPush && toggleRailFocus())
                return;
            if (focus_.focused >= 0 && focus_.focused < static_cast<int>(rail_.size()))
                activateRail(focus_.focused);
            else if (body_)
                body_->handle(e, ctx);
            return;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    case Kind::Turn:
        if (hal::isKnob(e.control))
        {
            updateStripModel(nowMs_);
            turnEncoder(hal::indexOf(e.control) - 1, e.value, nowMs_);
            return;
        }
        if (e.control == Control::Selector)
        {
            // The rotary moves the screen's one focus (UID-150): within the rail while it holds the focus, else the
            // body; a body that does not use the rotary hands it to the rail.
            if (focus_.focused >= 0 || ! (body_ && body_->handle(e, ctx)))
                moveRailFocus(e.value);
            return;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    case Kind::Touch:
        if (touch::isTouch(e))
            handleTouch(e, ctx);
        return;
    default:
        if (body_)
            body_->handle(e, ctx);
        return;
    }
}

bool Shell::popupHandle(const hal::ControlEvent& e, UiContext& ctx)
{
    // The top popup first (UID-913: what it does not consume still reaches the screen).
    if (toast_ && touch::isTouch(e) && toast_->handle(e, ctx))
        return true;
    auto* top = topPopup();
    if (top == nullptr)
        return false;
    const bool encoder = hal::isKnob(e.control) && e.kind == Kind::Turn;
    if (encoder && ! top->bindings().empty())
    {
        if (top->swallowsEncoders() && top->handle(e, ctx))
            return true;
        resolveStrip();
        updateStripModel(nowMs_);
        const int colIdx = hal::indexOf(e.control) - 1;
        // PR-D2 D-13 & Threat Model §1.2: when a Modal owns KnobStrip, only bound columns respond; unbound encoders are
        // swallowed rather than silently mutating hidden background screen parameters.
        if (colIdx >= 0 && colIdx < base::kKnobs && bound_[static_cast<std::size_t>(colIdx)] != nullptr)
            turnEncoder(colIdx, e.value, nowMs_);
        return true;
    }
    // Allow direct touch drag on the KnobStrip while a bound Modal owns it (without leaking touch to background body).
    if (touch::isTouch(e) && popupStrip_ && ! top->coversStrip() && ! stripCollapsed())
    {
        if (e.value == touch::kDown && touch::y(e) >= L::stripY)
        {
            touchOwner_ = TouchOwner::Strip;
            dragColumn_ = strip_.columnAt(touch::x(e), touch::y(e));
            dragY_ = touch::y(e);
            touchDrags_ = 0;
            return true;
        }
        if (dragColumn_ >= 0 && (e.value == touch::kDrag || e.value == touch::kUp))
        {
            handleTouch(e, ctx);
            return true;
        }
    }
    if (encoder || hal::isPad(e.control) || e.control == Control::Play || e.control == Control::Stop ||
        e.control == Control::Rec)
        return false; // UID-913: performance controls and parameterless-modal encoders reach live performance engine
    if (e.control == Control::Back && e.kind == Kind::Press)
        log("INPUT back (popup)");
    else if (e.control == Control::SelectorPush && e.kind == Kind::Press)
        log("INPUT sel.push%s (popup)", state_.shift ? " shift" : "");
    else if (e.control == Control::Selector && e.kind == Kind::Turn)
        log("INPUT sel %+d (popup)", e.value);
    top->handle(e, ctx);
    eraseClosedPopups();
    return true; // a modal popup takes every non-performance event
}

bool Shell::typeText(std::string_view utf8)
{
    if (auto* top = topPopup())
        return top->text(utf8);
    return false;
}

bool Shell::textKey(TextKey k)
{
    if (auto* top = topPopup())
    {
        const bool used = top->textKey(k);
        eraseClosedPopups();
        return used;
    }
    return false;
}

// --- popups ----------------------------------------------------------------------------------------------------------
int Shell::popupDepth() const noexcept
{
    int n = 0;
    for (const auto& p : stack_)
        n += p->closed ? 0 : 1;
    return n;
}

PopupWidget* Shell::topPopup() noexcept
{
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (! (*it)->closed)
            return it->get();
    return nullptr;
}

bool Shell::popupOpen() const
{
    return popupDepth() > 0;
}

void Shell::dismissTop()
{
    if (auto* top = topPopup())
        top->cancel();
    eraseClosedPopups();
}

void Shell::dismissAll()
{
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (! (*it)->closed && ! (*it)->blocksHome())
            (*it)->cancel();
    for (auto& p : stack_)
        if (! p->blocksHome())
            p->closed = true; // HOME closes without applying (UI-005)
    eraseClosedPopups();
}

void Shell::eraseClosedPopups()
{
    const auto before = stack_.size();
    // Closed popups fade out (motion.base, popups-and-feedback.md "open/close in base"); input ends the fade.
    for (auto& p : stack_)
        if (p->closed && p->modal() && p->visibleAt(nowMs_) && ! state_.reduceMotion && closing_.size() < 4)
        {
            p->closedMs = nowMs_;
            closing_.push_back(std::move(p));
        }
    stack_.erase(std::remove_if(stack_.begin(), stack_.end(), [](const auto& p) { return p == nullptr || p->closed; }),
                 stack_.end());
    if (stack_.size() != before)
    {
        resolveStrip();
        changedSinceFrame_ = true;
    }
    if (toast_ && toast_->closed)
        toast_.reset();
    if (! sceneBpmPopupOpen())
        sceneBpmPopup_ = nullptr;
}

bool Shell::sceneBpmPopupOpen() const noexcept
{
    if (sceneBpmPopup_ == nullptr)
        return false;
    for (const auto& p : stack_)
        if (p.get() == sceneBpmPopup_ && ! p->closed)
            return true;
    return false;
}

void Shell::syncSceneBpmPrompt()
{
    const auto current = state_.sceneBpmPrompt;
    const bool openNow = sceneBpmPopupOpen();
    if (! openNow)
        sceneBpmPopup_ = nullptr;
    if (! current.pending)
    {
        if (openNow)
        {
            for (auto& p : stack_)
                if (p.get() == sceneBpmPopup_)
                    p->closed = true;
            sceneBpmPopup_ = nullptr;
            eraseClosedPopups();
        }
        drawnSceneBpmPrompt_ = current;
        return;
    }
    const bool changed = ! sameSceneBpmPrompt(current, drawnSceneBpmPrompt_);
    drawnSceneBpmPrompt_ = current;
    if (openNow || ! changed)
        return;
    if (present("scene.bpmPrompt"))
        return;
    // Fallback when Shell runs without a populated PopupRegistry (e.g. minimal unit harness).
    MessageRequest r;
    r.icon = glyph::Kind::Info;
    r.title = "SCENE BPM";
    if (current.scene >= 0 && current.scene < base::kScenes && current.bpm > 0.0f)
    {
        char line[96];
        std::snprintf(line, sizeof line, "Apply SCENE %02d BPM (%.1f)?", static_cast<int>(current.scene) + 1,
                      static_cast<double>(current.bpm));
        r.lines = {line, "IGNORE switches scene and keeps the current BPM."};
    }
    else
    {
        r.lines = {"Apply the target scene's BPM?", "IGNORE switches scene and keeps the current BPM."};
    }
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"IGNORE", ButtonStyle::Plain}, {"APPLY", ButtonStyle::Primary}};
    r.defaultButton = 2;
    r.cancelButton = 0;
    r.onResult = [this](int button)
    {
        const char* cmd = button == 2 ? "scene.bpmPrompt.apply"
                                      : (button == 1 ? "scene.bpmPrompt.ignore" : "scene.bpmPrompt.cancel");
        if (! command({cmd}))
            state_.sceneBpmPrompt = {};
    };
    showMessage(std::move(r));
    sceneBpmPopup_ = topPopup();
}

PopupWidget* Shell::pushPopup(std::unique_ptr<PopupWidget> p)
{
    if (p == nullptr)
        return nullptr;
    if (popupDepth() >= kMaxPopupDepth && p->kind() != PopupSpec::Kind::Message)
    {
        log("POPUP refused: nesting depth %d", kMaxPopupDepth);
        return nullptr;
    }
    p->openedMs = nowMs_;
    p->state = &state_;
    p->host = this;
    auto* raw = p.get();
    stack_.push_back(std::move(p));
    resolveStrip();
    changedSinceFrame_ = true;
    return raw;
}

PopupWidget* Shell::showPopup(std::unique_ptr<PopupWidget> p)
{
    return pushPopup(std::move(p));
}

void Shell::showList(ListRequest r)
{
    pushPopup(std::make_unique<ListPopup>(std::move(r)));
}
void Shell::showSetting(SettingRequest r)
{
    pushPopup(std::make_unique<SettingPopup>(std::move(r)));
}
void Shell::showGrid(GridRequest r)
{
    pushPopup(std::make_unique<GridPopup>(std::move(r)));
}
void Shell::showMessage(MessageRequest r)
{
    pushPopup(std::make_unique<Message>(std::move(r), measure_));
}
void Shell::showDialog(DialogRequest r)
{
    pushPopup(std::make_unique<Dialog>(std::move(r)));
}

Progress* Shell::showProgress(ProgressRequest r)
{
    return static_cast<Progress*>(pushPopup(std::make_unique<Progress>(std::move(r))));
}

Toast* Shell::showToast(ToastRequest r)
{
    log("TOAST %s", r.text.c_str());                // one trace line per toast (the live set's evidence of a result)
    toast_ = std::make_unique<Toast>(std::move(r)); // a new toast replaces the current one
    toast_->openedMs = nowMs_;
    toast_->state = &state_;
    changedSinceFrame_ = true;
    return toast_.get();
}

void Shell::setCaution(std::string_view id, std::string_view text)
{
    clearCaution(id);
    if (cautionCount_ == cautions_.size())
    {
        std::move(cautions_.begin() + 1, cautions_.end(), cautions_.begin());
        --cautionCount_;
    }
    cautions_[cautionCount_++] = {id, text};
    changedSinceFrame_ = true;
}

void Shell::clearCaution(std::string_view id)
{
    for (std::size_t i = 0; i < cautionCount_; ++i)
        if (cautions_[i].id == id)
        {
            std::move(cautions_.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                      cautions_.begin() + static_cast<std::ptrdiff_t>(cautionCount_),
                      cautions_.begin() + static_cast<std::ptrdiff_t>(i));
            --cautionCount_;
            changedSinceFrame_ = true;
            return;
        }
}

void Shell::showCautions()
{
    // CAUTIONS list: one row per cause, newest focused (UID-909); the actions per cause belong to the owners.
    ListRequest r;
    r.title = "CAUTIONS";
    for (std::size_t i = 0; i < cautionCount_; ++i)
        r.items.push_back({cautions_[i].text, {}, {}, static_cast<int>(i)});
    r.current = static_cast<int>(cautionCount_) - 1;
    showList(std::move(r));
}

void Shell::showOptionList(std::string_view key)
{
    if (! present(key))
        presentEnum(key, state_.trackScope());
}

void Shell::presentEnum(std::string_view key, std::uint16_t scope)
{
    const auto* p = values_ != nullptr ? values_->spec(key) : nullptr;
    if (p == nullptr || p->kind != ColumnSpec::Kind::Enum)
        return;
    // The labels are the column's display text; the strings live in the choose callback (the popup's lifetime).
    auto labels = std::make_shared<std::vector<std::string>>();
    char buf[48];
    const int count = static_cast<int>(std::lround(p->maxValue - p->minValue)) + 1;
    for (int k = 0; k < count; ++k)
    {
        const int n = std::clamp(p->formatValue(p->minValue + static_cast<float>(k), buf, sizeof buf), 0,
                                 static_cast<int>(sizeof buf) - 1);
        labels->emplace_back(buf, static_cast<std::size_t>(n));
    }
    ListRequest req;
    req.title = p->label;
    for (int k = 0; k < count; ++k)
        req.items.push_back({(*labels)[static_cast<std::size_t>(k)], {}, {}, k});
    req.current = static_cast<int>(std::lround(values_->get(key, scope) - p->minValue));
    req.onChoose = [this, p, key, scope, labels](int, const ListItem& it)
    { values_->set(key, scope, p->minValue + static_cast<float>(it.value)); };
    showList(std::move(req));
}

bool Shell::present(std::string_view id)
{
    const auto* spec = popups_ != nullptr ? popups_->find(id) : nullptr;
    if (spec == nullptr)
        return false;
    log("POPUP %.*s", static_cast<int>(id.size()), id.data());
    const bool ok = presentSpec(*spec);
    if (ok && id == "scene.bpmPrompt")
        sceneBpmPopup_ = topPopup();
    return ok;
}

bool Shell::presentSpec(const PopupSpec& spec)
{
    // A feature's own popup widget for this id (SELECT FX's populated grid, the AS-1 lists).
    if (spec.create != nullptr)
        if (auto popup = spec.create(spec, *this))
            return pushPopup(std::move(popup)) != nullptr;
    const auto bindsKey = spec.list != nullptr ? spec.list->binds : std::string_view{};
    const auto* bound = ! bindsKey.empty() && values_ != nullptr ? values_->spec(bindsKey) : nullptr;
    const auto scope = state_.trackScope();
    std::vector<ListItem> items;
    if (spec.list != nullptr && spec.list->source != nullptr)
        spec.list->source(spec.list->argument, items);
    switch (spec.kind)
    {
    case PopupSpec::Kind::List:
    {
        ListRequest r;
        r.title = spec.title;
        r.items = std::move(items);
        r.grouped = spec.list != nullptr && spec.list->grouped;
        if (bound != nullptr)
        {
            const int v = static_cast<int>(std::lround(values_->get(bindsKey, scope)));
            for (std::size_t i = 0; i < r.items.size(); ++i)
                if (r.items[i].value == v)
                    r.current = static_cast<int>(i);
            r.onChoose = [this, bindsKey, scope](int, const ListItem& it)
            { values_->set(bindsKey, scope, static_cast<float>(it.value)); };
        }
        showList(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Grid:
    {
        GridRequest r;
        r.title = spec.title;
        for (const auto& it : items)
            r.items.push_back({it.label, it.icon, it.enabled});
        if (bound != nullptr)
        {
            const int v = static_cast<int>(std::lround(values_->get(bindsKey, scope)));
            for (std::size_t i = 0; i < items.size(); ++i)
                if (items[i].value == v)
                    r.current = static_cast<int>(i);
            r.onChoose = [this, bindsKey, scope, items](int i)
            {
                if (i >= 0 && i < static_cast<int>(items.size()))
                    values_->set(bindsKey, scope, static_cast<float>(items[static_cast<std::size_t>(i)].value));
            };
        }
        showGrid(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Setting:
    {
        SettingRequest r; // a setting popup without its own factory has no rows (the features build theirs)
        r.title = spec.title;
        showSetting(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Modal:
    {
        std::unique_ptr<Widget> body;
        if (const auto make = spec.bodyComponent.empty() ? nullptr : bodies_.find(spec.bodyComponent))
            body = make(nav_.current(), BodyArgs{L::modalPanel, spec.id, this});
        pushPopup(std::make_unique<Modal>(spec.title, std::move(body), spec.bindings));
        return true;
    }
    case PopupSpec::Kind::Dialog:
    {
        DialogRequest r;
        r.title.assign(spec.title);
        showDialog(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Message:
    {
        MessageRequest r;
        r.title.assign(spec.title);
        showMessage(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Toast:
    {
        ToastRequest r;
        r.text.assign(spec.title);
        showToast(std::move(r));
        return true;
    }
    }
    return false;
}
} // namespace gui
