#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
typedef struct { int x; } StaticSemaphore_t;
#define xSemaphoreCreateMutexStatic(b) ((SemaphoreHandle_t)(b))
#define xSemaphoreTake(m, t) ((void)(m), pdTRUE)
#define xSemaphoreGive(m) ((void)(m))
