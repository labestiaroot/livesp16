// Minimal headless LV2 plugin fixture exercising ControlPort defaults, time:Position, Sidechain,
// LV2_State_Interface (makePath/mapPath), LV2_Worker_Interface off-thread scheduling, and MIDI FX transposition.
#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>
#include <lv2/worker/worker.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace
{
constexpr const char* kFxUri = "urn:host:test:lv2_fx";
constexpr const char* kMidiUri = "urn:host:test:lv2_midifx";

struct FxInst
{
    const LV2_URID_Map* map = nullptr;
    const LV2_Worker_Schedule* sched = nullptr;
    const LV2_State_Make_Path* makePath = nullptr;
    const LV2_State_Map_Path* mapPath = nullptr;
    const LV2_State_Free_Path* freePath = nullptr;

    LV2_URID uridMidi = 0;
    LV2_URID uridTimePos = 0;
    LV2_URID uridTimeBpm = 0;
    LV2_URID uridFloat = 0;
    LV2_URID uridStateVal = 0;

    float* gainCtrl = nullptr;
    float* workerTrig = nullptr;
    const float* inL = nullptr;
    const float* inR = nullptr;
    float* outL = nullptr;
    float* outR = nullptr;
    const float* scL = nullptr;
    const LV2_Atom_Sequence* atomIn = nullptr;

    float lastBpm = 0.0f;
    bool workerResponded = false;
    float storedGain = 0.5f;
};

struct MidiInst
{
    const LV2_URID_Map* map = nullptr;
    LV2_URID uridMidi = 0;
    LV2_URID uridSeq = 0;
    LV2_URID uridFrame = 0;
    float* transposeCtrl = nullptr;
    const LV2_Atom_Sequence* atomIn = nullptr;
    LV2_Atom_Sequence* atomOut = nullptr;
};

LV2_Handle fxInstantiate(const LV2_Descriptor*, double, const char*, const LV2_Feature* const* features)
{
    auto* self = new FxInst{};
    for (int i = 0; features != nullptr && features[i] != nullptr; ++i)
    {
        if (std::strcmp(features[i]->URI, LV2_URID__map) == 0)
            self->map = static_cast<const LV2_URID_Map*>(features[i]->data);
        else if (std::strcmp(features[i]->URI, LV2_WORKER__schedule) == 0)
            self->sched = static_cast<const LV2_Worker_Schedule*>(features[i]->data);
        else if (std::strcmp(features[i]->URI, LV2_STATE__makePath) == 0)
            self->makePath = static_cast<const LV2_State_Make_Path*>(features[i]->data);
        else if (std::strcmp(features[i]->URI, LV2_STATE__mapPath) == 0)
            self->mapPath = static_cast<const LV2_State_Map_Path*>(features[i]->data);
        else if (std::strcmp(features[i]->URI, LV2_STATE__freePath) == 0)
            self->freePath = static_cast<const LV2_State_Free_Path*>(features[i]->data);
    }
    if (self->map != nullptr)
    {
        self->uridMidi = self->map->map(self->map->handle, LV2_MIDI__MidiEvent);
        self->uridTimePos = self->map->map(self->map->handle, LV2_TIME__Position);
        self->uridTimeBpm = self->map->map(self->map->handle, LV2_TIME__beatsPerMinute);
        self->uridFloat = self->map->map(self->map->handle, LV2_ATOM__Float);
        self->uridStateVal = self->map->map(self->map->handle, "urn:host:test:gain");
    }
    return self;
}

void fxConnectPort(LV2_Handle instance, uint32_t port, void* data)
{
    auto* self = static_cast<FxInst*>(instance);
    switch (port)
    {
    case 0:
        self->gainCtrl = static_cast<float*>(data);
        break;
    case 1:
        self->workerTrig = static_cast<float*>(data);
        break;
    case 2:
        self->inL = static_cast<const float*>(data);
        break;
    case 3:
        self->inR = static_cast<const float*>(data);
        break;
    case 4:
        self->outL = static_cast<float*>(data);
        break;
    case 5:
        self->outR = static_cast<float*>(data);
        break;
    case 6:
        self->scL = static_cast<const float*>(data);
        break;
    case 7:
        self->atomIn = static_cast<const LV2_Atom_Sequence*>(data);
        break;
    default:
        break;
    }
}

void fxRun(LV2_Handle instance, uint32_t n)
{
    auto* self = static_cast<FxInst*>(instance);
    if (self->atomIn != nullptr)
    {
        for (const LV2_Atom_Event* ev = lv2_atom_sequence_begin(&self->atomIn->body);
             ! lv2_atom_sequence_is_end(&self->atomIn->body, self->atomIn->atom.size, ev);
             ev = lv2_atom_sequence_next(ev))
        {
            if (ev->body.type == self->uridTimePos)
            {
                const auto* obj = reinterpret_cast<const LV2_Atom_Object*>(&ev->body);
                for (const LV2_Atom_Property_Body* prop = lv2_atom_object_begin(&obj->body);
                     ! lv2_atom_object_is_end(&obj->body, obj->atom.size, prop); prop = lv2_atom_object_next(prop))
                {
                    if (prop->key == self->uridTimeBpm && prop->value.type == self->uridFloat)
                        self->lastBpm = reinterpret_cast<const LV2_Atom_Float*>(&prop->value)->body;
                }
            }
        }
    }
    if (self->sched != nullptr && self->workerTrig != nullptr && *self->workerTrig > 0.5f)
    {
        const uint32_t token = 0xCAFEBABEu;
        self->sched->schedule_work(self->sched->handle, sizeof(token), &token);
        *self->workerTrig = 0.0f;
    }
    const float g = self->gainCtrl != nullptr ? *self->gainCtrl : 1.0f;
    const float scBoost = self->scL != nullptr ? self->scL[0] : 0.0f;
    for (uint32_t i = 0; i < n; ++i)
    {
        const float l = self->inL != nullptr ? self->inL[i] : 0.0f;
        const float r = self->inR != nullptr ? self->inR[i] : 0.0f;
        if (self->outL != nullptr)
            self->outL[i] = l * g + scBoost * 0.5f;
        if (self->outR != nullptr)
            self->outR[i] = r * g + scBoost * 0.5f;
    }
}

void fxCleanup(LV2_Handle instance)
{
    delete static_cast<FxInst*>(instance);
}

LV2_State_Status fxSave(LV2_Handle instance, LV2_State_Store_Function store, LV2_State_Handle handle, uint32_t,
                        const LV2_Feature* const*)
{
    auto* self = static_cast<FxInst*>(instance);
    if (self->makePath != nullptr && self->mapPath != nullptr && self->freePath != nullptr)
    {
        char* p = self->makePath->path(self->makePath->handle, "fixture.dat");
        if (p != nullptr)
        {
            char* abs = self->mapPath->abstract_path(self->mapPath->handle, p);
            if (abs != nullptr)
                self->freePath->free_path(self->freePath->handle, abs);
            self->freePath->free_path(self->freePath->handle, p);
        }
    }
    const float val = self->gainCtrl != nullptr ? *self->gainCtrl : self->storedGain;
    return store(handle, self->uridStateVal, &val, sizeof(val), self->uridFloat,
                 LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE);
}

LV2_State_Status fxRestore(LV2_Handle instance, LV2_State_Retrieve_Function retrieve, LV2_State_Handle handle, uint32_t,
                           const LV2_Feature* const*)
{
    auto* self = static_cast<FxInst*>(instance);
    size_t sz = 0;
    uint32_t type = 0, flags = 0;
    const void* ptr = retrieve(handle, self->uridStateVal, &sz, &type, &flags);
    if (ptr != nullptr && sz == sizeof(float))
    {
        std::memcpy(&self->storedGain, ptr, sizeof(float));
        if (self->gainCtrl != nullptr)
            *self->gainCtrl = self->storedGain;
    }
    return LV2_STATE_SUCCESS;
}

LV2_Worker_Status fxWork(LV2_Handle, LV2_Worker_Respond_Function respond, LV2_Worker_Respond_Handle handle,
                         uint32_t size, const void* data)
{
    return respond(handle, size, data);
}

LV2_Worker_Status fxWorkResp(LV2_Handle instance, uint32_t, const void*)
{
    static_cast<FxInst*>(instance)->workerResponded = true;
    return LV2_WORKER_SUCCESS;
}

const LV2_State_Interface fxState{fxSave, fxRestore};
const LV2_Worker_Interface fxWorker{fxWork, fxWorkResp, nullptr};

const void* fxExtensionData(const char* uri)
{
    if (std::strcmp(uri, LV2_STATE__interface) == 0)
        return &fxState;
    if (std::strcmp(uri, LV2_WORKER__interface) == 0)
        return &fxWorker;
    return nullptr;
}

LV2_Handle midiInstantiate(const LV2_Descriptor*, double, const char*, const LV2_Feature* const* features)
{
    auto* self = new MidiInst{};
    for (int i = 0; features != nullptr && features[i] != nullptr; ++i)
        if (std::strcmp(features[i]->URI, LV2_URID__map) == 0)
            self->map = static_cast<const LV2_URID_Map*>(features[i]->data);
    if (self->map != nullptr)
    {
        self->uridMidi = self->map->map(self->map->handle, LV2_MIDI__MidiEvent);
        self->uridSeq = self->map->map(self->map->handle, LV2_ATOM__Sequence);
        self->uridFrame = self->map->map(self->map->handle, LV2_ATOM__frameTime);
    }
    return self;
}

void midiConnectPort(LV2_Handle instance, uint32_t port, void* data)
{
    auto* self = static_cast<MidiInst*>(instance);
    switch (port)
    {
    case 0:
        self->transposeCtrl = static_cast<float*>(data);
        break;
    case 1:
        self->atomIn = static_cast<const LV2_Atom_Sequence*>(data);
        break;
    case 2:
        self->atomOut = static_cast<LV2_Atom_Sequence*>(data);
        break;
    default:
        break;
    }
}

void midiRun(LV2_Handle instance, uint32_t)
{
    auto* self = static_cast<MidiInst*>(instance);
    if (self->atomIn == nullptr || self->atomOut == nullptr)
        return;
    const uint32_t cap = self->atomOut->atom.size + static_cast<uint32_t>(sizeof(LV2_Atom));
    self->atomOut->atom.type = self->uridSeq;
    self->atomOut->body.unit = self->uridFrame;
    self->atomOut->body.pad = 0;
    lv2_atom_sequence_clear(self->atomOut);
    const int shift = self->transposeCtrl != nullptr ? static_cast<int>(*self->transposeCtrl) : 7;

    for (const LV2_Atom_Event* ev = lv2_atom_sequence_begin(&self->atomIn->body);
         ! lv2_atom_sequence_is_end(&self->atomIn->body, self->atomIn->atom.size, ev); ev = lv2_atom_sequence_next(ev))
    {
        if (ev->body.type != self->uridMidi || ev->body.size < 3)
            continue;
        struct alignas(8) OutEv
        {
            LV2_Atom_Event ev;
            uint8_t msg[3];
            uint8_t pad[5];
        } out{};
        out.ev.time.frames = ev->time.frames;
        out.ev.body.type = self->uridMidi;
        out.ev.body.size = 3;
        const auto* m = reinterpret_cast<const uint8_t*>(ev + 1);
        out.msg[0] = m[0];
        out.msg[1] = static_cast<uint8_t>((static_cast<int>(m[1]) + shift) & 0x7Fu);
        out.msg[2] = m[2];
        lv2_atom_sequence_append_event(self->atomOut, cap, &out.ev);
    }
}

void midiCleanup(LV2_Handle instance)
{
    delete static_cast<MidiInst*>(instance);
}

const LV2_Descriptor kDescriptors[] = {
    {.URI = kFxUri,
     .instantiate = fxInstantiate,
     .connect_port = fxConnectPort,
     .activate = nullptr,
     .run = fxRun,
     .deactivate = nullptr,
     .cleanup = fxCleanup,
     .extension_data = fxExtensionData},
    {.URI = kMidiUri,
     .instantiate = midiInstantiate,
     .connect_port = midiConnectPort,
     .activate = nullptr,
     .run = midiRun,
     .deactivate = nullptr,
     .cleanup = midiCleanup,
     .extension_data = nullptr},
};
} // namespace

extern "C" LV2_SYMBOL_EXPORT const LV2_Descriptor* lv2_descriptor(uint32_t index)
{
    return index < 2 ? &kDescriptors[index] : nullptr;
}
