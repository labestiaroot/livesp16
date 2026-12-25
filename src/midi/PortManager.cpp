#include "midi/PortManager.h"

#include "base/os/Poller.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <string>

namespace midi
{
using engine::midi_rt::MidiInEvent;
using engine::midi_rt::MidiOutEvent;

struct PortManager::Slot
{
    int index = 0;
    std::unique_ptr<hal::MidiPort> port;
    PortOptions options;
    bool hasIn = false, hasOut = false;
    base::os::Event stop;
    base::os::Event startWriter;
    base::os::Event startReader;
    std::atomic<bool> stopping {false};
    Parser parser;
    Writer writer;
    base::os::Thread reader, writerThread;
    std::atomic<std::uint64_t> bytesIn {0}, messagesIn {0}, parseDropped {0}, sysexAborted {0}, inDropped {0},
        tapDropped {0}, merged {0}, mergeDropped {0}, written {0}, bytesOut {0}, late {0}, stale {0}, writerDropped {0};
    std::atomic<std::int64_t> worstLate {0};
    std::atomic<bool> lost {false}, hardwareThru {false};
    base::rt::SpscQueue<TapMessage, kTapQueue> tap; // reader → takeTapped() (PortOptions::tap)
};

PortManager::PortManager(engine::midi_rt::MidiHub& hub, const base::threads::ThreadMap& map) noexcept
    : hub_(hub), map_(map), merge_(std::make_unique<std::array<std::array<base::rt::SpscQueue<MergeMsg, kMergeQueue>, kSlots>,
                                                               kSlots>>())
{
}

PortManager::~PortManager()
{
    for (int i = 0; i < kSlots; ++i)
        detach(i);
}

bool PortManager::attached(int slot) const noexcept
{
    return slot >= 0 && slot < kSlots && slots_[static_cast<std::size_t>(slot)] != nullptr;
}

hal::MidiPort* PortManager::port(int slot) noexcept
{
    return attached(slot) ? slots_[static_cast<std::size_t>(slot)]->port.get() : nullptr;
}

void PortManager::updateMask() noexcept
{
    std::uint32_t mask = 0;
    for (int i = 0; i < kSlots; ++i)
        if (slots_[static_cast<std::size_t>(i)] != nullptr && slots_[static_cast<std::size_t>(i)]->hasOut)
            mask |= 1u << i;
    hub_.setOutputMask(mask);
}

base::Result<void> PortManager::attach(int slot, std::unique_ptr<hal::MidiPort> port, const PortOptions& options)
{
    if (slot < 0 || slot >= kSlots || port == nullptr)
        return base::Result<void>::failure("MIDI port slot not available", std::to_string(slot));
    detach(slot);
    auto s = std::make_unique<Slot>();
    s->index = slot;
    s->options = options;
    const auto& info = port->info();
    s->hasIn = options.input && info.input && port->inputHandle() >= 0;
    s->hasOut = options.output && info.output;
    Writer::Config c;
    c.offsetNs = options.offsetNs;
    c.bytesPerSecond = info.bytesPerSecond;
    c.runningStatus = options.runningStatus;
    c.realtimeQueue = info.realtimeQueue;
    c.maxBacklogNs = options.maxBacklogNs > 0 ? options.maxBacklogNs : Writer::defaultMaxBacklogNs(info.bytesPerSecond);
    s->writer.configure(c);
    s->port = std::move(port);
    // A new producer / consumer on the slot's queues (the previous threads are gone and outMask_ bit is cleared).
    // Release dead threads' ownership so this (message) thread can drain, then release the drain claim so the new
    // writer/reader threads can claim their SPSC sides.
    hub_.consumeOut(slot);
    mergeReady_[static_cast<std::size_t>(slot)].consume();
    hub_.releasePort(slot);
    MidiOutEvent staleOut {};
    while (hub_.popOut(slot, staleOut))
    {
    }
    hub_.releasePort(slot);
    MergeMsg stale {};
    for (auto& q : (*merge_)[static_cast<std::size_t>(slot)])
    {
        q.releaseConsumer();
        while (q.pop(stale))
        {
        }
        q.releaseConsumer();
    }
    for (auto& to : *merge_)
        to[static_cast<std::size_t>(slot)].releaseProducer();
    Slot& ref = *s;
    const std::string n = std::to_string(slot);
    if (s->hasOut)
    {
        auto t = base::threads::spawn(map_, base::threads::Role::Clock, [this, &ref] { writerLoop(ref); }, "midi_out" + n);
        if (! t.ok())
            return base::Result<void>::failure("Could not start the MIDI output thread", t.error().detail);
        s->writerThread = std::move(t.value());
    }
    if (s->hasIn)
    {
        auto t = base::threads::spawn(map_, base::threads::Role::MidiIn, [this, &ref] { readerLoop(ref); }, "midi_in" + n);
        if (! t.ok())
        {
            s->stopping.store(true, std::memory_order_release);
            s->stop.signal();
            s->startWriter.signal();
            s->writerThread.join();
            return base::Result<void>::failure("Could not start the MIDI input thread", t.error().detail);
        }
        s->reader = std::move(t.value());
    }
    slots_[static_cast<std::size_t>(slot)] = std::move(s);
    updateMask();
    hub_.bumpGeneration(slot); // the engine ends what it had sounding on the slot
    if (ref.hasOut)
        ref.startWriter.signal();
    if (ref.hasIn)
        ref.startReader.signal();
    return {};
}

void PortManager::detach(int slot) noexcept
{
    if (! attached(slot))
        return;
    auto s = std::move(slots_[static_cast<std::size_t>(slot)]);
    updateMask();
    hub_.bumpGeneration(slot);
    s->stopping.store(true, std::memory_order_release);
    // Wake every pollable handle before joining so neither reader nor writer can stall in poller.wait().
    s->stop.signal();
    s->startWriter.signal();
    s->startReader.signal();
    mergeReady_[static_cast<std::size_t>(slot)].signal();
    if (s->reader.joinable())
        s->reader.join();
    if (s->writerThread.joinable())
        s->writerThread.join();
}

void PortManager::setRouting(const Routing& r, const OwnOutput& own) noexcept
{
    own_.store(static_cast<std::uint8_t>((own.clock ? 1 : 0) | (own.startStop ? 2 : 0) | (own.songPosition ? 4 : 0)),
               std::memory_order_release);
    unitOut_.store(r.unitOut, std::memory_order_release);
    std::uint32_t hw = 0;
    for (int to = 0; to < kSlots; ++to)
    {
        mergeFrom_[static_cast<std::size_t>(to)].store(r.from[static_cast<std::size_t>(to)], std::memory_order_release);
        if (r.hardwareThru && (r.thru >> to & 1u) != 0)
            hw |= 1u << to;
    }
    hardwareThru_.store(hw, std::memory_order_release);
    for (auto& e : mergeReady_)
        e.signal(); // writers re-check the hardware THRU
}

PortStats PortManager::stats(int slot) const noexcept
{
    PortStats st;
    if (! attached(slot))
        return st;
    const Slot& s = *slots_[static_cast<std::size_t>(slot)];
    st.bytesIn = s.bytesIn.load();
    st.messagesIn = s.messagesIn.load();
    st.parseDropped = s.parseDropped.load();
    st.sysexAborted = s.sysexAborted.load();
    st.inDropped = s.inDropped.load();
    st.tapDropped = s.tapDropped.load();
    st.merged = s.merged.load();
    st.mergeDropped = s.mergeDropped.load();
    st.written = s.written.load();
    st.bytesOut = s.bytesOut.load();
    st.late = s.late.load();
    st.staleClocks = s.stale.load();
    st.writerDropped = s.writerDropped.load();
    st.worstLatenessNs = s.worstLate.load();
    st.lost = s.lost.load();
    st.hardwareThru = s.hardwareThru.load();
    return st;
}

std::size_t PortManager::takeTapped(int slot, std::span<TapMessage> out) noexcept
{
    if (! attached(slot))
        return 0;
    auto& q = slots_[static_cast<std::size_t>(slot)]->tap;
    std::size_t n = 0;
    while (n < out.size() && q.pop(out[n]))
        ++n;
    return n;
}

// ---------------------------------------------------------------------------------------------------- reader thread

namespace
{
bool waitForStart(base::os::Event& start, base::os::Event& stop, const std::atomic<bool>& stopping) noexcept
{
    if (stopping.load(std::memory_order_acquire))
        return false;
    base::os::Poller gate;
    if (! gate.valid() || ! gate.add(stop.nativeHandle(), base::os::kReadable, 0) ||
        ! gate.add(start.nativeHandle(), base::os::kReadable, 1))
        return false;
    std::array<base::os::PollReady, 2> ready {};
    while (! stopping.load(std::memory_order_acquire))
    {
        const int n = gate.wait(ready, -1);
        if (n < 0)
            return false;
        bool started = false;
        for (int i = 0; i < n; ++i)
        {
            const auto tag = ready[static_cast<std::size_t>(i)].tag;
            if (tag == 0)
                return false;
            if (tag == 1)
            {
                start.consume();
                started = true;
            }
        }
        if (started)
            return ! stopping.load(std::memory_order_acquire);
    }
    return false;
}
} // namespace

bool PortManager::pushMerge(int to, int from, const MergeMsg& m) noexcept
{
    return (*merge_)[static_cast<std::size_t>(to)][static_cast<std::size_t>(from)].push(m);
}

void PortManager::forward(Slot& src, const Message& m) noexcept
{
    const std::uint8_t ownBits = own_.load(std::memory_order_acquire);
    const OwnOutput own {(ownBits & 1) != 0, (ownBits & 2) != 0, (ownBits & 4) != 0};
    const std::uint32_t unit = unitOut_.load(std::memory_order_acquire);
    const std::uint32_t writers = hub_.outputMask(); // outputs with a writer thread
    const int from = src.index;
    for (int to = 0; to < kSlots; ++to)
    {
        if ((mergeFrom_[static_cast<std::size_t>(to)].load(std::memory_order_acquire) >> from & 1u) == 0 ||
            (writers >> to & 1u) == 0)
            continue;
        bool ok = true;
        if (m.kind == Message::Kind::Short)
        {
            if ((unit >> to & 1u) != 0 && ! mergePasses(m.bytes[0], own))
                continue; // a merge with our own clock / transport out: the incoming one is not doubled
            MergeMsg mm {m.timeNs, static_cast<std::uint8_t>(m.bytes.size()), false, true, false, {}};
            for (std::size_t i = 0; i < m.bytes.size(); ++i)
                mm.bytes[i] = m.bytes[i];
            ok = pushMerge(to, from, mm);
        }
        else
        {
            // SysEx: in pieces; the writer keeps one input's SysEx together on the wire.
            std::size_t at = 0;
            do
            {
                const std::size_t n = m.bytes.size() - at < kMergePiece ? m.bytes.size() - at : kMergePiece;
                const bool end = at + n == m.bytes.size();
                MergeMsg mm {m.timeNs, static_cast<std::uint8_t>(n), true, end && m.last, end && m.aborted, {}};
                for (std::size_t i = 0; i < n; ++i)
                    mm.bytes[i] = m.bytes[at + i];
                ok = pushMerge(to, from, mm) && ok;
                at += n;
            } while (at < m.bytes.size());
        }
        (ok ? src.merged : src.mergeDropped).fetch_add(1, std::memory_order_relaxed);
        mergeReady_[static_cast<std::size_t>(to)].signal();
    }
}

void PortManager::readerLoop(Slot& s) noexcept
{
    if (! waitForStart(s.startReader, s.stop, s.stopping))
        return;
    base::os::Poller poller;
    poller.add(s.stop.nativeHandle(), base::os::kReadable, 0);
    poller.add(s.port->inputHandle(), base::os::kReadable, 1);
    std::array<base::os::PollReady, 2> ready {};
    std::array<std::uint8_t, 512> buffer {};
    const auto sink = [&](const Message& m) noexcept
    {
        if (m.kind == Message::Kind::Short)
        {
            MidiInEvent e;
            e.timeNs = m.timeNs;
            e.port = static_cast<std::uint8_t>(s.index);
            e.size = static_cast<std::uint8_t>(m.bytes.size());
            for (std::size_t i = 0; i < m.bytes.size(); ++i)
                e.bytes[i] = m.bytes[i];
            s.messagesIn.fetch_add(1, std::memory_order_relaxed);
            bool ok = true;
            if (s.options.tap)
            {
                TapMessage tm;
                tm.timeNs = m.timeNs;
                tm.size = e.size;
                for (std::size_t i = 0; i < tm.bytes.size() && i < m.bytes.size(); ++i)
                    tm.bytes[i] = m.bytes[i];
                ok = s.tap.push(tm);
            }
            else
                ok = hub_.pushIn(s.index, e);
            if (! ok)
            {
                if (s.options.tap)
                    s.tapDropped.fetch_add(1, std::memory_order_relaxed); // the controller queue, not MIDI-in, overflowed
                else
                    s.inDropped.fetch_add(1, std::memory_order_relaxed);
            }
        }
        forward(s, m);
    };
    while (! s.stopping.load(std::memory_order_acquire))
    {
        const int n = poller.wait(ready, -1);
        for (int i = 0; i < n; ++i)
            if (ready[static_cast<std::size_t>(i)].tag == 0)
                return;
        for (;;)
        {
            std::int64_t t = 0;
            const int got = s.port->read(buffer, t);
            if (got < 0)
            {
                s.lost.store(true);
                return; // the port is gone: the manager's hot-plug path detaches it
            }
            if (got == 0)
                break;
            s.bytesIn.fetch_add(static_cast<std::uint64_t>(got), std::memory_order_relaxed);
            s.parser.feed({buffer.data(), static_cast<std::size_t>(got)}, t != 0 ? t : base::os::monotonicNs(), sink);
            s.parseDropped.store(s.parser.dropped(), std::memory_order_relaxed);
            s.sysexAborted.store(s.parser.sysexAborted(), std::memory_order_relaxed);
        }
    }
}

// ---------------------------------------------------------------------------------------------------- writer thread

void PortManager::writerLoop(Slot& s) noexcept
{
    if (! waitForStart(s.startWriter, s.stop, s.stopping))
        return;
    const auto slot = static_cast<std::size_t>(s.index);
    base::os::Poller poller;
    poller.add(s.stop.nativeHandle(), base::os::kReadable, 0);
    poller.add(hub_.outHandle(s.index), base::os::kReadable, 1);
    poller.add(mergeReady_[slot].nativeHandle(), base::os::kReadable, 2);
    const int outHandle = s.port->outputHandle();
    bool pollingOut = false, hwOn = false, hwTried = false;
    std::array<base::os::PollReady, 4> ready {};
    auto& queues = (*merge_)[slot];
    std::array<MergeMsg, kSlots> held {};
    std::array<bool, kSlots> hasHeld {};
    std::array<bool, kSlots> dropSysex {};
    int sysexOwner = -1; // the input whose SysEx is being collected (the others' SysEx waits)

    while (! s.stopping.load(std::memory_order_acquire))
    {
        // The engine's messages, on the published time anchor.
        const auto anchor = hub_.anchor();
        MidiOutEvent e;
        while (hub_.popOut(s.index, e))
        {
            if (anchor.valid)
                (void) s.writer.push(e, anchor);
            else
                (void) s.writer.pushAt(base::os::monotonicNs(), {e.bytes.data(), e.size});
        }
        // Merged input, due on arrival; one input's SysEx at a time. A SysEx that ends in this pass frees the
        // inputs held behind it: their chunks were popped already, nothing would wake the loop for them, so the pass
        // runs again until no held chunk can move.
        for (bool again = true; again;)
        {
            again = false;
            for (std::size_t i = 0; i < queues.size(); ++i)
            {
                for (;;)
                {
                    if (! hasHeld[i])
                    {
                        if (! queues[i].pop(held[i]))
                            break;
                        hasHeld[i] = true;
                    }
                    const MergeMsg& mm = held[i];
                    if (! mm.sysex)
                        s.writer.pushMerged(mm.timeNs, {mm.bytes.data(), mm.size});
                    else
                    {
                        if (dropSysex[i])
                        {
                            if (mm.last)
                                dropSysex[i] = false;
                            if (! (mm.size > 0 && mm.bytes[0] == 0xF0))
                            {
                                hasHeld[i] = false;
                                continue;
                            }
                            dropSysex[i] = false;
                        }
                        if (sysexOwner >= 0 && sysexOwner != static_cast<int>(i))
                            break; // another input's SysEx is open: this one waits (held)
                        if (! s.writer.pushSysex({mm.bytes.data(), mm.size}, mm.last, mm.aborted))
                        {
                            (void) s.writer.pushSysex({}, true, true);
                            sysexOwner = -1;
                            if (! mm.last)
                                dropSysex[i] = true;
                        }
                        else
                        {
                            sysexOwner = mm.last ? -1 : static_cast<int>(i);
                        }
                    }
                    hasHeld[i] = false;
                }
            }
            if (sysexOwner < 0)
                for (const bool h : hasHeld)
                    again = again || h;
        }

        const std::int64_t now = base::os::monotonicNs();
        const std::int64_t next = s.writer.service(now, *s.port);
        s.written.store(s.writer.written(), std::memory_order_relaxed);
        s.bytesOut.store(s.writer.bytesWritten(), std::memory_order_relaxed);
        s.late.store(s.writer.late(), std::memory_order_relaxed);
        s.stale.store(s.writer.staleClocks(), std::memory_order_relaxed);
        s.worstLate.store(s.writer.worstLatenessNs(), std::memory_order_relaxed);
        // The writer's own count (heap / SysEx buffer full): the push result above is the same drop, so it is not
        // added twice. Never lost to a later overwrite. Publish the delta to the hub so MidiStage::stats() sees it.
        const auto wd = s.writer.dropped();
        const auto prev = s.writerDropped.load(std::memory_order_relaxed);
        if (wd > prev)
            hub_.addWriterDropped(wd - prev);
        s.writerDropped.store(wd, std::memory_order_relaxed);
        if (s.port->lost())
            s.lost.store(true, std::memory_order_relaxed);

        // Hardware THRU (MIDI IN): only once everything queued for the socket — Note Offs included — is out.
        const bool wantHw = (hardwareThru_.load(std::memory_order_acquire) >> s.index & 1u) != 0;
        if (! wantHw && (hwOn || hwTried))
        {
            if (hwOn)
                s.port->setHardwareThru(false);
            hwOn = hwTried = false;
        }
        else if (wantHw && ! hwTried && s.writer.empty())
        {
            hwOn = s.port->setHardwareThru(true);
            hwTried = true;
        }
        s.hardwareThru.store(hwOn, std::memory_order_relaxed);

        std::int64_t timeout = -1;
        if (next == Writer::kNever)
            timeout = wantHw && ! hwTried ? 1'000'000 : -1;
        else if (next <= now)
        {
            // The port is full: wait until it takes more.
            if (outHandle >= 0 && ! pollingOut)
                pollingOut = poller.add(outHandle, base::os::kWritable, 3);
            timeout = pollingOut ? 5'000'000 : 1'000'000;
        }
        else if (next - now <= kFinalApproachNs)
        {
            base::os::sleepUntilNs(next); // the final approach: an absolute sleep, no poll wake-up jitter
            continue;
        }
        else
            timeout = next - now - kFinalApproachNs;
        const int n = poller.wait(ready, timeout);
        for (int i = 0; i < n; ++i)
            switch (ready[static_cast<std::size_t>(i)].tag)
            {
                case 0: break; // stopping: the loop condition ends it
                case 1: hub_.consumeOut(s.index); break;
                case 2: mergeReady_[slot].consume(); break;
                case 3:
                    poller.remove(outHandle);
                    pollingOut = false;
                    break;
                default: break;
            }
    }
    if (hwOn)
        s.port->setHardwareThru(false);
    s.writer.clear();
}
} // namespace midi
