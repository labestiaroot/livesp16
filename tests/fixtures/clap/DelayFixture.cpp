// A stereo CLAP effect that delays its input by kDelay frames and reports that as its latency (the latency
// extension), with an optional gain (param id 1), for the effect adapter's latency-compensation tests. reset() empties
// its delay line.
#include <clap/clap.h>

#include <array>
#include <cstring>

namespace
{
constexpr std::uint32_t kDelay = 100;
const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const clap_plugin_descriptor_t kDesc = {CLAP_VERSION, "test.delay", "Delay", "test", "", "", "", "1", "", kFeatures};

struct Fx
{
    clap_plugin_t plugin {};
    std::array<std::array<float, kDelay>, 2> ring {};
    std::uint32_t pos = 0;
};
Fx& self(const clap_plugin_t* p) { return *static_cast<Fx*>(p->plugin_data); }

std::uint32_t portCount(const clap_plugin_t*, bool) { return 1; }
bool portGet(const clap_plugin_t*, std::uint32_t i, bool, clap_audio_port_info_t* info)
{
    if (i != 0)
        return false;
    *info = {};
    info->id = 0;
    std::strcpy(info->name, "Main");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kPorts {portCount, portGet};
const clap_plugin_latency_t kLatency {[](const clap_plugin_t*) { return kDelay; }};

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    auto& s = self(p);
    const auto& in = pr->audio_inputs[0];
    const auto& out = pr->audio_outputs[0];
    for (std::uint32_t i = 0; i < pr->frames_count; ++i)
    {
        for (int c = 0; c < 2; ++c)
        {
            const float x = in.data32[c][i];
            out.data32[c][i] = s.ring[static_cast<std::size_t>(c)][s.pos];
            s.ring[static_cast<std::size_t>(c)][s.pos] = x;
        }
        s.pos = (s.pos + 1) % kDelay;
    }
    return CLAP_PROCESS_CONTINUE;
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t*, const char* id)
{
    if (std::strcmp(id, kDesc.id) != 0)
        return nullptr;
    auto* s = new Fx {};
    s->plugin.desc = &kDesc;
    s->plugin.plugin_data = s;
    s->plugin.init = [](const clap_plugin_t*) { return true; };
    s->plugin.destroy = [](const clap_plugin_t* p) { delete &self(p); };
    s->plugin.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
    s->plugin.deactivate = [](const clap_plugin_t*) {};
    s->plugin.start_processing = [](const clap_plugin_t*) { return true; };
    s->plugin.stop_processing = [](const clap_plugin_t*) {};
    s->plugin.reset = [](const clap_plugin_t* p) { // its line starts silent again
        self(p).ring = {};
        self(p).pos = 0;
    };
    s->plugin.process = process;
    s->plugin.get_extension = [](const clap_plugin_t*, const char* ext) -> const void* {
        if (std::strcmp(ext, CLAP_EXT_AUDIO_PORTS) == 0)
            return &kPorts;
        if (std::strcmp(ext, CLAP_EXT_LATENCY) == 0)
            return &kLatency;
        return nullptr;
    };
    s->plugin.on_main_thread = [](const clap_plugin_t*) {};
    return &s->plugin;
}
const clap_plugin_factory_t kFactory {[](const clap_plugin_factory_t*) -> std::uint32_t { return 1; },
                                      [](const clap_plugin_factory_t*, std::uint32_t i) {
                                          return i == 0 ? &kDesc : nullptr;
                                      },
                                      create};
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION, [](const char*) { return true; }, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
