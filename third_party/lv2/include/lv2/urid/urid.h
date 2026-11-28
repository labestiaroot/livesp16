/*
 * Clean-room LV2 URID C ABI header (ISC License).
 */
#ifndef LV2_URID_H_INCLUDED
#define LV2_URID_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LV2_URID_URI    "http://lv2plug.in/ns/ext/urid"
#define LV2_URID_PREFIX LV2_URID_URI "#"

#define LV2_URID__map   LV2_URID_PREFIX "map"
#define LV2_URID__unmap LV2_URID_PREFIX "unmap"

typedef uint32_t LV2_URID;
typedef void*    LV2_URID_Map_Handle;
typedef void*    LV2_URID_Unmap_Handle;

typedef struct LV2_URID_Map {
    LV2_URID_Map_Handle handle;
    LV2_URID (*map)(LV2_URID_Map_Handle handle, const char* uri);
} LV2_URID_Map;

typedef struct LV2_URID_Unmap {
    LV2_URID_Unmap_Handle handle;
    const char* (*unmap)(LV2_URID_Unmap_Handle handle, LV2_URID urid);
} LV2_URID_Unmap;

#ifdef __cplusplus
}
#endif

#endif /* LV2_URID_H_INCLUDED */
