// ============================================================================
// Passerelle OCPP 1.6J - voir ocpp.h
//
// Trames OCPP-J : [2, uid, action, charge] (appel), [3, uid, charge]
// (resultat), [4, uid, code, description, details] (erreur).
// Une borne non approuvee ne recoit que "Pending" a son BootNotification ;
// approuvee, sa BootNotification est acceptee (TriggerMessage pour la relancer
// tout de suite), puis la box regle la cadence des mesures (10 s) et demande
// son etat. Les mesures alimentent l'appareil IP "OCPP-Borne" (pilote).
// ============================================================================

#include "ocpp.h"
#include "ip_devices.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "cJSON.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *TAG = "OCPP";

#define CFG_PATH     "/littlefs/config/ocpp.json"
#define MODEL        "OCPP-Borne"
#define ID_TAG       "LiXeeBox"
#define MAX_BLOCKED  8
#define MAX_PEND     6
#define CALL_TO_US   (30LL * 1000000)
#define SETUP_US     (2LL * 1000000)       // reglages envoyes 2 s apres la connexion
#define RX_MAX       8192

static const char *const ST_NAME[] = { "Available", "Preparing", "Charging", "SuspendedEVSE", "SuspendedEV",
                                        "Finishing", "Reserved", "Unavailable", "Faulted" };
#define ST_DISCONNECTED 9

typedef struct { char uid[12]; char action[28]; int64_t sent; int arg; } pend_t;

typedef struct {
    bool     used;
    char     id[33];            // identifiant OCPP (fin de l'URL)
    char     name[33];
    char     pass[33];          // mot de passe OCPP (Basic), "" : aucun
    bool     approved;
    uint64_t ieee;              // appareil IP cree a l'approbation
    // Connexion
    void    *hd;
    int      fd;                // -1 : deconnectee
    char     ip[40];
    int64_t  connected_us, last_rx_us;
    bool     setup_done;
    // Identite (BootNotification)
    char     vendor[24], model[28], serial[32], fw[24];
    // Etat
    int      status_code;       // 0..8 (ST_NAME), 9 deconnectee, -1 inconnu
    char     error[24];
    double   power_w, current_a, voltage_v, energy_wh, offered_a;
    bool     has_power, has_current, has_voltage, has_energy, has_offered;
    int      soc;               // -1 inconnu
    int      phases;
    bool     tx;
    int      tx_id;
    int64_t  tx_start_s;        // debut de session, epoch (0 : inconnu)
    double   tx_start_wh, session_wh;
    int      limit_a;           // dernier courant max demande (-1 : aucun)
    int      shed_req;          // delestage : courant demande par le palier (-1 : aucun)
    int      shed_a;            // delestage : courant envoye (profil 43), au plus limit_a (-1 : aucun)
    int      circuit_a;         // calibre du disjoncteur de la borne (A)
    int      min_a, max_a;      // bornes des commandes de courant (A)
    bool     matter_evse;       // publier aussi comme borne Matter
    uint32_t seq;               // changements signales (ocpp_evse_t)
    uint32_t next_uid;
    pend_t   pend[MAX_PEND];
} cp_t;

static cp_t              s_cp[OCPP_MAX_CP];
static char              s_blocked[MAX_BLOCKED][33];
static bool              s_enabled;
static SemaphoreHandle_t s_mx;
static TaskHandle_t s_task;                 // NULL : aucune borne connectee, tache non creee
static ocpp_send_fn      s_send;
static ocpp_alive_fn     s_alive;
static ocpp_close_fn     s_close;
static int               s_tx_seq;
static uint32_t          s_dirty;          // bornes changees (bit = indice dans s_cp)
static int               s_depth;          // profondeur du verrou (recursif)
static ocpp_evse_cb      s_evse_cb;
static void             *s_evse_ctx;
static bool              s_evse_avail;     // pont Matter capable de publier une borne

static void lock(void)   { xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); s_depth++; }

/** Changement a signaler (sous le verrou). */
static void mark(const cp_t *c) { s_dirty |= 1u << (c - s_cp); }

/**
 * Sortie du verrou ; a la sortie du dernier niveau, les bornes changees
 * sont signalees au rappel, hors du verrou.
 */
static void unlock(void)
{
    if (--s_depth > 0 || !s_dirty) { xSemaphoreGiveRecursive(s_mx); return; }
    char ids[OCPP_MAX_CP][33];
    int n = 0;
    for (int i = 0; i < OCPP_MAX_CP; i++) {
        if (!(s_dirty & (1u << i))) continue;
        s_cp[i].seq++;
        if (s_cp[i].id[0]) strlcpy(ids[n++], s_cp[i].id, sizeof(ids[0]));
    }
    s_dirty = 0;
    ocpp_evse_cb cb = s_evse_cb;
    void *ctx = s_evse_ctx;
    xSemaphoreGiveRecursive(s_mx);
    if (cb) for (int i = 0; i < n; i++) cb(ids[i], ctx);
}
static int64_t now_us(void) { return esp_timer_get_time(); }

// ----------------------------------------------------------------------------
// Outils
// ----------------------------------------------------------------------------

static bool valid_id(const char *id)
{
    if (!id || !id[0] || strlen(id) > 32) return false;
    for (const char *p = id; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr("-_.:", *p)) return false;
    }
    return true;
}

static cp_t *by_id(const char *id)
{
    for (int i = 0; i < OCPP_MAX_CP; i++) if (s_cp[i].used && !strcmp(s_cp[i].id, id)) return &s_cp[i];
    return NULL;
}

static cp_t *by_fd(int fd)
{
    for (int i = 0; i < OCPP_MAX_CP; i++) if (s_cp[i].used && s_cp[i].fd == fd) return &s_cp[i];
    return NULL;
}

static bool blocked(const char *id)
{
    for (int i = 0; i < MAX_BLOCKED; i++) if (s_blocked[i][0] && !strcmp(s_blocked[i], id)) return true;
    return false;
}

static void iso_now(char *out, size_t len)
{
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, len, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring[0]) return atof(v->valuestring);
    return def;
}

static void reset_state(cp_t *c)
{
    c->status_code = -1;
    c->error[0] = '\0';
    c->has_power = c->has_current = c->has_voltage = c->has_energy = c->has_offered = false;
    c->soc = -1;
    c->phases = 0;
    c->limit_a = -1;
    c->shed_req = -1;
    c->shed_a = -1;
    c->circuit_a = 32;
    c->min_a = 6;
    c->max_a = 32;
    c->matter_evse = true;
}

/** Courant demande ramene dans [min, max] de la borne ; 0 (suspension) inchange. */
static int clamp_cur(const cp_t *c, int a)
{
    if (a <= 0) return 0;
    if (a < c->min_a) return c->min_a;
    if (a > c->max_a) return c->max_a;
    return a;
}

// ----------------------------------------------------------------------------
// Fichier
// ----------------------------------------------------------------------------

static void save_locked(void)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "enabled", s_enabled);
    cJSON *a = cJSON_AddArrayToObject(j, "chargers");
    for (int i = 0; i < OCPP_MAX_CP; i++) {
        const cp_t *c = &s_cp[i];
        if (!c->used || !c->approved) continue;
        cJSON *o = cJSON_CreateObject();
        char ie[20];
        snprintf(ie, sizeof(ie), "%016llX", (unsigned long long)c->ieee);
        cJSON_AddStringToObject(o, "id", c->id);
        cJSON_AddStringToObject(o, "name", c->name);
        cJSON_AddStringToObject(o, "pass", c->pass);
        cJSON_AddStringToObject(o, "ieee", ie);
        cJSON_AddNumberToObject(o, "circuit", c->circuit_a);
        cJSON_AddNumberToObject(o, "minA", c->min_a);
        cJSON_AddNumberToObject(o, "maxA", c->max_a);
        cJSON_AddBoolToObject(o, "matterEvse", c->matter_evse);
        cJSON_AddItemToArray(a, o);
    }
    cJSON *b = cJSON_AddArrayToObject(j, "blocked");
    for (int i = 0; i < MAX_BLOCKED; i++) if (s_blocked[i][0]) cJSON_AddItemToArray(b, cJSON_CreateString(s_blocked[i]));
    char *t = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!t) return;
    FILE *f = fopen(CFG_PATH ".tmp", "w");
    bool ok = f && fwrite(t, 1, strlen(t), f) == strlen(t);
    if (f) ok = (fclose(f) == 0) && ok;
    cJSON_free(t);
    // rename remplace la cible d'un coup ; ne la supprimer que s'il echoue
    if (ok && rename(CFG_PATH ".tmp", CFG_PATH) != 0) { remove(CFG_PATH); rename(CFG_PATH ".tmp", CFG_PATH); }
    else remove(CFG_PATH ".tmp");
}

static void load_locked(void)
{
    FILE *f = fopen(CFG_PATH, "r");
    if (!f) return;
    char *buf = (char *)malloc(4096);
    size_t n = buf ? fread(buf, 1, 4095, f) : 0;
    fclose(f);
    if (!buf) return;
    buf[n] = '\0';
    cJSON *j = cJSON_Parse(buf);
    free(buf);
    s_enabled = cJSON_IsTrue(cJSON_GetObjectItem(j, "enabled"));
    int k = 0;
    const cJSON *o;
    cJSON_ArrayForEach(o, cJSON_GetObjectItem(j, "chargers")) {
        const char *id = jstr(o, "id");
        if (k >= OCPP_MAX_CP || !valid_id(id)) continue;
        cp_t *c = &s_cp[k++];
        memset(c, 0, sizeof(*c));
        c->used = true;
        c->approved = true;
        c->fd = -1;
        strlcpy(c->id, id, sizeof(c->id));
        strlcpy(c->name, jstr(o, "name") ? jstr(o, "name") : id, sizeof(c->name));
        if (jstr(o, "pass")) strlcpy(c->pass, jstr(o, "pass"), sizeof(c->pass));
        if (jstr(o, "ieee")) c->ieee = strtoull(jstr(o, "ieee"), NULL, 16);
        reset_state(c);
        int ci = (int)jnum(o, "circuit", 32), mi = (int)jnum(o, "minA", 6), ma = (int)jnum(o, "maxA", 32);
        if (ci >= 6 && ci <= 80 && mi >= 6 && mi <= ma && ma <= ci) { c->circuit_a = ci; c->min_a = mi; c->max_a = ma; }
        const cJSON *me = cJSON_GetObjectItem(o, "matterEvse");
        if (cJSON_IsBool(me)) c->matter_evse = cJSON_IsTrue(me);
    }
    k = 0;
    cJSON_ArrayForEach(o, cJSON_GetObjectItem(j, "blocked")) {
        if (k < MAX_BLOCKED && cJSON_IsString(o) && valid_id(o->valuestring)) strlcpy(s_blocked[k++], o->valuestring, 33);
    }
    cJSON_Delete(j);
}

// ----------------------------------------------------------------------------
// Envoi
// ----------------------------------------------------------------------------

static void send_arr(cp_t *c, cJSON *arr)
{
    char *t = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!t) return;
    if (s_send && c->fd >= 0) {
        if (s_send(c->hd, c->fd, t) != ESP_OK) ESP_LOGW(TAG, "%s : envoi impossible", c->id);
        else ESP_LOGD(TAG, "%s <- %s", c->id, t);
    }
    cJSON_free(t);
}

static void reply(cp_t *c, const char *uid, cJSON *payload)
{
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateNumber(3));
    cJSON_AddItemToArray(a, cJSON_CreateString(uid));
    cJSON_AddItemToArray(a, payload ? payload : cJSON_CreateObject());
    send_arr(c, a);
}

static void reply_error(cp_t *c, const char *uid, const char *code, const char *desc)
{
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateNumber(4));
    cJSON_AddItemToArray(a, cJSON_CreateString(uid));
    cJSON_AddItemToArray(a, cJSON_CreateString(code));
    cJSON_AddItemToArray(a, cJSON_CreateString(desc));
    cJSON_AddItemToArray(a, cJSON_CreateObject());
    send_arr(c, a);
}

/** Appel vers la borne ; arg : contexte pour le resultat (nouvel essai...). */
static esp_err_t call(cp_t *c, const char *action, cJSON *payload, int arg)
{
    if (c->fd < 0) { cJSON_Delete(payload); return ESP_ERR_INVALID_STATE; }
    pend_t *p = NULL;
    int64_t now = now_us();
    for (int i = 0; i < MAX_PEND && !p; i++) if (!c->pend[i].uid[0] || now - c->pend[i].sent > CALL_TO_US) p = &c->pend[i];
    if (!p) p = &c->pend[0];
    snprintf(p->uid, sizeof(p->uid), "lx%lu", (unsigned long)++c->next_uid);
    strlcpy(p->action, action, sizeof(p->action));
    p->sent = now;
    p->arg = arg;
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateNumber(2));
    cJSON_AddItemToArray(a, cJSON_CreateString(p->uid));
    cJSON_AddItemToArray(a, cJSON_CreateString(action));
    cJSON_AddItemToArray(a, payload ? payload : cJSON_CreateObject());
    send_arr(c, a);
    ESP_LOGI(TAG, "%s <- %s", c->id, action);
    return ESP_OK;
}

static void change_config(cp_t *c, const char *key, const char *value, int arg)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "key", key);
    cJSON_AddStringToObject(p, "value", value);
    call(c, "ChangeConfiguration", p, arg);
}

static void trigger(cp_t *c, const char *msg)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "requestedMessage", msg);
    call(c, "TriggerMessage", p, 0);
}

#define MV_FULL  "Energy.Active.Import.Register,Power.Active.Import,Current.Import,Voltage,Current.Offered,SoC"
#define MV_BASIC "Energy.Active.Import.Register,Power.Active.Import,Current.Import"

/**
 * Courant du profil 43 : celui du palier, mais jamais au-dessus de la limite
 * reglee. Le profil 43 (niveau 1) l'emporte sur le 42 : sans ce minimum, un
 * palier a 6 A ferait reprendre une charge en pause (limite 0 A).
 */
static int shed_eff(const cp_t *c)
{
    if (c->shed_req < 0) return -1;
    return (c->limit_a >= 0 && c->limit_a < c->shed_req) ? c->limit_a : c->shed_req;
}

/**
 * Courant max (A) : profil par defaut des sessions, sans date (Relative) puis
 * date (Absolute) si refuse. shed : profil du delestage (id 43, niveau 1, au-
 * dessus de la limite reglee, id 42 niveau 0).
 */
static void set_profile(cp_t *c, int amps, bool absolute, bool shed)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "connectorId", 1);
    cJSON *pr = cJSON_AddObjectToObject(p, "csChargingProfiles");
    cJSON_AddNumberToObject(pr, "chargingProfileId", shed ? 43 : 42);
    cJSON_AddNumberToObject(pr, "stackLevel", shed ? 1 : 0);
    cJSON_AddStringToObject(pr, "chargingProfilePurpose", "TxDefaultProfile");
    cJSON_AddStringToObject(pr, "chargingProfileKind", absolute ? "Absolute" : "Relative");
    cJSON *sc = cJSON_AddObjectToObject(pr, "chargingSchedule");
    if (absolute) {
        char ts[24];
        iso_now(ts, sizeof(ts));
        cJSON_AddStringToObject(sc, "startSchedule", ts);
    }
    cJSON_AddStringToObject(sc, "chargingRateUnit", "A");
    cJSON *per = cJSON_AddArrayToObject(sc, "chargingSchedulePeriod");
    cJSON *e = cJSON_CreateObject();
    cJSON_AddNumberToObject(e, "startPeriod", 0);
    cJSON_AddNumberToObject(e, "limit", amps);
    cJSON_AddItemToArray(per, e);
    if (shed) c->shed_a = amps;
    else c->limit_a = amps;
    mark(c);
    // arg : 1 limite sans date, 2 avec date, 3 delestage sans date, 4 avec date
    call(c, "SetChargingProfile", p, (shed ? 2 : 0) + (absolute ? 2 : 1));
    // Limite changee pendant un delestage : profil 43 recalcule (pause, reprise)
    if (!shed && c->shed_req >= 0 && shed_eff(c) != c->shed_a) set_profile(c, shed_eff(c), false, true);
}

static void set_limit(cp_t *c, int amps, bool absolute) { set_profile(c, amps, absolute, false); }

// ----------------------------------------------------------------------------
// Reception
// ----------------------------------------------------------------------------

static int status_code(const char *s)
{
    for (int i = 0; s && i < 9; i++) if (!strcmp(s, ST_NAME[i])) return i;
    return -1;
}

static void meter_values(cp_t *c, const cJSON *p)
{
    double p_total = -1, p_sum = 0, i_max = -1, i_one = -1, v_sum = 0, v_one = -1;
    int p_n = 0, i_n = 0, v_n = 0;
    const cJSON *mv, *sv;
    cJSON_ArrayForEach(mv, cJSON_GetObjectItem(p, "meterValue")) {
        cJSON_ArrayForEach(sv, cJSON_GetObjectItem(mv, "sampledValue")) {
            const char *val = jstr(sv, "value");
            if (!val) continue;
            const char *meas = jstr(sv, "measurand") ? jstr(sv, "measurand") : "Energy.Active.Import.Register";
            const char *unit = jstr(sv, "unit") ? jstr(sv, "unit") : "";
            const char *phase = jstr(sv, "phase") ? jstr(sv, "phase") : "";
            const char *loc = jstr(sv, "location") ? jstr(sv, "location") : "";
            if (!strcmp(loc, "EV") && strcmp(meas, "SoC")) continue;   // mesures cote vehicule
            double v = atof(val);
            bool kilo = !strncasecmp(unit, "k", 1);
            if (!strcmp(meas, "Energy.Active.Import.Register")) {
                if (!phase[0]) { c->energy_wh = kilo ? v * 1000 : v; c->has_energy = true; }
            } else if (!strcmp(meas, "Power.Active.Import")) {
                double w = kilo ? v * 1000 : v;
                if (phase[0]) { p_sum += w; p_n++; } else p_total = w;
            } else if (!strcmp(meas, "Current.Import")) {
                if (phase[0] && strcmp(phase, "N")) { if (v > i_max) i_max = v; if (v > 0.5) i_n++; }
                else if (!phase[0]) i_one = v;
            } else if (!strcmp(meas, "Voltage")) {
                if (phase[0]) { v_sum += v; v_n++; } else v_one = v;
            } else if (!strcmp(meas, "Current.Offered")) {
                c->offered_a = v;
                c->has_offered = true;
            } else if (!strcmp(meas, "SoC")) {
                c->soc = (int)lround(v);
            }
        }
    }
    if (p_total >= 0) { c->power_w = p_total; c->has_power = true; }
    else if (p_n) { c->power_w = p_sum; c->has_power = true; }
    if (i_max >= 0) { c->current_a = i_max; c->has_current = true; c->phases = i_n; }
    else if (i_one >= 0) { c->current_a = i_one; c->has_current = true; }
    if (v_n) { c->voltage_v = v_sum / v_n; c->has_voltage = true; }
    else if (v_one >= 0) { c->voltage_v = v_one; c->has_voltage = true; }
    // Session en cours inconnue (box redemarree pendant une charge) : reprise
    const cJSON *tid = cJSON_GetObjectItem(p, "transactionId");
    if (cJSON_IsNumber(tid) && !c->tx) {
        c->tx = true;
        c->tx_id = tid->valueint;
        c->tx_start_s = 0;
        c->tx_start_wh = c->has_energy ? c->energy_wh : 0;
    }
    if (c->tx && c->has_energy && c->energy_wh >= c->tx_start_wh) c->session_wh = c->energy_wh - c->tx_start_wh;
    mark(c);
}

static void handle_call(cp_t *c, const char *uid, const char *action, const cJSON *p)
{
    char ts[24];
    iso_now(ts, sizeof(ts));
    if (!c->approved && strcmp(action, "BootNotification") && strcmp(action, "Heartbeat")) {
        reply_error(c, uid, "SecurityError", "Borne non approuvee par la LiXee-Box");
        return;
    }
    cJSON *r = cJSON_CreateObject();
    if (!strcmp(action, "BootNotification")) {
        strlcpy(c->vendor, jstr(p, "chargePointVendor") ? jstr(p, "chargePointVendor") : "", sizeof(c->vendor));
        strlcpy(c->model, jstr(p, "chargePointModel") ? jstr(p, "chargePointModel") : "", sizeof(c->model));
        strlcpy(c->serial, jstr(p, "chargePointSerialNumber") ? jstr(p, "chargePointSerialNumber") : "", sizeof(c->serial));
        strlcpy(c->fw, jstr(p, "firmwareVersion") ? jstr(p, "firmwareVersion") : "", sizeof(c->fw));
        cJSON_AddStringToObject(r, "status", c->approved ? "Accepted" : "Pending");
        cJSON_AddStringToObject(r, "currentTime", ts);
        cJSON_AddNumberToObject(r, "interval", c->approved ? 60 : 30);
        if (c->approved) c->setup_done = false;            // reglages renvoyes (borne redemarree)
        ESP_LOGI(TAG, "%s : %s %s (%s), %s", c->id, c->vendor, c->model, c->serial, c->approved ? "acceptee" : "en attente");
    } else if (!strcmp(action, "Heartbeat")) {
        cJSON_AddStringToObject(r, "currentTime", ts);
    } else if (!strcmp(action, "StatusNotification")) {
        int conn = (int)jnum(p, "connectorId", 1);
        int sc = status_code(jstr(p, "status"));
        const char *err = jstr(p, "errorCode");
        if (conn >= 1 || sc >= 7 || c->status_code < 0) c->status_code = sc;
        strlcpy(c->error, err && strcmp(err, "NoError") ? err : "", sizeof(c->error));
        mark(c);
    } else if (!strcmp(action, "MeterValues")) {
        meter_values(c, p);
    } else if (!strcmp(action, "Authorize")) {
        cJSON_AddItemToObject(r, "idTagInfo", cJSON_CreateObject());
        cJSON_AddStringToObject(cJSON_GetObjectItem(r, "idTagInfo"), "status", "Accepted");
    } else if (!strcmp(action, "StartTransaction")) {
        c->tx = true;
        c->tx_id = ++s_tx_seq;
        time_t t0 = time(NULL);
        c->tx_start_s = t0 > 1700000000 ? (int64_t)t0 : 0;
        c->tx_start_wh = jnum(p, "meterStart", c->has_energy ? c->energy_wh : 0);
        c->session_wh = 0;
        mark(c);
        cJSON_AddNumberToObject(r, "transactionId", c->tx_id);
        cJSON_AddItemToObject(r, "idTagInfo", cJSON_CreateObject());
        cJSON_AddStringToObject(cJSON_GetObjectItem(r, "idTagInfo"), "status", "Accepted");
        ESP_LOGI(TAG, "%s : debut de charge (session %d)", c->id, c->tx_id);
    } else if (!strcmp(action, "StopTransaction")) {
        double stop = jnum(p, "meterStop", -1);
        if (stop >= c->tx_start_wh) c->session_wh = stop - c->tx_start_wh;
        c->tx = false;
        mark(c);
        cJSON_AddItemToObject(r, "idTagInfo", cJSON_CreateObject());
        cJSON_AddStringToObject(cJSON_GetObjectItem(r, "idTagInfo"), "status", "Accepted");
        ESP_LOGI(TAG, "%s : fin de charge, %.0f Wh", c->id, c->session_wh);
    } else if (!strcmp(action, "DataTransfer")) {
        cJSON_AddStringToObject(r, "status", "UnknownVendorId");
    } else if (!strcmp(action, "FirmwareStatusNotification") || !strcmp(action, "DiagnosticsStatusNotification")) {
        // accuse de reception vide
    } else {
        cJSON_Delete(r);
        reply_error(c, uid, "NotImplemented", action);
        return;
    }
    reply(c, uid, r);
}

static void handle_result(cp_t *c, const char *uid, const cJSON *p, bool error)
{
    pend_t *pd = NULL;
    for (int i = 0; i < MAX_PEND && !pd; i++) if (c->pend[i].uid[0] && !strcmp(c->pend[i].uid, uid)) pd = &c->pend[i];
    if (!pd) return;
    const char *st = error ? "erreur" : (jstr(p, "status") ? jstr(p, "status") : "ok");
    bool ok = !error && (!jstr(p, "status") || !strcmp(st, "Accepted"));
    ESP_LOGI(TAG, "%s -> %s : %s", c->id, pd->action, st);
    // Nouveaux essais : mesures de base, puis profil avec date
    if (!ok && !strcmp(pd->action, "ChangeConfiguration") && pd->arg == 1)
        change_config(c, "MeterValuesSampledData", MV_BASIC, 0);
    if (!ok && !strcmp(pd->action, "SetChargingProfile") && pd->arg == 1 && c->limit_a >= 0)
        set_limit(c, c->limit_a, true);
    if (!ok && !strcmp(pd->action, "SetChargingProfile") && pd->arg == 3 && c->shed_a >= 0)
        set_profile(c, c->shed_a, true, true);
    pd->uid[0] = '\0';
}

// ----------------------------------------------------------------------------
// Transport
// ----------------------------------------------------------------------------

void ocpp_set_transport(ocpp_send_fn send, ocpp_alive_fn alive, ocpp_close_fn close)
{
    s_send = send;
    s_alive = alive;
    s_close = close;
}

// Passerelle en service : module OCPP actif et module Appareils IP actif (les
// bornes sont des appareils IP ; couper IP arrete OCPP sans perdre le reglage)
static bool active(void)
{
    return s_enabled && ip_devices_enabled();
}

// Connexion terminee : etat remis a zero, borne non approuvee oubliee
static void lost_locked(cp_t *c, const char *why)
{
    ESP_LOGW(TAG, "%s : %s", c->id, why);
    c->fd = -1;
    c->status_code = ST_DISCONNECTED;
    c->has_power = false;
    mark(c);
    if (!c->approved) c->used = false;
}

// Connexion de la borne coupee par la box
static void drop_locked(cp_t *c, const char *why)
{
    ESP_LOGW(TAG, "%s : connexion fermee (%s)", c->id, why);
    if (s_close) s_close(c->hd, c->fd);
    c->fd = -1;
    c->status_code = ST_DISCONNECTED;
    c->has_power = false;
    mark(c);
}

static bool task_start_locked(void);

static bool auth_ok(const cp_t *c, const char *auth)
{
    if (!c->pass[0]) return true;
    if (!auth || strncasecmp(auth, "Basic ", 6)) return false;
    char plain[72], enc[112];
    size_t n = 0;
    snprintf(plain, sizeof(plain), "%s:%s", c->id, c->pass);
    if (mbedtls_base64_encode((unsigned char *)enc, sizeof(enc) - 1, &n, (const unsigned char *)plain, strlen(plain))) return false;
    enc[n] = '\0';
    const char *got = auth + 6;
    while (*got == ' ') got++;
    return !strcmp(got, enc);
}

bool ocpp_ws_open(void *hd, int fd, const char *cpid, const char *ip, const char *auth, char *why, size_t len)
{
    if (!s_mx) { strlcpy(why, "module OCPP arrete", len); return false; }
    // Numero de socket reutilise : l'ancienne liaison est finie, meme si la
    // tache ne l'a pas encore vue. A faire avant tout controle : sinon by_fd()
    // rendrait l'ancienne borne pour les trames de la nouvelle, qui heriterait
    // de son approbation. Pas de s_close() ici : il fermerait la nouvelle.
    lock();
    cp_t *old = by_fd(fd);
    if (old) lost_locked(old, "liaison perdue (socket reutilise)");
    unlock();
    if (!active()) { strlcpy(why, "module OCPP arrete", len); return false; }
    if (!valid_id(cpid)) { strlcpy(why, "identifiant invalide", len); return false; }
    lock();
    bool ok = false;
    if (blocked(cpid)) {
        strlcpy(why, "borne refusee", len);
    } else {
        cp_t *c = by_id(cpid);
        // Borne deja connectee : un second WebSocket sur le meme identifiant
        // la remplace seulement s'il donne le mot de passe, ou, sans mot de
        // passe, s'il vient de la meme adresse (borne qui redemarre avant
        // que l'ancienne liaison soit vue perdue). Sinon un autre poste du
        // reseau local prendrait la place d'une borne approuvee.
        bool live = c && c->fd >= 0 && (!s_alive || s_alive(c->hd, c->fd));
        if (c && !auth_ok(c, auth)) {
            strlcpy(why, "mot de passe OCPP invalide", len);
        } else if (live && !c->pass[0] && strcmp(c->ip, ip ? ip : "")) {
            snprintf(why, len, "deja connectee depuis %s", c->ip);
        } else {
            if (live) drop_locked(c, "nouvelle connexion de la borne");
            if (!c) {
                for (int i = 0; i < OCPP_MAX_CP && !c; i++) if (!s_cp[i].used) c = &s_cp[i];
                if (c) {
                    memset(c, 0, sizeof(*c));
                    c->used = true;
                    strlcpy(c->id, cpid, sizeof(c->id));
                    strlcpy(c->name, cpid, sizeof(c->name));
                    reset_state(c);
                    ESP_LOGW(TAG, "Nouvelle borne %s (%s) : en attente d'approbation", cpid, ip ? ip : "?");
                }
            }
            if (!c) {
                snprintf(why, len, "%d bornes au plus", OCPP_MAX_CP);
            } else if (!task_start_locked()) {
                strlcpy(why, "memoire insuffisante", len);     // la borne reessaie d'elle-meme
                if (!c->approved) c->used = false;
            } else {
                c->hd = hd;
                c->fd = fd;
                strlcpy(c->ip, ip ? ip : "", sizeof(c->ip));
                c->connected_us = c->last_rx_us = now_us();
                c->setup_done = false;
                if (c->status_code == ST_DISCONNECTED) c->status_code = -1;
                memset(c->pend, 0, sizeof(c->pend));
                ok = true;
                mark(c);
                ESP_LOGI(TAG, "%s connectee (%s)", c->id, c->ip);
            }
        }
    }
    unlock();
    return ok;
}

void ocpp_ws_rx(int fd, const char *text, size_t len)
{
    if (!s_mx) return;
    cJSON *a = cJSON_ParseWithLength(text, len);
    lock();
    cp_t *c = active() ? by_fd(fd) : NULL;            // module arrete : fermee par la tache
    if (c && cJSON_IsArray(a)) {
        c->last_rx_us = now_us();
        const cJSON *t0 = cJSON_GetArrayItem(a, 0), *t1 = cJSON_GetArrayItem(a, 1);
        int type = cJSON_IsNumber(t0) ? t0->valueint : 0;
        const char *uid = cJSON_IsString(t1) ? t1->valuestring : "";
        if (type == 2) {
            const cJSON *act = cJSON_GetArrayItem(a, 2);
            handle_call(c, uid, cJSON_IsString(act) ? act->valuestring : "", cJSON_GetArrayItem(a, 3));
        } else if (type == 3) {
            handle_result(c, uid, cJSON_GetArrayItem(a, 2), false);
        } else if (type == 4) {
            handle_result(c, uid, NULL, true);
        }
    } else if (c) {
        ESP_LOGW(TAG, "%s : trame illisible", c->id);
    }
    unlock();
    cJSON_Delete(a);
}

void ocpp_ws_closed(int fd)
{
    if (!s_mx) return;
    lock();
    cp_t *c = by_fd(fd);
    if (c) lost_locked(c, "deconnectee");
    unlock();
}

// ----------------------------------------------------------------------------
// Pilote des appareils IP (modele OCPP-Borne)
// ----------------------------------------------------------------------------

static esp_err_t drv_fetch(const char *ref, const char *what, char *buf, size_t cap, char *err, size_t err_len)
{
    (void)what;
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    lock();
    cp_t *c = by_id(ref);
    esp_err_t e = ESP_OK;
    if (!c || !c->approved) { strlcpy(err, "borne inconnue", err_len); e = ESP_ERR_NOT_FOUND; }
    else if (c->fd < 0) { strlcpy(err, "borne déconnectée", err_len); e = ESP_FAIL; }
    else {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "connected", true);
        if (c->status_code >= 0) cJSON_AddNumberToObject(o, "statusCode", c->status_code);
        cJSON_AddBoolToObject(o, "charging", c->tx);
        if (c->has_power) cJSON_AddNumberToObject(o, "power", lround(c->power_w));
        if (c->has_current) cJSON_AddNumberToObject(o, "current", c->current_a);
        if (c->has_voltage) cJSON_AddNumberToObject(o, "voltage", c->voltage_v);
        if (c->has_energy) cJSON_AddNumberToObject(o, "energy", lround(c->energy_wh));
        cJSON_AddNumberToObject(o, "session", lround(c->session_wh));
        int lim = c->has_offered ? (int)lround(c->offered_a) : c->limit_a;
        if (lim >= 0) cJSON_AddNumberToObject(o, "limit", lim);
        if (c->soc >= 0) cJSON_AddNumberToObject(o, "soc", c->soc);
        if (!cJSON_PrintPreallocated(o, buf, (int)cap, false)) { strlcpy(err, "mémoire", err_len); e = ESP_ERR_NO_MEM; }
        cJSON_Delete(o);
    }
    unlock();
    return e;
}

/** Commande d'une borne : start, stop, limit=<A>, reset. */
static esp_err_t command_locked(cp_t *c, const char *cmd, char *err, size_t err_len)
{
    if (!c->approved) { strlcpy(err, "borne non approuvée", err_len); return ESP_ERR_INVALID_STATE; }
    if (c->fd < 0) { strlcpy(err, "borne déconnectée", err_len); return ESP_ERR_INVALID_STATE; }
    if (!strcmp(cmd, "start")) {
        if (c->tx) return ESP_OK;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "connectorId", 1);
        cJSON_AddStringToObject(p, "idTag", ID_TAG);
        return call(c, "RemoteStartTransaction", p, 0);
    }
    if (!strcmp(cmd, "stop")) {
        if (!c->tx) return ESP_OK;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "transactionId", c->tx_id);
        return call(c, "RemoteStopTransaction", p, 0);
    }
    if (!strncmp(cmd, "limit=", 6)) {
        int a = atoi(cmd + 6);
        if (a < 0 || a > 80) { strlcpy(err, "courant de 0 à 80 A", err_len); return ESP_ERR_INVALID_ARG; }
        set_limit(c, clamp_cur(c, a), false);
        return ESP_OK;
    }
    if (!strcmp(cmd, "reset")) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "type", "Soft");
        return call(c, "Reset", p, 0);
    }
    strlcpy(err, "commande inconnue", err_len);
    return ESP_ERR_INVALID_ARG;
}

/** Commande Matter / page (ocpp_evse_command), sous le verrou. */
static esp_err_t evse_command_locked(cp_t *c, ocpp_evse_cmd_t cmd, int amps, char *err, size_t err_len)
{
    if (!c->approved) { strlcpy(err, "borne non approuvée", err_len); return ESP_ERR_INVALID_STATE; }
    if (c->fd < 0) { strlcpy(err, "borne déconnectée", err_len); return ESP_ERR_INVALID_STATE; }
    switch (cmd) {
    case OCPP_EVSE_ENABLE:
        if (amps < 6 || amps > 80) { strlcpy(err, "courant de 6 à 80 A", err_len); return ESP_ERR_INVALID_ARG; }
        set_limit(c, clamp_cur(c, amps), false);
        return c->tx ? ESP_OK : command_locked(c, "start", err, err_len);
    case OCPP_EVSE_DISABLE:
        set_limit(c, 0, false);
        return ESP_OK;
    case OCPP_EVSE_LIMIT:
        if (amps < 0 || amps > 80) { strlcpy(err, "courant de 0 à 80 A", err_len); return ESP_ERR_INVALID_ARG; }
        set_limit(c, clamp_cur(c, amps), false);
        return ESP_OK;
    }
    strlcpy(err, "commande inconnue", err_len);
    return ESP_ERR_INVALID_ARG;
}

static esp_err_t drv_action(const char *ref, const char *cmd, char *err, size_t err_len)
{
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    lock();
    cp_t *c = by_id(ref);
    esp_err_t e = c ? command_locked(c, cmd, err, err_len) : ESP_ERR_NOT_FOUND;
    if (!c) strlcpy(err, "borne inconnue", err_len);
    unlock();
    return e;
}

// ----------------------------------------------------------------------------
// Tache : reglages apres connexion, liaisons perdues
// ----------------------------------------------------------------------------

static void ocpp_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        int64_t now = now_us();
        lock();
        for (int i = 0; i < OCPP_MAX_CP; i++) {
            cp_t *c = &s_cp[i];
            if (!c->used || c->fd < 0) continue;
            if (!active()) {                         // module OCPP ou Appareils IP coupe
                drop_locked(c, "module arrete");
                if (!c->approved) c->used = false;
                continue;
            }
            if (s_alive && !s_alive(c->hd, c->fd)) {
                lost_locked(c, "liaison perdue");
                continue;
            }
            // Borne approuvee connectee : cadence des mesures, etat demande
            if (c->approved && !c->setup_done && now - c->connected_us > SETUP_US) {
                c->setup_done = true;
                change_config(c, "MeterValueSampleInterval", "10", 0);
                change_config(c, "MeterValuesSampledData", MV_FULL, 1);
                trigger(c, "StatusNotification");
                trigger(c, "MeterValues");
                // Delestage : limite encore en cours renvoyee, sinon levee. La
                // borne garde le profil 43 : leve pendant qu'elle etait
                // deconnectee (ou box redemarree), il la briderait pour de bon
                if (c->shed_req >= 0) {
                    set_profile(c, shed_eff(c), false, true);
                } else {
                    cJSON *p = cJSON_CreateObject();
                    cJSON_AddNumberToObject(p, "id", 43);
                    call(c, "ClearChargingProfile", p, 0);
                }
            }
        }
        bool stop = true;
        for (int i = 0; i < OCPP_MAX_CP; i++) if (s_cp[i].used && s_cp[i].fd >= 0) stop = false;
        if (stop) s_task = NULL;                    // sous verrou : task_start_locked() peut en creer une autre
        unlock();
        if (stop) break;
    }
    ESP_LOGI(TAG, "Aucune borne connectee : tache terminee");
    vTaskDelete(NULL);
}

/** Tache creee a la connexion d'une borne : elle ne fait rien sans liaison (4,4 Ko de RAM interne). */
static bool task_start_locked(void)
{
    if (s_task) return true;
    if (xTaskCreate(ocpp_task, "ocpp", 4096, NULL, 3, &s_task) == pdPASS) return true;
    s_task = NULL;
    ESP_LOGE(TAG, "Tache impossible a creer (RAM interne)");
    return false;
}

// ----------------------------------------------------------------------------
// API
// ----------------------------------------------------------------------------

esp_err_t ocpp_shed(const char *id, int amps, char *msg, size_t len)
{
    if (!s_mx) { strlcpy(msg, "module OCPP absent", len); return ESP_ERR_INVALID_STATE; }
    if (!active()) { strlcpy(msg, "module Bornes OCPP arrêté", len); return ESP_ERR_INVALID_STATE; }
    lock();
    cp_t *c = id ? by_id(id) : NULL;
    esp_err_t e = ESP_OK;
    if (!c || !c->approved) { strlcpy(msg, "borne inconnue", len); e = ESP_ERR_NOT_FOUND; }
    else if (c->fd < 0) {
        strlcpy(msg, "borne déconnectée", len);
        e = ESP_ERR_INVALID_STATE;
        c->shed_req = amps >= 0 ? amps : -1;      // envoye a la reconnexion
        c->shed_a = shed_eff(c);
        mark(c);
    } else if (amps >= 0) {
        c->shed_req = amps;
        set_profile(c, shed_eff(c), false, true);
        if (c->shed_a < amps) snprintf(msg, len, "%s : %d A (délestage, limite réglée %d A)", c->id, amps, c->shed_a);
        else snprintf(msg, len, "%s : %d A (délestage)", c->id, amps);
    } else {
        c->shed_req = -1;
        c->shed_a = -1;
        mark(c);
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "id", 43);
        call(c, "ClearChargingProfile", p, 0);
        snprintf(msg, len, "%s : délestage levé", c->id);
    }
    unlock();
    return e;
}

bool ocpp_ready(void)
{
    return s_mx != NULL;
}

static void evse_fill(const cp_t *c, ocpp_evse_t *o)
{
    memset(o, 0, sizeof(*o));
    strlcpy(o->id, c->id, sizeof(o->id));
    strlcpy(o->name, c->name[0] ? c->name : c->id, sizeof(o->name));
    o->ieee = c->ieee;
    o->connected = c->fd >= 0;
    o->status = (ocpp_status_t)(c->fd < 0 ? ST_DISCONNECTED : c->status_code);
    strlcpy(o->error, c->error, sizeof(o->error));
    o->tx = c->tx;
    o->tx_id = c->tx ? c->tx_id : 0;
    o->tx_start = c->tx ? c->tx_start_s : 0;
    o->session_wh = c->session_wh;
    o->energy_wh = c->has_energy ? c->energy_wh : -1;
    o->power_w = (c->fd >= 0 && c->has_power) ? c->power_w : -1;
    o->current_a = c->has_current ? c->current_a : -1;
    o->voltage_v = c->has_voltage ? c->voltage_v : -1;
    o->offered_a = c->has_offered ? c->offered_a : -1;
    o->phases = c->phases;
    o->soc = c->soc;
    o->limit_a = c->limit_a;
    o->shed_a = c->shed_a;
    o->circuit_a = c->circuit_a;
    o->min_a = c->min_a;
    o->max_a = c->max_a;
    o->matter_evse = c->matter_evse;
    o->seq = c->seq;
}

int ocpp_evse_list(ocpp_evse_t *out, int max)
{
    if (!s_mx || !out || max <= 0) return 0;
    int n = 0;
    lock();
    for (int i = 0; i < OCPP_MAX_CP && n < max; i++) {
        if (s_cp[i].used && s_cp[i].approved) evse_fill(&s_cp[i], &out[n++]);
    }
    unlock();
    return n;
}

bool ocpp_evse_get(const char *id, ocpp_evse_t *out)
{
    if (!s_mx || !id || !out) return false;
    lock();
    cp_t *c = by_id(id);
    bool ok = c && c->approved;
    if (ok) evse_fill(c, out);
    unlock();
    return ok;
}

esp_err_t ocpp_set_currents(const char *id, int circuit_a, int min_a, int max_a, int matter_evse,
                            char *msg, size_t len)
{
    if (!s_mx) { strlcpy(msg, "module OCPP absent", len); return ESP_ERR_INVALID_STATE; }
    if (circuit_a < 6 || circuit_a > 80) { strlcpy(msg, "Calibre du disjoncteur : de 6 à 80 A", len); return ESP_ERR_INVALID_ARG; }
    if (min_a < 6) { strlcpy(msg, "Courant min : 6 A au moins", len); return ESP_ERR_INVALID_ARG; }
    if (max_a > circuit_a) {
        snprintf(msg, len, "Courant max : au plus %d A (calibre du disjoncteur)", circuit_a);
        return ESP_ERR_INVALID_ARG;
    }
    if (min_a > max_a) { strlcpy(msg, "Courant min : au plus le courant max", len); return ESP_ERR_INVALID_ARG; }
    lock();
    cp_t *c = id ? by_id(id) : NULL;
    esp_err_t e = ESP_OK;
    if (!c || !c->approved) {
        strlcpy(msg, "Borne inconnue", len);
        e = ESP_ERR_NOT_FOUND;
    } else {
        c->circuit_a = circuit_a;
        c->min_a = min_a;
        c->max_a = max_a;
        if (matter_evse >= 0) c->matter_evse = matter_evse != 0;
        // Limite en cours hors des nouvelles bornes : ramenee tout de suite
        if (c->fd >= 0 && c->limit_a > 0 && clamp_cur(c, c->limit_a) != c->limit_a)
            set_limit(c, clamp_cur(c, c->limit_a), false);
        save_locked();
        mark(c);
        strlcpy(msg, "Réglages enregistrés", len);
    }
    unlock();
    return e;
}

void ocpp_set_matter_evse_available(bool on)
{
    s_evse_avail = on;
}

void ocpp_evse_set_listener(ocpp_evse_cb cb, void *ctx)
{
    if (!s_mx) { s_evse_cb = cb; s_evse_ctx = ctx; return; }
    lock();
    s_evse_cb = cb;
    s_evse_ctx = ctx;
    unlock();
}

esp_err_t ocpp_evse_command(const char *id, ocpp_evse_cmd_t cmd, int amps, char *msg, size_t len)
{
    if (!s_mx) { strlcpy(msg, "module OCPP absent", len); return ESP_ERR_INVALID_STATE; }
    if (!active()) { strlcpy(msg, "module Bornes OCPP arrêté", len); return ESP_ERR_INVALID_STATE; }
    char err[96] = "";
    lock();
    cp_t *c = id ? by_id(id) : NULL;
    esp_err_t e = c ? evse_command_locked(c, cmd, amps, err, sizeof(err)) : ESP_ERR_NOT_FOUND;
    unlock();
    if (!c) strlcpy(msg, "borne inconnue", len);
    else if (e == ESP_OK) strlcpy(msg, "Commande envoyée", len);
    else strlcpy(msg, err, len);
    return e;
}

bool ocpp_charger_info(const char *id, char *name, size_t len, double *power_w)
{
    if (!s_mx || !id) return false;
    lock();
    cp_t *c = by_id(id);
    bool ok = c && c->approved;
    if (ok && name && len) strlcpy(name, c->name[0] ? c->name : c->id, len);
    if (ok && power_w) *power_w = (c->fd >= 0 && c->has_power) ? c->power_w : -1;
    unlock();
    return ok;
}

esp_err_t ocpp_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    lock();
    for (int i = 0; i < OCPP_MAX_CP; i++) s_cp[i].fd = -1;
    load_locked();
    unlock();
    s_tx_seq = (int)(time(NULL) % 100000) * 10;    // identifiants de session sans collision apres redemarrage
    ip_devices_set_ocpp_driver(drv_fetch, drv_action);
    ESP_LOGI(TAG, "Passerelle OCPP %s", s_enabled ? "active" : "inactive");
    return ESP_OK;
}

bool ocpp_enabled(void) { return active(); }

esp_err_t ocpp_set_enabled(bool on)
{
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    if (on && !ip_devices_enabled()) return ESP_ERR_INVALID_STATE;
    lock();
    s_enabled = on;
    save_locked();
    unlock();
    return ESP_OK;
}

char *ocpp_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "enabled", s_enabled);
    cJSON_AddBoolToObject(root, "ipOn", ip_devices_enabled());
    cJSON_AddBoolToObject(root, "matterEvseAvail", s_evse_avail);
    cJSON *a = cJSON_AddArrayToObject(root, "chargers");
    int64_t now = now_us();
    if (s_mx) lock();
    for (int i = 0; i < OCPP_MAX_CP; i++) {
        const cp_t *c = &s_cp[i];
        if (!c->used) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", c->id);
        cJSON_AddStringToObject(o, "name", c->name);
        cJSON_AddBoolToObject(o, "approved", c->approved);
        cJSON_AddBoolToObject(o, "connected", c->fd >= 0);
        cJSON_AddBoolToObject(o, "hasPass", c->pass[0] != '\0');
        if (c->ieee) {
            char ie[20];
            snprintf(ie, sizeof(ie), "%016llX", (unsigned long long)c->ieee);
            cJSON_AddStringToObject(o, "ieee", ie);
        }
        cJSON_AddStringToObject(o, "ip", c->ip);
        cJSON_AddStringToObject(o, "vendor", c->vendor);
        cJSON_AddStringToObject(o, "model", c->model);
        cJSON_AddStringToObject(o, "serial", c->serial);
        cJSON_AddStringToObject(o, "fw", c->fw);
        cJSON_AddNumberToObject(o, "statusCode", c->fd < 0 ? ST_DISCONNECTED : c->status_code);
        if (c->error[0]) cJSON_AddStringToObject(o, "error", c->error);
        if (c->has_power) cJSON_AddNumberToObject(o, "power", lround(c->power_w));
        if (c->has_current) cJSON_AddNumberToObject(o, "current", round(c->current_a * 10) / 10);
        if (c->phases) cJSON_AddNumberToObject(o, "phases", c->phases);
        if (c->has_voltage) cJSON_AddNumberToObject(o, "voltage", lround(c->voltage_v));
        if (c->has_energy) cJSON_AddNumberToObject(o, "energy", lround(c->energy_wh));
        cJSON_AddNumberToObject(o, "session", lround(c->session_wh));
        cJSON_AddBoolToObject(o, "tx", c->tx);
        if (c->has_offered) cJSON_AddNumberToObject(o, "offered", round(c->offered_a * 10) / 10);
        if (c->limit_a >= 0) cJSON_AddNumberToObject(o, "limit", c->limit_a);
        if (c->shed_a >= 0) cJSON_AddNumberToObject(o, "shed", c->shed_a);
        cJSON_AddNumberToObject(o, "circuit", c->circuit_a);
        cJSON_AddNumberToObject(o, "minA", c->min_a);
        cJSON_AddNumberToObject(o, "maxA", c->max_a);
        cJSON_AddBoolToObject(o, "matterEvse", c->matter_evse);
        if (c->tx && c->tx_start_s) cJSON_AddNumberToObject(o, "txStart", (double)c->tx_start_s);
        cJSON_AddNumberToObject(o, "seq", c->seq);
        if (c->soc >= 0) cJSON_AddNumberToObject(o, "soc", c->soc);
        if (c->fd >= 0) cJSON_AddNumberToObject(o, "lastRx", (now - c->last_rx_us) / 1000000);
        cJSON_AddItemToArray(a, o);
    }
    cJSON *b = cJSON_AddArrayToObject(root, "blocked");
    for (int i = 0; i < MAX_BLOCKED; i++) if (s_blocked[i][0]) cJSON_AddItemToArray(b, cJSON_CreateString(s_blocked[i]));
    if (s_mx) unlock();
    char *t = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return t;
}

/** MAC locale (02:4F:...) derivee de l'identifiant : cle stable de l'appareil IP. */
static void synth_mac(const char *id, char *out, size_t len)
{
    uint32_t h = 2166136261u;
    for (const char *p = id; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    snprintf(out, len, "024F%08lX", (unsigned long)h);
}

esp_err_t ocpp_do(const char *action, const char *id, const char *name, const char *password, int value,
                  char *msg, size_t len)
{
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    if (!action || !id || !valid_id(id)) { strlcpy(msg, "Borne invalide", len); return ESP_ERR_INVALID_ARG; }
    if (!strcmp(action, "unblock")) {
        lock();
        for (int i = 0; i < MAX_BLOCKED; i++) if (!strcmp(s_blocked[i], id)) s_blocked[i][0] = '\0';
        save_locked();
        unlock();
        strlcpy(msg, "Borne de nouveau acceptée à la connexion", len);
        return ESP_OK;
    }
    lock();
    cp_t *c = by_id(id);
    if (!c) { unlock(); strlcpy(msg, "Borne inconnue", len); return ESP_ERR_NOT_FOUND; }
    esp_err_t e = ESP_OK;
    if (!strcmp(action, "approve")) {
        if (c->approved) { unlock(); strlcpy(msg, "Déjà approuvée", len); return ESP_OK; }
        char cid[33], cname[33], ip[40], mac[16], err[96] = "";
        strlcpy(cid, c->id, sizeof(cid));
        strlcpy(cname, name && name[0] ? name : c->name, sizeof(cname));
        strlcpy(ip, c->ip[0] ? c->ip : "ocpp", sizeof(ip));
        unlock();
        synth_mac(cid, mac, sizeof(mac));
        uint64_t ieee = 0;
        e = ip_devices_add_ref(ip, MODEL, cid, mac, cname, 10, &ieee, err, sizeof(err));
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { snprintf(msg, len, "Appareil impossible : %s", err); return e; }
        lock();
        c = by_id(cid);
        if (c) {
            c->approved = true;
            if (ieee) c->ieee = ieee;
            strlcpy(c->name, cname, sizeof(c->name));
            if (password) strlcpy(c->pass, password, sizeof(c->pass));
            save_locked();
            mark(c);
            if (c->fd >= 0) trigger(c, "BootNotification");      // acceptee tout de suite
        }
        unlock();
        snprintf(msg, len, "%s approuvée : elle apparaît dans vos appareils", cname);
        return ESP_OK;
    }
    if (!strcmp(action, "reject")) {
        for (int i = 0; i < MAX_BLOCKED; i++) {
            if (!s_blocked[i][0]) { strlcpy(s_blocked[i], c->id, sizeof(s_blocked[0])); break; }
        }
        if (!c->approved) {
            // Deja connectee : liaison coupee, sinon elle restait ouverte, sans reponse
            if (c->fd >= 0) drop_locked(c, "borne refusee");
            c->used = false;
        }
        save_locked();
        unlock();
        strlcpy(msg, "Borne refusée", len);
        return ESP_OK;
    }
    if (!strcmp(action, "delete")) {
        uint64_t ieee = c->ieee;
        bool was = c->approved;
        c->approved = false;
        c->ieee = 0;
        if (c->fd < 0) c->used = false;          // connectee : redevient en attente
        save_locked();
        mark(c);
        unlock();
        if (was && ieee) ip_devices_remove(ieee, true);
        strlcpy(msg, "Borne retirée", len);
        return ESP_OK;
    }
    if (!strcmp(action, "settings")) {
        if (name && name[0]) strlcpy(c->name, name, sizeof(c->name));
        if (password) strlcpy(c->pass, password, sizeof(c->pass));
        if (c->approved) save_locked();
        mark(c);
        unlock();
        strlcpy(msg, "Réglages enregistrés", len);
        return ESP_OK;
    }
    char cmd[24], err[96] = "";
    if (!strcmp(action, "enable") || !strcmp(action, "disable")) {
        e = evse_command_locked(c, action[0] == 'e' ? OCPP_EVSE_ENABLE : OCPP_EVSE_DISABLE, value, err, sizeof(err));
        unlock();
        if (e == ESP_OK) strlcpy(msg, "Commande envoyée", len);
        else snprintf(msg, len, "Commande impossible : %s", err);
        return e;
    }
    if (!strcmp(action, "limit")) snprintf(cmd, sizeof(cmd), "limit=%d", value);
    else strlcpy(cmd, action, sizeof(cmd));
    e = command_locked(c, cmd, err, sizeof(err));
    unlock();
    if (e == ESP_OK) strlcpy(msg, "Commande envoyée", len);
    else snprintf(msg, len, "Commande impossible : %s", err);
    return e;
}
