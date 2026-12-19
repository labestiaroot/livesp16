// FrameArea XY FX command/view wiring and registerFrameArea entry point.
#include "app/views/frame/FrameAreaInternal.h"

#include "app/EngineHost.h"
#include "app/views/Areas.h"
#include "app/views/frame/FrameParts.h"
#include "engine/fx/XyFx.h"

#include <algorithm>
#include <memory>

namespace app
{
namespace
{
using gui::UiCommand;

class XyFxCommand final : public edit::Command
{
public:
    enum class Field : int { Effect, X, Y, Hold, Latch, Mix, Strip, Output, Bypass };
    XyFxCommand(Field f, float value) noexcept : Command(edit::CommandKind::Other), field_(f), value_(value) {}
    std::string_view label() const override { return "XY FX"; }
    void apply(model::Project& p) override
    {
        switch (field_)
        {
        case Field::Effect:
            p.xyFx.effect = std::clamp(static_cast<int>(value_ + 0.5f), 0, engine::fxbank::kXyFxCount - 1);
            break;
        case Field::X: p.xyFx.x = std::clamp(value_, 0.0f, 1.0f); break;
        case Field::Y: p.xyFx.y = std::clamp(value_, 0.0f, 1.0f); break;
        case Field::Hold: p.xyFx.hold = value_ >= 0.5f; break;
        case Field::Latch: p.xyFx.latch = value_ >= 0.5f; break;
        case Field::Mix: p.xyFx.mix = std::clamp(value_, 0.0f, 1.0f); break;
        case Field::Strip: p.xyFx.stripEnabled = value_ >= 0.5f; break;
        case Field::Output: p.xyFx.output = std::clamp(static_cast<int>(value_ + 0.5f), 0, 15); break;
        case Field::Bypass:
            p.xyFx.bypassed = value_ >= 0.5f;
            p.xyFx.active = value_ < 0.5f;
            break;
        }
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& changes) const override
    {
        changes.add(edit::StructuralChange {edit::Structure::Project});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    Field field_;
    float value_;
};
} // namespace

void registerFrameXyFx(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::XyFx, [s] { return static_cast<const void*>(s->xyFxView()); });
    r.addCommand("xyfx.effect", [s](const UiCommand& c) {
        const int v = std::clamp(c.a, 0, engine::fxbank::kXyFxCount - 1);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Effect, static_cast<float>(v)));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, static_cast<float>(v), false,
                                            static_cast<int>(engine::fxbank::XyField::Effect));
        return true;
    });
    r.addCommand("xyfx.x", [s](const UiCommand& c) {
        const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::X, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::X));
        return true;
    });
    r.addCommand("xyfx.y", [s](const UiCommand& c) {
        const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Y, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Y));
        return true;
    });
    r.addCommand("xyfx.touch", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Touch));
        return true;
    });
    r.addCommand("xyfx.hold", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Hold, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Hold));
        return true;
    });
    r.addCommand("xyfx.latch", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Latch, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Latch));
        return true;
    });
    r.addCommand("xyfx.mix", [s](const UiCommand& c) {
        const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Mix, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v * 100.0f, false,
                                            static_cast<int>(engine::fxbank::XyField::Mix));
        return true;
    });
    r.addCommand("xyfx.strip", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Strip, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Strip));
        return true;
    });
    r.addCommand("xyfx.output", [s](const UiCommand& c) {
        const float v = static_cast<float>(std::clamp(c.a, 0, 15));
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Output, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Output));
        return true;
    });
    r.addCommand("xyfx.bypass", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Bypass, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Bypass));
        return true;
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
