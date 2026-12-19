// RENDER AUDIO (REN-001…021): the screen's RenderHost over domain::render. A batch is one job per target (MIX first,
// then the tracks in number order), each rendered on its own offline engine from a copy of the project and the
// document's decoded samples, a few milliseconds of blocks per UI frame (the frame hook), then written as WAV into
// <library>/RenderedAudio through the store's atomic writer. TO TRACK (REN-004) then puts the batch's files on the
// current scene's free SAMPLE tracks in one undo step (the pool gains them; the sample hook loads them). The render.*
// preferences are a router value layer kept for the session.
//
// CLAP plug-ins: each job's copy is taken with the PLUGIN slots' states as the user hears them when the job starts
// (app/PluginHost::forRender), and the job hosts its own instances of them on this thread; a file rendered without
// one (not installed, refused) is logged with the slots that are missing.
#include "app/Document.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "base/Log.h"
#include "domain/Render.h"
#include "edit/CommandBus.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"
#include "model/Project.h"
#include "services/library/Locations.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace app::frame
{
namespace
{
namespace rd = domain::render;
namespace fs = std::filesystem;

class RenderValues final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::screens::renderColumn(key); }
    float get(std::string_view key, std::uint16_t) const override
    {
        const auto it = values_.find(key);
        return it != values_.end() ? it->second : gui::screens::renderDefault(key);
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        if (const auto* c = gui::screens::renderColumn(key))
            values_[std::string(key)] = std::clamp(value, c->minValue, c->maxValue);
    }

private:
    std::map<std::string, float, std::less<>> values_;
};

class AppRenderHost final : public gui::screens::RenderHost
{
public:
    AppRenderHost(AppContext& c, const RenderValues& prefs) : c_(c), prefs_(prefs) {}

    bool start(const gui::screens::RenderRequest& req) override
    {
        status_.error.clear();
        if (status_.busy)
            return refuse("Rendering is busy");
        if (req.destination == 1)
            return refuse("No external location is available");
        const bool toTrack = req.destination == 2;
        if (toTrack && c_.samples == nullptr)
            return refuse("Samples are not available");
        const auto dir = folder();
        if (dir.empty())
            return refuse("The library is not available");
        const auto& p = c_.bus->project();
        rd::Job proto;
        proto.scene = req.scene & (base::kScenes - 1);
        proto.pattern = req.pattern & (base::kPatterns - 1);
        proto.repeats = std::max(1, req.repeats);
        const int depth = static_cast<int>(std::lround(prefs_.get("render.bitDepth", 0)));
        proto.bitDepth = depth <= 0 ? 16 : depth == 1 ? 24 : 32; // lint-ok: the BIT DEPTH values
        proto.normalize = prefs_.get("render.normalize", 0) >= 0.5f;
        const int rem = static_cast<int>(std::lround(prefs_.get("render.remainder", 0)));
        proto.remainder = rem == 1 ? rd::Remainder::Wrap : rem == 2 ? rd::Remainder::Leave : rd::Remainder::Cut;
        std::vector<rd::Job> jobs;
        constexpr std::uint8_t kMixOutputMask = 0x0Fu;
        constexpr int kMixOutputCount = 4;
        const std::uint8_t mask = req.mixOutputs != 0 ? static_cast<std::uint8_t>(req.mixOutputs & kMixOutputMask)
                                                      : static_cast<std::uint8_t>(req.mix ? 1u : 0u);
        if (mask != 0 && req.arrangement && p.arrangement.sections.empty())
            return refuse("The arrangement is empty");
        for (int i = 0; i < kMixOutputCount; ++i)
        {
            if (((mask >> i) & 1u) == 0)
                continue;
            auto j = proto;
            j.outputBus = static_cast<rd::OutputBus>(i);
            if (req.arrangement)
                j.source = rd::Source::Arrangement;
            jobs.push_back(j);
        }
        for (int t = 0; t < base::kTracks; ++t)
            if ((req.tracks >> t) & 1u)
            {
                auto j = proto;
                j.source = rd::Source::Track;
                j.track = t;
                jobs.push_back(j);
            }
        if (jobs.empty())
            return refuse("Choose at least one target");
        if (toTrack && rd::freeTracks(p, proto.scene).size() < jobs.size())
            return refuse("Not enough empty tracks");
        const auto finished = status_.finished;
        status_ = {};
        status_.finished = finished;
        status_.busy = true;
        status_.count = static_cast<int>(jobs.size());
        queue_ = std::move(jobs);
        dir_ = dir;
        cancelled_ = false;
        toTrack_ = toTrack;
        scene_ = proto.scene;
        placed_.clear();
        begin();
        return true;
    }
    void cancel() override
    {
        cancelled_ = true;
        if (job_)
            job_->cancel();
    }
    const gui::screens::RenderStatus& status() const override { return status_; }
    std::string_view destinationName(bool external) const override
    {
        return external ? std::string_view("the chosen folder") : std::string_view("Library / RenderedAudio");
    }

    // Once per UI frame: renders for about `budgetMs`, then writes a finished job's file and starts the next one.
    void pump(double budgetMs)
    {
        if (! job_)
            return;
        const auto t0 = std::chrono::steady_clock::now();
        while (job_->step(64)) // lint-ok: blocks per slice, not a count
        {
            const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - t0;
            if (spent.count() >= budgetMs)
                break;
        }
        status_.fraction = (static_cast<float>(status_.index) + job_->fraction()) / static_cast<float>(status_.count);
        if (! job_->done())
            return;
        auto r = job_->take();
        job_.reset();
        if (r.cancelled || cancelled_)
        {
            status_.cancelled = true;
            return finish();
        }
        const auto& job = queue_[static_cast<std::size_t>(status_.index)];
        const auto file = rd::fileFor(dir_, projectName(), job);
        double peakDb = -120;
        if (auto w = rd::writeWav(file, r, job.bitDepth, job.normalize, peakDb); ! w)
        {
            status_.failed = true;
            status_.error = w.error().message;
            return finish();
        }
        ++status_.written;
        status_.lastFile = file.string();
        if (! r.missing.empty())
            APP_LOG_WARN("render", "%s: rendered without %zu plug-in(s): %s", file.filename().string().c_str(),
                         r.missing.size(), r.missing.front().c_str());
        status_.peakDb = peakDb;
        status_.bars = r.sixteenths / 16.0; // lint-ok: sixteenths per bar
        status_.bpm = r.bpm;
        if (toTrack_)
        {
            auto id = services::library::contentIdOfFile(file);
            if (! id)
            {
                status_.failed = true;
                status_.error = id.error().message;
                return finish();
            }
            placed_.push_back(model::SampleRef {id.value(),
                                                services::library::modelPathOf(file, c_.samples->tracks().roots()),
                                                file.stem().string(), {}});
        }
        if (++status_.index < status_.count)
            return begin();
        if (toTrack_)
            place();
        finish();
    }

private:
    bool refuse(std::string why)
    {
        status_.error = std::move(why);
        return false;
    }
    void begin()
    {
        auto* samples = c_.samples;
        rd::SampleLookup lookup;
        if (samples != nullptr)
            lookup = [samples](int s, int t) {
                return samples->tracks().current(base::SceneIndex {s}, base::TrackIndex {t});
            };
        const auto& job = queue_[static_cast<std::size_t>(status_.index)];
        if (c_.plugins == nullptr)
        {
            job_ = std::make_unique<rd::OfflineRender>(c_.bus->project(), job, lookup);
            return;
        }
        const auto copy = std::make_unique<model::Project>(c_.bus->project()); // with the PLUGIN slots' states of now
        const auto plugins = c_.plugins->forRender(*copy);
        job_ = std::make_unique<rd::OfflineRender>(*copy, job, lookup, plugins);
    }
    // The whole batch onto the free tracks (a cancelled or failed batch stays in the library only).
    void place()
    {
        auto cmd = rd::placeOnTracks(c_.bus->project(), scene_, placed_);
        if (! cmd)
        {
            status_.failed = true;
            status_.error = "Not enough empty tracks: the files are in the library";
            return;
        }
        c_.bus->execute(std::move(cmd));
    }
    void finish()
    {
        status_.busy = false;
        status_.fraction = 1;
        ++status_.finished;
        queue_.clear();
        placed_.clear();
        cancelled_ = false;
    }
    fs::path folder() const
    {
        if (c_.samples != nullptr && ! c_.samples->tracks().roots().library.empty())
            return c_.samples->tracks().roots().library / "RenderedAudio";
        if (c_.document != nullptr)
            return c_.document->projectsDir().parent_path() / "RenderedAudio";
        return {};
    }
    std::string projectName() const { return c_.document != nullptr ? c_.document->name() : std::string("Untitled"); }

    AppContext& c_;
    const RenderValues& prefs_;
    gui::screens::RenderStatus status_;
    std::vector<rd::Job> queue_;
    std::unique_ptr<rd::OfflineRender> job_;
    fs::path dir_;
    std::vector<model::SampleRef> placed_; // TO TRACK: the batch's files so far
    int scene_ = 0;
    bool cancelled_ = false, toTrack_ = false;
};

struct RenderState
{
    explicit RenderState(AppContext& c) : host(c, values) {}
    RenderValues values;
    AppRenderHost host;
    gui::screens::RenderView view {&host};
};
} // namespace

void registerRenderViews(UiRouter& router, AppContext& context)
{
    if (context.bus == nullptr)
        return;
    auto state = std::make_shared<RenderState>(context);
    router.addValues("render.", &state->values);
    router.addView(params::RouteId::Render, [state] { return static_cast<const void*>(&state->view); });
    router.addFrame([state](double) { state->host.pump(8.0); }); // lint-ok: milliseconds of rendering per frame
}
} // namespace app::frame
