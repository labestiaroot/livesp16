// Offline sample editor commands (sample.trim, sample.normalize, sample.fadeIn, sample.fadeOut, sample.reverse,
// sample.edit): creates immutable SampleBuffer clones via dsp::SampleOps, writes crash-safe H-1 WAVs when a
// library/bundle folder is active, and commits via domain::assignSample in a single undo step.
#include "app/SampleHost.h"
#include "app/views/track/TrackShared.h"

#include "base/Limits.h"
#include "domain/SampleEdits.h"
#include "dsp/SampleBuffer.h"
#include "dsp/SampleOps.h"
#include "model/Project.h"
#include "services/library/Hash.h"
#include "services/library/Locations.h"
#include "services/library/WavFileWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

namespace app::track
{
namespace fs = std::filesystem;

namespace
{
enum class SampleEditOp : int
{
    Trim = 0,
    Normalize = 1,
    FadeIn = 2,
    FadeOut = 3,
    Reverse = 4,
};

std::string safeStem(std::string_view name)
{
    std::string out;
    for (const char c : name)
        out.push_back(c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 ? '_' : c);
    while (! out.empty() && (out.back() == ' ' || out.back() == '.'))
        out.pop_back();
    return out;
}

fs::path freeWavFile(const fs::path& dir, const std::string& stem)
{
    std::error_code ec;
    fs::path f = dir / (stem + ".wav");
    for (int n = 2; fs::exists(f, ec); ++n)
        f = dir / (stem + " " + std::to_string(n) + ".wav");
    return f;
}

const char* suffixFor(SampleEditOp op) noexcept
{
    switch (op)
    {
    case SampleEditOp::Trim:
        return " TRIM";
    case SampleEditOp::Normalize:
        return " NORM";
    case SampleEditOp::FadeIn:
        return " FADE IN";
    case SampleEditOp::FadeOut:
        return " FADE OUT";
    case SampleEditOp::Reverse:
        return " REV";
    }
    return " EDIT";
}

std::string inMemoryIdFor(const dsp::SampleBuffer& b, const std::string& tag)
{
    services::library::Xxh64 h;
    h.update(tag.data(), tag.size());
    h.update(&b.frames, sizeof(b.frames));
    h.update(&b.channels, sizeof(b.channels));
    if (b.isInt16())
    {
        for (int c = 0; c < b.channels; ++c)
            h.update(b.ch16[c], static_cast<std::size_t>(b.frames) * sizeof(std::int16_t));
    }
    else
    {
        for (int c = 0; c < b.channels; ++c)
            h.update(b.ch[c], static_cast<std::size_t>(b.frames) * sizeof(float));
    }
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h.digest()));
    return std::string("edit:") + hex;
}

bool applySampleEdit(Shared& sh, const gui::UiCommand& c, SampleEditOp op, bool standalone)
{
    if (sh.ctx.samples == nullptr || sh.ctx.bus == nullptr)
        return false;

    const int track = c.a >= 0 ? (c.a & (base::kTracks - 1)) : sh.track();
    const int scene = c.b >= 0 ? (c.b & (base::kScenes - 1)) : sh.scene();
    const dsp::SampleBuffer* buf = sh.ctx.samples->currentSample(scene, track);
    if (buf == nullptr || buf->frames <= 0)
    {
        sh.toast("No sample on this track");
        return false;
    }

    const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto& pb = tr.playback;

    std::int64_t start = pb.start;
    std::int64_t length = pb.length;
    if (start < 0 || start >= buf->frames || length <= 0)
    {
        start = 0;
        length = buf->frames;
    }
    else
    {
        length = std::min(length, buf->frames - start);
    }

    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> edited;
    switch (op)
    {
    case SampleEditOp::Trim:
        if (start > 0 || length < buf->frames)
            edited.reset(dsp::cloneTrimmed(*buf, start, start + length));
        else
        {
            const auto bounds = dsp::autoTrimBounds(*buf);
            if (! bounds.trimmed || bounds.end <= bounds.start)
                return false;
            edited.reset(dsp::cloneTrimmed(*buf, bounds.start, bounds.end));
        }
        break;
    case SampleEditOp::Normalize:
    {
        const float targetDb =
            (standalone && c.c != 0) ? std::clamp(-std::abs(static_cast<float>(c.c)) * 0.1f, -60.0f, 0.0f) : -0.3f;
        edited.reset(dsp::cloneNormalizedRegion(*buf, start, length, targetDb));
        break;
    }
    case SampleEditOp::FadeIn:
        edited.reset(dsp::cloneFadeIn(*buf, start, length, standalone && c.c != 0));
        break;
    case SampleEditOp::FadeOut:
        edited.reset(dsp::cloneFadeOut(*buf, start, length, standalone && c.c != 0));
        break;
    case SampleEditOp::Reverse:
        edited.reset(dsp::cloneReversed(*buf, start, length));
        break;
    }

    if (! edited || edited->frames <= 0)
        return false;

    std::string stem;
    if (const auto* ref = sh.project().sample(pb.sample))
        stem = safeStem(! ref->name.empty() ? ref->name : fs::path(ref->path).stem().string());
    if (stem.empty())
        stem = "SAMPLE";

    const auto& roots = sh.ctx.samples->tracks().roots();
    std::error_code ec;
    fs::path dir;
    if (! roots.bundle.empty() && fs::is_directory(roots.bundle, ec))
        dir = roots.bundle / "samples";
    else if (! roots.library.empty())
        dir = roots.library / "Recordings";

    domain::SampleLoad load;
    load.frames = edited->frames;
    load.keepRegion = (op != SampleEditOp::Trim);

    if (! dir.empty())
    {
        fs::create_directories(dir, ec);
        if (ec)
        {
            sh.toast("The edit could not be saved");
            return false;
        }
        const fs::path file = freeWavFile(dir, stem + suffixFor(op));
        const auto depth =
            edited->isInt16() ? services::library::WavBitDepth::Pcm16 : services::library::WavBitDepth::Float32;
        if (auto w = services::library::writeSampleBufferWavAtomic(file, *edited, depth); ! w)
        {
            sh.toast("The edit could not be saved");
            return false;
        }
        auto idRes = services::library::contentIdOfFile(file);
        if (! idRes)
        {
            sh.toast("The edit could not be indexed");
            return false;
        }
        load.ref.id = idRes.value();
        load.ref.path = services::library::modelPathOf(file, roots);
        load.ref.name = file.stem().string();
    }
    else
    {
        load.ref.id = inMemoryIdFor(*edited, stem + suffixFor(op));
        load.ref.path = load.ref.id;
        load.ref.name = stem + suffixFor(op);
    }

    if (! domain::assignSample(sh.bus(), scene, track, load))
        return false;

    sh.ctx.samples->adoptAndInstallLiveBuffer(scene, track, edited.release());
    if (! dir.empty())
    {
        auto* hostSamples = sh.ctx.samples;
        hostSamples->tracks().sync(
            sh.project(), base::SceneIndex {scene}, base::TrackIndex {track}, base::kEngineRate,
            [hostSamples](base::SceneIndex s, base::TrackIndex t,
                          base::Result<services::library::SampleHandle> r,
                          const services::library::LoadInfo&) {
                if (r && ! hostSamples->tracks().onInstalled)
                    hostSamples->clearLiveBuffer(s.value(), t.value());
            });
    }
    return true;
}
} // namespace

void registerSampleEdit(UiRouter& r, Shared& sh)
{
    r.addCommand("sample.trim", [&sh](const gui::UiCommand& c) { return applySampleEdit(sh, c, SampleEditOp::Trim, true); });
    r.addCommand("sample.normalize",
                 [&sh](const gui::UiCommand& c) { return applySampleEdit(sh, c, SampleEditOp::Normalize, true); });
    r.addCommand("sample.fadeIn",
                 [&sh](const gui::UiCommand& c) { return applySampleEdit(sh, c, SampleEditOp::FadeIn, true); });
    r.addCommand("sample.fadeOut",
                 [&sh](const gui::UiCommand& c) { return applySampleEdit(sh, c, SampleEditOp::FadeOut, true); });
    r.addCommand("sample.reverse",
                 [&sh](const gui::UiCommand& c) { return applySampleEdit(sh, c, SampleEditOp::Reverse, true); });
    r.addCommand("sample.edit", [&sh](const gui::UiCommand& c) {
        if (c.c < 0 || c.c > static_cast<int>(SampleEditOp::Reverse))
            return false;
        return applySampleEdit(sh, c, static_cast<SampleEditOp>(c.c), false);
    });
}
} // namespace app::track
