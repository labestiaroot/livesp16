#pragma once

#include "gui/screens/effects/FxView.h"
#include "gui/screens/project/ProjectSource.h"

#include <map>
#include <string>

namespace gui
{
// Process-wide registry of live UiSessionMemory instances (one per UiState). Used by no-arg forget* helpers.
struct UiSessionMemory
{
    struct Project
    {
        int lastRow = 0;
        screens::ProjectSort sort = screens::ProjectSort::Modified;
    } project;

    struct Render
    {
        std::uint8_t mix = 1;
        std::uint16_t racks = 0;
        std::uint16_t tracks = 0;
        int layer = 0; // 0 = RACKS, 1 = TRACKS
        int mode = 0, destination = 0, focus = 0;
    } render;

    int arrangerFocus = 0;

    struct Effects
    {
        screens::FxSlot busPage = screens::FxSlot::Send;
        bool sendB = false;
    } effects;

    struct XyFx
    {
        bool advanced = false; // the XY FX screen's second page (advanced XyFields)
        int optionIndex = 0;
    } xyFx;

    std::map<const void*, int> settingsHub;
    std::map<std::pair<const void*, std::string>, int> settingsBody;
};
} // namespace gui
