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
    lastRestarts_ = inst_.restarts();
    v1_ = screenV1(inst_);
    if (v1_ != nullptr && v1_->knobs == nullptr)
        v1_ = nullptr;
    lastSuggested_ = inst_.suggestedPage();
    refresh();
}

void RemoteControls::syncExtensions()
{
    const std::uint32_t r = inst_.restarts();
    if (r == lastRestarts_)
        return;
    lastRestarts_ = r;
    v1_ = screenV1(inst_);
    if (v1_ != nullptr && v1_->knobs == nullptr)
        v1_ = nullptr;
    refresh();
}

RemoteControls::~RemoteControls() { endGestures(); }

bool RemoteControls::readBank(ControlPage& out) const
{
    if (v1_ == nullptr)
        return false;
    std::array<std::uint32_t, SIXTEEN_SCREEN_V1_KNOB_COUNT> ids;
    ids.fill(SIXTEEN_SCREEN_V1_INVALID_PARAM_ID);
    char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE] = {};
    if (! v1_->knobs(inst_.plugin(), ids.data(), tab))
        return false;
    out = ControlPage();
    out.name = fixedString(tab);
    if (out.name.empty())
        out.name = inst_.info().name; // PR #16 showed the plug-in's name for an empty tab
    out.params.fill(CLAP_INVALID_ID);
    for (std::size_t k = 0; k < ids.size(); ++k)
        out.params[k] = inst_.param(ids[k]) != nullptr ? ids[k] : CLAP_INVALID_ID;
    return true;
}

bool RemoteControls::syncScreenBank()
{
    if (v1_ == nullptr)
        return false;
    ControlPage b;
    const bool offered = readBank(b);
    if (! offered)
    {
        if (! bank_)
            return false;
        bank_ = false;
        refresh(); // the bank is gone: v2's pages
        return true;
    }
    if (bank_ && pages_.size() == 1 && pages_[0].name == b.name && pages_[0].params == b.params)
        return false;
    pages_.assign(1, std::move(b));
    page_ = 0;
    bank_ = pluginPages_ = true;
    return true;
}

void RemoteControls::refresh()
{
    const ControlPage* current = page();
    const clap_id keep = current != nullptr ? current->pageId : CLAP_INVALID_ID;
    pages_.clear();
    pluginPages_ = false;
    bank_ = false;
    if (ControlPage b; readBank(b))
    {
        pages_.push_back(std::move(b));
        page_ = 0;
        bank_ = pluginPages_ = true;
        return;
    }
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
    syncExtensions();
    if (inst_.takeRemoteControlsChanged())
        refresh();
    else
        syncScreenBank();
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
    syncExtensions();
    syncScreenBank(); // the knob turns the parameter the plug-in's /1 bank names now (PR #16)
    const ParamInfo* p = paramFor(knob, shift);
    if (p == nullptr || p->readOnly() || detents == 0)
        return false;
    auto& g = gestures_[static_cast<std::size_t>(knob)];
    const bool started = g.id != p->id;
    if (started)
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
    if (! inst_.edit(p->id, v))
    {
        if (started)
        {
            static_cast<void>(inst_.endEdit(p->id));
            g.id = CLAP_INVALID_ID;
        }
        return false;
    }
    return true;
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
