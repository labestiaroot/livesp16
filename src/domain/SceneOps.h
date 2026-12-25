// The SCENE MANAGER's edits (EDT-001…012, SCN-021; v1 core/edit/EditOps + EditCommands ported): copy / paste / swap /
// delete of scenes, patterns, step ranges and tracks, the scene name, and the current scene / pattern. Every edit is
// one undo step built from edit::Exchange (undo by exchange: bit-exact, nothing copied on undo) in an edit::CommandGroup
// where it touches several slots; domain::EngineSync re-installs what each exchange names.
//
// The session's one clipboard (EDT-010) holds the last COPY of any kind; a paste of another kind is refused. A scene or
// track clip carries sample references by id: it pastes only where the project's pool knows those ids (EDT-011).
// Delete = back to the defaults of that slot (the slots always exist, EDT-003 / EDT-012). A factory returns null when
// the edit is refused or changes nothing. Message thread only.
#pragma once

#include "base/Limits.h"
#include "edit/Command.h"
#include "model/Project.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace domain::scenes
{
// The slots a new project has (track n and scene n take palette colour n).
model::Scene defaultScene(int scene);
model::Track defaultTrack(int track);
bool hasContent(const model::Pattern&) noexcept;            // any trigger
bool hasContent(const model::Project&, int scene) noexcept; // any pattern with content, a sample or a name

// The track's column of a pattern: its cells, locks, step overrides, track loop / rate / prob / cond, and pattern
// mute / solo.
struct Column
{
    model::TrackSteps cells {};
    std::vector<model::StepLock> locks {};         // track = 0 (re-targeted on paste)
    std::vector<model::StepModifier> overrides {}; // track = 0 (re-targeted on paste)
    std::uint8_t loopStart = 0;
    std::uint8_t loopLength = 0;
    model::TrackRate loopRate = model::TrackRate::Div16;
    std::uint8_t trackProb = 100;
    model::StepCondition trackCond = model::StepCondition::Always;
    bool mute = false, solo = false;
};
Column columnOf(const model::Pattern&, int track);
void putColumn(model::Pattern&, int track, const Column&);

class Clipboard
{
public:
    enum class Kind : std::uint8_t
    {
        None,
        Scene,
        Pattern,
        Steps,
        Track
    };
    Kind kind() const noexcept { return kind_; }
    void clear();

    bool copyScene(const model::Project&, int scene);
    bool copyPattern(const model::Project&, int scene, int pattern);
    // `track` −1 = every track; steps [first, first + count) of the pattern (count ≥ 1).
    bool copySteps(const model::Project&, int scene, int pattern, int track, int first, int count);
    bool copyTrack(const model::Project&, int scene, int track, bool withSequence);

    std::unique_ptr<edit::Command> pasteScene(const model::Project&, int scene,
                                              std::string* warningOut = nullptr) const;
    std::unique_ptr<edit::Command> pastePattern(const model::Project&, int scene, int pattern) const;
    // Source step first + i goes to `first` + i, wrapping at the target's length when the copied span fits in it
    // (EDT-005), else kept at that matrix position (mod 64, EDT-006). `track` −1 = the copied tracks as they were; a
    // single-track clip pastes onto `track` (any track when −1: its own).
    std::unique_ptr<edit::Command> pasteSteps(const model::Project&, int scene, int pattern, int track, int first) const;
    std::unique_ptr<edit::Command> pasteTrack(const model::Project&, int scene, int track, bool withSequence,
                                              std::string* warningOut = nullptr) const;

private:
    Kind kind_ = Kind::None;
    std::unique_ptr<model::Scene> scene_;
    std::unique_ptr<model::Pattern> pattern_;
    std::unique_ptr<model::Track> track_;
    std::vector<Column> columns_; // Steps: per copied track (one, or kTracks); Track with sequence: per pattern
    std::vector<std::vector<model::MotionLane>> motion_; // Pattern: each track's lanes of the copied pattern
    int sceneSource_ = -1;
    int stepsTrack_ = -1, stepsFirst_ = 0, stepsCount_ = 0;
    int trackScene_ = -1;
    std::uint8_t trackPattern_ = 0;
    bool trackOwnsAfs_ = false;
    bool withSequence_ = false;
};

// Analog Filter Slot (RED-01 / ERR-11) exclusivity & sample-pool readiness helpers.
bool trackOwnsAfs(const model::Project&, int scene, int track) noexcept;
bool copyTrackAfsNotice(const model::Project&, int srcScene, int srcTrack, int dstScene, int dstTrack) noexcept;
bool trackSamplesKnown(const model::Project&, int scene, int track) noexcept;
bool sceneSamplesKnown(const model::Project&, int scene) noexcept;

// Sanitizes external sidechain keys on `scene.tracks[trackIndex]` (self-reference, out-of-range, or Track->Track
// cycles per ADR-TWL-03). Returns true if any slot's sidechain was cleared or adjusted.
bool sanitizeTrackSidechains(model::Scene& scene, int trackIndex) noexcept;

// Atomic 1-step undo/redo direct copy factories (skipping `srcScene` in `dstSceneMask`).
std::unique_ptr<edit::Command> copyTrackTo(const model::Project&, int srcScene, int srcTrack, int dstScene, int dstTrack,
                                           bool withSequence, std::string* warningOut = nullptr);
std::unique_ptr<edit::Command> copyTrackToScenes(const model::Project&, int srcScene, int srcTrack,
                                                 std::uint16_t dstSceneMask, bool withSequence,
                                                 std::string* warningOut = nullptr);
std::unique_ptr<edit::Command> copySceneTo(const model::Project&, int srcScene, int dstScene,
                                           std::string* warningOut = nullptr);

std::unique_ptr<edit::Command> swapScenes(const model::Project&, int a, int b);
std::unique_ptr<edit::Command> swapPatterns(const model::Project&, int sceneA, int patternA, int sceneB, int patternB);
std::unique_ptr<edit::Command> resetScene(const model::Project&, int scene);
std::unique_ptr<edit::Command> resetPattern(const model::Project&, int scene, int pattern);
std::unique_ptr<edit::Command> clearSteps(const model::Project&, int scene, int pattern, int track, int first, int count);
std::unique_ptr<edit::Command> resetTrack(const model::Project&, int scene, int track, bool withSequence);
// SCENE NAME (one undo step; at most kMaxSceneName bytes are kept).
inline constexpr std::size_t kMaxSceneName = 32; // lint-ok: a text length, not a count
std::unique_ptr<edit::Command> renameScene(const model::Project&, int scene, std::string_view name);
// The selection the project keeps (ProjectSettings::currentScene / currentPattern, saved with it and read when no
// engine runs): not an undo step and not an edit the engine hears (the engine made the switch).
std::unique_ptr<edit::Command> setCurrent(const model::Project&, int scene, int pattern);
} // namespace domain::scenes
