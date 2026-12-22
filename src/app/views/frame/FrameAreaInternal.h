// Private internal header for FrameArea decomposition (FrameAfsAndRack, FrameState, FrameSceneManager,
// FrameMixerAndTransport, FrameXyFx).
#pragma once

#include "app/UiRouter.h"
#include "domain/Arrangement.h"
#include "domain/FrameOps.h"
#include "domain/InputBpm.h"
#include "domain/SceneOps.h"
#include "edit/CommandBus.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "model/Project.h"
#include "viewmodel/UiStateView.h"
#include "viewmodel/XyFxView.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace app
{
inline std::size_t frameAt(int i) noexcept
{
    return static_cast<std::size_t>(i);
}

class RackValues final : public gui::ParamSource
{
public:
    explicit RackValues(AppContext& c) noexcept;

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;

private:
    AppContext& c_;
    gui::ColumnSpec volSpec_{}, panSpec_{}, sendASpec_{}, sendBSpec_{}, sendAPreSpec_{}, sendBPreSpec_{};
};

class AfsValues final : public gui::ParamSource
{
public:
    explicit AfsValues(AppContext& c) noexcept : c_(c) {}
    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t) const override;
    void set(std::string_view key, std::uint16_t, float value) override;
    void frame();

private:
    int scene() const;
    AppContext& c_;
    std::map<std::string, float, std::less<>> memory_;
    bool loopSelected_ = false;
    std::optional<bool> lastLimiter_;
    std::optional<bool> lastMasterLimiter_;
    std::optional<int> lastInputLatency_;
};

struct FrameState
{
    explicit FrameState(AppContext& c);

    AppContext& ctx;

    domain::arrangement::RowClipboard rows;
    std::vector<gui::screens::ArrangerRow> arrangerRows;
    gui::screens::ArrangerView arranger;

    domain::scenes::Clipboard clip;
    std::array<gui::screens::SceneSlot, base::kScenes> slots{};
    gui::screens::SceneManagerView sceneManager;
    std::uint64_t cachedState = ~0ull;
    const model::Project* cachedProject = nullptr;
    std::uint64_t seenBlocks = 0;
    int requestedScene = -1, requestedPattern = -1; // a switch posted to the engine, not yet seen in its feed
    edit::Subscription opened;

    gui::screens::MixerView mixer;
    int busPage = 0;
    gui::screens::BpmQuantizeView bpm;
    viewmodel::XyFxView xyFx;
    std::unique_ptr<domain::InputBpm> inputBpm; // AUDIO INPUT BPM: made on the panel's first read
    double nowMs = 0;                           // the last UI frame's time
    double lastDspWarnToastMs = -1e9;
    int rememberedQuantize = domain::frame::kRecordQuantizeDefault;
    AfsValues afs;
    RackValues rackValues;

    viewmodel::SceneBpmPrompt bpmPrompt() const noexcept;
    void setBpmPrompt(const viewmodel::SceneBpmPrompt& p) noexcept;
    void clearBpmPrompt() noexcept;

    const model::Project& project() const;
    bool run(std::unique_ptr<edit::Command> c);
    std::pair<int, int> current() const;
    bool playing() const;

    bool queueDirect(int scene, int pattern, bool applyBpm);
    bool queue(int scene, int pattern);
    void follow();
    void opened_(const edit::ChangeSet& changes);
    void selectSaved();

    const gui::screens::ArrangerView* arrangerView();
    const gui::screens::SceneManagerView* sceneManagerView();
    const gui::screens::MixerView* mixerView();
    const gui::screens::BpmQuantizeView* bpmView();
    const viewmodel::XyFxView* xyFxView();
};

void registerFrameArranger(UiRouter& r, const std::shared_ptr<FrameState>& s);
void registerFrameSceneManager(UiRouter& r, const std::shared_ptr<FrameState>& s);
void registerFrameMixerAndTransport(UiRouter& r, const std::shared_ptr<FrameState>& s);
void registerFrameXyFx(UiRouter& r, const std::shared_ptr<FrameState>& s);
} // namespace app
