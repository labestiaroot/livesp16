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
    if (current_ == nullptr || current_->parent.empty())
        return; // HOME is the base of every screen
    setCurrent(resolve(current_->parent), -1);
}

void Navigator::home()
{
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
        if (memory_[i].id == current_->id)
        {
            memory_[i].focus = focus;
            return;
        }
    if (memoryCount_ < memory_.size())
        memory_[memoryCount_++] = {current_->id, focus};
}
} // namespace gui
