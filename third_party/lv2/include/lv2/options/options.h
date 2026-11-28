/*
 * Clean-room LV2 Options C ABI header (ISC License).
 */
#ifndef LV2_OPTIONS_H_INCLUDED
#define LV2_OPTIONS_H_INCLUDED

#include "lv2/core/lv2.h"
#include "lv2/urid/urid.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LV2_OPTIONS_URI    "http://lv2plug.in/ns/ext/options"
#define LV2_OPTIONS_PREFIX LV2_OPTIONS_URI "#"

#define LV2_OPTIONS__Option    LV2_OPTIONS_PREFIX "Option"
#define LV2_OPTIONS__interface LV2_OPTIONS_PREFIX "interface"
#define LV2_OPTIONS__options   LV2_OPTIONS_PREFIX "options"
#define LV2_OPTIONS__requiredOption  LV2_OPTIONS_PREFIX "requiredOption"
#define LV2_OPTIONS__supportedOption LV2_OPTIONS_PREFIX "supportedOption"

typedef enum LV2_Options_Context {
    LV2_OPTIONS_INSTANCE = 0,
    LV2_OPTIONS_PORT     = 1
} LV2_Options_Context;

typedef enum LV2_Options_Status {
    LV2_OPTIONS_SUCCESS         = 0,
    LV2_OPTIONS_ERR_UNKNOWN     = 1,
    LV2_OPTIONS_ERR_BAD_SUBJECT = 2,
    LV2_OPTIONS_ERR_BAD_KEY     = 4,
    LV2_OPTIONS_ERR_BAD_VALUE   = 8
} LV2_Options_Status;

typedef struct LV2_Options_Option {
    LV2_Options_Context context;
    uint32_t            subject;
    LV2_URID            key;
    uint32_t            size;
    LV2_URID            type;
    const void*         value;
} LV2_Options_Option;

typedef struct LV2_Options_Interface {
    uint32_t (*get)(LV2_Handle instance, LV2_Options_Option* options);
    uint32_t (*set)(LV2_Handle instance, const LV2_Options_Option* options);
} LV2_Options_Interface;

#ifdef __cplusplus
}
#endif

#endif /* LV2_OPTIONS_H_INCLUDED */
