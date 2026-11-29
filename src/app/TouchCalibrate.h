// TOUCH PANEL CALIBRATION's arithmetic: three targets touched under the current calibration give the affine
// correction that sends each touched point to its target; composed with the current raw → logical map it is the new
// calibration (hal::TouchCalibration). Pure functions; the screen and its commands are gui/screens/touchcal and
// app/views/SystemArea.
#pragma once

#include "hal/Input.h"

#include <array>
#include <optional>

namespace app::touchcal
{
struct Point
{
    float x = 0, y = 0; // logical 800 × 480
};

// The affine map with map(from[i]) = to[i]; none when the three points are (nearly) on one line.
std::optional<hal::TouchCalibration> solve(const std::array<Point, 3>& from, const std::array<Point, 3>& to) noexcept;
// after ∘ before: first `before`, then `after`.
hal::TouchCalibration compose(const hal::TouchCalibration& after, const hal::TouchCalibration& before) noexcept;
// The new calibration from the current one and the points touched for the targets; none when the touches are
// degenerate or ask for an implausible correction (a scale off by more than 2×, a shift past half the screen: a
// mis-touch, not a drifted panel).
std::optional<hal::TouchCalibration> recalibrate(const hal::TouchCalibration& current,
                                                 const std::array<Point, 3>& touched,
                                                 const std::array<Point, 3>& targets) noexcept;
} // namespace app::touchcal
