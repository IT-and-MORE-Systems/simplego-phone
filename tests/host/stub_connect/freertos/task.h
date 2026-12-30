#pragma once
#include "freertos/FreeRTOS.h"
typedef void *TaskHandle_t;
typedef enum { eRunning } eTaskState;
typedef struct { UBaseType_t uxCurrentPriority, uxBasePriority; } TaskStatus_t;
TickType_t xTaskGetTickCount(void);
void vTaskDelay(TickType_t t);
UBaseType_t uxTaskPriorityGet(TaskHandle_t t);
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio);
void vTaskGetInfo(TaskHandle_t t, TaskStatus_t *st, BaseType_t mark, eTaskState state);
