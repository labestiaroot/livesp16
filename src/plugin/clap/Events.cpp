#include "plugin/clap/Events.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace plugin::clap
{
namespace
{
clap_event_header_t header(std::uint32_t size, std::uint16_t type, std::uint32_t time) noexcept
{
    clap_event_header_t h {};
    h.size = size;
    h.time = time;
    h.space_id = CLAP_CORE_EVENT_SPACE_ID;
    h.type = type;
    h.flags = 0;
    return h;
}
} // namespace

InputEvents::InputEvents() noexcept
{
    iface_.ctx = this;
    iface_.size = [](const clap_input_events_t* l) noexcept -> std::uint32_t {
        return static_cast<const InputEvents*>(l->ctx)->count_;
    };
    iface_.get = [](const clap_input_events_t* l, std::uint32_t i) noexcept -> const clap_event_header_t* {
        return static_cast<const InputEvents*>(l->ctx)->at(i);
    };
}

InputEvents::Item* InputEvents::slot(std::uint32_t time) noexcept
{
    if (count_ >= kCapacity)
    {
        ++dropped_;
        return nullptr;
    }
    std::uint32_t at = count_;
    while (at > 0 && items_[at - 1].header.time > time) // stable: after every event at the same time
        --at;
    for (std::uint32_t i = count_; i > at; --i)
        items_[i] = items_[i - 1];
    ++count_;
    return &items_[at];
}

bool InputEvents::note(std::uint16_t type, std::uint32_t time, std::int32_t noteId, std::int16_t port,
                       std::int16_t channel, std::int16_t key, double velocity) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_note_t n {};
    n.header = header(sizeof(clap_event_note_t), type, time);
    n.note_id = noteId;
    n.port_index = port;
    n.channel = channel;
    n.key = key;
    n.velocity = velocity;
    it->note = n;
    return true;
}

bool InputEvents::expression(std::int32_t expressionId, std::uint32_t time, std::int32_t noteId, std::int16_t port,
                             std::int16_t channel, std::int16_t key, double value) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_note_expression_t x {};
    x.header = header(sizeof(clap_event_note_expression_t), CLAP_EVENT_NOTE_EXPRESSION, time);
    x.expression_id = expressionId;
    x.note_id = noteId;
    x.port_index = port;
    x.channel = channel;
    x.key = key;
    x.value = value;
    it->expression = x;
    return true;
}

bool InputEvents::midi(std::uint32_t time, std::uint16_t port, std::uint8_t status, std::uint8_t d1,
                       std::uint8_t d2) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_midi_t m {};
    m.header = header(sizeof(clap_event_midi_t), CLAP_EVENT_MIDI, time);
    m.port_index = port;
    m.data[0] = status;
    m.data[1] = d1;
    m.data[2] = d2;
    it->midi = m;
    return true;
}

bool InputEvents::paramValue(std::uint32_t time, clap_id id, double value, void* cookie) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_param_value_t p {};
    p.header = header(sizeof(clap_event_param_value_t), CLAP_EVENT_PARAM_VALUE, time);
    p.param_id = id;
    p.cookie = cookie;
    p.note_id = -1;
    p.port_index = -1;
    p.channel = -1;
    p.key = -1;
    p.value = value;
    it->param = p;
    return true;
}

bool InputEvents::paramGesture(std::uint16_t type, std::uint32_t time, clap_id id) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_param_gesture_t g {};
    g.header = header(sizeof(clap_event_param_gesture_t), type, time);
    g.param_id = id;
    it->gesture = g;
    return true;
}

bool InputEvents::paramMod(std::uint32_t time, clap_id id, double amount, void* cookie) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_param_mod_t m {};
    m.header = header(sizeof(clap_event_param_mod_t), CLAP_EVENT_PARAM_MOD, time);
    m.param_id = id;
    m.cookie = cookie;
    m.note_id = -1;
    m.port_index = -1;
    m.channel = -1;
    m.key = -1;
    m.amount = amount;
    it->mod = m;
    return true;
}

OutputEvents::OutputEvents() noexcept
{
    iface_.ctx = this;
    iface_.try_push = &OutputEvents::tryPush;
}

bool OutputEvents::tryPush(const clap_output_events_t* list, const clap_event_header_t* e) noexcept
{
    if (list == nullptr || list->ctx == nullptr || e == nullptr)
        return false;
    auto& self = *static_cast<OutputEvents*>(list->ctx);
    // Copy header safely (plug-in events need not be naturally aligned on ARMv7).
    clap_event_header_t hdr {};
    std::memcpy(&hdr, e, sizeof hdr);
    if (hdr.size < sizeof hdr)
        return false;
    if (hdr.space_id != CLAP_CORE_EVENT_SPACE_ID)
        return true; // accepted, not ours
    switch (hdr.type)
    {
        case CLAP_EVENT_PARAM_VALUE:
        case CLAP_EVENT_PARAM_GESTURE_BEGIN:
        case CLAP_EVENT_PARAM_GESTURE_END:
        {
            if (self.params_ >= kCapacity)
            {
                ++self.dropped_;
                return false;
            }
            Param p {};
            if (hdr.type == CLAP_EVENT_PARAM_VALUE)
            {
                clap_event_param_value_t v {};
                if (hdr.size < sizeof v)
                    return false;
                std::memcpy(&v, e, sizeof v);
                p = {Param::Value, v.param_id, v.value};
            }
            else
            {
                clap_event_param_gesture_t g {};
                if (hdr.size < sizeof g)
                    return false;
                std::memcpy(&g, e, sizeof g);
                p = {hdr.type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? Param::Begin : Param::End, g.param_id, 0.0};
            }
            self.param_[self.params_++] = p;
            return true;
        }
        case CLAP_EVENT_NOTE_END:
        {
            if (self.noteEnds_ >= kCapacity)
            {
                ++self.dropped_;
                return false;
            }
            clap_event_note_t n {};
            if (hdr.size < sizeof n)
                return false;
            std::memcpy(&n, e, sizeof n);
            self.noteEnd_[self.noteEnds_++] = n;
            return true;
        }
        default: return true;
    }
}

bool pushNote(InputEvents& out, NoteDialect dialect, std::int16_t port, const engine::notes::NoteEvent& e,
              std::uint32_t frames) noexcept
{
    using engine::notes::NoteKind;
    const std::uint32_t t = std::min<std::uint32_t>(e.frame, frames > 0 ? frames - 1 : 0);
    constexpr int kMidiChannels = 16; // lint-ok: the MIDI 1.0 channel count, not a track count
    const int channel = e.channel % kMidiChannels;
    const auto ch = static_cast<std::int16_t>(channel);
    // The pitch the router resolved: note 60 + the event's semitones (MIDI key − 60, scale pad, transpose).
    const auto key = static_cast<std::int16_t>(std::clamp(60 + e.semitones, 0, 127));
    const auto status = [&](std::uint8_t hi) noexcept { return static_cast<std::uint8_t>(hi | channel); };
    const auto upPort = static_cast<std::uint16_t>(std::max<std::int16_t>(port, 0));
    // The engine's ids start at 1; kNoNote (0) names no note, which CLAP writes -1 (sp16plugins 4.4).
    const std::int32_t id = e.noteId > engine::notes::kNoNote ? e.noteId : -1;
    if (dialect == NoteDialect::None)
        return false;
    switch (e.kind)
    {
        case NoteKind::On:
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_ON, t, id, port, ch, key,
                                std::clamp(static_cast<double>(e.velocity) / 127.0, 0.0, 1.0));
            return out.midi(t, upPort, status(0x90), static_cast<std::uint8_t>(key),
                            static_cast<std::uint8_t>(std::clamp<int>(e.velocity, 1, 127)));
        case NoteKind::Off:
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_OFF, t, id, port, ch, key,
                                std::clamp(static_cast<double>(e.velocity) / 127.0, 0.0, 1.0));
            return out.midi(t, upPort, status(0x80), static_cast<std::uint8_t>(key),
                            static_cast<std::uint8_t>(std::clamp<int>(e.velocity, 0, 127)));
        case NoteKind::Choke:
            // One note (by id) stops at once; without an id every note does (MIDI: All Sound Off).
            if (id >= 0)
            {
                if (dialect == NoteDialect::Clap)
                    return out.note(CLAP_EVENT_NOTE_CHOKE, t, id, port, ch, key, 0.0);
                return out.midi(t, upPort, status(0x80), static_cast<std::uint8_t>(key), 0);
            }
            // A wildcard has port, channel, key and note id all -1 (sp16plugins 4.5).
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_CHOKE, t, -1, -1, -1, -1, 0.0);
            return out.midi(t, upPort, status(0xb0), 120, 0);
        case NoteKind::AllOff:
            // Every note released, tails ring (transport stop, a scene switch, MIDI All Notes Off): a wildcard
            // NOTE_OFF (port, key, channel and id -1), or CC 123.
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_OFF, t, -1, -1, -1, -1, 0.0);
            return out.midi(t, upPort, status(0xb0), 123, 0);
        case NoteKind::Bend:
        {
            const double val = std::isfinite(e.value) ? static_cast<double>(e.value) : 0.0;
            if (dialect == NoteDialect::Clap)
                return out.expression(CLAP_NOTE_EXPRESSION_TUNING, t, -1, port, ch, -1, val);
            const int v = static_cast<int>(std::lround(std::clamp(8192.0 + val / 2.0 * 8192.0, 0.0, 16383.0)));
            return out.midi(t, upPort, status(0xe0), static_cast<std::uint8_t>(v & 0x7f),
                            static_cast<std::uint8_t>(v >> 7));
        }
        case NoteKind::Pressure:
        {
            const double val = std::isfinite(e.value) ? std::clamp(static_cast<double>(e.value), 0.0, 1.0) : 0.0;
            if (dialect == NoteDialect::Clap)
                return out.expression(CLAP_NOTE_EXPRESSION_PRESSURE, t, -1, port, ch, -1, val);
            return out.midi(t, upPort, status(0xd0), static_cast<std::uint8_t>(std::lround(val * 127.0)), 0);
        }
        case NoteKind::Cc:
        {
            if (dialect == NoteDialect::Clap)
                return false; // no CLAP counterpart; a plug-in that wants CCs declares the MIDI dialect too
            const double val = std::isfinite(e.value) ? std::clamp(static_cast<double>(e.value), 0.0, 127.0) : 0.0;
            return out.midi(t, upPort, status(0xb0), static_cast<std::uint8_t>(e.key & 0x7f),
                            static_cast<std::uint8_t>(std::lround(val)));
        }
        case NoteKind::Expr:
        case NoteKind::Half:
        case NoteKind::LockOnly: return false;
    }
    return false;
}
} // namespace plugin::clap
