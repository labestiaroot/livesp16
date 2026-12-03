#include "app/Loop.h"

#include "base/Log.h"

#include <cstring>

namespace app
{
Loop::Loop(hal::Platform& platform, LoopOptions options, base::os::TerminationRequests* termination)
    : platform_(platform), options_(options), termination_(termination)
{
    if (auto* d = platform_.display())
    {
        auto s = d->createSurface(options_.backend);
        if (! s && options_.backend != hal::RenderBackend::Soft)
        {
            APP_LOG_WARN("loop", "GLES2: %s (%s) — using the software renderer", s.error().message.c_str(),
                         s.error().detail.c_str());
            s = d->createSurface(hal::RenderBackend::Soft);
        }
        if (s)
            surface_ = std::move(s.value());
        else
            APP_LOG_ERROR("loop", "no render surface: %s (%s)", s.error().message.c_str(), s.error().detail.c_str());
        if (surface_ && surface_->backend() == hal::RenderBackend::Gles2)
            if (const auto* gl = surface_->gles())
                APP_LOG_INFO("loop", "GLES2: %s, %s", reinterpret_cast<const char*>(gl->getString(hal::gl::kRenderer)),
                             reinterpret_cast<const char*>(gl->getString(hal::gl::kVersion)));
        options_.frameHz = d->mode().refreshHz > 0 ? d->mode().refreshHz : options_.frameHz;
        if (surface_)
            drawFrame(0);
    }
}

Loop::~Loop() = default;

// The same frame through GLES2: two scissored clears.
void Loop::drawGles(std::uint64_t frame)
{
    const auto* gl = surface_->gles();
    if (gl == nullptr)
        return;
    const auto size = surface_->size();
    const int barX = static_cast<int>((frame * 4) % static_cast<std::uint64_t>(size.width > 0 ? size.width : 1));
    gl->viewport(0, 0, size.width, size.height);
    gl->disable(hal::gl::kScissorTest);
    gl->clearColor(0x14 / 255.0f, 0x14 / 255.0f, 0x18 / 255.0f, 1.0f);
    gl->clear(hal::gl::kColorBufferBit);
    gl->enable(hal::gl::kScissorTest);
    gl->scissor(barX, 0, 80, 6); // GL's origin is the bottom-left corner
    gl->clearColor(0xE0 / 255.0f, 0x5A / 255.0f, 0x1E / 255.0f, 1.0f);
    gl->clear(hal::gl::kColorBufferBit);
    surface_->present({});
}

bool Loop::drawFrame(std::uint64_t frame)
{
    if (! surface_)
        return true;
    if (drawHook_)
        return drawHook_(*surface_);
    if (surface_->backend() == hal::RenderBackend::Gles2)
    {
        drawGles(frame);
        return true;
    }
    auto* fb = surface_->backBuffer();
    if (fb == nullptr || fb->pixels == nullptr)
        return true;
    // A dark background with a slowly moving bar along the bottom: the loop is alive.
    const int w = fb->size.width, h = fb->size.height;
    const int barX = static_cast<int>((frame * 4) % static_cast<std::uint64_t>(w > 0 ? w : 1));
    for (int y = 0; y < h; ++y)
    {
        // Rows are 4-byte aligned (stride = width × 4): the void* step says so (-Wcast-align on ARM).
        auto* row = static_cast<std::uint32_t*>(static_cast<void*>(static_cast<std::uint8_t*>(fb->pixels) +
                                                                      y * fb->strideBytes));
        if (fb->format == hal::PixelFormat::Xrgb8888)
            for (int x = 0; x < w; ++x)
                row[x] = (y >= h - 6 && x >= barX && x < barX + 80) ? 0x00E05A1Eu : 0x00141418u;
    }
    surface_->present({});
    return true;
}

LoopResult Loop::run()
{
    LoopResult r;
    auto& clock = platform_.clock();
    const auto start = clock.monotonicNs();
    const auto frameNs = static_cast<std::int64_t>(1e9 / options_.frameHz);
    const auto idleFrameNs =
        options_.idleFrameHz > 0.0 ? static_cast<std::int64_t>(1e9 / options_.idleFrameHz) : frameNs;
    const auto endNs = options_.runSeconds > 0 ? start + static_cast<std::int64_t>(options_.runSeconds * 1e9) : 0;
    auto next = start;
    auto* panel = platform_.panel();
    int consecutiveIdle = 0;
    bool inIdle = false;
    while (! quit_.load(std::memory_order_relaxed))
    {
        if (! platform_.pumpEvents())
        {
            r.windowClosed = true;
            break;
        }
        bool hadInput = false;
        if (panel != nullptr)
        {
            hal::ControlEvent e;
            while (panel->pop(e))
            {
                hadInput = true;
                ++r.panelEvents;
                APP_LOG_DEBUG("input", "%s %.*s %d (source %u)", hal::kindName(e.kind).data(),
                              static_cast<int>(hal::nameOf(e.control).size()), hal::nameOf(e.control).data(), e.value,
                              e.source);
                if (controlHook_)
                    controlHook_(e);
            }
        }
        if (auto* strip = platform_.strip(); strip != nullptr)
        {
            hal::StripEvent s;
            hal::ControlEvent e;
            while (strip->pop(s))
            {
                hadInput = true;
                if (! stripInput_.translate(s, e))
                    continue;
                APP_LOG_DEBUG("input", "%s strip %d (source %u)", hal::kindName(e.kind).data(), e.value, e.source);
                if (controlHook_)
                    controlHook_(e);
            }
        }
        if (auto* touch = platform_.touch(); touch != nullptr)
        {
            hal::TouchEvent t;
            while (touch->pop(t))
            {
                hadInput = true;
                if (touchHook_)
                    touchHook_(t);
            }
        }
        if (frameHook_)
            frameHook_();
        const bool drew = drawFrame(r.frames++);
        base::Log::instance().drainRealtime();
        if (termination_ != nullptr)
            if (const int sig = termination_->consume(); sig != 0)
            {
                r.signal = sig;
                break;
            }
        if (endNs != 0 && clock.monotonicNs() >= endNs)
            break;
        const bool canIdle =
            ! hadInput && ! drew && options_.idleFrameHz > 0.0 && (! idlePredicate_ || idlePredicate_());
        std::int64_t stepNs = frameNs;
        if (canIdle)
        {
            if (consecutiveIdle < options_.idleThresholdFrames)
                ++consecutiveIdle;
            if (consecutiveIdle >= options_.idleThresholdFrames)
            {
                stepNs = idleFrameNs;
                ++r.idleFrames;
                inIdle = true;
            }
        }
        else
        {
            consecutiveIdle = 0;
            if (inIdle)
            {
                inIdle = false;
                next = clock.monotonicNs();
            }
        }
        next += stepNs;
        const auto now = clock.monotonicNs();
        if (now - next > 4 * stepNs)
            next = now; // fell behind (debugger, suspend): do not run a burst of frames
        clock.sleepUntilNs(next);
    }
    return r;
}
} // namespace app
