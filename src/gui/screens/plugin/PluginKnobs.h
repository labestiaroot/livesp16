// The six encoders on a PLUGIN track (TRACK MENU's PLUGIN card, the PLUGIN page; plan §10.2): the strip columns
// plugin.k1 … plugin.k6 show the plug-in's parameters on the encoders' page (view plugin.page) with the plug-in's own
// names and value texts, an empty slot as an empty column; a turn is the command plugin.turn — the app turns the
// parameter through clap::RemoteControls (one edit gesture per turn that ends after a pause; SHIFT turns slots 7–8 on
// encoders 1–2 when the page has them, else turns finely). A body that binds them is a StripOwner that forwards here.
// The columns copy what they show into their own buffers: they never point into the view. Message thread.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/widgets/ParamColumn.h"

#include "base/Limits.h"

#include <array>
#include <string_view>

namespace gui::screens
{
struct PluginPageView;

class PluginKnobs
{
public:
    explicit PluginKnobs(ScreenHost* host) noexcept : host_(host) {}

    // The strip to bind: its tab names the page. A new object when the page changes (the shell binds it again).
    const StripSpec* strip() const;
    // StripOwner forwards: the column spec of a plugin.k* key (null: not one), its value and text, its turn.
    const ColumnSpec* stripSpec(std::string_view key) const;
    void stripColumn(int column0, ParamColumnModel& c) const;
    bool stripTurn(int column0, int detents, bool shift);
    static bool isKey(std::string_view key) noexcept;

private:
    const PluginPageView* view() const;
    ScreenHost* host_;
    mutable std::array<ColumnSpec, base::kKnobs> specs_ {};
    mutable std::array<FixedText<32>, base::kKnobs> names_ {}, values_ {};
    mutable std::array<StripSpec, 2> strips_ {};
    mutable std::array<FixedText<48>, 2> tabs_ {};
    mutable int current_ = -1;
};
} // namespace gui::screens
