// A CLAP instrument with PR #16's org.sixteen.screen/1 (sixteen/screen-v1.h) and no state extension, for the host's
// /1 screen, knob-bank and params-v1 tests (Screen1Introspect.h says what it reports).
//
// Descriptors: test.screen1 (/1 only) and test.screen12 (/1 and org.sixteen.screen/2: the host must take /2).
// Parameters (all automatable): Cutoff 10 (0–1, 0.5), Reso 11 (0–1, 0.25), Drive 12 (0–10, 1), Mode 13 (0–3 stepped,
// 0), Level 14 (0–1, 0.8), Pan 15 (−1–1, 0), Delay 16 (0–1, 0.1) and Meter 17 (read-only). Values change by
// PARAM_VALUE (process, flush) and, on the main thread, by the screen, which tells the host nothing (as PR #16's
// plug-ins could): a touch down / move sets Cutoff = x / 779 and Meter = y / 284; a selector push steps Mode; a
// selector turn steps the tab: 0 "FILTER" (knobs Cutoff … Pan), 1 "FX" (Delay, two empty knobs, an unknown id),
// 2 none (knobs() returns false: the host's own pages).
#include "Screen1Introspect.h"

#include <clap/clap.h>
#include <sixteen/screen-v1.h>
#include <sixteen/screen.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace
{
Screen1Introspect gInfo;

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const clap_plugin_descriptor_t kDesc[] = {
    {.clap_version = CLAP_VERSION, .id = "test.screen1", .name = "Screen one", .vendor = "test", .features = kFeatures},
    {.clap_version = CLAP_VERSION,
     .id = "test.screen12",
     .name = "Screen both",
     .vendor = "test",
     .features = kFeatures},
};

struct ParamDef
{
    clap_id id;
    const char* name;
    double min, max, def;
    bool stepped, readOnly;
};
const ParamDef kParamDefs[Screen1Introspect::kParams] = {
    {10, "Cutoff", 0.0, 1.0, 0.5, false, false}, {11, "Reso", 0.0, 1.0, 0.25, false, false},
    {12, "Drive", 0.0, 10.0, 1.0, false, false}, {13, "Mode", 0.0, 3.0, 0.0, true, false},
    {14, "Level", 0.0, 1.0, 0.8, false, false},  {15, "Pan", -1.0, 1.0, 0.0, false, false},
    {16, "Delay", 0.0, 1.0, 0.1, false, false},  {17, "Meter", 0.0, 1.0, 0.0, false, true},
};
int indexOf(clap_id id)
{
    for (int k = 0; k < Screen1Introspect::kParams; ++k)
        if (kParamDefs[k].id == id)
            return k;
    return -1;
}

struct Plugin
{
    bool both = false;
    int tab = 0;
    int picture = 1, painted = 0; // what the canvas should show / shows
};
Plugin& self(const void* p)
{
    return *static_cast<Plugin*>(static_cast<const clap_plugin_t*>(p)->plugin_data);
}

// ---- params ----
bool paramInfo(const clap_plugin_t*, std::uint32_t i, clap_param_info_t* info)
{
    if (i >= static_cast<std::uint32_t>(Screen1Introspect::kParams))
        return false;
    const auto& d = kParamDefs[i];
    *info = {};
    info->id = d.id;
    std::snprintf(info->name, sizeof info->name, "%s", d.name);
    info->min_value = d.min;
    info->max_value = d.max;
    info->default_value = d.def;
    info->flags = d.readOnly ? CLAP_PARAM_IS_READONLY : CLAP_PARAM_IS_AUTOMATABLE;
    if (d.stepped)
        info->flags |= CLAP_PARAM_IS_STEPPED;
    return true;
}
bool paramValue(const clap_plugin_t*, clap_id id, double* v)
{
    const int k = indexOf(id);
    if (k < 0)
        return false;
    *v = gInfo.values[k].load();
    return true;
}
void apply(const clap_input_events_t* in)
{
    for (std::uint32_t i = 0; in != nullptr && i < in->size(in); ++i)
    {
        const auto* e = in->get(in, i);
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || e->type != CLAP_EVENT_PARAM_VALUE)
            continue;
        const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
        if (const int k = indexOf(v->param_id); k >= 0)
        {
            gInfo.values[k] = v->value;
            ++gInfo.valueEvents[k];
        }
    }
}
const clap_plugin_params_t kParamsExt{
    [](const clap_plugin_t*) -> std::uint32_t { return Screen1Introspect::kParams; },
    paramInfo,
    paramValue,
    nullptr,
    nullptr,
    [](const clap_plugin_t*, const clap_input_events_t* in, const clap_output_events_t*)
    {
        ++gInfo.flushes;
        apply(in);
    }};

// ---- org.sixteen.screen/1 ----
bool render1(const void* p, const sixteen_screen_surface_v1_t* s, bool full)
{
    auto& pl = self(p);
    ++gInfo.renders;
    gInfo.fullRenders += full ? 1 : 0;
    gInfo.width = s->width;
    gInfo.height = s->height;
    gInfo.stride = s->stride;
    gInfo.nowMs = s->now_ms;
    if (gInfo.animate)
        ++pl.picture;
    if (! full && pl.picture == pl.painted)
        return false;
    pl.painted = pl.picture;
    const std::uint32_t colour = 0xff000000u | static_cast<std::uint32_t>(pl.picture & 0xffffff);
    for (int y = 0; y < s->height; ++y)
        std::fill_n(s->pixels + static_cast<std::ptrdiff_t>(y) * s->stride, s->width, colour);
    return true;
}
bool touch1(const void* p, std::int32_t phase, std::int32_t x, std::int32_t y)
{
    ++gInfo.touches;
    if (phase == SIXTEEN_TOUCH_V1_UP)
        return false;
    gInfo.values[0] = std::clamp(x, 0, SIXTEEN_SCREEN_V1_WIDTH - 1) / double(SIXTEEN_SCREEN_V1_WIDTH - 1);
    gInfo.values[7] = std::clamp(y, 0, SIXTEEN_SCREEN_V1_HEIGHT - 1) / double(SIXTEEN_SCREEN_V1_HEIGHT - 1);
    ++self(p).picture;
    return true;
}
bool turn1(const void* p, std::int32_t delta)
{
    auto& pl = self(p);
    pl.tab = ((pl.tab + delta) % 3 + 3) % 3;
    ++pl.picture;
    return true;
}
bool push1(const void* p)
{
    gInfo.values[3] = static_cast<double>((static_cast<int>(gInfo.values[3].load()) + 1) % 4);
    ++self(p).picture;
    return true;
}
bool knobs1(const void* p, std::uint32_t ids[SIXTEEN_SCREEN_V1_KNOB_COUNT], char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE])
{
    ++gInfo.knobReads;
    switch (self(p).tab)
    {
    case 0:
        for (int k = 0; k < SIXTEEN_SCREEN_V1_KNOB_COUNT; ++k)
            ids[k] = kParamDefs[k].id;
        std::snprintf(tab, SIXTEEN_SCREEN_V1_TAB_NAME_SIZE, "FILTER");
        return true;
    case 1:
        ids[0] = 16;
        ids[3] = 99; // not a parameter: an empty knob
        std::snprintf(tab, SIXTEEN_SCREEN_V1_TAB_NAME_SIZE, "FX");
        return true;
    default:
        return false;
    }
}
const sixteen_plugin_screen_v1_t kScreen1{
    [](const void*) { ++gInfo.opens; }, [](const void*) { ++gInfo.closes; }, render1, touch1, turn1, push1, knobs1};

// ---- org.sixteen.screen/2 (test.screen12 only) ----
std::uint32_t render2(const void*, const sixteen_screen_surface_t* s, bool, sixteen_screen_rect_t* dirty, std::uint32_t)
{
    ++gInfo.renders2;
    dirty[0] = {0, 0, s->width, s->height};
    return 1;
}
const sixteen_plugin_screen_t kScreen2{sizeof(sixteen_plugin_screen_t),
                                       SIXTEEN_SCREEN_VERSION,
                                       nullptr,
                                       nullptr,
                                       nullptr,
                                       render2,
                                       nullptr,
                                       nullptr,
                                       nullptr};

// ---- ports ----
std::uint32_t audioCount(const clap_plugin_t*, bool input)
{
    return input ? 0 : 1;
}
bool audioGet(const clap_plugin_t*, std::uint32_t i, bool input, clap_audio_port_info_t* info)
{
    if (input || i != 0)
        return false;
    *info = {};
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kAudio = {audioCount, audioGet};

const void* getExtension(const clap_plugin_t* p, const char* id)
{
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
        return &kParamsExt;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)
        return &kAudio;
    if (std::strcmp(id, SIXTEEN_EXT_SCREEN_V1) == 0)
        return &kScreen1;
    if (std::strcmp(id, SIXTEEN_EXT_SCREEN) == 0 && static_cast<Plugin*>(p->plugin_data)->both)
        return &kScreen2;
    if (std::strcmp(id, SCREEN1_EXT_INTROSPECT) == 0)
        return &gInfo;
    return nullptr; // no clap.state: the host keeps the parameters (params-v1)
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t*, const char* id)
{
    for (const auto& d : kDesc)
        if (std::strcmp(id, d.id) == 0)
        {
            auto* pl = new Plugin();
            pl->both = &d == &kDesc[1];
            auto* p = new clap_plugin_t();
            p->desc = &d;
            p->plugin_data = pl;
            p->init = [](const clap_plugin_t*)
            {
                gInfo.resetValues();
                return true;
            };
            p->destroy = [](const clap_plugin_t* q)
            {
                delete static_cast<Plugin*>(q->plugin_data);
                delete q;
            };
            p->activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
            p->deactivate = [](const clap_plugin_t*) {};
            p->start_processing = [](const clap_plugin_t*) { return true; };
            p->stop_processing = [](const clap_plugin_t*) {};
            p->reset = [](const clap_plugin_t*) {};
            p->process = [](const clap_plugin_t*, const clap_process_t* pr) -> clap_process_status
            {
                ++gInfo.processes;
                apply(pr->in_events);
                for (std::uint32_t c = 0; c < 2; ++c)
                    std::fill_n(pr->audio_outputs[0].data32[c], pr->frames_count, 0.0f);
                return CLAP_PROCESS_SLEEP;
            };
            p->get_extension = getExtension;
            p->on_main_thread = [](const clap_plugin_t*) {};
            return p;
        }
    return nullptr;
}

const clap_plugin_factory_t kFactory = {[](const clap_plugin_factory_t*) -> std::uint32_t { return 2; },
                                        [](const clap_plugin_factory_t*, std::uint32_t i)
                                        { return i < 2 ? &kDesc[i] : nullptr; }, create};
} // namespace

void Screen1Introspect::resetValues() noexcept
{
    for (int k = 0; k < kParams; ++k)
        values[k] = kParamDefs[k].def;
}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry{
    CLAP_VERSION, [](const char*) { return true; }, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
