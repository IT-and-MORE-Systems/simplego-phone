#pragma once
typedef struct task *TaskHandle_t;
void vTaskDelay(TickType_t ms);
void vTaskSuspend(TaskHandle_t t);
