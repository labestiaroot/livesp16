#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/Widget.h"
#include "gui/screens/utility/Categories.h"
#include "gui/screens/utility/UtilityView.h"
#include "params/Ids.h"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui::screens::utility
{
inline constexpr int kSyncProDjLink = -1; // syncPorts_ of the PRO DJ LINK option (midi.syncSource 2)
inline constexpr int kSyncAudioIn = -2;   // syncPorts_ of the AUDIO IN option (midi.syncSource 3, v2)

// PR-D2 D-16: Right live-settings pane inside 2-Pane Modal (kPaneRect {360, 136, 816, 552}, strict 4 lpx grid).
inline constexpr RectF kPaneHeader{kPaneRect.x, kPaneRect.y, kPaneRect.w, 44.0f};
inline constexpr RectF kPaneResetBtn{kPaneHeader.x + kPaneHeader.w - 108.0f, kPaneHeader.y + 4.0f, 96.0f, 36.0f};
inline constexpr float kX = kPaneRect.x;
inline constexpr float kW = kPaneRect.w - 12.0f;
inline constexpr float kListY = kPaneRect.y + 48.0f;
inline constexpr float kListBottom = kPaneRect.y + kPaneRect.h - 4.0f;
inline constexpr float kRowH = 44.0f;
inline constexpr float kHeaderH = 36.0f;
inline constexpr float kDividerX = 768.0f;
inline constexpr float kCellX = 772.0f;
inline constexpr float kValueX = 784.0f;
inline constexpr float kCellW = 384.0f;
inline constexpr RectF kScrollbarRect{kPaneRect.x + kPaneRect.w - 8.0f, kListY + 4.0f, 4.0f,
                                      kListBottom - kListY - 8.0f};
static_assert(layout::onGrid(kPaneHeader) && layout::onGrid(kPaneResetBtn) && layout::onGrid(kScrollbarRect));

inline constexpr int kInlineMax = 8; // UID-878: more values than this open a ListPopup
inline constexpr int kMaxPorts = 8;  // MIDI ports (DIN + USB on the unit; 8 is v1's)
inline constexpr int kUsbPort = 1;   // port 2 = USB (v1 core::midi::kUsbPort)
inline constexpr std::string_view kDash = "\xE2\x80\x94";

inline bool startsWith(std::string_view s, std::string_view p) noexcept
{
    return s.substr(0, p.size()) == p;
}

struct RowSpec
{
    enum class Kind : std::uint8_t
    {
        Value,
        Action,
        Info
    } kind;
    std::string_view label;
    std::string_view binds{}; // Value: the key ("id" or "id#scope", or a composite "settings.*")
    std::string_view opens{}; // Action: a screen id, or "action:<name>"
    std::string_view info{};  // Action / Info: the value source, or "needs:<condition>"
    bool devOnly = false;     // PR-D2 D-16: hidden unless state.developerMode == true
    bool disabled = false;    // PR-C0b: visibly greyed out and non-selectable / non-editable (unimplemented backend)
    bool devStage = false;    // not-yet-implemented backend: kept visible, greyed, non-selectable, shows DEV STAGE
};

struct SectionSpec
{
    std::string_view title; // empty: no header
    std::span<const RowSpec> rows;
    bool devOnly = false; // PR-D2 D-16: entire section hidden unless developerMode == true
};

struct ValueChoice
{
    int value;              // the parameter value
    std::string_view label; // what the row shows
};

inline constexpr ValueChoice kDinOutModes[] = {
    {0, "OUT"}, {1, "OUT+MIDI IN"}, {2, "OUT+USB IN"}, {3, "THRU (MIDI IN)"}, {4, "THRU (USB IN)"}};
inline constexpr ValueChoice kUsbOutModes[] = {{0, "OUT"}, {1, "OUT+MIDI IN"}};
inline constexpr ValueChoice kPatternQuantize[] = {{1, "STEP"}, {3, "BAR"}, {4, "PATTERN"}};
inline constexpr int kPitchOptions[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 24};
inline constexpr std::string_view kPitchRangePopup = "utility.touchStrip.pitchRange";

struct Binding
{
    enum class Store : std::uint8_t
    {
        None,
        Param,     // a ParamSource key (+ scope)
        Choice,    // the value list `choices` of a ParamSource key
        Sync,      // SYNC SOURCE: midi.syncSource + midi.syncPort
        Pitch,     // PITCH RANGE: ribbon.pitchTop / ribbon.pitchBottom
        Interface, // AUDIO INTERFACE: the view's options, the preference "audio.interface"
        MidiRack   // CHANNEL MAPPING (BY TRACK): local Rack selector (R01..R16)
    } store = Store::None;
    std::optional<params::SettingId> settingId;
    std::string key; // the ParamSource key ("midi.portMode")
    const ColumnSpec* spec = nullptr;
    std::uint16_t scope = 0;
    std::span<const ValueChoice> choices{};
};

struct SettingsRow
{
    enum class Kind : std::uint8_t
    {
        Header,
        Value,
        Action,
        Info
    } kind = Kind::Info;
    std::string label;
    Binding bind{};
    std::string opens;     // Action: the screen it opens
    std::string action;    // Action without a screen
    std::string info;      // Info / Action value source: "version", "diskSpace", "audio.device", … or a fixed "=…"
    std::string needs{};   // "sync.link": disabled unless SYNC SOURCE = LINK
    bool disabled = false; // PR-C0b: declaratively disabled (visibly greyed out, non-selectable / non-editable)
    bool devStage = false; // not-yet-implemented backend: kept visible, greyed, non-selectable, shows DEV STAGE
    int track = 0;         // CHANNEL MAPPING: the track colour tick
};

std::span<const SectionSpec> categorySections(std::string_view page) noexcept;
std::span<const SectionSpec> midiPortsSections() noexcept;
std::span<const SectionSpec> audioDeviceSections() noexcept;
std::span<const SectionSpec> outputMapSections() noexcept;
int legalPortMode(int port, int mode) noexcept;
bool projectStored(std::optional<params::SettingId> settingId, std::string_view key) noexcept;

Binding resolve(std::string_view binds, ParamSource& values);
std::vector<SettingsRow> buildRows(std::string_view page, ParamSource& values, const UtilityView* view, bool devMode,
                                   int midiMapRack = 0);
std::string_view pageNote(std::string_view page);
std::map<std::pair<const void*, std::string>, int>& memory();

class SettingsBody final : public Widget, public LeaveGuard
{
public:
    SettingsBody(const ScreenSpec& screen, const BodyArgs& a, bool drawSidebar = true);
    ~SettingsBody() override;

    RectF bounds() const noexcept override { return drawSidebar_ ? kModalInner : kPaneRect; }
    bool dirty(double) const override;
    static FixedText<256> formatLiveText(const UtilityView& v) noexcept;
    void build(DrawList& dl, const UiContext& ctx) const override;
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override;
    bool mayLeave(std::string_view target) override;

private:
    static constexpr int kMaxShown = 12, kTextN = 96;

    const UtilityView* view() const { return host_ != nullptr ? host_->viewAs<UtilityView>(kUtilityView) : nullptr; }
    ParamSource& values() const { return host_->values(); }

    bool experimental(const SettingsRow& row, float v) const;
    int audioInSource() const;
    void makeSyncOptions();
    int interfaceCount() const;
    std::string_view interfaceLabel(int i) const;
    int interfaceIndex() const;
    bool available(const SettingsRow& row) const;
    bool focusable(int i) const;
    int pitchOption() const;
    float currentValue(const SettingsRow& row) const;
    int optionCount(const SettingsRow& row) const;
    float stepValue(const SettingsRow& row, float v, int detents, bool fine) const;
    int valueText(const SettingsRow& row, float v, char* buf, int n) const;
    int infoText(const std::string& source, char* buf, int n) const;

    void write(const SettingsRow& row, float v);
    static bool commitOnly(const SettingsRow& row) noexcept;

    void editTurn(int detents, bool fine);
    void editCommit();
    void editCancel();
    void editTouch(float x, float y);
    bool isBoolRow(const SettingsRow& row) const;
    bool rowBounds(const SettingsRow& row, float& lo, float& hi) const;
    bool isDragEditableRow(const SettingsRow& row) const;
    float snapRowValue(const SettingsRow& row, float raw, float lo, float hi) const;
    int maxFirst() const;
    void scrollByRows(int deltaRows);
    void updateTouchOverlay(const SettingsRow& row, float val, float x, float y, int rowIdx);
    void resetTouchGesture();

    int next(int from, int dir) const;
    void moveFocus(int detents);
    bool isHeader(int i) const;
    void jumpSection(int detents);
    void numberRows();
    float heightOf(int i) const { return isHeader(i) ? kHeaderH : kRowH; }
    void scroll();
    int rowAt(float y) const;
    void push();
    void runAction(const SettingsRow& row);

    bool effectiveDevMode() const;
    bool isChannelMapPage() const noexcept;
    int currentMidiMapMode() const noexcept;
    void triggerScopedMidiReset();
    void rebuildRows();
    void refreshForDevMode();

    ScreenHost* host_;
    std::string page_, title_;
    bool drawSidebar_ = true;
    bool devMode_ = false;
    int midiMapRack_ = 0;
    mutable int drawnMidiMapMode_ = -1;
    std::vector<SettingsRow> rows_;
    std::vector<int> zebra_;               // the zebra index of each row within its section
    std::vector<std::string> syncOptions_; // SYNC SOURCE values, read on entry
    std::vector<int> syncPorts_;           // the SYNC PORT of each SYNC SOURCE value (0 = INTERNAL)
    int settings_ = 0, focus_ = -1, first_ = 0;
    bool editing_ = false;
    float editValue_ = 0, savedValue_ = 0;
    mutable double drawnDisk_ = -1;
    mutable FixedText<256> drawnLive_{};
    mutable char text_[kMaxShown][kTextN]{};
    mutable FixedText<48> note_;
    touch::TouchScroll touchScroll_{};
    touch::TouchPickup1D touchDrag_{};
    int touchRow_ = -1;
    float touchStartX_ = 0.0f;
    bool touchInPane_ = false;
    bool touchHorizDrag_ = false;
    float touchDragValue_ = 0.0f;
};
} // namespace gui::screens::utility
