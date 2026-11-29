// The UTILITY list (SettingsList.cpp): what tests reach of it. The list remembers the focused row of every page per
// host (UID-879: BACK from a sub-page lands on the row that opened it), process-wide as v1 did.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace gui
{
class ParamSource;
}

namespace gui::screens::utility
{
struct UtilityView;
// Forgets the remembered rows of every page (a test starts from row 1; a new shell may reuse an old one's address).
void forgetUtilityFocus() noexcept;
// The labels of a page's rows, headers left out (a category page or a sub-page; tests check where each setting is).
std::vector<std::string> rowLabels(std::string_view page, ParamSource& values, const UtilityView* view);
} // namespace gui::screens::utility
