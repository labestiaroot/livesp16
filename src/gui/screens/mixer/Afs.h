// The ANALOG FILTER SLOT's values (v1 core/params/catalogue/afs.cpp; AFS-001…012): the v2 parameter catalogue has no
// afs.* rows yet, so the GUI declares the columns it shows here (labels, ranges, v1's display formats). The app's
// ParamSource serves these keys (project scope, scope 0) from the analog-filter settings; ParamSource::spec of an
// afs.* key should return afsColumn(key). Defaults are v1's. The filter is analog only: PROCESSOR has one value,
// EXTERNAL (the send / return loop); afs.loop (read only) says whether the loop's ports are there. LP CUTOFF and
// RESONANCE are pots on the analog board that nothing reads (kept for the knob labels); SLOPE, ENV and LFO AMOUNT
// belonged to v1's digital model and are not offered.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"

#include <functional>
#include <span>
#include <string_view>

namespace gui::screens
{
struct AfsParam
{
    std::string_view key;
    ColumnSpec column;
    float defaultValue;
    std::span<const std::string_view> labels; // enum / bool rows
};
std::span<const AfsParam> afsParams() noexcept;
const AfsParam* afsParam(std::string_view key) noexcept;
inline const ColumnSpec* afsColumn(std::string_view key) noexcept
{
    const auto* p = afsParam(key);
    return p != nullptr ? &p->column : nullptr;
}
// An afs.* value (project scope 0); the default when the host does not serve the key.
inline float afsValue(ScreenHost* host, std::string_view key) noexcept
{
    if (host != nullptr && host->values().spec(key) != nullptr)
        return host->values().get(key, 0);
    const auto* p = afsParam(key);
    return p != nullptr ? p->defaultValue : 0.0f;
}

// Single-owner Prophet-6 AFS helpers (WF-MR-09: Master / R01 / R01>T05).
std::string_view formatAfsTarget(int targetKind, int targetRack, int insertTrack1Based, char* buf, int size) noexcept;
std::string_view formatAfsOwner(ScreenHost* host, char* buf, int size) noexcept;
bool afsOwnerDiffers(ScreenHost* host, int targetKind, int targetRack, int insertTrack1Based) noexcept;
void applyAfsOwner(ScreenHost* host, int targetKind, int targetRack, int insertTrack1Based);
void confirmMoveAfsOwner(ScreenHost* host, int targetKind, int targetRack, int insertTrack1Based,
                         std::function<void()> onMoved = {});
void openAnalogFilterPopup(ScreenHost* host);
} // namespace gui::screens
