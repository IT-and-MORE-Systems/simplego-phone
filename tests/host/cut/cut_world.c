/**
 * SimpleGo - cut_world.c
 * Power cut test: relay, contact and the parts of the core that need a
 * network or a screen (cut_world.h). Everything that keeps a message is
 * the device's own source; what smp_tasks.c does around it for a delivery
 * is repeated here.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#define CUT_HARNESS
#include "cut_port.h"
#include "cut_world.h"

#include "sodium.h"
#include "sg_crypto.h"
#include "sg_entropy.h"
#include "sg_files.h"
#include "sg_outfile.h"
#include "sg_xftp.h"
#include "smp_agent.h"
#include "smp_chat_local.h"
#include "sg_card.h"
#include "smp_chat_rx.h"
#include "sg_app_payload_int.h"
#include "smp_contact_hs.h"
#include "smp_contacts.h"
#include "smp_handshake.h"
#include "smp_invite.h"
#include "smp_msg_act.h"
#include "smp_outbox.h"
#include "smp_peer.h"
#include "smp_ratchet.h"
#include "smp_rotation.h"
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_timed.h"
#include "pq_crypto_task.h"
#include "xftp_client.h"
#include "smp_own_msg.h"
#include "smp_typed.h"
#include "sg_stamp.h"
#include "reply_queue.h"
#include "sg_transport_core.h"

world_t *W, *W0;
contacts_db_t contacts_db;

/* ============================================================
 * Stand-ins: X448, the KEM, the handshake, the screen
 * ============================================================ */

bool x448_dh(const uint8_t *pub, const uint8_t *priv, uint8_t *out)
{
    for (int i = 0; i < 56; i++) out[i] = (uint8_t)(pub[i] ^ priv[i] ^ 0x5a);
    return true;
}
bool x448_generate_keypair(x448_keypair_t *kp)
{
    sg_entropy_fill(kp->private_key, 56);
    memcpy(kp->public_key, kp->private_key, 56);
    return true;
}
bool e2e_generate_params(e2e_params_t *p) { return x448_generate_keypair(&p->key1) && x448_generate_keypair(&p->key2); }

/* a KEM whose secret comes out right only with the right key */
esp_err_t pq_crypto_keygen(uint8_t *pk, uint8_t *sk, uint32_t t)
{
    (void)t;
    memset(pk, 0x11, SNTRUP761_PUBLICKEYBYTES);
    memset(sk, 0x22, SNTRUP761_SECRETKEYBYTES);
    sg_entropy_fill(sk, 32);
    memcpy(pk, sk, 32);
    return ESP_OK;
}
esp_err_t pq_crypto_enc(uint8_t *ct, uint8_t *ss, const uint8_t *pk, uint32_t t)
{
    (void)t;
    memset(ct, 0x33, SNTRUP761_CIPHERTEXTBYTES);
    sg_entropy_fill(ct, 32);
    return sg_hkdf_sha256(pk, 32, ct, 32, NULL, 0, ss, SNTRUP761_BYTES);
}
esp_err_t pq_crypto_dec(uint8_t *ss, const uint8_t *ct, const uint8_t *sk, uint32_t t)
{
    (void)t;
    return sg_hkdf_sha256(sk, 32, ct, 32, NULL, 0, ss, SNTRUP761_BYTES);
}
bool pq_crypto_get_precomputed(uint8_t *pk, uint8_t *sk) { (void)pk; (void)sk; return false; }
esp_err_t pq_crypto_precompute_keypair(void) { return ESP_OK; }

contact_hs_state_t contact_hs_get(int i) { (void)i; return CONTACT_HS_DONE; }
uint8_t contact_hs_flags(int i) { (void)i; return CONTACT_HS_RQ_SND_SECURE; }
const char *contact_hs_name(contact_hs_state_t s) { (void)s; return "done"; }
void handshake_set_active(uint8_t i) { (void)i; }
bool invite_keys_load(int i, e2e_params_t *p) { (void)i; (void)p; return false; }
bool invite_on_conn_info_reply(contact_t *c, int i, uint16_t v, const uint8_t *b, size_t n) { (void)c; (void)i; (void)v; (void)b; (void)n; return false; }
/* the contact list is the device's own (smp_contact_store.c), as sg_contact_* in simplego_core.c */
bool sg_contact_is_active(int i) { return i >= 0 && i < MAX_CONTACTS && (contacts_db.contacts[i].active || contact_unreadable(i)); }
int sg_contact_count(void) { int n = 0; for (int i = 0; i < MAX_CONTACTS; i++) n += sg_contact_is_active(i); return n; }
reply_queue_db_t *reply_queue_db;
void smp_clear_42d(int i);
void smp_clear_42d(int i) { (void)i; }
void sg_core_slot_freed(int i) { if (i >= 0 && i <= OTHER) W->gen[i]++; }
uint32_t sg_stamp_host_start, sg_stamp_host_runs;
bool smp_app_offline(void) { return W->offline; }
bool sg_profile_has_copies(void);
bool sg_profile_has_copies(void) { return !W->old_device; }

rotation_contact_state_t rotation_get_contact_state(int i) { (void)i; return 0; }
bool rotation_handle_qend(int i, const uint8_t *p, int n) { (void)i; (void)p; (void)n; return false; }
bool rotation_handle_qkey(int i, const uint8_t *p, int n) { (void)i; (void)p; (void)n; return false; }
bool rotation_is_active(void) { return false; }
void rotation_mark_qtest_received(int i) { (void)i; }
bool peer_switch_send_queue(int i, const uint8_t *p, size_t n) { (void)i; (void)p; (void)n; return false; }

void smp_app_wake(void) {}
int smp_get_active_contact(void) { return W->active; }
bool smp_history_show_new(int s) { (void)s; return true; }
void smp_request_load_history(int s) { (void)s; }
void smp_contact_problem(int i, uint8_t f, const struct smp_err_s *e) { (void)i; (void)f; (void)e; }
void smp_notify_ui_status(const char *t) { (void)t; }
void smp_notify_ui_contact(const char *t) { (void)t; }
void smp_notify_ui_connect_name(int i, const char *t) { (void)i; (void)t; }
void smp_notify_receipt_received(int c, uint64_t id) { (void)c; (void)id; }
void smp_notify_ui_message(const char *t, bool out, uint32_t s, int c) { (void)t; (void)out; (void)s; (void)c; W->notices++; }
void smp_notify_ui_delivery_status(uint32_t s, msg_delivery_status_t st, int c) { (void)s; (void)c; W->told_failed += st == MSG_STATUS_FAILED; }
void smp_register_msg_mapping(int c, uint32_t s, uint64_t id) { (void)c; (void)s; (void)id; }
bool smp_tasks_stopping(void) { return HE->stopping; }
int64_t sg_wall_now(void) { return env_wall(); }

void xftp_client_cancel_all(void) {}
void xftp_client_resume(void) {}
int xftp_download(const xftp_descr_t *d, const xftp_get_opts_t *o, const sg_xftp_sink_t *s, sg_xftp_stats_t *e) { (void)d; (void)o; (void)s; (void)e; return -1; }

app_rx_t app_payload_received(int slot, const char *id, const char *b, size_t n) { (void)slot; (void)b; (void)n; W->payloads++; return strcmp(id, "nobody.here") == 0 ? APP_RX_NOBODY : APP_RX_TAKEN; }

void sg_timed_boot_run(void)
{
    contact_delete_load();
    chat_local_finish();
    timed_run(sg_wall_now(), NULL);
}

/* ============================================================
 * The device sends: the real ratchet, then the relay takes it
 * ============================================================ */

static uint8_t *keep(const void *p, size_t n)
{
    if (W->mem_n + n > W->mem_cap) { printf("world memory\n"); exit(3); }
    uint8_t *q = W->mem + W->mem_n;
    memcpy(q, p, n);
    W->mem_n += n;
    return q;
}

#define DEV_PADDED 2900         /* a small message with the post-quantum header */

static peer_send_result_t dev_send(const char *tag, const uint8_t *body, size_t n)
{
    static uint8_t ct[20000];
    if (!W->relay_up || W->offline) return PEER_SEND_NO_CONNECTION;
    ratchet_set_active(SLOT);
    size_t out = 0;
    size_t pad = n + 2300 > DEV_PADDED ? n + 2300 : DEV_PADDED;
    if (ratchet_encrypt(body, n, ct, &out, pad) != 0) return PEER_SEND_FAILED;
    bool here;
    env_step(STEP_NET, &here);
    if (here && HE->mode == CUT_HALF) env_cut();        /* it never left */
    omsg_t *o = &W->o[W->on++];
    memset(o, 0, sizeof(*o));
    snprintf(o->tag, sizeof(o->tag), "%s", tag);
    o->ct = keep(ct, out);
    o->n = out;
    if (here) env_cut();                                /* the relay has it */
    return PEER_SEND_OK;
}

bool peer_send_receipt(contact_t *c, uint64_t id, const uint8_t *hash)
{
    (void)c; (void)hash;
    char tag[40], b[64];
    snprintf(tag, sizeof(tag), "receipt %llu", (unsigned long long)id);
    int n = snprintf(b, sizeof(b), "MxxxxxxxxV%s", tag);
    return dev_send(tag, (const uint8_t *)b, (size_t)n) == PEER_SEND_OK;
}
bool peer_send_raw_agent_msg(contact_t *c, const uint8_t *m, int n, const char *label)
{
    (void)c;
    return dev_send(label, m, (size_t)n) == PEER_SEND_OK;
}
bool peer_send_ratchet_key(contact_t *c, const uint8_t *e, int n, size_t o) { (void)c; (void)e; (void)n; (void)o; return false; }
peer_send_result_t peer_send_chat_json_as(contact_t *c, const char *json, size_t n, const char *id)
{
    if (c == &contacts_db.contacts[OTHER]) {
        if (!W->relay_up || W->offline) return PEER_SEND_NO_CONNECTION;
        snprintf(W->other[W->other_n++ % 8], sizeof(W->other[0]), "%s", id ? id : "");
        return PEER_SEND_OK;
    }
    char tag[40];
    snprintf(tag, sizeof(tag), "text %s", id ? id : "");
    return dev_send(tag, (const uint8_t *)json, n);
}

/* ============================================================
 * The contact
 * ============================================================ */

static ratchet_state_t s_mine;

static void other_in(void)
{
    ratchet_state_t *r = ratchet_get_state();
    s_mine = *r;
    memcpy(r, W->peer, sizeof(*r));
    HE->other_side = true;
}
static void other_out(void)
{
    ratchet_state_t *r = ratchet_get_state();
    memcpy(W->peer, r, sizeof(*r));
    *r = s_mine;
    HE->other_side = false;
}

static void say(const uint8_t *inner, size_t jl, size_t padded, int nids, const char *const *ids)
{
    static uint8_t body[20000], env[24000];
    rmsg_t *m = &W->q[W->qn++];
    memset(m, 0, sizeof(*m));
    m->snd_id = ++W->peer_snd;
    size_t p = 0;
    body[p++] = 'M';
    for (int i = 7; i >= 0; i--) body[p++] = (uint8_t)(m->snd_id >> (8 * i));
    body[p++] = 32;
    memset(&body[p], 0x7b, 32); p += 32;
    memcpy(&body[p], inner, jl); p += jl;
    size_t e = 2, out = 0;
    env[e++] = '_'; env[e++] = 0; env[e++] = 8; env[e++] = 'M';
    if (p + 2300 > padded) padded = p + 2300;
    other_in();
    int rc = ratchet_encrypt(body, p, &env[e], &out, padded);
    other_out();
    if (rc != 0) { printf("the contact cannot encrypt\n"); exit(3); }
    e += out;
    env[0] = (uint8_t)((e - 2) >> 8);
    env[1] = (uint8_t)(e - 2);
    sg_entropy_fill(m->rid, sizeof(m->rid));
    m->ts = 1798296400 + (int64_t)m->snd_id;        /* the relay took it an hour ago */
    m->env = keep(env, e);
    m->len = e;
    m->nids = nids;
    for (int i = 0; i < nids && i < IDS_MAX; i++) snprintf(m->ids[i], sizeof(m->ids[i]), "%s", ids[i]);
}

void peer_say(const char *json, size_t padded, int nids, const char *const *ids)
{
    static char b[20000];
    int n = snprintf(b, sizeof(b), "M%s", json);
    say((const uint8_t *)b, (size_t)n, padded, nids, ids);
}
void peer_raw(const uint8_t *inner, size_t n) { say(inner, n, 2900, 0, NULL); }

void peer_text(const char *id, const char *text)
{
    static char j[20000];
    snprintf(j, sizeof(j), "{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"%s\"}}}", id, text);
    peer_say(j, 2900, 1, &id);
}

void peer_read(void)
{
    static uint8_t hdr[4000], out[24000];
    static parsed_msg_header_t ph;
    for (int i = 0; i < W->on; i++) {
        omsg_t *o = &W->o[i];
        if (o->read) continue;
        o->read = true;
        other_in();
        const ratchet_state_t *r = ratchet_get_state();
        const uint8_t *eh = o->ct + 2;
        size_t ehl = ((size_t)o->ct[0] << 8) | o->ct[1], bl = ((size_t)eh[34] << 8) | eh[35], ol = 0;
        int mode = -1, rc = -100;
        if (sg_aes256gcm_decrypt(r->header_key_recv, eh + 2, 16, r->assoc_data, 112, eh + 36, bl, eh + 18, hdr) == 0) mode = RATCHET_MODE_SAME;
        else if (sg_aes256gcm_decrypt(r->next_header_key_recv, eh + 2, 16, r->assoc_data, 112, eh + 36, bl, eh + 18, hdr) == 0) mode = RATCHET_MODE_ADVANCE;
        if (mode >= 0 && pq_header_deserialize(hdr, bl, &ph) == 0) {
            ratchet_set_recv_pq(&ph);
            rc = ratchet_decrypt_body((ratchet_decrypt_mode_t)mode, ph.dh_public, ph.pn, ph.ns, eh, ehl, eh + ehl,
                                      eh + ehl + 16, o->n - 2 - ehl - 16, out, &ol);
        }
        ratchet_commit();
        other_out();
        if (rc != 0) {
            W->peer_bad = true;
            if (HE->verbose) printf("    contact: \"%s\" does not decrypt (%d, mode %d)\n", o->tag, rc, mode);
        }
    }
}

/* ============================================================
 * The relay
 * ============================================================ */

bool relay_empty(void) { return W->qh >= W->qn; }

/* one delivery; true: the device acknowledges it (smp_tasks.c) */
static bool dev_receive(const rmsg_t *m)
{
    ratchet_set_active(SLOT);
    bool fast = false;
    smp_rx_meta_t rx = { .ts = m->ts, .relay_id_len = sizeof(m->rid) };
    memcpy(rx.relay_id, m->rid, sizeof(m->rid));
    return smp_agent_process_message(m->env, m->len, &contacts_db.contacts[SLOT], &rx, &fast) != SMP_AGENT_KEEP;
}

void relay_pump(void)
{
    /* the queue of a contact that cannot be read is not subscribed */
    while (!relay_empty() && contacts_db.contacts[SLOT].active) {
        rmsg_t *m = &W->q[W->qh];
        if (!dev_receive(m)) {
            if (++m->tries >= 4) return;        /* refused again and again: it stays */
            continue;
        }
        bool here;
        env_step(STEP_NET, &here);
        if (here && HE->mode == CUT_HALF) env_cut();
        m->acked = true;
        W->qh++;
        if (here) env_cut();
    }
}

/* ============================================================
 * The device's own messages
 * ============================================================ */

static void own_start(void) { own_msg_start(); typed_start(); }
uint64_t handshake_get_last_msg_id(void) { return 0; }

/* the page of a contact that cannot be read has no field to type in */
bool user_types(const char *text) { return simplego_core_send_msg(-1, text, ++W->seq, NULL, false) == SG_SEND_OK; }
void user_text(const char *text)
{
    if (contact_unreadable(SLOT) || !user_types(text)) return;
    typed_step(0);
    typed_app(W->offline);
}

bool user_file(uint32_t item, char id[17])
{
    sg_send_info_t in;
    return sg_files_send_prepare(item, false, HE->now, &in) == SG_FILES_OK &&
           sg_outfile_submit(SLOT, item, &in, true, 0, id) == 0;
}

/* ---- a file the contact sends, and its way into the Vault ---- */

static const char B64A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
static void b64u(char **o, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = ((uint32_t)d[i] << 16) | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        *(*o)++ = B64A[v >> 18];
        *(*o)++ = B64A[(v >> 12) & 63];
        *(*o)++ = i + 1 < n ? B64A[(v >> 6) & 63] : '=';
        *(*o)++ = i + 2 < n ? B64A[v & 63] : '=';
    }
}
/* an XFTP description of one chunk of 64 KB, its line ends escaped for JSON */
void descr_json(char *o)
{
    uint8_t k[64];
    for (int i = 0; i < 64; i++) k[i] = (uint8_t)(i * 7 + 1);
    uint8_t p8[48];
    memcpy(p8, "\x30\x2e\x02\x01\x00\x30\x05\x06\x03\x2b\x65\x70\x04\x22\x04\x20", 16);
    memcpy(p8 + 16, k, 32);
    o += sprintf(o, "chunkSize: 64kb\\ndigest: "); b64u(&o, k, 64);
    o += sprintf(o, "\\nkey: "); b64u(&o, k, 32);
    o += sprintf(o, "\\nnonce: "); b64u(&o, k, 24);
    o += sprintf(o, "\\nparty: recipient\\nreplicas:\\n- chunks:\\n  - 1:"); b64u(&o, k, 24);
    *o++ = ':'; b64u(&o, p8, 48);
    *o++ = ':'; b64u(&o, k + 8, 32);
    o += sprintf(o, "\\n  server: xftp://"); b64u(&o, k, 32);
    o += sprintf(o, "@a.example:443\\nsize: 64kb\\n");
}
void file_msg(const char *id, const char *name)
{
    static char d[2000], j[3000];
    descr_json(d);
    snprintf(j, sizeof(j), "{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"file\",\"text\":\"\"},"
             "\"file\":{\"fileName\":\"%s\",\"fileSize\":9000,\"fileDescr\":{\"fileDescrText\":\"%s\",\"fileDescrPartNo\":0,\"fileDescrComplete\":true}}}}",
             id, name, d);
    peer_say(j, 6000, 1, &id);
}
void file_bytes(uint8_t *b, uint8_t v) { for (int i = 0; i < 9000; i++) b[i] = (uint8_t)(v + i * 3); }

int download(const char *id, uint8_t v)
{
    sg_files_dl_t *dl = NULL;
    sg_xftp_sink_t s;
    if (sg_files_download_begin(SLOT, id, "Contact", &dl, &s) != SG_FILES_OK) return -1;
    static uint8_t b[9000];
    file_bytes(b, v);
    int rc = s.begin(s.ctx, 9000, "x");
    if (rc == 0) rc = s.write(s.ctx, b, 5000);
    if (rc == 0) rc = s.write(s.ctx, b + 5000, 4000);
    if (rc == 0) rc = s.commit(s.ctx);
    if (rc != 0) s.abort(s.ctx);
    sg_files_download_end(dl);
    return rc;
}

/* the file server: what a file is made of reaches it */
const sg_transport_t *sg_core_net(void) { return NULL; }
uint32_t sg_core_slot_generation(int s) { return s >= 0 && s <= OTHER ? W->gen[s] : 0; }
sg_transport_mode_t simplego_core_transport_mode(void) { return SG_TRANSPORT_DIRECT; }
const char *sg_xftp_strerror(int rc) { (void)rc; return "file error"; }
void smp_notify_file_out(int s, const char *id) { (void)s; (void)id; }
peer_send_result_t peer_send_chat_json(contact_t *c, const char *j, size_t n) { (void)c; (void)j; (void)n; W->file_msgs++; return PEER_SEND_OK; }
static int up_write(void *ctx, const uint8_t *b, size_t n)
{
    (void)ctx;
    if (n && !W->up_size) W->up_first = b[0];
    W->up_size += n;
    return 0;
}
int xftp_upload(const xftp_put_src_t *s, const xftp_put_opts_t *o, xftp_put_result_t *r)
{
    (void)o;
    sg_meta_out_t out = { .write = up_write };
    W->up_size = 0;
    if (W->up_pull) {
        W->up_pull = false;
        return SG_XFTP_ERR_IO;
    }
    if (s->produce(s->ctx, &out) != 0) return SG_XFTP_ERR_IO;
    W->ups++;
    r->descr = cut_malloc(8);
    strcpy(r->descr, "descr");
    r->descr_len = 5;
    return SG_XFTP_OK;
}
void xftp_put_free(xftp_put_result_t *r) { cut_free(r->descr); r->descr = NULL; }

void user_reads(void)
{
    history_message_t *b = cut_malloc(HISTORY_MAX_LOAD * sizeof(*b));
    int n = 0;
    if (smp_history_load_recent(SLOT, b, HISTORY_MAX_LOAD, &n) == ESP_OK && n > 0) {
        own_msg_check(SLOT, b, n);
        smp_history_mark_read(SLOT);
        timed_read(SLOT, sg_wall_now());
    }
    cut_free(b);
}

/* smp_tasks.c, app_card() */
static void app_card(void)
{
    if (card_tick(true) != CARD_BACK) return;
    own_msg_lines();
    outbox_connected();
    sg_outfile_card_back();
    if (W->q[W->qh].tries) W->q[W->qh].tries = 0;       /* the relay is asked again */
}

void app_turn(void)
{
    if (HE->tells) app_card();
    smp_history_process_pending();
    chat_local_process();
    contact_delete_pending();
    timed_scan();
    timed_run(sg_wall_now(), NULL);
    sg_outfile_clock();
    own_msg_clock();
    sg_files_clock();
    typed_app(W->offline);
    outbox_connected();
    outbox_flush(W->offline);
    sg_outfile_app_work(W->offline);
    sg_outfile_work();
}

void app_settle(void)
{
    for (int i = 0; i < 40; i++) {
        app_turn();
        if (!W->offline && outbox_count(SLOT) == 0) break;
    }
}

int outbox_waiting(void) { return outbox_count(SLOT); }

/* ============================================================
 * Start, and back to before the step under test
 * ============================================================ */

void world_boot(void)
{
    env_boot();
    sg_stamp_host_start = HE->starts * 77;
    smp_storage_init();
    contacts_db = (contacts_db_t){ 0 };
    contacts_init_psram();
    load_contacts_from_nvs();
    ratchet_multi_init();
    chat_rx_init();
    sg_files_open();
    sg_chat_summaries_load();
    own_start();
    sg_outfile_load();
    smp_history_init();
    own_msg_lines();
}

void world_new(void)
{
    if (!W) {
        W = calloc(1, sizeof(*W));
        W0 = calloc(1, sizeof(*W0));
        W->mem_cap = 16u << 20;
        W->mem = malloc(W->mem_cap);
        if (sizeof(ratchet_state_t) > sizeof(W->peer)) { printf("peer state\n"); exit(3); }
        env_statics_keep();
    }
    uint8_t *mem = W->mem;
    size_t cap = W->mem_cap;
    memset(W, 0, sizeof(*W));
    W->mem = mem;
    W->mem_cap = cap;
    W->relay_up = true;
    W->active = SLOT;
    HE->unset = false;
    HE->wrong = 0;
    HE->rng = 12345;
    HE->now = 1798300000;
    HE->stopping = false;
    HE->no_card = HE->card_gone = HE->tells = HE->lost = false;
    memset(HE->bad_sec, 0, sizeof(HE->bad_sec));
    env_format();
    world_boot();
    contacts_db.contacts[SLOT].active = 1;
    contacts_db.num_contacts = 1;
    snprintf(contacts_db.contacts[SLOT].name, 32, "Contact");
    save_contacts_to_nvs();

    x448_keypair_t s1, s2, r1, r2, dhrs;
    x448_generate_keypair(&s1); x448_generate_keypair(&s2);
    x448_generate_keypair(&r1); x448_generate_keypair(&r2);
    x448_generate_keypair(&dhrs);
    ratchet_set_active(SLOT);
    ratchet_reset();
    ratchet_x3dh_receiver(s1.public_key, s2.public_key, &r1, &r2);
    ratchet_init_receiver(&r2);
    pq_nvs_reset(SLOT);
    other_in();
    ratchet_reset();
    ratchet_x3dh_sender(r1.public_key, r2.public_key, &s1, &s2);
    ratchet_init_sender(r2.public_key, &dhrs);
    other_out();
    /* a few turns, until both sides use the post-quantum keys */
    for (int i = 0; i < 3; i++) {
        peer_say("{\"v\":\"1-16\",\"event\":\"x.ok\",\"params\":{}}", 2900, 0, NULL);
        relay_pump();
        dev_send("turn", (const uint8_t *)"Mturn", 5);
        peer_read();
    }
    if (W->peer_bad) { printf("the two ratchets do not talk\n"); exit(3); }
    W->on = 0;
    W->qn = W->qh = 0;
}

void world_base(void)
{
    env_base();
    *W0 = *W;
}

void world_rollback(void)
{
    HE->mode = CUT_NONE;
    HE->armed = false;
    HE->stopping = false;
    HE->no_card = HE->card_gone = false;
    memset(HE->bad_sec, 0, sizeof(HE->bad_sec));
    env_unread(RD_GOOD, NULL, false);
    env_rollback();
    *W = *W0;
    HE->unset = false;
    HE->wrong = 0;
    HE->rng = 777;
    HE->now = 1798300000;
}

/* ============================================================
 * The chat as the user sees it
 * ============================================================ */

static uint64_t hash_of(const char *t)
{
    uint64_t h = 1469598103934665603ull;
    for (; *t; t++) h = (h ^ (uint8_t)*t) * 1099511628211ull;
    return h;
}

void snap_take(snap_t *s)
{
    memset(s, 0, sizeof(*s));
    history_message_t *b = cut_malloc(HISTORY_MAX_LOAD * sizeof(*b));
    int n = 0;
    s->open = smp_history_load_recent(SLOT, b, HISTORY_MAX_LOAD, &n) == ESP_OK;
    smp_history_get_counts(SLOT, &s->total, NULL);
    s->n = s->open ? n : 0;
    for (int i = 0; i < s->n; i++) {
        line_t *l = &s->l[i];
        const history_message_t *m = &b[i];
        snprintf(l->id, sizeof(l->id), "%s", m->msg_id);
        l->dir = m->direction;
        l->st = m->delivery_status;
        l->flags = m->flags;
        memcpy(l->re, m->reactions, sizeof(l->re));
        memcpy(l->own, m->own_reactions, sizeof(l->own));
        l->ttl = m->ttl;
        l->ts = m->timestamp;
        l->hash = hash_of(m->text);
        snprintf(l->head, sizeof(l->head), "%s", m->text);
        if (!l->id[0]) snprintf(l->id, sizeof(l->id), "?%.20s", m->text);
    }
    cut_free(b);
}

int snap_find(const snap_t *s, const char *id, int from)
{
    for (int i = from; i < s->n; i++) if (strcmp(s->l[i].id, id) == 0) return i;
    return -1;
}

void snap_print(const char *t, const snap_t *s)
{
    printf("  %s: %s, %d line(s) of %u\n", t, s->open ? "opens" : "DOES NOT OPEN", s->n, s->total);
    for (int i = 0; i < s->n; i++) {
        const line_t *l = &s->l[i];
        printf("    %-20s %s st %u fl %02x re '%s' own '%s' ttl %d ts %lld \"%s\"\n", l->id, l->dir ? "in " : "out", l->st, l->flags,
               l->re, l->own, (int)l->ttl, (long long)l->ts, l->head);
    }
}

/* what a restart would load is what the device works with now */
bool ratchet_same_as_stored(char *why, size_t cap)
{
    ratchet_set_active(SLOT);
    ratchet_state_t *r = ratchet_get_state();
    ratchet_state_t now = *r;
    ratchet_wipe_slot(SLOT);
    ratchet_set_active(SLOT);
    ratchet_state_t st = *r;
    const pq_kem_state_t *a = &now.pq, *b = &st.pq;
    const char *w = NULL;
    if (!st.initialized) w = "nothing stored";
    else if (memcmp(&now, &st, offsetof(ratchet_state_t, pq)) != 0) w = "classical part";
    else if (a->pq_active != b->pq_active || a->pq_kem_state != b->pq_kem_state || a->pq_user_disabled != b->pq_user_disabled) w = "KEM flags";
    else if (a->own_kem_valid != b->own_kem_valid || (a->own_kem_valid && (memcmp(a->own_kem_pk, b->own_kem_pk, sizeof(a->own_kem_pk)) || memcmp(a->own_kem_sk, b->own_kem_sk, sizeof(a->own_kem_sk))))) w = "own KEM key";
    else if (a->peer_kem_valid != b->peer_kem_valid || (a->peer_kem_valid && memcmp(a->peer_kem_pk, b->peer_kem_pk, sizeof(a->peer_kem_pk)))) w = "the contact's KEM key";
    else if (a->pending_ct_valid != b->pending_ct_valid || (a->pending_ct_valid && memcmp(a->pending_ct, b->pending_ct, sizeof(a->pending_ct)))) w = "pending ciphertext";
    else if (a->pending_ss_valid != b->pending_ss_valid || (a->pending_ss_valid && memcmp(a->pending_ss, b->pending_ss, sizeof(a->pending_ss)))) w = "pending secret";
    if (w) snprintf(why, cap, "%s", w);
    return w == NULL;
}
