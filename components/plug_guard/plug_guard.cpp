// ============================================================================
// Minuterie et protections des prises (voir plug_guard.h)
// ============================================================================

#include "plug_guard.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "device_data.h"
#include "zigate_devices.h"
#include "zigate_driver.h"
#include "ip_devices.h"
#include "notifications.h"
#include "delestage.h"

static const char *TAG = "PLUG_GUARD";

#define PG_PATH        "/littlefs/config/plugguard.json"
#define PG_TMP         "/littlefs/config/plugguard.tmp"
#define PG_MAX_MIN     1440          // 24 h
#define PG_MAX_W       25000
#define PG_MAX_S       300
#define PG_RETRY_S     20            // commande sans effet : renvoi apres 20 s
#define PG_RETRIES     3

typedef struct {
    uint64_t ieee;
    bool     off_on, on_on, pwr_on, notify;
    uint16_t off_min, on_min, max_w, max_s;
} pg_cfg_t;

typedef struct {
    int8_t   state;          // -1 inconnu, 0 eteinte, 1 allumee
    int64_t  since_us;       // dernier changement d'etat vu (ou premier releve)
    int64_t  above_us;       // puissance au-dela du seuil depuis (0 : non)
    bool     tripped;        // coupee par la protection : pas de rallumage auto
    int8_t   cmd;            // commande en attente d'effet (-1 : aucune)
    int64_t  cmd_us;
    uint8_t  tries;
} pg_rt_t;

// Tableaux statiques : .bss en PSRAM (main/psram_bss.lf)
static pg_cfg_t s_cfg[PLUG_GUARD_MAX];
static pg_rt_t  s_rt[PLUG_GUARD_MAX];
static int      s_n;
static SemaphoreHandle_t s_mx;
static volatile bool s_trip_dirty;  // "tripped" a ecrire (plug_guard_flush)

static void lock(void)   { if (s_mx) xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { if (s_mx) xSemaphoreGive(s_mx); }
static int64_t now_us(void) { return esp_timer_get_time(); }

static int find(uint64_t ieee)
{
    for (int i = 0; i < s_n; i++) if (s_cfg[i].ieee == ieee) return i;
    return -1;
}

static void rt_reset(pg_rt_t *r)
{
    memset(r, 0, sizeof(*r));
    r->state = -1;
    r->cmd = -1;
}

// ----------------------------------------------------------------------------
// Prise : etat, puissance, commande, nom (memes chemins que le delestage)
// ----------------------------------------------------------------------------

static int read_state(uint64_t ieee)
{
    char v[16] = "";
    if (device_data_get_value(ieee, 0x0006, 0x0000, v, sizeof(v)) != ESP_OK || !v[0]) return -1;
    return strtol(v, NULL, 16) != 0 ? 1 : 0;
}

static long read_power_w(uint64_t ieee)
{
    const devdata_attr_t *a = device_data_get_attr(ieee, 0x0B04, 0x050B);
    int64_t v;
    if (!a || !a->value[0] || !device_data_hex_to_int64(a->value, a->type, 0x0B04, 0x050B, &v)) return -1;
    return lround((double)v * device_data_get_coefficient(ieee, 0x0B04, 0x050B));
}

static bool send_onoff(uint64_t ieee, bool on)
{
    if (ip_devices_is_ip(ieee)) return ip_devices_send_onoff(ieee, on) == ESP_OK;
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (!d) return false;
    return zigate_send_onoff(d->short_addr, zigate_device_cluster_ep(d, 0x0006), on ? 1 : 0) == ESP_OK;
}

static void plug_name(uint64_t ieee, char *out, size_t len)
{
    out[0] = '\0';
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (d) { strlcpy(out, d->alias[0] ? d->alias : d->model, len); return; }
    const device_data_t *dd = device_data_find(ieee);
    ipdev_info_t ip;
    if (dd && dd->info.alias[0]) strlcpy(out, dd->info.alias, len);
    else if (ip_devices_find(ieee, &ip)) strlcpy(out, ip.model, len);
    if (!out[0]) snprintf(out, len, "%016llX", (unsigned long long)ieee);
}

static bool plug_known(uint64_t ieee)
{
    return zigate_devices_find_by_ieee(ieee) || ip_devices_is_ip(ieee);
}

// ----------------------------------------------------------------------------
// Fichier
// ----------------------------------------------------------------------------

static void save_locked(void)
{
    cJSON *arr = cJSON_CreateArray();
    char id[20];
    for (int i = 0; i < s_n; i++) {
        const pg_cfg_t *c = &s_cfg[i];
        cJSON *o = cJSON_CreateObject();
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)c->ieee);
        cJSON_AddStringToObject(o, "ieee", id);
        cJSON_AddBoolToObject(o, "offOn", c->off_on);
        cJSON_AddNumberToObject(o, "offMin", c->off_min);
        cJSON_AddBoolToObject(o, "onOn", c->on_on);
        cJSON_AddNumberToObject(o, "onMin", c->on_min);
        cJSON_AddBoolToObject(o, "pwrOn", c->pwr_on);
        cJSON_AddNumberToObject(o, "maxW", c->max_w);
        cJSON_AddNumberToObject(o, "maxS", c->max_s);
        cJSON_AddBoolToObject(o, "notify", c->notify);
        // Coupee par la protection : pas de rallumage automatique, meme apres
        // un redemarrage de la box (etat d'execution garde dans le fichier)
        if (s_rt[i].tripped) cJSON_AddBoolToObject(o, "tripped", true);
        cJSON_AddItemToArray(arr, o);
    }
    s_trip_dirty = false;
    char *txt = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!txt) return;
    FILE *f = fopen(PG_TMP, "w");
    bool ok = f && fputs(txt, f) >= 0;
    if (f) ok = (fclose(f) == 0) && ok;
    cJSON_free(txt);
    if (ok) {
        unlink(PG_PATH);
        ok = rename(PG_TMP, PG_PATH) == 0;
    }
    if (!ok) ESP_LOGE(TAG, "Ecriture de %s impossible", PG_PATH);
}

static long jnum(const cJSON *o, const char *k, long def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? (long)v->valuedouble : def;
}

static bool jbool(const cJSON *o, const char *k)
{
    return cJSON_IsTrue(cJSON_GetObjectItem(o, k));
}

static long clampl(long v, long lo, long hi) { return v < lo ? lo : v > hi ? hi : v; }

/** Reglages depuis un objet JSON (bornes appliquees). */
static void cfg_from_json(pg_cfg_t *c, const cJSON *o)
{
    c->off_on  = jbool(o, "offOn");
    c->off_min = (uint16_t)clampl(jnum(o, "offMin", 30), 1, PG_MAX_MIN);
    c->on_on   = jbool(o, "onOn");
    c->on_min  = (uint16_t)clampl(jnum(o, "onMin", 1), 1, PG_MAX_MIN);
    c->pwr_on  = jbool(o, "pwrOn");
    c->max_w   = (uint16_t)clampl(jnum(o, "maxW", 2500), 1, PG_MAX_W);
    c->max_s   = (uint16_t)clampl(jnum(o, "maxS", 10), 1, PG_MAX_S);
    c->notify  = jbool(o, "notify");
}

static void load(void)
{
    FILE *f = fopen(PG_PATH, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *txt = (sz > 0 && sz < 16384) ? (char *)heap_caps_calloc(1, (size_t)sz + 1, MALLOC_CAP_SPIRAM) : NULL;
    if (txt && fread(txt, 1, (size_t)sz, f) != (size_t)sz) { free(txt); txt = NULL; }
    fclose(f);
    if (!txt) return;
    cJSON *arr = cJSON_Parse(txt);
    free(txt);
    const cJSON *o;
    cJSON_ArrayForEach(o, arr) {
        if (s_n >= PLUG_GUARD_MAX) break;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(o, "ieee"));
        uint64_t ieee = id ? strtoull(id, NULL, 16) : 0;
        if (!ieee || find(ieee) >= 0) continue;
        pg_cfg_t *c = &s_cfg[s_n];
        memset(c, 0, sizeof(*c));
        c->ieee = ieee;
        cfg_from_json(c, o);
        rt_reset(&s_rt[s_n]);
        s_rt[s_n].tripped = jbool(o, "tripped");
        s_n++;
    }
    cJSON_Delete(arr);
    ESP_LOGI(TAG, "%d prise(s) suivie(s)", s_n);
}

// ----------------------------------------------------------------------------
// Tache : une passe par seconde
// ----------------------------------------------------------------------------

static void command(int i, bool on, const char *why)
{
    pg_rt_t *r = &s_rt[i];
    char name[48];
    plug_name(s_cfg[i].ieee, name, sizeof(name));
    bool ok = send_onoff(s_cfg[i].ieee, on);
    ESP_LOGI(TAG, "%s : %s (%s)%s", name, on ? "allumage" : "extinction", why, ok ? "" : " - envoi refuse");
    if (r->cmd != (on ? 1 : 0)) r->tries = 0;
    r->cmd = on ? 1 : 0;
    r->cmd_us = now_us();
    r->tries++;
}

static void step(int i, int64_t now)
{
    const pg_cfg_t *c = &s_cfg[i];
    pg_rt_t *r = &s_rt[i];
    if (!plug_known(c->ieee)) return;
    int st = read_state(c->ieee);
    if (st < 0) return;
    if (st != r->state) {
        // Changement vu (ou premier releve) : comptes a rebours relances
        if (r->state >= 0 || r->since_us == 0) r->since_us = now;
        if (st == 1 && r->tripped) {               // rallumee : la protection repart
            r->tripped = false;
            s_trip_dirty = true;
        }
        r->above_us = 0;
        r->state = (int8_t)st;
    }
    if (r->cmd >= 0) {
        if (r->cmd == st) {
            r->cmd = -1;                            // commande suivie d'effet
        } else if (now - r->cmd_us >= (int64_t)PG_RETRY_S * 1000000) {
            if (r->tries < PG_RETRIES) {
                command(i, r->cmd == 1, "renvoi");
            } else {
                // Abandon (prise injoignable) : etat de la prise retenu et
                // compte a rebours relance, sinon la commande repartait a la
                // passe suivante, sans fin
                r->cmd = -1;
                r->since_us = now;
            }
        }
        return;
    }
    int64_t held = now - r->since_us;
    if (st == 1) {
        // Protection de puissance
        if (c->pwr_on) {
            long w = read_power_w(c->ieee);
            if (w > (long)c->max_w) {
                if (!r->above_us) r->above_us = now;
                if (now - r->above_us >= (int64_t)c->max_s * 1000000) {
                    r->tripped = true;
                    s_trip_dirty = true;
                    r->above_us = 0;
                    command(i, false, "protection de puissance");
                    if (c->notify) {
                        char name[48], msg[160];
                        plug_name(c->ieee, name, sizeof(name));
                        snprintf(msg, sizeof(msg), "%s coup\xC3\xA9" "e : %ld W, au-del\xC3\xA0 de %u W pendant %u s",
                                 name, w, (unsigned)c->max_w, (unsigned)c->max_s);
                        notifications_add_alert("\xE2\x9A\xA1" "Prise coup\xC3\xA9" "e", msg, NOTIF_WARNING,
                                                "plug_guard", (float)w, (float)c->max_w);
                    }
                    return;
                }
            } else if (w >= 0) {
                r->above_us = 0;
            }
        }
        if (c->off_on && held >= (int64_t)c->off_min * 60 * 1000000) command(i, false, "arr\xC3\xAAt automatique");
    } else if (c->on_on && !r->tripped) {
        // Coupee par un palier de delestage : pas de rallumage, et le compte a
        // rebours ne repart qu'une fois la prise rendue par le delestage
        if (delestage_holds_plug(c->ieee)) r->since_us = now;
        else if (held >= (int64_t)c->on_min * 60 * 1000000) command(i, true, "rallumage automatique");
    }
}

static void pg_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        int64_t now = now_us();
        lock();
        for (int i = 0; i < s_n; i++) step(i, now);
        unlock();
    }
}

esp_err_t plug_guard_init(void)
{
    if (s_mx) return ESP_OK;
    s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    load();
    // Pile en PSRAM : la tache n'ecrit jamais en flash (commandes en file,
    // notification non bloquante ; le fichier s'ecrit depuis le serveur web)
    if (xTaskCreatePinnedToCoreWithCaps(pg_task, "plug_guard", 3584, NULL, 3, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "Tache impossible a creer");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

// ----------------------------------------------------------------------------
// API
// ----------------------------------------------------------------------------

/** Secondes restantes d'un compte a rebours, -1 si aucun. */
static long remaining_s(const pg_cfg_t *c, const pg_rt_t *r, bool off, int64_t now)
{
    if (r->state < 0 || r->cmd >= 0) return -1;
    if (off ? !(c->off_on && r->state == 1) : !(c->on_on && r->state == 0 && !r->tripped)) return -1;
    int64_t total = (int64_t)(off ? c->off_min : c->on_min) * 60 * 1000000;
    int64_t left = total - (now - r->since_us);
    return left > 0 ? (long)((left + 999999) / 1000000) : 0;
}

char *plug_guard_device_json(uint64_t ieee)
{
    cJSON *doc = cJSON_CreateObject();
    int64_t now = now_us();
    lock();
    int i = find(ieee);
    if (i >= 0) {
        const pg_cfg_t *c = &s_cfg[i];
        cJSON *o = cJSON_AddObjectToObject(doc, "cfg");
        cJSON_AddBoolToObject(o, "offOn", c->off_on);
        cJSON_AddNumberToObject(o, "offMin", c->off_min);
        cJSON_AddBoolToObject(o, "onOn", c->on_on);
        cJSON_AddNumberToObject(o, "onMin", c->on_min);
        cJSON_AddBoolToObject(o, "pwrOn", c->pwr_on);
        cJSON_AddNumberToObject(o, "maxW", c->max_w);
        cJSON_AddNumberToObject(o, "maxS", c->max_s);
        cJSON_AddBoolToObject(o, "notify", c->notify);
        cJSON_AddNumberToObject(doc, "offIn", remaining_s(c, &s_rt[i], true, now));
        cJSON_AddNumberToObject(doc, "onIn", remaining_s(c, &s_rt[i], false, now));
        cJSON_AddBoolToObject(doc, "tripped", s_rt[i].tripped);
    } else {
        cJSON_AddNullToObject(doc, "cfg");
        cJSON_AddNumberToObject(doc, "offIn", -1);
        cJSON_AddNumberToObject(doc, "onIn", -1);
        cJSON_AddBoolToObject(doc, "tripped", false);
    }
    unlock();
    cJSON_AddNumberToObject(doc, "state", read_state(ieee));
    cJSON_AddNumberToObject(doc, "power", read_power_w(ieee));
    bool zb = zigate_devices_find_by_ieee(ieee) != NULL && !ip_devices_is_ip(ieee);
    cJSON_AddBoolToObject(doc, "zigbee", zb);
    char v[16] = "";
    long su = -1;
    if (zb && device_data_get_value(ieee, 0x0006, 0x4003, v, sizeof(v)) == ESP_OK && v[0]) su = strtol(v, NULL, 16);
    cJSON_AddNumberToObject(doc, "startup", su);
    char *out = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    return out;
}

char *plug_guard_status_json(void)
{
    cJSON *doc = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(doc, "plugs");
    int64_t now = now_us();
    char id[20];
    lock();
    for (int i = 0; i < s_n; i++) {
        long off = remaining_s(&s_cfg[i], &s_rt[i], true, now);
        long on = remaining_s(&s_cfg[i], &s_rt[i], false, now);
        if (off < 0 && on < 0 && !s_rt[i].tripped) continue;
        cJSON *o = cJSON_CreateObject();
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)s_cfg[i].ieee);
        cJSON_AddStringToObject(o, "ieee", id);
        cJSON_AddNumberToObject(o, "offIn", off);
        cJSON_AddNumberToObject(o, "onIn", on);
        cJSON_AddBoolToObject(o, "tripped", s_rt[i].tripped);
        cJSON_AddItemToArray(arr, o);
    }
    unlock();
    char *out = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    return out;
}

esp_err_t plug_guard_save(uint64_t ieee, const cJSON *cfg, char *msg, size_t msg_len)
{
    if (!ieee || !cJSON_IsObject(cfg)) { snprintf(msg, msg_len, "R\xC3\xA9glages invalides"); return ESP_ERR_INVALID_ARG; }
    if (!plug_known(ieee)) { snprintf(msg, msg_len, "Appareil inconnu"); return ESP_ERR_INVALID_ARG; }
    pg_cfg_t c = {};
    c.ieee = ieee;
    cfg_from_json(&c, cfg);
    bool any = c.off_on || c.on_on || c.pwr_on;
    lock();
    int i = find(ieee);
    if (!any) {
        if (i >= 0) {
            s_cfg[i] = s_cfg[s_n - 1];
            s_rt[i] = s_rt[s_n - 1];
            s_n--;
            save_locked();
        }
        unlock();
        return ESP_OK;
    }
    if (i < 0) {
        if (s_n >= PLUG_GUARD_MAX) {
            unlock();
            snprintf(msg, msg_len, "%d prises suivies au plus", PLUG_GUARD_MAX);
            return ESP_ERR_INVALID_ARG;
        }
        i = s_n++;
        rt_reset(&s_rt[i]);
    }
    s_cfg[i] = c;
    save_locked();
    unlock();
    ESP_LOGI(TAG, "%016llX : arret %s %u min, rallumage %s %u min, puissance %s %u W / %u s",
             (unsigned long long)ieee, c.off_on ? "oui" : "non", c.off_min, c.on_on ? "oui" : "non", c.on_min,
             c.pwr_on ? "oui" : "non", c.max_w, c.max_s);
    return ESP_OK;
}

void plug_guard_flush(void)
{
    if (!s_trip_dirty || !s_mx) return;
    lock();
    save_locked();
    unlock();
}

void plug_guard_forget(uint64_t ieee)
{
    lock();
    int i = find(ieee);
    if (i >= 0) {
        s_cfg[i] = s_cfg[s_n - 1];
        s_rt[i] = s_rt[s_n - 1];
        s_n--;
        save_locked();
    }
    unlock();
}

static const zigate_device_t *zb_plug(uint64_t ieee)
{
    if (ip_devices_is_ip(ieee)) return NULL;
    return zigate_devices_find_by_ieee(ieee);
}

esp_err_t plug_guard_startup_read(uint64_t ieee)
{
    const zigate_device_t *d = zb_plug(ieee);
    if (!d) return ESP_ERR_NOT_FOUND;
    return zigate_read_attribute_mfr(d->short_addr, zigate_device_cluster_ep(d, 0x0006), 0x0006, 0x4003, 0);
}

esp_err_t plug_guard_startup_write(uint64_t ieee, int value)
{
    if (value != 0 && value != 1 && value != 2 && value != 255) return ESP_ERR_INVALID_ARG;
    const zigate_device_t *d = zb_plug(ieee);
    if (!d) return ESP_ERR_NOT_FOUND;
    uint8_t b = (uint8_t)value;
    esp_err_t e = zigate_write_attribute_mfr(d->short_addr, zigate_device_cluster_ep(d, 0x0006), 0x0006, 0x4003,
                                             0x30 /* enum8 */, &b, 1, 0);
    if (e == ESP_OK) ESP_LOGI(TAG, "%016llX : StartUpOnOff = %d", (unsigned long long)ieee, value);
    return e;
}
