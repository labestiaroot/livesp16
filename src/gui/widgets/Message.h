// Message (components/controls.md "Message"; popups-and-feedback.md; UID-906, UI-296): 640 × (72 + 20·lines + 96),
// centred; glyph 32 at (x + 24, y + 20) (info accent / caution warn / error rec), title at (x + 72, y + 36), body lines
// in text-2 from y + 80 (a line wider than the popup is wrapped at spaces when the shell can measure text), buttons
// 48 tall (min 144 wide) right-aligned with 16 gaps and 24 bottom padding. The default
// (push / Return) is the affirmative button; BACK / Esc is always CANCEL; a destructive affirmative is rec text.
#pragma once

#include "gui/core/Popup.h"

namespace gui
{
class Message final : public PopupWidget
{
public:
    // `measure` (the shell's): long lines are wrapped to the popup's width; none: as given.
    explicit Message(MessageRequest request, const TextMeasure& measure = {});
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool handle(const hal::ControlEvent&, UiContext&) override;
    bool textKey(TextKey) override;
    void cancel() override { press(req_.cancelButton); }

    int focusedButton() const noexcept { return focus_; }
    RectF buttonRect(int i, const TextMeasure&) const noexcept;
    void press(int button);

private:
    MessageRequest req_;
    int focus_ = 0;
    TextMeasure measure_; // cached from the first build for hit-testing
};
} // namespace gui
