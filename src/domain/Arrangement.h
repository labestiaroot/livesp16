// The arrangement's row edits (ARR-001…012, ARRANGER UI-300…306, EDT-007; v1 core/commands/arrangement ported): the
// project's one arrangement (model::Project::arrangement, ≤ base::kArrangerRows rows {scene, pattern, repeats 1–99,
// fixed BPM or "--"}) is edited only through these commands on the CommandBus. Each is one undo step whose inverse is
// the row-level opposite (insert ↔ delete, move ↔ move back, set ↔ the old row), so an undo never copies the rows; knob
// turns of one row's field coalesce into one step (EDT-U2). Every edit reports Structure::Arrangement, which
// domain::EngineSync turns into a new ArrangementPlan for the engine.
//
// Rows are 0-based; END OF ARRANGEMENT is row rowCount() (a valid "insert before" target = append). A factory returns
// null for an edit that would change nothing or is invalid (out of range, the rows full, an empty clipboard), so the
// caller reports the refusal. Message thread only.
#pragma once

#include "base/Limits.h"
#include "edit/Command.h"
#include "model/Project.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace domain::arrangement
{
inline constexpr int kMaxRows = base::kArrangerRows; // ARR-001
inline constexpr int kMaxRepeats = 99;               // ARR-002
inline constexpr double kMinBpm = 20.0, kMaxBpm = 300.0; // a row BPM below kMinBpm = "--" (the tempo in force)

// The knob columns of the ARRANGER (ARR-011).
enum class RowField : std::uint8_t
{
    Scene,
    Pattern,
    Repeat,
    Bpm
};

int rowCount(const model::Project&) noexcept;
// A row as the commands store it: scene / pattern 0–15, repeats 1–99, BPM none or 20–300 on 0.1.
model::Section normalised(model::Section) noexcept;
model::Section rowOf(int scene, int pattern) noexcept; // REPEAT 1, BPM "--" (UI-302 / UI-303)
// The row's length in 16th steps: repeats × the pattern's length.
long length16(const model::Project&, const model::Section&) noexcept;
// The value knob `field` shows for `row` (END OF ARRANGEMENT: scene / pattern 0, repeat 1, BPM 0 = "--").
double rowValue(const model::Project&, int row, RowField) noexcept;
// `section` with `field` = value (scene / pattern 0-based, BPM < 20 = "--"), normalised.
model::Section withField(model::Section section, RowField field, double value) noexcept;

std::unique_ptr<edit::Command> insertRow(const model::Project&, int row, model::Section); // row ∈ [0, count]
std::unique_ptr<edit::Command> appendRow(const model::Project&, model::Section);
std::unique_ptr<edit::Command> editRow(const model::Project&, int row, model::Section);
// A knob turned on row `row`: consecutive turns of one row's field merge into one undo step (EDT-U2).
std::unique_ptr<edit::Command> editField(const model::Project&, int row, RowField, double value);
std::unique_ptr<edit::Command> editRackMask(const model::Project&, int row, std::uint16_t rackMask);
std::unique_ptr<edit::Command> deleteRow(const model::Project&, int row);
std::unique_ptr<edit::Command> moveRow(const model::Project&, int from, int to);
std::unique_ptr<edit::Command> duplicateRow(const model::Project&, int row); // the copy goes right after it
std::unique_ptr<edit::Command> clear(const model::Project&);

// ARR-012 / UI-304: COPY copies the row's settings; PASTE inserts the copy before the focused row (never overwrites).
// One per document; it survives project changes.
class RowClipboard
{
public:
    bool copy(const model::Project&, int row); // false (unchanged) for END OF ARRANGEMENT
    bool hasRow() const noexcept { return row_.has_value(); }
    const std::optional<model::Section>& row() const noexcept { return row_; }
    std::unique_ptr<edit::Command> pasteBefore(const model::Project&, int row) const;
    void clear() noexcept { row_.reset(); }

private:
    std::optional<model::Section> row_;
};
} // namespace domain::arrangement
