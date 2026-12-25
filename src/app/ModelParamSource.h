// The GUI's ParamSource over the document (plan §12.2): values by catalogue key read from the model, written through
// the CommandBus (so every knob turn is an undoable SetParam and reaches the engine through domain::EngineSync), step
// locks through SetStepLock on the current pattern. Keys outside the catalogue (machine settings, effect knobs) go to
// the fallback source when one is set (null: unknown here).
//
// GUI scope (UiState::trackScope): scene in bits 4–7, track in bits 0–3; a Scene or Project parameter ignores the
// bits it does not use. Message thread only.
#pragma once

#include "gui/core/ScreenHost.h"

#include <functional>
#include <utility>

namespace edit
{
class CommandBus;
}

namespace app
{
class ModelParamSource final : public gui::ParamSource
{
public:
    using ParamInterceptor = std::function<bool(std::string_view key, std::uint16_t scope)>;
    using PatternResolver = std::function<int(int scene)>;

    // `pattern` (0-based) = the pattern whose step locks the strip edits while a step is held: the UI's current one.
    explicit ModelParamSource(edit::CommandBus& bus, const int* pattern = nullptr) noexcept
        : bus_(bus), pattern_(pattern)
    {
    }
    ModelParamSource(edit::CommandBus& bus, PatternResolver patternForScene) noexcept
        : bus_(bus), pattern_(nullptr), patternForScene_(std::move(patternForScene))
    {
    }
    void setFallback(gui::ParamSource* f) noexcept { fallback_ = f; }
    void setParamInterceptor(ParamInterceptor fn) { interceptor_ = std::move(fn); }

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    std::uint64_t revision() const noexcept override;
    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override;
    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override;
    // Writes a parameter lock across every active bit (0..63) in `stepMask` inside a single atomic undo group.
    bool setLockMulti(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, float value) override;
    std::uint8_t lockModeOf(std::string_view key, std::uint16_t scope, int step) const override;
    bool cycleLockMode(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, bool allowRing,
                       std::uint8_t* outMode = nullptr) override;

private:
    bool resolvePatternIndex(int scene, int& outPattern) const noexcept;

    edit::CommandBus& bus_;
    const int* pattern_;
    PatternResolver patternForScene_;
    gui::ParamSource* fallback_ = nullptr;
    ParamInterceptor interceptor_;
};
} // namespace app
