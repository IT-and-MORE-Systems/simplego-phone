#pragma once
#include "FreeRTOS.h"
typedef void *TaskHandle_t;
/* one task: every stack is an internal one, so smp_storage.c starts none */
#define pdPASS 1
#define vTaskDelay(t) ((void)(t))
#define vTaskDelete(t) ((void)(t))
#define uxTaskPriorityGet(t) 1
#define xTaskCreate(f, n, s, a, p, h) ((void)(f), (void)(a), pdPASS)
/* the test runs its steps itself (typed_step) */
#define xTaskCreatePinnedToCore(f, n, s, a, p, h, c) ((void)(f), (void)(a), pdPASS)
