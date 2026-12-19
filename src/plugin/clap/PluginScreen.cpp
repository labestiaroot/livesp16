#include "plugin/clap/PluginScreen.h"

#include <algorithm>
#include <cstddef>

namespace plugin::clap
{
PluginScreen::PluginScreen(Instance& instance) : inst_(instance)
{
    lastRestarts_ = inst_.restarts();
    ext_ = screenV2(inst_);
    v1_ = screenV1(inst_);
    dirty_.resize(SIXTEEN_SCREEN_MAX_DIRTY);
}

void PluginScreen::syncExtensions()
{
    const std::uint32_t r = inst_.restarts();
    if (r == lastRestarts_)
        return;
    lastRestarts_ = r;
    const auto* nextExt = screenV2(inst_);
    const auto* nextV1 = screenV1(inst_);
    if (nextExt == ext_ && nextV1 == v1_)
        return;
    const bool wasOpen = open_;
    const std::uint16_t prevW = surface_.width;
    const std::uint16_t prevH = surface_.height;
    if (wasOpen)
        close();
    ext_ = nextExt;
    v1_ = nextV1;
    if (wasOpen && available())
        open(prevW > 0 ? prevW : SIXTEEN_SCREEN_DEFAULT_WIDTH,
             prevH > 0 ? prevH : SIXTEEN_SCREEN_DEFAULT_HEIGHT);
}

PluginScreen::~PluginScreen() { close(); }

bool PluginScreen::open(std::uint16_t maxWidth, std::uint16_t maxHeight)
{
    syncExtensions();
    if (ext_ == nullptr &&
        (v1_ == nullptr || maxWidth < SIXTEEN_SCREEN_V1_WIDTH || maxHeight < SIXTEEN_SCREEN_V1_HEIGHT))
        return false;
    close();
    std::uint16_t w = maxWidth, h = maxHeight;
    if (v1_ != nullptr)
    {
        w = SIXTEEN_SCREEN_V1_WIDTH;
        h = SIXTEEN_SCREEN_V1_HEIGHT;
    }
    else if (ext_->preferred_size != nullptr)
    {
        std::uint16_t pw = 0, ph = 0;
        if (ext_->preferred_size(inst_.plugin(), &pw, &ph))
        {
            w = std::clamp<std::uint16_t>(pw, kMinSide, maxWidth);
            h = std::clamp<std::uint16_t>(ph, kMinSide, maxHeight);
        }
    }
    pixels_.assign(static_cast<std::size_t>(w) * h, 0xff000000u);
    surface_ = {};
    surface_.struct_size = sizeof(sixteen_screen_surface_t);
    surface_.version = SIXTEEN_SCREEN_VERSION;
    surface_.pixels = pixels_.data();
    surface_.width = w;
    surface_.height = h;
    surface_.stride = w;
    surfaceV1_ = {};
    surfaceV1_.pixels = pixels_.data();
    surfaceV1_.width = w;
    surfaceV1_.height = h;
    surfaceV1_.stride = w;
    open_ = true;
    full_ = pending_ = true;
    rendered_ = false;
    if (v1_ != nullptr)
    {
        if (v1_->on_open != nullptr)
            v1_->on_open(inst_.plugin());
    }
    else if (ext_->on_open != nullptr)
        ext_->on_open(inst_.plugin(), w, h);
    return true;
}

void PluginScreen::close()
{
    if (! open_)
        return;
    open_ = false;
    if (v1_ != nullptr)
    {
        if (v1_->on_close != nullptr)
            v1_->on_close(inst_.plugin());
    }
    else if (ext_->on_close != nullptr)
        ext_->on_close(inst_.plugin());
}

std::span<const sixteen_screen_rect_t> PluginScreen::frameV1(std::uint32_t nowMs, bool audioLoadHigh)
{
    static_cast<void>(inst_.takeRedrawRequest()); // /1 has no request_redraw: every frame is due
    if (! open_)
        return {};
    const std::uint32_t interval = audioLoadHigh ? kLoadedFrameMs : kMinFrameMs;
    if (rendered_ && ! full_ && nowMs - lastRenderMs_ < interval)
        return {};
    surfaceV1_.now_ms = surface_.now_ms = nowMs;
    const bool full = full_;
    full_ = pending_ = false;
    rendered_ = true;
    lastRenderMs_ = nowMs;
    ++renders_;
    if (! v1_->render(inst_.plugin(), &surfaceV1_, full) && ! full)
        return {};
    dirty_[0] = {0, 0, surface_.width, surface_.height};
    ++serial_;
    return {dirty_.data(), 1};
}

template <typename Fn> bool PluginScreen::inputV1(Fn&& call)
{
    // PR #16's beforeScreenInput / afterScreenInput: what the plug-in changed in its own values meanwhile is taken
    // in (and supersedes an edit still queued for the same parameter).
    inst_.pluginValues(before_);
    const bool used = call();
    inst_.adoptPluginValues(before_);
    pending_ = pending_ || used;
    return used;
}

std::span<const sixteen_screen_rect_t> PluginScreen::frame(std::uint32_t nowMs, bool audioLoadHigh)
{
    syncExtensions();
    if (v1_ != nullptr)
        return frameV1(nowMs, audioLoadHigh);
    if (inst_.takeRedrawRequest())
        pending_ = true;
    if (! open_ || ! (pending_ || full_))
        return {};
    const std::uint32_t interval = audioLoadHigh ? kLoadedFrameMs : kMinFrameMs;
    if (rendered_ && ! full_ && nowMs - lastRenderMs_ < interval)
        return {}; // throttled: stays pending
    surface_.now_ms = nowMs;
    const bool full = full_;
    full_ = pending_ = false;
    rendered_ = true;
    lastRenderMs_ = nowMs;
    ++renders_;
    const auto max = static_cast<std::uint32_t>(dirty_.size());
    std::uint32_t n = ext_->render(inst_.plugin(), &surface_, full, dirty_.data(), max);
    if (n == 0 && ! full)
        return {};
    const sixteen_screen_rect_t whole {0, 0, surface_.width, surface_.height};
    if (full || n > max)
    {
        dirty_[0] = whole;
        n = 1;
    }
    for (std::uint32_t i = 0; i < n; ++i)
    {
        auto& r = dirty_[i];
        const int x0 = std::clamp<int>(r.x, 0, surface_.width), y0 = std::clamp<int>(r.y, 0, surface_.height);
        const int x1 = std::clamp<int>(r.x + r.width, 0, surface_.width);
        const int y1 = std::clamp<int>(r.y + r.height, 0, surface_.height);
        r = {static_cast<std::int16_t>(x0), static_cast<std::int16_t>(y0), static_cast<std::uint16_t>(x1 - x0),
             static_cast<std::uint16_t>(y1 - y0)};
    }
    ++serial_;
    return {dirty_.data(), n};
}

bool PluginScreen::touch(std::int32_t phase, std::int32_t x, std::int32_t y)
{
    syncExtensions();
    if (open_ && v1_ != nullptr)
        return v1_->touch != nullptr && inputV1([&] { return v1_->touch(inst_.plugin(), phase, x, y); });
    if (! open_ || ext_->struct_size < offsetof(sixteen_plugin_screen_t, touch) + sizeof(ext_->touch) ||
        ext_->touch == nullptr)
        return false;
    const bool used = ext_->touch(inst_.plugin(), phase, x, y);
    pending_ = pending_ || used;
    return used;
}

bool PluginScreen::selectorTurn(std::int32_t delta)
{
    syncExtensions();
    if (open_ && v1_ != nullptr)
        return v1_->selector_turn != nullptr && inputV1([&] { return v1_->selector_turn(inst_.plugin(), delta); });
    if (! open_ || ext_->struct_size < offsetof(sixteen_plugin_screen_t, selector_turn) + sizeof(ext_->selector_turn) ||
        ext_->selector_turn == nullptr)
        return false;
    const bool used = ext_->selector_turn(inst_.plugin(), delta);
    pending_ = pending_ || used;
    return used;
}

bool PluginScreen::selectorPush()
{
    syncExtensions();
    if (open_ && v1_ != nullptr)
        return v1_->selector_push != nullptr && inputV1([&] { return v1_->selector_push(inst_.plugin()); });
    if (! open_ || ext_->struct_size < offsetof(sixteen_plugin_screen_t, selector_push) + sizeof(ext_->selector_push) ||
        ext_->selector_push == nullptr)
        return false;
    const bool used = ext_->selector_push(inst_.plugin());
    pending_ = pending_ || used;
    return used;
}
} // namespace plugin::clap
