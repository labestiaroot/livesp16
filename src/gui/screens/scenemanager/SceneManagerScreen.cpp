#include "SceneManagerInternal.h"

namespace gui::screens
{
namespace scene_manager_detail
{

using Memory = gui::UiSessionMemory::SceneManager; Memory& SceneManagerBody::memory() const noexcept { return state_->sessionMemory.sceneManager; }

SceneManagerBody::SceneManagerBody(const BodyArgs& a) : shell_(a.host), state_(a.host != nullptr ? &a.host->state() : nullptr) {
        if (state_ != nullptr)
        {
            focusScene_ = state_->scene;
            focusPattern_ = state_->pattern;
        }
        hits_.reserve(1024);
    }

SceneManagerBody::~SceneManagerBody() {
        if (shell_ != nullptr)
            shell_->bindStrip(nullptr);
    }

RectF SceneManagerBody::bounds() const noexcept { return {16, L::contentTop, 1248, L::contentH}; }

void SceneManagerBody::build(DrawList& dl, const UiContext& ctx) const {
        const_cast<SceneManagerBody*>(this)->sync();
        switch (memory().tab)
        {
        case 0:
            drawPatternTab(dl, ctx);
            break;
        case 1:
            drawSeqTab(dl, ctx);
            break;
        default:
            drawTrackTab(dl, ctx);
            break;
        }
    }

bool SceneManagerBody::dirty(double) const { return pending().first > 0; }

const SceneManagerView* SceneManagerBody::view() const {
        return shell_ != nullptr ? shell_->viewAs<SceneManagerView>("sceneManager") : nullptr;
    }

const SceneSlot* SceneManagerBody::slot(int scene0) const {
        const auto* v = view();
        return v != nullptr && scene0 >= 0 && scene0 < static_cast<int>(v->scenes.size())
                   ? &v->scenes[static_cast<std::size_t>(scene0)]
                   : nullptr;
    }

const ScenePattern* SceneManagerBody::patternOf(int scene0, int pattern0) const {
        const auto* sc = slot(scene0);
        return sc != nullptr ? &sc->patterns[static_cast<std::size_t>(pattern0 & kLastPattern)] : nullptr;
    }

int SceneManagerBody::patternLength(int scene0, int pattern0) const {
        const auto* pt = patternOf(scene0, pattern0);
        return pt != nullptr ? pt->length : kStepsPerBar;
    }

bool SceneManagerBody::sceneHasContent(int scene0) const {
        const auto* sc = slot(scene0);
        return sc != nullptr && sc->hasContent;
    }

bool SceneManagerBody::patternHasContent(int scene0, int pattern0) const {
        const auto* pt = patternOf(scene0, pattern0);
        return pt != nullptr && pt->hasContent;
    }

bool SceneManagerBody::trackHasTriggers(int scene0, int pattern0, int track0) const {
        const auto* pt = patternOf(scene0, pattern0);
        return pt != nullptr && pt->triggers[static_cast<std::size_t>(track0 & (base::kTracks - 1))] != 0;
    }

std::string_view SceneManagerBody::sceneName(int scene0) const {
        const auto* sc = slot(scene0);
        return sc != nullptr ? sc->name : std::string_view {};
    }

std::uint32_t SceneManagerBody::revision() const {
        const auto* v = view();
        return v != nullptr ? v->revision : 0;
    }

std::pair<int, int> SceneManagerBody::pending() const {
        const auto* v = view();
        if (v != nullptr && v->pendingPattern >= 0)
            return {(v->pendingScene >= 0 ? v->pendingScene : state_->scene - 1) + 1, v->pendingPattern + 1};
        return pending_;
    }

bool SceneManagerBody::queued() const {
        const auto* v = view();
        return state_->playing && v != nullptr && v->queueHandled;
    }

std::array<bool, 3> SceneManagerBody::buttons() const {
        const auto kind = memory().clip.kind;
        switch (memory().tab)
        {
        case 0:
            return {true, kind == (level_ == 0 ? Clipboard::Kind::Scene : Clipboard::Kind::Pattern), true};
        case 1:
            return {true, kind == Clipboard::Kind::Sequence, true};
        default:
            return {chosenTrack_ > 0, chosenTrack_ > 0 && kind == Clipboard::Kind::Track, chosenTrack_ > 0};
        }
    }

void SceneManagerBody::apply(const UiCommand& c, std::string_view text) {
        if (shell_->command(c))
            toast(*shell_, text);
    }

float SceneManagerBody::param(std::string_view id) const {
        return shell_->values().spec(id) != nullptr ? shell_->values().get(id, 0) : 0.0f;
    }

void SceneManagerBody::setParam(std::string_view id, float v) {
        if (shell_->values().spec(id) != nullptr)
            shell_->values().set(id, 0, v);
    }

int SceneManagerBody::at(int scene0, int pattern0) noexcept { return scene0 * base::kPatterns + pattern0; }

int SceneManagerBody::seqScene() const { return static_cast<int>(std::lround(param("sceneManager.seq.scene"))); }

int SceneManagerBody::seqPattern() const { return static_cast<int>(std::lround(param("sceneManager.seq.pattern"))); }

bool SceneManagerBody::seqAll() const { return std::lround(param("sceneManager.seq.trackMode")) != 0; }

int SceneManagerBody::seqTrack() const { return static_cast<int>(std::lround(param("sceneManager.seq.track"))); }

int SceneManagerBody::seqBars() const {
        return std::max(1, (patternLength(seqScene(), seqPattern()) + kStepsPerBar - 1) / kStepsPerBar);
    }

std::pair<int, int> SceneManagerBody::seqSelection() const {
        const int bars = seqBars();
        const int start = std::clamp(seqStartBar_, 0, bars - 1);
        const int len =
            std::clamp(static_cast<int>(std::lround(param("sceneManager.seq.barLength"))) + 1, 1, bars - start);
        return {start, len};
    }

void SceneManagerBody::sync() {
        if (shell_ == nullptr || state_ == nullptr)
            return;
        const int tab = memory().tab;
        const StripSpec* want = tab == 0   ? &kPatternStrips[(focusScene_ - 1) & kLastScene]
                                : tab == 1 ? &kSeqStrip
                                           : &kTrackStrip;
        if (want != boundStrip_)
        {
            shell_->bindStrip(nullptr); // the shell re-reads a strip only when its pointer changes
            shell_->bindStrip(want);
            boundStrip_ = want;
        }
        // A local pending switch is done once the app reports the new current scene / pattern.
        if (pending_.first > 0 && state_->scene == pending_.first && state_->pattern == pending_.second)
            pending_ = {0, 0};
        if (tab == 1 && ! seqAll())
            if (const int t = state_->selectedTrack - 1; t != seqTrack())
                setParam("sceneManager.seq.track", static_cast<float>(t)); // TRACK = CURRENT follows the selection
        if (tab == 2 && overviewRevision_ != revision() + 1000u * static_cast<unsigned>(focusScene_))
            trackContent();
    }

void SceneManagerBody::stripColumn(int column0, ParamColumnModel& c) const {
        if (memory().tab != 0 || c.spec == nullptr || shell_ == nullptr)
            return;
        if (column0 == kNameColumn)
        {
            const auto name = sceneName(focusScene_ - 1);
            c.valueText = name.empty() ? std::string_view("---") : name;
            c.value = 0;
        }
        else if (column0 == kColourColumn)
        {
            const int colour = sceneColourIndex(*shell_, focusScene_ - 1);
            colourText_.format("#%02d", colour + 1);
            c.valueText = colourText_.view();
            c.value = static_cast<float>(colour);
            c.stepped = true;
        }
    }

bool SceneManagerBody::stripTurn(int column0, const ColumnSpec&, int detents, bool) {
        if (memory().tab != 0 || shell_ == nullptr)
            return false;
        if (column0 == kNameColumn)
        {
            askName(); // turning NAME opens the name dialog
            return true;
        }
        if (column0 != kColourColumn)
            return false;
        if (shell_->values().spec("scene.colour") != nullptr)
            shell_->values().set("scene.colour", sceneScope(focusScene_ - 1),
                                 static_cast<float>(std::clamp(sceneColourIndex(*shell_, focusScene_ - 1) + detents, 0,
                                                               kLastScene)));
        return true;
    }

bool SceneManagerBody::railActivate(int index, const RailItemSpec&, float, float) {
        setTab(std::clamp(index, 0, 2)); // tabs act on the first tap
        return true;
    }

bool SceneManagerBody::railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl, const UiContext& ctx) const {
        const auto& p = ctx.palette;
        const auto r = kTab(index);
        const bool sel = index == memory().tab;
        dl.fill(r, sel ? p.accentWeak : p.surface2, tk::radiusM);
        if (sel)
            dl.fill({r.x, r.y + 16, 3, 70}, p.accent, 1);
        dl.text(r.x + r.w / 2, r.y + 52, Align::Centre, TextStyleId::Label, sel ? p.text1 : p.text2, item.label);
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
        return true;
    }

bool SceneManagerBody::railFocusEnter(int) { return true; }

void SceneManagerBody::file() {
        ListRequest r;
        r.title = "FILE";
        r.items = {{"EXPORT SCENE\xE2\x80\xA6", {}, {}, 0, false},
                   {"IMPORT SCENE\xE2\x80\xA6", {}, {}, 1, false}}; // P2
        shell_->showList(std::move(r));
    }

void SceneManagerBody::askName() {
        const int scene = focusScene_ - 1;
        DialogRequest r;
        r.title = "SCENE NAME";
        char prompt[32];
        std::snprintf(prompt, sizeof prompt, "Name of scene %02d:", focusScene_);
        r.prompt = prompt;
        r.text = std::string(sceneName(scene));
        r.hint = "1\xE2\x80\x93"
                 "32 characters";
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"OK", ButtonStyle::Primary}};
        r.validate = [](std::string_view t) -> std::string
        { return t.size() > 32 ? "At most 32 characters" : std::string(); };
        r.onResult = [h = shell_, scene](int button, std::string_view text)
        {
            const auto* v = h->viewAs<SceneManagerView>("sceneManager");
            if (button == 1 && v != nullptr && v->setName)
                v->setName(scene, text);
        };
        shell_->showDialog(std::move(r));
    }

bool SceneManagerBody::blinkOn(double nowMs) const { return std::fmod(nowMs, 500.0) < 250.0; }

SceneKeyModel SceneManagerBody::sceneKeyModel(int n, double nowMs, bool trackTab) const {
        const auto pend = pending();
        SceneKeyModel k;
        k.index = n;
        k.colour = sceneColour(*shell_, n - 1);
        k.current = n == state_->scene;
        k.hasContent = sceneHasContent(n - 1);
        k.pending = pend.first == n && pend.first != state_->scene && blinkOn(nowMs);
        k.copied = memory().clip.kind == Clipboard::Kind::Scene && memory().clip.scene == n - 1;
        k.focused = trackTab ? n == focusScene_ : level_ == 0 && n == focusScene_;
        k.trail = ! trackTab && level_ == 1 && n == focusScene_;
        return k;
    }

SceneKeyModel SceneManagerBody::patternKeyModel(int n, double nowMs) const {
        const auto pend = pending();
        SceneKeyModel k;
        k.index = n;
        k.colour = sceneColour(*shell_, focusScene_ - 1);
        k.current = focusScene_ == state_->scene && n == state_->pattern;
        k.hasContent = patternHasContent(focusScene_ - 1, n - 1);
        k.pending = pend.first == focusScene_ && pend.second == n && blinkOn(nowMs);
        k.copied = memory().clip.kind == Clipboard::Kind::Pattern && memory().clip.scene == focusScene_ - 1 &&
                   memory().clip.pattern == n - 1;
        k.focused = level_ == 1 && n == focusPattern_;
        return k;
    }

void SceneManagerBody::trackContent() {
        trackMask_ = 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            bool has = focusScene_ == state_->scene && state_->tracks[static_cast<std::size_t>(t)].hasContent;
            for (int pt = 0; pt < base::kPatterns && ! has; ++pt)
                has = trackHasTriggers(focusScene_ - 1, pt, t);
            if (has)
                trackMask_ = static_cast<std::uint16_t>(trackMask_ | 1u << t);
        }
        overviewRevision_ = revision() + 1000u * static_cast<unsigned>(focusScene_);
    }

bool SceneManagerBody::trackHasContent(int track0) const { return (trackMask_ >> track0 & 1u) != 0; }
} // namespace scene_manager_detail

std::unique_ptr<Widget> makeSceneManager(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<scene_manager_detail::SceneManagerBody>(a);
}

void registerSceneManager(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SceneManager", &makeSceneManager);
    screens.add(ScreenSpec {.id = "sceneManager",
                            .title = "SCENE MANAGER",
                            .parent = "home",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::Menu,
                            .rail = scene_manager_detail::kTabs,
                            .bodyComponent = "SceneManager",
                            .strip = scene_manager_detail::kPatternStrips[0]});
}
} // namespace gui::screens