#include "app/SurfaceHost.h"
#include "app/UiSync.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "base/Log.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Shell.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "params/Params.h"

#include <cmath>
#include <string>
#include <string_view>

namespace app
{
namespace
{
using surface::Destination;

// The capture masks (plan §12.2): which controls a screen's body takes for itself.
struct ScreenCapture
{
    std::string_view screen;
    std::uint32_t mask;
};
constexpr ScreenCapture kCaptures[] = {
    {"sampling.edit", surface::kCapturePads | surface::kCaptureRec}, // pads audition / mark, REC records
    {"sampling.live", surface::kCaptureRec},
    {"track.sequence", surface::kCaptureSteps | surface::kCaptureBars}, // its step editor and BAR selection
};

constexpr double kSettingsEveryMs = 250.0;
constexpr double kLampFrameMs = 1000.0 / 60.0; // lamp frames limited to 60 Hz (the panel link's budget)
} // namespace

// The surface's view of the GUI shell.
class SurfaceHost::Port final : public surface::ShellPort
{
public:
    Port(gui::Shell& shell, const domain::Performer& perf, hal::Platform* platform,
         const std::function<void()>& exitToBootmenu)
        : shell_(shell), perf_(perf), platform_(platform), exitToBootmenu_(exitToBootmenu)
    {
    }

    void forward(const hal::ControlEvent& e, double nowMs) override { shell_.dispatch(e, nowMs); }
    int selectedTrack() const override { return (shell_.state().selectedTrack - 1) & (base::kTracks - 1); }
    void selectTrack(int track0) override { shell_.selectTrack((track0 & (base::kTracks - 1)) + 1); }
    int shownBar() const override { return shell_.state().shownBar; }
    void showBar(int bar0) override { shell_.state().shownBar = std::clamp(bar0, 0, surface::StepKeys::kBars - 1); }
    int stepEntry() const override { return shell_.state().stepEntry; }
    void trackHit(int track0, double nowMs) override
    {
        shell_.state().tracks[static_cast<std::size_t>(track0 & (base::kTracks - 1))].lastHitMs = nowMs;
    }
    bool showing(Destination d) const override
    {
        const auto id = shell_.current().id;
        if (d == Destination::SetScale)
            return id == "track.playback.setScale" || id == "track.setScaleMidi";
        return id == target(d);
    }
    void open(Destination d) override
    {
        // The breadcrumb's parent first, so BACK returns there (UI-403).
        const std::string_view parent = d == Destination::SceneManager ? std::string_view{}
                                        : d == Destination::LiveSampling || (d == Destination::SetScale && noteTrack())
                                            ? std::string_view("track.menu")
                                            : std::string_view("track.playback");
        if (! parent.empty() && shell_.current().id != parent)
            shell_.open(parent);
        shell_.open(target(d));
    }
    void back() override { shell_.back(); }
    std::uint32_t captures() const override
    {
        const auto id = shell_.current().id;
        for (const auto& c : kCaptures)
            if (c.screen == id)
                return c.mask;
        return surface::kCaptureNone;
    }
    long long knobSteps(int knob0) const override
    {
        if (knob0 < 0 || knob0 >= base::kKnobs)
            return 0;
        const auto* spec = shell_.strip().model().columns[static_cast<std::size_t>(knob0)].spec;
        if (spec == nullptr || ! (spec->coarseStep > 0) || spec->kind == gui::ColumnSpec::Kind::Enum ||
            spec->kind == gui::ColumnSpec::Kind::Bool)
            return 0;
        return std::llround(static_cast<double>(spec->maxValue - spec->minValue) /
                            static_cast<double>(spec->coarseStep));
    }
    bool knobLockable(int knob0) const override { return shell_.knobLockable(knob0); }
    void safeEject() override
    {
        if (platform_ == nullptr || ! platform_->caps().safeEject)
            return;
        auto& storage = platform_->storage();
        storage.syncAll();
        int removable = 0;
        int ejected = 0;
        bool kept = false;
        std::string lastError;
        for (const auto& v : storage.volumes())
            if (v.removable && v.system)
                kept = true; // the boot stick: the menu, its log and our data live there
            else if (v.removable)
            {
                ++removable;
                if (auto r = storage.eject(v.id); r)
                    ++ejected;
                else
                {
                    lastError = r.error().message;
                    APP_LOG_WARN("surface", "eject %s: %s", v.id.c_str(), lastError.c_str());
                }
            }
        if (ejected > 0)
            shell_.showToast(kept ? "USB STOP: the media can be removed, the boot stick stays"
                                  : "USB STOP: the media can be removed");
        else if (removable > 0 && ! lastError.empty())
            shell_.showToast("USB STOP: " + lastError);
        else
            shell_.showToast(kept ? "USB STOP: the boot stick stays mounted" : "USB STOP: nothing to remove");
    }
    void exitToBootmenu() override
    {
        if (exitToBootmenu_)
        {
            exitToBootmenu_();
            shell_.showToast("Returning to boot menu...");
        }
        else
            shell_.showToast("Boot menu not active");
    }

    int focusedScene() const override { return shell_.state().focusedScene; }
    void focusScene(int scene0) override
    {
        // PR-B single focus path: FrameArea owns focusedScene; route through scene.focus, never assign directly.
        if (scene0 < 0)
            shell_.command({"scene.focus", -1});
        else
        {
            const int s = scene0 & (base::kScenes - 1);
            shell_.command({"scene.focus", s});
        }
    }
    bool inSceneView() const override { return shell_.current().id == "home"; }
    bool inTrackView() const override
    {
        const auto id = shell_.current().id;
        return id == "track.menu" || id.starts_with("track.");
    }
    bool inMixer() const override { return shell_.current().id == "mixer"; }
    bool inGlobalMixerLayer() const override { return inMixer() && shell_.state().mixerLayer == 0; }
    bool inDeviceMatrixRackLayer() const override
    {
        if (shell_.current().id != "device.matrix")
            return false;
        const int tab = shell_.state().deviceMatrixTab;
        return tab == 1 || tab == 3;
    }
    void openSceneView() override { shell_.home(); }
    void openSceneInMixerOrSceneView(int scene0) override
    {
        focusScene(scene0);
        if (! inMixer())
            shell_.home();
    }
    void openTrackView(int scene0, int track0) override
    {
        focusScene(scene0);
        selectTrack(track0);
        shell_.open("track.menu");
    }
    void openSequenceForScene(int scene0) override
    {
        focusScene(scene0);
        shell_.open("track.sequence");
    }
    void openPatternEditorForTrack(int scene0, int track0) override
    {
        focusScene(scene0);
        selectTrack(track0);
        shell_.open("track.sequence");
    }
    void openTrackPattern(int scene0, int track0, int pattern0) override
    {
        focusScene(scene0);
        selectTrack(track0);
        const int p1 = (pattern0 & (base::kPatterns - 1)) + 1;
        shell_.state().tracks[static_cast<std::size_t>(track0 & (base::kTracks - 1))].activePattern = p1;
        shell_.open("track.sequence");
    }
    void toggleContextualPatternEditor() override
    {
        if (shell_.current().id == "track.sequence")
            shell_.back();
        else
            shell_.open("track.sequence");
    }
    int patternScope() const override { return shell_.state().patternScope; }
    void cyclePatternScope() override
    {
        if (! shell_.command({"pattern.cycleScope", 0}))
            shell_.state().patternScope = (shell_.state().patternScope + 1) % 3;
    }
    void openMixerOrToggleLayer() override
    {
        if (const auto* top = shell_.topPopup(); top != nullptr && top->blocksHome())
            return;
        if (inMixer())
        {
            if (shell_.popupDepth() > 0)
            {
                while (shell_.popupDepth() > 0)
                    shell_.back();
                return;
            }
            const int next = shell_.state().mixerLayer == 0 ? 1 : 0;
            // PR-SSOT-LOOP-1: FrameArea's mixer.toggleLayer owns mixerLayer (as scene.focus owns focusedScene);
            // the direct write stays only as the fallback when no handler is wired.
            if (! shell_.command({"mixer.toggleLayer", next}))
                shell_.state().mixerLayer = next;
            return;
        }
        shell_.open("mixer");
    }
    void openUtility() override
    {
        if (shell_.current().id != params::routeName(params::RouteId::Utility))
            shell_.open(params::RouteId::Utility);
    }
    void showToast(std::string_view text) override { shell_.showToast(text); }

private:
    // PR-B: inspect the edit scene (focused rack when >= 0, else the playing scene), not just the playing scene,
    // so SET SCALE picks the track's SCALE vs SET SCALE (MIDI) for what the UI shows while P != F.
    bool noteTrack() const noexcept
    {
        return perf_.track(surface::editScene(*this, perf_.currentScene()), selectedTrack()).noteTrack;
    }
    std::string_view target(Destination d) const noexcept
    {
        switch (d)
        {
        case Destination::SceneManager:
            return "home";
        case Destination::SetScale:
            return noteTrack() ? "track.setScaleMidi" : "track.playback.setScale";
        case Destination::SetSlice:
            return "track.playback.setSlice";
        case Destination::LiveSampling:
            return "sampling.live";
        }
        return {};
    }

    gui::Shell& shell_;
    const domain::Performer& perf_;
    hal::Platform* platform_;
    const std::function<void()>& exitToBootmenu_;
};

SurfaceHost::SurfaceHost(gui::Shell& shell, edit::CommandBus& bus, EngineHost* engine, SettingsValues* settings,
                         hal::Platform* platform)
    : shell_(shell), engine_(engine), settings_(settings), platform_(platform),
      perf_(bus, engine != nullptr ? &engine->bridge() : nullptr), recorder_(bus),
      port_(std::make_unique<Port>(shell, perf_, platform, exitToBootmenu)), router_(perf_, *port_)
{
    router_.log = [](const std::string& line) { APP_LOG_DEBUG("surface", "%s", line.c_str()); };
    // The ANALOG FILTER section: ACTIVE toggles afs.active, DRIVE and HP CUTOFF set their afs.* values (0–1023; LP
    // CUTOFF / RESONANCE act on the analog board only).
    router_.analogFilter = [this](const hal::ControlEvent& e)
    {
        auto& values = shell_.values();
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::AfsActive)
        {
            if (e.kind == Kind::Press && values.spec("afs.active") != nullptr)
                values.set("afs.active", 0, values.get("afs.active", 0) >= 0.5f ? 0.0f : 1.0f);
            return;
        }
        if (e.kind != Kind::Value)
            return;
        const std::string_view key = e.control == hal::Control::AfsDrive      ? "afs.drive"
                                     : e.control == hal::Control::AfsHpCutoff ? "afs.hpCutoff"
                                                                              : std::string_view{};
        if (! key.empty() && values.spec(key) != nullptr)
            values.set(key, 0, static_cast<float>(e.value));
    };
}

SurfaceHost::~SurfaceHost() = default;

void SurfaceHost::control(const hal::ControlEvent& e, double nowMs)
{
    // Control::Power never reaches the shell's body: with standby capability the app owns it (Bootstrap requests
    // the standby on Press; the Release must not leak to a body either). Without standby it is still consumed
    // here so bodies never see a key nothing binds.
    if (e.control == hal::Control::Power &&
        (e.kind == hal::ControlEvent::Kind::Press || e.kind == hal::ControlEvent::Kind::Release))
    {
        changed_ = true;
        return;
    }
    router_.handle(e, nowMs);
    changed_ = true;
}

void SurfaceHost::readSettings()
{
    if (settings_ == nullptr)
        return;
    const auto get = [this](std::string_view key) { return static_cast<int>(std::lround(settings_->get(key, 0))); };
    surface::SurfaceOptions o = router_.options();
    o.feel.velocityOn = get("pads.velocity") != 0;
    o.feel.curve = static_cast<domain::VelocityCurve>(
        std::clamp(get("pads.velocityCurve"), 0, static_cast<int>(domain::VelocityCurve::Fixed)));
    o.modeHoldMs = get("pads.modeSelectResponse") != 0 ? 1000.0 : 0.0; // OVER 1sec
    o.preCountBars = get("transport.preCount");
    o.stripApplyTo = std::clamp(get("ribbon.applyTo"), 0, 2);
    o.stripRepeatZones = std::clamp(get("ribbon.repeatZones"), 0, 2);
    o.stripRepeatPriority = std::clamp(get("ribbon.repeatPriority"), 0, 1);
    o.brightness = static_cast<surface::LampBrightness>(std::clamp(get("lamps.brightness"), 0, 3));
    o.mutedPadLevel = surface::mutedPadLevel(get("lamps.mutedBrightness")); // MUTE LED BRIGHTNESS
    router_.setOptions(o);
    // PR-SSOT-RACK (W7): sequenceFollow / developerMode / dark have ONE writer — GuiHost::frame() reads the settings
    // into UiState every frame (this host runs inside it); readSettings() keeps only the surface's own needs so it
    // never races UiState.
    if (engine_ != nullptr)
        engine_->triggers().setFeel(o.feel); // the fast path's pad curve
    if (auto* panel = platform_ != nullptr ? platform_->panel() : nullptr)
        panel->setFixedVelocity(! o.feel.velocityOn || o.feel.curve == domain::VelocityCurve::Fixed);
}

bool SurfaceHost::frame(double nowMs, const engine::UiFeed* feed)
{
    const std::uint64_t gen = perf_.bus().generation();
    if (gen != projectGeneration_)
    {
        projectGeneration_ = gen;
        perf_.resetStripState();
        perf_.clearArmedMutes();
        router_.pads().clearArmMuteMode();
    }
    if (nowMs - settingsReadMs_ >= kSettingsEveryMs)
    {
        settingsReadMs_ = nowMs;
        readSettings();
    }
    if (const bool direct = engine_ != nullptr && engine_->padsDirect(); direct != router_.directPads())
        router_.setDirectPads(direct);
    if (feed != nullptr)
    {
        perf_.observe(feed->playing, feed->scene, feed->pattern, feed->blocks, feed->transportSeq);
        perf_.observeQueued(feed->pendingScene, feed->pendingPattern);
        if (feed->muteLatchCommitSeq != lastMuteLatchCommitSeq_)
        {
            lastMuteLatchCommitSeq_ = feed->muteLatchCommitSeq;
            if (perf_.applyCommittedMuteLatch(feed->muteLatchCommittedRackMask, feed->muteLatchCommittedTrackMask))
                changed_ = true;
        }
    }
    if (engine_ != nullptr)
    {
        engine::EngineEvent ev;
        while (engine_->engine().events().pop(ev))
        {
            if (recorder_.onEvent(ev, perf_.currentScene(), perf_.currentPattern()))
                continue;
            if (ev.kind == engine::EngineEvent::Kind::MidiActivity)
            {
                if (ev.step == 0)
                {
                    shell_.state().midiInAtMs = nowMs;
                    changed_ = true;
                }
                else if (ev.step == 1)
                {
                    shell_.state().midiOutAtMs = nowMs;
                    changed_ = true;
                }
            }
            else if (ev.kind == engine::EngineEvent::Kind::MidiParam)
            {
                if (ev.value >= 0 && ev.value < params::kParamCount && std::isfinite(ev.amount) &&
                    ev.step < base::kScenes && ev.track < base::kTracks)
                {
                    const auto id = static_cast<params::ParamId>(ev.value);
                    const auto& spec = params::spec(id);
                    if (spec.scope == params::ParamScope::Track)
                    {
                        const auto scope = base::Scope::ofTrack(base::SceneIndex{ev.step}, base::TrackIndex{ev.track});
                        const double val = spec.clamp(static_cast<double>(ev.amount));
                        const auto cur = params::get(perf_.bus().project(), id, scope);
                        if (! cur || std::fabs(*cur - val) > 1e-6)
                        {
                            perf_.bus().execute(std::make_unique<edit::SetParam>(id, scope, val, edit::Coalesce::Yes));
                            changed_ = true;
                        }
                    }
                }
            }
            if (engineEvent)
                engineEvent(ev);
        }
    }
    recorder_.update(perf_.recArmed(), perf_.transport() != domain::TransportState::Stopped);
    perf_.setXyFxStripActive(shell_.current().id == "xyfx" || perf_.bus().project().xyFx.stripEnabled);
    router_.frame(nowMs);
    // The status row: REC armed, the pads' MUTE / SOLO badge, step-hold state, and hardware surface viewmodel.
    auto& st = shell_.state();
    st.recArmed = perf_.recArmed();
    const bool padsCaptured = (port_->captures() & surface::kCapturePads) != 0;
    st.padMuteView = padsCaptured                                     ? gui::UiState::PadMuteView::None
                     : router_.pads().muteHeld()                      ? gui::UiState::PadMuteView::Solo
                     : router_.pads().mode() == domain::PadMode::Mute ? gui::UiState::PadMuteView::Mute
                                                                      : gui::UiState::PadMuteView::None;
    st.armMuteMode = router_.pads().armMuteMode();
    st.armedRackMuteMask = perf_.armedRackMuteMask();
    st.armedTrackMuteMask = perf_.armedTrackMuteMasks();
    // Single writer for step-hold state: StepKeys owns it, mirrored here once per frame before router_.frame() and
    // shell_->frame() (Shell::dispatch also mirrors keys it receives directly, e.g. on kCaptureSteps screens or in
    // tests without a SurfaceHost; control() does not duplicate it).
    const std::uint16_t surfaceStepMask = router_.steps().heldMask();
    if ((port_->captures() & surface::kCaptureSteps) == 0 || surfaceStepMask != 0 || hadSurfaceStepHold_)
    {
        st.stepHeld = router_.steps().heldStep();
        st.stepHeldMask = surfaceStepMask;
        hadSurfaceStepHold_ = surfaceStepMask != 0;
    }
    viewmodel::HardwareSurfaceState nextHardwareState{};
    nextHardwareState.padMode = static_cast<std::uint8_t>(router_.pads().mode());
    const bool holdActive = router_.pads().modeHoldActive();
    nextHardwareState.heldPadMode = holdActive ? static_cast<std::uint8_t>(router_.pads().heldMode()) : std::uint8_t{0};
    nextHardwareState.modeHoldActive = holdActive ? std::uint8_t{1} : std::uint8_t{0};
    nextHardwareState.stripMode =
        static_cast<std::uint8_t>(std::clamp(perf_.stripMode(), 0, static_cast<int>(surface::StripMode::Scratch)));
    const int stripPos = perf_.stripPosition();
    nextHardwareState.stripTouched = (perf_.stripTouched() || stripPos >= 0) ? std::uint8_t{1} : std::uint8_t{0};
    nextHardwareState.padsCaptured = padsCaptured ? std::uint8_t{1} : std::uint8_t{0};
    nextHardwareState.globalRackPads = surface::isGlobalRackView(*port_) ? std::uint8_t{1} : std::uint8_t{0};
    nextHardwareState.pad_ = 0;
    nextHardwareState.stripPosition = static_cast<float>(stripPos);
    nextHardwareState.modeHoldProgress = router_.pads().modeHoldProgress(nowMs);
    if (nextHardwareState.padMode != hardwareState_.padMode ||
        nextHardwareState.heldPadMode != hardwareState_.heldPadMode ||
        nextHardwareState.modeHoldActive != hardwareState_.modeHoldActive ||
        nextHardwareState.stripMode != hardwareState_.stripMode ||
        nextHardwareState.stripTouched != hardwareState_.stripTouched ||
        nextHardwareState.padsCaptured != hardwareState_.padsCaptured ||
        nextHardwareState.globalRackPads != hardwareState_.globalRackPads ||
        nextHardwareState.stripPosition != hardwareState_.stripPosition ||
        nextHardwareState.modeHoldProgress != hardwareState_.modeHoldProgress)
    {
        hardwareState_ = nextHardwareState;
        changed_ = true;
    }
    paintLamps(nowMs, feed);
    const bool changed = changed_;
    changed_ = false;
    return changed;
}

void SurfaceHost::paintLamps(double nowMs, const engine::UiFeed* feed)
{
    auto* panel = platform_ != nullptr ? platform_->panel() : nullptr;
    if (panel == nullptr || ! panel->caps().lamps || nowMs - lampsMs_ < kLampFrameMs)
        return;
    lampsMs_ = nowMs;
    surface::LampFeed lf;
    if (feed != nullptr && feed->playing && feed->ppq >= 0.0)
    {
        // The step being heard of the current pattern (from its pass start, less the output latency): the step a
        // pad hit is recorded on.
        const long long length = std::max(1, perf_.patternLength(perf_.currentScene(), perf_.currentPattern()));
        const double stepPos = app::heardPatternStep(feed->heardPpq, feed->patternStartPpq, feed->ppq);
        const auto step = static_cast<long long>(std::floor(stepPos));
        lf.playing = true;
        lf.playStep = static_cast<int>((step % length + length) % length);
        const double effectivePpq = (feed->heardPpq > 0.0 || feed->patternStartPpq > 0.0) ? feed->heardPpq : feed->ppq;
        lf.beatPhase = effectivePpq - std::floor(effectivePpq);
        const double intoStep = stepPos - std::floor(stepPos); // 0…1
        lf.stepSinceMs = nowMs - intoStep * 15000.0 / std::max(1.0, static_cast<double>(feed->bpm));
    }
    if (feed != nullptr)
    {
        lf.afsOver = feed->afsOver >= engine::afs::kOverThreshold;
        lf.activeRacksMask = feed->activeRacksMask;
        lf.playingRacksMask = feed->playingRacksMask;
        lf.sceneTriggeredMask = feed->sceneTriggeredMask;
        lf.heardPpq = (feed->heardPpq > 0.0 || feed->patternStartPpq > 0.0) ? feed->heardPpq : feed->ppq;
        lf.focusedTrackOriginPpq = feed->focusedTrackOriginPpq;
    }
    lf.afsActive = feed != nullptr && feed->afsLooping;
    surface::LampFrame f;
    router_.lamps(f, lf, nowMs);
    surface::apply(f, nowMs, router_.options().brightness, *panel);
}
} // namespace app
