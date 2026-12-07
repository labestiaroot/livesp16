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
//   shot <name>                  write <out>/<name>.ppm
//   burst <name> <count> <ms>    <count> frames <ms> apart: <out>/<name>-000.ppm …
//   level                        print the master output peak since the last level (evidence: the set plays)
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "base/threads/ThreadMap.h"
#include "gui/core/Touch.h"
#include "hal/Controls.h"
#include "platform/shared/display/MemorySurface.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
          samples_(map_, o.data, [this] { return document_ ? document_->bundle() : fs::path {}; }),
          engine_(2, 0, kRate), surface_({o.width, o.height})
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
        gui_ = std::make_unique<app::GuiHost>(document_->bus(), &engine_, atlas.string(), fs::path {}, context);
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
            words >> id;
            const auto current = gui_->shell().current().id;
            if (current == id)
                return true;
            std::fprintf(stderr, "capture: screen is \"%.*s\", expected \"%s\"\n", static_cast<int>(current.size()),
                         current.data(), id.c_str());
            return false;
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
        return false;
    }

    void control(hal::ControlEvent::Kind kind, hal::Control c, std::int16_t value)
    {
        hal::ControlEvent e {};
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
        hal::TouchEvent e {.kind = hal::TouchEvent::Kind::Down, .x = x, .y = y, .finger = 0,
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
        std::array<float, base::kBlockFrames> left {}, right {};
        std::array<float*, 2> outs {left.data(), right.data()};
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
                    if (! project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)]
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
