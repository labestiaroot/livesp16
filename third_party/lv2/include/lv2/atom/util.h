/*
 * Clean-room LV2 Atom sequence helpers (ISC License).
 */
#ifndef LV2_ATOM_UTIL_H_INCLUDED
#define LV2_ATOM_UTIL_H_INCLUDED

#include "lv2/atom/atom.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t lv2_atom_pad_size(uint32_t size)
{
    return (size + 7u) & ~7u;
}

static inline void lv2_atom_sequence_clear(LV2_Atom_Sequence* seq)
{
    seq->atom.size = (uint32_t)sizeof(LV2_Atom_Sequence_Body);
}

static inline LV2_Atom_Event* lv2_atom_sequence_begin(const LV2_Atom_Sequence_Body* body)
{
    return (LV2_Atom_Event*)(body + 1);
}

static inline bool lv2_atom_sequence_is_end(const LV2_Atom_Sequence_Body* body,
                                            uint32_t                      size,
                                            const LV2_Atom_Event*         iter)
{
    return (const uint8_t*)iter >= ((const uint8_t*)body + size);
}

static inline LV2_Atom_Event* lv2_atom_sequence_next(const LV2_Atom_Event* iter)
{
    const uint32_t step = (uint32_t)sizeof(LV2_Atom_Event) + lv2_atom_pad_size(iter->body.size);
    return (LV2_Atom_Event*)((const uint8_t*)iter + step);
}

static inline LV2_Atom_Event* lv2_atom_sequence_append_event(LV2_Atom_Sequence*    seq,
                                                             uint32_t              capacity,
                                                             const LV2_Atom_Event* event)
{
    const uint32_t total = (uint32_t)sizeof(LV2_Atom_Event) + lv2_atom_pad_size(event->body.size);
    if (sizeof(LV2_Atom) + seq->atom.size + total > capacity) {
        return NULL;
    }
    LV2_Atom_Event* dst = (LV2_Atom_Event*)((uint8_t*)&seq->body + seq->atom.size);
    memcpy(dst, event, sizeof(LV2_Atom_Event) + event->body.size);
    seq->atom.size += total;
    return dst;
}

static inline LV2_Atom_Property_Body* lv2_atom_object_begin(const LV2_Atom_Object_Body* body)
{
    return (LV2_Atom_Property_Body*)(body + 1);
}

static inline bool lv2_atom_object_is_end(const LV2_Atom_Object_Body* body,
                                          uint32_t                    size,
                                          const LV2_Atom_Property_Body* iter)
{
    return (const uint8_t*)iter >= ((const uint8_t*)body + size);
}

static inline LV2_Atom_Property_Body* lv2_atom_object_next(const LV2_Atom_Property_Body* iter)
{
    const uint32_t step = (uint32_t)sizeof(LV2_Atom_Property_Body) + lv2_atom_pad_size(iter->value.size);
    return (LV2_Atom_Property_Body*)((const uint8_t*)iter + step);
}

#ifdef __cplusplus
}
#endif

#endif /* LV2_ATOM_UTIL_H_INCLUDED */
