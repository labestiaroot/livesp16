// FrameArea XY FX command/view wiring and registerFrameArea entry point.
#include "app/views/frame/FrameAreaInternal.h"

#include "app/EngineHost.h"
#include "app/views/Areas.h"
#include "app/views/frame/FrameParts.h"
#include "base/XyTracks.h"
#include "domain/ModEdits.h"
#include "engine/fx/XyFx.h"
#include "gui/core/CommandIds.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace app
{
namespace
{
using gui::UiCommand;

class XyFxCommand final : public edit::Command
{
public:
    enum class Field : int
    {
        Effect,
        X,
        Y,
        Hold,
        Latch,
        Mix,
        Strip,
        Output,
        Bypass,
        XParam,
        YParam,
        Release,
        Option,
        Reverse,
        Limiter,
        Tracks,
        LooperSpeed
    };
    XyFxCommand(Field f, float value, int index = 0) noexcept
        : Command(edit::CommandKind::Other), field_(f), value_(value), index_(index)
    {
    }
    std::string_view label() const override { return "XY FX"; }
    void apply(model::Project& p) override
    {
        switch (field_)
        {
        case Field::Effect:
            p.xyFx.effect = std::clamp(static_cast<int>(value_ + 0.5f), 0, engine::fxbank::kXyFxCount - 1);
            break;
        case Field::X:
            p.xyFx.x = std::clamp(value_, 0.0f, 1.0f);
            break;
        case Field::Y:
            p.xyFx.y = std::clamp(value_, 0.0f, 1.0f);
            break;
        case Field::Hold:
            p.xyFx.hold = value_ >= 0.5f;
            break;
        case Field::Latch:
            p.xyFx.latch = value_ >= 0.5f;
            break;
        case Field::Mix:
            p.xyFx.mix = std::clamp(value_, 0.0f, 1.0f);
            break;
        case Field::Strip:
            p.xyFx.stripEnabled = value_ >= 0.5f;
            break;
        case Field::Output:
            p.xyFx.output = std::clamp(static_cast<int>(value_ + 0.5f), 0, 15);
            break;
        case Field::Bypass:
            p.xyFx.bypassed = value_ >= 0.5f;
            p.xyFx.active = value_ < 0.5f;
            break;
        case Field::XParam:
            p.xyFx.xParam =
                std::clamp(static_cast<int>(value_ + 0.5f), engine::fxbank::kXyAxisOff, engine::fxbank::kXyKnobs - 1);
            break;
        case Field::YParam:
            p.xyFx.yParam =
                std::clamp(static_cast<int>(value_ + 0.5f), engine::fxbank::kXyAxisOff, engine::fxbank::kXyKnobs - 1);
            break;
        case Field::Release:
            p.xyFx.release = std::clamp(value_, 0.0f, engine::fxbank::kXyReleaseMaxMs);
            break;
        case Field::Option:
            p.xyFx.option = static_cast<int>(value_ + 0.5f);
            p.xyFx.optionIndex = std::clamp(index_, 0, engine::fxbank::XyFx::kOptions - 1);
            break;
        case Field::Reverse:
            p.xyFx.reverse = value_ >= 0.5f;
            break;
        case Field::Limiter:
            p.xyFx.limiter = value_ >= 0.5f;
            break;
        case Field::Tracks:
            p.xyFx.tracks = std::clamp(static_cast<int>(value_ + 0.5f), base::xy::kGroupB, base::xy::kAllTracks);
            break;
        case Field::LooperSpeed:
            if (p.xyFx.xParam == engine::fxbank::kLooperSpeed)
                p.xyFx.x = std::clamp(value_, 0.0f, 1.0f);
            else
            {
                p.xyFx.yParam = engine::fxbank::kLooperSpeed;
                p.xyFx.y = std::clamp(value_, 0.0f, 1.0f);
            }
            break;
        }
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& changes) const override
    {
        changes.add(edit::StructuralChange{edit::Structure::Ribbon, base::Scope::project(), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    Field field_;
    float value_;
    int index_;
};

void sendXy(FrameState& s, engine::fxbank::XyField field, float value, int b = 0)
{
    if (s.ctx.engine != nullptr)
        s.ctx.engine->bridge().control(engine::bridge::ControlId::Xy, value, false, static_cast<int>(field), b);
}
} // namespace

void registerFrameXyFx(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::XyFx, [s] { return static_cast<const void*>(s->xyFxView()); });
    r.addCommand("xyfx.effect",
                 [s](const UiCommand& c)
                 {
                     const int v = std::clamp(c.a, 0, engine::fxbank::kXyFxCount - 1);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Effect, static_cast<float>(v)));
                     sendXy(*s, engine::fxbank::XyField::Effect, static_cast<float>(v));
                     return true;
                 });
    r.addCommand("xyfx.x",
                 [s](const UiCommand& c)
                 {
                     const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::X, v));
                     sendXy(*s, engine::fxbank::XyField::X, v);
                     return true;
                 });
    r.addCommand("xyfx.y",
                 [s](const UiCommand& c)
                 {
                     const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Y, v));
                     sendXy(*s, engine::fxbank::XyField::Y, v);
                     return true;
                 });
    r.addCommand("xyfx.touch",
                 [s](const UiCommand& c)
                 {
                     sendXy(*s, engine::fxbank::XyField::Touch, c.a != 0 ? 1.0f : 0.0f);
                     return true;
                 });
    r.addCommand("xyfx.hold",
                 [s](const UiCommand& c)
                 {
                     const float v = c.a != 0 ? 1.0f : 0.0f;
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Hold, v));
                     sendXy(*s, engine::fxbank::XyField::Hold, v);
                     return true;
                 });
    r.addCommand("xyfx.latch",
                 [s](const UiCommand& c)
                 {
                     const float v = c.a != 0 ? 1.0f : 0.0f;
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Latch, v));
                     sendXy(*s, engine::fxbank::XyField::Latch, v);
                     return true;
                 });
    r.addCommand("xyfx.mix",
                 [s](const UiCommand& c)
                 {
                     const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Mix, v));
                     sendXy(*s, engine::fxbank::XyField::Mix, v * 100.0f);
                     return true;
                 });
    r.addCommand("xyfx.strip",
                 [s](const UiCommand& c)
                 {
                     const float v = c.a != 0 ? 1.0f : 0.0f;
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Strip, v));
                     sendXy(*s, engine::fxbank::XyField::Strip, v);
                     return true;
                 });
    r.addCommand("xyfx.output",
                 [s](const UiCommand& c)
                 {
                     const int v = std::clamp(c.a, 0, 15);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Output, static_cast<float>(v)));
                     sendXy(*s, engine::fxbank::XyField::Output, static_cast<float>(v));
                     return true;
                 });
    r.addCommand("xyfx.bypass",
                 [s](const UiCommand& c)
                 {
                     const float v = c.a != 0 ? 1.0f : 0.0f;
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Bypass, v));
                     sendXy(*s, engine::fxbank::XyField::Bypass, v);
                     return true;
                 });
    r.addCommand("xyfx.xParam",
                 [s](const UiCommand& c)
                 {
                     const int v = std::clamp(c.a, engine::fxbank::kXyAxisOff, engine::fxbank::kXyKnobs - 1);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::XParam, static_cast<float>(v)));
                     sendXy(*s, engine::fxbank::XyField::XParam, static_cast<float>(v));
                     return true;
                 });
    r.addCommand("xyfx.yParam",
                 [s](const UiCommand& c)
                 {
                     const int v = std::clamp(c.a, engine::fxbank::kXyAxisOff, engine::fxbank::kXyKnobs - 1);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::YParam, static_cast<float>(v)));
                     sendXy(*s, engine::fxbank::XyField::YParam, static_cast<float>(v));
                     return true;
                 });
    r.addCommand("xyfx.release",
                 [s](const UiCommand& c)
                 {
                     const float v = std::clamp(static_cast<float>(c.a), 0.0f, engine::fxbank::kXyReleaseMaxMs);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Release, v));
                     sendXy(*s, engine::fxbank::XyField::Release, v);
                     return true;
                 });
    r.addCommand("xyfx.option",
                 [s](const UiCommand& c)
                 {
                     const int index = std::clamp(c.b, 0, engine::fxbank::XyFx::kOptions - 1);
                     const int effect = std::clamp(s->project().xyFx.effect, 0, engine::fxbank::kXyFxCount - 1);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Option, static_cast<float>(c.a), index));
                     sendXy(*s, engine::fxbank::XyField::Option, static_cast<float>(c.a),
                            effect * engine::fxbank::XyFx::kOptions + index);
                     return true;
                 });
    r.addCommand("xyfx.reverse",
                 [s](const UiCommand& c)
                 {
                     const float v = c.a != 0 ? 1.0f : 0.0f;
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Reverse, v));
                     sendXy(*s, engine::fxbank::XyField::Reverse, v);
                     return true;
                 });
    r.addCommand("xyfx.limiter",
                 [s](const UiCommand& c)
                 {
                     const float v = c.a != 0 ? 1.0f : 0.0f;
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Limiter, v));
                     sendXy(*s, engine::fxbank::XyField::Limiter, v);
                     return true;
                 });
    r.addCommand("xyfx.tracks",
                 [s](const UiCommand& c)
                 {
                     const int v = std::clamp(c.a, base::xy::kGroupB, base::xy::kAllTracks);
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Tracks, static_cast<float>(v)));
                     sendXy(*s, engine::fxbank::XyField::Tracks, static_cast<float>(v));
                     return true;
                 });
    r.addCommand("xyfx.looperSpeed",
                 [s](const UiCommand& c)
                 {
                     const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
                     const bool onX = s->project().xyFx.xParam == engine::fxbank::kLooperSpeed;
                     if (! onX && s->project().xyFx.yParam != engine::fxbank::kLooperSpeed)
                     {
                         s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::YParam,
                                                              static_cast<float>(engine::fxbank::kLooperSpeed)));
                         sendXy(*s, engine::fxbank::XyField::YParam, static_cast<float>(engine::fxbank::kLooperSpeed));
                     }
                     s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::LooperSpeed, v));
                     sendXy(*s, onX ? engine::fxbank::XyField::X : engine::fxbank::XyField::Y, v);
                     return true;
                 });
    r.addCommand(gui::cmd::kXyFxSetTargetRack,
                 [s](const UiCommand& c)
                 {
                     const int clamped = std::clamp(c.a, -1, base::kRacks - 1);
                     const bool changed = domain::setXyFxTargetRack(*s->ctx.bus, clamped);
                     if (changed)
                         sendXy(*s, engine::fxbank::XyField::TargetRack, static_cast<float>(clamped));
                     return changed;
                 });
}

void registerFrameArea(UiRouter& router, AppContext& context)
{
    if (context.bus == nullptr)
        return;
    auto state = std::make_shared<FrameState>(context);
    registerFrameArranger(router, state);
    registerFrameSceneManager(router, state);
    registerFrameMixerAndTransport(router, state);
    frame::registerProjectViews(router, context);
    frame::registerRenderViews(router, context);
    registerFrameXyFx(router, state);
}
} // namespace app
