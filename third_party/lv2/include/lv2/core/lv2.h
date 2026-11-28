/*
 * Clean-room LV2 Core C ABI header (ISC License).
 */
#ifndef LV2_H_INCLUDED
#define LV2_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LV2_CORE_URI "http://lv2plug.in/ns/lv2core"
#define LV2_CORE_PREFIX LV2_CORE_URI "#"

#define LV2_CORE__Plugin        LV2_CORE_PREFIX "Plugin"
#define LV2_CORE__InstrumentPlugin LV2_CORE_PREFIX "InstrumentPlugin"
#define LV2_CORE__AudioPort     LV2_CORE_PREFIX "AudioPort"
#define LV2_CORE__ControlPort   LV2_CORE_PREFIX "ControlPort"
#define LV2_CORE__InputPort     LV2_CORE_PREFIX "InputPort"
#define LV2_CORE__OutputPort    LV2_CORE_PREFIX "OutputPort"
#define LV2_CORE__CVPort        LV2_CORE_PREFIX "CVPort"
#define LV2_CORE__inPlaceBroken LV2_CORE_PREFIX "inPlaceBroken"
#define LV2_CORE__hardRTCapable LV2_CORE_PREFIX "hardRTCapable"
#define LV2_CORE__isLive        LV2_CORE_PREFIX "isLive"
#define LV2_CORE__portProperty  LV2_CORE_PREFIX "portProperty"
#define LV2_CORE__reportsLatency LV2_CORE_PREFIX "reportsLatency"
#define LV2_CORE__toggled       LV2_CORE_PREFIX "toggled"
#define LV2_CORE__integer       LV2_CORE_PREFIX "integer"
#define LV2_CORE__enumeration   LV2_CORE_PREFIX "enumeration"
#define LV2_CORE__sampleRate    LV2_CORE_PREFIX "sampleRate"
#define LV2_CORE__freeWheeling  LV2_CORE_PREFIX "freeWheeling"
#define LV2_CORE__enabled       LV2_CORE_PREFIX "enabled"
#define LV2_CORE__control       LV2_CORE_PREFIX "control"

#ifdef _WIN32
#  define LV2_SYMBOL_EXPORT __declspec(dllexport)
#else
#  define LV2_SYMBOL_EXPORT __attribute__((visibility("default")))
#endif

typedef void* LV2_Handle;

typedef struct LV2_Feature {
    const char* URI;
    void*       data;
} LV2_Feature;

typedef struct LV2_Descriptor {
    const char* URI;

    LV2_Handle (*instantiate)(const struct LV2_Descriptor* descriptor,
                              double                       sample_rate,
                              const char*                  bundle_path,
                              const LV2_Feature* const*    features);

    void (*connect_port)(LV2_Handle instance,
                         uint32_t   port,
                         void*      data_location);

    void (*activate)(LV2_Handle instance);

    void (*run)(LV2_Handle instance, uint32_t sample_count);

    void (*deactivate)(LV2_Handle instance);

    void (*cleanup)(LV2_Handle instance);

    const void* (*extension_data)(const char* uri);
} LV2_Descriptor;

LV2_SYMBOL_EXPORT
const LV2_Descriptor* lv2_descriptor(uint32_t index);

typedef const LV2_Descriptor* (*LV2_Descriptor_Function)(uint32_t index);

#ifdef __cplusplus
}
#endif

#endif /* LV2_H_INCLUDED */
