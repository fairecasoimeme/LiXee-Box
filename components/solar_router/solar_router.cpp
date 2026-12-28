// ============================================================================
// Routeur solaire tout ou rien - voir solar_router.h
//
// Toutes les 5 s :
//  1. compteurs du jour (temps de marche, kWh routes) et detection des
//     actions manuelles (etat de la prise different de la derniere commande) ;
//  2. delestage en cours : tout est coupe ;
//  3. complement en heures creuses : charge dont l'objectif du jour n'est pas
//     atteint, la nuit (18 h -> fin de journee) et en heures creuses ;
//  4. surplus : la charge prioritaire suivante est allumee si l'injection
//     couvre sa puissance plus la marge depuis onDelay s ; si elle ne tient
//     qu'en coupant des charges moins prioritaires, elles sont coupees ;
//  5. soutirage au-dela de la marge depuis offDelay s : la charge routee la
//     moins prioritaire est coupee (duree minimale allumee respectee).
// Apres chaque commande, 30 s sans decision : le Linky doit voir l'effet.
// Simulation (mode developpeur) : puissance reseau imposee, voir solar_router.h.
// ============================================================================

#include "solar_router.h"
#include "energy_service.h"
#include "delestage.h"
#include "device_data.h"
#include "zigate_devices.h"
#include "zigate_driver.h"
#include "zigate_actions.h"
#include "ip_devices.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <math.h>

static const char *TAG = "ROUTER";

#define CFG_PATH      "/littlefs/config/routeur.json"
#define DAY_PATH      "/littlefs/config/routeurDay.json"
#define TICK_MS       5000
#define SETTLE_US     (30LL * 1000000)      // apres une commande : le Linky doit voir l'effet
#define NODATA_US     (120LL * 1000000)     // Linky muet : charges routees coupees
#define SATISFIED_US  (180LL * 1000000)     // allumee sans consommer depuis 3 min : satisfaite
#define DEFAULT_W     1000                  // puissance d'une charge jamais mesuree ni saisie
#define SAVE_EVERY_US (600LL * 1000000)
#define CONFIRM_US    (30LL * 1000000)      // etat attendu apres une commande
#define BLOCK_US      (600LL * 1000000)     // charge qui n'obeit pas : laissee 10 min
#define REFUSED_US    (60LL * 1000000)      // commande refusee (appareil, module IP) : nouvel essai
#define ESTIMATED_ON_S 60                   // injection estimee : courant remonte une fois par minute
// Borne go-e en surplus (modele go-e-Charger, data/tp/ip.json) : actions du template
#define CMD_GOE_SURPLUS 503                 // 1 : mode eco + surplus PV (lmo=4, fup), 0 : normal
#define CMD_GOE_GRID    504                 // puissance reseau signee, a envoyer toutes les 5 s (ids)

typedef struct {
    char ieee[20];
    char name[33];
    int  power;             // W saisis, 0 : mesuree par la prise
    int  min_on, min_off;   // minutes
    int  from, to;          // plage autorisee (minutes du jour), -1 : toute la journee
    int  goal;              // objectif journalier (minutes), 0 : aucun
    bool hc;                // complement en heures creuses
} load_cfg_t;

typedef struct {
    bool       enabled;
    int        margin;      // W
    int        on_delay;    // s
    int        off_delay;   // s
    int        manual_pause;// minutes
    int        day_end;     // minutes du jour : fin de la journee de comptage
    int        n;
    load_cfg_t load[ROUTER_MAX_LOADS];
    char       charger[20];         // borne go-e en surplus (IEEE), "" : aucune
    bool       charger_on;
} rcfg_t;

typedef enum {
    ST_OFF = 0, ST_ON, ST_WAIT, ST_FORCED, ST_MANUAL, ST_SATISFIED, ST_WINDOW, ST_MINOFF,
    ST_MISSING, ST_DELESTAGE, ST_NOSURPLUS
} lstate_t;

static const char *const ST_KEY[] = { "off", "on", "wait", "forced", "manual", "satisfied", "window",
                                      "minoff", "missing", "delestage", "nosurplus" };

typedef struct {
    bool     on;            // derniere commande du routeur (ou etat constate)
    bool     forced;        // allumee pour le complement en heures creuses
    bool     present;       // appareil connu et commandable
    bool     seen;          // etat deja lu une fois (demarrage : repris tel quel)
    bool     known;         // etat lu sur l'appareil
    bool     actual;        // etat lu
    bool     is_on;         // etat retenu : remonte apres la commande, sinon la commande
    int64_t  changed_us;    // derniere commande ou changement constate
    int64_t  manual_until;  // pause apres une action manuelle
    int64_t  idle_since;    // allumee sans consommer depuis
    bool     metering;      // la prise mesure sa puissance
    int      measured;      // W mesures (si metering)
    int      learned;       // W appris (mesure pendant la marche)
    int      counted;       // W comptes dans le surplus (allumee)
    int32_t  run_s;         // temps de marche du jour
    int32_t  forced_s;      // dont complement heures creuses
    double   wh;            // energie routee du jour (surplus)
    int64_t  confirm_until; // etat attendu de l'appareil avant (0 : rien en attente)
    uint8_t  confirm_tries; // nouvel envoi deja fait
    bool     unconfirmed;   // l'appareil n'a pas confirme la derniere commande
    int64_t  blocked_until; // plus d'allumage avant (commande refusee, pas d'effet)
    lstate_t st;
} load_rt_t;

static rcfg_t            s_cfg;
static load_rt_t         s_rt[ROUTER_MAX_LOADS];
static SemaphoreHandle_t s_mx;
static TaskHandle_t      s_task;

// Mesure et etat global
static energy_grid_t s_grid;
static bool          s_hc, s_deles, s_night;
static int           s_free, s_routed, s_routed_on;
static char          s_reason[80];
static char          s_day[12];          // jour de comptage (AAAA-MM-JJ)
static double        s_wh, s_eur;        // routes aujourd'hui
static int64_t       s_last_data_us, s_settle_until, s_cand_since, s_cut_since, s_last_save;
static int           s_cand = -1;
static cJSON        *s_day_pending;
static int64_t       s_chg_push_us;      // dernier envoi de la puissance reseau a la borne
static bool          s_chg_push_ok;      // compteurs du fichier, repris quand l'heure est valide
// Puissance d'une charge sans mesure, apprise du Linky : variation du reseau
// entre avant la commande et la fin de l'attente qui la suit (commande seule)
static int           s_cmds_tick, s_cmd_i = -1;
static bool          s_cmd_on;
static int           s_learn_i = -1;
static bool          s_learn_on;
static int32_t       s_learn_ref;
static int64_t       s_learn_at;
static int64_t       s_sim_until;        // simulation (essais) en cours jusqu'a
static int           s_sim_net;
static bool          s_sim_hc;

static void lock(void)   { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mx); }
static int64_t now_us(void) { return esp_timer_get_time(); }

// ----------------------------------------------------------------------------
// Fichiers
// ----------------------------------------------------------------------------

static cJSON *read_json(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 16384) { fclose(f); return NULL; }
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = '\0';
    cJSON *j = cJSON_Parse(buf);
    free(buf);
    return j;
}

static bool write_json(const char *path, cJSON *j)
{
    char *t = cJSON_PrintUnformatted(j);
    if (!t) return false;
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    bool ok = f && fwrite(t, 1, strlen(t), f) == strlen(t);
    if (f) ok = (fclose(f) == 0) && ok;
    cJSON_free(t);
    if (!ok) { remove(tmp); return false; }
    // rename remplace la cible d'un coup ; ne la supprimer que s'il echoue
    if (rename(tmp, path) == 0) return true;
    remove(path);
    return rename(tmp, path) == 0;
}

static int jint(const cJSON *o, const char *k, int def, int lo, int hi)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    int x = cJSON_IsNumber(v) ? v->valueint : def;
    return x < lo ? lo : (x > hi ? hi : x);
}

/** "HH:MM" -> minutes, -1 si vide ou invalide. */
static int hhmm(const char *s)
{
    int h, m;
    if (!s || sscanf(s, "%d:%d", &h, &m) != 2 || h < 0 || h > 24 || m < 0 || m > 59) return -1;
    return h * 60 + m > 1440 ? 1440 : h * 60 + m;
}

static void fmt_hhmm(int m, char *out, size_t len)
{
    if (m < 0) out[0] = '\0';
    else snprintf(out, len, "%02d:%02d", m / 60, m % 60);
}

/** Reglages depuis un objet JSON (fichier ou POST). msg si invalide. */
static bool parse_cfg(const cJSON *j, rcfg_t *c, char *msg, size_t len)
{
    memset(c, 0, sizeof(*c));
    c->enabled = cJSON_IsTrue(cJSON_GetObjectItem(j, "enabled"));
    c->margin = jint(j, "margin", 100, 0, 2000);
    c->on_delay = jint(j, "onDelay", 60, 10, 1800);
    c->off_delay = jint(j, "offDelay", 20, 5, 600);
    c->manual_pause = jint(j, "manualPause", 30, 0, 1440);
    const cJSON *ch = cJSON_GetObjectItem(j, "charger");
    const cJSON *ci = cJSON_GetObjectItem(ch, "ieee");
    if (cJSON_IsString(ci) && strlen(ci->valuestring) < sizeof(c->charger)) {
        strlcpy(c->charger, ci->valuestring, sizeof(c->charger));
        for (char *p = c->charger; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    }
    c->charger_on = c->charger[0] && cJSON_IsTrue(cJSON_GetObjectItem(ch, "enabled"));
    const cJSON *de = cJSON_GetObjectItem(j, "dayEnd");
    c->day_end = cJSON_IsString(de) ? hhmm(de->valuestring) : -1;
    if (c->day_end < 0 || c->day_end >= 1440) c->day_end = 7 * 60;
    const cJSON *l;
    cJSON_ArrayForEach(l, cJSON_GetObjectItem(j, "loads")) {
        const cJSON *ie = cJSON_GetObjectItem(l, "ieee");
        if (!cJSON_IsString(ie) || strlen(ie->valuestring) < 4 || strlen(ie->valuestring) >= sizeof(c->load[0].ieee)) continue;
        if (c->n >= ROUTER_MAX_LOADS) { if (msg) snprintf(msg, len, "%d charges au plus", ROUTER_MAX_LOADS); return false; }
        bool dup = false;
        for (int k = 0; k < c->n; k++) if (!strcasecmp(c->load[k].ieee, ie->valuestring)) dup = true;
        if (dup) { if (msg) strlcpy(msg, "Un appareil ne peut être qu'une seule charge", len); return false; }
        load_cfg_t *L = &c->load[c->n++];
        strlcpy(L->ieee, ie->valuestring, sizeof(L->ieee));
        for (char *p = L->ieee; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
        const cJSON *nm = cJSON_GetObjectItem(l, "name");
        if (cJSON_IsString(nm)) strlcpy(L->name, nm->valuestring, sizeof(L->name));
        L->power = jint(l, "power", 0, 0, 20000);
        L->min_on = jint(l, "minOn", 5, 0, 600);
        L->min_off = jint(l, "minOff", 5, 0, 600);
        const cJSON *f = cJSON_GetObjectItem(l, "from"), *t = cJSON_GetObjectItem(l, "to");
        L->from = cJSON_IsString(f) ? hhmm(f->valuestring) : -1;
        L->to = cJSON_IsString(t) ? hhmm(t->valuestring) : -1;
        if (L->from < 0 || L->to < 0 || L->from == L->to) L->from = L->to = -1;
        L->goal = jint(l, "goal", 0, 0, 1440);
        L->hc = cJSON_IsTrue(cJSON_GetObjectItem(l, "hc"));
    }
    return true;
}

static cJSON *cfg_to_json(const rcfg_t *c)
{
    cJSON *j = cJSON_CreateObject();
    char t[8];
    cJSON_AddBoolToObject(j, "enabled", c->enabled);
    cJSON_AddNumberToObject(j, "margin", c->margin);
    cJSON_AddNumberToObject(j, "onDelay", c->on_delay);
    cJSON_AddNumberToObject(j, "offDelay", c->off_delay);
    cJSON_AddNumberToObject(j, "manualPause", c->manual_pause);
    fmt_hhmm(c->day_end, t, sizeof(t));
    cJSON_AddStringToObject(j, "dayEnd", t);
    cJSON *chg = cJSON_AddObjectToObject(j, "charger");
    cJSON_AddStringToObject(chg, "ieee", c->charger);
    cJSON_AddBoolToObject(chg, "enabled", c->charger_on);
    cJSON *arr = cJSON_AddArrayToObject(j, "loads");
    for (int i = 0; i < c->n; i++) {
        const load_cfg_t *L = &c->load[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ieee", L->ieee);
        cJSON_AddStringToObject(o, "name", L->name);
        cJSON_AddNumberToObject(o, "power", L->power);
        cJSON_AddNumberToObject(o, "minOn", L->min_on);
        cJSON_AddNumberToObject(o, "minOff", L->min_off);
        fmt_hhmm(L->from, t, sizeof(t));
        cJSON_AddStringToObject(o, "from", t);
        fmt_hhmm(L->to, t, sizeof(t));
        cJSON_AddStringToObject(o, "to", t);
        cJSON_AddNumberToObject(o, "goal", L->goal);
        cJSON_AddBoolToObject(o, "hc", L->hc);
        cJSON_AddItemToArray(arr, o);
    }
    return j;
}

/** Jour de comptage : la journee va de day_end a day_end (complement de nuit compris). */
static void day_key(int day_end, char *out, size_t len)
{
    time_t t = time(NULL) - (time_t)day_end * 60;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, len, "%Y-%m-%d", &tm);
}

static bool time_valid(void)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_year > 120;
}

static void save_day_locked(void)
{
    if (s_day_pending) return;            // heure pas encore valide : le fichier fait foi
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "day", s_day);
    cJSON_AddNumberToObject(j, "wh", round(s_wh * 10) / 10);
    cJSON_AddNumberToObject(j, "eur", round(s_eur * 1000) / 1000);
    cJSON *l = cJSON_AddObjectToObject(j, "loads");
    for (int i = 0; i < s_cfg.n; i++) {
        cJSON *o = cJSON_AddObjectToObject(l, s_cfg.load[i].ieee);
        cJSON_AddNumberToObject(o, "run", s_rt[i].run_s);
        cJSON_AddNumberToObject(o, "forced", s_rt[i].forced_s);
        cJSON_AddNumberToObject(o, "wh", round(s_rt[i].wh * 10) / 10);
        cJSON_AddNumberToObject(o, "learned", s_rt[i].learned);
    }
    write_json(DAY_PATH, j);
    cJSON_Delete(j);
    s_last_save = now_us();
}

/**
 * Compteurs du fichier repris s'ils sont du jour en cours. Appele une fois
 * l'heure valide : apres une coupure de courant, l'heure n'est connue qu'a la
 * synchronisation NTP ; avant, le jour de 1970 effacait ceux de la journee.
 */
static void apply_day_locked(void)
{
    cJSON *j = s_day_pending;
    s_day_pending = NULL;
    const cJSON *d = cJSON_GetObjectItem(j, "day");
    char cur[12];
    day_key(s_cfg.day_end, cur, sizeof(cur));
    strlcpy(s_day, cur, sizeof(s_day));
    bool same = cJSON_IsString(d) && !strcmp(d->valuestring, cur);
    if (same) {
        const cJSON *v;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(j, "wh"))) s_wh += v->valuedouble;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(j, "eur"))) s_eur += v->valuedouble;
        const cJSON *l = cJSON_GetObjectItem(j, "loads");
        for (int i = 0; i < s_cfg.n; i++) {
            const cJSON *o = cJSON_GetObjectItem(l, s_cfg.load[i].ieee);
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "run"))) s_rt[i].run_s += v->valueint;
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "forced"))) s_rt[i].forced_s += v->valueint;
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "wh"))) s_rt[i].wh += v->valuedouble;
        }
    }
    cJSON_Delete(j);
    ESP_LOGI(TAG, "Jour %s : compteurs %s", s_day, same ? "repris" : "remis a zero");
}

static void load_day_locked(void)
{
    cJSON *j = read_json(DAY_PATH);
    s_day_pending = j ? j : cJSON_CreateObject();
    // Puissances apprises : sans rapport avec le jour
    const cJSON *l = cJSON_GetObjectItem(s_day_pending, "loads");
    for (int i = 0; i < s_cfg.n; i++) {
        const cJSON *o = cJSON_GetObjectItem(l, s_cfg.load[i].ieee), *v;
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "learned"))) s_rt[i].learned = v->valueint;
    }
    if (time_valid()) apply_day_locked();
}

// ----------------------------------------------------------------------------
// Appareils
// ----------------------------------------------------------------------------

static uint64_t ieee_of(const char *s) { return (s && s[0]) ? strtoull(s, NULL, 16) : 0; }

/** Action marche / arret du template (On/Off Zigbee ou booleen Tuya), NULL sinon. */
static const devdata_template_action_t *onoff_action(const devdata_template_t *t, bool on)
{
    for (int i = 0; t && t->loaded && i < t->action_count; i++) {
        const devdata_template_action_t *a = &t->actions[i];
        if ((a->command == ZB_ACT_ONOFF || a->command == ZB_ACT_TUYA_BOOL) && a->value == (on ? 1 : 0)) return a;
    }
    return NULL;
}

static bool is_zlinky(const zigate_device_t *d) { return d && !strncmp(d->model, "ZLinky", 6); }

/** Appareil commandable en marche / arret (Zigbee : action ou cluster 0006 ; IP : action 146). */
static bool switchable(uint64_t ieee, bool *ip)
{
    const devdata_template_t *t = device_data_get_template(ieee);
    *ip = ip_devices_is_ip(ieee);
    if (*ip) return onoff_action(t, true) && onoff_action(t, false);
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (!d || is_zlinky(d)) return false;
    if (onoff_action(t, true) && onoff_action(t, false)) return true;
    return zigate_device_has_cluster(d, 0x0006);
}

/** La prise mesure-t-elle sa puissance (0B04/050B dans le template) ? */
static bool has_metering(uint64_t ieee)
{
    const devdata_template_t *t = device_data_get_template(ieee);
    for (int i = 0; t && t->loaded && i < t->state_count; i++) {
        if (t->states[i].cluster == 0x0B04 && t->states[i].attribute == 0x050B) return true;
    }
    return device_data_get_attr(ieee, 0x0B04, 0x050B) != NULL;
}

/** Puissance mesuree (W), -1 si inconnue. */
static int measured_w(uint64_t ieee)
{
    const devdata_attr_t *a = device_data_get_attr(ieee, 0x0B04, 0x050B);
    int64_t v;
    if (!a || !a->value[0] || !device_data_hex_to_int64(a->value, a->type, 0x0B04, 0x050B, &v)) return -1;
    double w = (double)v * device_data_get_coefficient(ieee, 0x0B04, 0x050B);
    return w < 0 ? 0 : (int)lround(w);
}

/** Etat lu (0006/0000) et date de sa remontee (us depuis le demarrage), false si inconnu. */
static bool read_state(uint64_t ieee, bool *on, int64_t *at_us)
{
    const devdata_attr_t *a = device_data_get_attr(ieee, 0x0006, 0x0000);
    if (!a || !a->value[0]) return false;
    *on = strtol(a->value, NULL, 16) != 0;
    *at_us = (int64_t)a->last_update * 1000000;
    return true;
}

static void device_label(uint64_t ieee, char *out, size_t len)
{
    out[0] = '\0';
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (d && d->alias[0]) { strlcpy(out, d->alias, len); return; }
    const device_data_t *dd = device_data_find(ieee);
    if (dd && dd->info.alias[0]) { strlcpy(out, dd->info.alias, len); return; }
    ipdev_info_t ip;
    if (ip_devices_find(ieee, &ip)) { strlcpy(out, ip.model, len); return; }
    if (d && d->model[0]) { strlcpy(out, d->model, len); return; }
    snprintf(out, len, "%016llX", (unsigned long long)ieee);
}

static bool send_onoff(uint64_t ieee, bool on)
{
    if (ip_devices_is_ip(ieee)) return ip_devices_send_onoff(ieee, on) == ESP_OK;
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (!d) return false;
    const devdata_template_action_t *a = onoff_action(device_data_get_template(ieee), on);
    esp_err_t e;
    if (a) {
        uint8_t ep = a->endpoint ? a->endpoint : zigate_device_cluster_ep(d, 0x0006);
        e = zigate_action_send(a->command, d->short_addr, ep, a->value, a->cluster, a->manufacturer_code);
    } else {
        e = zigate_send_onoff(d->short_addr, zigate_device_cluster_ep(d, 0x0006), on ? 1 : 0);
    }
    return e == ESP_OK;
}

/** Borne go-e pilotable en surplus : appareil IP dont le template a l'envoi de la puissance reseau. */
static bool goe_capable(uint64_t ieee)
{
    if (!ip_devices_is_ip(ieee)) return false;
    const devdata_template_t *t = device_data_get_template(ieee);
    for (int i = 0; t && t->loaded && i < t->action_count; i++) {
        if (t->actions[i].command == CMD_GOE_GRID) return true;
    }
    return false;
}

/** Mode de la borne : surplus PV gere par elle (eco + fup) ou normal. */
static void charger_mode(const char *ieee_s, bool surplus)
{
    uint64_t ieee = ieee_of(ieee_s);
    if (!ieee || !goe_capable(ieee)) return;
    esp_err_t e = ip_devices_send_action(ieee, CMD_GOE_SURPLUS, 0, surplus ? 1 : 0);
    ESP_LOGI(TAG, "Borne %s : surplus solaire %s%s", ieee_s, surplus ? "active" : "arrete", e == ESP_OK ? "" : " (refuse)");
}

/** Valeur numerique d'un attribut (coefficient du template applique), false si inconnue. */
static bool attr_num(uint64_t ieee, uint16_t cl, uint16_t at, double *out)
{
    const devdata_attr_t *a = device_data_get_attr(ieee, cl, at);
    int64_t v;
    if (!a || !a->value[0] || !device_data_hex_to_int64(a->value, a->type, cl, at, &v)) return false;
    *out = (double)v * device_data_get_coefficient(ieee, cl, at);
    return true;
}

/** Demande l'etat a l'appareil (lecture Zigbee 0006/0000, releve IP). */
static void request_state(uint64_t ieee)
{
    if (ip_devices_is_ip(ieee)) { ip_devices_poll_now(ieee); return; }
    const zigate_device_t *d = zigate_devices_find_by_ieee(ieee);
    if (d && zigate_device_has_cluster(d, 0x0006))
        zigate_read_attribute(d->short_addr, zigate_device_cluster_ep(d, 0x0006), 0x0006, 0x0000);
}

// ----------------------------------------------------------------------------
// Regulation
// ----------------------------------------------------------------------------

static void command_locked(int i, bool on, bool forced, const char *why)
{
    uint64_t ieee = ieee_of(s_cfg.load[i].ieee);
    load_rt_t *r = &s_rt[i];
    int64_t now = now_us();
    bool ok = send_onoff(ieee, on);
    s_cmds_tick++;
    s_cmd_i = i;
    s_cmd_on = on;
    s_settle_until = now + SETTLE_US;
    if (!ok) {
        // Refusee (appareil inconnu, module IP arrete...) : etat inchange
        r->blocked_until = now + REFUSED_US;
        ESP_LOGW(TAG, "%s %s (%s) : commande refusee", on ? "Allume" : "Coupe", s_cfg.load[i].ieee, why);
        return;
    }
    r->on = on;
    r->is_on = on;
    r->forced = on && forced;
    r->changed_us = now;
    r->idle_since = 0;
    // Etat attendu dans les 30 s si l'appareil remonte son etat
    r->confirm_until = r->known ? now + CONFIRM_US : 0;
    r->confirm_tries = 0;
    ESP_LOGI(TAG, "%s %s (%s)", on ? "Allume" : "Coupe", s_cfg.load[i].ieee, why);
}

static int load_power(int i)
{
    const load_rt_t *r = &s_rt[i];
    if (s_cfg.load[i].power > 0) return s_cfg.load[i].power;
    if (r->learned > 0) return r->learned;
    return DEFAULT_W;
}

static bool in_window(const load_cfg_t *L, int mins)
{
    if (L->from < 0) return true;
    return L->from < L->to ? (mins >= L->from && mins < L->to) : (mins >= L->from || mins < L->to);
}

static bool icontains(const char *s, const char *needle)
{
    size_t n = strlen(needle);
    for (; s && *s; s++) if (!strncasecmp(s, needle, n)) return true;
    return false;
}

/** Index tarifaire en cours en heures creuses (PTEC "HC..", LTARF "HEURES CREUSES", Tempo "HCJB"...). */
static bool is_hc_label(const char *t)
{
    return icontains(t, "HC") || icontains(t, "CREUS");
}

/** Charge routee (allumee pour le surplus, ni forcee ni manuelle). */
static bool routed(int i, int64_t now)
{
    return s_rt[i].on && !s_rt[i].forced && s_rt[i].manual_until <= now;
}

static void tick_locked(int64_t now, double dt)
{
    time_t tt = time(NULL);
    struct tm tm;
    localtime_r(&tt, &tm);
    int mins = tm.tm_hour * 60 + tm.tm_min;

    s_cmds_tick = 0;
    if (s_day_pending && tm.tm_year > 120) apply_day_locked();

    // Changement de jour de comptage
    char cur[12];
    day_key(s_cfg.day_end, cur, sizeof(cur));
    if (!s_day_pending && tm.tm_year > 120 && strcmp(cur, s_day)) {
        ESP_LOGI(TAG, "Nouveau jour %s : %.0f Wh routes la veille", cur, s_wh);
        strlcpy(s_day, cur, sizeof(s_day));
        s_wh = s_eur = 0;
        for (int i = 0; i < s_cfg.n; i++) { s_rt[i].run_s = s_rt[i].forced_s = 0; s_rt[i].wh = 0; }
        save_day_locked();
    }

    energy_live_t live;
    bool has_live = energy_service_get_live(&live);
    bool has_grid = energy_service_get_grid(&s_grid) && s_grid.valid && s_grid.connected;
    s_hc = has_live && live.tariff_known && is_hc_label(live.tariff);
    bool sim = s_sim_until > now;
    if (sim) {
        // Compteur simule : puissance imposee + charges allumees (mesurees, sinon puissance retenue)
        int on_w = 0;
        for (int i = 0; i < s_cfg.n; i++) {
            const load_rt_t *r = &s_rt[i];
            if (r->present && r->is_on)
                on_w += r->measured > 20 ? r->measured : load_power(i);
        }
        memset(&s_grid, 0, sizeof(s_grid));
        s_grid.valid = s_grid.connected = s_grid.exact = true;
        s_grid.mode = 5;
        s_grid.net_va = s_sim_net + on_w;
        s_grid.import_va = s_grid.net_va > 0 ? s_grid.net_va : 0;
        s_grid.inject_va = s_grid.net_va < 0 ? -s_grid.net_va : 0;
        has_grid = true;
        s_hc = s_sim_hc;
    }
    if (has_grid) s_last_data_us = now;

    // Borne go-e en surplus : puissance reseau signee envoyee a chaque pas
    // (5 s, comme la borne le demande), elle regle elle-meme son courant. Sans
    // mesure, plus d'envoi : la borne arrete d'elle-meme la charge sur surplus.
    if (s_cfg.charger_on && has_grid) {
        uint64_t ce = ieee_of(s_cfg.charger);
        ipdev_info_t ci;
        if (ip_devices_find(ce, &ci) && ci.online && goe_capable(ce)) {
            s_chg_push_ok = ip_devices_send_action(ce, CMD_GOE_GRID, 0, s_grid.net_va) == ESP_OK;
            if (s_chg_push_ok) s_chg_push_us = now;
        } else {
            s_chg_push_ok = false;
        }
    }
    s_night = mins >= 18 * 60 || mins < s_cfg.day_end;
    s_deles = delestage_router_paused();

    // 1. Etat des charges, compteurs, actions manuelles
    s_routed = 0;
    s_routed_on = 0;
    for (int i = 0; i < s_cfg.n; i++) {
        load_rt_t *r = &s_rt[i];
        uint64_t ieee = ieee_of(s_cfg.load[i].ieee);
        bool ip;
        r->present = switchable(ieee, &ip);
        if (!r->present) { r->st = ST_MISSING; r->counted = 0; continue; }
        r->metering = has_metering(ieee);
        r->measured = r->metering ? measured_w(ieee) : -1;
        int64_t at_us = 0;
        r->known = read_state(ieee, &r->actual, &at_us);
        if (r->known && !r->seen) {            // premiere lecture : etat repris, pas une action manuelle
            r->seen = true;
            r->on = r->actual;
            r->changed_us = now;
        }
        // Etat remonte apres la derniere commande (5 s de grace : un rapport
        // deja en route) : il fait foi. Sinon la commande : un appareil qui ne
        // confirme pas (ou pas encore) n'est pas pris pour une action manuelle.
        bool fresh = r->known && at_us > r->changed_us + 5000000;
        bool is_on = fresh ? r->actual : r->on;
        r->is_on = is_on;
        // Commande en attente de confirmation : l'etat remonte apres elle doit
        // la suivre. Sinon (rien, ou un etat contraire) : nouvel envoi avec
        // lecture de l'etat, puis la charge est laissee 10 min, "sans confirmation".
        if (r->confirm_until) {
            // Etat connu deja egal a la commande (remonte apres, ou appareil
            // deja dans cet etat, qui ne remonte alors rien) : confirme
            if (r->known && r->actual == r->on) {
                r->confirm_until = 0;
                r->unconfirmed = false;
            } else if ((fresh && r->actual != r->on) || now > r->confirm_until) {
                if (r->confirm_tries == 0) {
                    r->confirm_tries = 1;
                    r->confirm_until = now + CONFIRM_US;
                    send_onoff(ieee, r->on);
                    request_state(ieee);
                    ESP_LOGW(TAG, "%s : %s non confirme, nouvel envoi", s_cfg.load[i].ieee, r->on ? "allumage" : "coupure");
                } else {
                    r->confirm_until = 0;
                    r->unconfirmed = true;
                    r->blocked_until = now + BLOCK_US;
                    // Allumage non confirme : coupure renvoyee et charge tenue pour
                    // eteinte (jamais une charge allumee a l'insu du routeur)
                    if (r->on) send_onoff(ieee, false);
                    r->on = false;
                    r->forced = false;
                    is_on = r->is_on = false;
                    ESP_LOGW(TAG, "%s : sans confirmation, coupee et laissee 10 min", s_cfg.load[i].ieee);
                }
            }
        }
        // Etat remonte different de la derniere commande : action manuelle
        if (fresh && r->actual != r->on && !r->confirm_until) {
            if (s_cfg.manual_pause > 0) {
                r->manual_until = now + (int64_t)s_cfg.manual_pause * 60 * 1000000;
                ESP_LOGI(TAG, "%s %s a la main : pause %d min", s_cfg.load[i].ieee,
                         r->actual ? "allumee" : "coupee", s_cfg.manual_pause);
            }
            r->on = r->actual;
            r->forced = false;
            r->changed_us = now;
            r->is_on = is_on = r->actual;
        }
        // Puissance apprise pendant la marche
        if (is_on && r->measured > 30)
            r->learned = r->learned > 0 ? (r->learned * 3 + r->measured) / 4 : r->measured;
        // Satisfaite : allumee, mesuree, sans consommer depuis 3 min
        if (is_on && r->metering && r->measured >= 0 && r->measured < 20) {
            if (!r->idle_since) r->idle_since = now;
        } else {
            r->idle_since = 0;
        }
        r->counted = !is_on ? 0 : (r->metering && r->measured >= 0 && !sim ? r->measured : load_power(i));
        // Compteurs : temps de marche (routeur ou complement), energie routee
        if (is_on && r->manual_until <= now) {
            r->run_s += (int32_t)lround(dt);
            if (r->forced) r->forced_s += (int32_t)lround(dt);
            else {
                double wh = r->counted * dt / 3600.0;
                r->wh += wh;
                s_wh += wh;
                if (has_live && live.tariff_price > 0) s_eur += wh / 1000.0 * live.tariff_price;
            }
        }
        if (routed(i, now) && is_on) { s_routed += r->counted; s_routed_on++; }
    }

    // Puissance d'une charge sans mesure : variation du reseau due a la
    // derniere commande, une fois l'attente passee. Seulement sur des mesures
    // fiables : injection lue, ou soutirage (puissance remontee toutes les 1 a 20 s).
    if (s_learn_i >= 0 && now - s_learn_at >= SETTLE_US) {
        int i = s_learn_i;
        s_learn_i = -1;
        load_rt_t *r = i < s_cfg.n ? &s_rt[i] : NULL;
        if (r && has_grid && r->present && !r->metering && r->is_on == s_learn_on && !r->unconfirmed) {
            int32_t net = s_grid.net_va;
            bool trust = s_grid.exact || (s_learn_on ? net > 0 : (s_learn_ref > 0 && net > 0));
            int32_t d = s_learn_on ? net - s_learn_ref : s_learn_ref - net;
            if (trust && d >= 50 && d <= 20000) {
                r->learned = r->learned > 0 ? (r->learned + d) / 2 : d;
                ESP_LOGI(TAG, "%s : puissance estimee par le Linky %d W", s_cfg.load[i].ieee, (int)r->learned);
            }
        }
    }

    // 2. Delestage : tout est coupe
    if (s_deles) {
        for (int i = 0; i < s_cfg.n; i++) {
            if (!s_rt[i].present) continue;
            if (s_rt[i].on && s_rt[i].manual_until <= now) command_locked(i, false, false, "delestage");
            s_rt[i].st = ST_DELESTAGE;
        }
        strlcpy(s_reason, "Délestage en cours : routeur arrêté", sizeof(s_reason));
        s_cand = -1;
        return;
    }

    // 3. Complement en heures creuses (nuit, objectif non atteint)
    for (int i = 0; i < s_cfg.n; i++) {
        load_rt_t *r = &s_rt[i];
        const load_cfg_t *L = &s_cfg.load[i];
        if (!r->present || r->manual_until > now) continue;
        bool need = L->goal > 0 && L->hc && r->run_s < L->goal * 60;
        bool want = need && s_hc && s_night;
        if (want && !r->on) command_locked(i, true, true, "complement heures creuses");
        else if (want && r->on) r->forced = true;          // deja allumee : comptee en complement
        else if (!want && r->forced) {
            // Fin du complement : coupee, sauf si le surplus la garderait (jour)
            command_locked(i, false, false, "fin du complement");
        }
    }

    // Linky muet : charges routees coupees au bout de 2 min
    if (!has_grid) {
        if (now - s_last_data_us > NODATA_US) {
            for (int i = 0; i < s_cfg.n; i++) if (routed(i, now)) command_locked(i, false, false, "Linky muet");
        }
        strlcpy(s_reason, "Pas de mesure du Linky : routeur en attente", sizeof(s_reason));
        s_cand = -1;
        goto states;
    }

    s_free = -s_grid.net_va;            // > 0 : injection disponible

    if (now < s_settle_until) {
        s_cut_since = 0;                    // le soutirage se compte apres l'attente
        strlcpy(s_reason, "Attente de l'effet de la dernière commande", sizeof(s_reason));
        goto states;
    }

    // 5. Soutirage au-dela de la marge : la charge routee la moins prioritaire est coupee
    if (s_grid.net_va > s_cfg.margin && s_routed_on > 0) {
        if (!s_cut_since) s_cut_since = now;
        s_cand = -1;
        if (now - s_cut_since >= (int64_t)s_cfg.off_delay * 1000000) {
            for (int i = s_cfg.n - 1; i >= 0; i--) {
                if (!routed(i, now)) continue;
                if (now - s_rt[i].changed_us < (int64_t)s_cfg.load[i].min_on * 60 * 1000000) continue;
                command_locked(i, false, false, "soutirage");
                s_cut_since = 0;
                break;
            }
            strlcpy(s_reason, "Soutirage : charge coupée (ou durée minimale allumée en cours)", sizeof(s_reason));
        } else {
            snprintf(s_reason, sizeof(s_reason), "Soutirage de %d W : coupure dans %d s", (int)s_grid.net_va,
                     (int)(s_cfg.off_delay - (now - s_cut_since) / 1000000));
        }
        goto states;
    }
    s_cut_since = 0;

    // 4. Surplus : la charge la plus prioritaire qui tient dans le surplus,
    //    au besoin en coupant des charges routees moins prioritaires. Une
    //    grosse charge qui ne tient pas ne bloque pas une plus petite.
    {
        int cand = -1, need = 0, first = -1;
        for (int i = 0; i < s_cfg.n; i++) {
            const load_rt_t *r = &s_rt[i];
            if (r->on || !r->present || r->manual_until > now || r->blocked_until > now) continue;
            if (!in_window(&s_cfg.load[i], mins)) continue;
            if (s_cfg.load[i].min_off > 0 && r->changed_us &&
                now - r->changed_us < (int64_t)s_cfg.load[i].min_off * 60 * 1000000) continue;
            if (first < 0) first = i;
            int n = load_power(i) + s_cfg.margin;
            int avail = s_free;
            for (int j = i + 1; j < s_cfg.n; j++) {
                if (routed(j, now) && now - s_rt[j].changed_us >= (int64_t)s_cfg.load[j].min_on * 60 * 1000000)
                    avail += s_rt[j].counted;
            }
            if (avail >= n) { cand = i; need = n; break; }
        }
        if (first < 0) { s_cand = -1; strlcpy(s_reason, s_routed_on ? "Charges allumées selon le surplus" : "Aucune charge à allumer", sizeof(s_reason)); goto states; }
        if (cand < 0) {
            s_cand = -1;
            snprintf(s_reason, sizeof(s_reason), "Surplus %d W : %s demande %d W", s_free > 0 ? s_free : 0,
                     s_cfg.load[first].name[0] ? s_cfg.load[first].name : "la charge suivante",
                     load_power(first) + s_cfg.margin);
            goto states;
        }
        if (s_cand != cand) { s_cand = cand; s_cand_since = now; }
        // Injection estimee : le courant ne remonte qu'une fois par minute,
        // le surplus doit tenir au moins 60 s (deux releves)
        int on_delay = (!s_grid.exact && s_cfg.on_delay < ESTIMATED_ON_S) ? ESTIMATED_ON_S : s_cfg.on_delay;
        int64_t left = (int64_t)on_delay * 1000000 - (now - s_cand_since);
        if (left > 0) {
            snprintf(s_reason, sizeof(s_reason), "Surplus stable depuis %d s sur %d", (int)((now - s_cand_since) / 1000000), on_delay);
            goto states;
        }
        // Les moins prioritaires d'abord coupees si le surplus seul ne suffit pas
        int freew = s_free;
        for (int j = s_cfg.n - 1; j > cand && freew < need; j--) {
            if (!routed(j, now) || now - s_rt[j].changed_us < (int64_t)s_cfg.load[j].min_on * 60 * 1000000) continue;
            freew += s_rt[j].counted;
            command_locked(j, false, false, "place a une charge prioritaire");
        }
        command_locked(cand, true, false, "surplus");
        s_cand = -1;
        strlcpy(s_reason, "Charge allumée sur le surplus", sizeof(s_reason));
    }

states:
    for (int i = 0; i < s_cfg.n; i++) {
        load_rt_t *r = &s_rt[i];
        if (!r->present) { r->st = ST_MISSING; continue; }
        bool is_on = r->is_on;
        if (r->manual_until > now) r->st = ST_MANUAL;
        else if (is_on && r->forced) r->st = ST_FORCED;
        else if (is_on && r->idle_since && now - r->idle_since > SATISFIED_US) r->st = ST_SATISFIED;
        else if (is_on) r->st = ST_ON;
        else if (i == s_cand) r->st = ST_WAIT;
        else if (!in_window(&s_cfg.load[i], mins)) r->st = ST_WINDOW;
        else if (s_cfg.load[i].min_off > 0 && r->changed_us &&
                 now - r->changed_us < (int64_t)s_cfg.load[i].min_off * 60 * 1000000) r->st = ST_MINOFF;
        else r->st = ST_OFF;
    }
    // Une seule commande ce tick, sur une charge sans mesure : sa puissance
    // sera lue sur le Linky a la fin de l'attente
    if (s_cmds_tick == 1 && has_grid && s_cmd_i >= 0 && s_cmd_i < s_cfg.n && !s_rt[s_cmd_i].metering) {
        s_learn_i = s_cmd_i;
        s_learn_on = s_cmd_on;
        s_learn_ref = s_grid.net_va;
        s_learn_at = now;
    } else if (s_cmds_tick > 1) {
        s_learn_i = -1;
    }
}

static void router_task(void *arg)
{
    int64_t last = now_us();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        int64_t now = now_us();
        double dt = (now - last) / 1e6;
        if (dt > 30) dt = 30;
        last = now;
        lock();
        if (s_cfg.enabled) {
            tick_locked(now, dt);
            if (now - s_last_save > SAVE_EVERY_US) save_day_locked();
        }
        const bool stop = !s_cfg.enabled;
        if (stop) s_task = NULL;                    // sous verrou : task_start_locked() peut en creer une autre
        unlock();
        if (stop) break;
    }
    ESP_LOGI(TAG, "Routeur arrete : tache terminee");
    vTaskDelete(NULL);
}

/** Tache creee seulement quand le routeur est actif (4,4 Ko de RAM interne : elle ecrit en flash). */
static bool task_start_locked(void)
{
    if (s_task) return true;
    if (xTaskCreate(router_task, "router", 4096, NULL, 3, &s_task) == pdPASS) return true;
    s_task = NULL;
    ESP_LOGE(TAG, "Tache impossible a creer (RAM interne)");
    return false;
}

// ----------------------------------------------------------------------------
// API
// ----------------------------------------------------------------------------

void solar_router_simulate(int net_w, bool hc, int seconds)
{
    if (!s_mx) return;
    lock();
    s_sim_net = net_w;
    s_sim_hc = hc;
    s_sim_until = seconds > 0 ? now_us() + (int64_t)(seconds > 3600 ? 3600 : seconds) * 1000000 : 0;
    ESP_LOGW(TAG, "Simulation : %s", seconds > 0 ? "active" : "terminee");
    unlock();
}

esp_err_t solar_router_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    cJSON *j = read_json(CFG_PATH);
    lock();
    if (j) parse_cfg(j, &s_cfg, NULL, 0);
    else parse_cfg(NULL, &s_cfg, NULL, 0);
    load_day_locked();
    s_last_save = now_us();
    const bool ok = !s_cfg.enabled || task_start_locked();
    unlock();
    cJSON_Delete(j);
    if (!ok) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "Routeur solaire %s, %d charge(s)", s_cfg.enabled ? "actif" : "inactif", s_cfg.n);
    return ESP_OK;
}

bool solar_router_enabled(void)
{
    return s_cfg.enabled;
}

static void all_off_locked(const char *why)
{
    int64_t now = now_us();
    for (int i = 0; i < s_cfg.n; i++) {
        if (s_rt[i].on && s_rt[i].manual_until <= now) command_locked(i, false, false, why);
        s_rt[i].st = ST_OFF;
    }
}

esp_err_t solar_router_set_enabled(bool on)
{
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    lock();
    if (on && !task_start_locked()) { unlock(); return ESP_ERR_NO_MEM; }
    if (s_cfg.enabled && !on) all_off_locked("routeur arrete");
    if (s_cfg.charger_on && s_cfg.enabled != on) charger_mode(s_cfg.charger, on);
    s_cfg.enabled = on;
    cJSON *j = cfg_to_json(&s_cfg);
    bool ok = write_json(CFG_PATH, j);
    unlock();
    cJSON_Delete(j);
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t solar_router_save(const cJSON *in, char *msg, size_t len)
{
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    rcfg_t *c = (rcfg_t *)calloc(1, sizeof(rcfg_t));
    load_rt_t *rt = (load_rt_t *)calloc(ROUTER_MAX_LOADS, sizeof(load_rt_t));
    if (!c || !rt) { free(c); free(rt); strlcpy(msg, "Mémoire insuffisante", len); return ESP_ERR_NO_MEM; }
    if (!parse_cfg(in, c, msg, len)) { free(c); free(rt); return ESP_ERR_INVALID_ARG; }
    if (c->charger[0] && !goe_capable(ieee_of(c->charger))) {
        snprintf(msg, len, "%s : borne go-e introuvable (module Appareils IP, modèle go-e)", c->charger);
        free(c);
        free(rt);
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < c->n; i++) {
        bool ip;
        if (c->charger[0] && !strcmp(c->charger, c->load[i].ieee)) {
            strlcpy(msg, "La borne en surplus ne peut pas être aussi une charge marche / arrêt", len);
            free(c);
            free(rt);
            return ESP_ERR_INVALID_ARG;
        }
        if (!switchable(ieee_of(c->load[i].ieee), &ip)) {
            snprintf(msg, len, "%s : appareil inconnu ou sans marche / arrêt", c->load[i].ieee);
            free(c);
            free(rt);
            return ESP_ERR_INVALID_ARG;
        }
    }
    lock();
    if (c->enabled && !task_start_locked()) {
        unlock();
        free(c);
        free(rt);
        strlcpy(msg, "Mémoire insuffisante pour démarrer le routeur", len);
        return ESP_ERR_NO_MEM;
    }
    // Etat et compteurs repris par appareil ; une charge retiree et allumee est coupee
    int64_t now = now_us();
    for (int k = 0; k < s_cfg.n; k++) {
        int found = -1;
        for (int i = 0; i < c->n; i++) if (!strcmp(c->load[i].ieee, s_cfg.load[k].ieee)) found = i;
        if (found >= 0) rt[found] = s_rt[k];
        else if (s_rt[k].on && s_rt[k].manual_until <= now) command_locked(k, false, false, "retiree du routeur");
    }
    if (s_cfg.enabled && !c->enabled) all_off_locked("routeur arrete");
    // Borne : mode surplus quitte ou pris (changement de borne, d'option ou de marche du routeur)
    bool was = s_cfg.enabled && s_cfg.charger_on, will = c->enabled && c->charger_on;
    bool same_chg = !strcmp(s_cfg.charger, c->charger);
    if (was && (!will || !same_chg)) charger_mode(s_cfg.charger, false);
    if (will && (!was || !same_chg)) charger_mode(c->charger, true);
    bool day_end_changed = c->day_end != s_cfg.day_end;
    s_cfg = *c;
    memcpy(s_rt, rt, sizeof(s_rt));
    if (day_end_changed && !s_day_pending) day_key(s_cfg.day_end, s_day, sizeof(s_day));
    s_learn_i = -1;
    s_cand = -1;
    cJSON *j = cfg_to_json(&s_cfg);
    bool ok = write_json(CFG_PATH, j);
    save_day_locked();
    unlock();
    cJSON_Delete(j);
    free(c);
    free(rt);
    strlcpy(msg, ok ? "Réglages enregistrés" : "Écriture en flash impossible", len);
    return ok ? ESP_OK : ESP_FAIL;
}

char *solar_router_json(void)
{
    if (!s_mx) return NULL;
    int64_t now = now_us();
    lock();
    cJSON *root = cfg_to_json(&s_cfg);
    cJSON *lv = cJSON_AddObjectToObject(root, "live");
    cJSON_AddBoolToObject(lv, "ok", s_grid.valid && s_grid.connected);
    cJSON_AddNumberToObject(lv, "mode", s_grid.mode);
    cJSON_AddBoolToObject(lv, "exact", s_grid.exact);
    cJSON_AddNumberToObject(lv, "net", s_grid.net_va);
    cJSON_AddNumberToObject(lv, "import", s_grid.import_va);
    cJSON_AddNumberToObject(lv, "inject", s_grid.inject_va);
    cJSON_AddNumberToObject(lv, "surplus", (s_free > 0 ? s_free : 0) + s_routed);
    cJSON_AddNumberToObject(lv, "routed", s_routed);
    cJSON_AddNumberToObject(lv, "routedOn", s_routed_on);
    cJSON_AddBoolToObject(lv, "hc", s_hc);
    cJSON_AddBoolToObject(lv, "night", s_night);
    cJSON_AddBoolToObject(lv, "delestage", s_deles);
    cJSON_AddStringToObject(lv, "reason", s_cfg.enabled ? s_reason : "Routeur arrêté");
    cJSON_AddNumberToObject(lv, "todayWh", round(s_wh));
    cJSON_AddNumberToObject(lv, "todayEur", round(s_eur * 100) / 100);
    cJSON_AddStringToObject(lv, "day", s_day);
    if (s_sim_until > now) cJSON_AddNumberToObject(lv, "simulation", (s_sim_until - now) / 1000000);

    cJSON *arr = cJSON_GetObjectItem(root, "loads");
    for (int i = 0; i < s_cfg.n && arr; i++) {
        cJSON *o = cJSON_GetArrayItem(arr, i);
        const load_rt_t *r = &s_rt[i];
        uint64_t ieee = ieee_of(s_cfg.load[i].ieee);
        char label[48];
        device_label(ieee, label, sizeof(label));
        cJSON_AddStringToObject(o, "device", label);
        cJSON_AddStringToObject(o, "kind", ip_devices_is_ip(ieee) ? "ip" : "zigbee");
        cJSON_AddStringToObject(o, "st", s_cfg.enabled ? ST_KEY[r->st] : "off");
        cJSON_AddNumberToObject(o, "since", r->changed_us ? (now - r->changed_us) / 1000000 : -1);
        cJSON_AddNumberToObject(o, "manualLeft", r->manual_until > now ? (r->manual_until - now) / 1000000 : 0);
        cJSON_AddBoolToObject(o, "metering", r->metering);
        if (r->unconfirmed) cJSON_AddBoolToObject(o, "unconfirmed", true);
        if (r->blocked_until > now) cJSON_AddNumberToObject(o, "blockedLeft", (r->blocked_until - now) / 1000000);
        cJSON_AddBoolToObject(o, "cmd", r->on);              // derniere commande du routeur
        cJSON_AddBoolToObject(o, "isOn", r->is_on);          // etat retenu
        if (r->known) cJSON_AddBoolToObject(o, "reported", r->actual);   // etat remonte par l'appareil
        cJSON_AddNumberToObject(o, "measured", r->measured);
        cJSON_AddNumberToObject(o, "learned", r->learned);
        cJSON_AddNumberToObject(o, "used", load_power(i));
        cJSON_AddNumberToObject(o, "run", r->run_s);
        cJSON_AddNumberToObject(o, "forced", r->forced_s);
        cJSON_AddNumberToObject(o, "wh", round(r->wh));
    }
    unlock();

    // Appareils marche / arret possibles (Zigbee et IP)
    // Borne en surplus : etat lu sur ses mesures (modele go-e)
    {
        cJSON *chg = cJSON_GetObjectItem(root, "charger");
        uint64_t ce = ieee_of(s_cfg.charger);
        if (chg && ce) {
            ipdev_info_t ci;
            char label[48];
            device_label(ce, label, sizeof(label));
            cJSON_AddStringToObject(chg, "device", label);
            bool found = ip_devices_find(ce, &ci);
            cJSON_AddBoolToObject(chg, "present", found && goe_capable(ce));
            cJSON_AddBoolToObject(chg, "online", found && ci.online);
            cJSON_AddNumberToObject(chg, "pushAgo", s_chg_push_us ? (now_us() - s_chg_push_us) / 1000000 : -1);
            cJSON_AddBoolToObject(chg, "pushOk", s_chg_push_ok);
            double v;
            if (attr_num(ce, 0xFF10, 0, &v)) cJSON_AddNumberToObject(chg, "car", v);        // 1 libre 2 charge 3 attente 4 fini
            if (attr_num(ce, 0x0B04, 0x050B, &v)) cJSON_AddNumberToObject(chg, "power", lround(v));
            if (attr_num(ce, 0xFF10, 2, &v)) cJSON_AddNumberToObject(chg, "amp", lround(v));
            if (attr_num(ce, 0xFF10, 6, &v)) cJSON_AddBoolToObject(chg, "fup", v != 0);
            if (attr_num(ce, 0xFF10, 8, &v)) cJSON_AddNumberToObject(chg, "pgrid", lround(v));
        }
    }
    cJSON *chs = cJSON_AddArrayToObject(root, "chargers");
    for (int i = 0; i < ip_devices_count(); i++) {
        ipdev_info_t ipi;
        if (!ip_devices_get(i, &ipi) || !goe_capable(ipi.ieee)) continue;
        cJSON *o = cJSON_CreateObject();
        char id[20], label[48];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)ipi.ieee);
        device_label(ipi.ieee, label, sizeof(label));
        cJSON_AddStringToObject(o, "ieee", id);
        cJSON_AddStringToObject(o, "name", label);
        cJSON_AddItemToArray(chs, o);
    }
    cJSON *cand = cJSON_AddArrayToObject(root, "candidates");
    for (int i = 0; i < zigate_devices_count(); i++) {
        const zigate_device_t *d = zigate_devices_get(i);
        bool ip;
        if (!d || !switchable(d->ieee_addr, &ip)) continue;
        cJSON *o = cJSON_CreateObject();
        char id[20], label[48];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)d->ieee_addr);
        device_label(d->ieee_addr, label, sizeof(label));
        cJSON_AddStringToObject(o, "ieee", id);
        cJSON_AddStringToObject(o, "name", label);
        cJSON_AddStringToObject(o, "kind", "zigbee");
        cJSON_AddBoolToObject(o, "metering", has_metering(d->ieee_addr));
        cJSON_AddItemToArray(cand, o);
    }
    for (int i = 0; i < ip_devices_count(); i++) {
        ipdev_info_t ipi;
        bool ip;
        if (!ip_devices_get(i, &ipi) || !switchable(ipi.ieee, &ip)) continue;
        if (s_cfg.charger_on && ipi.ieee == ieee_of(s_cfg.charger)) continue;   // borne en surplus
        cJSON *o = cJSON_CreateObject();
        char id[20], label[48];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)ipi.ieee);
        device_label(ipi.ieee, label, sizeof(label));
        cJSON_AddStringToObject(o, "ieee", id);
        cJSON_AddStringToObject(o, "name", label);
        cJSON_AddStringToObject(o, "kind", "ip");
        cJSON_AddBoolToObject(o, "metering", has_metering(ipi.ieee));
        cJSON_AddItemToArray(cand, o);
    }
    char *t = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return t;
}
