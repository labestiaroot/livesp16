// PresetBrowser: the PRESETS popup of any slot with presets (gui/core/Presets.h), in the SELECT FX popup's frame
// (GridPopup: 1184 × 672 at (48, 48), title band 56 with ✕, footer hint at y + 636):
//
//   title        "PRESETS · <target>" ("PRESETS · DELAY", "PRESETS · SH-1 TEMPLATE").
//   list         x + 24, y + 72, 752 × 536: a well (radius 8, hairline border; the square rows are cut to its
//                corners) with group headers USER / FACTORY (ListRow headers, 36 tall) and the presets (ListRow, 44
//                tall, zebra); the preset the slot names = accent + ✓ (with "*" in warn while modified); the selected
//                row = the ListRow focus style (accent-weak, 3 lpx accent bar; no ring), shown while the buttons have
//                the focus too (it is what they act on). Scrolls by lpx: one row of context flush with the edge the
//                selection moves towards, rows cut by the edges, the last row on the bottom edge at the end; the
//                Scrollbar (4 wide, inset 4) over the rows while it overflows.
//   side panel   x + 800, 360 wide: the CURRENT card (176 tall: the slot's preset, its origin badge, MODIFIED in
//                warn while it differs from the preset) and the actions, one button each, 56 tall, 12 apart, the
//                last ending on the list's bottom edge:
//                  LOAD      the selected preset into the slot (one undo step); the browser stays open to audition.
//                  SAVE      the slot's sound over the user preset it names (disabled for factory presets and INIT).
//                  SAVE AS…  a name (the SAVE PRESET dialog), REPLACE PRESET when it is taken.
//                  RENAME…   the selected user preset (RENAME PRESET dialog).
//                  DELETE…   the selected user preset, after DELETE PRESET (CANCEL is the default).
//
// Input: turn moves the selection (SHIFT + turn: by group); push loads it; a tap on a row loads it; arrow keys move,
// ← → / Tab walk the buttons, Return activates; BACK / Esc / ✕ / a tap outside closes. With the side-panel focus, push
// activates the focused button. The source is asked again after every action: the list follows the drive and the
// slot. The popup stays valid while dialogs it opened are above it; their results reach it only while it is open.
#pragma once

#include "gui/core/Popup.h"
#include "gui/core/Presets.h"
#include "gui/core/TouchGesture.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gui
{
class PresetBrowser final : public PopupWidget
{
public:
    enum class Action : std::uint8_t
    {
        Load,
        Save,
        SaveAs,
        Rename,
        Delete,
        Count
    };
    static constexpr int kActions = static_cast<int>(Action::Count);

    explicit PresetBrowser(PresetSource* source);
    ~PresetBrowser() override;

    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool handle(const hal::ControlEvent&, UiContext&) override;
    bool textKey(TextKey) override;

    // Re-lists the slot's presets (keeps the selection on the same name when it is still there).
    void refresh();
    // Runs an action on the selected row (what the buttons do).
    void act(Action);
    bool enabled(Action) const;

    // For tests and the screenshots: the rows (header = -1 item), the selected item, the focused button.
    struct Row
    {
        int item = -1;          // index into items(); -1 = group header
        std::string_view group; // header text
    };
    const std::vector<Row>& rows() const noexcept { return rows_; }
    const std::vector<PresetItem>& items() const noexcept { return items_; }
    int selectedItem() const noexcept;
    int focusedButton() const noexcept { return button_; }
    void select(int item);
    RectF rowRect(int row) const noexcept; // row `row` where it is drawn (outside the list when scrolled away)
    int firstVisibleRow() const noexcept;  // the first row at least partly in the list
    RectF buttonRect(Action) const noexcept;

private:
    void moveSelection(int detents, bool byGroup);
    void scrollToSelection();
    void loadSelected();
    void saveAs(std::string suggested);
    void saveNamed(const std::string& name, bool replace);
    void renameSelected();
    void deleteSelected();
    void toast(std::string text) const;
    float rowsHeight(int from, int to) const noexcept;

    PresetSource* source_ = nullptr;
    bool listed_ = false; // the source listed (false: nothing with presets)
    std::uint64_t token_ = 0;
    std::vector<PresetItem> items_;
    std::vector<Row> rows_;
    int selected_ = -1; // row index
    float scroll_ = 0;  // lpx of the rows above the list's top edge
    int button_ = -1;   // focused side-panel button (-1: the list has the focus)
    mutable PresetInfo info_;
    mutable bool hasInfo_ = false;
    std::shared_ptr<bool> alive_;
    touch::TouchScroll touchScroll_{};
    int touchRow_ = -1;
};

// Opens the PRESETS browser over `source` (null: "Nothing here has presets" toast).
void openPresetBrowser(ScreenHost&, PresetSource* source);
// The previous (dir < 0) or next preset of the slot's list into the slot (wrapping), with a toast of its name; what
// the card's ‹ › do. False when nothing was loaded.
bool stepPreset(ScreenHost&, PresetSource& source, int dir);
} // namespace gui
