// PR-COV-5A Pass 2 QA: black-box CLAP ABI + boundary/fuzz coverage for sdk/sp16-clap/example
// (ExampleScreen.cpp, ExampleSynth.cpp, SynthCore.h). All checks execute the real compiled
// sp16_example_synth.clap binary and SynthCore directly under ASan/UBSan.
#include "PluginTestUtil.h"

#include "SynthCore.h"

#include <clap/clap.h>
#include <sixteen/screen.h>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace
{
using plugin::clap::Dso;
using plugin::clap::DsoRegistry;

struct PluginDeleter
{
    void operator()(const clap_plugin_t* p) const noexcept
    {
        if (p != nullptr && p->destroy != nullptr)
            p->destroy(p);
    }
};

struct ProviderDeleter
{
    void operator()(const clap_preset_discovery_provider_t* p) const noexcept
    {
        if (p != nullptr && p->destroy != nullptr)
            p->destroy(p);
    }
};

using PluginPtr = std::unique_ptr<const clap_plugin_t, PluginDeleter>;
using ProviderPtr = std::unique_ptr<const clap_preset_discovery_provider_t, ProviderDeleter>;

struct HostState
{
    int redraws = 0;
    int presetsLoaded = 0;
    std::string lastPresetKey;
    std::uint32_t lastPresetKind = 0;
    bool exposeScreen = true;
    bool screenHasCallback = true;
    bool exposePresetLoad = true;
    bool presetLoadHasCallback = true;
    bool hostHasGetExt = true;

    sixteen_host_screen_t screenExt{};
    clap_host_preset_load_t presetLoadExt{};
    clap_host_t host{};

    static HostState& from(const clap_host_t* h) { return *static_cast<HostState*>(h->host_data); }

    static void onRedraw(const void* h) { ++from(static_cast<const clap_host_t*>(h)).redraws; }
    static void onPresetLoaded(const clap_host_t* h, std::uint32_t kind, const char*, const char* key)
    {
        auto& st = from(h);
        ++st.presetsLoaded;
        st.lastPresetKind = kind;
        st.lastPresetKey = key != nullptr ? key : "";
    }
    static void onRequestRestart(const clap_host_t*) {}
    static void onRequestProcess(const clap_host_t*) {}
    static void onRequestCallback(const clap_host_t*) {}

    static const void* getExt(const clap_host_t* h, const char* id)
    {
        auto& st = from(h);
        if (id == nullptr)
            return nullptr;
        if (st.exposeScreen && std::strcmp(id, SIXTEEN_EXT_SCREEN_HOST) == 0)
            return &st.screenExt;
        if (st.exposePresetLoad && std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0)
            return &st.presetLoadExt;
        return nullptr;
    }

    void setup()
    {
        screenExt = {};
        screenExt.struct_size = sizeof(screenExt);
        screenExt.version = SIXTEEN_SCREEN_VERSION;
        screenExt.request_redraw = screenHasCallback ? onRedraw : nullptr;

        presetLoadExt = {};
        presetLoadExt.loaded = presetLoadHasCallback ? onPresetLoaded : nullptr;

        host = {};
        host.clap_version = CLAP_VERSION;
        host.host_data = this;
        host.name = "cov5a-host";
        host.vendor = "sp16-qa";
        host.url = "";
        host.version = "1.0.0";
        host.get_extension = hostHasGetExt ? getExt : nullptr;
        host.request_restart = onRequestRestart;
        host.request_process = onRequestProcess;
        host.request_callback = onRequestCallback;
    }
};

struct LoadedExample
{
    DsoRegistry reg;
    std::shared_ptr<Dso> dso;
    const clap_plugin_factory_t* factory = nullptr;
    const clap_preset_discovery_factory_t* presetFactory = nullptr;
    std::string pluginId;
    std::string providerId;

    LoadedExample()
    {
        auto res = reg.acquire(plugintest::exampleSynth());
        REQUIRE(res);
        dso = res.value();
        const auto& entry = dso->entry();
        REQUIRE(entry.get_factory != nullptr);
        CHECK(entry.get_factory(nullptr) == nullptr);
        CHECK(entry.get_factory("org.invalid.factory") == nullptr);

        factory = static_cast<const clap_plugin_factory_t*>(entry.get_factory(CLAP_PLUGIN_FACTORY_ID));
        presetFactory =
            static_cast<const clap_preset_discovery_factory_t*>(entry.get_factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
        REQUIRE(factory != nullptr);
        REQUIRE(presetFactory != nullptr);

        REQUIRE(factory->get_plugin_count(factory) == 1);
        const auto* desc = factory->get_plugin_descriptor(factory, 0);
        REQUIRE(desc != nullptr);
        REQUIRE(desc->id != nullptr);
        CHECK(factory->get_plugin_descriptor(factory, 1) == nullptr);
        pluginId = desc->id;

        REQUIRE(presetFactory->count(presetFactory) == 1);
        const auto* pdesc = presetFactory->get_descriptor(presetFactory, 0);
        REQUIRE(pdesc != nullptr);
        REQUIRE(pdesc->id != nullptr);
        CHECK(presetFactory->get_descriptor(presetFactory, 1) == nullptr);
        providerId = pdesc->id;
    }

    PluginPtr makePlugin(HostState& hs, bool activate = true, double sampleRate = 44100.0) const
    {
        hs.setup();
        PluginPtr p(factory->create_plugin(factory, &hs.host, pluginId.c_str()));
        REQUIRE(p != nullptr);
        REQUIRE(p->init(p.get()));
        if (activate)
        {
            REQUIRE(p->activate(p.get(), sampleRate, 1, 256));
            REQUIRE(p->start_processing(p.get()));
        }
        return p;
    }
};

struct EventList
{
    std::vector<const clap_event_header_t*> events;
    clap_input_events_t iface{};

    EventList()
    {
        iface.ctx = this;
        iface.size = [](const clap_input_events_t* list) -> std::uint32_t
        { return static_cast<std::uint32_t>(static_cast<const EventList*>(list->ctx)->events.size()); };
        iface.get = [](const clap_input_events_t* list, std::uint32_t index) -> const clap_event_header_t*
        { return static_cast<const EventList*>(list->ctx)->events[index]; };
    }
};

struct OutputEvents
{
    std::vector<clap_event_note_t> noteEnds;
    std::uint32_t pushCount = 0;
    bool reject = false;
    clap_output_events_t iface{};

    OutputEvents()
    {
        iface.ctx = this;
        iface.try_push = [](const clap_output_events_t* list, const clap_event_header_t* ev) -> bool
        {
            auto* self = static_cast<OutputEvents*>(list->ctx);
            ++self->pushCount;
            if (self->reject)
                return false;
            if (ev != nullptr && ev->type == CLAP_EVENT_NOTE_END && ev->size == sizeof(clap_event_note_t))
            {
                clap_event_note_t n{};
                std::memcpy(&n, ev, sizeof(n));
                self->noteEnds.push_back(n);
            }
            return true;
        };
    }
};

struct MemOStream
{
    std::vector<unsigned char> data;
    std::size_t failAfter = std::numeric_limits<std::size_t>::max();
    std::int64_t failReturn = -1;
    clap_ostream_t iface{};

    MemOStream()
    {
        iface.ctx = this;
        iface.write = [](const clap_ostream_t* s, const void* buf, std::uint64_t size) -> std::int64_t
        {
            auto* self = static_cast<MemOStream*>(s->ctx);
            if (self->data.size() + static_cast<std::size_t>(size) > self->failAfter)
                return self->failReturn;
            const auto* b = static_cast<const unsigned char*>(buf);
            self->data.insert(self->data.end(), b, b + size);
            return static_cast<std::int64_t>(size);
        };
    }
};

struct MemIStream
{
    const unsigned char* data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;
    std::size_t maxChunk = std::numeric_limits<std::size_t>::max();
    std::int64_t eofReturn = 0;
    clap_istream_t iface{};

    explicit MemIStream(const std::vector<unsigned char>& v) : data(v.data()), size(v.size())
    {
        iface.ctx = this;
        iface.read = [](const clap_istream_t* s, void* buf, std::uint64_t count) -> std::int64_t
        {
            auto* self = static_cast<MemIStream*>(s->ctx);
            if (self->pos >= self->size)
                return self->eofReturn;
            const std::size_t avail = self->size - self->pos;
            const std::size_t take = std::min({static_cast<std::size_t>(count), avail, self->maxChunk});
            std::memcpy(buf, self->data + self->pos, take);
            self->pos += take;
            return static_cast<std::int64_t>(take);
        };
    }
};

clap_event_note_t makeNoteEvent(std::uint32_t time, std::uint16_t type, std::int32_t noteId, std::int16_t key,
                                double velocity, std::int16_t channel = 0)
{
    clap_event_note_t e{};
    e.header = {sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, type, 0};
    e.note_id = noteId;
    e.port_index = 0;
    e.channel = channel;
    e.key = key;
    e.velocity = velocity;
    return e;
}

clap_event_midi_t makeMidiEvent(std::uint32_t time, std::uint8_t d0, std::uint8_t d1, std::uint8_t d2)
{
    clap_event_midi_t e{};
    e.header = {sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
    e.port_index = 0;
    e.data[0] = d0;
    e.data[1] = d1;
    e.data[2] = d2;
    return e;
}

clap_event_param_value_t makeParamEvent(std::uint32_t time, clap_id id, double value)
{
    clap_event_param_value_t e{};
    e.header = {sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    e.param_id = id;
    e.cookie = nullptr;
    e.note_id = -1;
    e.port_index = -1;
    e.channel = -1;
    e.key = -1;
    e.value = value;
    return e;
}

clap_process_status runProcess(const clap_plugin_t* p, std::uint32_t frames, float* l, float* r,
                               const clap_input_events_t* inEvents = nullptr,
                               const clap_output_events_t* outEvents = nullptr)
{
    float* ptrs[2] = {l, r};
    clap_audio_buffer_t outBuf{};
    outBuf.data32 = ptrs;
    outBuf.channel_count = 2;
    clap_process_t pr{};
    pr.steady_time = -1;
    pr.frames_count = frames;
    pr.audio_outputs = &outBuf;
    pr.audio_outputs_count = 1;
    pr.in_events = inEvents;
    pr.out_events = outEvents;
    return p->process(p, &pr);
}

bool allFinite(const std::vector<float>& buf)
{
    return std::all_of(buf.begin(), buf.end(), [](float v) { return std::isfinite(v); });
}

float maxAbs(const std::vector<float>& buf)
{
    float m = 0.0f;
    for (float v : buf)
        m = std::max(m, std::fabs(v));
    return m;
}
} // namespace

TEST_CASE("cov5a example synth: factory, lifecycle, extensions, ports, tail and remote controls",
          "[plugin][sdk][cov5a]")
{
    LoadedExample ex;
    HostState hs;
    hs.setup();

    CHECK(ex.factory->create_plugin(ex.factory, nullptr, ex.pluginId.c_str()) == nullptr);
    CHECK(ex.factory->create_plugin(ex.factory, &hs.host, nullptr) == nullptr);
    CHECK(ex.factory->create_plugin(ex.factory, &hs.host, "org.wrong.id") == nullptr);

    // Destroy without activating; also test init null guards and host without get_extension.
    {
        HostState noExtHost;
        noExtHost.hostHasGetExt = false;
        PluginPtr p = ex.makePlugin(noExtHost, false);
        CHECK_FALSE(p->init(nullptr));
        clap_plugin_t nullData{};
        CHECK_FALSE(p->init(&nullData));
        CHECK(p->get_extension(p.get(), nullptr) == nullptr);
        CHECK(p->get_extension(p.get(), "org.unknown.ext") == nullptr);
        p->on_main_thread(p.get());
    }

    PluginPtr p = ex.makePlugin(hs, true, 48000.0);
    const auto* params = static_cast<const clap_plugin_params_t*>(p->get_extension(p.get(), CLAP_EXT_PARAMS));
    const auto* state = static_cast<const clap_plugin_state_t*>(p->get_extension(p.get(), CLAP_EXT_STATE));
    const auto* audio = static_cast<const clap_plugin_audio_ports_t*>(p->get_extension(p.get(), CLAP_EXT_AUDIO_PORTS));
    const auto* notes = static_cast<const clap_plugin_note_ports_t*>(p->get_extension(p.get(), CLAP_EXT_NOTE_PORTS));
    const auto* tail = static_cast<const clap_plugin_tail_t*>(p->get_extension(p.get(), CLAP_EXT_TAIL));
    const auto* remote =
        static_cast<const clap_plugin_remote_controls_t*>(p->get_extension(p.get(), CLAP_EXT_REMOTE_CONTROLS));
    const auto* presetLoad =
        static_cast<const clap_plugin_preset_load_t*>(p->get_extension(p.get(), CLAP_EXT_PRESET_LOAD));
    const auto* screen = static_cast<const sixteen_plugin_screen_t*>(p->get_extension(p.get(), SIXTEEN_EXT_SCREEN));
    REQUIRE(params != nullptr);
    REQUIRE(state != nullptr);
    REQUIRE(audio != nullptr);
    REQUIRE(notes != nullptr);
    REQUIRE(tail != nullptr);
    REQUIRE(remote != nullptr);
    REQUIRE(presetLoad != nullptr);
    REQUIRE(screen != nullptr);

    // Audio ports
    CHECK(audio->count(p.get(), true) == 0);
    CHECK(audio->count(p.get(), false) == 1);
    clap_audio_port_info_t ap{};
    CHECK_FALSE(audio->get(p.get(), 0, true, &ap));
    CHECK_FALSE(audio->get(p.get(), 1, false, &ap));
    REQUIRE(audio->get(p.get(), 0, false, &ap));
    CHECK(ap.channel_count == 2);
    CHECK(ap.in_place_pair == CLAP_INVALID_ID);
    CHECK(std::strcmp(ap.port_type, CLAP_PORT_STEREO) == 0);

    // Note ports
    CHECK(notes->count(p.get(), true) == 1);
    CHECK(notes->count(p.get(), false) == 0);
    clap_note_port_info_t np{};
    CHECK_FALSE(notes->get(p.get(), 0, false, &np));
    CHECK_FALSE(notes->get(p.get(), 1, true, &np));
    REQUIRE(notes->get(p.get(), 0, true, &np));
    CHECK(np.preferred_dialect == CLAP_NOTE_DIALECT_CLAP);
    CHECK(np.supported_dialects == (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI));

    // Tail at 48 kHz with default 200 ms release
    CHECK(tail->get(p.get()) == 9601);

    // Remote controls
    CHECK(remote->count(p.get()) == 1);
    clap_remote_controls_page_t page{};
    CHECK_FALSE(remote->get(p.get(), 1, &page));
    REQUIRE(remote->get(p.get(), 0, &page));
    CHECK(page.page_id == 1);
    CHECK_FALSE(page.is_for_preset);
    CHECK(std::strcmp(page.section_name, "Synth") == 0);
    CHECK(std::strcmp(page.page_name, "Main") == 0);
    CHECK(page.param_ids[0] == sp16example::Wave);
    CHECK(page.param_ids[7] == sp16example::Octave);

    // Re-activating preserves params while changing sample rate.
    EventList ev;
    const auto setRelease = makeParamEvent(0, sp16example::Release, 1000.0);
    ev.events.push_back(&setRelease.header);
    params->flush(p.get(), &ev.iface, nullptr);
    p->stop_processing(p.get());
    p->deactivate(p.get());
    REQUIRE(p->activate(p.get(), 44100.0, 1, 256));
    double rel = 0.0;
    REQUIRE(params->get_value(p.get(), sp16example::Release, &rel));
    CHECK(rel == 1000.0);
    CHECK(tail->get(p.get()) == 44101);
    p->reset(p.get());
    p->deactivate(p.get());
}

TEST_CASE("cov5a example synth: params validation, valueToText fuzzing and flush", "[plugin][sdk][cov5a]")
{
    LoadedExample ex;
    HostState hs;
    PluginPtr p = ex.makePlugin(hs);
    const auto* params = static_cast<const clap_plugin_params_t*>(p->get_extension(p.get(), CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    CHECK(params->count(p.get()) == sp16example::kParamCount);
    CHECK(params->text_to_value == nullptr);

    clap_param_info_t info{};
    CHECK_FALSE(params->get_info(p.get(), sp16example::kParamCount, &info));
    for (std::uint32_t i = 0; i < sp16example::kParamCount; ++i)
    {
        REQUIRE(params->get_info(p.get(), i, &info));
        CHECK(info.id == i);
        const char* expectedModule = i < sp16example::Volume ? "Voice" : "Output";
        CHECK(std::strcmp(info.module, expectedModule) == 0);
    }

    double v = -1.0;
    CHECK_FALSE(params->get_value(p.get(), sp16example::kParamCount, &v));

    // valueToText: null out, zero size, non-finite inputs, invalid id, clamp boundaries.
    char buf[64]{};
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();
    const double ninf = -pinf;
    CHECK_FALSE(params->value_to_text(p.get(), sp16example::Cutoff, 440.0, nullptr, sizeof(buf)));
    CHECK_FALSE(params->value_to_text(p.get(), sp16example::Cutoff, 440.0, buf, 0));
    CHECK_FALSE(params->value_to_text(p.get(), sp16example::Wave, nan, buf, sizeof(buf)));
    CHECK_FALSE(params->value_to_text(p.get(), sp16example::Cutoff, pinf, buf, sizeof(buf)));
    CHECK_FALSE(params->value_to_text(p.get(), sp16example::Octave, ninf, buf, sizeof(buf)));
    CHECK_FALSE(params->value_to_text(p.get(), 999, 1.0, buf, sizeof(buf)));

    REQUIRE(params->value_to_text(p.get(), sp16example::Wave, -5.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "Saw") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Wave, 1.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "Square") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Wave, 99.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "Triangle") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Cutoff, 800.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "800 Hz") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Attack, 5.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "5 ms") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Release, 200.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "200 ms") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Detune, 7.5, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "7.5 ct") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Octave, 1.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "+1") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Octave, 1e20, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "+1000000000") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Octave, -1e20, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "-1000000000") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Volume, 0.5, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "50 %") == 0);
    REQUIRE(params->value_to_text(p.get(), sp16example::Width, 1.0, buf, sizeof(buf)));
    CHECK(std::strcmp(buf, "100 %") == 0);

    // Flush with nullptr input events still calls requestRedraw safely.
    const int before = hs.redraws;
    params->flush(p.get(), nullptr, nullptr);
    CHECK(hs.redraws == before + 1);

    // Fuzz param automation events: non-finite, invalid id, out-of-range clamping, stepped rounding.
    EventList ev;
    const auto eNan = makeParamEvent(0, sp16example::Cutoff, nan);
    const auto ePinf = makeParamEvent(0, sp16example::Volume, pinf);
    const auto eNinf = makeParamEvent(0, sp16example::Detune, ninf);
    const auto eBadId = makeParamEvent(0, 42, 1.0);
    const auto eLow = makeParamEvent(0, sp16example::Cutoff, -50.0);
    const auto eHigh = makeParamEvent(0, sp16example::Width, 5.0);
    const auto eStep = makeParamEvent(0, sp16example::Wave, 1.6);
    const auto eOct = makeParamEvent(0, sp16example::Octave, -1.7);
    ev.events = {&eNan.header, &ePinf.header, &eNinf.header, &eBadId.header,
                 &eLow.header, &eHigh.header, &eStep.header, &eOct.header};
    params->flush(p.get(), &ev.iface, nullptr);

    REQUIRE(params->get_value(p.get(), sp16example::Cutoff, &v));
    CHECK(v == 100.0);
    REQUIRE(params->get_value(p.get(), sp16example::Volume, &v));
    CHECK(v == 0.5);
    REQUIRE(params->get_value(p.get(), sp16example::Detune, &v));
    CHECK(v == 7.0);
    REQUIRE(params->get_value(p.get(), sp16example::Width, &v));
    CHECK(v == 1.0);
    REQUIRE(params->get_value(p.get(), sp16example::Wave, &v));
    CHECK(v == 2.0);
    REQUIRE(params->get_value(p.get(), sp16example::Octave, &v));
    CHECK(v == -2.0);
}

TEST_CASE("cov5a example synth: process guards, zero frames, MIDI/CLAP events and redraw", "[plugin][sdk][cov5a]")
{
    LoadedExample ex;
    HostState hs;
    PluginPtr p = ex.makePlugin(hs);

    std::vector<float> l(64, 0.0f);
    std::vector<float> r(64, 0.0f);
    float* goodPtrs[2] = {l.data(), r.data()};
    float* nullLPtrs[2] = {nullptr, r.data()};
    float* nullRPtrs[2] = {l.data(), nullptr};
    clap_audio_buffer_t outBuf{};
    clap_process_t pr{};

    // Null plugin, null plugin_data, null process struct.
    clap_plugin_t nullData{};
    CHECK(p->process(nullptr, &pr) == CLAP_PROCESS_ERROR);
    CHECK(p->process(&nullData, &pr) == CLAP_PROCESS_ERROR);
    CHECK(p->process(p.get(), nullptr) == CLAP_PROCESS_ERROR);

    // Missing/invalid output buffers.
    pr.frames_count = 64;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_ERROR);
    pr.audio_outputs_count = 1;
    pr.audio_outputs = nullptr;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_ERROR);

    outBuf.channel_count = 1;
    outBuf.data32 = goodPtrs;
    pr.audio_outputs = &outBuf;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_ERROR);

    outBuf.channel_count = 2;
    outBuf.data32 = nullptr;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_ERROR);

    outBuf.data32 = nullLPtrs;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_ERROR);
    outBuf.data32 = nullRPtrs;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_ERROR);

    // frames_count == 0 with null channel pointers and null event lists succeeds (SLEEP).
    float* bothNull[2] = {nullptr, nullptr};
    outBuf.data32 = bothNull;
    pr.frames_count = 0;
    pr.in_events = nullptr;
    pr.out_events = nullptr;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_SLEEP);

    // frames_count == 0 with NOTE_ON + NOTE_CHOKE emits NOTE_END with time == 0 (no underflow).
    EventList zeroEv;
    const auto zOn = makeNoteEvent(0, CLAP_EVENT_NOTE_ON, 7, 60, 0.8);
    const auto zChoke = makeNoteEvent(5, CLAP_EVENT_NOTE_CHOKE, 7, 60, 0.0);
    zeroEv.events = {nullptr, &zOn.header, &zChoke.header};
    OutputEvents zeroOut;
    pr.in_events = &zeroEv.iface;
    pr.out_events = &zeroOut.iface;
    CHECK(p->process(p.get(), &pr) == CLAP_PROCESS_SLEEP);
    REQUIRE(zeroOut.noteEnds.size() == 1);
    CHECK(zeroOut.noteEnds[0].header.time == 0);
    CHECK(zeroOut.noteEnds[0].note_id == 7);

    // Foreign event space, unknown core event type, param event redraw once, MIDI note-on/vel-0/off/CC123/CC120.
    clap_event_header_t foreignEv{sizeof(clap_event_header_t), 0, 99, CLAP_EVENT_NOTE_ON, 0};
    clap_event_header_t unknownEv{sizeof(clap_event_header_t), 0, CLAP_CORE_EVENT_SPACE_ID, 0x7fff, 0};
    const auto paramEv = makeParamEvent(4, sp16example::Cutoff, 3000.0);
    const auto midiOn = makeMidiEvent(8, 0x93, 64, 100);
    const auto midiOtherCc = makeMidiEvent(10, 0xb3, 64, 127);
    const auto midiProg = makeMidiEvent(12, 0xc3, 1, 0);
    const auto midiOffKey = makeMidiEvent(128, 0x93, 64, 0); // time > frames_count clamped
    EventList ev;
    ev.events = {&foreignEv,          &unknownEv,       &paramEv.header,   &midiOn.header,
                 &midiOtherCc.header, &midiProg.header, &midiOffKey.header};
    OutputEvents out;
    const int redrawsBefore = hs.redraws;
    CHECK(runProcess(p.get(), 64, l.data(), r.data(), &ev.iface, &out.iface) == CLAP_PROCESS_CONTINUE);
    CHECK(hs.redraws == redrawsBefore + 1);
    CHECK(allFinite(l));
    CHECK(allFinite(r));
    CHECK(maxAbs(l) > 0.0f);

    // Second block without param change must not request another redraw.
    CHECK(runProcess(p.get(), 64, l.data(), r.data(), nullptr, &out.iface) == CLAP_PROCESS_CONTINUE);
    CHECK(hs.redraws == redrawsBefore + 1);

    // MIDI All Notes Off (CC 123) releases notes; MIDI All Sound Off (CC 120) chokes immediately.
    const auto midiNoteOff = makeMidiEvent(0, 0x82, 60, 0);
    const auto midiOn2 = makeMidiEvent(0, 0x92, 60, 90);
    const auto midiAllNotesOff = makeMidiEvent(4, 0xb2, 123, 0);
    const auto midiAllSoundOff = makeMidiEvent(8, 0xb2, 120, 0);
    ev.events = {&midiOn2.header, &midiNoteOff.header, &midiAllNotesOff.header};
    CHECK(runProcess(p.get(), 64, l.data(), r.data(), &ev.iface, &out.iface) == CLAP_PROCESS_CONTINUE);
    ev.events = {&midiAllSoundOff.header};
    out.noteEnds.clear();
    out.reject = true;
    CHECK(runProcess(p.get(), 64, l.data(), r.data(), &ev.iface, nullptr) == CLAP_PROCESS_SLEEP);
    CHECK(runProcess(p.get(), 64, l.data(), r.data(), &ev.iface, &out.iface) == CLAP_PROCESS_SLEEP);

    // Out-of-range note/channel with try_push returning true emits NOTE_END at frames_count - 1.
    const auto oobOn = makeNoteEvent(0, CLAP_EVENT_NOTE_ON, 11, 140, 0.5, 99);
    const auto oobChoke = makeNoteEvent(10, CLAP_EVENT_NOTE_CHOKE, 11, 140, 0.0, 99);
    ev.events = {&oobOn.header, &oobChoke.header};
    out.reject = false;
    out.noteEnds.clear();
    CHECK(runProcess(p.get(), 64, l.data(), r.data(), &ev.iface, &out.iface) == CLAP_PROCESS_SLEEP);
    REQUIRE(out.noteEnds.size() == 1);
    CHECK(out.noteEnds[0].header.time == 63);
    CHECK(allFinite(l));
}

TEST_CASE("cov5a example synth: state save/load round-trip, chunked reads, corruption and errors",
          "[plugin][sdk][state][cov5a]")
{
    LoadedExample ex;
    HostState hs;
    PluginPtr p = ex.makePlugin(hs);
    const auto* params = static_cast<const clap_plugin_params_t*>(p->get_extension(p.get(), CLAP_EXT_PARAMS));
    const auto* state = static_cast<const clap_plugin_state_t*>(p->get_extension(p.get(), CLAP_EXT_STATE));
    REQUIRE(params != nullptr);
    REQUIRE(state != nullptr);

    EventList ev;
    const auto eWave = makeParamEvent(0, sp16example::Wave, 1.0);
    const auto eCut = makeParamEvent(0, sp16example::Cutoff, 1234.0);
    ev.events = {&eWave.header, &eCut.header};
    params->flush(p.get(), &ev.iface, nullptr);

    // Save failure on header and mid-payload.
    MemOStream failHead;
    failHead.failAfter = 4;
    CHECK_FALSE(state->save(p.get(), &failHead.iface));
    MemOStream failBody;
    failBody.failAfter = 12;
    CHECK_FALSE(state->save(p.get(), &failBody.iface));

    // Full save + chunked 1-byte reads restore cleanly.
    MemOStream saved;
    REQUIRE(state->save(p.get(), &saved.iface));
    REQUIRE(saved.data.size() == 8 + sizeof(double) * sp16example::kParamCount);

    HostState hs2;
    PluginPtr p2 = ex.makePlugin(hs2);
    const auto* params2 = static_cast<const clap_plugin_params_t*>(p2->get_extension(p2.get(), CLAP_EXT_PARAMS));
    const auto* state2 = static_cast<const clap_plugin_state_t*>(p2->get_extension(p2.get(), CLAP_EXT_STATE));
    MemIStream chunked(saved.data);
    chunked.maxChunk = 1;
    const int redrawsBefore = hs2.redraws;
    REQUIRE(state2->load(p2.get(), &chunked.iface));
    CHECK(hs2.redraws == redrawsBefore + 1);
    double v = 0.0;
    REQUIRE(params2->get_value(p2.get(), sp16example::Cutoff, &v));
    CHECK(v == 1234.0);

    // Corrupt magic, wrong version, truncated header, truncated payload, negative read error.
    auto badMagic = saved.data;
    badMagic[0] = 'X';
    MemIStream sMagic(badMagic);
    CHECK_FALSE(state2->load(p2.get(), &sMagic.iface));

    auto badVer = saved.data;
    badVer[6] = 2;
    MemIStream sVer(badVer);
    CHECK_FALSE(state2->load(p2.get(), &sVer.iface));

    std::vector<unsigned char> shortHead(saved.data.begin(), saved.data.begin() + 5);
    MemIStream sShort(shortHead);
    CHECK_FALSE(state2->load(p2.get(), &sShort.iface));

    std::vector<unsigned char> truncBody(saved.data.begin(), saved.data.begin() + 12);
    MemIStream sTrunc(truncBody);
    sTrunc.eofReturn = -1;
    CHECK_FALSE(state2->load(p2.get(), &sTrunc.iface));

    // Newer build with extra parameters: extras are read and ignored; non-finite values ignored by SynthCore::set.
    std::vector<unsigned char> newer = {'S', 'P', '1', '6', 'E', 'X', 1, sp16example::kParamCount + 2};
    for (std::uint32_t k = 0; k < sp16example::kParamCount + 2; ++k)
    {
        double val = (k == sp16example::Cutoff)   ? std::numeric_limits<double>::quiet_NaN()
                     : (k == sp16example::Detune) ? 15.0
                                                  : 0.0;
        const auto* bytes = reinterpret_cast<const unsigned char*>(&val);
        newer.insert(newer.end(), bytes, bytes + sizeof(val));
    }
    MemIStream sNewer(newer);
    REQUIRE(state2->load(p2.get(), &sNewer.iface));
    REQUIRE(params2->get_value(p2.get(), sp16example::Cutoff, &v));
    CHECK(v == 1234.0);
    REQUIRE(params2->get_value(p2.get(), sp16example::Detune, &v));
    CHECK(v == 15.0);
}

TEST_CASE("cov5a example synth: preset loading and preset discovery factory guards", "[plugin][sdk][presets][cov5a]")
{
    LoadedExample ex;
    HostState hs;
    PluginPtr p = ex.makePlugin(hs);
    const auto* presetLoad =
        static_cast<const clap_plugin_preset_load_t*>(p->get_extension(p.get(), CLAP_EXT_PRESET_LOAD));
    REQUIRE(presetLoad != nullptr);

    clap_plugin_t nullData{};
    CHECK_FALSE(presetLoad->from_location(nullptr, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "init"));
    CHECK_FALSE(presetLoad->from_location(&nullData, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "init"));
    CHECK_FALSE(presetLoad->from_location(p.get(), CLAP_PRESET_DISCOVERY_LOCATION_FILE, nullptr, "init"));
    CHECK_FALSE(presetLoad->from_location(p.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, nullptr));
    CHECK_FALSE(presetLoad->from_location(p.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "missing"));

    REQUIRE(presetLoad->from_location(p.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "lead"));
    CHECK(hs.presetsLoaded == 1);
    CHECK(hs.lastPresetKey == "lead");
    CHECK(hs.lastPresetKind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN);
    CHECK(hs.redraws == 1);

    // Host without preset-load extension, host with null loaded callback, host without get_extension.
    {
        HostState hsNoPreset;
        hsNoPreset.exposePresetLoad = false;
        PluginPtr p2 = ex.makePlugin(hsNoPreset, false);
        const auto* pl2 =
            static_cast<const clap_plugin_preset_load_t*>(p2->get_extension(p2.get(), CLAP_EXT_PRESET_LOAD));
        REQUIRE(pl2->from_location(p2.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "pad"));
        CHECK(hsNoPreset.presetsLoaded == 0);
    }
    {
        HostState hsNullCb;
        hsNullCb.presetLoadHasCallback = false;
        hsNullCb.screenHasCallback = false;
        PluginPtr p3 = ex.makePlugin(hsNullCb, false);
        const auto* pl3 =
            static_cast<const clap_plugin_preset_load_t*>(p3->get_extension(p3.get(), CLAP_EXT_PRESET_LOAD));
        REQUIRE(pl3->from_location(p3.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "init"));
    }

    // Preset discovery provider guards and metadata enumeration.
    struct IndexerState
    {
        bool allowDeclare = true;
        int declared = 0;
    } ixState;
    clap_preset_discovery_indexer_t ix{};
    ix.clap_version = CLAP_VERSION;
    ix.indexer_data = &ixState;
    ix.declare_location = [](const clap_preset_discovery_indexer_t* self,
                             const clap_preset_discovery_location_t* loc) -> bool
    {
        auto* st = static_cast<IndexerState*>(self->indexer_data);
        ++st->declared;
        CHECK(loc->kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN);
        CHECK((loc->flags & CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT) != 0);
        return st->allowDeclare;
    };

    CHECK(ex.presetFactory->create(ex.presetFactory, nullptr, ex.providerId.c_str()) == nullptr);
    CHECK(ex.presetFactory->create(ex.presetFactory, &ix, nullptr) == nullptr);
    CHECK(ex.presetFactory->create(ex.presetFactory, &ix, "org.wrong.presets") == nullptr);

    ProviderPtr prov(ex.presetFactory->create(ex.presetFactory, &ix, ex.providerId.c_str()));
    REQUIRE(prov != nullptr);
    CHECK_FALSE(prov->init(nullptr));
    clap_preset_discovery_provider_t nullProv{};
    CHECK_FALSE(prov->init(&nullProv));
    REQUIRE(prov->init(prov.get()));
    CHECK(ixState.declared == 1);
    ixState.allowDeclare = false;
    CHECK_FALSE(prov->init(prov.get()));
    CHECK(prov->get_extension(prov.get(), "any.ext") == nullptr);

    clap_preset_discovery_indexer_t nullDeclIx{};
    nullDeclIx.clap_version = CLAP_VERSION;
    nullDeclIx.declare_location = nullptr;
    ProviderPtr provNoDecl(ex.presetFactory->create(ex.presetFactory, &nullDeclIx, ex.providerId.c_str()));
    REQUIRE(provNoDecl != nullptr);
    CHECK_FALSE(provNoDecl->init(provNoDecl.get()));

    struct RxState
    {
        bool acceptBegin = true;
        std::vector<std::string> keys;
        std::vector<std::string> pluginIds;
        int flagsCount = 0;
    } rxState;
    clap_preset_discovery_metadata_receiver_t rx{};
    rx.receiver_data = &rxState;
    rx.begin_preset = [](const clap_preset_discovery_metadata_receiver_t* self, const char*, const char* key) -> bool
    {
        auto* st = static_cast<RxState*>(self->receiver_data);
        if (! st->acceptBegin)
            return false;
        st->keys.emplace_back(key);
        return true;
    };
    rx.add_plugin_id = [](const clap_preset_discovery_metadata_receiver_t* self, const clap_universal_plugin_id_t* uid)
    { static_cast<RxState*>(self->receiver_data)->pluginIds.emplace_back(uid->id); };
    rx.set_flags = [](const clap_preset_discovery_metadata_receiver_t* self, std::uint32_t)
    { ++static_cast<RxState*>(self->receiver_data)->flagsCount; };

    CHECK_FALSE(prov->get_metadata(prov.get(), CLAP_PRESET_DISCOVERY_LOCATION_FILE, nullptr, &rx));
    rxState.acceptBegin = false;
    CHECK_FALSE(prov->get_metadata(prov.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &rx));
    rxState.acceptBegin = true;
    REQUIRE(prov->get_metadata(prov.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &rx));
    CHECK(rxState.keys == std::vector<std::string>{"init", "pad", "lead"});
    CHECK(rxState.pluginIds.size() == 3);
    CHECK(rxState.flagsCount == 3);
}

TEST_CASE("cov5a example screen: null/zero/stride/colW guards, tiny heights and dirty overflow",
          "[plugin][sdk][screen][cov5a]")
{
    LoadedExample ex;
    HostState hs;
    PluginPtr p = ex.makePlugin(hs);
    const auto* scr = static_cast<const sixteen_plugin_screen_t*>(p->get_extension(p.get(), SIXTEEN_EXT_SCREEN));
    REQUIRE(scr != nullptr);
    CHECK(scr->struct_size == sizeof(sixteen_plugin_screen_t));
    CHECK(scr->version == SIXTEEN_SCREEN_VERSION);
    CHECK(scr->preferred_size == nullptr);

    std::vector<std::uint32_t> pixels(96 * 64, 0xdeadbeefu);
    std::array<sixteen_screen_rect_t, 8> dirty{};

    sixteen_screen_surface_t s{};
    s.struct_size = sizeof(s);
    s.version = SIXTEEN_SCREEN_VERSION;
    s.pixels = pixels.data();
    s.width = 80;
    s.height = 60;
    s.stride = 96;

    // Invalid surface/plugin guards.
    CHECK(scr->render(nullptr, &s, true, dirty.data(), 8) == 0);
    CHECK(scr->render(p.get(), nullptr, true, dirty.data(), 8) == 0);
    sixteen_screen_surface_t bad = s;
    bad.pixels = nullptr;
    CHECK(scr->render(p.get(), &bad, true, dirty.data(), 8) == 0);
    bad = s;
    bad.width = 0;
    CHECK(scr->render(p.get(), &bad, true, dirty.data(), 8) == 0);
    bad = s;
    bad.height = 0;
    CHECK(scr->render(p.get(), &bad, true, dirty.data(), 8) == 0);
    bad = s;
    bad.stride = 0;
    CHECK(scr->render(p.get(), &bad, true, dirty.data(), 8) == 0);
    bad = s;
    bad.stride = 79;
    CHECK(scr->render(p.get(), &bad, true, dirty.data(), 8) == 0);

    // Padded stride: padding pixels outside [0, width) must stay untouched.
    scr->on_open(p.get(), s.width, s.height);
    CHECK(scr->render(p.get(), &s, true, dirty.data(), 8) == 1);
    CHECK(dirty[0].x == 0);
    CHECK(dirty[0].y == 0);
    CHECK(dirty[0].width == s.width);
    CHECK(dirty[0].height == s.height);
    CHECK(pixels[0] == 0xff101418u);
    CHECK(pixels[80] == 0xdeadbeefu);

    // Full render with nullptr dirty or maxDirty == 0 returns 0 cleanly.
    CHECK(scr->render(p.get(), &s, true, nullptr, 8) == 0);
    CHECK(scr->render(p.get(), &s, true, dirty.data(), 0) == 0);

    // Incremental render with no changes returns 0.
    CHECK(scr->render(p.get(), &s, false, dirty.data(), 8) == 0);

    // After on_open (drawn reset to -1), incremental render touches all 8 bars:
    // test exact fit (8), overflow collapse (maxDirty=2), nullptr dirty, and maxDirty=0.
    scr->on_open(p.get(), s.width, s.height);
    CHECK(scr->render(p.get(), &s, false, dirty.data(), 8) == 8);
    scr->on_open(p.get(), s.width, s.height);
    CHECK(scr->render(p.get(), &s, false, dirty.data(), 2) == 1);
    CHECK(dirty[0].width == s.width);
    scr->on_open(p.get(), s.width, s.height);
    CHECK(scr->render(p.get(), &s, false, nullptr, 8) == 0);
    scr->on_open(p.get(), s.width, s.height);
    CHECK(scr->render(p.get(), &s, false, dirty.data(), 0) == 0);

    // Tiny widths and heights (1, 20, 39, 40) must not invert top/bottom or crash.
    for (const std::uint16_t h : {std::uint16_t{1}, std::uint16_t{20}, std::uint16_t{39}, std::uint16_t{40}})
    {
        sixteen_screen_surface_t tiny = s;
        tiny.width = 7;
        tiny.height = h;
        tiny.stride = 7;
        scr->on_open(p.get(), tiny.width, tiny.height);
        CHECK(scr->render(p.get(), &tiny, true, dirty.data(), 8) == 1);
    }

    // Touch guards: null plugin, non-DOWN phases, colW <= 0 (width 0 and 7), valid width clamps x.
    CHECK_FALSE(scr->touch(nullptr, SIXTEEN_TOUCH_DOWN, 10, 10));
    CHECK_FALSE(scr->touch(p.get(), SIXTEEN_TOUCH_MOVE, 10, 10));
    CHECK_FALSE(scr->touch(p.get(), SIXTEEN_TOUCH_UP, 10, 10));
    scr->on_open(p.get(), 0, 60);
    CHECK_FALSE(scr->touch(p.get(), SIXTEEN_TOUCH_DOWN, 5, 5));
    scr->on_open(p.get(), 7, 60);
    CHECK_FALSE(scr->touch(p.get(), SIXTEEN_TOUCH_DOWN, 3, 5));
    scr->on_open(p.get(), 80, 60);
    CHECK(scr->touch(p.get(), SIXTEEN_TOUCH_DOWN, -50, 5));
    CHECK(scr->touch(p.get(), SIXTEEN_TOUCH_DOWN, 500, 5));
    CHECK(scr->touch(p.get(), SIXTEEN_TOUCH_DOWN, 35, 5));
    CHECK(scr->selector_turn(p.get(), 100));
    CHECK(scr->selector_turn(p.get(), -100));
    CHECK_FALSE(scr->selector_push(p.get()));
    scr->on_close(p.get());
}

TEST_CASE("cov5a SynthCore: waveforms, boundaries, deterministic voice stealing and wildcards", "[plugin][sdk][cov5a]")
{
    sp16example::SynthCore core;
    core.reset(44100.0);
    CHECK(core.value(sp16example::kParamCount) == 0.0);
    CHECK_FALSE(core.active());

    core.set(sp16example::kParamCount, 1.0);
    core.set(sp16example::Cutoff, std::numeric_limits<double>::quiet_NaN());
    core.set(sp16example::Cutoff, std::numeric_limits<double>::infinity());
    core.set(sp16example::Cutoff, -std::numeric_limits<double>::infinity());
    CHECK(core.value(sp16example::Cutoff) == 4000.0);

    // Each waveform renders distinct, finite non-zero samples and accumulates into output buffers.
    std::array<std::vector<float>, 3> waves;
    for (int w = 0; w < 3; ++w)
    {
        sp16example::SynthCore c;
        c.reset(44100.0);
        c.set(sp16example::Wave, static_cast<double>(w));
        c.set(sp16example::Attack, 0.0);
        c.set(sp16example::Release, 1.0);
        c.noteOn(1, 69, 1.0f);
        std::vector<float> bl(128, 0.1f);
        std::vector<float> br(128, -0.1f);
        c.render(bl.data(), br.data(), 0, 128);
        REQUIRE(allFinite(bl));
        REQUIRE(allFinite(br));
        CHECK(maxAbs(bl) > 0.1f);
        waves[static_cast<std::size_t>(w)] = bl;

        c.noteOff(1, 69);
        c.noteOff(1, 69); // already releasing: ignored
        c.render(bl.data(), br.data(), 0, 128);
        int ended = 0;
        c.takeEnded(
            [&](std::int32_t id, int key)
            {
                CHECK(id == 1);
                CHECK(key == 69);
                ++ended;
            });
        CHECK(ended == 1);
        CHECK_FALSE(c.active());
    }
    CHECK(waves[0] != waves[1]);
    CHECK(waves[1] != waves[2]);
    CHECK(waves[0] != waves[2]);

    // Deterministic oldest-voice stealing: notes 1..8 fill all voices; note 9 steals oldest (note 1).
    for (int k = 0; k < sp16example::SynthCore::kVoices; ++k)
        core.noteOn(k + 1, 60 + k, 0.7f);
    core.noteOn(9, 72, 0.7f);

    std::vector<int> endedIds;
    core.choke(1, 60); // already stolen: no-op
    core.takeEnded([&](std::int32_t id, int) { endedIds.push_back(id); });
    CHECK(endedIds.empty());

    // Wrong positive note_id does not release matching key; note_id < 0 matches by key; wildcard releases all.
    core.noteOff(999, 61);
    core.choke(9, 72);
    core.takeEnded([&](std::int32_t id, int) { endedIds.push_back(id); });
    REQUIRE(endedIds == std::vector<int>{9});

    core.choke(-1, 61);
    core.takeEnded([&](std::int32_t id, int) { endedIds.push_back(id); });
    REQUIRE(endedIds == std::vector<int>{9, 2});

    core.allOff();
    int remainingEnded = 0;
    core.takeEnded([&](std::int32_t, int) { ++remainingEnded; });
    CHECK(remainingEnded == 6);
    CHECK_FALSE(core.active());
}
