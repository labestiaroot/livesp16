// Synthetic RX frames built from the documented layout (sp16-emulator panel_map.py E1–E11), never captured traffic.
#pragma once

#include "platform/imx6/io/PanelCodec.h"

#include <array>
#include <cstdint>

namespace paneltest
{
struct RxFrame
{
    std::array<std::uint8_t, 128> b {};
    RxFrame()
    {
        b[0] = 1;
        word(38, 1023); // DRIVE at minimum (inverted word), MAIN VOLUME full, HP CUTOFF at minimum
        word(40, 1023);
        word(42, 1023);
        button(5, 4, true); // the power key idle (active-low)
    }
    void word(int offset, int v)
    {
        b[static_cast<std::size_t>(offset)] = static_cast<std::uint8_t>((v >> 8) & 0xff);
        b[static_cast<std::size_t>(offset + 1)] = static_cast<std::uint8_t>(v & 0xff);
    }
    void button(int byte, int bit, bool on)
    {
        auto& x = b[static_cast<std::size_t>(byte)];
        x = static_cast<std::uint8_t>(on ? x | (1u << bit) : x & ~(1u << bit));
    }
    void pad(int n1, int pressure, int contact)
    {
        word(0x06 + 2 * (n1 - 1), pressure);
        word(0x3f + 2 * (n1 - 1), contact);
    }
    void counter(int offset, int v) { word(offset, v & 0xffff); }
    void touch(int rx, int ry)
    {
        word(0x2c, rx);
        word(0x2e, ry);
    }
    const std::uint8_t* finish()
    {
        platform::imx6::io::sealFrame(b.data());
        return b.data();
    }
};

// The emulator's inverse of the factory calibration (panel_map.screen_to_touch_raw).
inline std::pair<int, int> rawTouch(int x, int y)
{
    const double rx = 940 - (x - 40) * (940.0 - 72.0) / 720.0, ry = 87 + (y - 29) * (866.0 - 87.0) / 405.0;
    return {static_cast<int>(rx + 0.5), static_cast<int>(ry + 0.5)};
}
} // namespace paneltest
