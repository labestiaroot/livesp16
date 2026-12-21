#include "SceneManagerInternal.h"

namespace gui::screens
{
namespace scene_manager_detail
{

bool SceneManagerBody::handle(const hal::ControlEvent& e, UiContext&) {
        if (shell_ == nullptr || state_ == nullptr)
            return false;
        auto& mem = memory();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (state_->shift) // SHIFT + rotary changes the tab (our choice)
            {
                setTab(std::clamp(mem.tab + (e.value > 0 ? 1 : -1), 0, 2));
                return true;
            }
            if (mem.tab == 0)
            {
                if (level_ == 0)
                    focusScene_ = std::clamp(focusScene_ + e.value, 1, base::kScenes);
                else
                    focusPattern_ = std::clamp(focusPattern_ + e.value, 1, base::kPatterns);
                return true;
            }
            if (mem.tab == 2)
            {
                focusScene_ = std::clamp(focusScene_ + e.value, 1, base::kScenes);
                return true;
            }
            if (mem.tab == 1) // the rotary moves the selection's start bar (a tap on the ruler too)
            {
                seqStartBar_ = std::clamp(seqSelection().first + e.value, 0, 3);
                return true;
            }
            return false;
        }
        // COPY / PASTE / DELETE from the keyboard (UI-102: ext.copy, ext.paste, ext.clear = Cmd+C, Cmd+V, Delete), as
        // the buttons: disabled buttons do nothing; SHIFT + PASTE swaps.
        if (e.kind == Kind::Press && (e.control == hal::Control::ExtCopy || e.control == hal::Control::ExtPaste ||
                                      e.control == hal::Control::ExtClear))
        {
            const auto b = buttons();
            if (e.control == hal::Control::ExtCopy && b[0])
            {
                copy();
                return true;
            }
            if (e.control == hal::Control::ExtPaste && b[1])
            {
                paste();
                return true;
            }
            if (e.control == hal::Control::ExtClear && b[2])
            {
                remove();
                return true;
            }
            return false;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (mem.tab == 0)
                enter();
            return true;
        }
        if (hal::isPad(e.control) && e.kind == Kind::Press && mem.tab == 2)
        {
            chosenTrack_ = hal::indexOf(e.control); // a pad chooses the track (the shell still selects it)
            return false;
        }
        if (touch::isTouch(e))
        {
            if (e.value == touch::kDown)
                return tap(touch::x(e), touch::y(e));
            if (e.value == touch::kDrag && draggingSelection_)
            {
                seqStartBar_ = std::clamp(static_cast<int>((touch::x(e) - kGx) / 240), 0, 3);
                return true;
            }
            draggingSelection_ = false; // up
            return true;
        }
        return false;
    }

void SceneManagerBody::setTab(int t) {
        memory().tab = t;
        level_ = 0;
    }

void SceneManagerBody::enter() {
        if (level_ == 0)
        {
            level_ = 1;
            focusPattern_ = focusScene_ == state_->scene ? state_->pattern : 1;
            return;
        }
        commit(focusScene_, focusPattern_);
    }

void SceneManagerBody::commit(int scene, int pattern) {
        shell_->command({"scene.queue", scene - 1, pattern - 1}); // queued while playing, else at once (SCN-021)
        if (queued())
        {
            if (scene == state_->scene && pattern == state_->pattern)
                pending_ = {0, 0}; // selecting the current pattern again cancels (SCN-021)
            else
                pending_ = {scene, pattern};
            return;
        }
        state_->scene = scene;
        state_->pattern = pattern;
        pending_ = {0, 0};
    }

void SceneManagerBody::copy() {
        auto& clip = memory().clip;
        clip = Clipboard{};
        char text[64];
        switch (memory().tab)
        {
        case 0:
            if (level_ == 0)
            {
                clip.kind = Clipboard::Kind::Scene;
                clip.scene = focusScene_ - 1;
                std::snprintf(text, sizeof text, "Scene %d copied", focusScene_);
                apply({"scene.copy", clip.scene}, text);
            }
            else
            {
                clip.kind = Clipboard::Kind::Pattern;
                clip.scene = focusScene_ - 1;
                clip.pattern = focusPattern_ - 1;
                std::snprintf(text, sizeof text, "Pattern %d copied", focusPattern_);
                apply({"pattern.copy", clip.scene, clip.pattern}, text);
            }
            return;
        case 1:
        {
            const auto [start, len] = seqSelection();
            clip.kind = Clipboard::Kind::Sequence;
            clip.scene = seqScene();
            clip.pattern = seqPattern();
            clip.track = seqTrack();
            clip.trackMask = seqAll() ? 0xFFFF : static_cast<std::uint16_t>(1u << seqTrack());
            clip.firstStep = start * kStepsPerBar;
            clip.steps = len * kStepsPerBar;
            std::snprintf(text, sizeof text, "%d bar%s copied", len, len == 1 ? "" : "s");
            apply({"steps.copy", at(clip.scene, clip.pattern), seqAll() ? -1 : clip.track,
                   clip.firstStep << 8 | clip.steps},
                  text);
            return;
        }
        default:
            clip.kind = Clipboard::Kind::Track;
            clip.scene = focusScene_ - 1;
            clip.track = chosenTrack_ - 1;
            clip.withSequence = memory().includeSequence;
            std::snprintf(text, sizeof text, "Track %d copied%s", chosenTrack_,
                          clip.withSequence ? " (with sequence)" : "");
            apply({"track.copy", clip.scene, clip.track, clip.withSequence ? 1 : 0}, text);
            return;
        }
    }

void SceneManagerBody::paste() {
        auto& clip = memory().clip;
        char text[64];
        switch (clip.kind)
        {
        case Clipboard::Kind::Scene:
            if (state_->shift && clip.scene != focusScene_ - 1) // SHIFT + PASTE swaps (EDT-002; our choice)
            {
                std::snprintf(text, sizeof text, "Scene %d swapped with scene %d", clip.scene + 1, focusScene_);
                apply({"scene.swap", clip.scene, focusScene_ - 1}, text);
                return;
            }
            std::snprintf(text, sizeof text, "Scene %d pasted to scene %d", clip.scene + 1, focusScene_);
            apply({"scene.paste", focusScene_ - 1}, text);
            return;
        case Clipboard::Kind::Pattern:
            if (state_->shift)
            {
                std::snprintf(text, sizeof text, "Pattern %d swapped", focusPattern_);
                apply({"pattern.swap", at(clip.scene, clip.pattern), at(focusScene_ - 1, focusPattern_ - 1)}, text);
                return;
            }
            std::snprintf(text, sizeof text, "Pattern %d pasted to scene %d", focusPattern_, focusScene_);
            apply({"pattern.paste", focusScene_ - 1, focusPattern_ - 1}, text);
            return;
        case Clipboard::Kind::Sequence:
        {
            const auto start = seqSelection().first;
            // One track onto another (the SEQ. track), all tracks onto all; wraps at the pattern length (EDT-005).
            std::snprintf(text, sizeof text, "Sequence pasted to scene %d, pattern %d", seqScene() + 1,
                          seqPattern() + 1);
            apply({"steps.paste", at(seqScene(), seqPattern()), seqAll() ? -1 : seqTrack(), start * kStepsPerBar},
                  text);
            return;
        }
        case Clipboard::Kind::Track:
        {
            const int scene = focusScene_ - 1, track = chosenTrack_ - 1;
            auto go = [this, scene, track]
            {
                char t[64];
                std::snprintf(t, sizeof t, "Track %d pasted to scene %d", track + 1, scene + 1);
                apply({"track.paste", scene, track, memory().clip.withSequence ? 1 : 0}, t);
            };
            trackContent(); // the focused scene may have changed since the last frame
            if (trackHasContent(track))
            {
                char line[64];
                std::snprintf(line, sizeof line, "Replace track %d of scene %d?", track + 1, scene + 1);
                confirm("PASTE TRACK", line, "REPLACE", go);
            }
            else
                go();
            return;
        }
        case Clipboard::Kind::None:
            return;
        }
    }

void SceneManagerBody::remove() {
        switch (memory().tab)
        {
        case 0:
            if (level_ == 0)
            {
                const int scene = focusScene_ - 1;
                char line[64];
                std::snprintf(line, sizeof line, "Delete scene %d and its %d patterns?", focusScene_,
                              base::kPatterns);
                confirm("DELETE SCENE", line, "DELETE",
                        [this, scene]
                        {
                            char t[48];
                            std::snprintf(t, sizeof t, "Scene %d deleted", scene + 1);
                            apply({"scene.delete", scene}, t);
                        });
                return;
            }
            {
                const int scene = focusScene_ - 1, pattern = focusPattern_ - 1;
                auto go = [this, scene, pattern]
                {
                    char t[48];
                    std::snprintf(t, sizeof t, "Pattern %d deleted", pattern + 1);
                    apply({"pattern.delete", scene, pattern}, t);
                };
                if (state_->playing && focusScene_ == state_->scene && focusPattern_ == state_->pattern)
                {
                    char line[64];
                    std::snprintf(line, sizeof line, "Delete pattern %d? It is playing.", focusPattern_);
                    confirm("DELETE PATTERN", line, "DELETE", go); // UI-287
                }
                else
                    go(); // undoable at once (UID-605)
            }
            return;
        case 1:
        {
            const auto [start, len] = seqSelection();
            apply({"steps.delete", at(seqScene(), seqPattern()), seqAll() ? -1 : seqTrack(),
                   start * kStepsPerBar << 8 | len * kStepsPerBar},
                  "Sequence deleted");
            return;
        }
        default:
        {
            const int scene = focusScene_ - 1, track = chosenTrack_ - 1;
            const bool withSequence = memory().includeSequence;
            char line[64];
            std::snprintf(line, sizeof line, "Reset track %d of scene %d to defaults?", track + 1, scene + 1);
            confirm("DELETE TRACK", line, "RESET",
                    [this, scene, track, withSequence]
                    { apply({"track.delete", scene, track, withSequence ? 1 : 0}, "Track reset"); });
            return;
        }
        }
    }

void SceneManagerBody::confirm(std::string_view title, std::string_view line, std::string_view action, std::function<void()> run) {
        MessageRequest r;
        r.icon = glyph::Kind::Caution;
        r.title.assign(title);
        r.lines = {std::string(line)};
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {std::string(action), ButtonStyle::Destructive}};
        r.defaultButton = 0; // destructive: CANCEL first (popups-and-feedback.md)
        r.onResult = [run = std::move(run)](int button)
        {
            if (button == 1)
                run();
        };
        shell_->showMessage(std::move(r));
    }

void SceneManagerBody::sceneBpm() {
        const int scene = focusScene_ - 1;
        const bool has = shell_->values().spec("scene.bpm") != nullptr;
        const float b = has ? shell_->values().get("scene.bpm", sceneScope(scene)) : 0.0f;
        const std::optional<double> bpm = b > 0 ? std::optional<double>(static_cast<double>(b)) : std::nullopt;
        const double current = shell_->values().spec("project.tempo") != nullptr
                                   ? static_cast<double>(shell_->values().get("project.tempo", 0))
                                   : 120.0;
        shell_->showPopup(std::make_unique<SceneBpmPopup>(bpm, current,
                                                          [h = shell_, scene](std::optional<double> v)
                                                          {
                                                              if (h->values().spec("scene.bpm") != nullptr)
                                                                  h->values().set("scene.bpm", sceneScope(scene),
                                                                                  v ? static_cast<float>(*v) : 0.0f);
                                                          }));
    }

bool SceneManagerBody::tap(float x, float y) {
        auto& mem = memory();
        const auto b = buttons();
        if (contains(kCopy, x, y))
        {
            if (b[0])
                copy();
            return true;
        }
        if (contains(kPaste, x, y))
        {
            if (b[1])
                paste();
            return true;
        }
        if (contains(kDelete, x, y))
        {
            if (b[2])
                remove();
            return true;
        }
        if (mem.tab == 0)
        {
            if (contains(kSlot4, x, y))
                sceneBpm();
            else if (contains(kSlot5, x, y))
                file();
            for (int row = 0; row < 2; ++row)
                for (int n = 1; n <= base::kScenes; ++n)
                    if (contains(patternKey(row, n), x, y))
                    {
                        const bool focusedNow = level_ == row && (row == 0 ? focusScene_ : focusPattern_) == n;
                        level_ = row;
                        if (row == 0)
                            focusScene_ = n;
                        else
                            focusPattern_ = n;
                        if (focusedNow) // a tap on the focused key enters / commits (UI-284)
                            enter();
                        return true;
                    }
            return true;
        }
        if (mem.tab == 1)
        {
            if (y >= 180 && y < 208 && x >= kGx && x < kGx + 960)
                seqStartBar_ = std::clamp(static_cast<int>((x - kGx) / 240), 0,
                                          3); // a tap on a ruler bar moves the start (our choice)
            else if (y >= kRowY0 - 16 && y < kRowY0 + base::kTracks * kRowH && x >= kGx && x < kGx + 960)
                draggingSelection_ = true; // a drag on the overview moves the selection's start bar (‹ › handle)
            else if (x >= 232 && x < 264 && y >= kRowY0 && y < kRowY0 + base::kTracks * kRowH)
                setParam("sceneManager.seq.track", std::floor((y - kRowY0) / kRowH));
            return true;
        }
        if (contains(kSlot5, x, y))
        {
            mem.includeSequence = ! mem.includeSequence;
            return true;
        }
        for (int n = 1; n <= base::kScenes; ++n)
            if (contains(trackTabScene(n), x, y))
            {
                focusScene_ = n;
                return true;
            }
        for (int t = 1; t <= base::kTracks; ++t)
            if (contains(trackCell(t), x, y))
            {
                chosenTrack_ = chosenTrack_ == t ? 0 : t;
                return true;
            }
        return true;
    }
} // namespace scene_manager_detail
} // namespace gui::screens
