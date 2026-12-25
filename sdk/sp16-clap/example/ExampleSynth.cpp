// SPDX-License-Identifier: MIT
//
// The SP16:LIVE SDK example: a small polyphonic CLAP synth for PLUGIN tracks, showing what the host uses —
//   note-ports (CLAP dialect preferred, MIDI accepted), a stereo audio output, params with text, state (versioned
//   binary), tail (the release), remote-controls (one page of 8: the six encoders get slots 1–6, SHIFT 7–8),
//   bundled presets (preset-discovery, location PLUGIN) and org.sixteen.screen/2 (ExampleScreen.cpp).
// Everything is single-file C++ with the CLAP headers only; build it with the SDK's CMake (sdk/sp16-clap) to get
// hidden visibility and the clap_entry-only export list the unit's scanner checks.
#include "ExampleSynth.h"

#include <clap/clap.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace sp16example
{
namespace
{
const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER,
                                 CLAP_PLUGIN_FEATURE_STEREO, nullptr};
const clap_plugin_descriptor_t kDescriptor = {CLAP_VERSION,
                                              kPluginId,
                                              "Example Synth",
                                              "freesp16 SDK",
                                              "https://github.com/labestiaroot/livesp16",
                                              "",
                                              "",
                                              "1.0.0",
                                              "The SP16:LIVE SDK's example synth",
                                              kFeatures};

Plugin& self(const clap_plugin_t* p) { return *static_cast<Plugin*>(p->plugin_data); }

struct Preset
{
    const char* key;
    const char* name;
    std::array<double, kParamCount> values;
};
const Preset kPresets[] = {
    {"init", "Init", {0, 4000, 5, 200, 7, 0.5, 0.5, 0}},
    {"pad", "Soft Pad", {2, 1200, 600, 1500, 12, 0.6, 1.0, 0}},
    {"lead", "Bright Lead", {1, 9000, 2, 120, 3, 0.4, 0.2, 1}},
};

// ---- params ----
std::uint32_t paramCount(const clap_plugin_t*) { return kParamCount; }
bool paramInfo(const clap_plugin_t*, std::uint32_t i, clap_param_info_t* info)
{
    if (info == nullptr || i >= kParamCount)
        return false;
    *info = {};
    info->id = i;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE | (kParams[i].stepped ? static_cast<clap_param_info_flags>(CLAP_PARAM_IS_STEPPED) : 0u);
    std::snprintf(info->name, sizeof(info->name), "%s", kParams[i].name);
    std::snprintf(info->module, sizeof(info->module), "%s", i < Volume ? "Voice" : "Output");
    info->min_value = kParams[i].min;
    info->max_value = kParams[i].max;
    info->default_value = kParams[i].def;
    return true;
}
bool paramValue(const clap_plugin_t* p, clap_id id, double* v)
{
    if (p == nullptr || p->plugin_data == nullptr || v == nullptr || id >= kParamCount)
        return false;
    *v = self(p).core.value(id);
    return true;
}
bool valueToText(const clap_plugin_t*, clap_id id, double v, char* out, std::uint32_t size)
{
    if (out == nullptr || size == 0 || ! std::isfinite(v))
        return false;
    static const char* const kWaves[] = {"Saw", "Square", "Triangle"};
    switch (id)
    {
    case Wave:
    {
        const int idx = static_cast<int>(std::clamp(v, 0.0, 2.0));
        std::snprintf(out, size, "%s", kWaves[idx]);
        return true;
    }
        case Cutoff: std::snprintf(out, size, "%.0f Hz", v); return true;
        case Attack:
        case Release: std::snprintf(out, size, "%.0f ms", v); return true;
        case Detune: std::snprintf(out, size, "%.1f ct", v); return true;
        case Octave:
            std::snprintf(out, size, "%+d", static_cast<int>(std::clamp(v, -1e9, 1e9)));
            return true;
        case Volume:
        case Width: std::snprintf(out, size, "%.0f %%", v * 100.0); return true;
        default: return false;
    }
}

void handleEvent(Plugin& s, const clap_event_header_t* e, const clap_output_events_t*)
{
    if (e == nullptr || e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;
    switch (e->type)
    {
        case CLAP_EVENT_NOTE_ON:
        {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
            s.core.noteOn(n->note_id, n->key, static_cast<float>(n->velocity));
            break;
        }
        case CLAP_EVENT_NOTE_OFF:
        {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
            s.core.noteOff(n->note_id, n->key);
            break;
        }
        case CLAP_EVENT_NOTE_CHOKE:
        {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
            s.core.choke(n->note_id, n->key);
            break;
        }
        case CLAP_EVENT_MIDI:
        {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(e);
            const int st = m->data[0] & 0xf0;
            if (st == 0x90 && m->data[2] > 0)
                s.core.noteOn(-1, m->data[1], static_cast<float>(m->data[2]) / 127.0f);
            else if (st == 0x80 || st == 0x90)
                s.core.noteOff(-1, m->data[1]);
            else if (st == 0xb0 && m->data[1] == 123) // All Notes Off: released
                s.core.noteOff(-1, -1);
            else if (st == 0xb0 && m->data[1] == 120) // All Sound Off: at once
                s.core.allOff();
            break;
        }
        case CLAP_EVENT_PARAM_VALUE:
        {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
            s.core.set(v->param_id, v->value);
            s.screenDirty.store(true);
            break;
        }
        default: break;
    }
}

void flush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
{
    if (p == nullptr || p->plugin_data == nullptr)
        return;
    auto& st = self(p);
    if (in != nullptr && in->size != nullptr && in->get != nullptr)
    {
        const std::uint32_t count = in->size(in);
        for (std::uint32_t i = 0; i < count; ++i)
            handleEvent(st, in->get(in, i), out);
    }
    st.requestRedraw();
}
const clap_plugin_params_t kParamsExt {paramCount, paramInfo, paramValue, valueToText, nullptr, flush};

// ---- state: "SP16EX" + version 1 + kParamCount doubles ----
bool stateSave(const clap_plugin_t* p, const clap_ostream_t* os)
{
    if (p == nullptr || p->plugin_data == nullptr || os == nullptr || os->write == nullptr)
        return false;
    unsigned char head[8] = {'S', 'P', '1', '6', 'E', 'X', 1, kParamCount};
    if (os->write(os, head, sizeof head) != sizeof head)
        return false;
    for (std::uint32_t k = 0; k < kParamCount; ++k)
    {
        const double v = self(p).core.value(k);
        if (os->write(os, &v, sizeof v) != sizeof v)
            return false;
    }
    return true;
}
bool readAll(const clap_istream_t* is, void* buf, std::size_t n)
{
    if (is == nullptr || is->read == nullptr || (n > 0 && buf == nullptr))
        return false;
    auto* b = static_cast<unsigned char*>(buf);
    while (n > 0)
    {
        const std::int64_t got = is->read(is, b, n);
        if (got <= 0)
            return false;
        b += got;
        n -= static_cast<std::size_t>(got);
    }
    return true;
}
bool stateLoad(const clap_plugin_t* p, const clap_istream_t* is)
{
    if (p == nullptr || p->plugin_data == nullptr || is == nullptr || is->read == nullptr)
        return false;
    unsigned char head[8] {};
    if (! readAll(is, head, sizeof head) || std::memcmp(head, "SP16EX", 6) != 0 || head[6] != 1)
        return false;
    const std::uint32_t n = head[7];
    for (std::uint32_t k = 0; k < n; ++k)
    {
        double v = 0.0;
        if (! readAll(is, &v, sizeof v))
            return false;
        self(p).core.set(k, v); // a newer version's extra values are read and ignored
    }
    self(p).requestRedraw();
    return true;
}
const clap_plugin_state_t kStateExt {stateSave, stateLoad};

// ---- ports ----
std::uint32_t audioCount(const clap_plugin_t*, bool input) { return input ? 0 : 1; }
bool audioGet(const clap_plugin_t*, std::uint32_t i, bool input, clap_audio_port_info_t* info)
{
    if (info == nullptr || input || i != 0)
        return false;
    *info = {};
    std::snprintf(info->name, sizeof(info->name), "Main");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kAudioExt {audioCount, audioGet};
std::uint32_t noteCount(const clap_plugin_t*, bool input) { return input ? 1 : 0; }
bool noteGet(const clap_plugin_t*, std::uint32_t i, bool input, clap_note_port_info_t* info)
{
    if (info == nullptr || ! input || i != 0)
        return false;
    *info = {};
    std::snprintf(info->name, sizeof(info->name), "Notes");
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    return true;
}
const clap_plugin_note_ports_t kNoteExt {noteCount, noteGet};
const clap_plugin_tail_t kTailExt{
    [](const clap_plugin_t* p) -> std::uint32_t
    {
        if (p == nullptr || p->plugin_data == nullptr)
            return 0;
        return static_cast<std::uint32_t>(self(p).core.value(Release) * 0.001 * self(p).sampleRate) + 1;
    }};

// ---- remote controls: one page with all eight ----
const clap_plugin_remote_controls_t kRemoteExt{
    [](const clap_plugin_t*) -> std::uint32_t { return 1; },
    [](const clap_plugin_t*, std::uint32_t i, clap_remote_controls_page_t* page)
    {
        if (page == nullptr || i != 0)
            return false;
        *page = {};
        std::snprintf(page->section_name, sizeof(page->section_name), "Synth");
        page->page_id = 1;
        std::snprintf(page->page_name, sizeof(page->page_name), "Main");
        const clap_id order[CLAP_REMOTE_CONTROLS_COUNT] = {Wave, Cutoff, Attack, Release, Detune, Volume, Width, Octave};
        for (std::uint32_t k = 0; k < CLAP_REMOTE_CONTROLS_COUNT; ++k)
            page->param_ids[k] = order[k];
        page->is_for_preset = false;
        return true;
    }};

// ---- presets ----
bool loadPreset(const clap_plugin_t* p, std::uint32_t kind, const char*, const char* key)
{
    if (p == nullptr || p->plugin_data == nullptr || kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN || key == nullptr)
        return false;
    for (const auto& pr : kPresets)
        if (std::strcmp(pr.key, key) == 0)
        {
            auto& st = self(p);
            for (std::uint32_t k = 0; k < kParamCount; ++k)
                st.core.set(k, pr.values[k]);
            if (st.host != nullptr && st.host->get_extension != nullptr)
                if (const auto* h = static_cast<const clap_host_preset_load_t*>(
                        st.host->get_extension(st.host, CLAP_EXT_PRESET_LOAD));
                    h != nullptr && h->loaded != nullptr)
                    h->loaded(st.host, kind, nullptr, key);
            st.requestRedraw();
            return true;
        }
    return false;
}
const clap_plugin_preset_load_t kPresetExt {loadPreset};

const void* getExtension(const clap_plugin_t*, const char* id)
{
    if (id == nullptr)
        return nullptr;
    const auto is = [id](const char* x) { return std::strcmp(id, x) == 0; };
    if (is(CLAP_EXT_PARAMS))
        return &kParamsExt;
    if (is(CLAP_EXT_STATE))
        return &kStateExt;
    if (is(CLAP_EXT_AUDIO_PORTS))
        return &kAudioExt;
    if (is(CLAP_EXT_NOTE_PORTS))
        return &kNoteExt;
    if (is(CLAP_EXT_TAIL))
        return &kTailExt;
    if (is(CLAP_EXT_REMOTE_CONTROLS))
        return &kRemoteExt;
    if (is(CLAP_EXT_PRESET_LOAD))
        return &kPresetExt;
    if (is(SIXTEEN_EXT_SCREEN))
        return &kScreenExt;
    return nullptr;
}

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    if (p == nullptr || p->plugin_data == nullptr || pr == nullptr)
        return CLAP_PROCESS_ERROR;
    auto& s = self(p);
    if (pr->audio_outputs_count < 1 || pr->audio_outputs == nullptr || pr->audio_outputs[0].channel_count != 2 ||
        pr->audio_outputs[0].data32 == nullptr)
        return CLAP_PROCESS_ERROR;
    float* l = pr->audio_outputs[0].data32[0];
    float* r = pr->audio_outputs[0].data32[1];
    if (pr->frames_count > 0)
    {
        if (l == nullptr || r == nullptr)
            return CLAP_PROCESS_ERROR;
        std::memset(l, 0, pr->frames_count * sizeof(float));
        std::memset(r, 0, pr->frames_count * sizeof(float));
    }
    const bool hasInEvents =
        pr->in_events != nullptr && pr->in_events->size != nullptr && pr->in_events->get != nullptr;
    const std::uint32_t n = hasInEvents ? pr->in_events->size(pr->in_events) : 0;
    std::uint32_t frame = 0;
    for (std::uint32_t k = 0; k <= n; ++k)
    {
        const clap_event_header_t* e = k < n ? pr->in_events->get(pr->in_events, k) : nullptr;
        const std::uint32_t at = e != nullptr ? std::min(e->time, pr->frames_count) : pr->frames_count;
        if (at > frame)
        {
            s.core.render(l, r, static_cast<int>(frame), static_cast<int>(at));
            frame = at;
        }
        if (e != nullptr)
            handleEvent(s, e, pr->out_events);
    }
    if (pr->out_events != nullptr && pr->out_events->try_push != nullptr)
    {
        const std::uint32_t endTime = pr->frames_count > 0 ? pr->frames_count - 1 : 0;
        s.core.takeEnded(
            [&](std::int32_t id, int key)
            {
                clap_event_note_t end{};
                end.header = {sizeof(end), endTime, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_END, 0};
                end.note_id = id;
                end.port_index = 0;
                end.channel = -1;
                end.key = static_cast<std::int16_t>(key);
                pr->out_events->try_push(pr->out_events, &end.header);
            });
    }
    if (s.screenDirty.exchange(false))
        s.requestRedraw();
    return s.core.active() ? CLAP_PROCESS_CONTINUE : CLAP_PROCESS_SLEEP;
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    if (host == nullptr || id == nullptr || std::strcmp(id, kPluginId) != 0)
        return nullptr;
    auto* s = new (std::nothrow) Plugin {};
    if (s == nullptr)
        return nullptr;
    s->host = host;
    s->plugin.desc = &kDescriptor;
    s->plugin.plugin_data = s;
    s->plugin.init = [](const clap_plugin_t* pl)
    {
        if (pl == nullptr || pl->plugin_data == nullptr)
            return false;
        auto& st = self(pl);
        if (st.host != nullptr && st.host->get_extension != nullptr)
            st.hostScreen =
                static_cast<const sixteen_host_screen_t*>(st.host->get_extension(st.host, SIXTEEN_EXT_SCREEN_HOST));
        st.core.reset(44100.0);
        return true;
    };
    s->plugin.destroy = [](const clap_plugin_t* pl)
    {
        if (pl == nullptr || pl->plugin_data == nullptr)
            return;
        delete &self(pl);
    };
    s->plugin.activate = [](const clap_plugin_t* pl, double sr, std::uint32_t, std::uint32_t)
    {
        if (pl == nullptr || pl->plugin_data == nullptr)
            return false;
        auto& st = self(pl);
        std::array<double, kParamCount> keep {};
        for (std::uint32_t k = 0; k < kParamCount; ++k)
            keep[k] = st.core.value(k);
        st.sampleRate = sr;
        st.core.reset(sr);
        for (std::uint32_t k = 0; k < kParamCount; ++k)
            st.core.set(k, keep[k]);
        return true;
    };
    s->plugin.deactivate = [](const clap_plugin_t*) {};
    s->plugin.start_processing = [](const clap_plugin_t*) { return true; };
    s->plugin.stop_processing = [](const clap_plugin_t*) {};
    s->plugin.reset = [](const clap_plugin_t* pl)
    {
        if (pl == nullptr || pl->plugin_data == nullptr)
            return;
        self(pl).core.allOff();
    };
    s->plugin.process = process;
    s->plugin.get_extension = getExtension;
    s->plugin.on_main_thread = [](const clap_plugin_t*) {};
    return &s->plugin;
}

const clap_plugin_factory_t kFactory {[](const clap_plugin_factory_t*) -> std::uint32_t { return 1; },
                                      [](const clap_plugin_factory_t*, std::uint32_t i) {
                                          return i == 0 ? &kDescriptor : nullptr;
                                      },
                                      create};

// ---- preset discovery: the three presets inside the binary ----
const clap_preset_discovery_provider_descriptor_t kProviderDesc {CLAP_VERSION, "org.freesp16.example-synth.presets",
                                                                 "Example Synth presets", "freesp16 SDK"};
struct Provider
{
    clap_preset_discovery_provider_t iface {};
    const clap_preset_discovery_indexer_t* indexer = nullptr;
};
const clap_preset_discovery_provider_t* createProvider(const clap_preset_discovery_factory_t*,
                                                       const clap_preset_discovery_indexer_t* indexer, const char* id)
{
    if (indexer == nullptr || id == nullptr || std::strcmp(id, kProviderDesc.id) != 0)
        return nullptr;
    auto* pr = new (std::nothrow) Provider {};
    if (pr == nullptr)
        return nullptr;
    pr->indexer = indexer;
    pr->iface.desc = &kProviderDesc;
    pr->iface.provider_data = pr;
    pr->iface.init = [](const clap_preset_discovery_provider_t* self_)
    {
        if (self_ == nullptr || self_->provider_data == nullptr)
            return false;
        const auto* ix = static_cast<Provider*>(self_->provider_data)->indexer;
        if (ix == nullptr || ix->declare_location == nullptr)
            return false;
        clap_preset_discovery_location_t loc {};
        loc.flags = CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT;
        loc.name = "Built-in";
        loc.kind = CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN;
        loc.location = nullptr;
        return ix->declare_location(ix, &loc);
    };
    pr->iface.destroy = [](const clap_preset_discovery_provider_t* self_)
    {
        if (self_ == nullptr || self_->provider_data == nullptr)
            return;
        delete static_cast<Provider*>(self_->provider_data);
    };
    pr->iface.get_metadata = [](const clap_preset_discovery_provider_t*, std::uint32_t kind, const char*,
                                const clap_preset_discovery_metadata_receiver_t* rx)
    {
        if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN || rx == nullptr || rx->begin_preset == nullptr)
            return false;
        for (const auto& p : kPresets)
        {
            if (! rx->begin_preset(rx, p.name, p.key))
                return false;
            const clap_universal_plugin_id_t uid {"clap", kPluginId};
            if (rx->add_plugin_id != nullptr)
                rx->add_plugin_id(rx, &uid);
            if (rx->set_flags != nullptr)
                rx->set_flags(rx, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
        }
        return true;
    };
    pr->iface.get_extension = [](const clap_preset_discovery_provider_t*, const char*) -> const void* { return nullptr; };
    return &pr->iface;
}
const clap_preset_discovery_factory_t kPresetFactory {
    [](const clap_preset_discovery_factory_t*) -> std::uint32_t { return 1; },
    [](const clap_preset_discovery_factory_t*, std::uint32_t i) { return i == 0 ? &kProviderDesc : nullptr; },
    createProvider};
} // namespace

void Plugin::requestRedraw()
{
    if (host != nullptr && hostScreen != nullptr && hostScreen->request_redraw != nullptr)
        hostScreen->request_redraw(host);
}
} // namespace sp16example

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry{CLAP_VERSION, [](const char*) { return true; }, [] {},
                                                            [](const char* id) -> const void*
                                                            {
                                                                if (id == nullptr)
                                                                    return nullptr;
                                                                if (std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0)
                                                                    return &sp16example::kFactory;
                                                                if (std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID) ==
                                                                    0)
                                                                    return &sp16example::kPresetFactory;
                                                                return nullptr;
                                                            }};
