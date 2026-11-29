#include "midi/Merge.h"

namespace midi
{
Routing route(DinOutMode din, UsbOutMode usb, int dinPort, int usbPort, bool hardwareThruAvailable,
              std::uint32_t otherOutputs) noexcept
{
    using engine::midi_rt::kMaxPorts;
    Routing r;
    const auto bit = [](int p) noexcept { return p >= 0 && p < kMaxPorts ? 1u << p : 0u; };
    const auto slot = [](int p) noexcept { return static_cast<std::size_t>(p); };
    r.unitOut = otherOutputs & ~(bit(dinPort) | bit(usbPort));
    if (dinPort >= 0 && dinPort < kMaxPorts)
    {
        switch (din)
        {
            case DinOutMode::Out: r.unitOut |= bit(dinPort); break;
            case DinOutMode::OutMidiIn:
                r.unitOut |= bit(dinPort);
                r.from[slot(dinPort)] = bit(dinPort);
                break;
            case DinOutMode::OutUsbIn:
                r.unitOut |= bit(dinPort);
                r.from[slot(dinPort)] = bit(usbPort);
                break;
            case DinOutMode::ThruMidiIn:
                r.thru |= bit(dinPort);
                r.hardwareThru = hardwareThruAvailable;
                r.from[slot(dinPort)] = hardwareThruAvailable ? 0u : bit(dinPort);
                break;
            case DinOutMode::ThruUsbIn:
                r.thru |= bit(dinPort);
                r.from[slot(dinPort)] = bit(usbPort);
                break;
        }
    }
    if (usbPort >= 0 && usbPort < kMaxPorts)
    {
        r.unitOut |= bit(usbPort);
        if (usb == UsbOutMode::OutMidiIn)
            r.from[slot(usbPort)] = bit(dinPort);
    }
    return r;
}
} // namespace midi
