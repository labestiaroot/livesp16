#include "domain/Arrangement.h"

#include "edit/ChangeSet.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>
#include <vector>

namespace domain::arrangement
{
namespace
{
using model::Project;
using model::Section;

std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }

void addChange(edit::ChangeSet& c)
{
    c.add(edit::StructuralChange {edit::Structure::Arrangement, base::Scope::project(), {}});
}

class Base : public edit::Command
{
public:
    explicit Base(std::string_view label) noexcept : Command(edit::CommandKind::Other), label_(label) {}
    std::string_view label() const override { return label_; }
    void collectChanges(edit::ChangeSet& c) const override { addChange(c); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

protected:
    std::string_view label_; // a literal
};

class InsertRow final : public Base
{
public:
    InsertRow(int row, Section s, std::string_view label) : Base(label), row_(row), section_(std::move(s)) {}
    void apply(Project& p) override
    {
        auto& v = p.arrangement.sections;
        v.insert(v.begin() + static_cast<std::ptrdiff_t>(std::min(at(row_), v.size())), section_);
    }
    std::unique_ptr<edit::Command> inverse(const Project&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int row_;
    Section section_;
};

class DeleteRow final : public Base
{
public:
    DeleteRow(int row, std::string_view label) noexcept : Base(label), row_(row) {}
    void apply(Project& p) override
    {
        auto& v = p.arrangement.sections;
        if (at(row_) < v.size())
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(row_));
    }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        if (at(row_) >= before.arrangement.sections.size())
            return nullptr;
        return std::make_unique<InsertRow>(row_, before.arrangement.sections[at(row_)], label_);
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int row_;
};

std::unique_ptr<edit::Command> InsertRow::inverse(const Project&) const
{
    return std::make_unique<DeleteRow>(row_, label_);
}

// Replaces one row; field ≥ 0 names a knob edit that coalesces with the next turn of the same row and field.
class SetRow final : public Base
{
public:
    SetRow(int row, Section s, std::string_view label, int field) : Base(label), row_(row), section_(std::move(s)), field_(field) {}
    void apply(Project& p) override
    {
        if (at(row_) < p.arrangement.sections.size())
            p.arrangement.sections[at(row_)] = section_;
    }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        if (at(row_) >= before.arrangement.sections.size())
            return nullptr;
        return std::make_unique<SetRow>(row_, before.arrangement.sections[at(row_)], label_, field_);
    }
    bool absorbs(const edit::Command& newer) const override
    {
        if (field_ < 0 || newer.kind() != edit::CommandKind::Other)
            return false;
        const auto* o = dynamic_cast<const SetRow*>(&newer);
        return o != nullptr && o->row_ == row_ && o->field_ == field_;
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int row_;
    Section section_;
    int field_;
};

class MoveRow final : public Base
{
public:
    MoveRow(int from, int to) noexcept : Base("MOVE ROW"), from_(from), to_(to) {}
    void apply(Project& p) override
    {
        auto& v = p.arrangement.sections;
        if (at(from_) >= v.size() || at(to_) >= v.size())
            return;
        Section s = std::move(v[at(from_)]);
        v.erase(v.begin() + static_cast<std::ptrdiff_t>(from_));
        v.insert(v.begin() + static_cast<std::ptrdiff_t>(to_), std::move(s));
    }
    std::unique_ptr<edit::Command> inverse(const Project&) const override { return std::make_unique<MoveRow>(to_, from_); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int from_, to_;
};

class ReplaceRows final : public Base
{
public:
    ReplaceRows(std::vector<Section> rows, std::string_view label) : Base(label), rows_(std::move(rows)) {}
    void apply(Project& p) override { p.arrangement.sections = rows_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<ReplaceRows>(before.arrangement.sections, label_);
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + rows_.size() * sizeof(Section); }

private:
    std::vector<Section> rows_;
};

bool validRow(const Project& p, int row) noexcept { return row >= 0 && row < rowCount(p); }
double roundTenth(double v) noexcept { return std::round(v * 10.0) / 10.0; }
bool sameRow(const Section& a, const Section& b) noexcept
{
    return a.scene == b.scene && a.pattern == b.pattern && a.repeats == b.repeats && a.bpm == b.bpm &&
           a.rackMask == b.rackMask;
}
} // namespace

int rowCount(const Project& p) noexcept
{
    return static_cast<int>(std::min<std::size_t>(p.arrangement.sections.size(), at(kMaxRows)));
}

Section normalised(Section s) noexcept
{
    s.scene &= base::kScenes - 1;
    s.pattern &= base::kPatterns - 1;
    s.repeats = std::clamp(s.repeats, 1, kMaxRepeats);
    if (s.bpm && ! (*s.bpm >= kMinBpm))
        s.bpm.reset(); // below 20 (or NaN) = "--"
    else if (s.bpm)
        s.bpm = roundTenth(std::min(*s.bpm, kMaxBpm));
    return s;
}

Section rowOf(int scene, int pattern) noexcept
{
    Section s;
    s.scene = scene & (base::kScenes - 1);
    s.pattern = pattern & (base::kPatterns - 1);
    s.repeats = 1;
    return s;
}

long length16(const Project& p, const Section& s) noexcept
{
    const auto& pat = p.scenes[at(s.scene & (base::kScenes - 1))].patterns[at(s.pattern & (base::kPatterns - 1))];
    return static_cast<long>(std::clamp(s.repeats, 1, kMaxRepeats)) *
           std::clamp(pat.length, 1, base::kStepsPerPattern);
}

double rowValue(const Project& p, int row, RowField f) noexcept
{
    const Section* s = validRow(p, row) ? &p.arrangement.sections[at(row)] : nullptr;
    switch (f)
    {
    case RowField::Scene:
        return s != nullptr ? (s->scene & (base::kScenes - 1)) : 0;
    case RowField::Pattern:
        return s != nullptr ? (s->pattern & (base::kPatterns - 1)) : 0;
    case RowField::Repeat:
        return s != nullptr ? std::clamp(s->repeats, 1, kMaxRepeats) : 1;
    case RowField::Bpm:
        return s != nullptr && s->bpm ? *s->bpm : 0.0;
    }
    return 0;
}

Section withField(Section s, RowField f, double value) noexcept
{
    switch (f)
    {
    case RowField::Scene:
        s.scene = std::clamp(static_cast<int>(std::lround(value)), 0, base::kScenes - 1);
        break;
    case RowField::Pattern:
        s.pattern = std::clamp(static_cast<int>(std::lround(value)), 0, base::kPatterns - 1);
        break;
    case RowField::Repeat:
        s.repeats = std::clamp(static_cast<int>(std::lround(value)), 1, kMaxRepeats);
        break;
    case RowField::Bpm:
        if (value >= kMinBpm)
            s.bpm = value;
        else
            s.bpm.reset();
        break;
    }
    return normalised(std::move(s));
}

std::unique_ptr<edit::Command> insertRow(const Project& p, int row, Section s)
{
    if (row < 0 || row > rowCount(p) || rowCount(p) >= kMaxRows)
        return nullptr;
    return std::make_unique<InsertRow>(row, normalised(std::move(s)), "INSERT ROW");
}

std::unique_ptr<edit::Command> appendRow(const Project& p, Section s)
{
    if (rowCount(p) >= kMaxRows)
        return nullptr;
    return std::make_unique<InsertRow>(rowCount(p), normalised(std::move(s)), "APPEND ROW");
}

std::unique_ptr<edit::Command> editRow(const Project& p, int row, Section s)
{
    if (! validRow(p, row))
        return nullptr;
    s = normalised(std::move(s));
    if (sameRow(s, p.arrangement.sections[at(row)]))
        return nullptr;
    return std::make_unique<SetRow>(row, std::move(s), "EDIT ROW", -1);
}

std::unique_ptr<edit::Command> editField(const Project& p, int row, RowField f, double value)
{
    if (! validRow(p, row))
        return nullptr;
    const auto& old = p.arrangement.sections[at(row)];
    auto s = withField(old, f, value);
    if (sameRow(s, old))
        return nullptr;
    static constexpr std::string_view kLabels[] = {"SCENE", "PATTERN", "REPEAT", "BPM"};
    return std::make_unique<SetRow>(row, std::move(s), kLabels[static_cast<std::size_t>(f)], static_cast<int>(f));
}

std::unique_ptr<edit::Command> editRackMask(const Project& p, int row, std::uint16_t rackMask)
{
    if (! validRow(p, row))
        return nullptr;
    Section s = p.arrangement.sections[at(row)];
    if (s.rackMask == rackMask)
        return nullptr;
    s.rackMask = rackMask;
    return std::make_unique<SetRow>(row, std::move(s), "RACK MASK", -1);
}

std::unique_ptr<edit::Command> deleteRow(const Project& p, int row)
{
    if (! validRow(p, row))
        return nullptr;
    return std::make_unique<DeleteRow>(row, "DELETE ROW");
}

std::unique_ptr<edit::Command> moveRow(const Project& p, int from, int to)
{
    if (! validRow(p, from) || ! validRow(p, to) || from == to)
        return nullptr;
    return std::make_unique<MoveRow>(from, to);
}

std::unique_ptr<edit::Command> duplicateRow(const Project& p, int row)
{
    if (! validRow(p, row) || rowCount(p) >= kMaxRows)
        return nullptr;
    return std::make_unique<InsertRow>(row + 1, p.arrangement.sections[at(row)], "DUPLICATE ROW");
}

std::unique_ptr<edit::Command> clear(const Project& p)
{
    if (p.arrangement.sections.empty())
        return nullptr;
    return std::make_unique<ReplaceRows>(std::vector<Section> {}, "CLEAR ARRANGEMENT");
}

bool RowClipboard::copy(const Project& p, int row)
{
    if (! validRow(p, row))
        return false;
    row_ = p.arrangement.sections[at(row)];
    return true;
}

std::unique_ptr<edit::Command> RowClipboard::pasteBefore(const Project& p, int row) const
{
    if (! row_ || row < 0 || row > rowCount(p) || rowCount(p) >= kMaxRows)
        return nullptr;
    return std::make_unique<InsertRow>(row, normalised(*row_), "PASTE ROW");
}
} // namespace domain::arrangement
