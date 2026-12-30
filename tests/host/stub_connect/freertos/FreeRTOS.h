#pragma once
/* one task whose priority the test watches: test_connect.c */
#include <stdint.h>
typedef uint32_t TickType_t;
typedef uint32_t UBaseType_t;
typedef int BaseType_t;
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdFALSE 0
#define configMAX_PRIORITIES 25
#define configUSE_TRACE_FACILITY 1
