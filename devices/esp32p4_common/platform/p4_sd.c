/**
 * SimpleGo - p4_sd.c
 * The memory card of the ESP32-P4 boards (see p4_sd.h)
 *
 * The SD card shares the SDMMC controller with the ESP32-C6 link
 * (esp_hosted, slot 1). Only slot 0 is ever released: ESP-IDF's
 * SDMMC_HOST_DEFAULT() deinitialises a single slot (sdmmc_host_deinit_slot),
 * and sdmmc_host_init() returns the controller esp_hosted already created.
 * Tearing down the controller (sdmmc_host_deinit) crashed esp_hosted in
 * Phone 09. The driver serialises the two slots.
 *
 * A card that goes away (Phone 38). Neither board tells when a card is
 * pulled: a transfer fails, or the look every few seconds (p4_sd_check)
 * gets no answer. From then on the card counts as lost, and every file
 * operation fails at once instead of waiting for the driver's time-outs.
 * It is not unmounted: other tasks may hold open files. FatFs handles a
 * changed medium by itself: while the drive says "not initialised", an open
 * file is refused, and the next path operation initialises the drive and
 * mounts anew, after which files of the time before stay invalid (their
 * volume id differs). The drive only agrees to be initialised while the core
 * asks for it (p4_sd_mount), so nothing reaches a card, perhaps another one,
 * before the core has forgotten what it knew of the old one.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_sd.h"
#include "p4_board.h"
#include "p4_board_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "diskio_impl.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_protocol_defs.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"

static const char *TAG = "P4_SD";

/* writes in a row that fail although the card answers: it is worn out or
 * read-only, not one bad place */
#define BAD_WRITES 12
/* a transfer that fails is done again: at the card's speed, then slowly */
#define TRIES      4
#define FAST_TRIES 2
#define SLOW_KHZ   10000
#define LONG_US    2000000      /* a try that took this long is not repeated */
/* the card's states in which it waits for the rest of a transfer, and busy */
#define STATE_DATA 5
#define STATE_RCV  6
#define STATE_PRG  7
#define PROBE_FILE SG_PLATFORM_SD_MOUNT_POINT "/sg_probe.bin"

static sdmmc_card_t *s_card;            /* set once the drive is there (set_up); stays */
static char s_drv_path[3] = "0:";      /* the drive's name for FatFs */
static sd_pwr_ctrl_handle_t s_pwr;
static sdmmc_host_t s_host;
static volatile sg_sd_state_t s_state = SG_SD_NONE;
static volatile bool s_may_init;        /* the core asks for the card (p4_sd_mount) */
static volatile bool s_look;            /* the next status asks the card */
static volatile bool s_fresh;           /* the drive was initialised by this p4_sd_mount */
static int s_bad_writes;                /* the volume's lock is held */
static bool s_try_write;                /* lost by its writes: a write has to work first */
static bool s_data_failed;              /* a read or write command of this try failed */

static void lost(sg_sd_state_t why)
{
    if (s_state != SG_SD_OK) return;
    s_state = why;
    ESP_LOGW(TAG, "the memory card %s", why == SG_SD_NONE ? "is gone" : "does not work any more");
}

/* ---- the drive under FatFs: ESP-IDF's, with a card that may go away ---- */

static bool answers(void)
{
    for (int i = 0; i < 2; i++) {
        if (sdmmc_get_status(s_card) == ESP_OK) return true;
    }
    return false;
}

static DSTATUS drv_status(unsigned char pdrv)
{
    (void)pdrv;
    if (s_state == SG_SD_OK && s_look) {
        s_look = false;
        if (!answers()) lost(SG_SD_NONE);
    }
    return s_state == SG_SD_OK || s_fresh ? 0 : STA_NOINIT;
}

/* The first card leaves the slot at four data lines, and it stays there:
 * ESP-IDF 6.1.1 does not take a smaller width (sd_host_slot_sdmmc_configure
 * keeps the old number). A card begins with one line. Its first block, the
 * SCR, then broke off, the controller hung, and with it the C6 on the other
 * slot: esp_hosted restarted the device. So the next card is told to use
 * four lines before that block; it is allowed to from being selected on. */
static bool s_slot_wide;

static esp_err_t card_width(int slot, size_t width)
{
    if (width == 4) s_slot_wide = true;
    return sdmmc_host_set_bus_width(slot, width);
}

/* the card's state (4: ready for a command), -1 without an answer */
static int card_state(int slot)
{
    sdmmc_command_t c = { .opcode = MMC_SEND_STATUS, .arg = MMC_ARG_RCA(s_card->rca), .flags = SCF_CMD_AC | SCF_RSP_R1,
                          .timeout_ms = 100 };
    for (int i = 0; i < 2; i++) {
        if (sdmmc_host_do_transaction(slot, &c) == ESP_OK && c.error == ESP_OK)
            return (int)MMC_R1_CURRENT_STATE_STATUS(c.response[0]);
    }
    return -1;
}

/* A block the card did not take, a CRC error on the way (Phone 39b), leaves
 * the card waiting for the rest of the transfer. ESP-IDF 6.1.1 does not end
 * it (its development branch does, 891e5b4d): every later command failed until
 * the card was set up anew, about 20 s later. STOP_TRANSMISSION ends it, here,
 * before the driver goes on to wait for a card that cannot become ready. */
static void end_transfer(int slot)
{
    int state = card_state(slot);
    if (state != STATE_DATA && state != STATE_RCV) return;
    sdmmc_command_t stop = { .opcode = MMC_STOP_TRANSMISSION, .flags = SCF_CMD_AC | SCF_RSP_R1B | SCF_WAIT_BUSY,
                             .timeout_ms = 1000 };
    sdmmc_host_do_transaction(slot, &stop);
    /* the card may still program what it has */
    for (int64_t t0 = esp_timer_get_time(); card_state(slot) == STATE_PRG && esp_timer_get_time() - t0 < 500000;)
        vTaskDelay(1);
}

static esp_err_t card_transaction(int slot, sdmmc_command_t *cmd)
{
    static uint32_t app_arg;
    if (cmd->opcode == MMC_APP_CMD) app_arg = cmd->arg;
    if (s_slot_wide && cmd->opcode == SD_APP_SEND_SCR && cmd->data) {
        /* the APP_CMD for this one was sent: it counts for the width, and is
         * sent again */
        sdmmc_command_t w = { .opcode = SD_APP_SET_BUS_WIDTH, .arg = SD_ARG_BUS_WIDTH_4,
                              .flags = SCF_CMD_AC | SCF_RSP_R1, .timeout_ms = 1000 };
        sdmmc_command_t a = { .opcode = MMC_APP_CMD, .arg = app_arg,
                              .flags = SCF_CMD_AC | SCF_RSP_R1, .timeout_ms = 1000 };
        esp_err_t err = sdmmc_host_do_transaction(slot, &w);
        if (err == ESP_OK) err = w.error;
        if (err == ESP_OK) err = sdmmc_host_do_transaction(slot, &a);
        if (err == ESP_OK) err = a.error;
        if (err != ESP_OK) return err;
    }
    esp_err_t err = ESP_OK;
    bool failed;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (p4_sdtest_stuck(slot, cmd)) {
        failed = true;
    } else
#endif
    {
        err = sdmmc_host_do_transaction(slot, cmd);
        failed = err != ESP_OK || cmd->error != ESP_OK;
    }
    if (failed && cmd->data) {
        if (cmd->opcode == MMC_READ_BLOCK_SINGLE || cmd->opcode == MMC_READ_BLOCK_MULTIPLE ||
            cmd->opcode == MMC_WRITE_BLOCK_SINGLE || cmd->opcode == MMC_WRITE_BLOCK_MULTIPLE)
            s_data_failed = true;
        if (s_card && s_card->rca) end_transfer(slot);
    }
    return err;
}

/* FatFs mounts: the card is set up in the place of the one before */
static DSTATUS drv_init(unsigned char pdrv)
{
    (void)pdrv;
    if (s_state == SG_SD_OK || s_fresh) return 0;
    if (!s_may_init) return STA_NOINIT;
    sdmmc_card_deinit(s_card);
    /* a card begins at 400 kHz at most; a slot not used yet does so by
     * itself, and asserts when it is told (it has no clock source yet) */
    static bool used;
    if (used) s_host.set_card_clk(s_host.slot, SDMMC_FREQ_PROBING);
    used = true;
    esp_err_t err = sdmmc_card_init(&s_host, s_card);
    if (err != ESP_OK) {
        s_state = err == ESP_ERR_TIMEOUT ? SG_SD_NONE : SG_SD_FAILED;
        return STA_NOINIT;
    }
    s_bad_writes = 0;
    s_fresh = true;
    return 0;
}

/* One read or write, again when it fails: the card takes the same sectors a
 * second time (Phone 39b: errors on the lines come and go, and more often at
 * the faster clock). The last tries run slowly. A card that does not answer,
 * or a try that hung, ends it at once. */
static esp_err_t transfer(bool write, unsigned char *buf, uint32_t sector, UINT n)
{
    /* the clock the card was set up with */
    uint32_t full = s_card->max_freq_khz < (uint32_t)s_host.max_freq_khz ? s_card->max_freq_khz : (uint32_t)s_host.max_freq_khz;
    esp_err_t err = ESP_FAIL;
    int t;
    bool slow = false;
    for (t = 0; t < TRIES; t++) {
        if (t == FAST_TRIES && full > SLOW_KHZ)
            slow = s_host.set_card_clk(s_host.slot, SLOW_KHZ) == ESP_OK;
        int64_t t0 = esp_timer_get_time();
        s_data_failed = false;
        err = write ? sdmmc_write_sectors(s_card, buf, sector, n) : sdmmc_read_sectors(s_card, buf, sector, n);
        /* ESP-IDF 6.1.1 gives back the result of the command after a failed
         * write of several blocks (how many were written): once the transfer
         * is ended that one works, and the write looks done */
        if (err == ESP_OK && s_data_failed) err = ESP_ERR_INVALID_CRC;
        if (err == ESP_OK || esp_timer_get_time() - t0 > LONG_US || !answers()) break;
    }
    if (slow) s_host.set_card_clk(s_host.slot, full);
    if (err == ESP_OK && t)
        ESP_LOGW(TAG, "a %s of %u sector(s) went through at try %d%s", write ? "write" : "read", (unsigned)n, t + 1,
                 slow ? ", slowly" : "");
    return err;
}

static DRESULT drv_read(unsigned char pdrv, unsigned char *buf, uint32_t sector, UINT n)
{
    (void)pdrv;
    if (s_state != SG_SD_OK && !s_fresh) return RES_NOTRDY;
    if (transfer(false, buf, sector, n) == ESP_OK) return RES_OK;
    if (!answers()) lost(SG_SD_NONE);
    return RES_ERROR;
}

static DRESULT drv_write(unsigned char pdrv, const unsigned char *buf, uint32_t sector, UINT n)
{
    (void)pdrv;
    if (s_state != SG_SD_OK && !s_fresh) return RES_NOTRDY;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    bool ok = p4_sdtest_write_begin() && transfer(true, (unsigned char *)buf, sector, n) == ESP_OK;
    p4_sdtest_write_end();
#else
    bool ok = transfer(true, (unsigned char *)buf, sector, n) == ESP_OK;
#endif
    if (ok) {
        s_bad_writes = 0;
        return RES_OK;
    }
    if (!answers()) {
        lost(SG_SD_NONE);
    } else if (++s_bad_writes >= BAD_WRITES) {
        s_try_write = true;
        lost(SG_SD_FAILED);
    }
    return RES_ERROR;
}

static DRESULT drv_ioctl(unsigned char pdrv, unsigned char cmd, void *buf)
{
    (void)pdrv;
    if (s_state != SG_SD_OK && !s_fresh) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:        return RES_OK;       /* a write returns when the card has it */
    case GET_SECTOR_COUNT: *(DWORD *)buf = s_card->csd.capacity; return RES_OK;
    case GET_SECTOR_SIZE:  *(WORD *)buf = s_card->csd.sector_size; return RES_OK;
    default:               return RES_ERROR;
    }
}

static const ff_diskio_impl_t s_drv = {
    .init = drv_init, .status = drv_status, .read = drv_read, .write = drv_write, .ioctl = drv_ioctl,
};

/* ---- the platform's functions ---- */

/* The board's pull-down has the switch on by itself. Once, five times in 309
 * cuts, the card did not answer after a start, most likely without power
 * (Phone 38, part B): driven, the switch does not depend on that. */
void p4_sd_power_on(void)
{
#ifdef P4_PIN_SD_PWR
    gpio_set_level(P4_PIN_SD_PWR, 0);           /* before it is an output: no moment of "off" */
    const gpio_config_t c = { .pin_bit_mask = 1ull << P4_PIN_SD_PWR, .mode = GPIO_MODE_OUTPUT };
    if (gpio_config(&c) != ESP_OK) ESP_LOGE(TAG, "the switch of the card's supply is not driven");
#endif
}

/* The slot, the drive and its file system, once: with or without a card. The
 * slot stays: taking it away (as ESP-IDF's mount does without a card) loses
 * the C6's interrupt on the other slot, and with it the network. */
static esp_err_t set_up(void)
{
    static bool slot_up;
    if (s_card) return ESP_OK;
    static bool switched;
    if (!switched) p4_sd_power_on();
    switched = true;
    if (!s_pwr) {
        const sd_pwr_ctrl_ldo_config_t ldo = { .ldo_chan_id = P4_LDO_SD_CHAN };
        esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s_pwr);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "SD power (LDO %d): %s", P4_LDO_SD_CHAN, esp_err_to_name(err));
            s_pwr = NULL;
            return err;
        }
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();   /* deinit_p: this slot only */
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = P4_SD_MAX_KHZ;
    host.pwr_ctrl_handle = s_pwr;
    host.do_transaction = card_transaction;
    host.set_bus_width = card_width;
    s_host = host;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = P4_PIN_SD_CLK;
    slot.cmd = P4_PIN_SD_CMD;
    slot.d0 = P4_PIN_SD_D0;
    slot.d1 = P4_PIN_SD_D1;
    slot.d2 = P4_PIN_SD_D2;
    slot.d3 = P4_PIN_SD_D3;
    if (!slot_up) {
        esp_err_t err = host.init();
        if (err == ESP_OK) err = sdmmc_host_init_slot(host.slot, &slot);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "the card's slot: %s", esp_err_to_name(err));
            return err;
        }
        slot_up = true;
    }

    BYTE pdrv = FF_DRV_NOT_USED;
    sdmmc_card_t *card = calloc(1, sizeof(*card));      /* internal RAM */
    if (!card || ff_diskio_get_drive(&pdrv) != ESP_OK || pdrv == FF_DRV_NOT_USED) {
        free(card);
        return ESP_ERR_NO_MEM;
    }
    s_drv_path[0] = (char)('0' + pdrv);
    const esp_vfs_fat_conf_t conf = { .base_path = SG_PLATFORM_SD_MOUNT_POINT, .fat_drive = s_drv_path, .max_files = 5 };
    FATFS *fs = NULL;
    ff_diskio_register(pdrv, &s_drv);
    esp_err_t err = esp_vfs_fat_register(&conf, &fs);
    if (err == ESP_OK && f_mount(fs, s_drv_path, 0) != FR_OK) {     /* mounted at its first use */
        esp_vfs_fat_unregister_path(SG_PLATFORM_SD_MOUNT_POINT);
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        ff_diskio_unregister(pdrv);
        free(card);
        return err;
    }
    s_card = card;
    return ESP_OK;
}

/* the card's writes failed until now: it is back when one works */
static bool write_works(void)
{
    static const char mark[16] = "SimpleGo";
    FILE *f = fopen(PROBE_FILE, "wb");
    bool ok = f && fwrite(mark, 1, sizeof(mark), f) == sizeof(mark) && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f && fclose(f) != 0) ok = false;
    if (ok) unlink(PROBE_FILE);
    return ok;
}

int p4_sd_mount(void)
{
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = set_up();
    /* the core mounts again after a lock without a restart (Phone 15b): the
     * card stays mounted, it holds only sealed files */
    if (err == ESP_OK && s_state == SG_SD_OK) return 0;
    if (err == ESP_OK) {
        /* a path operation makes FatFs mount: drv_init */
        FF_DIR d;
        s_fresh = false;
        s_may_init = true;
        bool ok = f_opendir(&d, s_drv_path) == FR_OK;
        s_may_init = false;
        if (ok) f_closedir(&d);
        if (ok && s_try_write) ok = write_works();
        if (ok) s_try_write = false;
        else if (s_fresh) s_state = SG_SD_FAILED;       /* it answers, but not as a card should */
        if (ok) s_state = SG_SD_OK;
        s_fresh = false;
        err = ok ? ESP_OK : ESP_FAIL;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "memory card: %s (%lld ms)", s_state == SG_SD_NONE ? "none" : "does not answer",
                 (long long)((esp_timer_get_time() - t0) / 1000));
        return -1;
    }
    // log-ok: the card's product name from its CID register
    ESP_LOGI(TAG, "SD card '%s', %llu MB, %d-bit, %d kHz, mounted at %s in %lld ms", s_card->cid.name,
             (unsigned long long)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024),
             1 << s_card->log_bus_width, s_card->real_freq_khz, SG_PLATFORM_SD_MOUNT_POINT,
             (long long)((esp_timer_get_time() - t0) / 1000));
    return 0;
}

void p4_sd_unmount(void)
{
    if (!s_card) return;
    s_state = SG_SD_NONE;
    f_mount(NULL, s_drv_path, 0);
    esp_vfs_fat_unregister_path(SG_PLATFORM_SD_MOUNT_POINT);
    ff_diskio_unregister((BYTE)(s_drv_path[0] - '0'));
    sdmmc_card_deinit(s_card);
    free(s_card);
    s_card = NULL;
}

sg_sd_state_t p4_sd_state(void)
{
    return s_state;
}

void p4_sd_check(void)
{
    if (!s_card || s_state != SG_SD_OK) return;
    struct stat st;
    s_look = true;
    stat(SG_PLATFORM_SD_MOUNT_POINT "/simplego", &st);
}
