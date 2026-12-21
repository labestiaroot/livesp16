// SPDX-License-Identifier: MIT
//
// The example synth's body screen (org.sixteen.screen/2): eight bars, one per parameter, the selected one
// highlighted. render() repaints only the bars whose height changed and reports them as dirty rectangles; touch
// and the selector move the highlight.
#include "ExampleSynth.h"

#include <algorithm>

namespace sp16example
{
namespace
{
constexpr uint32_t kBack = 0xff101418u, kBar = 0xff3aa7ffu, kSelected = 0xffffb020u, kTrack = 0xff232a33u;

Plugin* trySelf(const void* p) noexcept
{
    if (p == nullptr)
        return nullptr;
    return static_cast<Plugin*>(static_cast<const clap_plugin_t*>(p)->plugin_data);
}

void fill(const sixteen_screen_surface_t* s, int x, int y, int w, int h, uint32_t c)
{
    for (int yy = std::max(0, y); yy < std::min<int>(s->height, y + h); ++yy)
        for (int xx = std::max(0, x); xx < std::min<int>(s->width, x + w); ++xx)
            s->pixels[static_cast<size_t>(yy) * s->stride + static_cast<size_t>(xx)] = c;
}

struct Layout
{
    int slot, barW, top, bottom;
};
Layout layout(const sixteen_screen_surface_t* s)
{
    const int slot = s->width / static_cast<int>(kParamCount);
    const int top = std::min<int>(20, static_cast<int>(s->height) / 2);
    const int bottom = std::max(top, static_cast<int>(s->height) - top);
    return {slot, slot * 2 / 3, top, bottom};
}

int barHeight(const Plugin& p, uint32_t k, const Layout& l)
{
    const auto& spec = kParams[k];
    const double n = (p.core.value(k) - spec.min) / (spec.max - spec.min);
    return static_cast<int>(n * (l.bottom - l.top) + 0.5);
}

uint32_t render(const void* plugin, const sixteen_screen_surface_t* s, bool full, sixteen_screen_rect_t* dirty,
                uint32_t maxDirty)
{
    auto* ptr = trySelf(plugin);
    if (ptr == nullptr || s == nullptr || s->pixels == nullptr || s->width == 0 || s->height == 0 ||
        s->stride < s->width)
        return 0;
    auto& p = *ptr;
    const Layout l = layout(s);
    if (full)
        fill(s, 0, 0, s->width, s->height, kBack);
    uint32_t n = 0;
    bool overflow = false;
    for (uint32_t k = 0; k < kParamCount; ++k)
    {
        const int h = barHeight(p, k, l) + (static_cast<int>(k) == p.selected ? 1 << 16 : 0);
        if (! full && h == p.drawn[k])
            continue;
        p.drawn[k] = h;
        const int x = static_cast<int>(k) * l.slot + (l.slot - l.barW) / 2;
        const int bar = h & 0xffff;
        fill(s, x, l.top, l.barW, l.bottom - l.top, kTrack);
        fill(s, x, l.bottom - bar, l.barW, bar, static_cast<int>(k) == p.selected ? kSelected : kBar);
        if (dirty != nullptr && n < maxDirty)
            dirty[n++] = {static_cast<int16_t>(x), static_cast<int16_t>(l.top), static_cast<uint16_t>(l.barW),
                          static_cast<uint16_t>(l.bottom - l.top)};
        else
            overflow = true;
    }
    if (full || overflow)
    {
        if (dirty != nullptr && maxDirty > 0)
        {
            dirty[0] = {0, 0, s->width, s->height};
            return 1;
        }
        return 0;
    }
    return n;
}

void select(Plugin& p, int k)
{
    p.selected = std::clamp(k, 0, static_cast<int>(kParamCount) - 1);
}
} // namespace

const sixteen_plugin_screen_t kScreenExt{
    sizeof(sixteen_plugin_screen_t),
    SIXTEEN_SCREEN_VERSION,
    nullptr, // the host's default canvas
    [](const void* p, uint16_t w, uint16_t h)
    {
        auto* st = trySelf(p);
        if (st == nullptr)
            return;
        st->width = w;
        st->height = h;
        st->drawn.fill(-1);
    },
    [](const void*) {},
    render,
    [](const void* p, int32_t phase, int32_t x, int32_t)
    {
        auto* st = trySelf(p);
        if (st == nullptr || phase != SIXTEEN_TOUCH_DOWN)
            return false;
        const int colW = st->width / static_cast<int>(kParamCount);
        if (colW <= 0)
            return false;
        select(*st, x / colW);
        return true;
    },
    [](const void* p, int32_t delta)
    {
        auto* st = trySelf(p);
        if (st == nullptr)
            return false;
        select(*st, st->selected + delta);
        return true;
    },
    [](const void*) { return false; },
};
} // namespace sp16example
