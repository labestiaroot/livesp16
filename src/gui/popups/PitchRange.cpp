// TOUCH STRIP SETTING (PITCH RANGE): the ListPopup of the ±N semitone choices (v1 ui/screens/touchstrip/PitchRange.cpp).
#include "gui/popups/PitchRange.h"

#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/popups/Popups.h"
#include "gui/widgets/ListPopup.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace gui::popups
{
namespace
{
constexpr std::array<int, 13> kSemitones {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 24};
constexpr std::string_view kLabels[] = {"1 Bipolar Semitone",   "2 Bipolar Semitones",  "3 Bipolar Semitones",
                                        "4 Bipolar Semitones",  "5 Bipolar Semitones",  "6 Bipolar Semitones",
                                        "7 Bipolar Semitones",  "8 Bipolar Semitones",  "9 Bipolar Semitones",
                                        "10 Bipolar Semitones", "11 Bipolar Semitones", "12 Bipolar Semitones",
                                        "24 Bipolar Semitones"};

std::unique_ptr<PopupWidget> makePitchRange(const PopupSpec& spec, ScreenHost& h)
{
    ListRequest r;
    r.title = spec.title;
    for (std::size_t i = 0; i < kSemitones.size(); ++i)
        r.items.push_back({kLabels[i], {}, {}, kSemitones[i]});
    // The range: the ParamSource's ribbon.pitchTop / ribbon.pitchBottom when it has them (the UTILITY settings), else
    // the view and the command.
    const bool keyed = h.values().spec("ribbon.pitchTop") != nullptr && h.values().spec("ribbon.pitchBottom") != nullptr;
    PitchRangeView now {};
    if (keyed)
        now = {static_cast<int>(std::lround(h.values().get("ribbon.pitchTop", 0))),
               static_cast<int>(std::lround(h.values().get("ribbon.pitchBottom", 0)))};
    else if (const auto* view = h.viewAs<PitchRangeView>("touchStrip.pitchRange"))
        now = *view;
    r.current = pitchRangeIndex(now);
    r.onChoose = [&h, keyed](int, const ListItem& it)
    {
        const int cents = 100 * it.value;
        // The app's command sets both ends as one undo step; without it, the two values one by one.
        if (h.command({"ribbon.pitchRange", -cents, cents}))
            return;
        if (keyed)
        {
            h.values().set("ribbon.pitchTop", 0, static_cast<float>(cents));
            h.values().set("ribbon.pitchBottom", 0, static_cast<float>(-cents));
        }
    };
    return std::make_unique<ListPopup>(std::move(r));
}
} // namespace

int pitchRangeIndex(const PitchRangeView& r) noexcept
{
    if (r.topCents != -r.bottomCents || r.topCents % 100 != 0)
        return -1;
    for (std::size_t i = 0; i < kSemitones.size(); ++i)
        if (kSemitones[i] * 100 == r.topCents)
            return static_cast<int>(i);
    return -1;
}

int pitchRangeText(const PitchRangeView& r, char* out, std::size_t size) noexcept
{
    if (out == nullptr || size == 0)
        return 0;
    const int i = pitchRangeIndex(r);
    const int n = i >= 0 ? std::snprintf(out, size, "%.*s", static_cast<int>(kLabels[static_cast<std::size_t>(i)].size()),
                                         kLabels[static_cast<std::size_t>(i)].data())
                         : std::snprintf(out, size, "\xE2\x88\x92%d / +%d cents", -r.bottomCents, r.topCents);
    return n < 0 ? 0 : (n < static_cast<int>(size) ? n : static_cast<int>(size) - 1);
}

void registerPitchRange(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::List,
           .id = kPitchRangePopup,
           .title = "TOUCH STRIP SETTING (PITCH RANGE)",
           .create = &makePitchRange});
}
} // namespace gui::popups
