/**
 * SimpleGo - p4_sdtest.c
 * Test builds only (Phone 38): real power cuts of the memory card, a card
 * that is "pulled", and an ESP32-C6 that does not answer.
 *
 *   sd cut US [N [OFF]]  US microseconds from now, or from the beginning of
 *                    the N-th write (card or flash; 0: from now) from now on:
 *                    the card loses its power, both cores stop, and OFF ms
 *                    later (80 without it, 3000 at most) the chip resets. The
 *                    next start says what was going on.
 *   sd pull US [N]   the same moment, but the device goes on without the card
 *   sd none          no card from now on, also over a restart
 *   sd on            the card has power again (after "sd pull", "sd none")
 *   sd bounce N      the same with N short breaks of contact, as by hand
 *   sd state         the card's state, the writes so far
 *   sd fail N        the next N writes to the card report an error (a card
 *                    that is worn out); 0: they work again
 *   sd stuck N [m]   the next N write commands (with "m": of several blocks)
 *                    leave the card waiting for their data, as a CRC error on
 *                    the way does (Phone 39b)
 *   c6 dead|alive    the C6 is held in reset from now on, also over a
 *                    restart, or let go (then restart)
 *
 * The board needs a switch in the card's supply (P4_PIN_SD_PWR). With the
 * supply off the six signals are driven low, or the card would live on from
 * their pull-ups. What a cut cannot show here: the flash chip keeps its power,
 * so a page being written is finished.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_sd.h"

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE

#include "p4_board.h"
#include "p4_board_cfg.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "driver/sdmmc_host.h"
#include "sd_protocol_defs.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "hal/cpu_utility_ll.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_sig_map.h"
#include "soc/gpio_struct.h"
#include "soc/io_mux_struct.h"
#include "soc/timer_group_struct.h"

static const char *TAG = "SDTEST";

#define C6_RESET_GPIO CONFIG_ESP_HOSTED_HOST_RESET_GPIO
#define NOTE_MAGIC 0x5D7E5701u
#define WDT_KEY 0x50D83AA1u             /* lets the watchdogs' registers be written */

typedef enum { DUR_NOTHING = 0, DUR_CARD, DUR_FLASH } during_t;
static const char *const DUR[] = { "no write", "a write to the card", "a write to the flash" };

/* over the reset */
static RTC_NOINIT_ATTR struct {
    uint32_t magic, n, during, c6_dead, off_ms;
} s_note;

static DRAM_ATTR volatile uint32_t s_writes;            /* begun since the start */
static DRAM_ATTR volatile during_t s_during[2];         /* by core */
static int s_fail;
static int s_stuck;
static bool s_stuck_multi;

#ifdef P4_PIN_SD_PWR
static DRAM_ATTR volatile bool s_reset;                 /* cut, not pull */
static DRAM_ATTR volatile uint32_t s_wait_n;            /* starts the timer when it gets to 0 */
static uint32_t s_wait_us;
static DRAM_ATTR volatile uint32_t s_off_ms = 80;       /* a cut: the card is without power this long */
static gptimer_handle_t s_timer;
static const DRAM_ATTR uint8_t PINS[6] = { P4_PIN_SD_CLK, P4_PIN_SD_CMD, P4_PIN_SD_D0, P4_PIN_SD_D1, P4_PIN_SD_D2, P4_PIN_SD_D3 };
static DRAM_ATTR uint32_t s_mux[6];
static DRAM_ATTR volatile bool s_off;

static void IRAM_ATTR power_off(void)
{
    for (int i = 0; i < 6; i++) {
        s_mux[i] = IO_MUX.gpio[PINS[i]].val;
        gpio_ll_set_level(&GPIO, PINS[i], 0);
        gpio_ll_output_enable(&GPIO, PINS[i]);
        gpio_ll_func_sel(&GPIO, PINS[i], PIN_FUNC_GPIO);
    }
    gpio_ll_set_level(&GPIO, P4_PIN_SD_PWR, 1);
    s_off = true;
}

static void power_on(void)
{
    gpio_hold_dis(P4_PIN_SD_PWR);
    if (!s_off) {                       /* "sd none" before the last restart */
        p4_sd_power_on();
        return;
    }
    gpio_ll_set_level(&GPIO, P4_PIN_SD_PWR, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    for (int i = 0; i < 6; i++) {
        gpio_ll_output_disable(&GPIO, PINS[i]);
        IO_MUX.gpio[PINS[i]].val = s_mux[i];
    }
    s_off = false;
}

static bool IRAM_ATTR on_alarm(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *ctx)
{
    (void)t; (void)e; (void)ctx;
    power_off();
    during_t d = s_during[0] ? s_during[0] : s_during[1];
    s_note.magic = NOTE_MAGIC;
    s_note.n = s_writes;
    s_note.during = d;
    if (!s_reset) return false;
    int other = esp_cpu_get_core_id() == 0 ? 1 : 0;
    cpu_utility_ll_stall_cpu(other);
    /* the watchdogs would end a longer break before its time */
    TIMERG0.wdtwprotect.wdt_wkey = WDT_KEY;
    TIMERG0.wdtconfig0.wdt_en = 0;
    TIMERG1.wdtwprotect.wdt_wkey = WDT_KEY;
    TIMERG1.wdtconfig0.wdt_en = 0;
    s_note.off_ms = 0;
    for (uint32_t i = s_off_ms; i; i--) {
        esp_rom_delay_us(1000);
        s_note.off_ms++;
    }
    /* the stall would outlive the reset */
    cpu_utility_ll_reset_cpu(other);
    cpu_utility_ll_unstall_cpu(other);
    esp_rom_software_reset_system();
    return false;
}

static bool ready(void)
{
    if (s_timer) return true;
    p4_sd_power_on();
    for (int i = 0; i < 6; i++) esp_rom_gpio_connect_out_signal(PINS[i], SIG_GPIO_OUT_IDX, false, false);
    const gptimer_config_t c = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000,
                                 .intr_priority = 3 };
    const gptimer_event_callbacks_t cb = { .on_alarm = on_alarm };
    if (gptimer_new_timer(&c, &s_timer) != ESP_OK || gptimer_register_event_callbacks(s_timer, &cb, NULL) != ESP_OK ||
        gptimer_enable(s_timer) != ESP_OK) {
        ESP_LOGE(TAG, "no timer");
        s_timer = NULL;
        return false;
    }
    return true;
}

static void go(uint32_t us)
{
    gptimer_stop(s_timer);
    gptimer_set_raw_count(s_timer, 0);
    const gptimer_alarm_config_t a = { .alarm_count = us < 20 ? 20 : us };
    gptimer_set_alarm_action(s_timer, &a);
    gptimer_start(s_timer);
}
#endif

static void begins(during_t d)
{
    s_writes++;
    s_during[esp_cpu_get_core_id()] = d;
#ifdef P4_PIN_SD_PWR
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    bool now = false;
    portENTER_CRITICAL(&mux);
    if (s_wait_n && --s_wait_n == 0) now = true;
    portEXIT_CRITICAL(&mux);
    if (now) go(s_wait_us);
#endif
}

bool p4_sdtest_write_begin(void)
{
    begins(DUR_CARD);
    if (s_fail <= 0) return true;
    s_fail--;
    return false;
}

bool p4_sdtest_stuck(int slot, sdmmc_command_t *cmd)
{
    if (s_stuck <= 0 || !cmd->data || (cmd->opcode != MMC_WRITE_BLOCK_MULTIPLE &&
                                       (s_stuck_multi || cmd->opcode != MMC_WRITE_BLOCK_SINGLE)))
        return false;
    s_stuck--;
    /* the command goes, its data never does */
    sdmmc_command_t c = { .opcode = cmd->opcode, .arg = cmd->arg, .flags = SCF_CMD_AC | SCF_RSP_R1, .timeout_ms = 1000 };
    esp_err_t err = sdmmc_host_do_transaction(slot, &c);
    ESP_LOGW(TAG, "a write left the card waiting (%s)", esp_err_to_name(err == ESP_OK ? c.error : err));
    cmd->error = ESP_ERR_INVALID_CRC;
    return true;
}

void p4_sdtest_write_end(void)
{
    s_during[0] = s_during[1] = DUR_NOTHING;
}

esp_err_t __real_esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t n);
esp_err_t __wrap_esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t n);
esp_err_t __wrap_esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t n)
{
    begins(DUR_FLASH);
    esp_err_t e = __real_esp_partition_write(p, off, src, n);
    p4_sdtest_write_end();
    return e;
}

static void c6_hold(bool dead)
{
    gpio_hold_dis(C6_RESET_GPIO);
    gpio_set_direction(C6_RESET_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(C6_RESET_GPIO, dead ? 0 : 1);    /* the C6's EN pin */
    if (dead) gpio_hold_en(C6_RESET_GPIO);          /* whatever esp_hosted writes to it */
}

void p4_sdtest_boot(void)
{
    if (s_note.magic == NOTE_MAGIC)
        ESP_LOGW(TAG, "the last cut: in write %lu of that run, during %s", (unsigned long)s_note.n,
                 DUR[s_note.during <= DUR_FLASH ? s_note.during : 0]);
    if (s_note.magic == NOTE_MAGIC)
        ESP_LOGW(TAG, "the card's power was off for %lu ms, the chip's reset was 0x%x", (unsigned long)s_note.off_ms,
                 (unsigned)esp_rom_get_reset_reason(0));
    s_note.magic = 0;
    s_note.off_ms = 0;
    if (s_note.c6_dead == NOTE_MAGIC) {
        c6_hold(true);
        ESP_LOGW(TAG, "the C6 is held in reset");
    } else {
        gpio_hold_dis(C6_RESET_GPIO);
        s_note.c6_dead = 0;
    }
}

bool p4_sdtest_line(const char *line)
{
    unsigned n = 0;
#ifdef P4_PIN_SD_PWR
    unsigned us = 0, off = 80;
#endif
    if (strcmp(line, "c6 dead") == 0 || strcmp(line, "c6 alive") == 0) {
        bool dead = line[3] == 'd';
        s_note.c6_dead = dead ? NOTE_MAGIC : 0;
        c6_hold(dead);
        ESP_LOGW(TAG, "the C6 is %s", dead ? "held in reset" : "let go");
        return true;
    }
    if (strncmp(line, "sd ", 3) != 0) return false;
    if (strcmp(line, "sd state") == 0) {
        static const char *const S[] = { "there", "none", "does not answer" };
        ESP_LOGI(TAG, "card: %s, %lu write(s)", S[p4_sd_state()], (unsigned long)s_writes);
    } else if (sscanf(line, "sd stuck %u", &n) == 1) {
        s_stuck = (int)n;
        s_stuck_multi = strstr(line, " m") != NULL;
        ESP_LOGW(TAG, "%u write(s) will leave the card waiting", n);
    } else if (sscanf(line, "sd fail %u", &n) == 1) {
        s_fail = (int)n;
        ESP_LOGW(TAG, "%u write(s) will fail", n);
#ifdef P4_PIN_SD_PWR
    } else if (strcmp(line, "sd none") == 0) {
        if (!ready()) return true;
        if (!s_off) power_off();
        gpio_hold_en(P4_PIN_SD_PWR);
        ESP_LOGW(TAG, "no card");
    } else if (strcmp(line, "sd on") == 0) {
        power_on();
        ESP_LOGW(TAG, "the card has power");
    } else if (sscanf(line, "sd bounce %u", &n) == 1) {
        if (!ready()) return true;
        for (unsigned i = 0; i < n && i < 50; i++) {
            power_on();
            vTaskDelay(pdMS_TO_TICKS(5 + esp_random() % 400));
            power_off();
            vTaskDelay(pdMS_TO_TICKS(5 + esp_random() % 60));
        }
        power_on();
        ESP_LOGW(TAG, "the card has power, after %u break(s)", n);
    } else if (sscanf(line, "sd cut %u %u %u", &us, &n, &off) >= 1 || sscanf(line, "sd pull %u %u", &us, &n) >= 1) {
        if (!ready()) return true;
        s_reset = line[3] == 'c';
        s_wait_us = us;
        s_off_ms = off > 3000 ? 3000 : off;
        ESP_LOGW(TAG, "%s in %u us%s", s_reset ? "cut" : "pull", us, n ? " of a write" : "");
        if (n) s_wait_n = n;
        else go(us);
#endif
    } else {
        return false;
    }
    return true;
}

#endif
