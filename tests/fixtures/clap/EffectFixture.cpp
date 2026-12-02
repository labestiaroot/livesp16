// A multi-descriptor CLAP bundle for the host's discovery and audio-routing tests (from PR #16, hdslave: two usable
// gain effects, an unusable 6-channel one, an instrument without note ports or state). It also holds the host to
// CLAP's lifetime and thread rules (the fixture of PR #16's rule fix, rewritten here) and reports what it saw through
// clap_fixture_probe() (FixtureProbe.h): a second init is refused as a library built before CLAP 1.2 may refuse it;
// start / stop_processing and process() out of turn are counted and refused; every call is checked against the
// host's thread-check; an active instance's flush off the audio thread is counted (and can be held inside the plug-in
// while a test acts on the host: a deactivate meanwhile is out of turn); the instrument's held keys are tracked. The
// mono gain has a small org.sixteen.screen/2 (an FX slot's EDITOR) that counts what the host asks of it.
#include "FixtureProbe.h"

#include <clap/clap.h>
#include <sixteen/screen.h>

#include <algorithm>
#include <bitset>
#include <cstring>
#include <thread>

namespace
{
const char* const fx[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const char* const instrument[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const clap_plugin_descriptor_t descriptors[] = {
    {.clap_version = CLAP_VERSION, .id = "test.stereo", .name = "Stereo gain", .features = fx},
    {.clap_version = CLAP_VERSION, .id = "test.mono", .name = "Mono gain", .features = fx},
    {.clap_version = CLAP_VERSION, .id = "test.unsupported", .name = "Surround", .features = fx},
    {.clap_version = CLAP_VERSION, .id = "test.instrument", .name = "Instrument", .features = instrument}};

ClapFixtureProbe probe;
bool initialized = false;

struct Instance
{
    const clap_host_t* host = nullptr;
    const clap_host_thread_check_t* threads = nullptr;
    uint8_t gain = 25;
    bool active = false, processing = false;
    std::bitset<128> held;
};
Instance& instance(const clap_plugin_t* p)
{
    return *static_cast<Instance*>(p->plugin_data);
}
void expectMain(const Instance& in)
{
    if (in.threads != nullptr && ! in.threads->is_main_thread(in.host))
        ++probe.wrongThread;
}
void expectAudio(const Instance& in)
{
    if (in.threads != nullptr && ! in.threads->is_audio_thread(in.host))
        ++probe.wrongThread;
}
uint32_t portCount(const clap_plugin_t* p, bool input)
{
    return input && p->desc == &descriptors[3] ? 0 : 1;
}

bool ports(const clap_plugin_t* p, uint32_t index, bool input, clap_audio_port_info_t* info)
{
    if (index >= portCount(p, input))
        return false;
    *info = {};
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = p->desc == &descriptors[2] ? 6u : (p->desc == &descriptors[0] ? 2u : 1u);
    return true;
}
const clap_plugin_audio_ports_t audioPorts = {portCount, ports};

// key < 0: a wildcard NOTE_OFF / NOTE_CHOKE, which ends every held key.
void hold(Instance& in, int key, bool on)
{
    if (key < 0 || key >= static_cast<int>(in.held.size()))
    {
        if (! on)
        {
            probe.heldKeys -= static_cast<int>(in.held.count());
            in.held.reset();
        }
        return;
    }
    if (in.held[static_cast<std::size_t>(key)] != on)
    {
        in.held[static_cast<std::size_t>(key)] = on;
        probe.heldKeys += on ? 1 : -1;
    }
}

constexpr clap_id gainId = 42;
void applyEvents(const clap_plugin_t* plugin, const clap_input_events_t* events)
{
    for (uint32_t i = 0; events && i < events->size(events); ++i)
    {
        const auto* event = events->get(events, i);
        if (event->space_id == CLAP_CORE_EVENT_SPACE_ID && event->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* param = reinterpret_cast<const clap_event_param_value_t*>(event);
            if (param->param_id == gainId)
                instance(plugin).gain = static_cast<uint8_t>(param->value);
        }
    }
}
const clap_plugin_params_t params{
    .count = [](const clap_plugin_t*) -> uint32_t { return 1; },
    .get_info =
        [](const clap_plugin_t*, uint32_t i, clap_param_info_t* info)
    {
        if (i != 0)
            return false;
        *info = {};
        info->id = gainId;
        info->flags = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_AUTOMATABLE; // on the host's own encoder page
        std::strcpy(info->name, "Gain");
        info->max_value = 100;
        info->default_value = 25;
        return true;
    },
    .get_value =
        [](const clap_plugin_t* p, clap_id id, double* value)
    {
        if (id != gainId)
            return false;
        *value = instance(p).gain;
        return true;
    },
    .value_to_text = nullptr,
    .text_to_value = nullptr,
    // CLAP: [active ? audio-thread : main-thread]
    .flush =
        [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*)
    {
        auto& self = instance(p);
        if (self.active)
        {
            ++probe.activeFlushes;
            if (self.threads != nullptr && ! self.threads->is_audio_thread(self.host))
                ++probe.activeFlushesOffAudio;
            probe.inFlush = true;
            while (probe.holdFlush)
                std::this_thread::yield();
            probe.inFlush = false;
        }
        else
        {
            ++probe.inactiveFlushes;
            expectMain(self);
        }
        applyEvents(p, in);
    }};
const clap_plugin_state_t state{
    [](const clap_plugin_t* p, const clap_ostream_t* out) { return out->write(out, &instance(p).gain, 1) == 1; },
    [](const clap_plugin_t* p, const clap_istream_t* in) { return in->read(in, &instance(p).gain, 1) == 1; }};

void readTransport(const clap_event_transport_t* transport)
{
    const auto flags = transport != nullptr ? transport->flags : 0u;
    probe.tempo = (flags & CLAP_TRANSPORT_HAS_TEMPO) != 0 ? transport->tempo : 0.0;
    const bool signature = (flags & CLAP_TRANSPORT_HAS_TIME_SIGNATURE) != 0;
    probe.tsigNum = signature ? transport->tsig_num : 0;
    probe.tsigDenom = signature ? transport->tsig_denom : 0;
    probe.playing = (flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
}

clap_process_status playInstrument(const clap_plugin_t* p, const clap_process_t* block)
{
    if (block->audio_inputs_count != 0 || block->audio_outputs_count != 1 || block->audio_outputs[0].channel_count != 1)
        return CLAP_PROCESS_ERROR;
    auto& in = instance(p);
    for (uint32_t i = 0; i < block->in_events->size(block->in_events); ++i)
    {
        const auto* event = block->in_events->get(block->in_events, i);
        if (event->space_id != CLAP_CORE_EVENT_SPACE_ID)
            continue;
        const bool note = event->type == CLAP_EVENT_NOTE_ON || event->type == CLAP_EVENT_NOTE_OFF ||
                          event->type == CLAP_EVENT_NOTE_CHOKE;
        const int key = note ? reinterpret_cast<const clap_event_note_t*>(event)->key : -1;
        if (event->type == CLAP_EVENT_NOTE_ON)
        {
            ++probe.noteOns;
            hold(in, key, true);
        }
        if (event->type == CLAP_EVENT_NOTE_CHOKE)
            ++probe.chokes;
        if (event->type == CLAP_EVENT_NOTE_OFF || event->type == CLAP_EVENT_NOTE_CHOKE)
            hold(in, key, false);
    }
    std::fill_n(block->audio_outputs[0].data32[0], block->frames_count, in.held.any() ? 0.25f : 0.0f);
    return CLAP_PROCESS_CONTINUE;
}

clap_process_status applyGain(const clap_plugin_t* p, const clap_process_t* block)
{
    const auto& in = block->audio_inputs[0];
    const auto& out = block->audio_outputs[0];
    if (in.channel_count != out.channel_count || in.constant_mask)
        return CLAP_PROCESS_ERROR;
    for (uint32_t c = 0; c < in.channel_count; ++c)
        for (uint32_t i = 0; i < block->frames_count; ++i)
            out.data32[c][i] = in.data32[c][i] * (static_cast<float>(instance(p).gain) / 100.0f);
    return CLAP_PROCESS_SLEEP;
}

// test.mono's screen: 64 x 32, every render a full one in the gain's grey; touches and the selector counted.
const sixteen_plugin_screen_t screen{
    sizeof(sixteen_plugin_screen_t),
    SIXTEEN_SCREEN_VERSION,
    [](const void*, uint16_t* w, uint16_t* h)
    {
        *w = 64;
        *h = 32;
        return true;
    },
    [](const void*, uint16_t, uint16_t) { ++probe.screenOpens; },
    [](const void*) { ++probe.screenCloses; },
    [](const void* p, const sixteen_screen_surface_t* s, bool, sixteen_screen_rect_t* dirty, uint32_t) -> uint32_t
    {
        ++probe.screenRenders;
        const auto g = static_cast<uint32_t>(instance(static_cast<const clap_plugin_t*>(p)).gain) * 2u;
        for (uint32_t y = 0; y < s->height; ++y)
            for (uint32_t x = 0; x < s->width; ++x)
                s->pixels[y * s->stride + x] = 0xff000000u | g << 16 | g << 8 | g;
        dirty[0] = {0, 0, s->width, s->height};
        return 1;
    },
    [](const void*, int32_t, int32_t x, int32_t y)
    {
        ++probe.screenTouches;
        probe.touchX = x;
        probe.touchY = y;
        return true;
    },
    [](const void*, int32_t)
    {
        ++probe.screenSelector;
        return true;
    },
    [](const void*)
    {
        ++probe.screenSelector;
        return true;
    }};

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    for (const auto& desc : descriptors)
        if (std::strcmp(id, desc.id) == 0)
        {
            ++probe.instances;
            probe.host = host;
            auto* in = new Instance();
            in->host = host;
            return new clap_plugin_t{
                .desc = &desc,
                .plugin_data = in,
                .init =
                    [](const clap_plugin_t* p)
                {
                    auto& self = instance(p);
                    self.threads = static_cast<const clap_host_thread_check_t*>(
                        self.host->get_extension(self.host, CLAP_EXT_THREAD_CHECK));
                    expectMain(self);
                    return true;
                },
                .destroy =
                    [](const clap_plugin_t* p)
                {
                    auto* self = static_cast<Instance*>(p->plugin_data);
                    expectMain(*self);
                    hold(*self, -1, false);
                    if (self->processing || self->active)
                        ++probe.outOfTurn; // CLAP: deactivate (and stop processing) before destroy
                    if (self->processing)
                        --probe.processing;
                    if (probe.host == self->host)
                        probe.host = nullptr;
                    --probe.instances;
                    delete self;
                    delete p;
                },
                .activate =
                    [](const clap_plugin_t* p, double, uint32_t, uint32_t)
                {
                    expectMain(instance(p));
                    if (instance(p).active)
                        ++probe.outOfTurn;
                    if (probe.refuseActivates)
                        return false;
                    instance(p).active = true;
                    return true;
                },
                .deactivate =
                    [](const clap_plugin_t* p)
                {
                    expectMain(instance(p));
                    if (! instance(p).active || instance(p).processing || probe.inFlush)
                        ++probe.outOfTurn; // CLAP: [main-thread & active], after stop_processing, no audio call running
                    instance(p).active = false;
                },
                // CLAP: [audio-thread & active & !processing]; a call out of turn is refused.
                .start_processing =
                    [](const clap_plugin_t* p)
                {
                    auto& self = instance(p);
                    expectAudio(self);
                    if (! self.active || self.processing)
                    {
                        ++probe.outOfTurn;
                        return false;
                    }
                    if (probe.refuseStarts)
                        return false;
                    self.processing = true;
                    ++probe.processing;
                    ++probe.starts;
                    return true;
                },
                // CLAP: [audio-thread & active & processing]
                .stop_processing =
                    [](const clap_plugin_t* p)
                {
                    auto& self = instance(p);
                    expectAudio(self);
                    if (! self.processing)
                    {
                        ++probe.outOfTurn;
                        return;
                    }
                    self.processing = false;
                    --probe.processing;
                    ++probe.stops;
                },
                .reset = [](const clap_plugin_t* p) { hold(instance(p), -1, false); },
                .process = [](const clap_plugin_t* p, const clap_process_t* block) -> clap_process_status
                {
                    ++probe.processCalls;
                    expectAudio(instance(p));
                    readTransport(block->transport);
                    if (! instance(p).processing) // CLAP: process() only between start and stop_processing
                    {
                        ++probe.outOfTurn;
                        return CLAP_PROCESS_ERROR;
                    }
                    applyEvents(p, block->in_events);
                    if (const int g = probe.outputGain.exchange(-1); g >= 0) // as its own interface would
                    {
                        instance(p).gain = static_cast<uint8_t>(g);
                        clap_event_param_value_t v{};
                        v.header = {sizeof(v), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
                        v.param_id = gainId;
                        v.note_id = v.port_index = v.channel = v.key = -1;
                        v.value = g;
                        block->out_events->try_push(block->out_events, &v.header);
                    }
                    return p->desc == &descriptors[3] ? playInstrument(p, block) : applyGain(p, block);
                },
                .get_extension = [](const clap_plugin_t* p, const char* ext) -> const void*
                {
                    if (std::strcmp(ext, CLAP_EXT_PARAMS) == 0)
                        return &params;
                    if (p->desc == &descriptors[1] && std::strcmp(ext, SIXTEEN_EXT_SCREEN) == 0)
                        return &screen;
                    if (p->desc != &descriptors[3] && std::strcmp(ext, CLAP_EXT_STATE) == 0)
                        return &state;
                    return std::strcmp(ext, CLAP_EXT_AUDIO_PORTS) == 0 ? &audioPorts : nullptr;
                },
                .on_main_thread = [](const clap_plugin_t*) {}};
        }
    return nullptr;
}
const clap_plugin_factory_t factory{[](const clap_plugin_factory_t*) -> uint32_t { return 4; },
                                    [](const clap_plugin_factory_t*, uint32_t i)
                                    { return i < 4 ? &descriptors[i] : nullptr; }, create};
} // namespace

// One init per load, matched by one deinit; a second init is refused, so a host that initialises per instance, per
// registry or per path spelling finds the library unusable.
extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry{
    CLAP_VERSION,
    [](const char*)
    {
        if (initialized)
        {
            ++probe.refusedInits;
            return false;
        }
        initialized = true;
        ++probe.inits;
        return true;
    },
    []
    {
        if (! initialized)
        {
            ++probe.strayDeinits;
            return;
        }
        initialized = false;
        ++probe.deinits;
        if (probe.instances > 0)
            ++probe.deinitsWithLiveInstances;
    },
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &factory : nullptr; }};

extern "C" CLAP_EXPORT ClapFixtureProbe* clap_fixture_probe()
{
    return &probe;
}

// What the plug-in's own interface does after changing a parameter: ask the host for a flush (any thread).
extern "C" CLAP_EXPORT void clap_fixture_request_flush()
{
    const auto* host = static_cast<const clap_host_t*>(probe.host.load());
    if (host == nullptr)
        return;
    if (const auto* hostParams = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS)))
        hostParams->request_flush(host);
}
