// ============================================================================
// Delestage par paliers - voir delestage.h
// ============================================================================

#include "delestage.h"
#include "zigate_devices.h"
#include "zigate_driver.h"
#include "device_data.h"
#include "energy_service.h"
#include "power_stats.h"
#include "config_manager.h"
#include "notifications.h"
#include "ip_devices.h"
#include "ocpp.h"
#include "thermostat.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "cJSON.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *TAG = "DELESTAGE";

#define DL_FILE         "/littlefs/config/delestage.json"         // etat (delestage en cours)
#define DL_TMP          "/littlefs/config/tmpDelestage.json"
#define DL_CFG_FILE     "/littlefs/config/delestage_cfg.json"     // paliers et declenchement
#define DL_CFG_TMP      "/littlefs/config/tmpDelestageCfg.json"
#define DL_LOG_FILE     "/littlefs/config/delestage_log.json"     // journal
#define DL_LOG_TMP      "/littlefs/config/tmpDelestageLog.json"
#define DL_TIERS_MAX    12
#define DL_ZONES_MAX    8
#define DL_LOG_MAX      30
#define DL_RECUT_US     (60LL * 1000000)    // re-coupure d'une prise rallumee pendant le delestage
#define ADPS_FRESH_S    120                 // ADPS (historique) : n'est envoye que pendant le depassement
#define AVG_SLOTS       60                  // moyenne sur 1 minute, un echantillon par seconde
#define AVG_MIN_SAMPLES 20
#define NOW_SLOTS       10                  // charge "du moment" : 10 dernieres secondes
#define STEP_LINKY_S    30                  // delai entre deux paliers (filtre du Linky, signal)
#define STEP_MINUTE_S   60                  // delai entre deux paliers (moyenne 1 min)

typedef enum { TR_LINKY = 0, TR_METER = 1, TR_MINUTE = 2 } trigger_t;
static const char *const TRIGGER_KEY[3] = { "linky", "meter", "minute" };

typedef enum { TT_PLUG = 0, TT_EVSE, TT_ROUTER, TT_THERMO } tier_type_t;
static const char *const TYPE_KEY[4] = { "plug", "evse", "router", "thermo" };

typedef struct {
    uint8_t  type;
    char     ref[34];                       // IEEE (prise) ou identifiant OCPP (borne)
    int      amps;                          // borne : courant pendant le delestage (0 : suspendue)
    int      mode;                          // thermostats : 1 -1 °C, 2 -2 °C, 3 hors-gel
    uint32_t zones[DL_ZONES_MAX];           // thermostats : uid des zones (aucune : toutes)
    int      nz;
} tier_t;

typedef struct {
    int64_t start, end;                     // epoch (end 0 : en cours)
    uint8_t tiers;                          // paliers appliques au plus fort
    char    reason[8];                      // linky, meter, minute
    bool    meter;                          // le compteur a signale un depassement
} log_t;

static tier_t  s_tier[DL_TIERS_MAX];
static int     s_ntier;
static int     s_trigger = TR_LINKY;
static int     s_linky_pct = 90;

static bool    s_active;
static int     s_applied;                   // paliers appliques (0..s_ntier)
static char    s_prev[DL_TIERS_MAX][8];     // prise : etat 0006/0000 avant la coupure
static char    s_since[20], s_last_end[20], s_reason[8];
static int64_t s_below_since, s_last_cut, s_last_step;
static bool    s_meter_seen;
static uint32_t s_step_upd_s;               // dernier palier (s depuis le demarrage)
static bool    s_evse_pending;              // bornes a reprendre (OCPP demarre apres)
static volatile bool s_restore_req;
static SemaphoreHandle_t s_mx;
static TaskHandle_t s_task;                 // NULL : aucun palier, tache non creee

static log_t   s_log[DL_LOG_MAX];
static int     s_nlog;

// Echantillons de puissance apparente (VA) : total et 3 phases, -1 = inconnu
static int32_t  s_samp[AVG_SLOTS][4];
static int      s_samp_pos;

static void lock(void)   { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mx); }
static int64_t now_us(void) { return esp_timer_get_time(); }

static void now_str(char *out, size_t len)
{
    time_t t = time(NULL);
    struct tm lt;
    localtime_r(&t, &lt);
    snprintf(out, len, "%02d/%02d/%04d %02d:%02d", lt.tm_mday, lt.tm_mon + 1, lt.tm_year + 1900,
             lt.tm_hour, lt.tm_min);
}

static uint64_t ieee_of(const char *s) { return (s && s[0]) ? strtoull(s, NULL, 16) : 0; }

/** Etat 0006/0000 stocke ("01", "00"...), "" si inconnu. */
static void onoff_value(uint64_t ieee, char *out, size_t len)
{
    out[0] = '\0';
    if (ieee) device_data_get_value(ieee, 0x0006, 0x0000, out, len);
}

static bool is_on(const char *v) { return v && v[0] && strtol(v, NULL, 16) != 0; }

/** Prise connue : Zigbee, ou appareil IP (Shelly, Tasmota...). */
static bool plug_known(uint64_t ieee)
{
    return zigate_devices_find_by_ieee(ieee) || ip_devices_is_ip(ieee);
}

static void send_onoff(uint64_t ieee, bool on)
{
    if (ip_devices_is_ip(ieee)) {
        esp_err_t e = ip_devices_send_onoff(ieee, on);
        if (e != ESP_OK) ESP_LOGW(TAG, "Prise IP %016llX : %s", (unsigned long long)ieee, esp_err_to_name(e));
        return;
    }
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (!d) return;
    zigate_send_onoff(d->short_addr, zigate_device_cluster_ep(d, 0x0006), on ? 1 : 0);
}

/** Nom affiche : alias / modele Zigbee, sinon alias de la fiche (appareil IP). */
static void plug_name(uint64_t ieee, char *out, size_t len)
{
    out[0] = '\0';
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (d) { strlcpy(out, d->alias[0] ? d->alias : d->model, len); return; }
    const device_data_t *dd = device_data_find(ieee);
    ipdev_info_t ip;
    if (dd && dd->info.alias[0]) strlcpy(out, dd->info.alias, len);
    else if (ip_devices_find(ieee, &ip)) strlcpy(out, ip.model, len);
}

/** Puissance active d'une prise (0B04/050B), -1 si inconnue. */
static long plug_power_w(uint64_t ieee)
{
    const devdata_attr_t *a = device_data_get_attr(ieee, 0x0B04, 0x050B);
    int64_t v;
    if (!a || !a->value[0] || !device_data_hex_to_int64(a->value, a->type, 0x0B04, 0x050B, &v)) return -1;
    return lround((double)v * device_data_get_coefficient(ieee, 0x0B04, 0x050B));
}

static void tier_name(const tier_t *t, char *out, size_t len)
{
    out[0] = '\0';
    switch (t->type) {
    case TT_PLUG:   plug_name(ieee_of(t->ref), out, len); break;
    case TT_EVSE:   if (!ocpp_charger_info(t->ref, out, len, NULL)) strlcpy(out, t->ref, len); break;
    case TT_ROUTER: strlcpy(out, "Routeur solaire", len); break;
    case TT_THERMO: strlcpy(out, "Thermostats", len); break;
    }
    if (!out[0]) strlcpy(out, t->ref, len);
}

/** Ce que fait le palier, en clair ("réduite à 6 A", "coupée"...). */
static void tier_action(const tier_t *t, char *out, size_t len)
{
    switch (t->type) {
    case TT_PLUG:   strlcpy(out, "coupée", len); break;
    case TT_EVSE:
        if (t->amps > 0) snprintf(out, len, "réduite à %d A", t->amps);
        else strlcpy(out, "suspendue", len);
        break;
    case TT_ROUTER: strlcpy(out, "en pause", len); break;
    case TT_THERMO:
        if (t->mode == 3) strlcpy(out, "en hors-gel", len);
        else snprintf(out, len, "baissés de %d °C", t->mode == 2 ? 2 : 1);
        break;
    default: out[0] = '\0';
    }
}

// ----------------------------------------------------------------------------
// Configuration (paliers) : /littlefs/config/delestage_cfg.json
//   {"trigger":"linky","linkyPct":90,"tiers":[{"type":"plug","ieee":".."},
//    {"type":"evse","id":"..","amps":6},{"type":"router"},
//    {"type":"thermo","mode":1,"zones":[uid,...]}]}
// Rallumage et delestage anticipe : general.json (delestageRestoreMin,
// delestageRestorePct, delestageAnticipPct), comme avant.
// ----------------------------------------------------------------------------

static bool write_file(const char *path, const char *tmp, cJSON *root)
{
    char *txt = cJSON_PrintUnformatted(root);
    if (!txt) return false;
    bool ok = false;
    FILE *f = fopen(tmp, "w");
    if (f) {
        size_t n = strlen(txt);
        ok = fwrite(txt, 1, n, f) == n;
        ok = (fclose(f) == 0) && ok;
        if (ok) {
            // rename remplace la cible d'un coup (LittleFS) : jamais de moment
            // sans fichier. Il n'echoue que si la cible est ouverte ailleurs :
            // alors seulement, la supprimer d'abord
            ok = rename(tmp, path) == 0;
            if (!ok) { remove(path); ok = rename(tmp, path) == 0; }
        }
    }
    free(txt);
    if (!ok) ESP_LOGE(TAG, "Ecriture de %s impossible", path);
    return ok;
}

static cJSON *read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 16384) { fclose(f); return NULL; }
    char *buf = (char *)heap_caps_malloc_prefer(n + 1, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, n, f);
    fclose(f);
    buf[got] = '\0';
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}

static cJSON *tier_to_json(const tier_t *t)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", TYPE_KEY[t->type]);
    if (t->type == TT_PLUG) cJSON_AddStringToObject(o, "ieee", t->ref);
    if (t->type == TT_EVSE) {
        cJSON_AddStringToObject(o, "id", t->ref);
        cJSON_AddNumberToObject(o, "amps", t->amps);
    }
    if (t->type == TT_THERMO) {
        cJSON_AddNumberToObject(o, "mode", t->mode);
        cJSON *z = cJSON_AddArrayToObject(o, "zones");
        for (int k = 0; k < t->nz; k++) cJSON_AddItemToArray(z, cJSON_CreateNumber(t->zones[k]));
    }
    return o;
}

/** Palier depuis le JSON ; false si invalide (msg). */
static bool tier_from_json(const cJSON *o, tier_t *t, char *msg, size_t len)
{
    memset(t, 0, sizeof(*t));
    const cJSON *ty = cJSON_GetObjectItem(o, "type");
    int type = -1;
    for (int k = 0; k < 4 && cJSON_IsString(ty); k++) if (!strcmp(ty->valuestring, TYPE_KEY[k])) type = k;
    if (type < 0) { snprintf(msg, len, "type de palier inconnu"); return false; }
    t->type = (uint8_t)type;
    const cJSON *v;
    switch (type) {
    case TT_PLUG:
        v = cJSON_GetObjectItem(o, "ieee");
        if (!cJSON_IsString(v) || !ieee_of(v->valuestring)) { snprintf(msg, len, "prise : IEEE requis"); return false; }
        snprintf(t->ref, sizeof(t->ref), "%016llX", (unsigned long long)ieee_of(v->valuestring));
        break;
    case TT_EVSE:
        v = cJSON_GetObjectItem(o, "id");
        if (!cJSON_IsString(v) || !v->valuestring[0]) { snprintf(msg, len, "borne : identifiant requis"); return false; }
        strlcpy(t->ref, v->valuestring, sizeof(t->ref));
        v = cJSON_GetObjectItem(o, "amps");
        t->amps = cJSON_IsNumber(v) ? v->valueint : 6;
        if (t->amps < 0 || t->amps > 80) { snprintf(msg, len, "borne : courant de 0 à 80 A"); return false; }
        if (t->amps > 0 && t->amps < 6) t->amps = 6;          // minimum de la norme (IEC 61851)
        break;
    case TT_ROUTER:
        break;
    case TT_THERMO:
        v = cJSON_GetObjectItem(o, "mode");
        t->mode = cJSON_IsNumber(v) ? v->valueint : 1;
        if (t->mode < 1 || t->mode > 3) { snprintf(msg, len, "thermostats : mode 1, 2 ou 3"); return false; }
        cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "zones")) {
            if (t->nz < DL_ZONES_MAX && cJSON_IsNumber(v) && v->valuedouble > 0) t->zones[t->nz++] = (uint32_t)v->valuedouble;
        }
        break;
    }
    return true;
}

static void save_cfg_locked(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "trigger", TRIGGER_KEY[s_trigger]);
    cJSON_AddNumberToObject(root, "linkyPct", s_linky_pct);
    cJSON *a = cJSON_AddArrayToObject(root, "tiers");
    for (int i = 0; i < s_ntier; i++) cJSON_AddItemToArray(a, tier_to_json(&s_tier[i]));
    write_file(DL_CFG_FILE, DL_CFG_TMP, root);
    cJSON_Delete(root);
}

/**
 * Relit les paliers. Premiere fois : reprise de la configuration d'avant les
 * paliers (prises de Config Energie, une par palier, et meme declenchement :
 * anticipe s'il etait regle, sinon signal du compteur).
 */
static void load_cfg(void)
{
    cJSON *root = read_file(DL_CFG_FILE);
    s_ntier = 0;
    if (root) {
        const cJSON *v = cJSON_GetObjectItem(root, "trigger");
        for (int k = 0; k < 3 && cJSON_IsString(v); k++) if (!strcmp(v->valuestring, TRIGGER_KEY[k])) s_trigger = k;
        v = cJSON_GetObjectItem(root, "linkyPct");
        if (cJSON_IsNumber(v) && v->valueint >= 50 && v->valueint <= 100) s_linky_pct = v->valueint;
        cJSON_ArrayForEach(v, cJSON_GetObjectItem(root, "tiers")) {
            char msg[48];
            if (s_ntier < DL_TIERS_MAX && tier_from_json(v, &s_tier[s_ntier], msg, sizeof(msg))) s_ntier++;
        }
        cJSON_Delete(root);
        return;
    }
    const cfg_general_t *g = cfg_get_general();
    char list[sizeof(g->delestage)];
    strlcpy(list, g->delestage, sizeof(list));
    char *save = NULL;
    for (char *id = strtok_r(list, ",", &save); id && s_ntier < DL_TIERS_MAX; id = strtok_r(NULL, ",", &save)) {
        while (*id == ' ') id++;
        if (!ieee_of(id)) continue;
        tier_t *t = &s_tier[s_ntier++];
        memset(t, 0, sizeof(*t));
        t->type = TT_PLUG;
        snprintf(t->ref, sizeof(t->ref), "%016llX", (unsigned long long)ieee_of(id));
    }
    if (s_ntier) {
        s_trigger = g->delestage_anticip_pct > 0 ? TR_MINUTE : TR_METER;
        save_cfg_locked();
        ESP_LOGI(TAG, "Configuration reprise : %d prise(s), declenchement %s", s_ntier, TRIGGER_KEY[s_trigger]);
    }
}

// ----------------------------------------------------------------------------
// Etat (delestage en cours) : /littlefs/config/delestage.json
//   {"state":"1","dateOn","dateOff","reason","applied":N,"prev":["01",...]}
// Ancien format (LiXee-Box) : une cle IEEE -> etat precedent par prise.
// ----------------------------------------------------------------------------

static void save_state(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "state", s_active ? "1" : "0");
    cJSON_AddStringToObject(root, "dateOn", s_since);
    cJSON_AddStringToObject(root, "dateOff", s_last_end);
    cJSON_AddStringToObject(root, "reason", s_reason);
    cJSON_AddNumberToObject(root, "applied", s_applied);
    cJSON_AddBoolToObject(root, "meter", s_meter_seen);
    cJSON *p = cJSON_AddArrayToObject(root, "prev");
    for (int i = 0; i < s_applied; i++) cJSON_AddItemToArray(p, cJSON_CreateString(s_prev[i]));
    write_file(DL_FILE, DL_TMP, root);
    cJSON_Delete(root);
}

static void load_state(void)
{
    cJSON *root = read_file(DL_FILE);
    if (!root) return;
    const cJSON *it;
    bool has_applied = cJSON_IsNumber(cJSON_GetObjectItem(root, "applied"));
    cJSON_ArrayForEach(it, root) {
        if (!it->string || !cJSON_IsString(it)) continue;
        const char *k = it->string, *v = it->valuestring;
        if (!strcmp(k, "state"))        s_active = !strcmp(v, "1");
        else if (!strcmp(k, "dateOn"))  strlcpy(s_since, v, sizeof(s_since));
        else if (!strcmp(k, "dateOff")) strlcpy(s_last_end, v, sizeof(s_last_end));
        else if (!strcmp(k, "reason"))  strlcpy(s_reason, v, sizeof(s_reason));
        else if (!has_applied) {
            // Ancien format : la prise retrouve son palier, tous les paliers
            // sont consideres appliques
            for (int i = 0; i < s_ntier; i++)
                if (s_tier[i].type == TT_PLUG && !strcasecmp(s_tier[i].ref, k)) strlcpy(s_prev[i], v, sizeof(s_prev[0]));
        }
    }
    if (has_applied) {
        s_applied = cJSON_GetObjectItem(root, "applied")->valueint;
        s_meter_seen = cJSON_IsTrue(cJSON_GetObjectItem(root, "meter"));
        int i = 0;
        cJSON_ArrayForEach(it, cJSON_GetObjectItem(root, "prev")) {
            if (i < DL_TIERS_MAX && cJSON_IsString(it)) strlcpy(s_prev[i], it->valuestring, sizeof(s_prev[0]));
            i++;
        }
    } else if (s_active) {
        s_applied = s_ntier;
    }
    if (s_applied > s_ntier) s_applied = s_ntier;
    if (s_active && s_applied == 0) s_active = false;
    cJSON_Delete(root);
    if (s_active) ESP_LOGW(TAG, "Delestage en cours depuis %s, %d palier(s) (repris au demarrage)", s_since, s_applied);
}

// ----------------------------------------------------------------------------
// Journal : /littlefs/config/delestage_log.json [{"s","e","t","r","m"}]
// ----------------------------------------------------------------------------

static void save_log(void)
{
    cJSON *root = cJSON_CreateArray();
    for (int i = 0; i < s_nlog; i++) {
        const log_t *l = &s_log[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "s", (double)l->start);
        cJSON_AddNumberToObject(o, "e", (double)l->end);
        cJSON_AddNumberToObject(o, "t", l->tiers);
        cJSON_AddStringToObject(o, "r", l->reason);
        if (l->meter) cJSON_AddBoolToObject(o, "m", true);
        cJSON_AddItemToArray(root, o);
    }
    write_file(DL_LOG_FILE, DL_LOG_TMP, root);
    cJSON_Delete(root);
}

static void load_log(void)
{
    cJSON *root = read_file(DL_LOG_FILE);
    s_nlog = 0;
    if (!root) return;
    const cJSON *o;
    cJSON_ArrayForEach(o, root) {
        if (s_nlog >= DL_LOG_MAX) break;
        log_t *l = &s_log[s_nlog++];
        memset(l, 0, sizeof(*l));
        const cJSON *v;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "s"))) l->start = (int64_t)v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "e"))) l->end = (int64_t)v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "t"))) l->tiers = (uint8_t)v->valueint;
        if (cJSON_IsString(v = cJSON_GetObjectItem(o, "r"))) strlcpy(l->reason, v->valuestring, sizeof(l->reason));
        l->meter = cJSON_IsTrue(cJSON_GetObjectItem(o, "m"));
    }
    cJSON_Delete(root);
}

static void log_start(void)
{
    if (s_nlog >= DL_LOG_MAX) {
        memmove(&s_log[0], &s_log[1], sizeof(log_t) * (DL_LOG_MAX - 1));
        s_nlog = DL_LOG_MAX - 1;
    }
    log_t *l = &s_log[s_nlog++];
    memset(l, 0, sizeof(*l));
    l->start = (int64_t)time(NULL);
    l->tiers = 1;
    strlcpy(l->reason, s_reason, sizeof(l->reason));
}

static log_t *log_current(void)
{
    return (s_nlog > 0 && s_log[s_nlog - 1].end == 0) ? &s_log[s_nlog - 1] : NULL;
}

// ----------------------------------------------------------------------------
// Paliers (sous le verrou)
// ----------------------------------------------------------------------------

static void thermo_apply(const tier_t *t, int mode)
{
    if (t->nz == 0) thermostat_set_shed(0, mode);
    else for (int k = 0; k < t->nz; k++) thermostat_set_shed(t->zones[k], mode);
}

static void apply_tier(int i)
{
    tier_t *t = &s_tier[i];
    s_prev[i][0] = '\0';
    switch (t->type) {
    case TT_PLUG: {
        uint64_t ieee = ieee_of(t->ref);
        if (!plug_known(ieee)) break;
        onoff_value(ieee, s_prev[i], sizeof(s_prev[0]));
        send_onoff(ieee, false);
        break;
    }
    case TT_EVSE: {
        char m[64];
        esp_err_t e = ocpp_shed(t->ref, t->amps, m, sizeof(m));
        if (e != ESP_OK) ESP_LOGW(TAG, "Borne %s : %s", t->ref, m);
        break;
    }
    case TT_ROUTER: break;                   // le routeur lit delestage_router_paused()
    case TT_THERMO: thermo_apply(t, t->mode); break;
    }
    char name[40], act[32];
    tier_name(t, name, sizeof(name));
    tier_action(t, act, sizeof(act));
    ESP_LOGW(TAG, "Palier %d : %s %s", i + 1, name, act);
}

static void unapply_tier(int i)
{
    tier_t *t = &s_tier[i];
    switch (t->type) {
    case TT_PLUG: {
        uint64_t ieee = ieee_of(t->ref);
        if (is_on(s_prev[i]) && plug_known(ieee)) send_onoff(ieee, true);   // eteinte avant : laissee eteinte
        break;
    }
    case TT_EVSE: {
        char m[64];
        ocpp_shed(t->ref, -1, m, sizeof(m));
        break;
    }
    case TT_ROUTER: break;
    case TT_THERMO: thermo_apply(t, 0); break;
    }
    s_prev[i][0] = '\0';
}

/** Applique le palier suivant ; premier palier : debut du delestage. */
static void step_locked(const char *reason, int pct)
{
    if (s_applied >= s_ntier) return;
    bool first = !s_active;
    if (first) {
        s_active = true;
        now_str(s_since, sizeof(s_since));
        strlcpy(s_reason, reason, sizeof(s_reason));
        s_meter_seen = !strcmp(reason, "meter");
        log_start();
    }
    apply_tier(s_applied);
    s_applied++;
    s_last_step = now_us();
    s_step_upd_s = esp_log_timestamp() / 1000;
    s_last_cut = s_last_step;
    s_below_since = 0;
    log_t *l = log_current();
    if (l && s_applied > l->tiers) l->tiers = (uint8_t)s_applied;
    if (l) l->meter = s_meter_seen;
    save_state();
    save_log();

    char name[40], act[32], msg[140];
    tier_name(&s_tier[s_applied - 1], name, sizeof(name));
    tier_action(&s_tier[s_applied - 1], act, sizeof(act));
    if (!strcmp(reason, "linky") && pct >= 0)
        snprintf(msg, sizeof(msg), "Palier %d : %s %s (compteur à %d %% du seuil de coupure)", s_applied, name, act, pct);
    else if (!strcmp(reason, "minute"))
        snprintf(msg, sizeof(msg), "Palier %d : %s %s (délestage anticipé)", s_applied, name, act);
    else
        snprintf(msg, sizeof(msg), "Palier %d : %s %s (signal du compteur)", s_applied, name, act);
    notifications_add_alert("⚡Délestage", msg, NOTIF_WARNING, "delestage", (float)s_applied, 0);
}

static void end_locked(bool manual)
{
    s_active = false;
    s_applied = 0;
    now_str(s_last_end, sizeof(s_last_end));
    s_below_since = 0;
    log_t *l = log_current();
    int minutes = 0;
    if (l) {
        l->end = (int64_t)time(NULL);
        l->meter = s_meter_seen;
        minutes = (int)((l->end - l->start + 30) / 60);
    }
    save_state();
    save_log();
    ESP_LOGW(TAG, "Fin du delestage (%s)", manual ? "manuelle" : "automatique");
    char msg[96];
    snprintf(msg, sizeof(msg), "Tout est rétabli (%s), après %d min", manual ? "manuel" : "automatique", minutes);
    notifications_add_alert("⚡Fin du délestage", msg, NOTIF_INFO, "delestage", 0, 0);
}

/** Retire le dernier palier applique ; plus aucun : fin du delestage. */
static void unstep_locked(void)
{
    if (!s_active) return;
    if (s_applied > 0) unapply_tier(--s_applied);
    s_below_since = 0;
    if (s_applied == 0) end_locked(false);
    else save_state();
}

static bool restore_all_locked(bool manual)
{
    if (!s_active) return false;
    while (s_applied > 0) unapply_tier(--s_applied);
    end_locked(manual);
    return true;
}

bool delestage_holds_plug(uint64_t ieee)
{
    if (!s_mx || !ieee) return false;
    bool held = false;
    lock();
    for (int i = 0; i < s_applied && !held; i++) {
        held = s_tier[i].type == TT_PLUG && ieee_of(s_tier[i].ref) == ieee;
    }
    unlock();
    return held;
}

/** Prises deja delestees rallumees a la main : recoupees au plus une fois par minute. */
static void recut_locked(void)
{
    if (now_us() - s_last_cut < DL_RECUT_US) return;
    s_last_cut = now_us();
    for (int i = 0; i < s_applied; i++) {
        if (s_tier[i].type != TT_PLUG) continue;
        char v[8];
        uint64_t ieee = ieee_of(s_tier[i].ref);
        onoff_value(ieee, v, sizeof(v));
        if (is_on(v)) send_onoff(ieee, false);
    }
}

// ----------------------------------------------------------------------------
// Mesures
// ----------------------------------------------------------------------------

/** Moyenne sur les n dernieres secondes d'une voie (0 total, 1-3 phases), -1 si trop peu d'echantillons. */
static int32_t recent_avg(int ch, int n_slots, int min_samples)
{
    int64_t sum = 0;
    int n = 0;
    for (int k = 1; k <= n_slots; k++) {
        int32_t v = s_samp[(s_samp_pos + AVG_SLOTS - k) % AVG_SLOTS][ch];
        if (v >= 0) { sum += v; n++; }
    }
    return n >= min_samples ? (int32_t)(sum / n) : -1;
}

static int32_t minute_avg(int ch) { return recent_avg(ch, AVG_SLOTS, AVG_MIN_SAMPLES); }

/** Charge en % de la puissance souscrite (triphase : phase la plus chargee). */
static int load_pct(const energy_live_t *L, int n_slots, int min_samples)
{
    if (L->goal_va <= 0) return -1;
    if (!L->tri) {
        int32_t a = recent_avg(0, n_slots, min_samples);
        return a < 0 ? -1 : (int)((int64_t)a * 100 / L->goal_va);
    }
    // Limite par phase : le tiers de la puissance souscrite totale (goal_va,
    // ISOUSC x 200 x 3 en historique triphase)
    int32_t per = L->goal_va / 3;
    int best = -1;
    for (int p = 1; p <= 3 && per > 0; p++) {
        int32_t a = recent_avg(p, n_slots, min_samples);
        if (a < 0) continue;
        int pct = (int)((int64_t)a * 100 / per);
        if (pct > best) best = pct;
    }
    return best;
}

static int minute_load_pct(const energy_live_t *L) { return load_pct(L, AVG_SLOTS, AVG_MIN_SAMPLES); }

/** Depassement signale par le compteur : ADPS recent (historique) ou STGE bit 7 (standard). */
static bool meter_overload(const energy_live_t *L, uint32_t *upd)
{
    *upd = esp_log_timestamp() / 1000;
    if (L->mode == 0 || L->mode == 2) {
        uint64_t zl = ieee_of(cfg_get_general()->zlinky);
        const devdata_attr_t *a = zl ? device_data_get_attr(zl, 0xFF66, 0x0005) : NULL;
        // last_update = 0 : valeur relue du fichier au demarrage, pas un depassement
        // en cours (un ADPS memorise coupait les prises a chaque redemarrage)
        if (!a || !a->value[0] || a->last_update == 0) return false;
        uint32_t now = esp_log_timestamp() / 1000;
        *upd = a->last_update;
        return strtol(a->value, NULL, 16) > 0 && now - a->last_update <= ADPS_FRESH_S;
    }
    return L->overload;
}

// ----------------------------------------------------------------------------
// Boucle
// ----------------------------------------------------------------------------

/** Echantillon de la seconde (inconnu si le ZLinky ne remonte plus). */
static void sample_locked(const energy_live_t *L, bool ok)
{
    int32_t *s = s_samp[s_samp_pos];
    s_samp_pos = (s_samp_pos + 1) % AVG_SLOTS;
    s[0] = ok ? L->total_va : -1;
    for (int p = 0; p < 3; p++) s[p + 1] = (ok && L->has_phase[p]) ? L->phase_va[p] : -1;
}

static void tick(void)
{
    energy_live_t L;
    bool live = energy_service_get_live(&L) && L.valid;
    bool ok = live && L.connected;

    lock();
    sample_locked(&L, ok);
    if (s_evse_pending && ocpp_ready()) {
        // Delestage repris au demarrage : limite des bornes redonnee a la
        // passerelle OCPP, qui l'envoie a la reconnexion de chaque borne
        s_evse_pending = false;
        for (int i = 0; i < s_applied; i++) {
            if (s_tier[i].type != TT_EVSE) continue;
            char m[64];
            ocpp_shed(s_tier[i].ref, s_tier[i].amps, m, sizeof(m));
        }
    }
    if (s_restore_req) {                                     // page web, IA
        s_restore_req = false;
        restore_all_locked(true);
        unlock();
        return;
    }
    if (s_active && s_ntier == 0) { restore_all_locked(false); unlock(); return; }   // paliers retires
    if (!live || s_ntier == 0) { unlock(); return; }

    const cfg_general_t *g = cfg_get_general();
    uint32_t meter_upd = 0;
    bool meter = meter_overload(&L, &meter_upd);
    // Palier suivant sur le signal du compteur seulement s'il a ete renouvele
    // depuis le palier precedent : un ADPS reste valable 120 s alors que les
    // paliers s'enchainent toutes les 30 s (des paliers de trop sinon)
    bool meter_step = meter && (s_applied == 0 || meter_upd > s_step_upd_s);
    if (meter && s_active && !s_meter_seen) {
        s_meter_seen = true;
        log_t *l = log_current();
        if (l) l->meter = true;
        save_state();
    }

    // Declenchement : faut-il delester (un palier de plus) ?
    int filt = -1, inst = -1;
    bool hot = false;
    const char *reason = "meter";
    int step_s = STEP_LINKY_S;
    if (s_trigger == TR_LINKY && power_stats_cut_state(&filt, &inst)) {
        // Filtre du Linky (power_stats) proche du seuil de coupure ET charge
        // du moment encore au-dessus : sinon le filtre redescend tout seul
        hot = filt >= s_linky_pct && inst >= s_linky_pct;
        reason = "linky";
    } else if (s_trigger == TR_MINUTE) {
        int load = minute_load_pct(&L);
        hot = (g->delestage_anticip_pct > 0 && load >= g->delestage_anticip_pct) || meter_step;
        reason = meter_step && !(g->delestage_anticip_pct > 0 && load >= g->delestage_anticip_pct) ? "meter" : "minute";
        step_s = STEP_MINUTE_S;
    } else {
        // Signal du compteur (choisi, ou filtre indisponible : pas encore de mesure)
        hot = meter_step;
    }

    if (hot) {
        s_below_since = 0;
        if (s_applied < s_ntier && (!s_active || now_us() - s_last_step >= (int64_t)step_s * 1000000))
            step_locked(reason, filt);
        else if (s_active)
            recut_locked();
        unlock();
        return;
    }
    if (!s_active) { unlock(); return; }
    recut_locked();

    // Rallumage : un palier a la fois (le dernier applique) apres N minutes
    // sous le seuil, puis de nouveau N minutes pour le suivant
    int load = minute_load_pct(&L);
    if (load < 0 && L.goal_va > 0 && ok) load = (int)((int64_t)(L.total_va < 0 ? 0 : L.total_va) * 100 / L.goal_va);
    if (g->delestage_restore_min > 0 && load >= 0) {
        int64_t now = now_us();
        if (load >= g->delestage_restore_pct) {
            s_below_since = 0;
        } else if (!s_below_since) {
            s_below_since = now;
        } else if (now - s_below_since >= (int64_t)g->delestage_restore_min * 60 * 1000000) {
            unstep_locked();
            s_below_since = s_active ? now : 0;
        }
    }
    unlock();
}

static void delestage_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tick();
        lock();
        const bool stop = s_ntier == 0 && !s_active;
        if (stop) s_task = NULL;                    // sous verrou : task_start_locked() peut en creer une autre
        unlock();
        if (stop) break;
    }
    ESP_LOGI(TAG, "Aucun palier : tache terminee");
    vTaskDelete(NULL);
}

/** Tache creee seulement s'il y a des paliers. Pile en RAM interne (4,4 Ko) : elle ecrit l'etat en flash. */
static bool task_start_locked(void)
{
    if (s_task) return true;
    if (xTaskCreate(delestage_task, "delestage", 4096, NULL, 4, &s_task) == pdPASS) return true;
    s_task = NULL;
    ESP_LOGE(TAG, "Tache impossible a creer (RAM interne)");
    return false;
}

void delestage_idle_tick(void)
{
    if (!s_mx) return;
    energy_live_t L;
    bool ok = energy_service_get_live(&L) && L.valid && L.connected;
    lock();
    if (!s_task) sample_locked(&L, ok);
    unlock();
}

esp_err_t delestage_init(void)
{
    if (s_mx) return ESP_OK;
    s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    for (int i = 0; i < AVG_SLOTS; i++) for (int c = 0; c < 4; c++) s_samp[i][c] = -1;
    load_cfg();
    load_state();
    load_log();
    // Paliers repris au demarrage : reappliquer ceux qui ne tiennent pas en
    // memoire de l'appareil (borne, thermostats ; les prises restent coupees)
    for (int i = 0; i < s_applied; i++) {
        if (s_tier[i].type == TT_THERMO) thermo_apply(&s_tier[i], s_tier[i].mode);
        if (s_tier[i].type == TT_EVSE) s_evse_pending = true;    // OCPP pas encore demarre
    }
    lock();
    const bool ok = (s_ntier == 0 && !s_active) || task_start_locked();
    unlock();
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

bool delestage_is_active(void)
{
    if (!s_mx) return false;
    lock();
    bool active = s_active;
    unlock();
    return active;
}

bool delestage_router_paused(void)
{
    if (!s_mx) return false;
    lock();
    // Routeur dans les paliers : en pause des que son palier est applique ;
    // sinon, comme avant, pendant tout delestage
    bool listed = false, paused = false;
    for (int i = 0; i < s_ntier; i++) {
        if (s_tier[i].type != TT_ROUTER) continue;
        listed = true;
        if (i < s_applied) paused = true;
    }
    bool r = s_active && (paused || !listed);
    unlock();
    return r;
}

bool delestage_request_restore(void)
{
    if (!s_mx) return false;
    lock();
    bool active = s_active;
    unlock();
    if (active) s_restore_req = true;
    return active;
}

esp_err_t delestage_save_config(const cJSON *cfg, char *msg, size_t len)
{
    if (!s_mx) { snprintf(msg, len, "délestage non démarré"); return ESP_ERR_INVALID_STATE; }
    const cJSON *v;
    // Tout est verifie avant d'appliquer : un reglage refuse ne change rien.
    // Rallumage et delestage anticipe : general.json
    cfg_general_t *g = cfg_get_general_mut();
    bool gen = false;
    int rmin = -1, rpct = -1, apct = -1;
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(cfg, "restoreMinutes"))) {
        if (v->valueint < 0 || v->valueint > 240) { snprintf(msg, len, "rallumage : 0 à 240 min"); return ESP_ERR_INVALID_ARG; }
        rmin = v->valueint;
    }
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(cfg, "restorePercent"))) {
        if (v->valueint < 10 || v->valueint > 100) { snprintf(msg, len, "rallumage : 10 à 100 %%"); return ESP_ERR_INVALID_ARG; }
        rpct = v->valueint;
    }
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(cfg, "anticipationPercent"))) {
        if (v->valueint < 0 || v->valueint > 100) { snprintf(msg, len, "anticipation : 0 à 100 %%"); return ESP_ERR_INVALID_ARG; }
        apct = v->valueint;
    }
    int trig = -1, pct = -1;
    if (cJSON_IsString(v = cJSON_GetObjectItem(cfg, "trigger"))) {
        for (int k = 0; k < 3; k++) if (!strcmp(v->valuestring, TRIGGER_KEY[k])) trig = k;
        if (trig < 0) { snprintf(msg, len, "déclenchement : linky, meter ou minute"); return ESP_ERR_INVALID_ARG; }
    }
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(cfg, "linkyPercent"))) {
        if (v->valueint < 50 || v->valueint > 100) { snprintf(msg, len, "seuil : 50 à 100 %% de la coupure"); return ESP_ERR_INVALID_ARG; }
        pct = v->valueint;
    }
    // Moyenne sur 1 minute : le seuil doit depasser celui du rallumage, sinon
    // les paliers seraient coupes et rallumes en boucle
    {
        int t = trig >= 0 ? trig : s_trigger;
        int a = apct >= 0 ? apct : g->delestage_anticip_pct;
        int r = rpct >= 0 ? rpct : g->delestage_restore_pct;
        if (t == TR_MINUTE && a > 0 && a <= r) {
            snprintf(msg, len, "le seuil de délestage (%d %%) doit dépasser celui du rallumage (%d %%)", a, r);
            return ESP_ERR_INVALID_ARG;
        }
    }
    tier_t tiers[DL_TIERS_MAX];
    int n = -1;
    const cJSON *ta = cJSON_GetObjectItem(cfg, "tiers");
    if (cJSON_IsArray(ta)) {
        n = 0;
        cJSON_ArrayForEach(v, ta) {
            if (n >= DL_TIERS_MAX) { snprintf(msg, len, "%d paliers au plus", DL_TIERS_MAX); return ESP_ERR_INVALID_ARG; }
            char m[64];
            if (!tier_from_json(v, &tiers[n], m, sizeof(m))) { snprintf(msg, len, "palier %d : %s", n + 1, m); return ESP_ERR_INVALID_ARG; }
            for (int k = 0; k < n; k++) {
                if (tiers[k].type == tiers[n].type && !strcasecmp(tiers[k].ref, tiers[n].ref) &&
                    tiers[n].type != TT_THERMO) {
                    snprintf(msg, len, "palier %d en double", n + 1);
                    return ESP_ERR_INVALID_ARG;
                }
            }
            n++;
        }
    }
    if (n > 0) {
        lock();
        const bool ok = task_start_locked();
        unlock();
        if (!ok) { snprintf(msg, len, "mémoire insuffisante pour démarrer le délestage"); return ESP_ERR_NO_MEM; }
    }
    if (rmin >= 0) { g->delestage_restore_min = rmin; gen = true; }
    if (rpct >= 0) { g->delestage_restore_pct = rpct; gen = true; }
    if (apct >= 0) { g->delestage_anticip_pct = apct; gen = true; }
    lock();
    if (n >= 0) {
        // Paliers changes pendant un delestage : tout est d'abord retabli
        if (s_active) restore_all_locked(true);
        memcpy(s_tier, tiers, sizeof(tier_t) * n);
        s_ntier = n;
        if (n > 0) task_start_locked();             // filet : tache terminee entre les deux verrous
    }
    if (trig >= 0) s_trigger = trig;
    if (pct >= 0) s_linky_pct = pct;
    save_cfg_locked();
    // Liste des prises dans general.json (compatibilite : Config Energie, API)
    if (n >= 0) {
        g->delestage[0] = '\0';
        for (int i = 0; i < s_ntier; i++) {
            if (s_tier[i].type != TT_PLUG) continue;
            if (g->delestage[0]) strlcat(g->delestage, ",", sizeof(g->delestage));
            strlcat(g->delestage, s_tier[i].ref, sizeof(g->delestage));
        }
        gen = true;
    }
    unlock();
    if (gen) cfg_save_general();
    snprintf(msg, len, "Délestage enregistré");
    return ESP_OK;
}

char *delestage_json(void)
{
    const cfg_general_t *g = cfg_get_general();
    energy_live_t L;
    bool live = energy_service_get_live(&L) && L.valid;
    int filt = -1, inst = -1;
    bool fok = power_stats_cut_state(&filt, &inst);
    cJSON *root = cJSON_CreateObject();
    lock();
    cJSON_AddBoolToObject(root, "active", s_active);
    cJSON_AddNumberToObject(root, "applied", s_applied);
    if (s_since[0]) cJSON_AddStringToObject(root, "since", s_since); else cJSON_AddNullToObject(root, "since");
    if (s_last_end[0]) cJSON_AddStringToObject(root, "lastEnd", s_last_end); else cJSON_AddNullToObject(root, "lastEnd");
    if (s_reason[0]) cJSON_AddStringToObject(root, "reason", s_reason); else cJSON_AddNullToObject(root, "reason");
    cJSON_AddStringToObject(root, "trigger", TRIGGER_KEY[s_trigger]);
    cJSON_AddNumberToObject(root, "linkyPercent", s_linky_pct);
    cJSON_AddNumberToObject(root, "restoreMinutes", g->delestage_restore_min);
    cJSON_AddNumberToObject(root, "restorePercent", g->delestage_restore_pct);
    cJSON_AddNumberToObject(root, "anticipationPercent", g->delestage_anticip_pct);
    cJSON_AddNumberToObject(root, "minuteVA", minute_avg(0));
    cJSON_AddNumberToObject(root, "minuteLoadPercent", live ? minute_load_pct(&L) : -1);
    // Puissance souscrite totale (Historique triphase : ISOUSC x 200 x 3, comme la Box)
    cJSON_AddNumberToObject(root, "subscribedVA", live ? L.goal_va : 0);
    cJSON_AddNumberToObject(root, "cutVA", live ? lround(L.goal_va * 1.3) : 0);
    // Filtre du Linky : % du seuil de coupure (1,3 x l'abonnement), et charge du moment
    if (fok) {
        cJSON_AddNumberToObject(root, "cutPercent", filt);
        cJSON_AddNumberToObject(root, "nowCutPercent", inst);
    } else {
        cJSON_AddNullToObject(root, "cutPercent");
        cJSON_AddNullToObject(root, "nowCutPercent");
    }

    cJSON *ta = cJSON_AddArrayToObject(root, "tiers");
    for (int i = 0; i < s_ntier; i++) {
        const tier_t *t = &s_tier[i];
        cJSON *o = tier_to_json(t);
        char name[40], act[32];
        tier_name(t, name, sizeof(name));
        tier_action(t, act, sizeof(act));
        cJSON_AddStringToObject(o, "name", name);
        cJSON_AddStringToObject(o, "action", act);
        cJSON_AddBoolToObject(o, "applied", i < s_applied);
        long w = -1;
        if (t->type == TT_PLUG) w = plug_power_w(ieee_of(t->ref));
        if (t->type == TT_EVSE) { double p = -1; if (ocpp_charger_info(t->ref, NULL, 0, &p) && p >= 0) w = lround(p); }
        if (w >= 0) cJSON_AddNumberToObject(o, "w", w); else cJSON_AddNullToObject(o, "w");
        if (t->type == TT_PLUG) cJSON_AddBoolToObject(o, "known", plug_known(ieee_of(t->ref)));
        cJSON_AddItemToArray(ta, o);
    }
    // Ancienne forme (page Config Energie, LiXee-Assist) : prises seulement
    cJSON *arr = cJSON_AddArrayToObject(root, "devices");
    for (int i = 0; i < s_ntier; i++) {
        if (s_tier[i].type != TT_PLUG) continue;
        char name[40];
        plug_name(ieee_of(s_tier[i].ref), name, sizeof(name));
        cJSON *n = cJSON_CreateObject();
        cJSON_AddStringToObject(n, "ieee", s_tier[i].ref);
        cJSON_AddStringToObject(n, "name", name);
        cJSON_AddBoolToObject(n, "cut", i < s_applied);
        cJSON_AddItemToArray(arr, n);
    }

    // Journal (plus recent d'abord) et bilan du mois
    cJSON *la = cJSON_AddArrayToObject(root, "log");
    time_t tn = time(NULL);
    struct tm now_tm;
    localtime_r(&tn, &now_tm);
    int month_n = 0, month_avoided = 0;
    for (int i = s_nlog - 1; i >= 0; i--) {
        const log_t *l = &s_log[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "start", (double)l->start);
        if (l->end) cJSON_AddNumberToObject(o, "end", (double)l->end); else cJSON_AddNullToObject(o, "end");
        cJSON_AddNumberToObject(o, "tiers", l->tiers);
        cJSON_AddStringToObject(o, "reason", l->reason);
        cJSON_AddBoolToObject(o, "meterSignal", l->meter);
        // Coupure evitee : la box a delesté avant que le compteur ne signale
        // le depassement, et il ne l'a pas signale ensuite
        bool avoided = strcmp(l->reason, "meter") != 0 && !l->meter;
        cJSON_AddBoolToObject(o, "avoided", avoided);
        cJSON_AddItemToArray(la, o);
        time_t st = (time_t)l->start;
        struct tm lt;
        localtime_r(&st, &lt);
        if (lt.tm_year == now_tm.tm_year && lt.tm_mon == now_tm.tm_mon) {
            month_n++;
            if (avoided) month_avoided++;
        }
    }
    cJSON *mo = cJSON_AddObjectToObject(root, "month");
    cJSON_AddNumberToObject(mo, "count", month_n);
    cJSON_AddNumberToObject(mo, "avoided", month_avoided);
    unlock();
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

// ----------------------------------------------------------------------------
// Carte de depassement (page Energie) : delestage en cours et appareils qui
// consomment, avec de quoi les eteindre
// ----------------------------------------------------------------------------

#define OVL_MIN_W       100                 // en dessous : pas utile pour eviter la coupure
#define OVL_FRESH_S     600                 // puissance relevee depuis moins de 10 min
#define OVL_MAX         4

typedef struct {
    char   id[34];
    char   name[40];
    long   w;
    bool   evse;
    bool   on;
    bool   shed;                            // deja coupee ou reduite par le delestage
} ovl_item_t;

static void ovl_insert(ovl_item_t *top, int *n, const ovl_item_t *it)
{
    int pos = *n;
    while (pos > 0 && top[pos - 1].w < it->w) pos--;
    if (pos >= OVL_MAX) return;
    int last = *n < OVL_MAX ? *n : OVL_MAX - 1;
    for (int i = last; i > pos; i--) top[i] = top[i - 1];
    top[pos] = *it;
    if (*n < OVL_MAX) (*n)++;
}

/** Palier applique visant cette prise (IEEE) ou cette borne (id) : appele sous lock(). */
static bool ovl_shed_locked(const char *ref, bool evse)
{
    for (int i = 0; i < s_applied && i < s_ntier; i++) {
        const tier_t *t = &s_tier[i];
        if (evse ? t->type == TT_EVSE && !strcmp(t->ref, ref)
                 : t->type == TT_PLUG && ieee_of(t->ref) == ieee_of(ref)) return true;
    }
    return false;
}

cJSON *delestage_overload_json(void)
{
    cJSON *root = cJSON_CreateObject();
    energy_service_add_overload(root);              // puissance, filtre, delai (comme le resume)
    uint64_t zl = ieee_of(cfg_get_general()->zlinky);
    uint32_t now_s = (uint32_t)(esp_log_timestamp() / 1000);
    ovl_item_t *top = (ovl_item_t *)calloc(OVL_MAX, sizeof(ovl_item_t));
    uint64_t *evse_ieee = (uint64_t *)calloc(16, sizeof(uint64_t));
    int n = 0, n_evse_ieee = 0;
    if (!top || !evse_ieee) { free(top); free(evse_ieee); return root; }

    // Bornes OCPP (puissance de la session en cours)
    if (ocpp_ready()) {
        char *oj = ocpp_json();
        cJSON *o = oj ? cJSON_Parse(oj) : NULL;
        free(oj);
        cJSON *c;
        cJSON_ArrayForEach(c, cJSON_GetObjectItem(o, "chargers")) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(c, "id"));
            const char *ie = cJSON_GetStringValue(cJSON_GetObjectItem(c, "ieee"));
            if (ie && n_evse_ieee < 16) evse_ieee[n_evse_ieee++] = ieee_of(ie);
            cJSON *pw = cJSON_GetObjectItem(c, "power");
            if (!id || !cJSON_IsTrue(cJSON_GetObjectItem(c, "approved")) || !cJSON_IsNumber(pw) ||
                pw->valuedouble < OVL_MIN_W) continue;
            ovl_item_t it = {};
            strlcpy(it.id, id, sizeof(it.id));
            const char *nm = cJSON_GetStringValue(cJSON_GetObjectItem(c, "name"));
            strlcpy(it.name, nm && nm[0] ? nm : id, sizeof(it.name));
            it.w = lround(pw->valuedouble);
            it.evse = true;
            it.on = true;
            ovl_insert(top, &n, &it);
        }
        cJSON_Delete(o);
    }

    // Prises et appareils commutables mesures (Zigbee, IP)
    int cnt = device_data_count();
    for (int i = 0; i < cnt; i++) {
        const device_data_t *dd = device_data_get_by_index(i);
        if (!dd || !dd->ieee_addr || dd->ieee_addr == zl) continue;
        uint64_t ie = dd->ieee_addr;
        bool dup = false;
        for (int k = 0; k < n_evse_ieee; k++) if (evse_ieee[k] == ie) dup = true;
        if (dup || !device_data_get_attr(ie, 0x0006, 0x0000)) continue;
        const devdata_attr_t *a = device_data_get_attr(ie, 0x0B04, 0x050B);
        if (!a || !a->last_update || now_s - a->last_update > OVL_FRESH_S) continue;
        long w = plug_power_w(ie);
        if (w < OVL_MIN_W) continue;
        ovl_item_t it = {};
        snprintf(it.id, sizeof(it.id), "%016llX", (unsigned long long)ie);
        plug_name(ie, it.name, sizeof(it.name));
        if (!it.name[0]) strlcpy(it.name, it.id, sizeof(it.name));
        char v[8];
        onoff_value(ie, v, sizeof(v));
        it.on = is_on(v);
        it.w = w;
        ovl_insert(top, &n, &it);
    }
    free(evse_ieee);

    lock();
    cJSON *ca = cJSON_AddArrayToObject(root, "consumers");
    for (int i = 0; i < n; i++) {
        top[i].shed = ovl_shed_locked(top[i].id, top[i].evse);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", top[i].id);
        cJSON_AddStringToObject(o, "name", top[i].name);
        cJSON_AddNumberToObject(o, "w", top[i].w);
        cJSON_AddStringToObject(o, "kind", top[i].evse ? "evse" : "plug");
        cJSON_AddBoolToObject(o, "on", top[i].on);
        cJSON_AddBoolToObject(o, "shed", top[i].shed);
        cJSON_AddItemToArray(ca, o);
    }
    free(top);

    // Delestage : configure, en cours, paliers appliques et le suivant
    const cfg_general_t *g = cfg_get_general();
    cJSON *d = cJSON_AddObjectToObject(root, "delestage");
    cJSON_AddBoolToObject(d, "configured", s_ntier > 0);
    cJSON_AddBoolToObject(d, "active", s_active);
    if (s_since[0]) cJSON_AddStringToObject(d, "since", s_since); else cJSON_AddNullToObject(d, "since");
    cJSON_AddStringToObject(d, "trigger", TRIGGER_KEY[s_trigger]);
    cJSON_AddNumberToObject(d, "linkyPercent", s_linky_pct);
    cJSON_AddNumberToObject(d, "stepSeconds", s_trigger == TR_MINUTE ? STEP_MINUTE_S : STEP_LINKY_S);
    cJSON_AddNumberToObject(d, "restoreMinutes", g->delestage_restore_min);
    cJSON_AddNumberToObject(d, "restorePercent", g->delestage_restore_pct);
    cJSON *ap = cJSON_AddArrayToObject(d, "applied");
    for (int i = 0; i < s_applied && i < s_ntier; i++) {
        char name[40], act[32];
        tier_name(&s_tier[i], name, sizeof(name));
        tier_action(&s_tier[i], act, sizeof(act));
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", name);
        cJSON_AddStringToObject(o, "action", act);
        cJSON_AddItemToArray(ap, o);
    }
    if (s_applied < s_ntier) {
        char name[40], act[32];
        tier_name(&s_tier[s_applied], name, sizeof(name));
        tier_action(&s_tier[s_applied], act, sizeof(act));
        cJSON *o = cJSON_AddObjectToObject(d, "next");
        cJSON_AddNumberToObject(o, "tier", s_applied + 1);
        cJSON_AddStringToObject(o, "name", name);
        cJSON_AddStringToObject(o, "action", act);
    } else {
        cJSON_AddNullToObject(d, "next");
    }
    unlock();
    return root;
}

esp_err_t delestage_consumer_off(const char *kind, const char *id, char *msg, size_t len)
{
    if (!kind || !id || !id[0]) { snprintf(msg, len, "Appareil manquant"); return ESP_ERR_INVALID_ARG; }
    if (!strcmp(kind, "evse")) {
        esp_err_t e = ocpp_do("stop", id, NULL, NULL, 0, msg, len);
        if (e == ESP_OK) snprintf(msg, len, "Arr\xC3\xAAt de la charge demand\xC3\xA9");
        return e;
    }
    if (strcmp(kind, "plug") != 0) { snprintf(msg, len, "Type inconnu"); return ESP_ERR_INVALID_ARG; }
    uint64_t ie = ieee_of(id);
    if (!ie || !plug_known(ie) || !device_data_get_attr(ie, 0x0006, 0x0000)) {
        snprintf(msg, len, "Appareil introuvable");
        return ESP_ERR_NOT_FOUND;
    }
    send_onoff(ie, false);
    snprintf(msg, len, "Extinction demand\xC3\xA9" "e");
    return ESP_OK;
}
