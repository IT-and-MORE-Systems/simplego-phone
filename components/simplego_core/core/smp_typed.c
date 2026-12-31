/**
 * SimpleGo - smp_typed.c
 * Phone 38b: from the keyboard into the key store (smp_typed.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_typed.h"

#include <string.h>

#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "simplego_core.h"
#include "sg_stamp.h"
#include "sg_transport_core.h"  /* sg_core_slot_generation */
#include "smp_chat.h"           /* smp_chat_json_escaped_len */
#include "smp_outbox.h"
#include "smp_own_msg.h"
#include "smp_tasks.h"

static const char *TAG = "TYPED";

#define TYPED_QUEUE 4
#define TYPED_STACK 6144        /* internal RAM: it writes the flash */
#define TYPED_PRIO  8           /* above all that computes on core 0: a KEM key (task pq_crypto) takes half a
                                 * second. This one mostly waits for the flash */
#define TYPED_END_MS 5000
#define HELD_AGAIN_US 5000000LL   /* a line the card did not take: again after this */

/* Phone 27: the text travels as a PSRAM copy of its own length (up to
 * SG_TEXT_MAX as sent); whoever takes an entry from a queue wipes and frees
 * it. text NULL: the task's end */
typedef struct {
    uint32_t ui_seq;
    uint32_t gen;               /* the contact that slot had when it was typed */
    int64_t written;            /* sg_stamp_now() */
    int64_t t_us;
    int16_t slot;
    outbox_extra_t extra;       /* Phone 23b: a reply's quote, the forwarded mark */
    char *text;
} typed_t;

static QueueHandle_t s_in;      /* typed, not stored */
static QueueHandle_t s_refused; /* the outbox did not take it: its line, by the App Task */
static SemaphoreHandle_t s_ended;
static bool s_task;             /* App Task only */
static volatile bool s_closed;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/* made by the first who asks: a text may be typed before the App Task runs */
static QueueHandle_t queue(QueueHandle_t *q)
{
    if (!*q) {
        QueueHandle_t n = xQueueCreate(TYPED_QUEUE, sizeof(typed_t));
        portENTER_CRITICAL(&s_lock);
        if (!*q) { *q = n; n = NULL; }
        portEXIT_CRITICAL(&s_lock);
        if (n) vQueueDelete(n);
    }
    return *q;
}

static void typed_wipe(typed_t *m)
{
    if (m->text) {
        sodium_memzero(m->text, strlen(m->text));
        heap_caps_free(m->text);
    }
    sodium_memzero(m, sizeof(*m));
}

size_t simplego_core_text_cost(const char *text)
{
    return text ? smp_chat_json_escaped_len(text) : 0;
}

int simplego_core_send_text(const char *text, uint32_t ui_seq)
{
    return simplego_core_send_msg(-1, text, ui_seq, NULL, false);
}

int simplego_core_send_msg(int slot, const char *text, uint32_t ui_seq, const char *quote_id, bool forwarded)
{
    if (!text || text[0] == '\0' || slot < -1 || slot >= SG_MAX_CONTACTS) return SG_SEND_E_ARG;
    if (quote_id && (strlen(quote_id) >= OUTBOX_QUOTE_MAX || (quote_id[0] && forwarded))) return SG_SEND_E_ARG;
    /* refused whole, before anything of it is copied (Phone 27) */
    if (simplego_core_text_cost(text) > SG_TEXT_MAX) return SG_SEND_E_TOO_LONG;
    QueueHandle_t q = s_closed ? NULL : queue(&s_in);
    if (!q) return SG_SEND_E_NO_MEMORY;
    /* the contact now: another chat may be open when the text is stored */
    if (slot < 0) slot = smp_get_active_contact();
    size_t len = strlen(text);
    typed_t m = { .ui_seq = ui_seq, .gen = sg_core_slot_generation(slot), .written = sg_stamp_now(),
                  .t_us = esp_timer_get_time(), .slot = (int16_t)slot };
    m.text = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!m.text) return SG_SEND_E_NO_MEMORY;
    memcpy(m.text, text, len + 1);
    if (quote_id) memcpy(m.extra.quote_id, quote_id, strlen(quote_id) + 1);
    m.extra.forwarded = forwarded;
    if (xQueueSend(q, &m, 0) != pdTRUE) {
        typed_wipe(&m);
        return SG_SEND_E_QUEUE_FULL;
    }
    sodium_memzero(&m, sizeof(m));      /* the queue owns the copy now */
    return SG_SEND_OK;
}

bool typed_step(TickType_t wait)
{
    typed_t m;
    QueueHandle_t q = queue(&s_in);
    if (!q || xQueueReceive(q, &m, wait) != pdTRUE || !m.text) return false;
    outbox_result_t r = outbox_put(m.slot, m.gen, m.ui_seq, m.text, &m.extra, m.written, smp_app_offline());
    if (r == OUTBOX_OK) {
        ESP_LOGI(TAG, "contact [%d]: a text stored %lld ms after it was typed", m.slot,
                 (long long)((esp_timer_get_time() - m.t_us) / 1000));
    } else if (r != OUTBOX_GONE && queue(&s_refused) && xQueueSend(s_refused, &m, 0) == pdTRUE) {
        sodium_memzero(&m, sizeof(m));  /* the App Task has it */
    }
    typed_wipe(&m);
    smp_app_wake();
    return true;
}

static void typed_task(void *arg)
{
    (void)arg;
    while (typed_step(portMAX_DELAY)) {}
    xSemaphoreGive(s_ended);
    vTaskDelete(NULL);
}

void typed_start(void)
{
    s_closed = false;
    if (s_task || !queue(&s_in)) return;
    if (!s_ended) s_ended = xSemaphoreCreateBinary();
    s_task = s_ended && xTaskCreatePinnedToCore(typed_task, "sg_typed", TYPED_STACK, NULL, TYPED_PRIO, NULL, 0) == pdPASS;
    if (!s_task) ESP_LOGE(TAG, "no task: typed texts are stored by the App Task");
}

/* A refused text whose failed line the card did not take stays here, and is
 * written again (Phone 39b): it is not lost until a lock wipes it */
static typed_t s_held;
static char s_held_id[OUTBOX_ID_MAX];
static bool s_has_held;
static int64_t s_again_us;

static void refused_lines(void)
{
    if (s_has_held) {
        if (esp_timer_get_time() < s_again_us) return;
        if (!own_msg_refused(s_held.slot, s_held.text, &s_held.extra, s_held.written, s_held_id)) {
            s_again_us = esp_timer_get_time() + HELD_AGAIN_US;
            return;
        }
        typed_wipe(&s_held);
        s_has_held = false;
    }
    typed_t m;
    while (s_refused && xQueueReceive(s_refused, &m, 0) == pdTRUE) {
        char id[OUTBOX_ID_MAX] = "";
        if (!own_msg_refused(m.slot, m.text, &m.extra, m.written, id)) {
            s_held = m;
            memcpy(s_held_id, id, sizeof(s_held_id));
            s_has_held = true;
            s_again_us = esp_timer_get_time() + HELD_AGAIN_US;
            sodium_memzero(&m, sizeof(m));
            return;
        }
        typed_wipe(&m);
    }
}

void typed_app(bool offline)
{
    if (!s_task) while (typed_step(0)) {}
    refused_lines();
    outbox_typed(offline);
}

void typed_stop(void)
{
    s_closed = true;
    if (s_task) {
        const typed_t end = { .text = NULL };
        if (xQueueSend(s_in, &end, pdMS_TO_TICKS(TYPED_END_MS)) != pdTRUE ||
            xSemaphoreTake(s_ended, pdMS_TO_TICKS(TYPED_END_MS)) != pdTRUE) {
            ESP_LOGE(TAG, "the storing task did not end");
            return;
        }
        s_task = false;
    }
    while (typed_step(0)) {}            /* one that came in beside the end */
    s_again_us = 0;                     /* one last try */
    refused_lines();
}

bool typed_free(void)
{
    if (s_task) typed_stop();           /* the App Task never ran */
    if (s_task) return false;
    typed_t m;
    while (s_in && xQueueReceive(s_in, &m, 0) == pdTRUE) typed_wipe(&m);
    while (s_refused && xQueueReceive(s_refused, &m, 0) == pdTRUE) typed_wipe(&m);
    if (s_has_held) typed_wipe(&s_held);
    s_has_held = false;
    if (s_in) vQueueDelete(s_in);
    if (s_refused) vQueueDelete(s_refused);
    if (s_ended) vSemaphoreDelete(s_ended);
    s_in = s_refused = NULL;
    s_ended = NULL;
    return true;
}
