#pragma once
typedef void *SemaphoreHandle_t;
typedef struct { int x; } StaticSemaphore_t;
#define xSemaphoreCreateRecursiveMutexStatic(b) ((SemaphoreHandle_t)(b))
#define xSemaphoreTakeRecursive(m, t) ((void)(m))
#define xSemaphoreGiveRecursive(m) ((void)(m))
