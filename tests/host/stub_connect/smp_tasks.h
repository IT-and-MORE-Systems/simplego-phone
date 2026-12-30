/* Host test stand-in: the one call smp_network.c makes. */
#pragma once
#include <stdbool.h>
bool smp_tasks_stopping(void);
