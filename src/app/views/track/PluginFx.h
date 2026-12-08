// The PLUGIN FX slots on the effect pages (freesp16 PR #16's FX panel for a plug-in; plan §10.2), over
// app/PluginHost's FX slots (plugin::host::PluginFxSlots, engine::fxbank slot order):
//   view "fx.pluginSelect"   SELECT EFFECT PLUGIN: the effect-capable plug-ins of the last scan (an audio effect with a
//                            1–2 channel main input and an output, declaring the audio-effect feature), A→Z, and each
//                            slot's (asking for it starts the first scan)
//   command fx.pluginSelect  a = FxSlot, b = scope, c = the index (−1 NONE) → domain::selectFxPlugin (one undo step)
//   view "fx.plugin"         gui/screens/effects/FxPluginView.h: per slot of the selected track the plug-in's name,
//                            loaded, screen, editor, page, its PRESETS source (app/PluginPresets over
//                            PluginHost::presetFxSlot: the tracks' library); the open EDITOR's pixels
//   commands fx.plugin.page / .editor / .touch / .selector (gui/screens/effects/Commands.md)
//   keys "<slot>.plugin.c1" … "c6" a parameter layer: slots 1–6 of the live plug-in's current remote-control page
//                            (RemoteControls): name, range, stepped, the plug-in's value text; a value set is the
//                            encoder's turn of the difference (one gesture, ended after a pause), never a jump
// The editor's screen is rendered by a frame hook while it is open, and closed there once no effect page shows it
// (another screen, another scene, another track for an insert; SEND and MASTER belong to no track, so theirs stays
// open and shown across a track change); one EDITOR is open at a time. A preset load replaces
// the slot's instance: the EDITOR opens on the new one. Message thread.
#pragma once

#include "app/PluginPresets.h"
#include "domain/ModelSlots.h"

#include "gui/core/ScreenHost.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxPluginView.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
class PluginScreen;
class RemoteControls;
class Instance;
} // namespace plugin::clap

namespace app
{
class UiRouter;
}

namespace app::track
{
struct Shared;

class PluginFx final : public gui::ParamSource
{
public:
    explicit PluginFx(Shared& shared);
    void registerWith(UiRouter& r); // the views, commands, the frame hook and this key layer

    // The six knob keys of PLUGIN slot `slot` (FxSlot order) of the selected track: its page's slots 1–5 and `mixKey`,
    // or slots 1–6 while its EDITOR is open.
    void columns(int slot, std::string_view mixKey, std::array<std::string_view, 6>& out) const;
    std::uint32_t changes(int slot) const; // what columns() and the knobs' specs depend on (fx.slots' change hash)
    // DeviceView / unified 174-slot chain support:
    void chainColumns(const domain::ChainAddress& addr, int scene, std::string_view mixKey,
                      std::array<std::string_view, 6>& out) const;
    std::uint32_t chainChanges(const domain::ChainAddress& addr, int scene) const;
    bool chooseChain(int scene, const domain::ChainAddress& addr, int pluginIndex);
    // The presets of PLUGIN slot `slot`'s plug-in (FxSlot order; null: no plug-in host).
    gui::PresetSource* presets(int slot);
    gui::PresetSource* devicePresets();

    struct DeviceContext
    {
        bool valid = false;
        int scene = 0;
        domain::ChainAddress addr {};
    };
    using DeviceContextFn = std::function<DeviceContext()>;
    void setDeviceContext(DeviceContextFn fn) { deviceContext_ = std::move(fn); }

    // gui::ParamSource ("<slot>.plugin.c<n>")
    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;

    struct Key // one knob key's column (stable address: the format context)
    {
        gui::ColumnSpec spec;
        std::string label;
        const PluginFx* owner = nullptr;
        int slot = 0, control = 0;
    };

private:
    struct Live // a slot's live handles (null: not live)
    {
        plugin::clap::RemoteControls* controls = nullptr;
        plugin::clap::PluginScreen* screen = nullptr;
        plugin::clap::Instance* instance = nullptr;
        std::uint64_t generation = 0;
    };
    Live live(int slot, int scene, int track) const;
    Live liveEngineSlot(int scene, int engineSlot) const;
    Live liveForKey(int slotIndex) const;
    static int slotIndexFor(const domain::ChainAddress& addr) noexcept;
    static bool parse(std::string_view key, int& slot, int& control) noexcept;
    static int formatControl(const void* ctx, float v, char* buf, int size) noexcept; // ctx = a Key

    const gui::popups::FxPluginSelectView* fillSelect();
    bool choose(const gui::UiCommand& c);
    const gui::screens::FxPluginView* fillView();
    bool editor(const gui::UiCommand& c);
    bool deviceEditor(const gui::UiCommand& c);
    bool page(const gui::UiCommand& c);
    bool devicePage(const gui::UiCommand& c);
    bool touch(const gui::UiCommand& c);
    bool selector(const gui::UiCommand& c);
    void frame(double nowMs);
    void closeEditor();
    bool editorOpen() const;
    bool editorOf(int slot, int scene, int track) const; // the open EDITOR is this slot's (a bus slot's: any track)
    bool editorOfEngine(int scene, int engineSlot) const;

    Shared& sh_;
    DeviceContextFn deviceContext_;
    mutable std::map<std::string, Key, std::less<>> keys_;
    // SELECT EFFECT PLUGIN
    struct Owned
    {
        std::string id, name, vendor, path;
    };
    std::uint64_t generation_ = ~std::uint64_t{0};
    std::vector<Owned> owned_;
    std::vector<gui::popups::FxPluginChoice> choices_;
    gui::popups::FxPluginSelectView select_;
    // fx.plugin
    gui::screens::FxPluginView view_;
    std::array<std::string, 4> names_, pages_;
    std::string deviceName_, devicePage_;
    std::array<std::unique_ptr<PresetSource>, 4> presets_; // per FxSlot, made with the host
    std::unique_ptr<PresetSource> devicePreset_;
    // The open EDITOR's image: a serial of its own, and the rectangles its last render changed.
    std::uint64_t imageSerial_ = 0;
    std::vector<gui::ImageRect> imageDirty_;
    // The open EDITOR (scene −1 = none).
    struct Editor
    {
        int scene = -1, track = 0, slot = 0, engineSlot = -1;
        std::uint64_t generation = 0;
    };
    Editor editor_;
};
} // namespace app::track
