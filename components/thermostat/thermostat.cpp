// ============================================================================
// Thermostats virtuels - portage de virtualThermostat.cpp (LiXee-Box v2.25)
// Voir thermostat.h. Les commentaires "LiXee-Box" signalent les choix repris
// tels quels de la version Arduino.
// ============================================================================

#include "thermostat.h"
#include "presence.h"
#include "temp_history.h"
#include "zigate_devices.h"
#include "zigate_driver.h"
#include "zigate_actions.h"
#include "device_data.h"
#include "energy_service.h"
#include "ntp_sync.h"
#include "matter_bridge.h"
#include "matter_device_manager.h"
#include "ip_devices.h"
#include "water_heater.h"
#include "thermo_action.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *TAG = "THERMO";

#define CFG_PATH        "/littlefs/config/thermostats.json"
#define CFG_TMP         "/littlefs/config/tmpThermostats.json"
#define CFG_MAX_SIZE    20000

// 3 h : un capteur sur pile n'emet souvent que sur variation de temperature.
// L'ancien defaut (60 min) est migre au chargement (LiXee-Box).
#define SENSOR_TIMEOUT_DEFAULT_SEC  10800
#define SENSOR_TIMEOUT_OLD_DEFAULT  3600

#define TICK_MS                30000
#define PRESENCE_WINDOW_S      1800      // presence : mouvement dans les 30 dernieres minutes
#define PRESENCE_SLOTS         16
#define HYSTERESIS_C           0.3f      // bande morte des appareils pilotes par actions
#define MATTER_UID_BASE        0x4C58544800000000ULL     // UniqueID Matter : "LXTH" + uid de la zone

typedef struct {
    // --- Configuration (persistee) ---
    char  name[32];
    char  sensor[20];                    // capteur de temperature (0402, ou 0201 attr 0)
    char  actuator[20];                  // appareil principal : son template fournit les actions
    char  extra[THERMO_MAX_EXTRA][20];   // prises supplementaires (meme commande)
    int   extra_count;
    char  action_heat[40];               // action "chauffe" ("" : on/off 0006)
    char  action_cool[40];               // action "refroidit" (clim reversible)
    char  action_off[40];                // action au repos
    float value_heat, value_cool, value_off;   // consigne envoyee a la clim avec l'action (NAN : aucune)
    char  presence[20];                  // capteur de presence 0406 (optionnel)
    int   presence_window_s;             // delai sans mouvement avant absence (PRESENCE_WINDOW_S par defaut)
    char  open[THERMO_MAX_OPEN][20];     // contacts d'ouverture IAS 0500 (optionnels)
    int   open_count;
    bool  enabled;
    bool  heating;                       // true chauffage, false rafraichissement
    float setpoint;
    float frost_temp;
    bool  frost_mode;                    // bascule hors-gel active (consigne = frost_temp)
    float setpoint_saved;                // consigne memorisee avant le hors-gel
    matter_preset_t custom_presets[MATTER_PRESET_MAX_CUSTOM];   // presets perso Matter (issue #80)
    int   custom_preset_count;
    uint8_t active_custom_handle;        // 0 : Confort/Hors-gel actif (voir frost_mode)
    float unoccupied_temp;               // consigne d'absence (UnoccupiedHeatingSetpoint Matter, feature OCC)
    bool  unoccupied_enabled;            // active la regulation sur unoccupied_temp (sinon coupure, defaut historique)
    float unoccupied_cool_temp;          // consigne d'absence en froid (UnoccupiedCoolingSetpoint Matter,
                                          // feature OCC -- utilisee par reg_setpoint(), issue #78)
    int   tpi_cycle_s;
    float kp, ki;
    int   min_on_s, min_off_s;
    int   sensor_timeout_s;
    int   oper_mode;                     // 0 toujours, 1 plages horaires, 2 tarif Linky
    char  schedule[192];                 // "[jours/]HH:MM-HH:MM,..." (jours : 1 lundi .. 7 dimanche)
    char  tariff_periods[48];            // "256,260,264"
    int   priority;                      // reserve (LiXee-Box : futur delestage)
    int   nominal_w;                     // reserve
    int   force_mode;                    // 0 auto, 1 marche forcee, 2 arret force (persiste)
    uint32_t uid;                        // identifiant stable (UniqueID Matter)
    int   matter_ep;                     // endpoint Matter memorise (0 : aucun)

    // --- Etat (RAM) ---
    int     shed;                        // delestage : 0 aucun, 1 -1 °C, 2 -2 °C, 3 hors-gel
    float   current_temp;
    bool    sensor_valid;
    uint8_t sensor_reason;               // 0 OK, 1 introuvable, 2 sans temperature, 3 trop ancien
    long    sensor_age_s;                // -1 inconnu
    bool    occupied;
    bool    window_open;
    bool    sched_active;
    float   duty;                        // 0..1
    bool    output;                      // etat commande
    bool    actual_on;                   // etat reel de l'appareil (sinon commande)
    float   integral;
    int64_t cycle_start_ms;              // 0 : cycle a (re)demarrer
    int64_t last_switch_ms;              // 0 : aucune commande depuis le demarrage
    // Thermostat Matter : endpoint cree a ce demarrage, derniere valeurs publiees
    bool    m_created;
    uint8_t m_feat;
    bool    m_pushed;
    bool    m_valid;
    bool    m_occ;
    int32_t m_temp, m_sp, m_usp, m_cool_usp, m_mode, m_run;
} zone_t;

static zone_t *s_z;
static int s_count;
static uint32_t s_last_uid;              // plus grand uid jamais attribue (lastUid du fichier)
static SemaphoreHandle_t s_lock;

static struct { uint64_t ieee; int64_t last_s; } s_pres[PRESENCE_SLOTS];
static portMUX_TYPE s_pres_mux = portMUX_INITIALIZER_UNLOCKED;

static void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

// ----------------------------------------------------------------------------
// Outils
// ----------------------------------------------------------------------------

static uint64_t parse_ieee(const char *s)
{
    return (s && s[0]) ? strtoull(s, NULL, 16) : 0;
}

/** IEEE en 16 chiffres hexadecimaux majuscules, "" si invalide. */
static void copy_ieee(char *dst, const char *src)
{
    dst[0] = '\0';
    if (!src) return;
    size_t n = strlen(src);
    if (n == 0 || n > 16) return;
    for (size_t i = 0; i < n; i++) if (!isxdigit((unsigned char)src[i])) return;
    snprintf(dst, 20, "%016llX", (unsigned long long)strtoull(src, NULL, 16));
}

/** Valeur hexa stockee d'un attribut, false si absente ou vide. */
static bool get_hex(uint64_t ieee, uint16_t cl, uint16_t at, char *out, size_t len)
{
    out[0] = '\0';
    if (!ieee) return false;
    return device_data_get_value(ieee, cl, at, out, len) == ESP_OK && out[0];
}

static bool action_based(const zone_t *t)
{
    return t->action_heat[0] || t->action_cool[0] || t->action_off[0];
}

/** Coefficient de l'etat (cluster, 0) du template, 0,01 a defaut (LiXee-Box). */
static float temp_coef(uint64_t ieee, uint16_t cluster)
{
    const devdata_template_t *tp = device_data_get_template(ieee);
    for (int i = 0; tp && i < tp->state_count; i++) {
        if (tp->states[i].cluster == cluster && tp->states[i].attribute == 0 && tp->states[i].coefficient != 0.0f) {
            return tp->states[i].coefficient;
        }
    }
    return 0.01f;
}

/** Libelle d'un appareil : alias, sinon IEEE. */
static void device_label(const char *ieee_s, char *out, size_t len)
{
    out[0] = '\0';
    uint64_t ieee = parse_ieee(ieee_s);
    if (!ieee) return;
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (d && d->alias[0]) { strlcpy(out, d->alias, len); return; }
    const device_data_t *dd = device_data_find(ieee);
    if (dd && dd->info.alias[0]) { strlcpy(out, dd->info.alias, len); return; }
    strlcpy(out, ieee_s, len);
}

/**
 * Identifiant stable suivant, jamais reutilise : l'uid fait l'UniqueID Matter
 * de la zone, et une nouvelle zone qui reprenait celui d'une zone supprimee
 * heritait de son retrait de Matter et de son identite chez le controleur.
 * Les uid retires de Matter sans zone (fichiers d'avant lastUid) sont sautes.
 */
static uint32_t next_uid(void)
{
    uint32_t m = s_last_uid;
    for (int i = 0; i < s_count; i++) if (s_z[i].uid > m) m = s_z[i].uid;
    m++;
    while (matter_device_manager_is_excluded(MATTER_UID_BASE | m)) m++;
    s_last_uid = m;
    return m;
}

static void zone_defaults(zone_t *t)
{
    memset(t, 0, sizeof(*t));
    t->enabled = true;
    t->heating = true;
    t->setpoint = 19.0f;
    t->value_heat = t->value_cool = t->value_off = NAN;
    t->frost_temp = 7.0f;
    t->setpoint_saved = 19.0f;
    t->unoccupied_temp = 16.0f;
    t->unoccupied_cool_temp = 26.0f;      // meme defaut que le cluster Matter (feature::occupancy)
    t->presence_window_s = PRESENCE_WINDOW_S;
    t->tpi_cycle_s = 900;
    t->kp = 0.8f;
    t->ki = 0.1f;
    t->min_on_s = 180;
    t->min_off_s = 180;
    t->sensor_timeout_s = SENSOR_TIMEOUT_DEFAULT_SEC;
    t->sensor_reason = 1;
    t->sensor_age_s = -1;
    t->occupied = true;
    t->sched_active = true;
}

// ----------------------------------------------------------------------------
// Presence (handleOccupancyChange / getCurrentPresenceStatus de la LiXee-Box) :
// une zone est occupee si son capteur a signale un mouvement dans les 30 min.
// ----------------------------------------------------------------------------

void thermostat_note_occupancy(uint64_t ieee, bool occupied)
{
    presence_note(ieee, occupied);               // historique (barres du graphe d'energie)
    if (!occupied || !ieee) return;              // seuls les evenements positifs comptent
    int64_t now = esp_timer_get_time() / 1000000;
    portENTER_CRITICAL(&s_pres_mux);
    int slot = -1, oldest = 0;
    for (int i = 0; i < PRESENCE_SLOTS; i++) {
        if (s_pres[i].ieee == ieee) { slot = i; break; }
        if (s_pres[i].last_s < s_pres[oldest].last_s) oldest = i;
    }
    if (slot < 0) slot = oldest;
    s_pres[slot].ieee = ieee;
    s_pres[slot].last_s = now;
    portEXIT_CRITICAL(&s_pres_mux);
}

bool thermostat_presence_recent(uint64_t ieee)
{
    int64_t now = esp_timer_get_time() / 1000000;
    bool occ = false;
    portENTER_CRITICAL(&s_pres_mux);
    for (int i = 0; i < PRESENCE_SLOTS; i++) {
        if (!s_pres[i].ieee || (ieee && s_pres[i].ieee != ieee)) continue;
        if (now - s_pres[i].last_s < PRESENCE_WINDOW_S) occ = true;
    }
    portEXIT_CRITICAL(&s_pres_mux);
    return occ;
}

static bool zone_occupied(const zone_t *t)
{
    uint64_t ieee = parse_ieee(t->presence);
    if (!ieee) return true;                      // pas de capteur de presence
    int64_t now = esp_timer_get_time() / 1000000;
    bool occ = false;
    portENTER_CRITICAL(&s_pres_mux);
    for (int i = 0; i < PRESENCE_SLOTS; i++) {
        if (s_pres[i].ieee == ieee) { occ = (now - s_pres[i].last_s) < t->presence_window_s; break; }
    }
    portEXIT_CRITICAL(&s_pres_mux);
    return occ;
}

// ----------------------------------------------------------------------------
// Capteurs de la zone
// ----------------------------------------------------------------------------

/** Au moins un contact ouvert (IAS Zone 0500 attr 2, bit 0). */
static bool zone_window_open(const zone_t *t)
{
    char v[DEVDATA_VALUE_LEN];
    for (int k = 0; k < t->open_count; k++) {
        if (get_hex(parse_ieee(t->open[k]), 0x0500, 0x0002, v, sizeof(v)) && (strtol(v, NULL, 16) & 0x1)) return true;
    }
    return false;
}

/** La zone peut-elle fonctionner maintenant ? (plages horaires / tarif Linky) */
static bool zone_schedule_active(const zone_t *t)
{
    if (t->oper_mode == 0) return true;

    if (t->oper_mode == 2) {
        if (!t->tariff_periods[0]) return true;          // aucune restriction
        char cur[12], list[sizeof(t->tariff_periods) + 2];
        snprintf(cur, sizeof(cur), ",%u,", energy_tariff_current_index());
        snprintf(list, sizeof(list), ",%s,", t->tariff_periods);
        return strstr(list, cur) != NULL;
    }

    // Plages "[jours/]HH:MM-HH:MM" separees par des virgules. Jours : chiffres
    // 1 (lundi) a 7 (dimanche), ex. "12345/06:00-09:00,67/08:00-23:00" ; sans
    // jours, la plage vaut pour tous les jours (format de la LiXee-Box).
    // Debut = fin : toute la journee. Plage qui passe minuit : sa partie
    // apres minuit appartient au jour de son debut.
    if (!t->schedule[0]) return true;
    time_t tt = time(NULL);
    struct tm lt;
    localtime_r(&tt, &lt);
    int now = lt.tm_hour * 60 + lt.tm_min;
    int today = lt.tm_wday == 0 ? 7 : lt.tm_wday;           // 1 lundi .. 7 dimanche
    int yesterday = today == 1 ? 7 : today - 1;
    char buf[sizeof(t->schedule)];
    strlcpy(buf, t->schedule, sizeof(buf));
    char *save = NULL;
    for (char *seg = strtok_r(buf, ",", &save); seg; seg = strtok_r(NULL, ",", &save)) {
        while (*seg == ' ') seg++;
        unsigned days = 0;
        char *slash = strchr(seg, '/');
        if (slash) {
            for (const char *p = seg; p < slash; p++) if (*p >= '1' && *p <= '7') days |= 1u << (*p - '0');
            seg = slash + 1;
            while (*seg == ' ') seg++;
        }
        if (!days) days = 0xFE;                              // tous les jours
        char *dash = strchr(seg, '-');
        if (!dash || dash == seg) continue;
        *dash = '\0';
        const char *a = seg, *b = dash + 1;
        while (*b == ' ') b++;
        // "HH:MM" : heures sur 2 caracteres, minutes apres le separateur (LiXee-Box)
        int am = atoi(a) * 60 + (strlen(a) > 3 ? atoi(a + 3) : 0);
        int bm = atoi(b) * 60 + (strlen(b) > 3 ? atoi(b + 3) : 0);
        bool d_today = days & (1u << today), d_yest = days & (1u << yesterday);
        bool in;
        if (am == bm)     in = d_today;
        else if (am < bm) in = d_today && now >= am && now < bm;
        else              in = (d_today && now >= am) || (d_yest && now < bm);     // minuit
        if (in) return true;
    }
    return false;
}

/** Envois d'une action nommee du modele de l'appareil (sans la casse), false si inconnue. */
static bool action_plan(uint64_t ieee, const char *name, float value, const devdata_template_t **tpl, thermo_plan_t *p)
{
    const devdata_template_t *tp = ieee && name[0] ? device_data_get_template(ieee) : NULL;
    for (int i = 0; tp && i < tp->action_count; i++) {
        if (strcasecmp(tp->actions[i].name, name) != 0) continue;
        thermo_plan(tp->actions, tp->action_count, i, value, ip_devices_is_ip(ieee), p);
        *tpl = tp;
        return true;
    }
    return false;
}

/**
 * Consigne de repos : l'action Arret regle une temperature au lieu d'eteindre
 * la clim. false si l'action Arret l'eteint. attr : consigne lue sur l'appareil.
 */
static bool idle_setpoint(const zone_t *t, float *deg, uint16_t *attr)
{
    const devdata_template_t *tp;
    thermo_plan_t p;
    if (!action_plan(parse_ieee(t->actuator), t->action_off, t->value_off, &tp, &p) || p.sp < 0) return false;
    *deg = p.val[p.sp] / 100.0f;
    *attr = tp->actions[p.idx[p.sp]].command == THERMO_CMD_SP_COOL ? 0x0011 : 0x0012;
    return true;
}

/** Etat reel de l'appareil principal : 1 actif, 0 inactif, -1 inconnu. */
static int read_actuator_state(const zone_t *t)
{
    uint64_t ieee = parse_ieee(t->actuator);
    if (!ieee || !(zigate_devices_find_by_ieee(ieee) || ip_devices_is_ip(ieee))) return -1;
    char v[DEVDATA_VALUE_LEN];
    // Clim / thermostat : System Mode reel (0201/0x001C), meme pilote par actions
    bool mode = get_hex(ieee, 0x0201, 0x001C, v, sizeof(v));
    if (mode && strtol(v, NULL, 16) == 0) return 0;
    // Clim allumee en permanence : au repos si elle est reglee sur la consigne de repos
    float idle;
    uint16_t attr;
    if (idle_setpoint(t, &idle, &attr)) {
        if (!get_hex(ieee, 0x0201, attr, v, sizeof(v))) return -1;
        return fabsf((int16_t)strtol(v, NULL, 16) / 100.0f - idle) < 0.25f ? 0 : 1;
    }
    if (mode) return 1;
    // Pilote par actions sans System Mode lisible (fil pilote...) : inconnu
    if (action_based(t)) return -1;
    // Prise / relais : on/off 0006
    if (!get_hex(ieee, 0x0006, 0x0000, v, sizeof(v))) return -1;
    return strtol(v, NULL, 16) != 0 ? 1 : 0;
}

static void refresh_sensors(zone_t *t)
{
    bool valid = false;
    float tc = t->current_temp;
    t->sensor_reason = 1;                        // introuvable, sauf preuve du contraire
    t->sensor_age_s = -1;
    uint64_t ieee = parse_ieee(t->sensor);
    const zigate_device_t *d = ieee ? zigate_devices_find_by_ieee(ieee) : NULL;
    if (d) {
        uint32_t last_seen = d->last_seen, last_rx = d->last_rx_s;
        t->sensor_reason = 2;                    // trouve, mais aucune temperature lue
        uint16_t cl = 0x0402;
        char raw[DEVDATA_VALUE_LEN];
        bool ok = get_hex(ieee, 0x0402, 0x0000, raw, sizeof(raw));
        if (!ok && get_hex(ieee, 0x0201, 0x0000, raw, sizeof(raw))) { ok = true; cl = 0x0201; }
        if (ok) {
            tc = (int16_t)strtol(raw, NULL, 16) * temp_coef(ieee, cl);
            // Fraicheur : derniere trame quelle qu'elle soit (temperature,
            // humidite, batterie...) ; l'echec d'un envoi VERS le capteur
            // n'est pas pris en compte (LiXee-Box)
            bool fresh = true;
            long timeout = (t->sensor_timeout_s > 0 ? t->sensor_timeout_s : SENSOR_TIMEOUT_DEFAULT_SEC) + 60;
            time_t now = time(NULL);
            long age = -1;
            if (last_rx && ntp_sync_is_synced() && last_seen > 1600000000 && now >= (time_t)last_seen) age = (long)(now - last_seen);
            else if (last_rx) age = (long)(zigate_uptime_s() - last_rx);
            if (age >= 0) {
                t->sensor_age_s = age;
                if (age > timeout) fresh = false;
            }
            valid = fresh;
            t->sensor_reason = fresh ? 0 : 3;
        }
    } else if (ieee && ip_devices_is_ip(ieee)) {
        // Sonde IP (Tasmota, Shelly...) : fraicheur = age du dernier releve reussi
        ipdev_info_t ip;
        char raw[DEVDATA_VALUE_LEN];
        t->sensor_reason = 2;
        if (ip_devices_find(ieee, &ip) && get_hex(ieee, 0x0402, 0x0000, raw, sizeof(raw))) {
            tc = (int16_t)strtol(raw, NULL, 16) * temp_coef(ieee, 0x0402);
            long timeout = (t->sensor_timeout_s > 0 ? t->sensor_timeout_s : SENSOR_TIMEOUT_DEFAULT_SEC) + 60;
            t->sensor_age_s = ip.age_s;
            valid = ip.age_s >= 0 && ip.age_s <= timeout;
            t->sensor_reason = valid ? 0 : 3;
        }
    }
    t->current_temp = tc;
    t->sensor_valid = valid;
    t->occupied = zone_occupied(t);
    t->window_open = zone_window_open(t);
    t->sched_active = zone_schedule_active(t);
    // Etat affiche : etat reel lu sur l'appareil, a defaut l'etat commande
    int act = read_actuator_state(t);
    float idle;
    uint16_t attr;
    // Clim allumee en permanence : l'etat commande, sauf si elle a ete eteinte
    // (consigne changee a la telecommande : ni marche ni arret en attente)
    if (act > 0 && idle_setpoint(t, &idle, &attr)) act = -1;
    t->actual_on = act >= 0 ? act != 0 : t->output;
}

// ----------------------------------------------------------------------------
// Commandes
// ----------------------------------------------------------------------------

/** Action nommee du template de l'appareil (sans la casse), avec sa consigne eventuelle. */
static bool fire_device_action(uint64_t ieee, const char *name, float value)
{
    if (!ieee || !name || !name[0]) return false;
    if (ip_devices_is_ip(ieee)) {
        esp_err_t err = ip_devices_send_named_action(ieee, name);
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND)
            ESP_LOGW(TAG, "Action %s -> IP %016llX : %s", name, (unsigned long long)ieee, esp_err_to_name(err));
        return err != ESP_ERR_NOT_FOUND;
    }
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    const devdata_template_t *tp;
    thermo_plan_t p;
    if (!d || !action_plan(ieee, name, value, &tp, &p)) return false;
    uint16_t sa = d->short_addr;
    uint8_t dep = d->endpoint ? d->endpoint : 1;
    const devdata_template_action_t *a = &tp->actions[p.idx[0]];
    uint8_t ep = a->endpoint ? a->endpoint : dep;
    // Mode et consigne : la consigne part 2 s apres (voir zigate_action_send_mode)
    esp_err_t err = p.n == 2 ? zigate_action_send_mode(sa, ep, p.val[0], (int16_t)p.val[1])
                             : zigate_action_send(a->command, sa, ep, p.val[0], a->cluster, a->manufacturer_code);
    if (err != ESP_OK) ESP_LOGW(TAG, "Action %s -> 0x%04X : %s", name, sa, esp_err_to_name(err));
    return true;
}

/** Commande d'UN appareil : action si configuree, sinon on/off 0006. */
static void fire_actuator_one(const char *ieee_s, bool on, const char *name, float value)
{
    uint64_t ieee = parse_ieee(ieee_s);
    if (!ieee) return;
    if (name[0] && fire_device_action(ieee, name, value)) return;
    if (ip_devices_is_ip(ieee)) {
        esp_err_t err = ip_devices_send_onoff(ieee, on);
        if (err != ESP_OK) ESP_LOGW(TAG, "On/off -> IP %016llX : %s", (unsigned long long)ieee, esp_err_to_name(err));
        return;
    }
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (!d) return;
    zigate_send_onoff(d->short_addr, zigate_device_cluster_ep(d, 0x0006), on ? 1 : 0);
}

static const char *slot_action(const zone_t *t, bool on)
{
    return on ? (t->heating ? t->action_heat : t->action_cool) : t->action_off;
}

static float slot_value(const zone_t *t, bool on)
{
    return on ? (t->heating ? t->value_heat : t->value_cool) : t->value_off;
}

static void send_actuator(zone_t *t, bool on)
{
    const char *name = slot_action(t, on);
    const float value = slot_value(t, on);
    ESP_LOGI(TAG, "[Action] thermostat \"%s\" : %s -> %s (%d appareil(s))", t->name,
             on ? "marche" : "arret", name[0] ? name : "on/off", 1 + t->extra_count);
    fire_actuator_one(t->actuator, on, name, value);
    // Un appareil declare deux fois ne recoit la commande qu'une fois (une
    // clim bipait deux fois)
    for (int k = 0; k < t->extra_count; k++) {
        const char *ieee = t->extra[k];
        bool dup = strcmp(ieee, t->actuator) == 0;
        for (int j = 0; j < k && !dup; j++) dup = strcmp(ieee, t->extra[j]) == 0;
        if (dup) {
            ESP_LOGI(TAG, "zone \"%s\" : %s declare deux fois, commande envoyee une seule fois", t->name, ieee);
            continue;
        }
        fire_actuator_one(ieee, on, name, value);
    }
}

/**
 * Aligne l'appareil sur l'etat voulu, commande envoyee au seul changement.
 * Prise : comparaison a l'etat reel (corrige un changement manuel). Appareil
 * pilote par actions : comparaison au dernier etat commande, pour ne pas se
 * battre avec le thermostat interne d'une clim.
 */
static void apply_output(zone_t *t, bool desired, int64_t now)
{
    bool current;
    if (action_based(t)) {
        if (t->last_switch_ms == 0) {
            // Rien envoye depuis le demarrage : etat reel comme reference
            // (pas de HEAT/COOL renvoye a chaque redemarrage) ; inconnu, on
            // suppose l'etat vise atteint en attendant un rapport
            int actual = read_actuator_state(t);
            current = actual >= 0 ? actual != 0 : desired;
            t->output = current;
        } else {
            current = t->output;
        }
    } else {
        int actual = read_actuator_state(t);
        current = actual >= 0 ? actual != 0 : t->output;
    }

    if (desired != current) {
        int64_t min_hold = (int64_t)(current ? t->min_on_s : t->min_off_s) * 1000;
        // Anti court-cycle (sauf premier changement) ; output n'est PAS
        // modifie : la bascule sera retentee au prochain passage
        if (t->last_switch_ms != 0 && now - t->last_switch_ms < min_hold) return;
        send_actuator(t, desired);
        t->output = desired;
        t->last_switch_ms = now;
    } else {
        t->output = desired;
    }
}

/** Consigne de regulation : consigne (ou consigne d'absence), reduite pendant un delestage. */
static float reg_setpoint(const zone_t *t)
{
    bool unocc_relax = t->unoccupied_enabled && !t->occupied && !t->frost_mode;
    float base = unocc_relax ? (t->heating ? t->unoccupied_temp : t->unoccupied_cool_temp) : t->setpoint;
    if (!t->shed) return base;
    if (t->shed == 3) return t->heating ? t->frost_temp : 40.0f;          // froid : arret
    float d = t->shed == 2 ? 2.0f : 1.0f;
    if (!t->heating) return base + d;
    float sp = base - d;
    return sp < t->frost_temp ? t->frost_temp : sp;
}

static void regulation_tick(void)
{
    int64_t now = now_ms();
    for (int i = 0; i < s_count; i++) {
        zone_t *t = &s_z[i];
        if (!t->enabled) {
            if (t->output) {                     // zone qui vient d'etre desactivee
                send_actuator(t, false);
                t->output = false;
                t->last_switch_ms = now;
            }
            continue;
        }

        refresh_sensors(t);

        // Au demarrage, adopter l'etat reel de la clim avant toute decision
        if (t->last_switch_ms == 0 && action_based(t)) {
            int real = read_actuator_state(t);
            if (real >= 0) t->output = real != 0;
        }

        float tc = t->current_temp;
        bool desired;
        if (!t->sensor_valid) {
            // Capteur HS : arret de securite, sauf marche forcee
            desired = (t->force_mode == 1);
            t->duty = 0.0f;
            t->integral = 0.0f;
        } else {
            bool frost = t->heating && tc < t->frost_temp;
            // Absence : coupure franche par defaut (comportement historique, conserve pour
            // les installations existantes). Option par zone (unoccupied_enabled, desactivee
            // par defaut) : bascule sur une consigne reduite (unoccupied_temp en chauffage,
            // unoccupied_cool_temp en froid -- UnoccupiedHeatingSetpoint / UnoccupiedCoolingSetpoint
            // Matter) plutot qu'une coupure, dans les deux modes -- meme interrupteur
            // (relecture PR #62). Le hors-gel reste prioritaire : pas de relax tant que
            // frost_mode est actif (concept chauffage uniquement, sans equivalent en froid).
            // reg_setpoint() applique cette meme regle (et la reduction de delestage par-dessus).
            bool unocc_relax = t->unoccupied_enabled && !t->occupied && !t->frost_mode;
            bool inhibit = (t->window_open || !t->sched_active || (!t->occupied && !unocc_relax)) && !frost;
            if (frost) {
                desired = true;
            } else if (t->force_mode == 1) {
                desired = true;
            } else if (t->force_mode == 2) {
                desired = false;
            } else if (inhibit) {
                desired = false;                 // integrale gelee
            } else if (action_based(t)) {
                float sp = reg_setpoint(t);
                float error = t->heating ? (sp - tc) : (tc - sp);
                if (error > HYSTERESIS_C) desired = true;
                else if (error < -HYSTERESIS_C) desired = false;
                else desired = t->output;
                t->duty = desired ? 1.0f : 0.0f;
            } else {
                // TPI : rapport cyclique recalcule a chaque debut de cycle
                if (t->cycle_start_ms == 0 || now - t->cycle_start_ms >= (int64_t)t->tpi_cycle_s * 1000) {
                    t->cycle_start_ms = now;
                    float sp = reg_setpoint(t);
                    float error = t->heating ? (sp - tc) : (tc - sp);
                    t->integral += error;
                    if (t->ki > 0.0f) {          // anti-windup : Ki x integrale dans [0, 1]
                        float imax = 1.0f / t->ki;
                        if (t->integral > imax) t->integral = imax;
                        if (t->integral < 0.0f) t->integral = 0.0f;
                    } else {
                        t->integral = 0.0f;
                    }
                    float duty = t->kp * error + t->ki * t->integral;
                    t->duty = duty < 0.0f ? 0.0f : (duty > 1.0f ? 1.0f : duty);
                }
                int64_t on_ms = (int64_t)(t->duty * (float)t->tpi_cycle_s * 1000.0f);
                desired = t->duty > 0.0f && (now - t->cycle_start_ms) < on_ms;
            }
        }
        apply_output(t, desired, now);
    }
}

// ----------------------------------------------------------------------------
// Persistance (format de /config/thermostats.json de la LiXee-Box)
// ----------------------------------------------------------------------------

static void j_str(const cJSON *o, const char *k, char *dst, size_t len)
{
    const cJSON *it = cJSON_GetObjectItem(o, k);
    if (cJSON_IsString(it)) strlcpy(dst, it->valuestring, len);
}
static void j_num(const cJSON *o, const char *k, float *dst)
{
    const cJSON *it = cJSON_GetObjectItem(o, k);
    if (cJSON_IsNumber(it) && isfinite(it->valuedouble)) *dst = (float)it->valuedouble;
}
static void j_int(const cJSON *o, const char *k, int *dst)
{
    const cJSON *it = cJSON_GetObjectItem(o, k);
    if (cJSON_IsNumber(it)) *dst = it->valueint;
}
static void j_bool(const cJSON *o, const char *k, bool *dst)
{
    const cJSON *it = cJSON_GetObjectItem(o, k);
    if (cJSON_IsBool(it)) *dst = cJSON_IsTrue(it);
    else if (cJSON_IsNumber(it)) *dst = it->valueint != 0;
}
static int j_ieee_list(const cJSON *o, const char *k, char (*dst)[20], int max, const char *skip)
{
    int n = 0;
    const cJSON *arr = cJSON_GetObjectItem(o, k);
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (n >= max) break;
        if (!cJSON_IsString(it)) continue;
        char v[20];
        copy_ieee(v, it->valuestring);
        if (!v[0] || (skip && !strcmp(v, skip))) continue;
        strlcpy(dst[n++], v, 20);
    }
    return n;
}

/** Reel simple precision sans decimales parasites (0.8 et non 0.800000011920929). */
static double r3(float v) { return round((double)v * 1000.0) / 1000.0; }

static void add_values(cJSON *o, const zone_t *t)
{
    if (isfinite(t->value_heat)) cJSON_AddNumberToObject(o, "valueHeat", r3(t->value_heat));
    if (isfinite(t->value_cool)) cJSON_AddNumberToObject(o, "valueCool", r3(t->value_cool));
    if (isfinite(t->value_off))  cJSON_AddNumberToObject(o, "valueOff", r3(t->value_off));
}

static void read_values(const cJSON *o, zone_t *t)
{
    t->value_heat = t->value_cool = t->value_off = NAN;
    j_num(o, "valueHeat", &t->value_heat);
    j_num(o, "valueCool", &t->value_cool);
    j_num(o, "valueOff", &t->value_off);
}

static bool save_locked(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "lastUid", s_last_uid);
    cJSON *arr = cJSON_AddArrayToObject(root, "thermostats");
    for (int i = 0; i < s_count; i++) {
        const zone_t *t = &s_z[i];
        if (!t->name[0] && !t->sensor[0] && !t->actuator[0]) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", t->name);
        cJSON_AddStringToObject(o, "sensorIEEE", t->sensor);
        cJSON_AddStringToObject(o, "actuatorIEEE", t->actuator);
        cJSON *ex = cJSON_AddArrayToObject(o, "actuatorsExtra");
        for (int k = 0; k < t->extra_count; k++) cJSON_AddItemToArray(ex, cJSON_CreateString(t->extra[k]));
        cJSON_AddStringToObject(o, "actionHeat", t->action_heat);
        cJSON_AddStringToObject(o, "actionCool", t->action_cool);
        cJSON_AddStringToObject(o, "actionOff", t->action_off);
        add_values(o, t);
        cJSON_AddStringToObject(o, "presenceIEEE", t->presence);
        cJSON *op = cJSON_AddArrayToObject(o, "openSensors");
        for (int k = 0; k < t->open_count; k++) cJSON_AddItemToArray(op, cJSON_CreateString(t->open[k]));
        cJSON_AddBoolToObject(o, "enabled", t->enabled);
        cJSON_AddBoolToObject(o, "heating", t->heating);
        cJSON_AddNumberToObject(o, "setpoint", r3(t->setpoint));
        cJSON_AddNumberToObject(o, "frostTemp", r3(t->frost_temp));
        cJSON_AddBoolToObject(o, "frostMode", t->frost_mode);
        cJSON_AddNumberToObject(o, "forceMode", t->force_mode);
        cJSON_AddNumberToObject(o, "setpointSaved", r3(t->setpoint_saved));
        // Presets personnalises Matter (issue #80) : a plat, pas de helper generique
        // pour un tableau de structs (contrairement a actuatorsExtra/openSensors, de
        // simples tableaux de chaines).
        cJSON *cp = cJSON_AddArrayToObject(o, "customPresets");
        for (int k = 0; k < t->custom_preset_count; k++) {
            cJSON *po = cJSON_CreateObject();
            cJSON_AddNumberToObject(po, "handle", t->custom_presets[k].handle);
            cJSON_AddStringToObject(po, "name", t->custom_presets[k].name);
            cJSON_AddNumberToObject(po, "heatingSetpoint", t->custom_presets[k].heating_setpoint);
            cJSON_AddNumberToObject(po, "scenario", t->custom_presets[k].scenario);
            cJSON_AddItemToArray(cp, po);
        }
        cJSON_AddNumberToObject(o, "activeCustomHandle", t->active_custom_handle);
        cJSON_AddNumberToObject(o, "unoccupiedTemp", r3(t->unoccupied_temp));
        cJSON_AddBoolToObject(o, "unoccupiedEnabled", t->unoccupied_enabled);
        cJSON_AddNumberToObject(o, "unoccupiedCoolTemp", r3(t->unoccupied_cool_temp));
        cJSON_AddNumberToObject(o, "tpiCycleSec", t->tpi_cycle_s);
        cJSON_AddNumberToObject(o, "tpiKp", r3(t->kp));
        cJSON_AddNumberToObject(o, "tpiKi", r3(t->ki));
        cJSON_AddNumberToObject(o, "minOnSec", t->min_on_s);
        cJSON_AddNumberToObject(o, "minOffSec", t->min_off_s);
        cJSON_AddNumberToObject(o, "sensorTimeoutSec", t->sensor_timeout_s);
        cJSON_AddNumberToObject(o, "presenceWindowSec", t->presence_window_s);
        cJSON_AddNumberToObject(o, "operMode", t->oper_mode);
        cJSON_AddStringToObject(o, "schedule", t->schedule);
        cJSON_AddStringToObject(o, "tariffPeriods", t->tariff_periods);
        cJSON_AddNumberToObject(o, "priority", t->priority);
        cJSON_AddNumberToObject(o, "nominalPowerW", t->nominal_w);
        cJSON_AddNumberToObject(o, "uid", t->uid);
        cJSON_AddNumberToObject(o, "matterEp", t->matter_ep);
        cJSON_AddItemToArray(arr, o);
    }
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return false;
    bool ok = false;
    FILE *f = fopen(CFG_TMP, "w");
    if (f) {
        size_t n = strlen(txt);
        ok = fwrite(txt, 1, n, f) == n;
        ok = (fclose(f) == 0) && ok;
        if (ok) {
            remove(CFG_PATH);                    // rename() n'ecrase pas toujours la cible
            ok = rename(CFG_TMP, CFG_PATH) == 0;
        }
    }
    free(txt);
    if (!ok) ESP_LOGE(TAG, "Echec d'enregistrement de %s", CFG_PATH);
    return ok;
}

static void load_config(void)
{
    s_count = 0;
    s_last_uid = 0;
    FILE *f = fopen(CFG_PATH, "r");
    if (!f) { ESP_LOGI(TAG, "Aucun thermostat configure"); return; }
    char *buf = (char *)heap_caps_malloc(CFG_MAX_SIZE + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (char *)malloc(CFG_MAX_SIZE + 1);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, CFG_MAX_SIZE, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    const cJSON *arr = root ? cJSON_GetObjectItem(root, "thermostats") : NULL;
    int last = 0;
    if (root) j_int(root, "lastUid", &last);
    if (last > 0) s_last_uid = (uint32_t)last;
    const cJSON *o;
    cJSON_ArrayForEach(o, arr) {
        if (s_count >= THERMO_MAX_ZONES) break;
        zone_t *t = &s_z[s_count];
        zone_defaults(t);
        j_str(o, "name", t->name, sizeof(t->name));
        char v[40] = "";
        j_str(o, "sensorIEEE", v, sizeof(v));   copy_ieee(t->sensor, v);
        v[0] = '\0';
        j_str(o, "actuatorIEEE", v, sizeof(v)); copy_ieee(t->actuator, v);
        t->extra_count = j_ieee_list(o, "actuatorsExtra", t->extra, THERMO_MAX_EXTRA, NULL);
        j_str(o, "actionHeat", t->action_heat, sizeof(t->action_heat));
        if (!t->action_heat[0]) j_str(o, "actionOn", t->action_heat, sizeof(t->action_heat));   // ancien nom
        j_str(o, "actionCool", t->action_cool, sizeof(t->action_cool));
        j_str(o, "actionOff", t->action_off, sizeof(t->action_off));
        read_values(o, t);
        v[0] = '\0';
        j_str(o, "presenceIEEE", v, sizeof(v)); copy_ieee(t->presence, v);
        t->open_count = j_ieee_list(o, "openSensors", t->open, THERMO_MAX_OPEN, NULL);
        j_bool(o, "enabled", &t->enabled);
        j_bool(o, "heating", &t->heating);
        j_num(o, "setpoint", &t->setpoint);
        j_num(o, "frostTemp", &t->frost_temp);
        j_bool(o, "frostMode", &t->frost_mode);
        j_int(o, "forceMode", &t->force_mode);
        t->setpoint_saved = t->setpoint;
        j_num(o, "setpointSaved", &t->setpoint_saved);
        t->custom_preset_count = 0;
        const cJSON *cp = cJSON_GetObjectItem(o, "customPresets");
        const cJSON *po;
        cJSON_ArrayForEach(po, cp) {
            if (t->custom_preset_count >= MATTER_PRESET_MAX_CUSTOM) break;
            matter_preset_t *p = &t->custom_presets[t->custom_preset_count];
            int h = 0, hs = 0, sc = 0;
            j_int(po, "handle", &h);
            j_str(po, "name", p->name, sizeof(p->name));
            j_int(po, "heatingSetpoint", &hs);
            j_int(po, "scenario", &sc);
            if (h < 0x03 || h > 0xFF || !p->name[0]) continue;   // entree corrompue : ignoree
            p->handle = (uint8_t)h;
            p->heating_setpoint = hs;
            p->scenario = (uint8_t)sc;
            t->custom_preset_count++;
        }
        int active_custom = 0;
        j_int(o, "activeCustomHandle", &active_custom);
        t->active_custom_handle = (uint8_t)active_custom;
        if (t->active_custom_handle) {
            bool found = false;
            for (int k = 0; k < t->custom_preset_count && !found; k++)
                found = (t->custom_presets[k].handle == t->active_custom_handle);
            if (!found) t->active_custom_handle = 0;
        }
        j_num(o, "unoccupiedTemp", &t->unoccupied_temp);
        j_bool(o, "unoccupiedEnabled", &t->unoccupied_enabled);
        j_num(o, "unoccupiedCoolTemp", &t->unoccupied_cool_temp);
        j_int(o, "tpiCycleSec", &t->tpi_cycle_s);
        j_num(o, "tpiKp", &t->kp);
        j_num(o, "tpiKi", &t->ki);
        j_int(o, "minOnSec", &t->min_on_s);
        j_int(o, "minOffSec", &t->min_off_s);
        j_int(o, "sensorTimeoutSec", &t->sensor_timeout_s);
        if (t->sensor_timeout_s == SENSOR_TIMEOUT_OLD_DEFAULT) t->sensor_timeout_s = SENSOR_TIMEOUT_DEFAULT_SEC;
        j_int(o, "presenceWindowSec", &t->presence_window_s);
        j_int(o, "operMode", &t->oper_mode);
        j_str(o, "schedule", t->schedule, sizeof(t->schedule));
        j_str(o, "tariffPeriods", t->tariff_periods, sizeof(t->tariff_periods));
        j_int(o, "priority", &t->priority);
        j_int(o, "nominalPowerW", &t->nominal_w);
        if (t->force_mode < 0 || t->force_mode > 2) t->force_mode = 0;
        int uid = 0;
        j_int(o, "uid", &uid);
        t->uid = uid > 0 ? (uint32_t)uid : 0;
        j_int(o, "matterEp", &t->matter_ep);
        s_count++;
    }
    cJSON_Delete(root);
    for (int i = 0; i < s_count; i++) if (s_z[i].uid > s_last_uid) s_last_uid = s_z[i].uid;
    for (int i = 0; i < s_count; i++) if (!s_z[i].uid) s_z[i].uid = next_uid();   // anciens fichiers
    ESP_LOGI(TAG, "%d zone(s) chargee(s)", s_count);
}

// ----------------------------------------------------------------------------
// JSON des pages
// ----------------------------------------------------------------------------

static double round1(float v) { return round((double)v * 10.0) / 10.0; }

static char *json_out(cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

char *thermostat_status_json(void)
{
    cJSON *arr = cJSON_CreateArray();
    lock();
    bool tariff = false;
    for (int i = 0; i < s_count; i++) tariff |= (s_z[i].oper_mode == 2);
    char tariff_now[32] = "";
    if (tariff) energy_tariff_label(energy_tariff_current_index(), tariff_now, sizeof(tariff_now));
    for (int i = 0; i < s_count; i++) {
        zone_t *t = &s_z[i];
        // Etat en direct, aussi pour une zone desactivee (lecture seule)
        refresh_sensors(t);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", i);
        cJSON_AddNumberToObject(o, "uid", t->uid);
        cJSON_AddStringToObject(o, "name", t->name);
        cJSON_AddNumberToObject(o, "enabled", t->enabled ? 1 : 0);
        if (t->shed) cJSON_AddNumberToObject(o, "shed", t->shed);
        cJSON_AddNumberToObject(o, "heating", t->heating ? 1 : 0);
        cJSON_AddNumberToObject(o, "setpoint", round1(t->setpoint));
        cJSON_AddNumberToObject(o, "frostTemp", round1(t->frost_temp));
        cJSON_AddNumberToObject(o, "unoccupiedTemp", round1(t->unoccupied_temp));
        if (t->sensor_valid) cJSON_AddNumberToObject(o, "temp", round1(t->current_temp));
        else cJSON_AddNullToObject(o, "temp");
        cJSON_AddNumberToObject(o, "sensorValid", t->sensor_valid ? 1 : 0);
        cJSON_AddNumberToObject(o, "sensorReason", t->sensor_reason);
        cJSON_AddNumberToObject(o, "sensorAge", t->sensor_age_s);
        cJSON_AddNumberToObject(o, "occupied", t->occupied ? 1 : 0);
        cJSON_AddNumberToObject(o, "windowOpen", t->window_open ? 1 : 0);
        cJSON_AddNumberToObject(o, "hasPresence", t->presence[0] ? 1 : 0);
        cJSON_AddNumberToObject(o, "openCount", t->open_count);
        cJSON_AddNumberToObject(o, "actuatorCount", (t->actuator[0] ? 1 : 0) + t->extra_count);
        cJSON_AddNumberToObject(o, "operMode", t->oper_mode);
        cJSON_AddNumberToObject(o, "schedActive", t->sched_active ? 1 : 0);
        cJSON_AddStringToObject(o, "tariffNow", t->oper_mode == 2 ? tariff_now : "");
        cJSON_AddNumberToObject(o, "output", t->output ? 1 : 0);
        cJSON_AddNumberToObject(o, "actualOn", t->actual_on ? 1 : 0);
        float idle;
        uint16_t attr;
        if (idle_setpoint(t, &idle, &attr)) cJSON_AddNumberToObject(o, "idleTemp", round1(idle));
        cJSON_AddNumberToObject(o, "forceMode", t->force_mode);
        cJSON_AddNumberToObject(o, "reversible", (t->action_heat[0] && t->action_cool[0]) ? 1 : 0);
        cJSON_AddNumberToObject(o, "frostMode", t->frost_mode ? 1 : 0);
        cJSON_AddNumberToObject(o, "duty", (int)(t->duty * 100.0f));
        cJSON_AddStringToObject(o, "sensorIEEE", t->sensor);
        cJSON_AddStringToObject(o, "actuatorIEEE", t->actuator);
        cJSON_AddItemToArray(arr, o);
    }
    unlock();
    return json_out(arr);
}

char *thermostat_config_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "max", THERMO_MAX_ZONES);
    cJSON *arr = cJSON_AddArrayToObject(root, "zones");
    lock();
    for (int i = 0; i < s_count; i++) {
        const zone_t *t = &s_z[i];
        cJSON *o = cJSON_CreateObject();
        char lbl[40];
        cJSON_AddNumberToObject(o, "id", i);
        cJSON_AddStringToObject(o, "name", t->name);
        cJSON_AddBoolToObject(o, "enabled", t->enabled);
        cJSON_AddBoolToObject(o, "heating", t->heating);
        cJSON_AddNumberToObject(o, "setpoint", round1(t->setpoint));
        cJSON_AddNumberToObject(o, "frostTemp", round1(t->frost_temp));
        cJSON_AddNumberToObject(o, "unoccupiedTemp", round1(t->unoccupied_temp));
        cJSON_AddBoolToObject(o, "unoccupiedEnabled", t->unoccupied_enabled);
        cJSON_AddNumberToObject(o, "unoccupiedCoolTemp", round1(t->unoccupied_cool_temp));
        cJSON_AddStringToObject(o, "sensorIEEE", t->sensor);
        device_label(t->sensor, lbl, sizeof(lbl));
        cJSON_AddStringToObject(o, "sensorLabel", lbl);
        cJSON_AddStringToObject(o, "actuatorIEEE", t->actuator);
        device_label(t->actuator, lbl, sizeof(lbl));
        cJSON_AddStringToObject(o, "actuatorLabel", lbl);
        cJSON *ex = cJSON_AddArrayToObject(o, "actuatorsExtra");
        for (int k = 0; k < t->extra_count; k++) cJSON_AddItemToArray(ex, cJSON_CreateString(t->extra[k]));
        cJSON_AddStringToObject(o, "actionHeat", t->action_heat);
        cJSON_AddStringToObject(o, "actionCool", t->action_cool);
        cJSON_AddStringToObject(o, "actionOff", t->action_off);
        add_values(o, t);
        cJSON_AddStringToObject(o, "presenceIEEE", t->presence);
        device_label(t->presence, lbl, sizeof(lbl));
        cJSON_AddStringToObject(o, "presenceLabel", lbl);
        cJSON *op = cJSON_AddArrayToObject(o, "openSensors");
        for (int k = 0; k < t->open_count; k++) cJSON_AddItemToArray(op, cJSON_CreateString(t->open[k]));
        cJSON_AddNumberToObject(o, "operMode", t->oper_mode);
        cJSON_AddStringToObject(o, "schedule", t->schedule);
        cJSON_AddStringToObject(o, "tariffPeriods", t->tariff_periods);
        cJSON_AddNumberToObject(o, "tpiCycleSec", t->tpi_cycle_s);
        cJSON_AddNumberToObject(o, "tpiKp", r3(t->kp));
        cJSON_AddNumberToObject(o, "tpiKi", r3(t->ki));
        cJSON_AddNumberToObject(o, "minOnSec", t->min_on_s);
        cJSON_AddNumberToObject(o, "minOffSec", t->min_off_s);
        cJSON_AddNumberToObject(o, "sensorTimeoutSec", t->sensor_timeout_s);
        cJSON_AddNumberToObject(o, "presenceWindowSec", t->presence_window_s);
        cJSON_AddNumberToObject(o, "matterEndpoint", t->m_created ? t->matter_ep : -1);
        char uid[20];
        snprintf(uid, sizeof(uid), "%016llX", (unsigned long long)(MATTER_UID_BASE | t->uid));
        cJSON_AddStringToObject(o, "matterUid", uid);
        // Presets personnalises Matter (issue #80) : lecture seule sur la fiche,
        // seul un controleur Matter peut les creer/modifier.
        cJSON *cp = cJSON_AddArrayToObject(o, "customPresets");
        for (int k = 0; k < t->custom_preset_count; k++) {
            cJSON *po = cJSON_CreateObject();
            cJSON_AddNumberToObject(po, "handle", t->custom_presets[k].handle);
            cJSON_AddStringToObject(po, "name", t->custom_presets[k].name);
            cJSON_AddNumberToObject(po, "setpoint", round1(t->custom_presets[k].heating_setpoint / 100.0f));
            cJSON_AddItemToArray(cp, po);
        }
        cJSON_AddNumberToObject(o, "activeCustomHandle", t->active_custom_handle);
        cJSON_AddItemToArray(arr, o);
    }
    unlock();
    // Valeurs par defaut d'une nouvelle zone (formulaire "Nouvelle zone")
    zone_t d;
    zone_defaults(&d);
    cJSON *def = cJSON_AddObjectToObject(root, "defaults");
    cJSON_AddBoolToObject(def, "enabled", d.enabled);
    cJSON_AddBoolToObject(def, "heating", d.heating);
    cJSON_AddNumberToObject(def, "setpoint", d.setpoint);
    cJSON_AddNumberToObject(def, "frostTemp", d.frost_temp);
    cJSON_AddNumberToObject(def, "unoccupiedTemp", d.unoccupied_temp);
    cJSON_AddBoolToObject(def, "unoccupiedEnabled", d.unoccupied_enabled);
    cJSON_AddNumberToObject(def, "unoccupiedCoolTemp", d.unoccupied_cool_temp);
    cJSON_AddNumberToObject(def, "operMode", 0);
    cJSON_AddNumberToObject(def, "tpiCycleSec", d.tpi_cycle_s);
    cJSON_AddNumberToObject(def, "tpiKp", r3(d.kp));
    cJSON_AddNumberToObject(def, "tpiKi", r3(d.ki));
    cJSON_AddNumberToObject(def, "minOnSec", d.min_on_s);
    cJSON_AddNumberToObject(def, "minOffSec", d.min_off_s);
    cJSON_AddNumberToObject(def, "sensorTimeoutSec", d.sensor_timeout_s);
    cJSON_AddNumberToObject(def, "presenceWindowSec", d.presence_window_s);
    return json_out(root);
}

// Filtres des listes d'appareils (thermoDeviceMatch de la LiXee-Box)
enum { KIND_TEMP = 0, KIND_ACTUATOR, KIND_PRESENCE, KIND_CONTACT };

static bool has_cluster(const zigate_device_t *d, uint16_t c)
{
    return zigate_device_has_cluster(d, c);
}

static bool model_has(const zigate_device_t *d, const char *const *words)
{
    char m[sizeof(d->model)];
    size_t i = 0;
    for (; d->model[i] && i + 1 < sizeof(m); i++) m[i] = (char)tolower((unsigned char)d->model[i]);
    m[i] = '\0';
    for (; *words; words++) if (strstr(m, *words)) return true;
    return false;
}

static bool device_match(const zigate_device_t *d, int kind)
{
    char v[DEVDATA_VALUE_LEN];
    switch (kind) {
    case KIND_TEMP:
        return has_cluster(d, 0x0402) || get_hex(d->ieee_addr, 0x0402, 0, v, sizeof(v)) ||
               get_hex(d->ieee_addr, 0x0201, 0, v, sizeof(v));
    case KIND_ACTUATOR: {
        if (has_cluster(d, 0x0006) || has_cluster(d, 0x0201)) return true;
        const device_data_t *dd = device_data_find(d->ieee_addr);
        if (dd && !strcmp(dd->info.power_socket, "1")) return true;
        const devdata_template_t *tp = device_data_get_template(d->ieee_addr);
        return tp && tp->action_count > 0;
    }
    case KIND_PRESENCE: {
        // La liste des clusters (in_clusters) n'est pas memorisee d'un
        // demarrage a l'autre : un appareil deja interroge avant ce
        // redemarrage (valeur 0x0406/0x0000 deja remontee, ou template le
        // declarant) doit aussi compter, meme sans in_clusters a jour
        // (meme logique que has_occupancy() de web_zigbee.cpp).
        static const char *const W[] = { "motion", "presence", "occupancy", "fp1", "sml", NULL };
        if (has_cluster(d, 0x0406) || model_has(d, W)) return true;
        if (device_data_get_attr(d->ieee_addr, 0x0406, 0x0000)) return true;
        const devdata_template_t *tp = device_data_get_template(d->ieee_addr);
        for (int i = 0; tp && i < tp->state_count; i++) if (tp->states[i].cluster == 0x0406) return true;
        return false;
    }
    default: {
        static const char *const W[] = { "contact", "door", "magnet", "ouverture", NULL };
        return has_cluster(d, 0x0500) || model_has(d, W);
    }
    }
}

char *thermostat_options_json(void)
{
    static const char *const KEYS[] = { "sensors", "actuators", "presence", "contacts" };
    cJSON *root = cJSON_CreateObject();
    cJSON *lists[4];
    for (int k = 0; k < 4; k++) lists[k] = cJSON_AddArrayToObject(root, KEYS[k]);
    int n = zigate_devices_count();
    for (int i = 0; i < n; i++) {
        const zigate_device_t *d = zigate_devices_get(i);
        if (!d || !d->ieee_addr) continue;
        char ieee[20], lbl[40];
        snprintf(ieee, sizeof(ieee), "%016llX", (unsigned long long)d->ieee_addr);
        device_label(ieee, lbl, sizeof(lbl));
        for (int k = 0; k < 4; k++) {
            if (!device_match(d, k)) continue;
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "ieee", ieee);
            cJSON_AddStringToObject(o, "label", lbl);
            cJSON_AddItemToArray(lists[k], o);
        }
    }
    // Appareils IP : sondes de temperature et relais / prises (template)
    for (int i = 0; i < ip_devices_count(); i++) {
        ipdev_info_t ip;
        if (!ip_devices_get(i, &ip)) continue;
        char ieee[20], lbl[40];
        snprintf(ieee, sizeof(ieee), "%016llX", (unsigned long long)ip.ieee);
        device_label(ieee, lbl, sizeof(lbl));
        if (!strcmp(lbl, ieee)) strlcpy(lbl, ip.model, sizeof(lbl));
        const devdata_template_t *tp = device_data_get_template(ip.ieee);
        bool match[2] = { ip_devices_has_cluster(ip.ieee, 0x0402),
                          ip_devices_has_cluster(ip.ieee, 0x0006) || (tp && tp->action_count > 0) };
        for (int k = 0; k < 2; k++) {
            if (!match[k]) continue;
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "ieee", ieee);
            cJSON_AddStringToObject(o, "label", lbl);
            cJSON_AddItemToArray(lists[k], o);
        }
    }
    bool zl = energy_tariff_available();
    cJSON_AddBoolToObject(root, "hasZlinky", zl);
    cJSON *tar = cJSON_AddArrayToObject(root, "tariffs");
    if (zl) {
        uint16_t ids[8];
        int np = energy_tariff_periods(ids, 8);
        for (int i = 0; i < np; i++) {
            char l[32];
            energy_tariff_label(ids[i], l, sizeof(l));
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "id", ids[i]);
            cJSON_AddStringToObject(o, "label", l);
            cJSON_AddItemToArray(tar, o);
        }
    }
    return json_out(root);
}

char *thermostat_device_actions_json(uint64_t ieee, bool detail)
{
    cJSON *arr = cJSON_CreateArray();
    const devdata_template_t *tp = ieee ? device_data_get_template(ieee) : NULL;
    for (int i = 0; tp && i < tp->action_count; i++) {
        if (!tp->actions[i].name[0]) continue;
        if (!detail) { cJSON_AddItemToArray(arr, cJSON_CreateString(tp->actions[i].name)); continue; }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", tp->actions[i].name);
        thermo_sp_t s;
        if (thermo_setpoint(tp->actions, tp->action_count, i, ip_devices_is_ip(ieee), &s)) {
            const char k[2] = { s.kind, 0 };
            cJSON_AddStringToObject(o, "k", k);
            if (s.optional) cJSON_AddNumberToObject(o, "opt", 1);
            if (s.field) {
                cJSON_AddNumberToObject(o, "lo", s.adj.lo);
                cJSON_AddNumberToObject(o, "hi", s.adj.hi);
                cJSON_AddNumberToObject(o, "st", s.adj.step);
                if (!s.optional) cJSON_AddNumberToObject(o, "df", s.adj.def);
            }
        }
        cJSON_AddItemToArray(arr, o);
    }
    return json_out(arr);
}

// ----------------------------------------------------------------------------
// Modifications
// ----------------------------------------------------------------------------

static void post_sync(void);

int thermostat_save_zone(int id, const cJSON *j)
{
    lock();
    zone_t *t;
    // Commande en cours, avant modification : renvoyee si seule sa consigne change
    const devdata_template_t *tp0 = NULL, *tp1 = NULL;
    thermo_plan_t p0, p1;
    bool had = false, heat0 = false;
    uint64_t ieee0 = 0;
    if (id >= 0 && id < s_count) {
        t = &s_z[id];
        heat0 = t->heating;
        ieee0 = parse_ieee(t->actuator);
        had = t->enabled && action_plan(ieee0, slot_action(t, t->output), slot_value(t, t->output), &tp0, &p0);
    }
    if (id < 0 || id >= s_count) {
        if (s_count >= THERMO_MAX_ZONES) { unlock(); return -1; }
        uint32_t uid = next_uid();
        id = s_count++;
        t = &s_z[id];
        zone_defaults(t);
        t->uid = uid;
    } else {
        t = &s_z[id];
    }
    char v[64];
    // Nom : espaces retires, "Zone" si vide
    v[0] = '\0';
    j_str(j, "name", v, sizeof(v));
    char *s = v;
    while (*s == ' ') s++;
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') s[--n] = '\0';
    strlcpy(t->name, s[0] ? s : "Zone", sizeof(t->name));

    v[0] = '\0'; j_str(j, "sensorIEEE", v, sizeof(v));   copy_ieee(t->sensor, v);
    v[0] = '\0'; j_str(j, "actuatorIEEE", v, sizeof(v)); copy_ieee(t->actuator, v);
    t->extra_count = j_ieee_list(j, "actuatorsExtra", t->extra, THERMO_MAX_EXTRA, t->actuator);
    t->action_heat[0] = t->action_cool[0] = t->action_off[0] = '\0';
    j_str(j, "actionHeat", t->action_heat, sizeof(t->action_heat));
    j_str(j, "actionCool", t->action_cool, sizeof(t->action_cool));
    j_str(j, "actionOff", t->action_off, sizeof(t->action_off));
    read_values(j, t);
    v[0] = '\0'; j_str(j, "presenceIEEE", v, sizeof(v)); copy_ieee(t->presence, v);
    t->open_count = j_ieee_list(j, "openSensors", t->open, THERMO_MAX_OPEN, NULL);

    j_bool(j, "enabled", &t->enabled);
    j_bool(j, "heating", &t->heating);
    j_num(j, "setpoint", &t->setpoint);
    j_num(j, "frostTemp", &t->frost_temp);
    j_num(j, "unoccupiedTemp", &t->unoccupied_temp);
    // Bornes alignees sur AbsMinHeatSetpointLimit/AbsMaxHeatSetpointLimit (Matter,
    // 7-30 degC) : au-dela, le controleur affiche une valeur differente de la
    // consigne reellement visee (relecture PR #62).
    t->unoccupied_temp = t->unoccupied_temp < 7.0f ? 7.0f : (t->unoccupied_temp > 30.0f ? 30.0f : t->unoccupied_temp);
    j_bool(j, "unoccupiedEnabled", &t->unoccupied_enabled);
    j_num(j, "unoccupiedCoolTemp", &t->unoccupied_cool_temp);
    // Bornes alignees sur AbsMinCoolSetpointLimit/AbsMaxCoolSetpointLimit (Matter,
    // 16-32 degC), meme raison (relecture PR #62).
    t->unoccupied_cool_temp = t->unoccupied_cool_temp < 16.0f ? 16.0f : (t->unoccupied_cool_temp > 32.0f ? 32.0f : t->unoccupied_cool_temp);
    int cycle = 0;
    j_int(j, "tpiCycleSec", &cycle);
    if (cycle >= 60) t->tpi_cycle_s = cycle;
    j_num(j, "tpiKp", &t->kp);
    j_num(j, "tpiKi", &t->ki);
    j_int(j, "minOnSec", &t->min_on_s);
    j_int(j, "minOffSec", &t->min_off_s);
    if (t->min_on_s < 0) t->min_on_s = 0;
    if (t->min_off_s < 0) t->min_off_s = 0;
    int timeout = 0;
    j_int(j, "sensorTimeoutSec", &timeout);
    if (timeout >= 60) t->sensor_timeout_s = timeout;
    int pwin = 0;
    j_int(j, "presenceWindowSec", &pwin);
    if (pwin >= 60 && pwin <= 86400) t->presence_window_s = pwin;
    j_int(j, "operMode", &t->oper_mode);
    if (t->oper_mode < 0 || t->oper_mode > 2) t->oper_mode = 0;
    t->schedule[0] = '\0';
    j_str(j, "schedule", t->schedule, sizeof(t->schedule));
    t->tariff_periods[0] = '\0';
    j_str(j, "tariffPeriods", t->tariff_periods, sizeof(t->tariff_periods));
    if (had && t->enabled && t->heating == heat0 && parse_ieee(t->actuator) == ieee0 &&
        action_plan(ieee0, slot_action(t, t->output), slot_value(t, t->output), &tp1, &p1) &&
        p1.idx[0] == p0.idx[0] && p1.sp >= 0 && (p1.n != p0.n || p1.val[p1.sp] != p0.val[p1.sp])) {
        send_actuator(t, t->output);
    }
    save_locked();
    unlock();
    post_sync();                                 // thermostat Matter cree / mis a jour
    return id;
}

static zone_t *zone_get(int id) { return (id >= 0 && id < s_count) ? &s_z[id] : NULL; }

// Les modifications *_locked s'appliquent sous le verrou et enregistrent la
// configuration ; elles servent a la page web comme aux commandes Matter.

static bool set_setpoint_locked(zone_t *t, float value)
{
    if (!isfinite(value)) value = t->setpoint;
    t->setpoint = value < 0.0f ? 0.0f : (value > 40.0f ? 40.0f : value);
    t->frost_mode = false;                       // reglage manuel : sortie du hors-gel
    t->active_custom_handle = 0;                  // ...et d'un preset personnalise (issue #80)
    t->integral = 0.0f;
    t->cycle_start_ms = 0;
    return save_locked();
}

static bool set_unoccupied_locked(zone_t *t, float value)
{
    if (!isfinite(value)) value = t->unoccupied_temp;
    // Bornes Matter (AbsMinHeatSetpointLimit/AbsMaxHeatSetpointLimit, 7-30 degC),
    // memes bornes que thermostat_save_zone (relecture PR #62).
    t->unoccupied_temp = value < 7.0f ? 7.0f : (value > 30.0f ? 30.0f : value);
    return save_locked();
}

// UnoccupiedCoolingSetpoint Matter : consigne d'absence en froid, utilisee
// par reg_setpoint() au meme titre que unoccupied_temp en chauffage
// (relecture PR #62 / issue #78).
static bool set_unoccupied_cool_locked(zone_t *t, float value)
{
    if (!isfinite(value)) value = t->unoccupied_cool_temp;
    // Bornes Matter (AbsMinCoolSetpointLimit/AbsMaxCoolSetpointLimit, 16-32 degC),
    // memes bornes que thermostat_save_zone (relecture PR #62).
    t->unoccupied_cool_temp = value < 16.0f ? 16.0f : (value > 32.0f ? 32.0f : value);
    return save_locked();
}

static bool set_mode_locked(zone_t *t, bool heating)
{
    if (t->frost_mode) { t->setpoint = t->setpoint_saved; t->frost_mode = false; }
    t->active_custom_handle = 0;                  // changement de mode : sort d'un preset personnalise
    t->heating = heating;
    t->integral = 0.0f;
    t->cycle_start_ms = 0;
    // En marche : action du nouveau mode appliquee tout de suite
    if (t->output) { send_actuator(t, true); t->last_switch_ms = now_ms(); }
    return save_locked();
}

static bool set_enabled_locked(zone_t *t, bool enabled)
{
    t->enabled = enabled;
    t->force_mode = 0;                           // toute bascule annule un forcage
    if (!enabled) {
        if (t->output) { send_actuator(t, false); t->output = false; t->last_switch_ms = now_ms(); }
        t->duty = 0.0f;
        t->integral = 0.0f;
    } else {
        t->integral = 0.0f;
        t->cycle_start_ms = 0;
    }
    return save_locked();
}

static bool set_frost_locked(zone_t *t, bool on)
{
    bool was_preset = t->active_custom_handle != 0;
    t->active_custom_handle = 0;   // Confort/Hors-gel et preset personnalise sont exclusifs
    if (on) {
        // Comme un preset personnalise, le hors-gel memorise la consigne Confort
        // en y entrant seulement si aucun des deux n'etait deja actif (sinon
        // setpoint_saved porte deja la bonne valeur, issue #80).
        if (!t->frost_mode && !was_preset) { t->setpoint_saved = t->setpoint; }
        t->setpoint = t->frost_temp;
        t->frost_mode = true;
        t->force_mode = 0;
    } else if (t->frost_mode || was_preset) {
        t->setpoint = t->setpoint_saved;
        t->frost_mode = false;
    }
    t->integral = 0.0f;
    t->cycle_start_ms = 0;
    return save_locked();
}

/**
 * Applique un preset personnalise Matter (issue #80) : comme set_frost_locked(),
 * la consigne Confort est memorisee dans setpoint_saved en entrant dans un preset
 * (si aucun preset ni hors-gel n'etait deja actif) et la consigne, l'etat actif et
 * la sauvegarde sont mis a jour en une seule fois, pour que active_custom_handle
 * soit bien persiste (contrairement a set_setpoint_locked(), qui le remet a 0).
 */
static bool set_custom_preset_locked(zone_t *t, uint8_t handle, float value)
{
    if (!isfinite(value)) value = t->setpoint;
    if (!t->frost_mode && !t->active_custom_handle) t->setpoint_saved = t->setpoint;
    t->frost_mode = false;
    t->setpoint = value < 0.0f ? 0.0f : (value > 40.0f ? 40.0f : value);
    t->active_custom_handle = handle;
    t->integral = 0.0f;
    t->cycle_start_ms = 0;
    return save_locked();
}

// ----------------------------------------------------------------------------
// Matter : chaque zone est un thermostat ponte (endpoint virtuel). Les
// ecritures d'un controleur arrivent dans la tache CHIP, qui ne prend jamais
// le verrou des zones (la tache des thermostats tient ce verrou en publiant
// vers Matter) : elles sont mises en file pour la tache des thermostats.
// ----------------------------------------------------------------------------

#define MSG_SYNC            1
#define MSG_WRITE           2
#define MSG_PRESET          3   // selection d'un preset Matter (issue #51/#80) : handle dans attr
#define MSG_RULE            5   // regle ou groupe d'actions : uid dans attr, operation dans ep
#define MSG_PRESET_COMMIT   4   // edition des presets perso validee par un controleur (issue #80)

typedef struct {
    uint8_t  kind;
    int      ep;
    uint32_t attr;
    int32_t  value;
} thermo_msg_t;

static QueueHandle_t s_q;
static QueueSetHandle_t s_qset;        // s_q + la file du chauffe-eau (pas de tache dediee, issue #57)
static volatile bool s_matter_on;
static volatile int s_vep[THERMO_MAX_ZONES];         // endpoint Matter de chaque zone (0 : aucun)

static void post_sync(void)
{
    thermo_msg_t m = { MSG_SYNC, 0, 0, 0 };
    if (s_q) xQueueSend(s_q, &m, 0);
}

static esp_err_t matter_write_cb(int ep, uint32_t cluster, uint32_t attr, int32_t value, bool is_null)
{
    bool ours = false;
    for (int i = 0; i < THERMO_MAX_ZONES && !ours; i++) ours = (ep > 1 && s_vep[i] == ep);
    if (!ours) return ESP_ERR_NOT_FOUND;
    if (cluster == 0x0201 && !is_null &&
        (attr == 0x0011 || attr == 0x0012 || attr == 0x0014 || attr == 0x0018 || attr == 0x001C)) {
        thermo_msg_t m = { MSG_WRITE, ep, attr, value };
        if (s_q) xQueueSend(s_q, &m, 0);
    }
    return ESP_OK;
}

/** SetActivePresetRequest d'un controleur (feature Presets, issue #51/#80). */
static esp_err_t matter_preset_cb(int ep, uint8_t handle)
{
    bool ours = false;
    for (int i = 0; i < THERMO_MAX_ZONES && !ours; i++) ours = (ep > 1 && s_vep[i] == ep);
    if (!ours) return ESP_ERR_NOT_FOUND;
    thermo_msg_t m = { MSG_PRESET, ep, handle, 0 };
    if (s_q) xQueueSend(s_q, &m, 0);
    return ESP_OK;
}

/** Edition des presets perso validee (AtomicRequest CommitWrite, issue #80). */
static esp_err_t matter_preset_commit_cb(int ep)
{
    bool ours = false;
    for (int i = 0; i < THERMO_MAX_ZONES && !ours; i++) ours = (ep > 1 && s_vep[i] == ep);
    if (!ours) return ESP_ERR_NOT_FOUND;
    thermo_msg_t m = { MSG_PRESET_COMMIT, ep, 0, 0 };
    // Delai (pas 0 comme les autres xQueueSend de ce fichier) : contrairement a
    // MSG_WRITE/MSG_PRESET (un etat qui sera republie au prochain cycle), rater ce
    // message laisse l'edition validee par le controleur jamais persistee (voir
    // matter_apply_preset_commit()) -- la tache des thermostats draine la file en
    // continu, 100 ms suffit largement sans risque de blocage cote tache CHIP.
    // Erreur renvoyee (pas ESP_OK) si l'envoi echoue : CommitPendingPresets()
    // (matter_bridge.cpp) en a besoin pour restaurer l'ancienne liste de presets
    // perso et lever l'edition en erreur vers le controleur plutot que de laisser
    // croire que l'edition a ete persistee (issue #80, revue PR #83).
    if (!s_q || xQueueSend(s_q, &m, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "Commit presets Matter sur l'endpoint %d : file pleine, edition perdue", ep);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

/**
 * Types d'appareil Matter de la zone : bit 0 chauffage, bit 1 froid, bit 2
 * LTNE (pas de capteur de temperature assigne, issue #109), bit 3 feature OCC
 * (capteur de presence assigne ET option "consigne reduite" activee --
 * sinon l'attribut UnoccupiedHeatingSetpoint serait ecrivable sans le moindre
 * effet sur la regulation, relecture PR #62). Determine aussi quand
 * l'endpoint Matter doit etre recree (matter_sync_zone, m_feat).
 */
static uint8_t zone_features(const zone_t *t)
{
    bool rev = t->action_heat[0] && t->action_cool[0];
    uint8_t f = (uint8_t)((t->heating || rev ? 1 : 0) | (!t->heating || rev ? 2 : 0));
    if (!t->sensor[0]) f |= 4;
    if (t->presence[0] && t->unoccupied_enabled) f |= 8;
    return f;
}

static void vep_rebuild(void)
{
    for (int i = 0; i < THERMO_MAX_ZONES; i++) s_vep[i] = (i < s_count && s_z[i].m_created) ? s_z[i].matter_ep : 0;
}

static int32_t clamp32(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

/** Cree l'endpoint de la zone si besoin, puis publie son etat (au changement). */
static void matter_sync_zone(zone_t *t, bool *dirty)
{
    // Zone retiree de Matter par l'utilisateur : pas d'endpoint (le numero
    // reste memorise pour la reprendre si elle est remise)
    if (matter_device_manager_is_excluded(MATTER_UID_BASE | t->uid)) {
        if (t->m_created) {
            matter_bridge_remove_endpoint(t->matter_ep);
            t->m_created = false;
        }
        return;
    }
    uint8_t feat = zone_features(t);
    if (t->m_created && t->m_feat != feat) {
        // Chauffage / froid changes, ou capteur ajoute/retire (LTNE, issue #109) :
        // les fonctions du cluster Thermostat sont fixees a la creation, l'endpoint
        // est recree
        matter_bridge_remove_endpoint(t->matter_ep);
        t->m_created = false;
        t->matter_ep = 0;
        *dirty = true;
    }
    if (!t->m_created) {
        matter_profile_t *p = (matter_profile_t *)calloc(1, sizeof(matter_profile_t));
        if (!p) return;
        p->caps = MCAP_THERMOSTAT;
        p->heat = feat & 1;
        p->cool = (feat & 2) != 0;
        p->presets = feat & 1;        // Confort/Hors-gel (issue #51) : chauffage uniquement
        p->virtual_zone = true;       // zone virtuelle (pas un vrai thermostat Zigbee, issue #78)
        p->ltne = (feat & 4) != 0;    // pas de capteur assigne (issue #109)
        p->occ = (feat & 8) != 0;
        p->link_count = 1;
        p->links[0].target = ML_TH_RUNNING;          // cree ThermostatRunningState
        int ep = matter_bridge_add_virtual_endpoint(MATTER_UID_BASE | t->uid, p, t->name,
                                                    "Thermostat virtuel", t->matter_ep);
        free(p);
        if (ep <= 1) return;
        if (ep != t->matter_ep) { t->matter_ep = ep; *dirty = true; }
        t->m_created = true;
        t->m_feat = feat;
        t->m_pushed = false;
        ESP_LOGI(TAG, "zone \"%s\" : thermostat Matter sur l'endpoint %d", t->name, ep);
    }

    int ep = t->matter_ep;
    int32_t temp = t->sensor_valid ? (int32_t)lroundf(t->current_temp * 100.0f) : 0;
    int32_t sp = (int32_t)lroundf(t->setpoint * 100.0f);
    int32_t usp = (int32_t)lroundf(t->unoccupied_temp * 100.0f);
    int32_t cool_usp = (int32_t)lroundf(t->unoccupied_cool_temp * 100.0f);
    int32_t mode = !t->enabled ? 0 : (t->heating ? 4 : 3);
    int32_t run = (t->enabled && t->actual_on) ? (t->heating ? 0x1 : 0x2) : 0;
    bool force = !t->m_pushed;
    if (force || t->m_valid != t->sensor_valid || t->m_temp != temp) {
        matter_bridge_set_number(ep, 0x0201, 0x0000, temp, !t->sensor_valid);
    }
    if (force || t->m_sp != sp) {
        if (feat & 1) matter_bridge_set_number(ep, 0x0201, 0x0012, clamp32(sp, 700, 3000), false);
        if (feat & 2) matter_bridge_set_number(ep, 0x0201, 0x0011, clamp32(sp, 1600, 3200), false);
    }
    if ((feat & 8) && (feat & 1) && (force || t->m_usp != usp)) {
        matter_bridge_set_number(ep, 0x0201, 0x0014, clamp32(usp, 700, 3000), false);
    }
    // UnoccupiedCoolingSetpoint : attribut cree par la feature Occupancy des
    // qu'une zone a le froid + l'option "consigne reduite" active (feat & 8,
    // pas feat & 4 qui est LTNE -- bug corrige en relecture PR #62) ; consulte
    // par reg_setpoint() en l'absence de presence (issue #78).
    if ((feat & 8) && (feat & 2) && (force || t->m_cool_usp != cool_usp)) {
        matter_bridge_set_number(ep, 0x0201, 0x0018, clamp32(cool_usp, 1600, 3200), false);
    }
    if (force || t->m_mode != mode) matter_bridge_set_number(ep, 0x0201, 0x001C, mode, false);
    if (force || t->m_run != run) matter_bridge_set_number(ep, 0x0201, 0x0029, run, false);
    if (feat & 1) {
        // Presets Matter (issue #51/#80) : "Confort" suit la consigne hors hors-gel
        // et hors preset personnalise (restauree a leur sortie, cf. setpoint_saved).
        int32_t comfort_sp = clamp32(
            (int32_t)lroundf(((t->frost_mode || t->active_custom_handle) ? t->setpoint_saved : t->setpoint) * 100.0f),
            700,
            3000
        );
        int32_t frost_sp = clamp32(
            (int32_t)lroundf(t->frost_temp * 100.0f),
            700,
            3000
        );
        matter_bridge_set_thermostat_presets(ep, comfort_sp, frost_sp, t->frost_mode,
            t->custom_presets, t->custom_preset_count, t->active_custom_handle);
    }
    if ((feat & 8) && (force || t->m_occ != t->occupied)) {
        matter_bridge_set_number(ep, 0x0201, 0x0002, t->occupied ? 1 : 0, false);
    }
    t->m_valid = t->sensor_valid;
    t->m_temp = temp;
    t->m_sp = sp;
    t->m_usp = usp;
    t->m_cool_usp = cool_usp;
    t->m_mode = mode;
    t->m_occ = t->occupied;
    t->m_run = run;
    t->m_pushed = true;
}

static void matter_sync_all(void)
{
    if (!s_matter_on || !matter_bridge_is_started()) return;
    bool dirty = false;
    for (int i = 0; i < s_count; i++) {
        zone_t *t = &s_z[i];
        if (!t->enabled) refresh_sensors(t);     // les zones actives le sont par la regulation
        matter_sync_zone(t, &dirty);
    }
    vep_rebuild();
    if (dirty) save_locked();                    // endpoints memorises
}

/** Ecriture d'un controleur Matter sur une zone. */
static void matter_apply_write(const thermo_msg_t *m)
{
    zone_t *t = NULL;
    for (int i = 0; i < s_count && !t; i++) if (s_z[i].m_created && s_z[i].matter_ep == m->ep) t = &s_z[i];
    if (!t) return;
    ESP_LOGI(TAG, "zone \"%s\" : Matter 0201/%04lX = %ld", t->name, (unsigned long)m->attr, (long)m->value);
    if (m->attr == 0x0012 || m->attr == 0x0011) {
        // Consigne du mode en cours (une zone n'a qu'une consigne)
        if ((m->attr == 0x0012) == t->heating) set_setpoint_locked(t, m->value / 100.0f);
    } else if (m->attr == 0x0014) {
        if (t->heating) set_unoccupied_locked(t, m->value / 100.0f);
    } else if (m->attr == 0x0018) {
        if (!t->heating) set_unoccupied_cool_locked(t, m->value / 100.0f);
    } else if (m->attr == 0x001C) {
        if (m->value == 0) {
            if (t->enabled) set_enabled_locked(t, false);
        } else if (m->value == 4 || m->value == 3) {
            bool heat = (m->value == 4);
            if (t->heating != heat) set_mode_locked(t, heat);
            if (!t->enabled) set_enabled_locked(t, true);
        }
    }
    refresh_sensors(t);
    t->m_pushed = false;                         // republier l'etat reel
}

/** SetActivePresetRequest applique a une zone (feature Presets, issue #51/#80). */
static void matter_apply_preset(const thermo_msg_t *m)
{
    zone_t *t = NULL;
    for (int i = 0; i < s_count && !t; i++) if (s_z[i].m_created && s_z[i].matter_ep == m->ep) t = &s_z[i];
    if (!t) return;
    uint8_t handle = (uint8_t)m->attr;
    if (handle == 0x01 || handle == 0x02) {
        ESP_LOGI(TAG, "zone \"%s\" : preset Matter -> %s", t->name, handle == 0x02 ? "Hors-gel" : "Confort");
        set_frost_locked(t, handle == 0x02);
    } else {
        const matter_preset_t *p = NULL;
        for (int i = 0; i < t->custom_preset_count; i++)
            if (t->custom_presets[i].handle == handle) { p = &t->custom_presets[i]; break; }
        if (!p) {
            ESP_LOGW(TAG, "zone \"%s\" : preset Matter personnalise 0x%02X introuvable", t->name, handle);
            return;
        }
        ESP_LOGI(TAG, "zone \"%s\" : preset Matter -> \"%s\"", t->name, p->name);
        set_custom_preset_locked(t, handle, p->heating_setpoint / 100.0f);
    }
    refresh_sensors(t);
    t->m_pushed = false;                         // republier l'etat reel (consigne, ActivePresetHandle...)
}

/**
 * Edition des presets personnalises validee par un controleur (AtomicRequest
 * CommitWrite, issue #80) : le contenu a deja ete valide a l'ajout (voir
 * thermostat_presets_delegate.h, AppendToPendingPresetList) et range cote
 * delegate Matter (CommitPendingPresets) ; on le relit ici pour le persister
 * dans la configuration de la zone.
 */
static void matter_apply_preset_commit(const thermo_msg_t *m)
{
    zone_t *t = NULL;
    for (int i = 0; i < s_count && !t; i++) if (s_z[i].m_created && s_z[i].matter_ep == m->ep) t = &s_z[i];
    if (!t) return;
    matter_preset_t fresh[MATTER_PRESET_MAX_CUSTOM];
    int count = 0;
    if (!matter_bridge_get_thermostat_custom_presets(m->ep, fresh, MATTER_PRESET_MAX_CUSTOM, &count)) return;

    const matter_preset_t *active = NULL;
    if (t->active_custom_handle) {
        for (int i = 0; i < count; i++)
            if (fresh[i].handle == t->active_custom_handle) { active = &fresh[i]; break; }
        if (!active) {
            t->setpoint = t->setpoint_saved;   // preset actif supprime par l'edition : repli sur Confort
            t->active_custom_handle = 0;
        }
    }

    memcpy(t->custom_presets, fresh, sizeof(matter_preset_t) * count);
    t->custom_preset_count = count;

    bool reapplied = false;
    if (active) {
        // Preset actif toujours present : si sa consigne a change, la reappliquer en
        // direct (set_custom_preset_locked() sauvegarde alors aussi le tableau qu'on
        // vient de copier ci-dessus, pas besoin d'un second save_locked()).
        float sp = active->heating_setpoint / 100.0f;
        if (fabsf(sp - t->setpoint) > 0.001f) { set_custom_preset_locked(t, active->handle, sp); reapplied = true; }
    }
    if (!reapplied) save_locked();
    ESP_LOGI(TAG, "zone \"%s\" : %d preset(s) personnalise(s) Matter mis a jour", t->name, count);
    refresh_sensors(t);
    t->m_pushed = false;                         // republier l'etat reel (Presets, ActivePresetHandle...)
}

/** Marche forcee, arret force ou retour en auto (zone activee). */
static bool set_force_locked(zone_t *t, int mode)
{
    bool same = t->force_mode == mode;
    t->force_mode = mode;
    if (mode == 1) { send_actuator(t, true); t->output = true; t->last_switch_ms = now_ms(); }
    else if (mode == 2) { send_actuator(t, false); t->output = false; t->last_switch_ms = now_ms(); }
    return same || save_locked();
}

/** Reglage demande par une regle : rien n'est ecrit en flash si rien ne change. */
static void rule_apply(const thermo_msg_t *m)
{
    zone_t *t = NULL;
    for (int i = 0; i < s_count && !t; i++) if (s_z[i].uid == m->attr) t = &s_z[i];
    if (!t) return;                              // supprimee entre-temps
    float v = m->value / 100.0f;
    switch (m->ep) {
    case THERMO_RULE_SETPOINT:
        if (t->frost_mode) {
            // Le hors-gel n'est quitte que volontairement : consigne gardee pour la suite
            ESP_LOGI(TAG, "zone \"%s\" : consigne %.1f gardee pour la sortie du hors-gel (regle)", t->name, v);
            if (fabsf(t->setpoint_saved - v) > 0.001f) { t->setpoint_saved = v; save_locked(); }
            return;
        }
        ESP_LOGI(TAG, "zone \"%s\" : consigne %.1f (regle)", t->name, v);
        if (t->active_custom_handle || fabsf(t->setpoint - v) > 0.001f) set_setpoint_locked(t, v);
        return;
    case THERMO_RULE_AUTO: case THERMO_RULE_ON: case THERMO_RULE_OFF:
        if (!t->enabled) return;
        ESP_LOGI(TAG, "zone \"%s\" : mode force %d (regle)", t->name, m->ep - THERMO_RULE_AUTO);
        set_force_locked(t, m->ep - THERMO_RULE_AUTO);
        return;
    case THERMO_RULE_FROST: case THERMO_RULE_UNFROST: {
        bool on = m->ep == THERMO_RULE_FROST;
        ESP_LOGI(TAG, "zone \"%s\" : hors-gel %s (regle)", t->name, on ? "active" : "quitte");
        if (t->frost_mode != on) set_frost_locked(t, on);
        return;
    }
    default:
        return;
    }
}

bool thermostat_rule_action(uint32_t uid, const char *name, thermo_rule_op_t op, int centi,
                            char *err, size_t err_len)
{
    // Attente bornee : la tache des thermostats garde le verrou pendant ses envois
    if (!s_q || !s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(500)) != pdTRUE) {
        snprintf(err, err_len, "thermostats occup\xC3\xA9s");
        return false;
    }
    const zone_t *t = NULL;
    for (int i = 0; i < s_count && !t; i++)
        if (uid ? s_z[i].uid == uid : (name && name[0] && !strcasecmp(s_z[i].name, name))) t = &s_z[i];
    bool ok = false;
    if (!t) snprintf(err, err_len, "zone introuvable");
    else if (op >= THERMO_RULE_AUTO && op <= THERMO_RULE_OFF && !t->enabled)
        snprintf(err, err_len, "zone d\xC3\xA9sactiv\xC3\xA9" "e");
    else if (op == THERMO_RULE_FROST && !t->heating)
        snprintf(err, err_len, "pas de hors-gel en rafra\xC3\xAEchissement");
    else {
        ok = true;
        uid = t->uid;
    }
    unlock();
    if (!ok) return false;
    thermo_msg_t m = { MSG_RULE, (int)op, uid, centi };
    if (xQueueSend(s_q, &m, 0) == pdTRUE) return true;
    snprintf(err, err_len, "file des thermostats pleine");
    return false;
}

void thermostat_matter_refresh(void) { post_sync(); }

void thermostat_matter_start(void)
{
    matter_bridge_set_virtual_write_cb(matter_write_cb);
    matter_bridge_set_thermostat_preset_cb(matter_preset_cb);
    matter_bridge_set_thermostat_preset_commit_cb(matter_preset_commit_cb);
    s_matter_on = true;
    post_sync();
}

static void regulation_task(void *arg)
{
    (void)arg;
    QueueHandle_t wh_q = water_heater_get_queue();   // NULL si water_heater_init() a echoue
    int64_t next_tick = now_ms() + TICK_MS;
    int ticks = 0;
    for (;;) {
        int64_t wait = next_tick - now_ms();
        if (wait > 0) {
            QueueSetMemberHandle_t ready = xQueueSelectFromSet(s_qset, pdMS_TO_TICKS(wait));
            if (ready == s_q) {
                thermo_msg_t m;
                xQueueReceive(s_q, &m, 0);
                lock();
                if (m.kind == MSG_WRITE) matter_apply_write(&m);
                else if (m.kind == MSG_PRESET) matter_apply_preset(&m);
                else if (m.kind == MSG_PRESET_COMMIT) matter_apply_preset_commit(&m);
                else if (m.kind == MSG_RULE) rule_apply(&m);
                matter_sync_all();
                unlock();
                continue;
            }
            if (ready && ready == wh_q) {
                water_heater_process_queue_once();
                continue;
            }
        }
        lock();
        regulation_tick();
        matter_sync_all();
        unlock();
        if (wh_q) water_heater_tick();           // regulation chauffe-eau (pas de tache dediee, issue #57)
        presence_tick();                         // remise a zero horaire, enregistrement differe
        temp_history_tick();                     // releve minute des sondes du graphe d'usage
        // Mesure unique ~10 min apres le demarrage (pile stabilisee) : la
        // tache gere depuis peu l'endpoint Water Heater en plus du
        // thermostat, sans tache dediee (6 Ko, RAM interne) - a relever sur
        // materiel reel (revue PR #57).
        if (++ticks == 20) {
            ESP_LOGW(TAG, "pile tache \"thermo\" : %u octets de marge restants",
                     (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
        }
        next_tick = now_ms() + TICK_MS;
    }
}

esp_err_t thermostat_init(void)
{
    if (s_z) return ESP_OK;
    s_z = (zone_t *)heap_caps_calloc(THERMO_MAX_ZONES, sizeof(zone_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_z) s_z = (zone_t *)calloc(THERMO_MAX_ZONES, sizeof(zone_t));
    s_lock = xSemaphoreCreateMutex();
    s_q = xQueueCreate(16, sizeof(thermo_msg_t));
    if (!s_z || !s_lock || !s_q) return ESP_ERR_NO_MEM;
    load_config();
    presence_init();
    temp_history_init();
    // Queue set : la regulation du chauffe-eau (components/water_heater/) n'a
    // pas de tache dediee, pour economiser 6 Ko de pile en RAM interne (issue
    // #57) ; elle est reveillee par les memes messages Matter que le
    // thermostat, dans cette meme tache. water_heater_init() doit avoir cree
    // sa file avant cet appel (voir l'ordre dans main.cpp) : une file ajoutee
    // a un set doit etre vide, ce qui est le cas avant tout *_matter_start().
    s_qset = xQueueCreateSet(32);
    if (!s_qset) return ESP_ERR_NO_MEM;
    if (xQueueAddToSet(s_q, s_qset) != pdPASS) {
        ESP_LOGE(TAG, "xQueueAddToSet(s_q) echoue : messages thermostat jamais traites");
    }
    QueueHandle_t wh_q = water_heater_get_queue();
    if (wh_q && xQueueAddToSet(wh_q, s_qset) != pdPASS) {
        ESP_LOGE(TAG, "xQueueAddToSet(wh_q) echoue : messages chauffe-eau jamais traites");
    }
    // Pile en RAM interne : la tache envoie des trames ZiGate, publie vers
    // Matter et enregistre la configuration (thermostat et chauffe-eau)
    // apres une commande Matter
    if (xTaskCreate(regulation_task, "thermo", 6144, NULL, 3, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

// ----------------------------------------------------------------------------
// Modifications depuis la page web
// ----------------------------------------------------------------------------

bool thermostat_set_setpoint(int id, float value)
{
    lock();
    zone_t *t = zone_get(id);
    bool ok = t && set_setpoint_locked(t, value);
    unlock();
    post_sync();
    return ok;
}

bool thermostat_set_frost(int id, bool on)
{
    lock();
    zone_t *t = zone_get(id);
    bool ok = t && set_frost_locked(t, on);
    unlock();
    post_sync();
    return ok;
}

void thermostat_set_shed(uint32_t uid, int mode)
{
    if (mode < 0 || mode > 3) mode = 0;
    lock();
    for (int i = 0; i < s_count; i++) {
        zone_t *t = &s_z[i];
        if (uid && t->uid != uid) continue;
        if (t->shed == mode) continue;
        t->shed = mode;
        t->cycle_start_ms = 0;                   // nouveau cycle TPI avec la consigne reduite
    }
    unlock();
}

bool thermostat_set_mode(int id, bool heating)
{
    lock();
    zone_t *t = zone_get(id);
    bool ok = t && set_mode_locked(t, heating);
    unlock();
    post_sync();
    return ok;
}

bool thermostat_set_force(int id, int mode)
{
    lock();
    zone_t *t = zone_get(id);
    bool ok = t && t->enabled && mode >= 0 && mode <= 2;   // zone desactivee : refuse
    if (ok) ok = set_force_locked(t, mode);
    unlock();
    post_sync();
    return ok;
}

bool thermostat_toggle(int id)
{
    lock();
    zone_t *t = zone_get(id);
    bool ok = t && set_enabled_locked(t, !t->enabled);
    unlock();
    post_sync();
    return ok;
}

bool thermostat_delete(int id)
{
    lock();
    zone_t *t = zone_get(id);
    bool ok = t != NULL;
    uint64_t matter_uid = 0;
    if (t) {
        matter_uid = MATTER_UID_BASE | t->uid;
        // L'appareil d'une zone supprimee en marche est coupe (la LiXee-Box le
        // laissait allume), et son thermostat Matter disparait
        if (t->output) send_actuator(t, false);
        if (t->m_created) matter_bridge_remove_endpoint(t->matter_ep);
        for (int k = id; k < s_count - 1; k++) s_z[k] = s_z[k + 1];
        s_count--;
        memset(&s_z[s_count], 0, sizeof(zone_t));
        vep_rebuild();
        ok = save_locked();
    }
    unlock();
    // Le retrait de Matter d'une zone supprimee ne sert plus : il occupait une
    // place de la liste (hors verrou : le rappel d'exposition peut y revenir)
    if (matter_uid && matter_device_manager_is_excluded(matter_uid))
        matter_device_manager_set_excluded(matter_uid, false);
    return ok;
}
