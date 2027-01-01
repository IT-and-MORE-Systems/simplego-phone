/**
 * SimpleGo - sg_app.h
 * The App descriptor of the SimpleGo Phone (App host design, sections 2 to 6).
 *
 * An App is a module compiled into the firmware with one static descriptor
 * (sg_app_desc_t). "Install" on the Phone means enabling an App the build
 * carries; nothing is loaded at run time. The host (the Phone firmware: chats,
 * lock, profiles, Settings, Dock, GO, Erase all) never depends on an App; an
 * App reaches the host only through what its descriptor declares:
 *
 *  - services: its background parts (tasks, radio, memory) with their
 *    callbacks and budgets (sg_service_desc_t);
 *  - hooks: the places where it plugs into the host (sg_hook_t), wired at
 *    Activate and unwired at Deactivate and Remove;
 *  - quick functions: small actions for the Dock's slots and GO's double tap
 *    (sg_quickfn_t), addressed by the token "<appId>/<fn>";
 *  - package proposals: whole Dock assignments it suggests (sg_pkg_proposal_t);
 *  - conflicts: the Apps it cannot run beside, and why, in plain words;
 *  - a page of its own (SDK 2, hook SG_HOOK_PAGE): an LVGL parent above the
 *    host's Dock, GO's events, and what the host does for it (sg_app_page_host_t);
 *    since SDK 3 also the screen as a lamp with nothing on it, the Dock out of
 *    the way, pictures and frames at the display's rate;
 *  - SDK 4: what it adds to all this (sg_app_more_t): the Apps it needs, a
 *    word before it is switched off, the first moment of a lock;
 *  - the remove warning: what Remove deletes;
 *  - the deactivate policy.
 *
 * This header holds no host internals: it is meant to move unchanged into
 * the SDK repository (simplego-app-sdk). Texts are i18n keys the host
 * resolves (English and German); every callback gets the ctx pointer its
 * entry carries.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_H
#define SG_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** This header's version; a descriptor built against another major version
 *  is refused by the host.
 *
 *  An App written for SDK 2 or 3 builds with SDK 4 as it is: everything of it
 *  is there and does the same. What is new stands at the end of what the host
 *  fills in, and for what the App fills in, in a structure of its own
 *  (sg_app_more_t): a field more in one of the old ones would leave an App's
 *  initialisers incomplete, and a build that treats that as an error ends.
 *  An App that needs a version says so where it includes this header, so that
 *  an older Phone's build ends with a clear message:
 *
 *      #if SG_APP_SDK_VERSION < 3
 *      #error "This App needs the Phone's App SDK 3 (sg_app.h)"
 *      #endif
 */
#define SG_APP_SDK_VERSION  4

/* ======================================================================
 * results
 * ====================================================================*/

typedef enum {
    SG_APP_OK = 0,
    SG_APP_E_FAIL = -1,             /* a callback failed (its own reason is its own) */
    SG_APP_E_NO_MEMORY = -2,        /* the broker refused a grant: the start does not fit now */
    SG_APP_E_CONFLICT = -3,         /* a conflict needs the user's confirmation first */
    SG_APP_E_BLOCKED = -4,          /* a required App blocks it (a conflict that cannot be confirmed) */
    SG_APP_E_REQUIRED = -5,         /* a required App cannot be deactivated or removed */
    SG_APP_E_NOT_INSTALLED = -6,
    SG_APP_E_BUSY = -7,             /* another lifecycle step runs */
    SG_APP_E_WIPE = -8,             /* a wipe did not confirm: visible, can be tried again */
    SG_APP_E_ARG = -9,              /* an unknown App or a malformed descriptor */
    SG_APP_E_STOP = -10,            /* a service did not stop in its time: shown, can be tried again */
    SG_APP_E_PROFILE = -11,         /* the profile the step began in closed: it ended there */
} sg_app_err_t;

/* ======================================================================
 * states and policies
 * ====================================================================*/

/** default_state: what a fresh device has (a delivery may override it) */
typedef enum {
    SG_APP_ABSENT = 0,              /* not installed */
    SG_APP_INSTALLED,               /* installed, switched off */
    SG_APP_ACTIVE,                  /* installed and on */
    SG_APP_REQUIRED,                /* on, and can be neither deactivated nor removed */
} sg_app_state_t;

/** What Deactivate does (section 4) */
typedef enum {
    /* stop the services, remove every hook (reverse order), release the
     * grants; the data stays (Tor, Aura) */
    SG_APP_STOP_KEEP_DATA = 0,
    /* remove only the visible hooks (section_entry, quick_fn, status_line,
     * lock_surface, lock_unlock_path, lock_hint, boot_entry); the services
     * keep running (the Vault keeps storing while hidden) */
    SG_APP_HIDE_KEEP_RUNNING,
} sg_app_deact_policy_t;

/** The lock states a running service hears of (svc_on_lock) */
typedef enum {
    SG_LOCK_STANDBY = 0,            /* the lock surface over the open profile; the messenger keeps running */
    SG_LOCK_DEACTIVATED,            /* the profile closes: network off, keys wiped */
    SG_LOCK_PROFILE_SWITCH,         /* the profile closes and another one opens */
} sg_lock_state_t;

/** What svc_on_ui hears: the user interface shows or is held */
typedef enum {
    SG_UI_SHOWN = 0,
    SG_UI_HIDDEN,
} sg_ui_event_t;

/** Radios a service claims (through the radio manager, radio_claim) */
#define SG_RADIO_WIFI   0x01u
#define SG_RADIO_BLE    0x02u

/** Service flags */
#define SG_SVC_PSRAM_REGION 0x01u   /* its PSRAM budget is a region the host reserves at boot */

/* ======================================================================
 * services (architecture section 2)
 * ====================================================================*/

typedef struct sg_service_desc {
    const char *id;                 /* "tor", unique within its App */
    /* bring the service up; must be idempotent ("ensure running"): the host
     * calls it again after an unlock for an App that is already active */
    sg_app_err_t (*svc_start)(void *ctx);
    /* take it down (idempotent); returns when it has really stopped:
     * SG_APP_OK, or SG_APP_E_STOP if it did not stop in its time (it keeps
     * its grant, the host shows it and offers to try again) */
    sg_app_err_t (*svc_stop)(void *ctx);
    /* Standby, Deactivated, profile switch (in the reverse order of
     * activation); optional */
    void (*svc_on_lock)(sg_lock_state_t state, void *ctx);
    /* the UI shows or is held; optional */
    void (*svc_on_ui)(sg_ui_event_t ev, void *ctx);
    /* the service's own stored state, at Remove and Erase all (before the
     * App's wipe hooks); optional */
    sg_app_err_t (*svc_wipe)(void *ctx);
    uint32_t budget_internal;       /* bytes of internal RAM it may take while it runs */
    uint32_t budget_psram;          /* bytes of PSRAM */
    uint8_t radios;                 /* SG_RADIO_* */
    uint8_t flags;                  /* SG_SVC_* */
    void *ctx;
} sg_service_desc_t;

/* ======================================================================
 * hooks (section 3)
 * ====================================================================*/

/** The hook types. The host registers an Activate's hooks in this order
 *  (section 4: settings_page to boot_entry, then wipe, lock_state,
 *  radio_claim and payload) and removes them in the reverse order. */
typedef enum {
    SG_HOOK_SETTINGS_PAGE = 0,
    SG_HOOK_SECTION_ENTRY,
    SG_HOOK_STATUS_LINE,
    SG_HOOK_QUICK_FN,
    SG_HOOK_LOCK_HINT,
    SG_HOOK_LOCK_UNLOCK_PATH,
    SG_HOOK_LOCK_SURFACE,
    SG_HOOK_BOOT_ENTRY,
    SG_HOOK_WIPE,
    SG_HOOK_LOCK_STATE,
    SG_HOOK_RADIO_CLAIM,
    SG_HOOK_PAYLOAD,                /* Phone 27: the App's payloads from contacts */
    SG_HOOK_PAGE,                   /* SDK 2: the App's own page */
    SG_HOOK_TYPE_COUNT,
} sg_hook_type_t;

/** settings_page: the App's own settings (Settings > Apps > the App, and
 *  its context menu) */
typedef struct {
    void (*open)(void *ctx);
} sg_hook_settings_ops_t;

/** section_entry: an entry in the section row or the GO menu */
typedef struct {
    uint8_t place;                  /* the slot it asks for (the host decides) */
    void (*open)(void *ctx);
} sg_hook_section_ops_t;

/** status_line: a line in the header's status. Writes the line's i18n key
 *  into *key_out and its tone into *tone_out (0 calm, 1 waiting, 2 good);
 *  false: the App has nothing to say now (the host's own line shows). */
typedef struct {
    bool (*line)(const char **key_out, uint8_t *tone_out, void *ctx);
} sg_hook_status_ops_t;

/** quick_fn: the descriptor's quick functions are offered while this hook
 *  is registered (no ops) */

/** wipe: what Remove and Erase all delete. Must not return before the data
 *  is gone; SG_APP_OK confirms it, anything else is shown and can be tried
 *  again. Not called on the UI task. */
typedef struct {
    sg_app_err_t (*wipe)(void *ctx);
} sg_hook_wipe_ops_t;

/** lock_state: the App's services hear Standby, Deactivated and a profile
 *  switch through svc_on_lock; on_lock (optional) is the App's own part,
 *  called after its services' */
typedef struct {
    void (*on_lock)(sg_lock_state_t state, void *ctx);
} sg_hook_lock_state_ops_t;

/** payload (Phone 27): while the hook is registered (the App is active),
 *  the core hands the App the payloads contacts send under the App's ID
 *  (its descriptor's id), and the App may send its own (the core's
 *  sg_app_payload.h). on_payload: data valid only during the call, on the
 *  core's App Task, do not block. on_status (optional): status 0 sent, 1
 *  failed, for the seq the send returned. */
typedef struct {
    void (*on_payload)(int slot, const uint8_t *data, size_t len, void *ctx);
    void (*on_status)(int slot, uint32_t seq, uint8_t status, void *ctx);
} sg_hook_payload_ops_t;

/* ---- page (SDK 2): an App's own page ----
 *
 * While the hook is registered (the App is active) the host can open the
 * App's page: it gives the App an LVGL object of SG_APP_PAGE_W x
 * SG_APP_PAGE_H px above its Dock, brings the transition, the status bar and
 * the Dock itself, and calls close when the page goes: by the App's own
 * chevron (host->close), the host's way back, GO's tap home, Deactivate,
 * Remove or a lock. A lock closes the page before anything of the lock is
 * shown, and nothing of it comes back after the unlock. A closed page holds
 * no memory and runs no task or timer: close() must free all of it.
 *
 * Every call is on the UI (LVGL) task, under its lock. No call may block.
 */

#define SG_APP_PAGE_W   480
#define SG_APP_PAGE_H   708
/** SDK 3: the whole screen's height, and how far the Dock goes to be gone */
#define SG_APP_SCREEN_H     800
#define SG_APP_DOCK_AWAY    110

struct _lv_obj_t;                   /* LVGL's lv_obj_t */

typedef enum {
    SG_APP_LANG_EN = 0,
    SG_APP_LANG_DE,
} sg_app_lang_t;

/** Why a page goes */
typedef enum {
    SG_APP_PAGE_CLOSED = 0,         /* the App or the host closed it */
    SG_APP_PAGE_LOCK,               /* a lock: at once, what the user typed is zeroed */
} sg_app_page_why_t;

/** GO on an open page (the host keeps GO's gestures: a second tap locks, a
 *  drag opens search, scan or a link) */
typedef enum {
    SG_APP_GO_DOWN = 0,             /* GO is pressed */
    SG_APP_GO_UP,                   /* GO is let go */
    SG_APP_GO_CANCEL,               /* the press became a drag or was lost */
} sg_app_go_t;

/** ops.flags: GO's hold on this page belongs to the App (otherwise the host's
 *  hold, the security centre, stays) */
#define SG_APP_PAGE_GO_HOLD     0x01u

/** SDK 3: a job for the Phone's pixel engine (pixels()): a part of a picture
 *  into a buffer, some 50 pixels a microsecond, four times as fast as the
 *  processor reaches the memory. Pictures and buffers are RGB888 as LVGL has
 *  it, their rows follow each other without a gap. */
typedef struct {
    const void *px;                 /* NULL: no picture, the place is filled with `colour` */
    uint16_t w, h;
} sg_app_pic_t;

typedef struct {
    sg_app_pic_t from;
    uint16_t x, y, w, h;            /* the part of it */
    /* over it, mix of 255: the same part of another picture of the same
     * size, or a colour (0xRRGGBB) if there is none */
    sg_app_pic_t over;
    uint32_t colour;
    uint8_t mix;
    uint8_t scale16;                /* 0 or 16: as large as it is, else larger, in 1/16; then without `mix` */
    /* external RAM: LVGL's buffer in a draw event, or one of the App's that
     * begins on, and is a multiple of, 128 bytes (to_w * to_h * 3) */
    void *to;
    uint16_t to_w, to_h, to_x, to_y;
    /* nothing else draws now in the rows of `to` just above and below: the
     * engine does all of the job, else the processor does up to three rows
     * at either end. Needed for a scaled one. */
    bool alone;
    /* do not wait for it: nobody touches these rows of `to` until
     * pixels(ctx, NULL) has waited for all that was put off */
    bool later;
} sg_app_pixels_t;

/** SDK 3: how the lamp begins (lamp()) */
typedef enum {
    SG_APP_LAMP_OFF = 0,
    SG_APP_LAMP_DARK,               /* dark until light(true): the first flash is exact */
    SG_APP_LAMP_LIT,                /* on from the start, without a dark frame: for a page that
                                     * ends in white and goes on as light */
} sg_app_lamp_t;

/** What the host does for an open page. ctx is handed back to every call.
 *  The pointer stays valid until close() returns. */
typedef struct {
    void *ctx;
    uint8_t lang;                   /* sg_app_lang_t: the device's language */
    uint32_t (*now_ms)(void *ctx);  /* the clock of light_at, ms since the start */
    /* close this page (the App's chevron); the page is gone after the call returns */
    void (*close)(void *ctx);
    /* the on-screen keyboard for a text field of the App (NULL: away) */
    void (*keyboard)(void *ctx, struct _lv_obj_t *textarea);
    /* the App's settings, sealed with the profile, deleted when the App is
     * removed; false: nothing stored or it could not be written */
    bool (*load)(void *ctx, void *buf, size_t cap, size_t *len);
    bool (*save)(void *ctx, const void *buf, size_t len);
    /* another App, by its ID: offered now (installed and active), open it */
    bool (*app_offered)(void *ctx, const char *app_id);
    void (*app_open)(void *ctx, const char *app_id);
    /* a signal: the requests below hold until release(), which the host also
     * does by itself when the page goes. None may block. */
    sg_app_err_t (*keep_awake)(void *ctx);          /* the automatic lock waits, it falls due at release */
    sg_app_err_t (*set_backlight)(void *ctx, uint8_t percent);
    sg_app_err_t (*pause_wifi)(void *ctx);
    sg_app_err_t (*hold_background)(void *ctx);     /* what runs behind the page waits */
    sg_app_err_t (*release)(void *ctx);
    /* the whole screen as a lamp: white, only GO and the Dock's handles over
     * it, dark until light(true). Switched with the backlight, so it is
     * exact and never tears. light_at(t, on) switches at t of now_ms (one
     * pending switch: a new one replaces it; light() cancels it). */
    void (*full_screen)(void *ctx, bool on);
    void (*light)(void *ctx, bool on);
    void (*light_at)(void *ctx, uint32_t t_ms, bool on);

    /* ---- SDK 3 ---- */

    /* The whole screen as a lamp and nothing else: no GO, no handles, no
     * status bar, no note of the host over it, switched by light() and
     * light_at() as full_screen() is. Every touch anywhere goes to ops.touch,
     * which the App must have (false without it: such a lamp could not be
     * ended). A lamp that is on already stays as it is. SG_APP_LAMP_OFF, or
     * release(), shows the screen again as it was; a side of the Dock that was
     * open is closed, so GO is in its place right after the light. */
    bool (*lamp)(void *ctx, sg_app_lamp_t how);
    /* The Dock down by px, 0: in its place, SG_APP_DOCK_AWAY: out of the
     * screen. While it is not in its place it takes no touch, and the App's
     * parent is SG_APP_SCREEN_H high. release() leaves it where it is, the
     * App brings it back while its page comes back; a page that goes has it
     * back at once. */
    void (*dock_shift)(void *ctx, int px);
    /* Something of the App moves: a frame at each refresh of the display
     * instead of LVGL's own period. Off again when it stands. */
    void (*every_frame)(void *ctx, bool on);
    /* A JPEG of exactly w x h pixels into out: LVGL's RGB888, rows of w * 3
     * bytes. It takes some ten ms: before a movement, not in one. */
    bool (*picture)(void *ctx, const void *jpeg, size_t len, uint16_t w, uint16_t h, uint8_t *out);
    /* A job for the pixel engine; NULL: wait for those put off. False: it was
     * not done, the App does it itself. */
    bool (*pixels)(void *ctx, const sg_app_pixels_t *job);

    /* ---- SDK 4 ---- */

    /* The Phone's clipboard: what was copied last, or NULL. Valid during the
     * App's call only. It is wiped two minutes after the copy and by a lock. */
    const char *(*clipboard)(void *ctx);
    bool (*copy)(void *ctx, const char *text);
} sg_app_page_host_t;

/** page: the App's page. open returns the page's state (NULL: it cannot be
 *  built, the host shows nothing). go and back are optional. go returns true
 *  if the press was the App's (DOWN, UP): the host then does not treat it as
 *  its tap. back returns true if the App used the host's way back (a sub
 *  page), else the page is closed. */
typedef struct {
    uint8_t flags;                  /* SG_APP_PAGE_* */
    void *(*open)(struct _lv_obj_t *parent, const sg_app_page_host_t *host, void *ctx);
    void (*close)(void *state, sg_app_page_why_t why, void *ctx);
    bool (*go)(void *state, sg_app_go_t ev, void *ctx);
    bool (*back)(void *state, void *ctx);
    /* SDK 3: a finger was set down on the lamp (lamp()), at t_ms of now_ms */
    void (*touch)(void *state, uint32_t t_ms, void *ctx);
} sg_hook_page_ops_t;

/* lock_surface, lock_unlock_path, lock_hint, boot_entry and radio_claim are
 * declared; their ops come with the host lock (build step 2) and Incognito
 * on its hooks (build step 4). Until then their ops pointer is opaque. */

typedef struct sg_hook {
    sg_hook_type_t type;
    const char *key;                /* i18n key of what the hook shows (may be NULL) */
    const void *ops;                /* the type's ops table above, or NULL */
    void *ctx;
} sg_hook_t;

/* ======================================================================
 * quick functions and package proposals
 * ====================================================================*/

typedef struct {
    const char *fn;                 /* "standby": the token is "<appId>/standby" */
    const char *name_key;           /* i18n key */
    sg_app_err_t (*run)(void *ctx);
    /* a switch's state (a hint on, mute on); optional */
    bool (*is_on)(void *ctx);
    void *ctx;
} sg_quickfn_t;

#define SG_DOCK_SIDE_SLOTS  4
#define SG_TOKEN_MAX        48      /* the longest token, with its zero */

/** A whole Dock assignment an App proposes: tokens "<appId>/<fn>",
 *  "host/<fn>" or "free"; NULL means free */
typedef struct {
    const char *id;                 /* "security" */
    const char *name_key;
    const char *right[SG_DOCK_SIDE_SLOTS];  /* 1 is next to the handle */
    const char *left[SG_DOCK_SIDE_SLOTS];
    const char *double_tap;
    const char * const *needs;      /* the App IDs it needs installed and active, NULL-terminated */
    /* Phone 40: the proposal asked for after "Get": the sheet's title and
     * text, and one line each for the places it takes (NULL: none). An
     * App's own slots and double tap are added to what the side holds */
    const char *title_key, *text_key;
    const char *double_tap_line_key, *left_line_key, *right_line_key;
} sg_pkg_proposal_t;

/* ======================================================================
 * what the Store says about an App (Phone 37, addendum 1)
 *
 * i18n keys only, EN and DE. Every sentence has to be true for the
 * firmware it is in; what cannot be said for certain is left out. An App's
 * size and its pictures are the host's.
 * ====================================================================*/

#define SG_APP_INFO_LINES 6

/** What an App may use: the kind (its icon and name are the host's) and one
 *  line that says what for */
typedef enum {
    SG_APP_USE_CARD = 0,
    SG_APP_USE_NETWORK,
    SG_APP_USE_LOCK,
    SG_APP_USE_CHATS,
    SG_APP_USE_DOCK,
    SG_APP_USE_COUNT
} sg_app_use_kind_t;

typedef struct {
    uint8_t kind;                       /* sg_app_use_kind_t */
    const char *text_key;
} sg_app_use_t;

/* the lists end with the first NULL (or are full) */
typedef struct {
    const char *line_key;               /* one short line below the name */
    const char *about_key;
    const char *does[SG_APP_INFO_LINES];
    const char *news[SG_APP_INFO_LINES];    /* new in this version */
    uint32_t date;                      /* of this version: 20261225 */
    const char *category_key;
    const char *scope_key, *scope_sub_key;  /* counts for: this profile or the device */
    const char *stored_key;             /* its data: where */
    const char *leaves_key;             /* what leaves the device */
    const char *sees_key;               /* what SimpleGo sees */
    sg_app_use_t use[SG_APP_USE_COUNT];     /* ends with a NULL text_key */
    const char *know[SG_APP_INFO_LINES];    /* the honest limits */
    const char *needs_key;
    const char *offline_key;            /* without a network */
    const char *settings_key;           /* what its settings hold, NULL: none */
} sg_app_info_t;

/* ======================================================================
 * SDK 4
 * ====================================================================*/

/** flags: a quick function only says where the App is to open; when its run()
 *  gave SG_APP_OK, the host opens the App's page */
#define SG_APP_QUICK_OPENS_PAGE     0x01u
/** flags: the App's settings are on its own page; after settings_page.open()
 *  the host opens it */
#define SG_APP_SETTINGS_ON_PAGE     0x02u

/** What an App adds to its descriptor since SDK 4. Everything is optional.
 *  New fields will stand at the end: use designated initialisers. */
typedef struct {
    uint32_t flags;
    /* App IDs it cannot work without, NULL-terminated. The Store says what is
     * missing and leads there; the App is offered only in an image that has
     * all of them. It stays active when one of them is switched off later. */
    const char *const *needs;
    /* Asked before the App is switched off or removed: the i18n key of what
     * the user has to know now (something goes on without this device), or
     * NULL. On the UI task. */
    const char *(*off_warning)(void *ctx);
    /* A lock that closes the profile has just begun, before anything of the
     * host goes: network, storage and keys are still there. The services hear
     * it in the order of the lock afterwards (svc_on_lock). On the UI task,
     * for a moment only: nothing that waits. */
    void (*closing)(void *ctx);
    /* GO is pressed on the App's page: is its hold the App's now? Instead of
     * SG_APP_PAGE_GO_HOLD, which claims it for the whole page. state: what
     * open() gave. */
    bool (*page_holds)(void *state, void *ctx);
    /* Is this a payload of the App's (the payload hook)? Asked right before
     * on_payload, on the same task. False: on_payload is not called, and if
     * the sender gave the payload a readable text, it stands in the chat. */
    bool (*payload_valid)(int slot, const uint8_t *data, size_t len, void *ctx);
    void *ctx;
} sg_app_more_t;

/* ======================================================================
 * the descriptor
 * ====================================================================*/

typedef struct sg_app_desc {
    uint16_t sdk_version;           /* SG_APP_SDK_VERSION */
    const char *id;                 /* "simplego.incognito", the catalog ID */
    const char *name_key;           /* i18n key, EN and DE */
    uint32_t version;               /* the App's version, shown in App info */
    uint8_t default_state;          /* sg_app_state_t */
    uint8_t deactivate_policy;      /* sg_app_deact_policy_t */
    const sg_service_desc_t *services; uint8_t n_services;
    const sg_hook_t *hooks;         uint8_t n_hooks;
    const sg_quickfn_t *quick;      uint8_t n_quick;
    const sg_pkg_proposal_t *packages; uint8_t n_packages;
    const char * const *conflicts;  /* App IDs it cannot run beside, NULL-terminated, or NULL */
    const char *conflict_reason_key;    /* the plain explanation */
    const char *remove_warning_key;     /* what Remove deletes */
    const sg_app_info_t *info;          /* what the Store says about it, or NULL */
    const sg_app_more_t *more;          /* SDK 4, or NULL */
} sg_app_desc_t;

#define SG_APP_COUNT_OF(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

#ifdef __cplusplus
}
#endif

#endif /* SG_APP_H */
