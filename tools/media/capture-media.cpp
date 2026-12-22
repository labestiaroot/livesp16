// The documentation media capture driver: the application's own GUI, engine, document and sample host (app::GuiHost,
// app::EngineHost, app::Document, app::SampleHost — the parts app/Bootstrap.cpp composes) running offscreen and
// offline, driven by a script of panel controls and screen taps in the application's input vocabulary (hal::Control,
// source kSourceScript), writing the GUI's own frames (GuiHost::writeScreenshot) as PPM files.
//
//   sp16live-media-capture --data <folder> --script <file> --out <folder> [--resources <folder>] [--size WxH]
//
// --data: a data folder whose resume project opens at start-up, as the desktop app's data_dir (tools/demo/). The
// engine renders in step with the frames (time is virtual: 50 frames a second, 44.1 kHz audio between them), so meters,
// playheads and animations show what the running program shows, and every run gives the same pictures.
//
// Script (one command a line, # comments):
//   press <control> [velocity]   a press then a release (hal control names: home, play, ext.mixer, pad.3, enc.2, …)
//   down <control> [velocity]    a press held (shift, …)          up <control>   its release
//   turn <control> <detents>     an encoder (sel, enc.1 … enc.6)
//   tap <x> <y>                  a touch at canvas lpx (1280 × 768 space)
//   wait <ms>                    run the engine and the GUI for that long
//   samples                      run until every track's sample has loaded (real time, at most 30 s)
//   expect <screen id>           stop with an error unless that screen is current
//   expect popup <id>            stop with an error unless a popup is open and <id> is registered
//   catalog                      write <out>/catalog.json (unique screens, popups, effects)
//   effect <slot> <effect-id>    set FX slot 0..3 effect via fx.type (from EffectRegistry::builtin())
//   presetbrowser                open PresetBrowser for the active slot
//   shot <name>                  write <out>/<name>.ppm
//   burst <name> <count> <ms>    <count> frames <ms> apart: <out>/<name>-000.ppm …
//   level                        print the master output peak since the last level (evidence: the set plays)
//   open <id>                    open a screen id and wait for transition (300 ms)
//   popup <id>                   open a registered popup id (260 ms)
//   dismiss                      close all open popups via Back and finish fade
//   back / home                  navigate back or home (300 ms)
//   track <1..16>                select track 1..16
//   cmd <name> [a] [b] [c]       run a shell UiCommand
//   param <key> <scope> <value>  set a parameter value
//   toast [kind] <text...>       show a toast (kind: check|info|caution|error|progress, or plain text)
//   caution <id> <text...>       set a status-row caution chip
//   clearcaution <id>            clear a caution chip
//   dspload <load01> <xruns>     install a deterministic DSP load source and sample it
//   padmute <none|mute|solo>     drive pad MUTE/SOLO hardware state
//   dialog [error] <title...>    show a representative Dialog + SoftwareKeyboard (optional validation error)
//   message [info|caution|error] <title...>  show a representative Message alert
//   progress <title> <fraction>  show a representative Progress popup
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/SurfaceHost.h"
#include "base/threads/ThreadMap.h"
#include "fx/EffectRegistry.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Progress.h"
#include "hal/Controls.h"
#include "platform/shared/display/MemorySurface.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
namespace fs = std::filesystem;

constexpr double kFrameMs = 20.0;
constexpr double kRate = 44100.0;

struct Options
{
    fs::path data, script, out, resources;
    int width = 1280, height = 768;
};

bool parse(int argc, char** argv, Options& o)
{
    for (int i = 1; i + 1 < argc; i += 2)
    {
        const std::string key = argv[i], value = argv[i + 1];
        if (key == "--data")
            o.data = value;
        else if (key == "--script")
            o.script = value;
        else if (key == "--out")
            o.out = value;
        else if (key == "--resources")
            o.resources = value;
        else if (key == "--size")
        {
            if (std::sscanf(value.c_str(), "%dx%d", &o.width, &o.height) != 2)
                return false;
        }
        else
            return false;
    }
    return ! o.data.empty() && ! o.script.empty() && ! o.out.empty();
}

class Driver
{
public:
    explicit Driver(const Options& o)
        : options_(o), map_(base::threads::desktopThreadMap()),
          samples_(map_, o.data, [this] { return document_ ? document_->bundle() : fs::path{}; }), engine_(2, 0, kRate),
          surface_({o.width, o.height})
    {
        samples_.attach(engine_);
        app::Document::Config dc;
        dc.dataDir = o.data;
        dc.resume = true;
        dc.autosave = false;
        dc.threads = &map_;
        document_ = std::make_unique<app::Document>(std::move(dc));
        document_->bus().setApplyHook([this](const edit::ChangeSet& c, const model::Project& p)
                                      { engine_.sync().apply(c, p); });
        for (const auto& line : document_->start(nowMs_))
            std::printf("doc: %s\n", line.c_str());
        if (engine_.sync().stats().scenes == 0)
            engine_.sync().installProject(document_->bus().project());

        app::AppContext context;
        context.samples = &samples_;
        context.document = document_.get();
        const auto atlas = (o.resources.empty() ? fs::path("resources") : o.resources) / "atlas";
        gui_ = std::make_unique<app::GuiHost>(document_->bus(), &engine_, atlas.string(), fs::path{}, context);
        step(); // the first frame
    }

    ~Driver()
    {
        gui_.reset();
        samples_.detach();
        document_->bus().setApplyHook({});
    }

    bool run(std::istream& in)
    {
        std::string line;
        int number = 0;
        while (std::getline(in, line))
        {
            ++number;
            if (const auto hash = line.find('#'); hash != std::string::npos)
                line.resize(hash);
            std::istringstream words(line);
            std::string verb;
            if (! (words >> verb))
                continue;
            if (! command(verb, words))
            {
                std::fprintf(stderr, "capture: %s:%d: %s failed\n", options_.script.filename().c_str(), number,
                             line.c_str());
                return false;
            }
        }
        return true;
    }

private:
    bool command(const std::string& verb, std::istringstream& words)
    {
        if (verb == "press" || verb == "down" || verb == "up")
        {
            std::string name;
            int velocity = 100;
            words >> name >> velocity;
            const auto c = hal::controlFromName(name);
            if (! c)
                return false;
            if (verb != "up")
                control(hal::ControlEvent::Kind::Press, *c, static_cast<std::int16_t>(velocity));
            if (verb == "press")
                advance(kFrameMs);
            if (verb != "down")
                control(hal::ControlEvent::Kind::Release, *c, 0);
            advance(kFrameMs);
            return true;
        }
        if (verb == "turn")
        {
            std::string name;
            int detents = 0;
            words >> name >> detents;
            const auto c = hal::controlFromName(name);
            if (! c || detents == 0)
                return false;
            control(hal::ControlEvent::Kind::Turn, *c, static_cast<std::int16_t>(detents));
            advance(kFrameMs);
            return true;
        }
        if (verb == "tap")
        {
            float x = 0, y = 0;
            if (! (words >> x >> y))
                return false;
            tap(x, y);
            return true;
        }
        if (verb == "wait")
        {
            double ms = 0;
            if (! (words >> ms) || ms < 0)
                return false;
            advance(ms);
            return true;
        }
        if (verb == "samples")
            return waitSamples();
        if (verb == "expect")
        {
            std::string id;
            if (! (words >> id))
                return false;
            if (id == "popup")
            {
                std::string popupId;
                if (! (words >> popupId))
                    return false;
                if (gui_->popups().find(popupId) == nullptr)
                {
                    std::fprintf(stderr, "capture: unknown popup \"%s\"\n", popupId.c_str());
                    return false;
                }
                if (gui_->shell().popupDepth() > 0)
                    return true;
                std::fprintf(stderr, "capture: no popup open, expected \"%s\"\n", popupId.c_str());
                return false;
            }
            const auto current = gui_->shell().current().id;
            if (current == id)
                return true;
            std::fprintf(stderr, "capture: screen is \"%.*s\", expected \"%s\"\n", static_cast<int>(current.size()),
                         current.data(), id.c_str());
            return false;
        }
        if (verb == "catalog")
            return writeCatalog();
        if (verb == "effect")
        {
            int slot = 0;
            std::string id;
            if (! (words >> slot >> id) || slot < 0 || slot > 3)
                return false;
            const auto& all = fx::EffectRegistry::builtin().all();
            int index = -1;
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                if (all[i].id == id)
                {
                    index = static_cast<int>(i);
                    break;
                }
            }
            if (index < 0)
            {
                std::fprintf(stderr, "capture: unknown effect \"%s\"\n", id.c_str());
                return false;
            }
            const auto scope = gui_->shell().state().trackScope();
            if (! gui_->shell().command({"fx.type", slot, scope, index}))
            {
                const auto* cur = gui_->shell().viewAs<gui::screens::FxSlotsView>("fx.slots");
                const auto curId =
                    cur != nullptr ? cur->slots[static_cast<std::size_t>(slot)].effect : std::string_view{};
                const bool isSameOff = (id == "none" || id == "gainTest") && gui::screens::fxIsNone(curId);
                if (! isSameOff && curId != id)
                {
                    std::fprintf(stderr, "capture: effect %d \"%s\" failed\n", slot, id.c_str());
                    return false;
                }
            }
            advance(120);
            return true;
        }
        if (verb == "presetbrowser")
        {
            const auto* pv = gui_->shell().viewAs<gui::screens::FxPresetsView>("fx.presets");
            gui::PresetSource* src = nullptr;
            if (pv != nullptr)
            {
                const auto cur = gui_->shell().current().id;
                if (cur == "device.fx")
                    src = pv->device;
                else if (cur == "track.fx2")
                    src = pv->slots[1];
                else if (cur == "mixer.busFx")
                    src = pv->slots[2];
                else
                    src = pv->slots[0];
            }
            if (src == nullptr)
            {
                std::fprintf(stderr, "capture: no PresetSource available for presetbrowser\n");
                return false;
            }
            gui::openPresetBrowser(gui_->shell(), src);
            advance(260);
            return gui_->shell().popupDepth() > 0;
        }
        if (verb == "shot")
        {
            std::string name;
            words >> name;
            return ! name.empty() && shot(name);
        }
        if (verb == "burst")
        {
            std::string name;
            int count = 0;
            double ms = 0;
            if (! (words >> name >> count >> ms) || count <= 0 || ms <= 0)
                return false;
            for (int i = 0; i < count; ++i)
            {
                char numbered[256];
                std::snprintf(numbered, sizeof numbered, "%s-%03d", name.c_str(), i);
                if (! shot(numbered))
                    return false;
                advance(ms);
            }
            return true;
        }
        if (verb == "level")
        {
            const double db = peak_ > 1e-9 ? 20.0 * std::log10(peak_) : -120.0;
            const auto feed = engine_.feed();
            std::printf("level: master peak %.1f dBFS, %s, racks active 0x%04x playing 0x%04x\n", db,
                        feed.playing ? "playing" : "stopped", static_cast<unsigned>(feed.activeRacksMask),
                        static_cast<unsigned>(feed.playingRacksMask));
            peak_ = 0.0;
            return true;
        }
        if (verb == "open")
        {
            std::string id;
            if (! (words >> id))
                return false;
            if (! gui_->shell().open(id))
                return false;
            advance(300);
            const auto current = gui_->shell().current().id;
            if (current != id)
            {
                std::fprintf(stderr, "capture: screen is \"%.*s\", expected \"%s\"\n", static_cast<int>(current.size()),
                             current.data(), id.c_str());
                return false;
            }
            return true;
        }
        if (verb == "popup")
        {
            std::string id;
            if (! (words >> id))
                return false;
            if (id == "scene.bpmPrompt" && ! gui_->shell().state().sceneBpmPrompt.pending)
                gui_->shell().state().sceneBpmPrompt = {true, 1, 0, 132.0f};
            if (! gui_->shell().open(id))
                return false;
            advance(260);
            return true;
        }
        if (verb == "dismiss")
        {
            for (int stepIdx = 0; stepIdx < 4 && gui_->shell().popupDepth() > 0; ++stepIdx)
            {
                control(hal::ControlEvent::Kind::Press, hal::Control::Back, 100);
                advance(kFrameMs);
                control(hal::ControlEvent::Kind::Release, hal::Control::Back, 0);
                advance(260);
            }
            gui_->shell().state().sceneBpmPrompt = {};
            advance(260);
            return gui_->shell().popupDepth() == 0;
        }
        if (verb == "back")
        {
            gui_->shell().back();
            advance(300);
            return true;
        }
        if (verb == "home")
        {
            gui_->shell().home();
            advance(300);
            return true;
        }
        if (verb == "track")
        {
            int n = 0;
            if (! (words >> n) || n < 1 || n > base::kTracks)
                return false;
            gui_->shell().selectTrack(n);
            advance(60);
            return true;
        }
        if (verb == "cmd")
        {
            std::string name;
            int a = 0, b = 0, c = 0;
            if (! (words >> name))
                return false;
            words >> a >> b >> c;
            if (! gui_->shell().command({name, a, b, c}))
                return false;
            advance(80);
            return true;
        }
        if (verb == "param")
        {
            std::string key;
            int scope = 0;
            float value = 0.0f;
            if (! (words >> key >> scope >> value))
                return false;
            if (gui_->shell().values().spec(key) == nullptr)
            {
                std::fprintf(stderr, "capture: unknown param \"%s\"\n", key.c_str());
                return false;
            }
            gui_->shell().values().set(key, static_cast<std::uint16_t>(scope), value);
            if (key == "ui.theme")
                gui_->shell().state().dark = value < 0.5f;
            advance(80);
            return true;
        }
        if (verb == "toast")
        {
            std::string text;
            std::getline(words >> std::ws, text);
            if (text.empty())
                return false;
            const auto sp = text.find_first_of(" \t");
            if (sp != std::string::npos)
            {
                const auto kind = text.substr(0, sp);
                auto rest = text.substr(sp + 1);
                if (const auto nonWs = rest.find_first_not_of(" \t"); nonWs != std::string::npos)
                    rest = rest.substr(nonWs);
                else
                    rest.clear();
                if (! rest.empty() &&
                    (kind == "check" || kind == "info" || kind == "caution" || kind == "error" || kind == "progress"))
                {
                    gui::ToastRequest r;
                    r.text = std::move(rest);
                    if (kind == "check")
                    {
                        r.hasGlyph = true;
                        r.glyph = gui::glyph::Kind::Check;
                    }
                    else if (kind == "info")
                    {
                        r.hasGlyph = true;
                        r.glyph = gui::glyph::Kind::Info;
                    }
                    else if (kind == "caution")
                    {
                        r.hasGlyph = true;
                        r.glyph = gui::glyph::Kind::Caution;
                    }
                    else if (kind == "error")
                    {
                        r.hasGlyph = true;
                        r.glyph = gui::glyph::Kind::Error;
                    }
                    else if (kind == "progress")
                    {
                        r.progress = 0.65f;
                    }
                    gui_->shell().showToast(std::move(r));
                    advance(80);
                    return true;
                }
            }
            gui_->shell().showToast(text);
            advance(80);
            return true;
        }
        if (verb == "caution")
        {
            std::string id, text;
            if (! (words >> id))
                return false;
            std::getline(words >> std::ws, text);
            if (text.empty())
                return false;
            gui_->shell().clearCaution(id);
            cautions_.erase(id);
            const auto [it, inserted] = cautions_.emplace(std::move(id), std::move(text));
            (void)inserted;
            gui_->shell().setCaution(it->first, it->second);
            advance(60);
            return true;
        }
        if (verb == "clearcaution")
        {
            std::string id;
            if (! (words >> id))
                return false;
            gui_->shell().clearCaution(id);
            cautions_.erase(id);
            advance(60);
            return true;
        }
        if (verb == "dspload")
        {
            float load01 = 0.0f;
            std::uint64_t xruns = 0;
            if (! (words >> load01 >> xruns))
                return false;
            gui_->shell().setDspLoadSource([load01, xruns] { return gui::Shell::DspLoad{load01, xruns}; });
            if (gui_->shell().values().spec("ui.showDsp") != nullptr &&
                gui_->shell().values().get("ui.showDsp", 0) < 0.5f)
                gui_->shell().values().set("ui.showDsp", 0, 1.0f);
            advance(1100);
            return true;
        }
        if (verb == "padmute")
        {
            std::string mode;
            if (! (words >> mode))
                return false;
            auto& pads = gui_->surface().router().pads();
            if (mode == "none")
            {
                if (pads.muteHeld())
                {
                    control(hal::ControlEvent::Kind::Release, hal::Control::PadModeMute, 0);
                    advance(kFrameMs);
                }
                if (pads.mode() == domain::PadMode::Mute)
                {
                    control(hal::ControlEvent::Kind::Press, hal::Control::PadModeMute, 100);
                    advance(kFrameMs);
                    control(hal::ControlEvent::Kind::Release, hal::Control::PadModeMute, 0);
                    advance(kFrameMs);
                }
            }
            else if (mode == "mute")
            {
                if (pads.muteHeld())
                {
                    control(hal::ControlEvent::Kind::Release, hal::Control::PadModeMute, 0);
                    advance(kFrameMs);
                }
                if (pads.mode() != domain::PadMode::Mute)
                {
                    control(hal::ControlEvent::Kind::Press, hal::Control::PadModeMute, 100);
                    advance(kFrameMs);
                    control(hal::ControlEvent::Kind::Release, hal::Control::PadModeMute, 0);
                    advance(kFrameMs);
                }
            }
            else if (mode == "solo")
            {
                if (! pads.muteHeld())
                {
                    control(hal::ControlEvent::Kind::Press, hal::Control::PadModeMute, 100);
                    advance(kFrameMs);
                }
            }
            else
                return false;
            advance(40);
            return true;
        }
        if (verb == "dialog")
        {
            std::string line;
            std::getline(words >> std::ws, line);
            bool errorVariant = false;
            if (line == "error")
            {
                errorVariant = true;
                line.clear();
            }
            else if (line.rfind("error ", 0) == 0 || line.rfind("error\t", 0) == 0)
            {
                errorVariant = true;
                line = line.substr(6);
                if (const auto nonWs = line.find_first_not_of(" \t"); nonWs != std::string::npos)
                    line = line.substr(nonWs);
                else
                    line.clear();
            }
            if (line.empty())
                line = "RENAME TRACK";
            gui::DialogRequest r;
            r.title = std::move(line);
            r.prompt = "Enter track name";
            r.text = "Acid Lead";
            r.hint = "Max 24 chars";
            r.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"OK", gui::ButtonStyle::Primary}};
            if (errorVariant)
                r.validate = [](std::string_view) { return std::string("NAME ALREADY IN USE"); };
            gui_->shell().showDialog(std::move(r));
            advance(260);
            return true;
        }
        if (verb == "message")
        {
            std::string line;
            std::getline(words >> std::ws, line);
            auto icon = gui::glyph::Kind::Caution;
            std::vector<std::string> bodyLines = {"Autosave failed on SD card."};
            std::vector<gui::MessageButton> buttons = {{"CANCEL", gui::ButtonStyle::Plain},
                                                       {"SWITCH OFF", gui::ButtonStyle::Destructive}};
            int defaultButton = 0;
            const auto sp = line.find_first_of(" \t");
            const std::string kind = sp == std::string::npos ? line : line.substr(0, sp);
            std::string rest;
            if (sp != std::string::npos)
            {
                rest = line.substr(sp + 1);
                if (const auto nonWs = rest.find_first_not_of(" \t"); nonWs != std::string::npos)
                    rest = rest.substr(nonWs);
                else
                    rest.clear();
            }
            if (kind == "info")
            {
                icon = gui::glyph::Kind::Info;
                line = rest.empty() ? "PROJECT SAVED" : rest;
                bodyLines = {"Autosave failed on SD card."};
                buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"OK", gui::ButtonStyle::Primary}};
                defaultButton = 1;
            }
            else if (kind == "caution")
            {
                icon = gui::glyph::Kind::Caution;
                line = rest.empty() ? "STANDBY SAVE FAILED" : rest;
            }
            else if (kind == "error")
            {
                icon = gui::glyph::Kind::Error;
                line = rest.empty() ? "IMPORT FAILED" : rest;
                buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"RETRY", gui::ButtonStyle::Destructive}};
            }
            if (line.empty())
                line = "STANDBY SAVE FAILED";
            gui::MessageRequest r;
            r.icon = icon;
            r.title = std::move(line);
            r.lines = std::move(bodyLines);
            r.buttons = std::move(buttons);
            r.defaultButton = defaultButton;
            gui_->shell().showMessage(std::move(r));
            advance(260);
            return true;
        }
        if (verb == "progress")
        {
            std::string rest;
            std::getline(words >> std::ws, rest);
            const auto sp = rest.find_last_of(" \t");
            if (sp == std::string::npos)
                return false;
            std::string title = rest.substr(0, sp);
            while (! title.empty() && (title.back() == ' ' || title.back() == '\t'))
                title.pop_back();
            if (title.size() >= 2 && title.front() == '"' && title.back() == '"')
                title = title.substr(1, title.size() - 2);
            float fraction = 0.0f;
            try
            {
                fraction = std::stof(rest.substr(sp + 1));
            }
            catch (...)
            {
                return false;
            }
            gui::ProgressRequest r;
            r.title = title;
            r.detail = "Exporting master mix...";
            r.cancellable = true;
            auto* p = gui_->shell().showProgress(std::move(r));
            if (p != nullptr)
                p->set(fraction, "Exporting master mix...");
            advance(400);
            return true;
        }
        return false;
    }

    void control(hal::ControlEvent::Kind kind, hal::Control c, std::int16_t value)
    {
        hal::ControlEvent e{};
        e.kind = kind;
        e.control = c;
        e.value = value;
        e.source = hal::kSourceScript;
        e.timeNs = static_cast<std::int64_t>(nowMs_ * 1e6);
        gui_->control(e, nowMs_);
    }

    void tap(float canvasX, float canvasY)
    {
        const int x = static_cast<int>(std::lround(canvasX / gui::touch::kToCanvas));
        const int y = static_cast<int>(std::lround(canvasY / gui::touch::kToCanvas));
        hal::TouchEvent e{.kind = hal::TouchEvent::Kind::Down,
                          .x = x,
                          .y = y,
                          .finger = 0,
                          .timeNs = static_cast<std::int64_t>(nowMs_ * 1e6)};
        gui_->touch(e, nowMs_);
        advance(kFrameMs);
        e.kind = hal::TouchEvent::Kind::Up;
        e.timeNs = static_cast<std::int64_t>(nowMs_ * 1e6);
        gui_->touch(e, nowMs_);
        advance(kFrameMs);
    }

    // The engine's audio between two frames, then one UI frame (the order the app's loop and audio thread give).
    void step()
    {
        pending_ += kFrameMs * kRate / 1000.0;
        std::array<float, base::kBlockFrames> left{}, right{};
        std::array<float*, 2> outs{left.data(), right.data()};
        hal::AudioIO io;
        io.outputs = outs;
        io.frames = base::kBlockFrames;
        while (pending_ >= base::kBlockFrames)
        {
            io.periodIndex = periods_++;
            engine_.process(io);
            for (int i = 0; i < base::kBlockFrames; ++i)
                peak_ = std::max(peak_, static_cast<double>(std::max(std::fabs(left[static_cast<std::size_t>(i)]),
                                                                     std::fabs(right[static_cast<std::size_t>(i)]))));
            pending_ -= base::kBlockFrames;
        }
        nowMs_ += kFrameMs;
        document_->frame(nowMs_, engine_.feed().playing);
        samples_.frame();
        gui_->frame(surface_, nowMs_);
    }

    void advance(double ms)
    {
        for (double t = 0; t < ms; t += kFrameMs)
            step();
    }

    bool waitSamples()
    {
        const auto& project = document_->bus().project();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < until)
        {
            int wanted = 0, loaded = 0;
            for (int s = 0; s < base::kScenes; ++s)
                for (int t = 0; t < base::kTracks; ++t)
                    if (! project.scenes[static_cast<std::size_t>(s)]
                              .tracks[static_cast<std::size_t>(t)]
                              .playback.sample.empty())
                    {
                        ++wanted;
                        loaded += samples_.currentSample(s, t) != nullptr ? 1 : 0;
                    }
            if (loaded == wanted)
            {
                std::printf("samples: %d tracks loaded\n", loaded);
                return true;
            }
            step();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::fprintf(stderr, "capture: the samples did not load\n");
        return false;
    }

    static std::string jsonEscape(std::string_view s)
    {
        std::string out;
        out.reserve(s.size() + 4);
        for (const unsigned char ch : s)
        {
            switch (ch)
            {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(ch));
                    out += buf;
                }
                else
                {
                    out.push_back(static_cast<char>(ch));
                }
                break;
            }
        }
        return out;
    }

    bool writeCatalog() const
    {
        std::vector<std::string_view> screens;
        for (const auto& s : gui_->screens().all())
            if (std::find(screens.begin(), screens.end(), s.id) == screens.end())
                screens.push_back(s.id);

        std::vector<std::string_view> popups;
        for (const auto& p : gui_->popups().all())
            if (std::find(popups.begin(), popups.end(), p.id) == popups.end())
                popups.push_back(p.id);

        std::vector<const fx::EffectDescriptor*> effects;
        for (const auto& e : fx::EffectRegistry::builtin().all())
        {
            const bool dup = std::any_of(effects.begin(), effects.end(),
                                         [&](const fx::EffectDescriptor* prev) { return prev->id == e.id; });
            if (! dup)
                effects.push_back(&e);
        }

        const auto path = options_.out / "catalog.json";
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (! f)
            return false;

        f << "{\n";
        f << "  \"size\": \"" << options_.width << "x" << options_.height << "\",\n";
        f << "  \"screens\": [";
        for (std::size_t i = 0; i < screens.size(); ++i)
        {
            if (i > 0)
                f << ", ";
            f << "\"" << jsonEscape(screens[i]) << "\"";
        }
        f << "],\n";
        f << "  \"popups\": [";
        for (std::size_t i = 0; i < popups.size(); ++i)
        {
            if (i > 0)
                f << ", ";
            f << "\"" << jsonEscape(popups[i]) << "\"";
        }
        f << "],\n";
        f << "  \"effects\": [\n";
        for (std::size_t i = 0; i < effects.size(); ++i)
        {
            const auto* e = effects[i];
            const auto icon = gui::iconIdFor(e->id);
            f << "    {\"id\": \"" << jsonEscape(e->id) << "\", \"name\": \"" << jsonEscape(e->name)
              << "\", \"visual\": \"" << jsonEscape(e->visual) << "\", \"icon\": \"" << jsonEscape(icon) << "\"}";
            if (i + 1 < effects.size())
                f << ",";
            f << "\n";
        }
        f << "  ],\n";
        f << "  \"counts\": {\"screens\": " << screens.size() << ", \"popups\": " << popups.size()
          << ", \"effects\": " << effects.size() << "}\n";
        f << "}\n";
        f.flush();
        if (! f.good())
            return false;
        std::printf("catalog: %zu screens, %zu popups, %zu effects -> %s\n", screens.size(), popups.size(),
                    effects.size(), path.string().c_str());
        return true;
    }

    bool shot(const std::string& name)
    {
        step(); // the frame the picture shows
        const auto file = options_.out / (name + ".ppm");
        if (! gui_->writeScreenshot(file.string()))
            return false;
        std::printf("shot: %s.ppm (%.*s)\n", name.c_str(), static_cast<int>(gui_->shell().current().id.size()),
                    gui_->shell().current().id.data());
        return true;
    }

    Options options_;
    base::threads::ThreadMap map_;
    std::unique_ptr<app::Document> document_;
    app::SampleHost samples_;
    app::EngineHost engine_;
    platform::shared::MemorySurface surface_;
    std::unique_ptr<app::GuiHost> gui_;
    std::map<std::string, std::string> cautions_;
    double nowMs_ = 1000.0;
    double pending_ = 0.0;
    double peak_ = 0.0;
    std::uint64_t periods_ = 0;
};
} // namespace

int main(int argc, char** argv)
{
    Options o;
    if (! parse(argc, argv, o))
    {
        std::fputs("usage: sp16live-media-capture --data <folder> --script <file> --out <folder> "
                   "[--resources <folder>] [--size WxH]\n",
                   stderr);
        return 2;
    }
    std::ifstream script(o.script);
    if (! script)
    {
        std::fprintf(stderr, "capture: cannot read %s\n", o.script.filename().c_str());
        return 2;
    }
    fs::create_directories(o.out);
    Driver driver(o);
    return driver.run(script) ? 0 : 1;
}
