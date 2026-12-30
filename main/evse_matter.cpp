// ============================================================================
// Bornes de recharge OCPP publiees en Energy EVSE Matter (issue #165)
//
// Chaque borne approuvee dont l'option "Publier aussi comme borne de recharge
// Matter" est cochee (page Bornes) recoit un endpoint Energy EVSE (0x050C),
// avec son Electrical Sensor, EN PLUS de l'endpoint On/Off de l'appareil IP
// "OCPP-Borne" : les controleurs sans EVSE (Alexa...) gardent la marche/arret.
//
// Etat : copie ocpp_evse_get() a chaque changement signale par la passerelle
// (ocpp_evse_set_listener), traduite dans les valeurs Matter puis publiee par
// matter_bridge_evse_push(). Commandes : EnableCharging, Disable et
// UserMaximumChargeCurrent passent par ocpp_evse_command() /
// ocpp_set_currents(), dans la tache de ce module (jamais la tache CHIP).
// Le delestage (profil 43) reste prioritaire : SupplyState l'indique.
//
// Session Matter : du branchement au debranchement du vehicule (SessionID
// augmente a chaque branchement, garde dans evse_matter.json avec l'endpoint).
//
// La tache n'est creee qu'a la premiere borne a publier (#203), puis reste.
// ============================================================================

#include "evse_matter.h"
#include "ocpp.h"
#include "matter_bridge.h"
#include "matter_device_manager.h"

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "EVSE_MATTER";

#define EM_UID_BASE   0x4C58455600000000ULL      // UniqueID Matter : "LXEV" + empreinte de l'identifiant OCPP
#define EM_PATH       "/littlefs/config/evse_matter.json"
#define EM_TICK_MS    15000                      // duree de session, echeance de EnableCharging

// StateEnum, SupplyStateEnum, FaultStateEnum du cluster Energy EVSE
enum { ST_NOT_PLUGGED = 0, ST_NO_DEMAND = 1, ST_DEMAND = 2, ST_CHARGING = 3, ST_ENDING = 5, ST_FAULT = 6 };
enum { SU_DISABLED = 0, SU_CHARGING = 1, SU_ERROR = 3 };
enum { FA_NONE = 0, FA_METER = 1, FA_OVER_V = 2, FA_UNDER_V = 3, FA_OVER_I = 4, FA_GROUND = 7,
       FA_OVER_TEMP = 15, FA_OTHER = 0xFF };

typedef struct {
    char     id[33];
    char     name[33];
    int      ep;                 // endpoint Matter (0 : aucun)
    bool     created;
    uint32_t sess;               // derniere SessionID attribuee (0 : aucune)
    bool     plugged;            // vehicule branche (session Matter ouverte)
    bool     tx_seen;            // une session OCPP a commence depuis le branchement
    int64_t  plug_us;            // branchement (esp_timer), 0 : inconnu (box redemarree)
    uint32_t dur_s;              // duree de la session (figee au debranchement)
    uint8_t  state;              // dernier StateEnum publie
} em_t;

typedef struct {
    uint8_t kind;                // 0 : synchronisation, 1 : commande Matter
    uint8_t cmd;                 // matter_virtual_cmd_t
    int     ep;
    int32_t amps;
} em_msg_t;

static em_t          s_e[OCPP_MAX_CP];
static int           s_n;
static volatile int  s_eps[OCPP_MAX_CP];         // copie lue par la tache CHIP
static QueueHandle_t s_q;
static SemaphoreHandle_t s_start_mx;             // creation de la tache (plusieurs taches appelantes)
static TaskHandle_t volatile s_task;             // NULL : aucune borne publiee jusqu'ici
static bool          s_loaded;

static uint64_t uid_of(const char *id)
{
    uint32_t h = 2166136261u;                    // FNV-1a 32 bits
    for (const char *p = id; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    return EM_UID_BASE | h;
}

static em_t *find(const char *id)
{
    for (int i = 0; i < s_n; i++) if (!strcmp(s_e[i].id, id)) return &s_e[i];
    return NULL;
}

// --- Fichier : endpoint et derniere session de chaque borne ------------------

static void load(void)
{
    s_loaded = true;
    FILE *f = fopen(EM_PATH, "r");
    if (!f) return;
    char buf[1024];
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[len] = 0;
    cJSON *j = cJSON_Parse(buf);
    const cJSON *it;
    cJSON_ArrayForEach(it, j) {
        if (s_n >= OCPP_MAX_CP || !it->string) break;
        em_t *e = &s_e[s_n++];
        memset(e, 0, sizeof(*e));
        strlcpy(e->id, it->string, sizeof(e->id));
        const cJSON *ep = cJSON_GetObjectItem(it, "ep");
        const cJSON *ss = cJSON_GetObjectItem(it, "sess");
        const cJSON *pl = cJSON_GetObjectItem(it, "plugged");
        e->ep = cJSON_IsNumber(ep) ? ep->valueint : 0;
        e->sess = cJSON_IsNumber(ss) ? (uint32_t)ss->valuedouble : 0;
        e->plugged = cJSON_IsTrue(pl);
    }
    cJSON_Delete(j);
}

static void save(void)
{
    cJSON *j = cJSON_CreateObject();
    for (int i = 0; i < s_n; i++) {
        cJSON *o = cJSON_AddObjectToObject(j, s_e[i].id);
        cJSON_AddNumberToObject(o, "ep", s_e[i].ep);
        cJSON_AddNumberToObject(o, "sess", s_e[i].sess);
        cJSON_AddBoolToObject(o, "plugged", s_e[i].plugged);
    }
    char *t = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!t) return;
    FILE *f = fopen(EM_PATH ".tmp", "w");
    if (f) {
        bool ok = fputs(t, f) >= 0;
        ok = (fclose(f) == 0) && ok;
        if (ok) {
            remove(EM_PATH);
            rename(EM_PATH ".tmp", EM_PATH);
        }
    }
    free(t);
}

// --- Traduction OCPP -> Matter ----------------------------------------------

static uint8_t fault_of(const ocpp_evse_t *b)
{
    const char *e = b->error;
    if (!e[0]) return b->status == OCPP_ST_FAULTED ? FA_OTHER : FA_NONE;
    if (!strcmp(e, "GroundFailure")) return FA_GROUND;
    if (!strcmp(e, "HighTemperature")) return FA_OVER_TEMP;
    if (!strcmp(e, "OverCurrentFailure")) return FA_OVER_I;
    if (!strcmp(e, "OverVoltage")) return FA_OVER_V;
    if (!strcmp(e, "UnderVoltage")) return FA_UNDER_V;
    if (!strcmp(e, "PowerMeterFailure")) return FA_METER;
    return FA_OTHER;
}

/** StateEnum d'apres l'etat OCPP ; -1 : inconnu (borne deconnectee), l'etat precedent reste. */
static int state_of(const ocpp_evse_t *b)
{
    switch (b->status) {
    case OCPP_ST_PREPARING:      return ST_NO_DEMAND;     // branche, en attente du demarrage
    case OCPP_ST_CHARGING:       return ST_CHARGING;
    case OCPP_ST_SUSPENDED_EVSE: return ST_DEMAND;        // le vehicule demande, la borne retient (0 A)
    case OCPP_ST_SUSPENDED_EV:   return ST_NO_DEMAND;     // le vehicule ne prend plus
    case OCPP_ST_FINISHING:      return ST_ENDING;
    case OCPP_ST_FAULTED:        return ST_FAULT;
    case OCPP_ST_AVAILABLE:
    case OCPP_ST_RESERVED:
    case OCPP_ST_UNAVAILABLE:    return ST_NOT_PLUGGED;
    default:                     return -1;
    }
}

static bool is_plugged(uint8_t st)
{
    return st == ST_NO_DEMAND || st == ST_DEMAND || st == ST_CHARGING || st == ST_ENDING;
}

static void publish(em_t *e, const ocpp_evse_t *b, bool *dirty)
{
    int st = state_of(b);
    uint8_t state = st >= 0 ? (uint8_t)st : e->state;
    int64_t now = esp_timer_get_time();

    // Session Matter : du branchement au debranchement. Un defaut ne la ferme pas.
    if (st >= 0 && st != ST_FAULT) {
        bool pl = is_plugged(state);
        if (pl && !e->plugged) {
            e->sess++;
            e->plugged = true;
            e->tx_seen = false;
            e->plug_us = now;
            e->dur_s = 0;
            *dirty = true;
            ESP_LOGI(TAG, "%s : vehicule branche, session %lu", e->id, (unsigned long)e->sess);
        } else if (!pl && e->plugged) {
            e->plugged = false;
            *dirty = true;
            ESP_LOGI(TAG, "%s : vehicule debranche, session %lu (%lu s)", e->id, (unsigned long)e->sess,
                     (unsigned long)e->dur_s);
        }
    }
    if (e->plugged && b->tx) e->tx_seen = true;
    if (e->plugged) {
        if (!e->plug_us) {
            // Box redemarree pendant la session : reprise au debut de la session OCPP si connu
            time_t t = time(NULL);
            if (b->tx_start > 0 && t > b->tx_start) e->plug_us = now - (int64_t)(t - b->tx_start) * 1000000;
            else e->plug_us = now;
        }
        e->dur_s = (uint32_t)((now - e->plug_us) / 1000000);
    }

    int eff = b->shed_a >= 0 ? b->shed_a : b->limit_a;        // le delestage l'emporte
    matter_evse_state_t m = {};
    m.state = state;
    m.fault = fault_of(b);
    if (!b->connected || b->status == OCPP_ST_UNAVAILABLE || b->status == OCPP_ST_FAULTED) m.supply = SU_ERROR;
    else m.supply = eff == 0 ? SU_DISABLED : SU_CHARGING;
    m.circuit_ma = (int64_t)b->circuit_a * 1000;
    m.min_ma = (int64_t)b->min_a * 1000;
    m.user_max_ma = (int64_t)b->max_a * 1000;
    int max_a = eff < 0 ? b->max_a : (eff < b->max_a ? eff : b->max_a);
    m.max_ma = (int64_t)max_a * 1000;
    m.has_session = e->sess > 0;
    m.session_id = e->sess;
    m.session_duration_s = e->dur_s;
    // Energie de la session : celle de la session OCPP commencee depuis le branchement
    m.session_energy_mwh = (e->tx_seen && b->session_wh > 0) ? (int64_t)(b->session_wh * 1000.0) : 0;
    m.power_mw = b->power_w >= 0 ? (int64_t)(b->power_w * 1000.0) : -1;
    m.voltage_mv = b->voltage_v >= 0 ? (int64_t)(b->voltage_v * 1000.0) : -1;
    m.current_ma = b->current_a >= 0 ? (int64_t)(b->current_a * 1000.0) : -1;
    // Puissance apparente : OCPP n'a pas de mesure courante en VA. Tension x
    // courant (max des phases) x phases en charge, jamais sous la puissance
    // active ; sans tension, la puissance active (facteur de puissance ~1).
    double va = -1;
    if (b->voltage_v >= 0 && b->current_a >= 0) va = b->voltage_v * b->current_a * (b->phases > 1 ? b->phases : 1);
    if (b->power_w >= 0 && b->power_w > va) va = b->power_w;
    m.apparent_mva = va >= 0 ? (int64_t)(va * 1000.0) : -1;
    m.energy_wh = b->energy_wh >= 0 ? (int64_t)b->energy_wh : -1;
    matter_bridge_evse_push(e->ep, &m);
    e->state = state;
}

// --- Synchronisation ----------------------------------------------------------

static void eps_rebuild(void)
{
    for (int i = 0; i < OCPP_MAX_CP; i++) s_eps[i] = (i < s_n && s_e[i].created) ? s_e[i].ep : 0;
}

static void sync(void)
{
    if (!matter_bridge_is_started()) return;
    if (!s_loaded) load();
    static ocpp_evse_t list[OCPP_MAX_CP];         // tache unique : pas sur la pile
    int n = ocpp_evse_list(list, OCPP_MAX_CP);
    bool dirty = false;

    // 1. Retrait : borne retiree, option decochee, appareil retire de Matter
    //    ou renommee (nom fixe a la creation : recree sur le meme endpoint)
    for (int i = 0; i < s_n;) {
        em_t *e = &s_e[i];
        const ocpp_evse_t *b = NULL;
        for (int k = 0; k < n; k++) if (!strcmp(list[k].id, e->id)) b = &list[k];
        bool want = b && b->matter_evse && !matter_device_manager_is_excluded(uid_of(e->id));
        if (e->created && (!want || strcmp(b->name, e->name))) {
            ESP_LOGI(TAG, "%s : endpoint %d retire", e->id, e->ep);
            matter_bridge_remove_endpoint(e->ep);
            e->created = false;
        }
        if (!b) {                                 // borne oubliee : son entree aussi
            memmove(e, e + 1, sizeof(em_t) * (s_n - i - 1));
            s_n--;
            dirty = true;
            continue;
        }
        i++;
    }

    // 2. Creation, puis etat de chaque borne publiee
    for (int k = 0; k < n; k++) {
        const ocpp_evse_t *b = &list[k];
        if (!b->matter_evse || matter_device_manager_is_excluded(uid_of(b->id))) continue;
        em_t *e = find(b->id);
        if (!e) {
            if (s_n >= OCPP_MAX_CP) continue;
            e = &s_e[s_n++];
            memset(e, 0, sizeof(*e));
            strlcpy(e->id, b->id, sizeof(e->id));
            dirty = true;
        }
        if (!e->created) {
            int ep = matter_bridge_add_evse_endpoint(uid_of(b->id), b->name, e->ep);
            if (ep <= 1) {
                ESP_LOGW(TAG, "%s : endpoint Matter non cree", b->id);
                continue;
            }
            if (ep != e->ep) { e->ep = ep; dirty = true; }
            e->created = true;
            strlcpy(e->name, b->name, sizeof(e->name));
            ESP_LOGI(TAG, "%s : borne Matter (Energy EVSE) sur l'endpoint %d", b->id, ep);
        }
        publish(e, b, &dirty);
    }
    eps_rebuild();
    if (dirty) save();
}

/** Echeance de EnableCharging depassee : charge suspendue. */
static void check_expired(void)
{
    for (int i = 0; i < s_n; i++) {
        if (!s_e[i].created || !matter_bridge_evse_take_expired(s_e[i].ep)) continue;
        char msg[64];
        esp_err_t r = ocpp_evse_command(s_e[i].id, OCPP_EVSE_DISABLE, 0, msg, sizeof(msg));
        ESP_LOGI(TAG, "%s : fin de l'autorisation de charge Matter, suspendue (%s)", s_e[i].id,
                 r == ESP_OK ? "ok" : msg);
    }
}

static void apply_cmd(const em_msg_t *m)
{
    em_t *e = NULL;
    for (int i = 0; i < s_n; i++) if (s_e[i].created && s_e[i].ep == m->ep) e = &s_e[i];
    if (!e) return;
    char msg[80] = "";
    esp_err_t r = ESP_FAIL;
    switch (m->cmd) {
    case MATTER_VCMD_EVSE_ENABLE: {
        int a = m->amps < 6 ? 6 : (m->amps > 80 ? 80 : m->amps);   // ramene ensuite dans [min, max]
        r = ocpp_evse_command(e->id, OCPP_EVSE_ENABLE, a, msg, sizeof(msg));
        ESP_LOGI(TAG, "%s : EnableCharging %d A par Matter", e->id, a);
        break;
    }
    case MATTER_VCMD_EVSE_DISABLE:
        r = ocpp_evse_command(e->id, OCPP_EVSE_DISABLE, 0, msg, sizeof(msg));
        ESP_LOGI(TAG, "%s : Disable par Matter", e->id);
        break;
    case MATTER_VCMD_EVSE_USER_MAX: {
        ocpp_evse_t b;
        if (!ocpp_evse_get(e->id, &b)) return;
        r = ocpp_set_currents(e->id, b.circuit_a, b.min_a, m->amps, -1, msg, sizeof(msg));
        ESP_LOGI(TAG, "%s : courant max %ld A par Matter", e->id, (long)m->amps);
        break;
    }
    default:
        return;
    }
    if (r != ESP_OK) ESP_LOGW(TAG, "%s : commande Matter refusee (%s)", e->id, msg);
    sync();                                       // etat a jour, meme refuse
}

static void task(void *arg)
{
    (void)arg;
    em_msg_t m;
    // Tour regulier d'apres l'heure, pas d'apres le silence de la file : les
    // MeterValues d'une borne en charge reveillent la tache bien plus souvent
    // que EM_TICK_MS, l'echeance de EnableCharging doit quand meme tomber.
    int64_t next = esp_timer_get_time() + (int64_t)EM_TICK_MS * 1000;
    for (;;) {
        int64_t now = esp_timer_get_time();
        TickType_t wait = now >= next ? 0 : pdMS_TO_TICKS((next - now) / 1000) + 1;
        if (xQueueReceive(s_q, &m, wait) == pdTRUE) {
            if (m.kind == 1) apply_cmd(&m);
            else sync();
        }
        now = esp_timer_get_time();
        if (now >= next) {
            next = now + (int64_t)EM_TICK_MS * 1000;
            check_expired();
            sync();                               // duree de session, rappel manque
        }
    }
}

/** Commande d'un controleur (tache CHIP) sur l'un de nos endpoints : mise en file. */
static esp_err_t command_cb(int ep, matter_virtual_cmd_t cmd, int32_t value, const matter_wh_boost_t *boost)
{
    (void)boost;
    bool ours = false;
    for (int i = 0; i < OCPP_MAX_CP && !ours; i++) ours = (ep > 1 && s_eps[i] == ep);
    if (!ours) return ESP_ERR_NOT_FOUND;
    if (cmd != MATTER_VCMD_EVSE_ENABLE && cmd != MATTER_VCMD_EVSE_DISABLE && cmd != MATTER_VCMD_EVSE_USER_MAX)
        return ESP_ERR_NOT_SUPPORTED;
    em_msg_t m = { 1, (uint8_t)cmd, ep, value };
    if (!s_q || xQueueSend(s_q, &m, 0) != pdTRUE) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

/**
 * Ecriture d'attribut d'un controleur (rappel PRE_UPDATE, tache CHIP) : sur nos
 * endpoints, on laisse passer, l'Instance EVSE traite l'ecriture
 * (SetUserMaximumChargeCurrent) ; sinon le pont la renverrait vers les
 * appareils Zigbee, qui ne connaissent pas l'endpoint, et la refuserait.
 */
static esp_err_t write_cb(int ep, uint32_t cluster, uint32_t attr, int32_t value, bool is_null)
{
    (void)cluster; (void)attr; (void)value; (void)is_null;
    for (int i = 0; i < OCPP_MAX_CP; i++)
        if (ep > 1 && s_eps[i] == ep) return ESP_OK;
    return ESP_ERR_NOT_FOUND;
}

/** Changement d'une borne (tache du serveur web ou tache OCPP) : court, sans attente. */
static void on_change(const char *id, void *ctx)
{
    (void)id;
    (void)ctx;
    evse_matter_refresh();
}

/** Au moins une borne approuvee a publier en Energy EVSE. */
static bool needed(void)
{
    ocpp_evse_t *l = (ocpp_evse_t *)calloc(OCPP_MAX_CP, sizeof(*l));   // tas : pile de l'appelant inconnue
    if (!l) return false;
    int n = ocpp_evse_list(l, OCPP_MAX_CP);
    bool yes = false;
    for (int i = 0; i < n && !yes; i++) yes = l[i].matter_evse;
    free(l);
    return yes;
}

/** Cree la tache a la premiere borne a publier (5 Ko de RAM interne). Echec : nouvel essai au prochain changement. */
static bool task_ready(void)
{
    if (s_task) return true;
    if (!needed()) return false;
    xSemaphoreTake(s_start_mx, portMAX_DELAY);
    if (!s_task) {
        TaskHandle_t t = NULL;
        if (xTaskCreate(task, "evse_matter", 4608, NULL, 4, &t) == pdPASS) s_task = t;
        else ESP_LOGE(TAG, "Tache non creee (RAM interne insuffisante)");
    }
    xSemaphoreGive(s_start_mx);
    return s_task != NULL;
}

void evse_matter_refresh(void)
{
    if (!s_q || !task_ready()) return;
    em_msg_t m = { 0, 0, 0, 0 };
    xQueueSend(s_q, &m, 0);                       // file pleine : le tour de 15 s rattrape
}

void evse_matter_start(void)
{
    if (s_q) return;
    if (!s_start_mx) s_start_mx = xSemaphoreCreateMutex();
    if (s_start_mx) s_q = xQueueCreate(16, sizeof(em_msg_t));
    if (!s_q) {
        ESP_LOGE(TAG, "File non creee (RAM interne insuffisante)");
        return;
    }
    matter_bridge_set_virtual_command_cb(command_cb);
    matter_bridge_set_virtual_write_cb(write_cb);
    ocpp_evse_set_listener(on_change, NULL);
    ocpp_set_matter_evse_available(true);
    evse_matter_refresh();
}
