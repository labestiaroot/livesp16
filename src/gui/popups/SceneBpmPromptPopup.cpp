// Confirmation popup for scene.bpmPolicy == ASK (SCN-004/SCN-005): asks whether to apply the target scene's BPM
// when switching scenes. Dispatches scene.bpmPrompt.apply, scene.bpmPrompt.ignore, or scene.bpmPrompt.cancel.
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/Popups.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Message.h"

#include <cstdio>
#include <memory>
#include <string>

namespace gui::popups
{
namespace
{
std::unique_ptr<PopupWidget> makeSceneBpmPrompt(const PopupSpec&, ScreenHost& h)
{
    const auto p = h.state().sceneBpmPrompt;
    MessageRequest r;
    r.icon = glyph::Kind::Info;
    r.title = "SCENE BPM";
    if (p.scene >= 0 && p.scene < base::kScenes && p.bpm > 0.0f)
    {
        char line[96];
        std::snprintf(line, sizeof line, "Apply SCENE %02d BPM (%.1f)?", static_cast<int>(p.scene) + 1,
                      static_cast<double>(p.bpm));
        r.lines = {line, "IGNORE switches scene and keeps the current BPM."};
    }
    else
    {
        r.lines = {"Apply the target scene's BPM?", "IGNORE switches scene and keeps the current BPM."};
    }
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"IGNORE", ButtonStyle::Plain}, {"APPLY", ButtonStyle::Primary}};
    r.defaultButton = 2;
    r.cancelButton = 0;
    r.onResult = [&h](int button)
    {
        const char* cmd = button == 2 ? "scene.bpmPrompt.apply"
                                      : (button == 1 ? "scene.bpmPrompt.ignore" : "scene.bpmPrompt.cancel");
        if (! h.command({cmd}))
            h.state().sceneBpmPrompt = {};
    };
    return std::make_unique<Message>(std::move(r));
}
} // namespace

void registerSceneBpmPromptPopup(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Message,
           .id = "scene.bpmPrompt",
           .title = "SCENE BPM",
           .create = &makeSceneBpmPrompt});
}
} // namespace gui::popups
