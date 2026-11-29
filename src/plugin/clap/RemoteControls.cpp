#include "plugin/clap/RemoteControls.h"

#include <algorithm>
#include <cmath>

namespace plugin::clap
{
namespace
{
template <std::size_t N>
std::string fixedString(const char (&s)[N])
{
    return std::string(s, static_cast<std::size_t>(std::find(s, s + N, '\0') - s));
}
} // namespace

RemoteControls::RemoteControls(Instance& instance) : inst_(instance)
{
    lastSuggested_ = inst_.suggestedPage();
    refresh();
}

RemoteControls::~RemoteControls() { endGestures(); }

void RemoteControls::refresh()
{
    const clap_id keep = page() != nullptr ? page()->pageId : CLAP_INVALID_ID;
    pages_.clear();
    pluginPages_ = false;
    const auto* ext = static_cast<const clap_plugin_remote_controls_t*>(inst_.extension(CLAP_EXT_REMOTE_CONTROLS));
    if (ext != nullptr && ext->count != nullptr && ext->get != nullptr)
    {
        const std::uint32_t n = ext->count(inst_.plugin());
        for (std::uint32_t i = 0; i < n; ++i)
        {
            clap_remote_controls_page_t raw {};
            if (! ext->get(inst_.plugin(), i, &raw))
                continue;
            ControlPage p;
            p.section = fixedString(raw.section_name);
            p.name = fixedString(raw.page_name);
            p.pageId = raw.page_id;
            p.forPreset = raw.is_for_preset;
            for (int s = 0; s < kSlots; ++s)
            {
                const clap_id id = raw.param_ids[s];
                p.params[static_cast<std::size_t>(s)] = inst_.param(id) != nullptr ? id : CLAP_INVALID_ID;
            }
            pages_.push_back(std::move(p));
        }
        pluginPages_ = ! pages_.empty();
    }
    if (! pluginPages_)
        buildFallback();
    page_ = 0;
    for (int i = 0; i < pageCount(); ++i)
        if (pages_[static_cast<std::size_t>(i)].pageId == keep && keep != CLAP_INVALID_ID)
            page_ = i;
}

void RemoteControls::buildFallback()
{
    ControlPage cur;
    int used = 0;
    const auto flush = [&] {
        if (used == 0)
            return;
        cur.pageId = static_cast<clap_id>(pages_.size());
        cur.name = "Page " + std::to_string(pages_.size() + 1);
        pages_.push_back(cur);
        cur = ControlPage {};
        used = 0;
    };
    cur.params.fill(CLAP_INVALID_ID);
    for (const auto& p : inst_.params())
    {
        if (p.hidden() || p.readOnly() || (p.flags & CLAP_PARAM_IS_AUTOMATABLE) == 0)
            continue;
        if (used == 0)
        {
            cur.params.fill(CLAP_INVALID_ID);
            cur.section = p.module;
        }
        cur.params[static_cast<std::size_t>(used++)] = p.id;
        if (used == base::kKnobs)
            flush();
    }
    flush();
}

void RemoteControls::idle(std::uint32_t nowMs)
{
    if (inst_.takeRemoteControlsChanged())
        refresh();
    const clap_id s = inst_.suggestedPage();
    if (s != lastSuggested_)
    {
        lastSuggested_ = s;
        for (int i = 0; i < pageCount(); ++i)
            if (pages_[static_cast<std::size_t>(i)].pageId == s)
                selectPage(i);
    }
    for (auto& g : gestures_)
        if (g.id != CLAP_INVALID_ID && nowMs - g.lastMs >= kGestureEndMs)
        {
            inst_.endEdit(g.id);
            g.id = CLAP_INVALID_ID;
        }
}

const ControlPage* RemoteControls::page() const noexcept
{
    return page_ >= 0 && page_ < pageCount() ? &pages_[static_cast<std::size_t>(page_)] : nullptr;
}

bool RemoteControls::selectPage(int index)
{
    if (index < 0 || index >= pageCount())
        return false;
    if (index != page_)
        endGestures();
    page_ = index;
    return true;
}

int RemoteControls::slotFor(int knob, bool shift) noexcept
{
    if (knob < 0 || knob >= base::kKnobs)
        return -1;
    if (! shift)
        return knob;
    const int s = base::kKnobs + knob;
    return s < kSlots ? s : -1;
}

clap_id RemoteControls::idFor(int knob, bool shift) const noexcept
{
    const int s = slotFor(knob, shift);
    const auto* p = page();
    return s >= 0 && p != nullptr ? p->params[static_cast<std::size_t>(s)] : CLAP_INVALID_ID;
}

const ParamInfo* RemoteControls::paramFor(int knob, bool shift) const noexcept
{
    const clap_id id = idFor(knob, shift);
    return id == CLAP_INVALID_ID ? nullptr : inst_.param(id);
}

bool RemoteControls::turn(int knob, bool shift, int detents, std::uint32_t nowMs, bool fine)
{
    const ParamInfo* p = paramFor(knob, shift);
    if (p == nullptr || p->readOnly() || detents == 0)
        return false;
    auto& g = gestures_[static_cast<std::size_t>(knob)];
    if (g.id != p->id)
    {
        if (g.id != CLAP_INVALID_ID)
            inst_.endEdit(g.id);
        if (! inst_.beginEdit(p->id))
            return false;
        g.id = p->id;
    }
    g.lastMs = nowMs;
    const double range = p->maxValue - p->minValue;
    double step = p->stepped() ? 1.0 : range / kDetentsPerRange;
    if (fine && ! p->stepped())
        step /= kFineFactor;
    double v = inst_.value(p->id) + step * detents;
    v = std::clamp(v, p->minValue, p->maxValue);
    if (p->stepped())
        v = std::round(v);
    return inst_.edit(p->id, v);
}

void RemoteControls::endGestures()
{
    for (auto& g : gestures_)
        if (g.id != CLAP_INVALID_ID)
        {
            inst_.endEdit(g.id);
            g.id = CLAP_INVALID_ID;
        }
}
} // namespace plugin::clap
