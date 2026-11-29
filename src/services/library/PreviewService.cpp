// The BROWSE preview feed (PreviewService.h).
#include "services/library/PreviewService.h"

#include "base/os/Time.h"
#include "services/library/Decoder.h"

#include <algorithm>
#include <optional>
#include <system_error>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
bool isFile(const fs::path& p)
{
    std::error_code ec;
    return ! p.empty() && fs::is_regular_file(p, ec);
}
} // namespace

PreviewService::PreviewService(SamplePool& pool, Workers& workers, double engineRate, Clock clock)
    : pool_(pool), workers_(workers), rate_(engineRate), clock_(std::move(clock))
{
}

PreviewService::~PreviewService()
{
    *alive_ = false;
    supersede();
    // Buffers the engine still holds are released by it later; only spent ones are freed here.
    for (const auto* b : owned_)
        if (b->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(b);
}

double PreviewService::now() const
{
    return clock_ ? clock_() : static_cast<double>(base::os::monotonicNs()) / 1.0e6;
}

void PreviewService::supersede() noexcept
{
    if (inFlight_)
        inFlight_->store(true);
    inFlight_.reset();
}

void PreviewService::focus(const fs::path& file)
{
    if (file == focused_ && pending_)
        return;
    focused_ = file;
    supersede();
    pending_ = enabled_ && isFile(file);
    focusAt_ = now();
    if (! pending_ && ! playing_.empty())
        stop(); // focus on a folder or a missing file: moving away stops the old preview
}

void PreviewService::setEnabled(bool on)
{
    if (on == enabled_)
        return;
    enabled_ = on;
    if (! on)
    {
        stop();
        return;
    }
    if (isFile(focused_))
    {
        pending_ = false;
        start(focused_); // LIB-011: switching on plays the focused file once, at once
    }
}

void PreviewService::stop()
{
    supersede();
    pending_ = false;
    playing_.clear();
    if (onPlay)
        onPlay(nullptr);
}

void PreviewService::tick()
{
    if (pending_ && now() - focusAt_ >= kDebounceMs)
    {
        pending_ = false;
        start(focused_);
    }
    std::erase_if(owned_, [](const dsp::SampleBuffer* b) {
        if (b->refs.load(std::memory_order_acquire) != 0)
            return false;
        dsp::freeSampleBuffer(b);
        return true;
    });
}

void PreviewService::publish(const fs::path& file, const dsp::SampleBuffer* buffer)
{
    if (onPlay && onPlay(buffer))
        playing_ = file;
}

void PreviewService::start(const fs::path& file)
{
    if (const dsp::SampleBuffer* resident = pool_.find(file, rate_))
    {
        publish(file, resident);
        return;
    }
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    inFlight_ = cancel;
    struct Out
    {
        std::optional<base::Result<DecodedAudio>> decoded;
    };
    auto out = std::make_shared<Out>();
    std::weak_ptr<bool> alive = alive_;
    workers_.run(
        [file, rate = rate_, cancel, out] {
            if (cancel->load())
                return;
            DecodeReport report;
            DecodeOptions options;
            options.maxSeconds = kMaxSeconds;
            options.cancel = cancel.get();
            options.limitBytes = kLimitBytes;
            out->decoded.emplace(Decoder::decode(file, rate, report, options));
        },
        [this, alive, file, cancel, out] {
            if (alive.expired() || ! out->decoded)
                return;
            auto& r = *out->decoded;
            if (cancel->load() || inFlight_ != cancel)
                return; // superseded: the buffer (refs 0, never published) is freed with `out`
            inFlight_.reset();
            if (! r)
            {
                if (onError)
                    onError(r.error());
                return;
            }
            const dsp::SampleBuffer* buffer = r.value().buffer.release();
            owned_.push_back(buffer);
            publish(file, buffer);
        });
}
} // namespace services::library
