// The unit's audio devices (plan §8, §13.1): "default" (= "int") the internal CodecGroup, every class-compliant USB
// audio interface on the USB-A port ("alsa:hw:CARD=<id>,DEV=0", as master or as a bridged secondary, through the
// shared ALSA PCM device), and the software devices (null, file, offline). Hot-plug: the kernel's sound uevents.
//
// Settings: main_pcm / phones_pcm / line_in_pcm / filter_loop (the send/return PCM; none = off),
// audio_map=<port>:<L>/<R>,…, main_gain, phones_gain,
// filter_board=0 (no GPIO / DAC writes).
#pragma once

#include "hal/Platform.h"
#include "platform/imx6/audio/AnalogLoop.h"
#include "platform/imx6/audio/CodecGroup.h"
#include "platform/shared/linux/system/Uevent.h"

#include <memory>

namespace platform::imx6
{
class Imx6AudioSystem final : public hal::AudioSystem
{
public:
    Imx6AudioSystem(const base::threads::ThreadMap& map, const hal::PlatformSettings& settings);
    std::vector<hal::AudioDeviceInfo> list() override;
    base::Result<std::unique_ptr<hal::AudioDevice>> open(const hal::AudioRequest& request) override;
    int changeHandle() const noexcept override { return watch_.handle(); }
    std::uint64_t changeCount() noexcept override { return watch_.count(); }
    std::string describe() const;

private:
    hal::AudioDeviceInfo internal() const;

    const base::threads::ThreadMap& map_;
    CodecOptions codec_;
    std::unique_ptr<Imx6AnalogLoop> loop_;
    std::string mapNote_;
    shared::linux_sys::HotplugWatch watch_ {"sound"};
};
} // namespace platform::imx6
