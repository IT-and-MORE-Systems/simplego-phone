#pragma once
/*
 * Apps 19: FreeRTOS's semaphores and tasks on threads, for a host test of code
 * that has a task of its own. Included once, by the test's main file.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, ms % 1000 * 1000000L };
    nanosleep(&t, NULL);
}
struct sem { pthread_mutex_t m; pthread_cond_t c; bool up; };
SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    SemaphoreHandle_t s = calloc(1, sizeof(*s));
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    return s;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    int64_t ns = t.tv_nsec + (int64_t)(ms % 1000) * 1000000;
    t.tv_sec += (time_t)(ms / 1000 + (unsigned)(ns / 1000000000));
    t.tv_nsec = (long)(ns % 1000000000);
    pthread_mutex_lock(&s->m);
    int rc = 0;
    while (!s->up && rc == 0) rc = ms == portMAX_DELAY ? pthread_cond_wait(&s->c, &s->m) : pthread_cond_timedwait(&s->c, &s->m, &t);
    bool got = s->up;
    s->up = false;
    pthread_mutex_unlock(&s->m);
    return got;
}
void xSemaphoreGive(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->m);
    s->up = true;
    pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
}
void vSemaphoreDelete(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->m);
    pthread_mutex_unlock(&s->m);
    free(s);
}
struct task { pthread_t t; void (*fn)(void *); void *arg; };
static void *task_run(void *a) { struct task *t = a; t->fn(t->arg); return NULL; }
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned prio,
                                           TaskHandle_t *out, int core, unsigned caps)
{
    (void)name, (void)stack, (void)prio, (void)core, (void)caps;
    struct task *t = calloc(1, sizeof(*t));
    t->fn = fn, t->arg = arg;
    *out = t;
    return pthread_create(&t->t, NULL, task_run, t) == 0;
}
void vTaskDeleteWithCaps(TaskHandle_t t) { pthread_join(t->t, NULL); free(t); }
void vTaskSuspend(TaskHandle_t t) { (void)t; pthread_exit(NULL); }
void vTaskDelay(TickType_t ms) { sleep_ms((int)ms); }
/* a mutex as a semaphore that is up */
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b)
{
    (void)b;
    SemaphoreHandle_t s = xSemaphoreCreateBinary();
    xSemaphoreGive(s);
    return s;
}
