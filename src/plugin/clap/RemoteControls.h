// The six encoders on a PLUGIN track (plan §10.2): the CLAP remote-controls extension's pages of 8 (encoders 1–6 =
// slots 1–6, SHIFT + encoders 1–2 = slots 7–8), or, for a plug-in without it, the host's own pages of six over its
// automatable, visible, writable parameters. Turning an encoder edits the parameter as one gesture that ends after
// a short pause. Main thread only.
#pragma once

#include "plugin/clap/Instance.h"

#include "base/Limits.h"

#include <clap/ext/params.h>
#include <clap/ext/remote-controls.h>

#include <array>
#include <string>
#include <vector>

namespace plugin::clap
{
struct ControlPage
{
    std::string section, name;
    clap_id pageId = CLAP_INVALID_ID;
    std::array<clap_id, CLAP_REMOTE_CONTROLS_COUNT> params {}; // CLAP_INVALID_ID = an empty slot
    bool forPreset = false;
};

class RemoteControls
{
public:
    static constexpr int kSlots = CLAP_REMOTE_CONTROLS_COUNT;
    static constexpr std::uint32_t kGestureEndMs = 400; // an encoder pause this long ends its edit gesture
    static constexpr int kDetentsPerRange = 100;        // a continuous parameter's range in coarse detents
    static constexpr int kFineFactor = 10;              // fine turns (SHIFT on a slot that has no SHIFT page)

    explicit RemoteControls(Instance& instance);
    ~RemoteControls(); // ends open gestures

    // Reads the pages again (after a rescan); keeps the current page by its id where it still exists.
    void refresh();
    // The UI frame: the plug-in's changed / suggest_page notifications, gesture timeouts.
    void idle(std::uint32_t nowMs);

    bool usesPluginPages() const noexcept { return pluginPages_; }
    int pageCount() const noexcept { return static_cast<int>(pages_.size()); }
    int pageIndex() const noexcept { return page_; }
    const ControlPage* page() const noexcept;
    bool selectPage(int index);
    bool stepPage(int delta) { return selectPage(page_ + delta); }

    // The slot an encoder (0 .. base::kKnobs-1) controls, -1 for none; the parameter there (null = none).
    static int slotFor(int knob, bool shift) noexcept;
    const ParamInfo* paramFor(int knob, bool shift) const noexcept;
    // Turns encoder `knob` by `detents` (one step of a stepped parameter, 1/kDetentsPerRange of a continuous one,
    // 1/kFineFactor of that when fine). False when the encoder has no parameter or the edit was refused.
    bool turn(int knob, bool shift, int detents, std::uint32_t nowMs, bool fine = false);
    void endGestures();

private:
    void buildFallback();
    clap_id idFor(int knob, bool shift) const noexcept;

    Instance& inst_;
    std::vector<ControlPage> pages_;
    int page_ = 0;
    bool pluginPages_ = false;
    clap_id lastSuggested_ = CLAP_INVALID_ID;
    struct Gesture
    {
        clap_id id = CLAP_INVALID_ID;
        std::uint32_t lastMs = 0;
    };
    std::array<Gesture, base::kKnobs> gestures_ {};
};
} // namespace plugin::clap
