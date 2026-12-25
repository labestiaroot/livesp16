// The GUI shell (v1 ui/shell/Shell.h; plan §12.2): owns the frame regions (StatusRow, ContextBar, KnobStrip), the
// current screen's rail, body and meter, the navigation (Navigator), the knob-strip binding and the input dispatch.
// frame() builds one DrawList of the whole canvas; dispatch() takes control events in the hal vocabulary.
//
// The frame, in v1's order: canvas background; body (rail items, meter, body component; a screen push/pop slides and
// fades it over motion.slow); the static chrome (status row, context bar, knob strip); the popup stack (a scrim under
// each modal level, open / close fade + 8 lpx rise, UID-065/914); caution chips and the toast above the scrim.
//
// Popups (v1 Shell popup stack, popups-and-feedback.md): open(id) presents a registered PopupSpec (its own factory,
// else the generic popup of its kind); ScreenHost::showList … push request popups. The top popup takes every
// non-performance event (pads, transport and unbound encoders reach the screen, UID-913); a popup with bindings
// rebinds the knob strip (UID-125). Popups allocate when they open.
//
// Message thread only. No allocation per frame after warm-up (fixed text buffers, reserved lists).
#pragma once

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Navigator.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/KnobStrip.h"
#include "gui/widgets/RailItem.h"
#include "gui/widgets/StatusRow.h"
#include "viewmodel/FeedsView.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gui
{
class Toast;
class Progress;

struct ShellConfig
{
    const ScreenRegistry* screens = nullptr; // required
    const BodyRegistry* bodies = nullptr;    // required
    const PopupRegistry* popups = nullptr;   // the ids open() presents as popups (null: none)
    ParamSource* values = nullptr;           // required
    TextMeasure measure{};
    std::function<void(const std::string&)> log{};        // one line per navigation / input (emulator traces)
    std::function<bool(const UiCommand&)> commands{};     // the domain's command handler (UiCommand)
    std::function<const void*(std::string_view)> views{}; // ScreenHost::view (the viewmodel's structs)
};

class Shell final : public ScreenHost, private PopupPresenter
{
public:
    explicit Shell(ShellConfig);
    ~Shell() override;
    Shell(const Shell&) = delete;
    Shell& operator=(const Shell&) = delete;

    void frame(DrawList&, double nowMs);
    void dispatch(const hal::ControlEvent&, double nowMs);
    bool dirty(double nowMs) const;

    Navigator& navigator() noexcept { return nav_; }
    FocusState& focus() noexcept { return focus_; }
    const KnobStrip& strip() const noexcept { return strip_; }
    bool stripCollapsed() const noexcept;
    RectF bodyBounds() const noexcept;
    float effectiveStripY() const noexcept;
    const ThemeStyle& themeStyle() const noexcept { return themeStyle_; }
    void setThemeStyle(ThemeStyle style) noexcept { themeStyle_ = theme::sanitizeStyle(style); }
    bool knobLockable(int knob0) const;
    const ContextBar& contextBar() const noexcept { return contextBar_; }
    Widget* body() noexcept { return body_.get(); }
    EngineFeeds& feeds() noexcept { return feeds_; }
    int popupDepth() const noexcept; // modal popups open
    PopupWidget* topPopup() noexcept;
    int closingPopups() const noexcept { return static_cast<int>(closing_.size()); } // close fades still running
    // A physical keyboard (host preview): text goes to a text popup (UI-122); false when nothing consumed it.
    bool typeText(std::string_view utf8);
    bool textKey(TextKey);
    // UTILITY › DSP USAGE, asked once a second while the readout is shown: the audio device's average DSP load since
    // the previous call (1 = the callback took all the real time, -1 = no device or no period) and its xrun count.
    struct DspLoad
    {
        float load = -1;
        std::uint64_t xruns = 0;
    };
    void setDspLoadSource(std::function<DspLoad()> source) { dspLoad_ = std::move(source); }

    // ScreenHost
    using ScreenHost::open;
    bool open(std::string_view id) override;
    void back() override;
    void home() override;
    void selectTrack(int track1Based) override;
    void bindStrip(const StripSpec*) override;
    void showToast(std::string_view text) override;
    Toast* showToast(ToastRequest) override;
    void showList(ListRequest) override;
    void showOptionList(std::string_view key) override;
    void showSetting(SettingRequest) override;
    void showGrid(GridRequest) override;
    void showMessage(MessageRequest) override;
    void showDialog(DialogRequest) override;
    Progress* showProgress(ProgressRequest) override;
    PopupWidget* showPopup(std::unique_ptr<PopupWidget>) override;
    void setCaution(std::string_view id, std::string_view text) override;
    void clearCaution(std::string_view id) override;
    touch::PickupMode touchPickupMode() const override;
    void setTouchOverlay(const touch::TouchOverlayState&) override;
    void clearTouchOverlay() override;
    void dragColumn(int column0) override;
    bool command(const UiCommand& c) override { return commands_ && commands_(c); }
    const void* view(std::string_view name) const override { return views_ ? views_(name) : nullptr; }
    UiState& state() override { return state_; }
    const EngineFeeds& feeds() const override { return feeds_; }
    ParamSource& values() override { return *values_; }
    const ScreenSpec& current() const override { return nav_.current(); }

private:
    // PopupPresenter (Navigator::open of a popup id, BACK, HOME)
    bool present(std::string_view id) override;
    bool popupOpen() const override;
    void dismissTop() override;
    void dismissAll() override;
    bool popupKnown(std::string_view id) const { return popups_ != nullptr && popups_->find(id) != nullptr; }
    bool presentSpec(const PopupSpec&);
    void presentEnum(std::string_view key, std::uint16_t scope); // an Option rail item's enum as a ListPopup
    bool popupHandle(const hal::ControlEvent&, UiContext&);
    PopupWidget* pushPopup(std::unique_ptr<PopupWidget>);
    void eraseClosedPopups();
    void showCautions();
    void buildPopups(DrawList&, const tokens::Palette&, UiContext&, double nowMs);

    APP_PRINTF_FORMAT(2, 3) void log(const char* fmt, ...) const;
    void enterScreen(double nowMs);
    void resolveStrip();
    std::uint16_t activeStripScope() const noexcept;
    bool hasBoundColumns() const noexcept;
    RectF activeModalRect() const noexcept;
    void updateFrameModels(double nowMs);
    bool dspShown() const; // ui.showDsp is ON
    void updateStripModel(double nowMs);
    std::string_view muteModeSummary();
    void turnEncoder(int n0, int detents, double nowMs);
    bool resetEncoder(int n0, double nowMs);
    bool cycleColumnLockMode(int n0, double nowMs);
    void activateRail(int index, float x = -1, float y = -1);
    bool railFocusable(int index) const noexcept;
    RectF railRect(int index) const noexcept;
    void moveRailFocus(int detents);
    bool toggleRailFocus();
    bool jumpKey(hal::Control);
    void contextAction(ContextBar::Item);
    void handleTouch(const hal::ControlEvent&, UiContext&);
    void updateStripDragOverlay(float x, float y);
    void interruptAnimations() noexcept;
    UiContext context(const tokens::Palette&, double nowMs);

    const ScreenRegistry& screens_;
    const BodyRegistry& bodies_;
    const PopupRegistry* popups_;
    ParamSource* values_;
    TextMeasure measure_;
    std::function<void(const std::string&)> log_;
    std::function<bool(const UiCommand&)> commands_;
    std::function<const void*(std::string_view)> views_;
    Navigator nav_;
    UiState state_{};
    ThemeStyle themeStyle_ = theme::defaultStyle();
    EngineFeeds feeds_{};
    FocusState focus_{};

    StatusRow statusRow_{};
    ContextBar contextBar_{};
    KnobStrip strip_{};
    std::vector<RailItem> rail_;
    std::unique_ptr<Widget> body_, meter_;
    RailOwner* railOwner_ = nullptr;
    StripOwner* stripOwner_ = nullptr;
    LeaveGuard* leaveGuard_ = nullptr;
    PresetOwner* presetOwner_ = nullptr;
    SelectionKeeper* selectionKeeper_ = nullptr;
    PresetInfo presetInfo_{};                // the card's slot, read every frame
    std::string presetCaption_, presetName_; // what the card's views point at

    std::uint32_t seenChanges_ = 0;
    double nowMs_ = 0, screenSinceMs_ = -1e9, pressedAtMs_ = -1e9;
    int screenDirection_ = 0;
    DrawList slideList_{};
    bool changedSinceFrame_ = true;

    const StripSpec* stripOverride_ = nullptr;
    const void* boundSource_ = nullptr;
    bool stripRebound_ = false; // resolveStrip() bound another source since the strip model was last updated
    std::array<const ColumnSpec*, base::kKnobs> bound_{};
    std::array<std::string_view, base::kKnobs> boundKey_{};
    std::array<double, base::kKnobs> touchedMs_{};
    std::uint8_t groupMask_ = 0;
    FixedText<48> tab_{}, tabShown_{};
    FixedText<8> sceneText_{}, patternText_{};
    FixedText<40> muteModeText_{};
    std::uint64_t muteModeRev_ = 0; // values()->revision() of the cached MUTE MODE summary (0 = untracked)
    std::uint16_t muteModeScope_ = 0;
    UiState::PadMuteView muteModeView_ = UiState::PadMuteView::None;
    int muteModeSteps_ = -1;
    bool muteModeValid_ = false;
    std::function<DspLoad()> dspLoad_;
    bool dspShown_ = false; // the readout was on at the last frame (a new window starts when it turns on)
    double dspSampledMs_ = -1e18;
    DspLoad dsp_{};
    bool dspHigh_ = false;   // the last window's load was high, or the device had an xrun in it
    FixedText<8> dspText_{}; // "37%", the status row's readout
    FixedText<20> drawnCpu_{};
    bool drawnCpuHigh_ = false;
    std::array<std::array<char, 32>, layout::railDenseMax> railText_{};
    UiState::PadMuteView drawnPadMuteView_ = UiState::PadMuteView::None;
    bool drawnIdleSleep_{false};
    bool drawnHasSurfaceState_ = false;
    viewmodel::HardwareSurfaceState drawnSurfaceState_{};
    bool drawnHasFocusedMod_ = false;
    viewmodel::FocusedModSnapshot drawnFocusedMod_{};

    enum class TouchOwner : std::uint8_t
    {
        None,
        Frame,
        Strip,
        Body
    } touchOwner_ = TouchOwner::None;
    int dragColumn_ = -1, touchDrags_ = 0;
    float dragY_ = 0, dragStartY_ = 0, touchY_ = 0;
    float dragStartX_ = 0;
    bool stripDragged_ = false;
    touch::TouchOverlayState touchOverlay_{};

    std::vector<std::unique_ptr<PopupWidget>> stack_;   // bottom → top; the toast is kept apart
    std::vector<std::unique_ptr<PopupWidget>> closing_; // closed, still fading out (motion.base, UID-065)
    std::unique_ptr<Toast> toast_;
    bool popupStrip_ = false; // the strip is bound to a popup's bindings (not the screen's)
    struct Caution
    {
        std::string_view id, text;
    };
    std::array<Caution, 8> cautions_{};
    std::size_t cautionCount_ = 0;
    FixedText<8> moreText_{};
};
} // namespace gui
