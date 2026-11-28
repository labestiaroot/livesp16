/*
 * Clean-room LV2 Worker C ABI header (ISC License).
 */
#ifndef LV2_WORKER_H_INCLUDED
#define LV2_WORKER_H_INCLUDED

#include "lv2/core/lv2.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LV2_WORKER_URI    "http://lv2plug.in/ns/ext/worker"
#define LV2_WORKER_PREFIX LV2_WORKER_URI "#"

#define LV2_WORKER__interface LV2_WORKER_PREFIX "interface"
#define LV2_WORKER__schedule  LV2_WORKER_PREFIX "schedule"

typedef enum LV2_Worker_Status {
    LV2_WORKER_SUCCESS       = 0,
    LV2_WORKER_ERR_UNKNOWN   = 1,
    LV2_WORKER_ERR_NO_SPACE  = 2
} LV2_Worker_Status;

typedef void* LV2_Worker_Respond_Handle;
typedef void* LV2_Worker_Schedule_Handle;

typedef LV2_Worker_Status (*LV2_Worker_Respond_Function)(LV2_Worker_Respond_Handle handle,
                                                         uint32_t                  size,
                                                         const void*               data);

typedef struct LV2_Worker_Interface {
    LV2_Worker_Status (*work)(LV2_Handle                  instance,
                              LV2_Worker_Respond_Function respond,
                              LV2_Worker_Respond_Handle   handle,
                              uint32_t                    size,
                              const void*                 data);

    LV2_Worker_Status (*work_response)(LV2_Handle  instance,
                                       uint32_t    size,
                                       const void* body);

    LV2_Worker_Status (*end_run)(LV2_Handle instance);
} LV2_Worker_Interface;

typedef struct LV2_Worker_Schedule {
    LV2_Worker_Schedule_Handle handle;
    LV2_Worker_Status (*schedule_work)(LV2_Worker_Schedule_Handle handle,
                                       uint32_t                   size,
                                       const void*                data);
} LV2_Worker_Schedule;

#ifdef __cplusplus
}
#endif

#endif /* LV2_WORKER_H_INCLUDED */
