// Touch events on the screen (v1 ui/shell/Popup.h touch::): Control::Screen Touch events carry the logical 800 × 480
// point; value = up / down / drag. Canvas lpx = point × 1.6.
#pragma once

#include "hal/Controls.h"

#include <cstdint>

namespace gui::touch
{
inline constexpr std::int16_t kUp = 0, kDown = 1, kDrag = 2;
inline constexpr float kToCanvas = 1280.0f / 800.0f;
inline bool isTouch(const hal::ControlEvent& e) noexcept
{
    return e.kind == hal::ControlEvent::Kind::Touch && e.control == hal::Control::Screen;
}
inline float x(const hal::ControlEvent& e) noexcept { return static_cast<float>(e.x) * kToCanvas; }
inline float y(const hal::ControlEvent& e) noexcept { return static_cast<float>(e.y) * kToCanvas; }
} // namespace gui::touch

