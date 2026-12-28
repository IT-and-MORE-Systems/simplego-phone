#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
typedef struct { int x; } StaticSemaphore_t;
#define xSemaphoreCreateBinary() ((SemaphoreHandle_t)1)
#define vSemaphoreDelete(s) ((void)(s))
#define xSemaphoreCreateMutexStatic(b) ((SemaphoreHandle_t)(b))
#define xSemaphoreTake(m, t) ((void)(m), pdTRUE)
#define xSemaphoreGive(m) ((void)(m))
/* Phone 38b: the outbox's lock: what the other task does waits for its end
 * (cut_env.c) */
void env_take(void);
void env_give(void);
#define xSemaphoreCreateRecursiveMutexStatic(b) ((SemaphoreHandle_t)(b))
#define xSemaphoreTakeRecursive(m, t) ((void)(m), env_take(), pdTRUE)
#define xSemaphoreGiveRecursive(m) ((void)(m), env_give())
