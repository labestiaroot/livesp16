// The smaller frame-screen operations (MIXER, ANALOG FILTER, BPM/QUANTIZE): the bus effects' names, the analog filter
// send's settings (A p.24: per scene, falling back to the project's), and the record quantise grid of BPM/QUANTIZE.
// Message thread only.
#pragma once

#include "edit/Command.h"
#include "model/Project.h"

#include <memory>
#include <string_view>

namespace domain::frame
{
// The registry's display name of an effect type ("NONE" for Off).
std::string_view effectName(model::EffectType) noexcept;

// The AFS settings scene `scene` runs with: its own when it has them, else the project's.
const model::AfsSettings& afsOf(const model::Project&, int scene) noexcept;
// Sets them where afsOf reads them (one undo step; null when nothing changes).
std::unique_ptr<edit::Command> setAfs(const model::Project&, int scene, const model::AfsSettings&);

// SEQ-042 record quantise as BPM/QUANTIZE lists it: OFF, 1/32, 1/16T, 1/16, 1/8T, 1/8. The model's PAD QUANTIZE
// (model::QuantizeUnit, what the engine's recorder follows) holds OFF and 1/16 (STEP) exactly; the sub-step grids
// have no model value yet (a known model gap): they record on the 1/16 grid and the index is remembered by the app.
inline constexpr int kRecordQuantizeCount = 6;
inline constexpr int kRecordQuantizeDefault = 3; // 1/16
model::QuantizeUnit recordQuantizeUnit(int index) noexcept;
// The index BPM/QUANTIZE shows for the model's unit; `remembered` = the last index chosen (a sub-step grid).
int recordQuantizeIndex(model::QuantizeUnit, int remembered) noexcept;
} // namespace domain::frame
