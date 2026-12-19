// What an edit touched (plan §4.3): parameter changes as (ParamId, Scope) and structural changes as (kind, scope,
// pattern) — no strings. The bus hands every command's set to the engine hook at once, and the batch of a UI-loop
// iteration (normalised: sorted, each change once) to the observers; the bundle saver reads the dirty chunks.
// Message thread only. The vectors keep their capacity across clear(), so a steady stream of edits allocates nothing.
#pragma once

#include "base/Limits.h"
#include "base/Types.h"
#include "params/Params.h"

#include <bitset>
#include <compare>
#include <cstdint>
#include <span>
#include <vector>

namespace edit
{
struct ParamChange
{
    params::ParamId id {};
    base::Scope scope {};
    friend auto operator<=> (const ParamChange&, const ParamChange&) = default;
};

// A change no single parameter describes.
enum class Structure : std::uint8_t
{
    Project,      // the whole document (open, new, import)
    Scene,        // a whole scene (paste, clear, load)
    RackBus,      // a rack bus strip (volume, pan, sends, mute, solo, output)
    Track,        // a whole track of a scene (copy, load, type change)
    Pattern,      // a whole pattern of a scene
    TrackPattern, // active pattern index of a track inside a scene
    Cells,        // step cells of a pattern
    Locks,        // step locks of a pattern
    Name,         // a scene or track name
    Sample,       // the sample a track plays, or the pool
    Effect,       // an FX slot's type or settings
    Afs,          // project-global Analog Filter routing/settings
    LfoTarget,    // an LFO destination
    Motion,       // motion lanes of a track
    Arrangement,  // the arranger
    Ribbon,       // touch strip user sets
    MidiSettings, // MIDI channels and filters
    MidiLearn,    // learnt controls
};

struct StructuralChange
{
    Structure kind = Structure::Project;
    base::Scope scope {};             // project, a scene, or a track of a scene
    base::PatternIndex pattern {};    // Pattern / Cells / Locks
    friend auto operator<=> (const StructuralChange&, const StructuralChange&) = default;
};

// The bundle chunks a change dirties: project.cbor (everything but the scenes) and scene-NN.cbor.
struct DirtyChunks
{
    bool project = false;
    std::bitset<base::kScenes> scenes {};

    bool any() const noexcept { return project || scenes.any(); }
    void merge(const DirtyChunks& o) noexcept
    {
        project = project || o.project;
        scenes |= o.scenes;
    }
    static DirtyChunks all() noexcept
    {
        DirtyChunks d;
        d.project = true;
        d.scenes.set();
        return d;
    }
    friend bool operator== (const DirtyChunks&, const DirtyChunks&) = default;
};

class ChangeSet
{
public:
    void add(ParamChange c) { params_.push_back(c); }
    void add(StructuralChange c) { structural_.push_back(c); }
    void merge(const ChangeSet& other);
    void clear() noexcept;
    bool empty() const noexcept { return params_.empty() && structural_.empty(); }
    std::size_t size() const noexcept { return params_.size() + structural_.size(); }
    // Sorted, each change once.
    void normalise();

    std::span<const ParamChange> params() const noexcept { return params_; }
    std::span<const StructuralChange> structural() const noexcept { return structural_; }

    bool touches(params::ParamId id) const noexcept;
    bool touches(Structure kind) const noexcept;
    DirtyChunks dirty() const noexcept;

private:
    std::vector<ParamChange> params_;
    std::vector<StructuralChange> structural_;
};
} // namespace edit
