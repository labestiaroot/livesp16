#include "platform/linux/midi/LinuxMidiSystem.h"

#include "platform/linux/audio/LinuxAudioSystem.h"
#if APP_LINUX_JACK
#include "platform/linux/audio/JackMidi.h"
#endif
#include "platform/shared/linux/midi/RawMidi.h"

#include <sys/epoll.h>
#include <unistd.h>

namespace platform::linux_desktop
{
namespace alsa = platform::shared::linux_alsa;

LinuxMidiSystem::LinuxMidiSystem(LinuxAudioSystem* audio) : watch_({"sound"}), audio_(audio)
{
    const int a = watch_.handle(), b = announce_.handle();
    if (a < 0 || b < 0)
    {
        handle_ = a >= 0 ? a : b;
        return;
    }
    handle_ = ::epoll_create1(EPOLL_CLOEXEC);
    for (const int fd : {a, b})
    {
        epoll_event ev {};
        ev.events = EPOLLIN;
        ev.data.fd = fd;
        if (handle_ >= 0)
            ::epoll_ctl(handle_, EPOLL_CTL_ADD, fd, &ev);
    }
}

LinuxMidiSystem::~LinuxMidiSystem()
{
    if (handle_ >= 0 && handle_ != watch_.handle() && handle_ != announce_.handle())
        ::close(handle_);
}

std::vector<hal::MidiPortInfo> LinuxMidiSystem::list()
{
    std::vector<hal::MidiPortInfo> out {alsa::seqVirtualInfo()};
    for (auto& e : alsa::listSequencer())
        out.push_back(std::move(e.info));
    for (auto& e : alsa::listRawMidi())
        out.push_back(std::move(e.info));
#if APP_LINUX_JACK
    if (audio_ != nullptr && audio_->jackMidi())
        out.push_back(JackMidiPorts::portInfo());
#endif
    return out;
}

base::Result<std::unique_ptr<hal::MidiPort>> LinuxMidiSystem::open(const std::string& id)
{
    if (id == alsa::kSeqVirtualId || id == "raw:virtual")
        return alsa::openSeqVirtual();
#if APP_LINUX_JACK
    if (id == kJackMidiId)
    {
        if (auto ports = audio_ != nullptr ? audio_->jackMidi() : nullptr)
            return JackMidiPorts::openPort(std::move(ports));
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("JACK MIDI needs the JACK audio device", id);
    }
#endif
    if (id.starts_with("seq:"))
    {
        for (const auto& e : alsa::listSequencer())
            if (e.info.id == id)
                return alsa::openSeqPort(e);
    }
    else
        for (const auto& e : alsa::listRawMidi())
            if (e.info.id == id)
                return alsa::openRawMidi(e.info, e.device);
    return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port not found", id);
}
} // namespace platform::linux_desktop
