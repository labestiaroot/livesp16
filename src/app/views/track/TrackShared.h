// What the Track area's parts share (app/views/TrackArea.cpp registers them): the app context, the UI's selection as
// 0-based indices, and the small session state the screens' commands set that the model does not keep (the shown
// bar, the step entry's trigger type). One per GUI; message thread only.
#pragma once

#include "app/UiRouter.h"
#include "gui/core/UiState.h"
#include "model/Enums.h"

#include "base/Limits.h"

#include <string>

namespace dsp
{
struct SampleBuffer;
}
namespace edit
{
class CommandBus;
}

namespace model
{
struct Project;
}

namespace app::track
{
class FxKeys;

struct Shared
{
    explicit Shared(AppContext& c) noexcept : ctx(c) {}
    AppContext& ctx;

    // The selection (0-based); without a shell: scene / pattern of the project, track 0.
    int scene() const noexcept;
    int pattern() const noexcept;
    int track() const noexcept;
    edit::CommandBus& bus() const noexcept { return *ctx.bus; }
    const model::Project& project() const noexcept;
    // The transport's step in the current pattern (1–length) while it plays the current scene / pattern, else 0;
    // `fraction` = the position inside that step.
    int playStep(int length, float* fraction = nullptr) const noexcept;
    // The buffer track `track` (0-based) of the current scene plays now (null: no library, nothing loaded yet).
    const dsp::SampleBuffer* buffer(int track) const noexcept;
    // A toast on the shell (none in tests without one).
    void toast(std::string_view text) const;
    // The screen saver has blanked the screen (nothing drawn is seen: a plug-in's canvas need not render).
    bool screenBlank() const noexcept;

    // The effects' key layer (set by registerEffects): MOTION and LFO name FX knobs with it.
    const FxKeys* fx = nullptr;
};

// Area parts (one file each under app/views/track/).
void registerSequence(UiRouter&, Shared&);
void registerEffects(UiRouter&, Shared&);
void registerPlugins(UiRouter&, Shared&);
void registerPluginPage(UiRouter&, Shared&); // the PLUGIN page and a PLUGIN track's encoders (PluginPage.cpp)
void registerBrowse(UiRouter&, Shared&);
void registerMotion(UiRouter&, Shared&);
void registerSlices(UiRouter&, Shared&);
void registerLfo(UiRouter&, Shared&);
void registerTrackMisc(UiRouter&, Shared&); // samples, midi.outChannels
void registerSampleEdit(UiRouter&, Shared&);
void registerSampling(UiRouter&, Shared&);
} // namespace app::track
