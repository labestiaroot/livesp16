// A CLAP bundle that reports what the host does (FixtureIntrospect.h), for the host's lifecycle, thread, note
// dialect, tail, latency, restart, timer, parameter and state tests.
//
// Descriptors: test.synth.clap (note port: CLAP dialect), test.synth.midi (MIDI dialect only), test.synth.both
// (CLAP + MIDI, CLAP preferred), test.synth.nonotes (no note port), test.synth.midipref (CLAP + MIDI, MIDI preferred),
// test.synth.port2 (port 0 MIDI only, port 1 CLAP). One mono voice: while a note is held the output
// is velocity × 0.5 (L) and × 0.25 (R) from the note's frame on (sample-accurate), after the note off half of that
// for releaseFrames, then silence and (sendNoteEnd) a NOTE_END. Gain (id 1, 0–2) multiplies it. A note on also
// outputs the value of "Velocity" (id 5, read-only) as a parameter event. Setting "Restart" (id 2) to 1 calls
// host->request_restart from process().
//
// Presets (preset-discovery + preset-load): a FILE location, $FIXTURE_PRESET_DIR, of "*.tsyp" text files with the
// lines name=<name>, plugin=<id> (optional) and gain=<value>; loading one sets Gain.
//
// clap.render: takes either mode (no hard real-time need) and reports the last one set (FixtureIntrospect::renderMode).
// allocateInProcess: process() allocates on the heap, as CLAP's offline mode allows (counted per mode).
#include "FixtureIntrospect.h"

#include <clap/clap.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>

namespace
{
FixtureIntrospect gInfo;

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, nullptr};
enum Kind { ClapNotes, MidiNotes, BothNotes, NoNotes, MidiPreferred, SecondPort, Kinds };
static int gGainCookie = 0;
const clap_plugin_descriptor_t kDesc[Kinds] = {
    {.clap_version = CLAP_VERSION, .id = "test.synth.clap", .name = "Synth (CLAP notes)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.midi", .name = "Synth (MIDI notes)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.both", .name = "Synth (both)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.nonotes", .name = "Synth (no notes)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.midipref", .name = "Synth (MIDI preferred)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.port2", .name = "Synth (CLAP on port 1)", .vendor = "test",
     .features = kFeatures},
};

constexpr clap_id kGain = 1, kRestart = 2, kVelocity = 5;

struct Synth
{
    const clap_host_t* host = nullptr;
    const clap_host_thread_check_t* threads = nullptr;
    const clap_host_timer_support_t* timers = nullptr;
    Kind kind = ClapNotes;
    double gain = 1.0, restart = 0.0, velocityOut = 0.0;
    bool held = false;
    int release = 0;      // frames of release left
    float level = 0.0f;
    std::int32_t noteId = -1;
    std::int16_t key = -1;
    bool endPending = false;
    bool offline = false; // clap.render's mode
    clap_id timer = CLAP_INVALID_ID;
    std::uint32_t openGestures = 0; // bit per parameter id: GESTURE_BEGIN seen in this activation, END not yet
};
std::atomic<float*> gScratch{nullptr}; // allocateInProcess's block (kept where the compiler cannot elide it)

Synth& self(const clap_plugin_t* p) { return *static_cast<Synth*>(p->plugin_data); }

void expectMain(const Synth& s)
{
    if (s.threads != nullptr && ! s.threads->is_main_thread(s.host))
        ++gInfo.wrongThread;
}
void expectAudio(const Synth& s)
{
    if (s.threads != nullptr && ! s.threads->is_audio_thread(s.host))
        ++gInfo.wrongThread;
}

// ---- params ----
std::uint32_t paramCount(const clap_plugin_t*) { return 3; }
bool paramInfo(const clap_plugin_t*, std::uint32_t i, clap_param_info_t* info)
{
    *info = {};
    switch (i)
    {
        case 0:
            info->id = kGain;
            std::strcpy(info->name, "Gain");
            info->max_value = 2.0;
            info->default_value = 1.0;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE;
            info->cookie = &gGainCookie;
            return true;
        case 1:
            info->id = kRestart;
            std::strcpy(info->name, "Restart");
            info->max_value = 1.0;
            info->flags = CLAP_PARAM_IS_STEPPED;
            return true;
        case 2:
            info->id = kVelocity;
            std::strcpy(info->name, "Velocity");
            info->max_value = 1.0;
            info->flags = CLAP_PARAM_IS_READONLY;
            return true;
        default: return false;
    }
}
bool paramValue(const clap_plugin_t* p, clap_id id, double* v)
{
    auto& s = self(p);
    switch (id)
    {
        case kGain: *v = s.gain; return true;
        case kRestart: *v = s.restart; return true;
        case kVelocity: *v = s.velocityOut; return true;
        default: return false;
    }
}
bool valueToText(const clap_plugin_t*, clap_id id, double v, char* out, std::uint32_t size)
{
    if (id != kGain || size < 8)
        return false;
    std::snprintf(out, size, "x%.1f", v);
    return true;
}

void applyEvent(const clap_plugin_t* p, const clap_event_header_t* e, const clap_output_events_t* out)
{
    auto& s = self(p);
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;
    gInfo.lastEventTime = e->time;
    const auto noteOn = [&](std::int16_t key, double vel, std::int32_t id, std::int16_t ch) {
        s.held = true;
        s.level = static_cast<float>(vel);
        s.key = key;
        s.noteId = id;
        s.release = 0;
        gInfo.lastKey = key;
        gInfo.lastNoteId = id;
        gInfo.lastChannel = ch;
        s.velocityOut = vel;
        if (out != nullptr)
        {
            clap_event_param_value_t v {};
            v.header = {sizeof(v), e->time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            v.param_id = kVelocity;
            v.note_id = -1;
            v.port_index = v.channel = v.key = -1;
            v.value = vel;
            out->try_push(out, &v.header);
        }
    };
    const auto noteOff = [&] {
        if (s.held)
        {
            s.held = false;
            s.release = gInfo.releaseFrames;
            s.endPending = gInfo.sendNoteEnd;
        }
    };
    switch (e->type)
    {
        case CLAP_EVENT_NOTE_ON:
        {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
            ++gInfo.noteOns;
            gInfo.lastNotePort = n->port_index;
            noteOn(n->key, n->velocity, n->note_id, n->channel);
            break;
        }
        case CLAP_EVENT_NOTE_OFF:
            ++gInfo.noteOffs;
            gInfo.lastOffKey = reinterpret_cast<const clap_event_note_t*>(e)->key;
            gInfo.lastOffNoteId = reinterpret_cast<const clap_event_note_t*>(e)->note_id;
            gInfo.lastOffPort = reinterpret_cast<const clap_event_note_t*>(e)->port_index;
            gInfo.lastOffChannel = reinterpret_cast<const clap_event_note_t*>(e)->channel;
            noteOff();
            break;
        case CLAP_EVENT_NOTE_CHOKE:
            ++gInfo.chokes;
            gInfo.lastOffKey = reinterpret_cast<const clap_event_note_t*>(e)->key;
            gInfo.lastOffNoteId = reinterpret_cast<const clap_event_note_t*>(e)->note_id;
            gInfo.lastOffPort = reinterpret_cast<const clap_event_note_t*>(e)->port_index;
            gInfo.lastOffChannel = reinterpret_cast<const clap_event_note_t*>(e)->channel;
            s.held = false;
            s.release = 0;
            break;
        case CLAP_EVENT_NOTE_EXPRESSION: ++gInfo.expressions; break;
        case CLAP_EVENT_MIDI:
        {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(e);
            const int st = m->data[0] & 0xf0;
            gInfo.lastMidiStatus = m->data[0];
            if (st == 0x90 && m->data[2] > 0)
            {
                ++gInfo.midiNoteOns;
                gInfo.lastNotePort = m->port_index;
                noteOn(m->data[1], m->data[2] / 127.0, -1, static_cast<std::int16_t>(m->data[0] & 0x0f));
            }
            else if (st == 0x80 || st == 0x90)
            {
                ++gInfo.midiNoteOffs;
                noteOff();
            }
            else if (st == 0xb0)
                ++gInfo.midiCcs;
            else if (st == 0xe0)
                ++gInfo.midiBends;
            break;
        }
        case CLAP_EVENT_PARAM_VALUE:
        {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
            ++gInfo.paramValues;
            gInfo.lastParamTime = e->time;
            gInfo.lastParamCookie.store(v->cookie, std::memory_order_relaxed);
            if (v->param_id == kGain)
                s.gain = v->value;
            if (v->param_id == kRestart)
            {
                s.restart = v->value;
                if (v->value >= 0.5)
                    s.host->request_restart(s.host);
            }
            break;
        }
        case CLAP_EVENT_PARAM_MOD:
            ++gInfo.paramMods;
            gInfo.lastModAmount = reinterpret_cast<const clap_event_param_mod_t*>(e)->amount;
            gInfo.lastParamTime = e->time;
            break;
        case CLAP_EVENT_PARAM_GESTURE_BEGIN:
        case CLAP_EVENT_PARAM_GESTURE_END:
        {
            ++gInfo.gestures;
            const auto id = reinterpret_cast<const clap_event_param_gesture_t*>(e)->param_id;
            const std::uint32_t bit = id < 32 ? 1u << id : 0u;
            if (e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN)
                s.openGestures |= bit;
            else if ((s.openGestures & bit) == 0)
                ++gInfo.unmatchedGestureEnds; // CLAP pairs gestures within one activation
            else
                s.openGestures &= ~bit;
            break;
        }
        default: break;
    }
}

void flush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
{
    for (std::uint32_t i = 0; in != nullptr && i < in->size(in); ++i)
        applyEvent(p, in->get(in, i), out);
}

const clap_plugin_params_t kParams {paramCount, paramInfo, paramValue, valueToText, nullptr, flush};

// ---- state ----
bool stateSave(const clap_plugin_t* p, const clap_ostream_t* os)
{
    expectMain(self(p));
    const double g = self(p).gain;
    const char magic[4] = {'T', 'S', 'Y', '1'};
    return os->write(os, magic, 4) == 4 && os->write(os, &g, sizeof g) == sizeof g;
}
bool stateLoad(const clap_plugin_t* p, const clap_istream_t* is)
{
    expectMain(self(p));
    char magic[4] {};
    double g = 0.0;
    if (is->read(is, magic, 4) != 4 || std::memcmp(magic, "TSY1", 4) != 0 || is->read(is, &g, sizeof g) != sizeof g)
        return false;
    self(p).gain = g;
    return true;
}
const clap_plugin_state_t kState {stateSave, stateLoad};

// ---- ports, note ports, latency, tail, timers ----
std::uint32_t audioCount(const clap_plugin_t*, bool input) { return input ? 0 : 1; }
bool audioGet(const clap_plugin_t*, std::uint32_t i, bool input, clap_audio_port_info_t* info)
{
    if (input || i != 0)
        return false;
    *info = {};
    info->id = 0;
    std::strcpy(info->name, "out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kAudio {audioCount, audioGet};

std::uint32_t noteCount(const clap_plugin_t* p, bool input)
{
    if (! input || self(p).kind == NoNotes)
        return 0;
    return self(p).kind == SecondPort ? 2 : 1;
}
bool noteGet(const clap_plugin_t* p, std::uint32_t i, bool input, clap_note_port_info_t* info)
{
    if (! input || i >= noteCount(p, input))
        return false;
    *info = {};
    info->id = i;
    std::strcpy(info->name, "notes");
    switch (self(p).kind)
    {
        case ClapNotes: info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP; break;
        case MidiNotes: info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI; break;
        case MidiPreferred:
            info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
            info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
            break;
        case SecondPort:
            info->supported_dialects = info->preferred_dialect =
                i == 0 ? CLAP_NOTE_DIALECT_MIDI : CLAP_NOTE_DIALECT_CLAP;
            break;
        default:
            info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
            info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
            break;
    }
    return true;
}
const clap_plugin_note_ports_t kNotes {noteCount, noteGet};
const clap_plugin_latency_t kLatency {[](const clap_plugin_t*) -> std::uint32_t { return gInfo.latency; }};
const clap_plugin_tail_t kTail {[](const clap_plugin_t*) -> std::uint32_t { return gInfo.tail; }};
const clap_plugin_timer_support_t kTimer {[](const clap_plugin_t*, clap_id) { ++gInfo.timerTicks; }};
const clap_plugin_render_t kRender {[](const clap_plugin_t*) { return false; },
                                    [](const clap_plugin_t* p, clap_plugin_render_mode mode) {
                                        const auto& st = self(p);
                                        if (st.threads != nullptr && ! st.threads->is_main_thread(st.host))
                                            ++gInfo.renderSetsOffMain; // [main-thread]
                                        gInfo.renderMode = mode;
                                        self(p).offline = mode == CLAP_RENDER_OFFLINE;
                                        return true;
                                    }};

const void* FIXTURE_INTROSPECT_PTR = &gInfo;

// ---- presets ----
std::map<std::string, std::string> readPreset(const char* path)
{
    std::map<std::string, std::string> kv;
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);)
        if (const auto eq = line.find('='); eq != std::string::npos)
            kv[line.substr(0, eq)] = line.substr(eq + 1);
    return kv;
}
bool presetLoad(const clap_plugin_t* p, std::uint32_t kind, const char* location, const char*);
const clap_plugin_preset_load_t kPresetLoad {presetLoad};

const void* getExtension(const clap_plugin_t*, const char* id)
{
    if (std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0)
        return &kPresetLoad;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
        return &kParams;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)
        return &kState;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)
        return &kAudio;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)
        return &kNotes;
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
        return &kLatency;
    if (std::strcmp(id, CLAP_EXT_TAIL) == 0)
        return &kTail;
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0)
        return &kTimer;
    if (std::strcmp(id, CLAP_EXT_RENDER) == 0)
        return &kRender;
    if (std::strcmp(id, FIXTURE_EXT_INTROSPECT) == 0)
        return FIXTURE_INTROSPECT_PTR;
    return nullptr;
}

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    auto& s = self(p);
    expectAudio(s);
    ++gInfo.processes;
    gInfo.lastFrames = pr->frames_count;
    gInfo.lastSteadyTime = pr->steady_time;
    if (pr->transport != nullptr)
    {
        gInfo.lastTempo = pr->transport->tempo;
        gInfo.lastPlaying = (pr->transport->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
    }
    if (pr->audio_outputs_count != 1 || pr->audio_outputs[0].channel_count != 2)
        return CLAP_PROCESS_ERROR;
    if (gInfo.allocateInProcess) // as CLAP lets a plug-in in offline mode do (and no other)
    {
        gScratch.store(new float[pr->frames_count + 1]);
        delete[] gScratch.exchange(nullptr);
        ++(s.offline ? gInfo.offlineAllocations : gInfo.liveAllocations);
    }
    float* l = pr->audio_outputs[0].data32[0];
    float* r = pr->audio_outputs[0].data32[1];
    const std::uint32_t n = pr->in_events->size(pr->in_events);
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < pr->frames_count; ++i)
    {
        while (next < n)
        {
            const auto* e = pr->in_events->get(pr->in_events, next);
            if (e->time > i)
                break;
            applyEvent(p, e, pr->out_events);
            ++next;
        }
        float v = 0.0f;
        if (s.held)
            v = s.level;
        else if (s.release > 0)
        {
            v = 0.5f * s.level;
            if (--s.release == 0 && s.endPending)
            {
                s.endPending = false;
                clap_event_note_t end {};
                end.header = {sizeof(end), i, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_END, 0};
                end.note_id = s.noteId;
                end.port_index = 0;
                end.channel = 0;
                end.key = s.key;
                pr->out_events->try_push(pr->out_events, &end.header);
            }
        }
        const float g = static_cast<float>(s.gain);
        l[i] = 0.5f * v * g;
        r[i] = 0.25f * v * g;
    }
    for (; next < n; ++next)
        applyEvent(p, pr->in_events->get(pr->in_events, next), pr->out_events);
    switch (gInfo.statusMode.load())
    {
        case 1: return CLAP_PROCESS_CONTINUE_IF_NOT_QUIET;
        case 2: return CLAP_PROCESS_TAIL;
        case 3: return CLAP_PROCESS_SLEEP;
        default: return CLAP_PROCESS_CONTINUE;
    }
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    for (int k = 0; k < Kinds; ++k)
        if (std::strcmp(id, kDesc[k].id) == 0)
        {
            auto* s = new Synth {};
            s->host = host;
            s->kind = static_cast<Kind>(k);
            auto* p = new clap_plugin_t {};
            p->desc = &kDesc[k];
            p->plugin_data = s;
            p->init = [](const clap_plugin_t* pl) {
                auto& st = self(pl);
                st.threads = static_cast<const clap_host_thread_check_t*>(
                    st.host->get_extension(st.host, CLAP_EXT_THREAD_CHECK));
                st.timers = static_cast<const clap_host_timer_support_t*>(
                    st.host->get_extension(st.host, CLAP_EXT_TIMER_SUPPORT));
                expectMain(st);
                ++gInfo.inits;
                if (st.timers != nullptr)
                    st.timers->register_timer(st.host, 10, &st.timer);
                return true;
            };
            p->destroy = [](const clap_plugin_t* pl) {
                expectMain(self(pl));
                if (self(pl).timers != nullptr && self(pl).timer != CLAP_INVALID_ID)
                    self(pl).timers->unregister_timer(self(pl).host, self(pl).timer);
                delete static_cast<Synth*>(pl->plugin_data);
                delete pl;
            };
            p->activate = [](const clap_plugin_t* pl, double, std::uint32_t, std::uint32_t) {
                expectMain(self(pl));
                ++gInfo.activates;
                if (gInfo.refuseActivate)
                    return false;
                self(pl).openGestures = 0;
                self(pl).host->request_callback(self(pl).host);
                return true;
            };
            p->deactivate = [](const clap_plugin_t* pl) {
                expectMain(self(pl));
                ++gInfo.deactivates;
            };
            p->start_processing = [](const clap_plugin_t* pl) {
                expectAudio(self(pl));
                ++gInfo.starts;
                return true;
            };
            p->stop_processing = [](const clap_plugin_t* pl) {
                expectAudio(self(pl));
                ++gInfo.stops;
            };
            p->reset = [](const clap_plugin_t* pl) {
                expectAudio(self(pl));
                ++gInfo.resets;
            };
            p->process = process;
            p->get_extension = getExtension;
            p->on_main_thread = [](const clap_plugin_t* pl) {
                expectMain(self(pl));
                ++gInfo.mainThreadCallbacks;
            };
            return p;
        }
    return nullptr;
}

const clap_plugin_factory_t kFactory {[](const clap_plugin_factory_t*) -> std::uint32_t {
                                          return gInfo.onePlugin ? 1u : static_cast<std::uint32_t>(Kinds);
                                      },
                                      [](const clap_plugin_factory_t*, std::uint32_t i) {
                                          return i < Kinds ? &kDesc[i] : nullptr;
                                      },
                                      create};
int gInitCount = 0;

bool presetLoad(const clap_plugin_t* p, std::uint32_t kind, const char* location, const char*)
{
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || location == nullptr)
        return false;
    auto kv = readPreset(location);
    if (kv.count("gain") == 0)
        return false;
    auto& s = *static_cast<Synth*>(p->plugin_data);
    s.gain = std::atof(kv["gain"].c_str());
    if (const auto* h = static_cast<const clap_host_preset_load_t*>(s.host->get_extension(s.host, CLAP_EXT_PRESET_LOAD)))
        h->loaded(s.host, kind, location, nullptr);
    return true;
}

const clap_preset_discovery_provider_descriptor_t kProviderDesc {CLAP_VERSION, "test.presets", "Test presets", "test"};
struct Provider
{
    clap_preset_discovery_provider_t iface {};
    const clap_preset_discovery_indexer_t* indexer = nullptr;
};
const clap_preset_discovery_provider_t* createProvider(const clap_preset_discovery_factory_t*,
                                                       const clap_preset_discovery_indexer_t* indexer, const char*)
{
    auto* pr = new Provider {};
    pr->indexer = indexer;
    pr->iface.desc = &kProviderDesc;
    pr->iface.provider_data = pr;
    pr->iface.init = [](const clap_preset_discovery_provider_t* self) {
        const auto* ix = static_cast<Provider*>(self->provider_data)->indexer;
        const char* dir = std::getenv("FIXTURE_PRESET_DIR");
        if (dir == nullptr)
            return true;
        clap_preset_discovery_filetype_t type {"Test preset", nullptr, "tsyp"};
        ix->declare_filetype(ix, &type);
        clap_preset_discovery_location_t loc {CLAP_PRESET_DISCOVERY_IS_USER_CONTENT, "Test", CLAP_PRESET_DISCOVERY_LOCATION_FILE,
                                              dir};
        return ix->declare_location(ix, &loc);
    };
    pr->iface.destroy = [](const clap_preset_discovery_provider_t* self) {
        delete static_cast<Provider*>(self->provider_data);
    };
    pr->iface.get_metadata = [](const clap_preset_discovery_provider_t*, std::uint32_t kind, const char* location,
                                const clap_preset_discovery_metadata_receiver_t* rx) {
        if (kind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || location == nullptr)
            return false;
        auto kv = readPreset(location);
        if (! rx->begin_preset(rx, kv["name"].c_str(), nullptr))
            return false;
        if (kv.count("plugin") != 0)
        {
            const clap_universal_plugin_id_t uid {"clap", kv["plugin"].c_str()};
            rx->add_plugin_id(rx, &uid);
        }
        rx->add_creator(rx, "fixture");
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

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [](const char*) {
        ++gInitCount; // the registry inits a binary once while it holds it
        return true;
    },
    [] { --gInitCount; }, // inits not matched by a deinit: a binary that stays mapped (NODELETE) keeps its count
    [](const char* id) -> const void* {
        if (std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0)
            return &kFactory;
        if (std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0)
            return &kPresetFactory;
        if (std::strcmp(id, "org.freesp16.test.init-count") == 0)
            return &gInitCount;
        return nullptr;
    }};
