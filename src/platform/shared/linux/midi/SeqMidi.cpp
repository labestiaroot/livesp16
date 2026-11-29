#include "platform/shared/linux/midi/SeqMidi.h"

#include "base/os/Time.h"

#include <alsa/asoundlib.h>
#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>

namespace platform::shared::linux_alsa
{
namespace
{
constexpr unsigned kReadable = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
constexpr unsigned kWritable = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
constexpr int kSysexChunk = 256;
constexpr std::size_t kPendingBytes = 1 << 16;

int pollHandle(snd_seq_t* seq, short events) noexcept
{
    pollfd fd {};
    return snd_seq_poll_descriptors(seq, &fd, 1, events) == 1 ? fd.fd : -1;
}

bool isAnnounce(const snd_seq_event_t& ev) noexcept
{
    return ev.source.client == SND_SEQ_CLIENT_SYSTEM && ev.source.port == SND_SEQ_PORT_SYSTEM_ANNOUNCE;
}

class SeqMidiPort final : public hal::MidiPort
{
public:
    SeqMidiPort(hal::MidiPortInfo info, snd_seq_t* seq, int inPort, int outPort, snd_seq_addr_t target, bool toSubscribers)
        : info_(std::move(info)), seq_(seq), inPort_(inPort), outPort_(outPort), target_(target),
          toSubscribers_(toSubscribers), handle_(pollHandle(seq, POLLIN)), outHandle_(pollHandle(seq, POLLOUT)),
          pending_(kPendingBytes)
    {
        snd_midi_event_new(kSysexChunk, &encoder_);
        snd_midi_event_new(kSysexChunk, &decoder_);
        if (decoder_ != nullptr)
            snd_midi_event_no_status(decoder_, 1); // every message with its status byte
        snd_seq_ev_clear(&out_);
    }
    ~SeqMidiPort() override
    {
        if (encoder_ != nullptr)
            snd_midi_event_free(encoder_);
        if (decoder_ != nullptr)
            snd_midi_event_free(decoder_);
        snd_seq_close(seq_);
    }
    SeqMidiPort(const SeqMidiPort&) = delete;
    SeqMidiPort& operator= (const SeqMidiPort&) = delete;

    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    // An output-only port learns that its destination went from a refused send.
    int inputHandle() const noexcept override { return info_.input ? handle_ : -1; }
    int outputHandle() const noexcept override { return info_.output ? outHandle_ : -1; }
    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }

    int read(std::span<std::uint8_t> buffer, std::int64_t& timeNs) noexcept override
    {
        if (lost_.load(std::memory_order_relaxed))
            return -1;
        std::size_t n = 0;
        // Bytes left over from an event that did not fit last time come first.
        while (pendingHead_ < pendingTail_ && n < buffer.size())
            buffer[n++] = pending_[pendingHead_++];
        if (pendingHead_ == pendingTail_)
            pendingHead_ = pendingTail_ = 0;
        while (n < buffer.size())
        {
            snd_seq_event_t* ev = nullptr;
            const int r = snd_seq_event_input(seq_, &ev);
            if (r == -EAGAIN || r == -EINTR)
                break;
            if (r == -ENOSPC) // the kernel's input pool overflowed: events were dropped, the stream goes on
            {
                ++overflows_;
                continue;
            }
            if (r < 0)
            {
                lost_.store(true, std::memory_order_relaxed);
                return n > 0 ? static_cast<int>(n) : -1;
            }
            if (ev == nullptr)
                break;
            if (isAnnounce(*ev))
            {
                checkGone(*ev);
                continue;
            }
            if (! info_.input)
                continue;
            std::uint8_t tmp[16];
            const std::uint8_t* bytes = tmp;
            long len = 0;
            if (ev->type == SND_SEQ_EVENT_SYSEX)
            {
                bytes = static_cast<const std::uint8_t*>(ev->data.ext.ptr);
                len = static_cast<long>(ev->data.ext.len);
            }
            else if (decoder_ != nullptr)
                len = snd_midi_event_decode(decoder_, tmp, sizeof tmp, ev);
            if (len <= 0)
                continue; // not a MIDI event (subscription notices, queue control …)
            const auto take = std::min(static_cast<std::size_t>(len), buffer.size() - n);
            std::memcpy(buffer.data() + n, bytes, take);
            n += take;
            const auto rest = std::min(static_cast<std::size_t>(len) - take, pending_.size() - pendingTail_);
            std::memcpy(pending_.data() + pendingTail_, bytes + take, rest);
            pendingTail_ += rest;
            if (take < static_cast<std::size_t>(len))
                break;
        }
        if (n > 0)
            timeNs = base::os::monotonicNs();
        if (lost_.load(std::memory_order_relaxed) && n == 0)
            return -1;
        return static_cast<int>(n);
    }

    int write(std::span<const std::uint8_t> bytes) noexcept override
    {
        if (! info_.output || lost_.load(std::memory_order_relaxed))
            return -1;
        if (hasPending_)
        {
            const int r = send();
            if (r <= 0)
                return r;
        }
        int used = 0;
        for (const std::uint8_t b : bytes)
        {
            ++used;
            if (encoder_ == nullptr || snd_midi_event_encode_byte(encoder_, b, &out_) != 1)
                continue;
            hasPending_ = true;
            const int r = send();
            if (r < 0)
                return -1;
            if (r == 0)
                return used; // the event waits in out_; the byte that finished it is accepted
        }
        return used;
    }

private:
    // 1 sent, 0 try again later (the kernel pool is full), −1 the destination is gone.
    int send() noexcept
    {
        snd_seq_ev_set_source(&out_, static_cast<unsigned char>(outPort_));
        if (toSubscribers_)
            snd_seq_ev_set_subs(&out_);
        else
            snd_seq_ev_set_dest(&out_, target_.client, target_.port);
        snd_seq_ev_set_direct(&out_);
        const int r = snd_seq_event_output_direct(seq_, &out_);
        if (r == -EAGAIN || r == -EINTR)
            return 0;
        hasPending_ = false;
        snd_seq_ev_clear(&out_);
        if (r < 0)
        {
            lost_.store(true, std::memory_order_relaxed); // ENOENT / ENXIO: the client or port went away
            return -1;
        }
        return 1;
    }

    void checkGone(const snd_seq_event_t& ev) noexcept
    {
        if (toSubscribers_)
            return; // our own ports: nothing to lose
        const auto& a = ev.data.addr;
        if ((ev.type == SND_SEQ_EVENT_CLIENT_EXIT && a.client == target_.client) ||
            (ev.type == SND_SEQ_EVENT_PORT_EXIT && a.client == target_.client && a.port == target_.port))
            lost_.store(true, std::memory_order_relaxed);
    }

    hal::MidiPortInfo info_;
    snd_seq_t* seq_;
    [[maybe_unused]] int inPort_;
    int outPort_;
    snd_seq_addr_t target_;
    bool toSubscribers_;
    int handle_, outHandle_;
    snd_midi_event_t* encoder_ = nullptr;
    snd_midi_event_t* decoder_ = nullptr;
    snd_seq_event_t out_ {};
    bool hasPending_ = false;
    std::vector<std::uint8_t> pending_;
    std::size_t pendingHead_ = 0, pendingTail_ = 0;
    std::uint64_t overflows_ = 0;
    std::atomic<bool> lost_ {false};
};

base::Result<snd_seq_t*> openClient(const std::string& name)
{
    snd_seq_t* seq = nullptr;
    if (const int r = snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK); r < 0)
        return base::Result<snd_seq_t*>::failure("No ALSA sequencer", snd_strerror(r));
    snd_seq_set_client_name(seq, name.c_str());
    return seq;
}

int createPort(snd_seq_t* seq, const char* name, unsigned caps)
{
    return snd_seq_create_simple_port(seq, name, caps, SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
}
} // namespace

std::string seqPortId(std::string_view clientName, std::string_view portName)
{
    return "seq:" + std::string(clientName) + ":" + std::string(portName);
}

std::string seqPortName(std::string_view clientName, std::string_view portName)
{
    if (portName.starts_with(clientName))
        return std::string(portName);
    return std::string(clientName) + ": " + std::string(portName);
}

void seqDirections(unsigned capability, bool& input, bool& output) noexcept
{
    input = (capability & kReadable) == kReadable;
    output = (capability & kWritable) == kWritable;
}

std::vector<SeqEndpoint> listSequencer()
{
    std::vector<SeqEndpoint> out;
    auto opened = openClient("livesp16 list");
    if (! opened)
        return out;
    snd_seq_t* seq = opened.value();
    snd_seq_client_info_t* client = nullptr;
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_t* port = nullptr;
    snd_seq_port_info_alloca(&port);
    const int me = snd_seq_client_id(seq);
    snd_seq_client_info_set_client(client, -1);
    while (snd_seq_query_next_client(seq, client) >= 0)
    {
        const int c = snd_seq_client_info_get_client(client);
#if SND_LIB_VERSION >= 0x010104 // snd_seq_client_info_get_pid: alsa-lib 1.1.4 (the unit has 1.0.25)
        const bool ours = snd_seq_client_info_get_pid(client) == ::getpid();
#else
        const bool ours = false;
#endif
        if (c == me || c == SND_SEQ_CLIENT_SYSTEM || ours)
            continue;
        const std::string clientName = snd_seq_client_info_get_name(client);
        snd_seq_port_info_set_client(port, c);
        snd_seq_port_info_set_port(port, -1);
        while (snd_seq_query_next_port(seq, port) >= 0)
        {
            const unsigned caps = snd_seq_port_info_get_capability(port);
            if ((caps & SND_SEQ_PORT_CAP_NO_EXPORT) != 0)
                continue;
            const unsigned type = snd_seq_port_info_get_type(port);
            if ((type & (SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_HARDWARE | SND_SEQ_PORT_TYPE_SOFTWARE |
                         SND_SEQ_PORT_TYPE_APPLICATION | SND_SEQ_PORT_TYPE_PORT)) == 0)
                continue;
            SeqEndpoint e;
            seqDirections(caps, e.info.input, e.info.output);
            if (! e.info.input && ! e.info.output)
                continue;
            const std::string portName = snd_seq_port_info_get_name(port);
            e.client = c;
            e.port = snd_seq_port_info_get_port(port);
            e.info.id = seqPortId(clientName, portName);
            e.info.name = seqPortName(clientName, portName);
            e.info.kind = hal::MidiPortKind::Sequencer;
            out.push_back(std::move(e));
        }
    }
    snd_seq_close(seq);
    return out;
}

hal::MidiPortInfo seqVirtualInfo()
{
    hal::MidiPortInfo p;
    p.id = kSeqVirtualId;
    p.name = "livesp16 (ALSA sequencer)";
    p.kind = hal::MidiPortKind::Sequencer;
    p.input = p.output = true;
    return p;
}

base::Result<std::unique_ptr<hal::MidiPort>> openSeqVirtual(const std::string& clientName)
{
    using R = base::Result<std::unique_ptr<hal::MidiPort>>;
    auto opened = openClient(clientName);
    if (! opened)
        return opened.error();
    snd_seq_t* seq = opened.value();
    const int in = createPort(seq, "IN", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);
    const int out = createPort(seq, "OUT", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
    if (in < 0 || out < 0)
    {
        snd_seq_close(seq);
        return R::failure("Cannot create the sequencer ports", snd_strerror(in < 0 ? in : out));
    }
    return R(std::unique_ptr<hal::MidiPort>(
        std::make_unique<SeqMidiPort>(seqVirtualInfo(), seq, in, out, snd_seq_addr_t {}, true)));
}

base::Result<std::unique_ptr<hal::MidiPort>> openSeqPort(const SeqEndpoint& target, const std::string& clientName)
{
    using R = base::Result<std::unique_ptr<hal::MidiPort>>;
    if (! target.info.input && ! target.info.output)
        return R::failure("MIDI port has neither input nor output", target.info.id);
    auto opened = openClient(clientName);
    if (! opened)
        return opened.error();
    snd_seq_t* seq = opened.value();
    // A private port (no SUBS caps): nobody else can connect to it; as the subscriber we need no permissions.
    const int p = createPort(seq, "port", SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_WRITE);
    if (p < 0)
    {
        snd_seq_close(seq);
        return R::failure("Cannot create a sequencer port", snd_strerror(p));
    }
    if (target.info.input)
        if (const int r = snd_seq_connect_from(seq, p, target.client, target.port); r < 0)
        {
            snd_seq_close(seq);
            return R::failure(snd_strerror(r), target.info.id);
        }
    // The source's disappearance is announced on System:Announce (read() sees it with the input events).
    if (target.info.input)
        snd_seq_connect_from(seq, p, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    const snd_seq_addr_t addr {static_cast<unsigned char>(target.client), static_cast<unsigned char>(target.port)};
    return R(std::unique_ptr<hal::MidiPort>(std::make_unique<SeqMidiPort>(target.info, seq, p, p, addr, false)));
}

SeqAnnounceWatch::SeqAnnounceWatch()
{
    auto opened = openClient("livesp16 watch");
    if (! opened)
        return;
    snd_seq_t* seq = opened.value();
    const int p = snd_seq_create_simple_port(seq, "announce", SND_SEQ_PORT_CAP_WRITE,
                                             SND_SEQ_PORT_TYPE_APPLICATION);
    if (p < 0 || snd_seq_connect_from(seq, p, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE) < 0)
    {
        snd_seq_close(seq);
        return;
    }
    seq_ = seq;
    handle_ = pollHandle(seq, POLLIN);
}

SeqAnnounceWatch::~SeqAnnounceWatch()
{
    if (seq_ != nullptr)
        snd_seq_close(static_cast<snd_seq_t*>(seq_));
}

std::uint64_t SeqAnnounceWatch::count() noexcept
{
    if (seq_ == nullptr)
        return count_;
    auto* seq = static_cast<snd_seq_t*>(seq_);
    for (;;)
    {
        snd_seq_event_t* ev = nullptr;
        const int r = snd_seq_event_input(seq, &ev);
        if (r == -ENOSPC)
        {
            ++count_; // dropped events: count one change so the owner re-lists
            continue;
        }
        if (r < 0 || ev == nullptr)
            break;
        switch (ev->type)
        {
        case SND_SEQ_EVENT_CLIENT_START:
        case SND_SEQ_EVENT_CLIENT_EXIT:
        case SND_SEQ_EVENT_PORT_START:
        case SND_SEQ_EVENT_PORT_EXIT:
            ++count_;
            break;
        default: break;
        }
    }
    return count_;
}
} // namespace platform::shared::linux_alsa
