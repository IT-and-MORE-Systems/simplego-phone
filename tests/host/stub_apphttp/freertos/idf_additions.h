#pragma once
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned prio,
                                           TaskHandle_t *out, int core, unsigned caps);
void vTaskDeleteWithCaps(TaskHandle_t t);
