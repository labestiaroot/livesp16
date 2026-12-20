#include "SceneManagerInternal.h"

namespace gui::screens
{
namespace scene_manager_detail
{

void SceneManagerBody::caption(DrawList& dl, const UiContext& ctx, float x, float y, float w, std::string_view text) const {
        const float cw = ctx.measure ? ctx.measure(TextStyleId::Caption, text) : 8.0f * static_cast<float>(text.size());
        draw::captionLine(dl, ctx.palette, x, y, w, text, cw, ctx.palette.bg);
    }

void SceneManagerBody::drawButtons(DrawList& dl, const UiContext& ctx) const {
        const auto b = buttons();
        Button::draw(dl, ctx, kCopy, {"COPY", ButtonStyle::Plain, ! b[0]});
        Button::draw(dl, ctx, kPaste, {"PASTE", ButtonStyle::Plain, ! b[1]});
        Button::draw(dl, ctx, kDelete, {"DELETE", ButtonStyle::Plain, ! b[2]});
    }

void SceneManagerBody::drawPatternTab(DrawList& dl, const UiContext& ctx) const {
        const auto& p = ctx.palette;
        caption(dl, ctx, 224, 168, 1040, "SCENE");
        for (int n = 1; n <= base::kScenes; ++n)
            SceneKey::draw(dl, ctx, patternKey(0, n), sceneKeyModel(n, ctx.nowMs, false));
        line_.format("PATTERN \xC2\xB7 SCENE %02d", focusScene_);
        caption(dl, ctx, 224, 304, 1040, line_.view());
        for (int n = 1; n <= base::kPatterns; ++n)
            SceneKey::draw(dl, ctx, patternKey(1, n), patternKeyModel(n, ctx.nowMs));
        // Focus info (UID-608).
        const auto name = sceneName(focusScene_ - 1);
        info1_.format("SCENE %02d  %.*s", focusScene_, static_cast<int>(name.size()), name.data());
        dl.text(236, 448, Align::Left, TextStyleId::BodyStrong, p.text1, info1_.view());
        const int len = patternLength(focusScene_ - 1, focusPattern_ - 1);
        const int bars = (len + kStepsPerBar - 1) / kStepsPerBar;
        const auto pend = pending();
        const bool pendingHere = pend.first == focusScene_ && pend.second == focusPattern_;
        const char* when = "";
        if (pendingHere)
        {
            const int unit = static_cast<int>(std::lround(param("project.patternQuantize")));
            when = unit == 0   ? "  \xC2\xB7  switching at the next step"
                   : unit == 1 ? "  \xC2\xB7  switching at the next bar"
                               : "  \xC2\xB7  switching at the end of the pattern";
        }
        info2_.format("PATTERN %02d  \xC2\xB7  %d bar%s \xC2\xB7 %d steps%s", focusPattern_, bars, bars == 1 ? "" : "s",
                      len, when);
        dl.text(236, 476, Align::Left, TextStyleId::Body, p.text2, info2_.view());

        drawButtons(dl, ctx);
        // SCENE BPM selector and FILE.
        dl.fill(kSlot4, p.surface2, tk::radiusM);
        dl.text(kSlot4.x + 96, kSlot4.y + 18, Align::Centre, TextStyleId::Caption, p.text2, "SCENE BPM");
        dl.fill({kSlot4.x + 12, kSlot4.y + 32, 168, 36}, p.surface1, tk::radiusS);
        const float sceneBpmValue =
            shell_->values().spec("scene.bpm") != nullptr ? shell_->values().get("scene.bpm", sceneScope(focusScene_ - 1))
                                                          : 0.0f;
        if (sceneBpmValue > 0)
            bpm_.format("%.1f", static_cast<double>(sceneBpmValue));
        else
            bpm_.set("---");
        dl.text(kSlot4.x + 96, kSlot4.y + 50, Align::Centre, TextStyleId::BodyStrong, p.text2, bpm_.view());
        Button::draw(dl, ctx, kSlot5, {"FILE"});
    }

; void SceneManagerBody::rebuildOverview() const {
        const int scene = seqScene(), pattern = seqPattern();
        const auto key = revision() * 256u + static_cast<unsigned>(at(scene, pattern));
        if (key == overviewKey_)
            return;
        overviewKey_ = key;
        hits_.clear();
        const auto* pat = patternOf(scene, pattern);
        if (pat == nullptr)
            return;
        const int len = std::min(pat->length, base::kStepsPerPattern);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const bool loop = state_->tracks[static_cast<std::size_t>(t)].loopGlyph == "\xE2\x9F\xB2";
            const float ry = kRowY0 + static_cast<float>(t) * kRowH;
            const auto steps = pat->triggers[static_cast<std::size_t>(t)];
            const auto hasTrigger = [steps](int st) { return (steps >> st & 1u) != 0; };
            for (int st = 0; st < len; ++st)
            {
                if (! hasTrigger(st))
                    continue;
                float w = kStepW - 5;
                if (loop) // loops and long notes span to the next trigger (or the pattern end)
                {
                    int next = st + 1;
                    while (next < len && ! hasTrigger(next))
                        ++next;
                    w = static_cast<float>(next - st) * kStepW - 4;
                }
                hits_.push_back(
                    {{kGx + static_cast<float>(st) * kStepW + 2, ry + 4, w, 10}, static_cast<std::uint8_t>(t)});
            }
        }
    }

void SceneManagerBody::drawSeqTab(DrawList& dl, const UiContext& ctx) const {
        const auto& p = ctx.palette;
        const int scene = seqScene(), pattern = seqPattern();
        // Source label: a strip-tab-shaped trapezoid 216 × 24 (sloped right edge drawn in 2 lpx columns).
        dl.fill({224, 152, 200, 24}, p.surface2);
        for (int i = 0; i < 8; ++i)
            dl.fill({424 + 2 * static_cast<float>(i), 152 + 3 * static_cast<float>(i) + 1.5f, 2,
                     24 - 3 * static_cast<float>(i) - 1.5f},
                    p.surface2);
        line_.format("SCENE %02d \xC2\xB7 PATTERN %02d", scene + 1, pattern + 1);
        dl.text(236, 164, Align::Left, TextStyleId::Caption, p.text2, line_.view());
        dl.fill({224, 176, 1040, 336}, p.surface1, tk::radiusM);
        const int bars = seqBars();
        for (int bar = 0; bar < 4; ++bar)
        {
            const float bx = kGx + 240 * static_cast<float>(bar);
            const bool lit = bar < bars;
            dl.fill({bx, 180, 240, 28}, lit ? p.surface3 : p.surface2);
            for (int beat = 0; beat < 4; ++beat)
            {
                dl.text(bx + 60 * static_cast<float>(beat) + 6, 194, Align::Left, TextStyleId::Caption,
                        lit ? (beat == 0 ? p.text1 : p.text2) : p.text3, kBeatLabels[bar * 4 + beat]);
                const float lx = bx + 60 * static_cast<float>(beat);
                if (beat == 0)
                    dl.fill({lx - 1, 212, 2, 288}, p.borderStrong);
                else
                    dl.fill({lx - 0.5f, 212, 1, 288}, p.border);
            }
        }
        dl.fill({kGx + 960 - 1, 212, 2, 288}, p.borderStrong);
        for (int t = 1; t <= base::kTracks; ++t)
        {
            const float ry = kRowY0 + static_cast<float>(t - 1) * kRowH;
            const bool has = state_->tracks[static_cast<std::size_t>(t - 1)].hasContent;
            dl.fill({232, ry + 2, 32, 14}, has ? theme::trackColour(t) : theme::trackColour(t, true), 3);
            dl.text(248, ry + 9, Align::Centre, TextStyleId::Caption, has ? p.onAccent : p.text1, kNumbers[t - 1]);
            if (t % 2 == 0)
                dl.fill({kGx, ry, 960, kRowH}, theme::withOpacity(p.surface2, 0.35f));
        }
        rebuildOverview();
        for (const auto& h : hits_)
            dl.fill(h.r, theme::trackColour(h.track + 1), 2);
        for (int bar = bars; bar < 4; ++bar) // beyond the pattern length: 50 % bg over the rows
            dl.fill({kGx + 240 * static_cast<float>(bar), 212, 240, 288}, theme::withOpacity(p.bg, 0.5f));
        // Selection.
        const auto [start, len] = seqSelection();
        const float sx = kGx + 240 * static_cast<float>(start), sw = 240 * static_cast<float>(len);
        const float sy = seqAll() ? kRowY0 : kRowY0 + static_cast<float>(seqTrack()) * kRowH;
        const float sh = seqAll() ? base::kTracks * kRowH : kRowH;
        dl.stroke({sx - 1, sy - 1, sw + 2, sh + 2}, p.accent, 2, 3);
        dl.fill({sx + sw - 30, sy - 14, 30, 12}, p.accent, 3);
        dl.text(sx + sw - 15, sy - 8, Align::Centre, TextStyleId::Caption, p.onAccent, "\xE2\x80\xB9 \xE2\x80\xBA");
        drawButtons(dl, ctx);
    }

void SceneManagerBody::drawTrackTab(DrawList& dl, const UiContext& ctx) const {
        const auto& p = ctx.palette;
        caption(dl, ctx, 224, 312, 504, "SCENE");
        for (int n = 1; n <= base::kScenes; ++n)
            SceneKey::draw(dl, ctx, trackTabScene(n), sceneKeyModel(n, ctx.nowMs, true));
        caption(dl, ctx, 744, 168, 520, "TRACK");
        for (int t = 1; t <= base::kTracks; ++t)
        {
            const auto r = trackCell(t);
            const bool has = trackHasContent(t - 1);
            dl.fill(r, has ? theme::trackColour(padColour(*shell_, t)) : p.surface2, tk::radiusS);
            dl.text(r.x + 12, r.y + 16, Align::Left, TextStyleId::BodyStrong, has ? p.onAccent : p.text2,
                    kNumbers[t - 1]);
            if (t == chosenTrack_)
            {
                draw::focusRing(dl, p, r, tk::radiusS);
                dl.fill({r.x + 92, r.y + 44, 22, 20}, p.onAccent, tk::radiusXs);
                glyph::line(dl, r.x + 97, r.y + 54, r.x + 101, r.y + 58, 2, p.text1);
                glyph::line(dl, r.x + 101, r.y + 58, r.x + 109, r.y + 50, 2, p.text1);
            }
        }
        drawButtons(dl, ctx);
        // INCLUDE SEQUENCE: an LED toggle with a two-line label (kit led_toggle).
        const bool on = memory().includeSequence;
        dl.fill(kSlot5, p.surface2, tk::radiusS);
        dl.fill({kSlot5.x + 12, kSlot5.y + 7, kSlot5.w - 24, 4}, on ? p.accent : p.borderStrong, 2);
        dl.text(kSlot5.x + kSlot5.w / 2, kSlot5.y + kSlot5.h / 2 - 4, Align::Centre, TextStyleId::Label, p.text1,
                "INCLUDE");
        dl.text(kSlot5.x + kSlot5.w / 2, kSlot5.y + kSlot5.h / 2 + 12, Align::Centre, TextStyleId::Label, p.text1,
                "SEQUENCE");
    }
} // namespace scene_manager_detail
} // namespace gui::screens
