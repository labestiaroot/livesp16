#include "gui/core/Navigator.h"

namespace gui
{
Navigator::Navigator(const ScreenRegistry& screens) : screens_(screens)
{
    setCurrent(resolve(kRoot), 0);
}

void Navigator::setCurrent(const ScreenSpec* s, int direction)
{
    if (s == nullptr)
        return;
    current_ = s;
    direction_ = direction;
    ++changes_;
    std::array<const ScreenSpec*, kMaxDepth> chain {};
    std::size_t n = 0;
    for (const ScreenSpec* c = s; c != nullptr && n < kMaxDepth; c = c->parent.empty() ? nullptr : resolve(c->parent))
        chain[n++] = c;
    depth_ = n;
    for (std::size_t i = 0; i < n; ++i)
    {
        titles_[i] = chain[n - 1 - i]->title;
        ids_[i] = chain[n - 1 - i]->id;
    }
}

void Navigator::eraseHistory(std::string_view id) noexcept
{
    std::size_t out = 0;
    for (std::size_t i = 0; i < historyCount_; ++i)
        if (history_[i] != id)
            history_[out++] = history_[i];
    historyCount_ = out;
}

void Navigator::pushHistory(std::string_view id) noexcept
{
    if (id.empty())
        return;
    if (historyCount_ > 0 && history_[historyCount_ - 1] == id)
        return;
    eraseHistory(id);
    if (historyCount_ == history_.size())
    {
        for (std::size_t i = 1; i < historyCount_; ++i)
            history_[i - 1] = history_[i];
        --historyCount_;
    }
    history_[historyCount_++] = id;
}

bool Navigator::open(std::string_view id)
{
    if (const auto* s = resolve(id))
    {
        if (s == current_)
            return true;
        int dir = 0;
        for (const ScreenSpec* c = s; c != nullptr; c = c->parent.empty() ? nullptr : resolve(c->parent))
            if (c == current_)
            {
                dir = 1;
                break;
            }
        if (presenter_ != nullptr)
            presenter_->dismissAll();
        if (s->id == kRoot || s->parent.empty())
            historyCount_ = 0;
        else if (current_ != nullptr)
        {
            eraseHistory(s->id);
            pushHistory(current_->id);
        }
        setCurrent(s, dir);
        return true;
    }
    return presenter_ != nullptr && presenter_->present(id);
}

void Navigator::back()
{
    if (presenter_ != nullptr && presenter_->popupOpen())
    {
        presenter_->dismissTop();
        return;
    }
    while (historyCount_ > 0)
    {
        const std::string_view prevId = history_[--historyCount_];
        if (const auto* prev = resolve(prevId); prev != nullptr && prev != current_)
        {
            setCurrent(prev, -1);
            return;
        }
    }
    if (current_ == nullptr || current_->parent.empty())
        return; // HOME is the base of every screen
    setCurrent(resolve(current_->parent), -1);
}

void Navigator::home()
{
    historyCount_ = 0;
    if (presenter_ != nullptr)
        presenter_->dismissAll();
    if (const auto* root = resolve(kRoot); root != nullptr && root != current_)
        setCurrent(root, 0);
}

const ScreenSpec& Navigator::current() const
{
    static const ScreenSpec empty {.id = {},
                                   .title = {},
                                   .parent = {},
                                   .body = BodyTemplate::Full,
                                   .contextBar = ContextBarKind::Menu,
                                   .rail = {},
                                   .bodyComponent = {},
                                   .strip = {}};
    return current_ != nullptr ? *current_ : empty;
}

int Navigator::focusOf(std::string_view id) const noexcept
{
    for (std::size_t i = 0; i < memoryCount_; ++i)
        if (memory_[i].id == id)
            return memory_[i].focus;
    return -1;
}

void Navigator::rememberFocus(int focus) noexcept
{
    if (current_ == nullptr)
        return;
    for (std::size_t i = 0; i < memoryCount_; ++i)
    {
        if (memory_[i].id == current_->id)
        {
            const Memory entry {current_->id, focus};
            for (std::size_t j = i + 1; j < memoryCount_; ++j)
                memory_[j - 1] = memory_[j];
            memory_[memoryCount_ - 1] = entry;
            return;
        }
    }
    if (memoryCount_ == memory_.size())
    {
        // Explicit LRU eviction: drop oldest entry at index 0 to keep the most recent kMaxMemory screens.
        for (std::size_t j = 1; j < memoryCount_; ++j)
            memory_[j - 1] = memory_[j];
        --memoryCount_;
    }
    memory_[memoryCount_++] = {current_->id, focus};
}
} // namespace gui
