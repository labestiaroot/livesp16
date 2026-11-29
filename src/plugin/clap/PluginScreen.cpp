#include "plugin/clap/PluginScreen.h"

#include <algorithm>
#include <cstddef>

namespace plugin::clap
{
PluginScreen::PluginScreen(Instance& instance) : inst_(instance)
{
    const auto* e = static_cast<const sixteen_plugin_screen_t*>(inst_.extension(SIXTEEN_EXT_SCREEN));
    // Every field up to render must be there; later ones (touch, selector) are checked by size when called.
    if (e != nullptr && e->version >= SIXTEEN_SCREEN_VERSION &&
        e->struct_size >= offsetof(sixteen_plugin_screen_t, render) + sizeof(e->render) && e->render != nullptr)
        ext_ = e;
    dirty_.resize(SIXTEEN_SCREEN_MAX_DIRTY);
}

PluginScreen::~PluginScreen() { close(); }

bool PluginScreen::open(std::uint16_t maxWidth, std::uint16_t maxHeight)
{
    if (ext_ == nullptr)
        return false;
    close();
    std::uint16_t w = maxWidth, h = maxHeight;
    if (ext_->preferred_size != nullptr)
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
    open_ = true;
    full_ = pending_ = true;
    rendered_ = false;
    if (ext_->on_open != nullptr)
        ext_->on_open(inst_.plugin(), w, h);
    return true;
}

void PluginScreen::close()
{
    if (! open_)
        return;
    open_ = false;
    if (ext_->on_close != nullptr)
        ext_->on_close(inst_.plugin());
}

std::span<const sixteen_screen_rect_t> PluginScreen::frame(std::uint32_t nowMs, bool audioLoadHigh)
{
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
    if (! open_ || ext_->struct_size < offsetof(sixteen_plugin_screen_t, touch) + sizeof(ext_->touch) ||
        ext_->touch == nullptr)
        return false;
    const bool used = ext_->touch(inst_.plugin(), phase, x, y);
    pending_ = pending_ || used;
    return used;
}

bool PluginScreen::selectorTurn(std::int32_t delta)
{
    if (! open_ || ext_->struct_size < offsetof(sixteen_plugin_screen_t, selector_turn) + sizeof(ext_->selector_turn) ||
        ext_->selector_turn == nullptr)
        return false;
    const bool used = ext_->selector_turn(inst_.plugin(), delta);
    pending_ = pending_ || used;
    return used;
}

bool PluginScreen::selectorPush()
{
    if (! open_ || ext_->struct_size < offsetof(sixteen_plugin_screen_t, selector_push) + sizeof(ext_->selector_push) ||
        ext_->selector_push == nullptr)
        return false;
    const bool used = ext_->selector_push(inst_.plugin());
    pending_ = pending_ || used;
    return used;
}
} // namespace plugin::clap
