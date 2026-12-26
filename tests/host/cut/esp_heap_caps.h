#pragma once
#include "cut_port.h"
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define heap_caps_malloc(n, c) ((void)(c), cut_malloc(n))
#define heap_caps_calloc(a, n, c) ((void)(c), cut_calloc(a, n))
#define heap_caps_free(p) cut_free(p)
