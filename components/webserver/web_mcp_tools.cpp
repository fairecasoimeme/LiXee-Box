// ============================================================================
// Outils du serveur MCP (web_mcp.cpp) - lot 1 : lecture ; lot 2 : commandes
// (control_device, run_scene, set_heating), memes chemins que la page
// Appareils, les groupes d'actions et la page Thermostat ; lot 4 : droit
// avance (zigbee_read_attribute / zigbee_write_attribute comme la console de
// la fiche appareil, save_rule / delete_rule / enable_rule comme l'editeur
// de regles)
//
// Chaque outil renvoie un texte JSON compact, pense pour un modele : noms
// lisibles, valeurs deja formatees par les templates (unite comprise), pas de
// codes internes inutiles. La plupart reprennent les constructeurs JSON des
// pages (energy_*_json, rules_list_json...), appeles comme par leurs routes
// depuis la tache HTTP.
// ============================================================================

#include "web_mcp.h"

#include "zigate_devices.h"
#include "zigate_driver.h"
#include "zigate_actions.h"
#include "device_data.h"
#include "config_manager.h"
#include "lora.h"
#include "ip_devices.h"
#include "energy_service.h"
#include "energy_advice.h"
#include "onoff_history.h"
#include "rules.h"
#include "action_groups.h"
#include "variables.h"
#include "thermostat.h"
#include "thermo_action.h"
#include "delestage.h"
#include "solar_router.h"
#include "ocpp.h"
#include "notifications.h"
#include "board.h"
#include "tunnel.h"
#include "packages.h"
#include "web_modules.h"

#include "esp_log.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "cJSON.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *TAG = "MCP";

// ----------------------------------------------------------------------------
// Aides
// ----------------------------------------------------------------------------

static char *finish(cJSON *doc)
{
    char *s = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    return s;
}

/** JSON d'un constructeur existant : NULL -> message d'erreur. */
static char *owned(char *js, char *err, size_t err_len, const char *what)
{
    if (!js) snprintf(err, err_len, "%s indisponible (mémoire insuffisante ?)", what);
    return js;
}

static void fmt_epoch(uint32_t t, char *out, size_t len)
{
    if (!t) { strlcpy(out, "", len); return; }
    time_t tt = (time_t)t;
    struct tm tm;
    localtime_r(&tt, &tm);
    strftime(out, len, "%Y-%m-%d %H:%M", &tm);
}

static bool time_synced(void) { return time(NULL) > 1600000000; }

static uint32_t ymd_of(time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    return (uint32_t)((tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday);
}

static uint32_t ymd_days_ago(int days)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_mday -= days;
    tm.tm_hour = 12;                    // midi : pas d'effet du changement d'heure
    tm.tm_isdst = -1;
    return ymd_of(mktime(&tm));
}

/** "AAAA-MM-JJ" ou "AAAAMMJJ" -> aaaammjj, 0 si invalide. */
static uint32_t parse_date(const char *s)
{
    if (!s) return 0;
    int y, m, d;
    char tail;
    if (sscanf(s, "%4d-%2d-%2d%c", &y, &m, &d, &tail) == 3 ||
        (strlen(s) == 8 && sscanf(s, "%4d%2d%2d%c", &y, &m, &d, &tail) == 3)) {
        if (y >= 2000 && y <= 2100 && m >= 1 && m <= 12 && d >= 1 && d <= 31)
            return (uint32_t)(y * 10000 + m * 100 + d);
    }
    return 0;
}

static const char *arg_str(const cJSON *args, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(args, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static const char *const GRANS[] = { "hour", "day", "week", "month", "year" };

/** granularity, from, to d'un outil d'historique (valeurs par defaut selon la granularite). */
static bool history_args(const cJSON *args, char *gran, size_t glen, uint32_t *from, uint32_t *to,
                         char *err, size_t err_len)
{
    const char *g = arg_str(args, "granularity");
    if (!g) g = "day";
    bool ok = false;
    for (size_t i = 0; i < sizeof(GRANS) / sizeof(GRANS[0]); i++) if (!strcmp(g, GRANS[i])) ok = true;
    if (!ok) { snprintf(err, err_len, "granularity : hour, day, week, month ou year"); return false; }
    strlcpy(gran, g, glen);
    if (!time_synced()) { snprintf(err, err_len, "Heure de la box pas encore synchronisée"); return false; }

    const char *fs = arg_str(args, "from"), *ts = arg_str(args, "to");
    *to = ts ? parse_date(ts) : ymd_days_ago(0);
    if (!*to) { snprintf(err, err_len, "Date 'to' invalide (format AAAA-MM-JJ)"); return false; }
    if (fs) {
        *from = parse_date(fs);
        if (!*from) { snprintf(err, err_len, "Date 'from' invalide (format AAAA-MM-JJ)"); return false; }
    } else {
        int back = !strcmp(g, "hour") ? 1 : !strcmp(g, "day") ? 29 : !strcmp(g, "week") ? 7 * 11
                 : !strcmp(g, "month") ? 364 : 4 * 365;
        *from = ymd_days_ago(back);
        if (*from > *to) *from = *to;
    }
    if (*from > *to) { snprintf(err, err_len, "'from' doit précéder 'to'"); return false; }
    return true;
}

// ----------------------------------------------------------------------------
// Appareils
// ----------------------------------------------------------------------------

typedef struct {
    uint64_t               ieee;
    const zigate_device_t *zb;        // NULL : appareil IP ou LoRa
    const device_data_t   *dd;
} dev_ref_t;

/** Appareil hors ZiGate liste par la page Appareils (IP, LoRa, ou fiche a template). */
static const device_data_t *other_device(int index)
{
    const device_data_t *dd = device_data_get_by_index(index);
    if (!dd || !dd->ieee_addr) return NULL;
    if (zigate_devices_find_by_ieee(dd->ieee_addr)) return NULL;
    if (lora_is_lora_device(dd->ieee_addr)) return dd;
    if (!dd->tmpl || !dd->tmpl->loaded) return NULL;
    return dd;
}

static int collect_devices(dev_ref_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < zigate_devices_count() && n < max; i++) {
        const zigate_device_t *d = zigate_devices_get(i);
        if (!d) continue;
        out[n].ieee = d->ieee_addr;
        out[n].zb = d;
        out[n].dd = device_data_find(d->ieee_addr);
        n++;
    }
    for (int i = 0; i < DEVDATA_MAX_DEVICES && n < max; i++) {
        const device_data_t *dd = other_device(i);
        if (!dd) continue;
        out[n].ieee = dd->ieee_addr;
        out[n].zb = NULL;
        out[n].dd = dd;
        n++;
    }
    return n;
}

static const char *dev_alias(const dev_ref_t *r)
{
    if (r->zb && r->zb->alias[0]) return r->zb->alias;
    if (r->dd && r->dd->info.alias[0]) return r->dd->info.alias;
    return "";
}

static void dev_model(const dev_ref_t *r, char *out, size_t len)
{
    out[0] = '\0';
    if (r->zb) { strlcpy(out, r->zb->model, len); return; }
    ipdev_info_t ipi;
    if (ip_devices_find(r->ieee, &ipi)) { strlcpy(out, ipi.model, len); return; }
    lora_emitter_info_t le = {};
    int slot = lora_find_slot_by_ieee(r->ieee);
    if (slot >= 0 && lora_get_emitter(slot, &le)) strlcpy(out, le.model, len);
}

/** Filtre de mode TIC (ZLinky), -1 = pas de filtre. */
static int dev_mode(const dev_ref_t *r)
{
    const devdata_template_t *t = device_data_get_template(r->ieee);
    bool has_mode = false;
    for (int i = 0; t && i < t->state_count && !has_mode; i++) has_mode = t->states[i].mode[0] != '\0';
    if (!has_mode) return -1;
    int m = device_data_linky_mode(r->ieee);
    return m >= 0 ? m : cfg_get_general()->linky_mode;
}

static const char *radio_text(uint8_t code)
{
    if (!code) return NULL;
    if (code == 0xE9) return "pas d'accusé de réception (appareil éteint, hors de portée ou en veille)";
    if (code == 0xD4) return "injoignable (route radio cassée)";
    return "échec de transmission radio";
}

static void add_states(cJSON *o, const dev_ref_t *r)
{
    const devdata_template_t *t = device_data_get_template(r->ieee);
    cJSON *st = cJSON_AddObjectToObject(o, "states");
    if (!t || !t->loaded) return;
    int mode = dev_mode(r);
    for (int s = 0; s < t->state_count; s++) {
        const devdata_template_state_t *s8 = &t->states[s];
        if (!s8->visible || !device_data_state_in_mode(s8, mode)) continue;
        if (!device_data_get_attr(r->ieee, s8->cluster, s8->attribute)) continue;   // jamais recu
        char v[96], txt[128], key[48];
        device_data_format_state(r->ieee, s8, v, sizeof(v));
        if (!v[0]) continue;
        if (s8->cluster == 0x0006 && (s8->attribute & 0x0FFF) == 0x0000) {
            char *end = NULL;
            long b = strtol(v, &end, 16);
            if (end && *end == '\0' && (b == 0 || b == 1)) strlcpy(v, b ? "allumé" : "éteint", sizeof(v));
        }
        if (s8->unit[0]) snprintf(txt, sizeof(txt), "%s %s", v, s8->unit);
        else strlcpy(txt, v, sizeof(txt));
        strlcpy(key, s8->name[0] ? s8->name : "?", sizeof(key));
        for (int k = 2; cJSON_HasObjectItem(st, key) && k < 10; k++)
            snprintf(key, sizeof(key), "%.40s #%d", s8->name, k);
        cJSON_AddStringToObject(st, key, txt);
    }
}

static cJSON *device_json(const dev_ref_t *r, bool detail)
{
    cJSON *o = cJSON_CreateObject();
    char id[20], model[40];
    snprintf(id, sizeof(id), "%016llX", (unsigned long long)r->ieee);
    dev_model(r, model, sizeof(model));
    const char *alias = dev_alias(r);
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "name", alias[0] ? alias : (model[0] ? model : id));
    cJSON_AddStringToObject(o, "model", model);

    ipdev_info_t ipi;
    bool ip = !r->zb && ip_devices_find(r->ieee, &ipi);
    if (r->zb) {
        const zigate_device_t *d = r->zb;
        cJSON_AddStringToObject(o, "kind", "zigbee");
        const char *rt = radio_text(d->radio_status);
        cJSON_AddBoolToObject(o, "reachable", rt == NULL);
        if (rt) cJSON_AddStringToObject(o, "radioIssue", rt);
        if (d->last_rx_s) {
            cJSON_AddNumberToObject(o, "lastMessageSecondsAgo", (double)(zigate_uptime_s() - d->last_rx_s));
        } else if (d->last_seen) {
            char ts[24];
            fmt_epoch(d->last_seen, ts, sizeof(ts));
            cJSON_AddStringToObject(o, "lastSeen", ts);
        }
        if (detail) {
            cJSON_AddStringToObject(o, "manufacturer", d->manufacturer);
            cJSON_AddNumberToObject(o, "lqi", d->lqi);
            // Endpoints et clusters serveur (requetes Zigbee avancees)
            cJSON *eps = cJSON_AddArrayToObject(o, "endpoints");
            for (int e = 0; e < d->ep_count && e < ZIGATE_MAX_EPS; e++) {
                cJSON *eo = cJSON_CreateObject();
                char hx[8];
                cJSON_AddNumberToObject(eo, "endpoint", d->eps[e].ep);
                snprintf(hx, sizeof(hx), "0x%04X", d->eps[e].device_id);
                cJSON_AddStringToObject(eo, "deviceId", hx);
                cJSON *cl = cJSON_AddArrayToObject(eo, "inClusters");
                for (int k = 0; k < d->in_cluster_count && k < ZIGATE_MAX_CLUSTERS; k++) {
                    if (d->in_cluster_eps[k] != d->eps[e].ep) continue;
                    snprintf(hx, sizeof(hx), "0x%04X", d->in_clusters[k]);
                    cJSON_AddItemToArray(cl, cJSON_CreateString(hx));
                }
                cJSON_AddItemToArray(eps, eo);
            }
        }
    } else if (ip) {
        cJSON_AddStringToObject(o, "kind", "ip");
        cJSON_AddBoolToObject(o, "reachable", ipi.online);
        if (ipi.age_s >= 0) cJSON_AddNumberToObject(o, "lastReadSecondsAgo", ipi.age_s);
        if (detail && ipi.last_error[0]) cJSON_AddStringToObject(o, "lastError", ipi.last_error);
    } else {
        cJSON_AddStringToObject(o, "kind", lora_is_lora_device(r->ieee) ? "lora" : "autre");
    }
    add_states(o, r);

    if (detail) {
        const devdata_template_t *t = device_data_get_template(r->ieee);
        cJSON *acts = cJSON_AddArrayToObject(o, "actions");
        for (int i = 0; t && t->loaded && i < t->action_count; i++) {
            if (t->actions[i].visible) cJSON_AddItemToArray(acts, cJSON_CreateString(t->actions[i].name));
        }
    }
    return o;
}

#define MCP_MAX_DEVICES 96

static char *tool_list_devices(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    dev_ref_t *refs = (dev_ref_t *)calloc(MCP_MAX_DEVICES, sizeof(dev_ref_t));
    if (!refs) { snprintf(err, err_len, "Mémoire insuffisante"); return NULL; }
    int n = collect_devices(refs, MCP_MAX_DEVICES);
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddNumberToObject(doc, "count", n);
    cJSON_AddBoolToObject(doc, "zigbeeCoordinatorResponding", zigate_is_detected());
    cJSON *arr = cJSON_AddArrayToObject(doc, "devices");
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, device_json(&refs[i], false));
    free(refs);
    return finish(doc);
}

static bool hex_ieee(const char *s, uint64_t *out)
{
    size_t n = s ? strlen(s) : 0;
    if (n != 16) return false;
    for (size_t i = 0; i < n; i++) if (!isxdigit((unsigned char)s[i])) return false;
    *out = strtoull(s, NULL, 16);
    return true;
}

/**
 * Appareil designe par 'device' (identifiant, nom exact, ou partie de nom
 * sans ambiguite). false : message dans err.
 */
static bool resolve_device(const cJSON *args, dev_ref_t *out, char *err, size_t err_len)
{
    const char *q = arg_str(args, "device");
    if (!q || !q[0]) { snprintf(err, err_len, "Argument 'device' manquant (identifiant ou nom)"); return false; }
    dev_ref_t *refs = (dev_ref_t *)calloc(MCP_MAX_DEVICES, sizeof(dev_ref_t));
    if (!refs) { snprintf(err, err_len, "Mémoire insuffisante"); return false; }
    int n = collect_devices(refs, MCP_MAX_DEVICES);

    uint64_t ieee = 0;
    int found = -1, partial = -1, partial_count = 0, model_hit = -1, model_count = 0;
    bool by_id = hex_ieee(q, &ieee);
    for (int i = 0; i < n && found < 0; i++) {
        if (by_id) { if (refs[i].ieee == ieee) found = i; continue; }
        char model[40];
        dev_model(&refs[i], model, sizeof(model));
        const char *alias = dev_alias(&refs[i]);
        if (!strcasecmp(alias, q)) { found = i; break; }
        if (!strcasecmp(model, q)) { model_hit = i; model_count++; }       // modele exact ("Freebox")
        if (strcasestr(alias, q) || strcasestr(model, q)) { partial = i; partial_count++; }
    }
    // Nom exact, puis modele exact (unique), puis partie de nom sans ambiguite
    if (found < 0 && model_count == 1) found = model_hit;
    if (found < 0 && partial_count == 1) found = partial;
    if (found >= 0) *out = refs[found];
    else if (partial_count > 1)
        snprintf(err, err_len, "Plusieurs appareils correspondent à '%s' : préciser le nom ou l'identifiant (list_devices)", q);
    else
        snprintf(err, err_len, "Aucun appareil '%s' (voir list_devices)", q);
    free(refs);
    return found >= 0;
}

static char *tool_get_device(const cJSON *args, char *err, size_t err_len)
{
    dev_ref_t r;
    if (!resolve_device(args, &r, err, err_len)) return NULL;
    return finish(device_json(&r, true));
}

// ----------------------------------------------------------------------------
// Commandes (lot 2)
// ----------------------------------------------------------------------------

typedef struct {
    const char *key;            // action generique
    int         cmd, cmd2;      // commandes de template acceptees (-1 : aucune)
    int         value;          // valeur de la commande, -1 : fournie par 'value'
    uint16_t    cluster;        // cluster requis pour la commande directe (sans template)
    const char *names;          // noms d'action usuels, separes par '|'
    const char *label;          // pour le compte rendu
} generic_action_t;

static const generic_action_t GENERIC[] = {
    { "on",       ZB_ACT_ONOFF, -1, 1, 0x0006, "ON|Allumer|Marche",             "allumer" },
    { "off",      ZB_ACT_ONOFF, -1, 0, 0x0006, "OFF|Eteindre|Éteindre|Arret|Arrêt", "éteindre" },
    { "toggle",   ZB_ACT_ONOFF, -1, 2, 0x0006, "TOGGLE|Basculer|Inverser",      "basculer" },
    { "open",     ZB_ACT_COVER, -1, 0, 0x0102, "Ouvrir|Monter|OPEN|UP",          "ouvrir" },
    { "close",    ZB_ACT_COVER, -1, 1, 0x0102, "Fermer|Descendre|CLOSE|DOWN",    "fermer" },
    { "stop",     ZB_ACT_COVER, -1, 2, 0x0102, "Stop|Arreter|Arrêter|STOP",      "arrêter" },
    { "position", ZB_ACT_COVER_POSITION, ZB_ACT_COVER_POSITION_INV, -1, 0x0102, "Position", "régler la position" },
    { "level",    ZB_ACT_LEVEL, -1, -1, 0x0008, "Niveau|Level|Luminosité",      "régler le niveau" },
};

static bool name_in_list(const char *name, const char *list)
{
    size_t n = strlen(name);
    for (const char *p = list; *p; ) {
        const char *e = strchr(p, '|');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && strncasecmp(p, name, n) == 0) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}

/** Action de template correspondant a l'action generique (way : endpoint voulu, 0 = tous). */
static const devdata_template_action_t *find_generic(const devdata_template_t *t, const generic_action_t *g, int way)
{
    if (!t || !t->loaded) return NULL;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < t->action_count; i++) {
            const devdata_template_action_t *a = &t->actions[i];
            if (way > 0 && a->endpoint && a->endpoint != way) continue;
            bool by_cmd = (a->command == g->cmd || (g->cmd2 >= 0 && a->command == g->cmd2)) &&
                          (g->value < 0 || a->value == g->value);
            // 1er passage : par commande ; 2e : par nom usuel (Tuya, commande de cluster)
            if (pass == 0 ? by_cmd : name_in_list(a->name, g->names)) return a;
        }
    }
    return NULL;
}

static char *tool_control_device(const cJSON *args, char *err, size_t err_len)
{
    dev_ref_t r;
    if (!resolve_device(args, &r, err, err_len)) return NULL;
    const char *act = arg_str(args, "action");
    if (!act || !act[0]) { snprintf(err, err_len, "Argument 'action' manquant"); return NULL; }
    const cJSON *jv = cJSON_GetObjectItem(args, "value");
    const cJSON *jw = cJSON_GetObjectItem(args, "way");
    int way = cJSON_IsNumber(jw) ? (int)jw->valuedouble : 0;
    if (way < 0 || way > 240) { snprintf(err, err_len, "'way' invalide (numéro de voie / endpoint)"); return NULL; }

    const generic_action_t *g = NULL;
    for (size_t i = 0; i < sizeof(GENERIC) / sizeof(GENERIC[0]); i++) if (!strcasecmp(act, GENERIC[i].key)) g = &GENERIC[i];

    const devdata_template_t *t = device_data_get_template(r.ieee);
    const devdata_template_action_t *a = NULL;
    if (g) {
        a = find_generic(t, g, way);
    } else if (t && t->loaded) {
        for (int i = 0; i < t->action_count && !a; i++) {
            if (!strcasecmp(t->actions[i].name, act) && (way <= 0 || !t->actions[i].endpoint || t->actions[i].endpoint == way))
                a = &t->actions[i];
        }
    }
    if (!g && !a) {
        snprintf(err, err_len, "Action '%s' inconnue pour cet appareil : on, off, toggle, open, close, stop, "
                 "position, level, ou un nom d'action de get_device", act);
        return NULL;
    }

    int command = a ? a->command : g->cmd;
    int32_t value = a ? a->value : (g->value >= 0 ? g->value : 0);
    bool needs_value = (g && g->value < 0) || (!g && a && (zigate_action_is_cover_position(command) ||
                                                           zigate_action_is_level(command)));
    if (cJSON_IsNumber(jv)) {
        if (jv->valuedouble < -2147483000.0 || jv->valuedouble > 2147483000.0) {
            snprintf(err, err_len, "'value' hors limites");
            return NULL;
        }
        value = (int32_t)(jv->valuedouble < 0 ? jv->valuedouble - 0.5 : jv->valuedouble + 0.5);
    } else if (needs_value) {
        snprintf(err, err_len, "Argument 'value' requis (0 à 100 %%)");
        return NULL;
    }
    if ((zigate_action_is_cover_position(command) || zigate_action_is_level(command)) && (value < 0 || value > 100)) {
        snprintf(err, err_len, "'value' doit être compris entre 0 et 100");
        return NULL;
    }

    char name[40];
    const char *alias = dev_alias(&r);
    dev_model(&r, name, sizeof(name));
    if (alias[0]) strlcpy(name, alias, sizeof(name));
    esp_err_t e;
    if (r.zb) {
        if (!zigate_is_detected()) { snprintf(err, err_len, "Le coordinateur Zigbee ne répond pas : commande impossible"); return NULL; }
        uint8_t ep;
        uint16_t cluster = 0, mfr = 0;
        if (a) {
            ep = a->endpoint ? a->endpoint : way > 0 ? (uint8_t)way
               : a->cluster ? zigate_device_cluster_ep(r.zb, a->cluster) : (r.zb->endpoint ? r.zb->endpoint : 1);
            cluster = a->cluster;
            mfr = a->manufacturer_code;
        } else {
            // Pas d'action de template : commande directe si l'appareil a le cluster
            if (!zigate_device_has_cluster(r.zb, g->cluster)) {
                snprintf(err, err_len, "%s ne sait pas '%s' (voir les actions de get_device)", name, act);
                return NULL;
            }
            ep = way > 0 ? (uint8_t)way : zigate_device_cluster_ep(r.zb, g->cluster);
        }
        ESP_LOGI(TAG, "%s : %s -> %s (cmd=%d ep=%u val=%ld)", mcp_caller_name(), name, act, command,
                 (unsigned)ep, (long)value);
        e = zigate_action_send(command, r.zb->short_addr, ep, value, cluster, mfr);
    } else if (ip_devices_is_ip(r.ieee)) {
        uint8_t ep = a ? a->endpoint : (uint8_t)way;
        ESP_LOGI(TAG, "%s : %s (IP) -> %s (cmd=%d val=%ld)", mcp_caller_name(), name, act, command, (long)value);
        e = ip_devices_send_action(r.ieee, command, ep, value);
        if (e == ESP_ERR_INVALID_STATE) { snprintf(err, err_len, "Module Appareils IP arrêté"); return NULL; }
    } else {
        snprintf(err, err_len, "%s ne reçoit pas de commandes (émetteur LoRa ou appareil sans action)", name);
        return NULL;
    }
    if (e != ESP_OK) {
        snprintf(err, err_len, "Commande refusée (%s)", esp_err_to_name(e));
        return NULL;
    }

    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "sent", true);
    cJSON_AddStringToObject(doc, "device", name);
    cJSON_AddStringToObject(doc, "action", a ? a->name : act);
    if (cJSON_IsNumber(jv) || needs_value) cJSON_AddNumberToObject(doc, "value", value);
    cJSON_AddStringToObject(doc, "note", "Commande envoyée. L'état ci-dessous est celui d'avant la commande : "
                            "relire avec get_device dans quelques secondes pour confirmer.");
    cJSON *prev = cJSON_AddObjectToObject(doc, "before");
    add_states(prev, &r);
    return finish(doc);
}

static char *tool_run_scene(const cJSON *args, char *err, size_t err_len)
{
    const char *nm = arg_str(args, "scene");
    if (!nm || !nm[0]) { snprintf(err, err_len, "Argument 'scene' manquant (nom, voir list_scenes)"); return NULL; }
    ESP_LOGI(TAG, "%s : scene '%s'", mcp_caller_name(), nm);
    int n = action_groups_run_by_name(nm);
    if (n < 0) { snprintf(err, err_len, "Scène '%s' inconnue ou désactivée (voir list_scenes)", nm); return NULL; }
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "started", true);
    cJSON_AddStringToObject(doc, "scene", nm);
    cJSON_AddNumberToObject(doc, "actions", n);
    return finish(doc);
}

static char *tool_set_heating(const cJSON *args, char *err, size_t err_len)
{
    // Zone : numero ou nom (thermostat_status_json : [{"id","name",...}])
    const cJSON *jz = cJSON_GetObjectItem(args, "zone");
    char *js = thermostat_status_json();
    cJSON *zones = js ? cJSON_Parse(js) : NULL;
    free(js);
    int id = -1, matches = 0;
    bool heating = true;
    char zname[48] = "";
    const cJSON *z;
    cJSON_ArrayForEach(z, zones) {
        const cJSON *zi = cJSON_GetObjectItem(z, "id"), *zn = cJSON_GetObjectItem(z, "name");
        if (!cJSON_IsNumber(zi)) continue;
        bool num_zone = cJSON_IsString(jz) && jz->valuestring[0] && strspn(jz->valuestring, "0123456789") == strlen(jz->valuestring);
        if (num_zone && (int)zi->valuedouble == atoi(jz->valuestring)) {
            id = (int)zi->valuedouble; matches = 1;
            if (cJSON_IsString(zn)) strlcpy(zname, zn->valuestring, sizeof(zname));
            break;
        }
        bool hit = cJSON_IsNumber(jz) ? (int)zi->valuedouble == (int)jz->valuedouble
                 : (cJSON_IsString(jz) && cJSON_IsString(zn) && strcasestr(zn->valuestring, jz->valuestring));
        if (cJSON_IsString(jz) && cJSON_IsString(zn) && !strcasecmp(zn->valuestring, jz->valuestring)) {
            id = (int)zi->valuedouble; matches = 1;
            strlcpy(zname, zn->valuestring, sizeof(zname));
            break;
        }
        if (hit) { id = (int)zi->valuedouble; matches++; if (cJSON_IsString(zn)) strlcpy(zname, zn->valuestring, sizeof(zname)); }
    }
    cJSON_ArrayForEach(z, zones) {
        if (cJSON_GetNumberValue(cJSON_GetObjectItem(z, "id")) == id)
            heating = cJSON_GetNumberValue(cJSON_GetObjectItem(z, "heating")) == 1;
    }
    cJSON_Delete(zones);
    if (matches != 1) {
        snprintf(err, err_len, matches ? "Plusieurs zones correspondent : préciser (voir get_heating)"
                                       : "Zone de chauffage inconnue (voir get_heating)");
        return NULL;
    }

    const cJSON *sp = cJSON_GetObjectItem(args, "setpoint");
    const char *mode = arg_str(args, "mode");
    const cJSON *frost = cJSON_GetObjectItem(args, "frost");
    if (!cJSON_IsNumber(sp) && !mode && !cJSON_IsBool(frost)) {
        snprintf(err, err_len, "Rien à changer : setpoint, mode ou frost");
        return NULL;
    }
    int force = -1;
    if (mode) {
        if (!strcmp(mode, "auto")) force = 0;
        else if (!strcmp(mode, "on")) force = 1;
        else if (!strcmp(mode, "off")) force = 2;
        else { snprintf(err, err_len, "mode : auto, on ou off"); return NULL; }
    }
    if (cJSON_IsNumber(sp) && (sp->valuedouble < 5 || sp->valuedouble > 30)) {
        snprintf(err, err_len, "Consigne hors plage (5 à 30 °C)");
        return NULL;
    }
    if (cJSON_IsTrue(frost) && !heating) {
        snprintf(err, err_len, "Pas de hors-gel sur une zone en rafraîchissement");
        return NULL;
    }
    ESP_LOGI(TAG, "%s : chauffage zone %d (%s)", mcp_caller_name(), id, zname);
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddStringToObject(doc, "zone", zname);
    bool ok = true;
    if (cJSON_IsNumber(sp)) {
        bool r = thermostat_set_setpoint(id, (float)sp->valuedouble);
        cJSON_AddBoolToObject(doc, "setpointApplied", r);
        ok &= r;
    }
    if (force >= 0) {
        bool r = thermostat_set_force(id, force);
        cJSON_AddBoolToObject(doc, "modeApplied", r);
        ok &= r;
    }
    if (cJSON_IsBool(frost)) {
        bool r = thermostat_set_frost(id, cJSON_IsTrue(frost));
        cJSON_AddBoolToObject(doc, "frostApplied", r);
        ok &= r;
    }
    if (!ok) cJSON_AddStringToObject(doc, "note", "Une partie de la demande a été refusée par le thermostat.");
    return finish(doc);
}

// ----------------------------------------------------------------------------
// Systeme
// ----------------------------------------------------------------------------

static char *tool_system_status(const cJSON *args, char *err, size_t err_len)
{
    (void)args; (void)err; (void)err_len;
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddStringToObject(doc, "firmware", esp_app_get_description()->version);
    cJSON_AddStringToObject(doc, "board", board_name());
    cJSON_AddNumberToObject(doc, "uptimeSeconds", (double)(esp_timer_get_time() / 1000000));
    char ts[24];
    fmt_epoch(time_synced() ? (uint32_t)time(NULL) : 0, ts, sizeof(ts));
    cJSON_AddBoolToObject(doc, "timeSynced", time_synced());
    if (ts[0]) cJSON_AddStringToObject(doc, "localTime", ts);
    cJSON *zb = cJSON_AddObjectToObject(doc, "zigbee");
    cJSON_AddBoolToObject(zb, "coordinatorResponding", zigate_is_detected());
    cJSON_AddNumberToObject(zb, "devices", zigate_devices_count());
    tunnel_status_t tn;
    tunnel_get_status(&tn);
    cJSON *t = cJSON_AddObjectToObject(doc, "remoteAccess");
    cJSON_AddBoolToObject(t, "enabled", tn.enabled);
    cJSON_AddBoolToObject(t, "connected", tn.connected);
    cJSON_AddNumberToObject(doc, "unreadNotifications", notifications_unread());
    return finish(doc);
}

// ----------------------------------------------------------------------------
// Modules et paquets (Système > Modules)
// ----------------------------------------------------------------------------

static const struct { const char *key, *name, *what; } MODULES[] = {
    { "matter", "Matter",          "pont Matter (Home Assistant, Apple, Google...) ; changement au redémarrage" },
    { "ip",     "Appareils IP",    "Shelly, Tasmota, go-e... et services Internet des paquets" },
    { "fbx",    "Freebox",         "pilote Freebox (paquet Freebox)" },
    { "mcp",    "Assistants IA",   "ce serveur MCP" },
    { "mqtt",   "MQTT",            "envoi vers un broker (Home Assistant, Jeedom...)" },
    { "push",   "WebPush",         "alertes sur le téléphone" },
    { "router", "Routeur solaire", "prises et relais allumés sur le surplus solaire" },
    { "ocpp",   "Bornes OCPP",     "bornes de recharge OCPP 1.6J" },
};

/** Etat des paquets (packages_list_json) ; NULL : message d'erreur. */
static cJSON *packages_doc(char *err, size_t err_len)
{
    char *s = packages_list_json();
    cJSON *d = s ? cJSON_Parse(s) : NULL;
    free(s);
    if (!d) snprintf(err, err_len, "Paquets indisponibles (mémoire insuffisante ?)");
    return d;
}

static const cJSON *package_entry(const cJSON *doc, const char *id)
{
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItem(doc, "packages")) {
        const cJSON *i = cJSON_GetObjectItem(p, "id");
        if (cJSON_IsString(i) && !strcmp(i->valuestring, id)) return p;
    }
    return NULL;
}

static bool package_needs_secret(const cJSON *p)
{
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItem(p, "settings")) {
        const cJSON *t = cJSON_GetObjectItem(s, "type");
        if (cJSON_IsString(t) && !strcmp(t->valuestring, "secret")) return true;
    }
    return false;
}

/** Copie des champs utiles d'un paquet (jamais les valeurs des reglages). */
static cJSON *package_summary(const cJSON *p)
{
    static const char *const KEYS[] = { "id", "name", "description", "category", "version", "available",
                                        "update", "source", "permissions", "requires" };
    cJSON *o = cJSON_CreateObject();
    for (size_t i = 0; i < sizeof(KEYS) / sizeof(KEYS[0]); i++) {
        const cJSON *v = cJSON_GetObjectItem(p, KEYS[i]);
        if (v) cJSON_AddItemToObject(o, KEYS[i], cJSON_Duplicate(v, true));
    }
    bool inst = cJSON_IsTrue(cJSON_GetObjectItem(p, "installed"));
    cJSON_AddBoolToObject(o, "installed", inst);
    if (inst) {
        cJSON_AddBoolToObject(o, "verified", cJSON_IsTrue(cJSON_GetObjectItem(p, "verified")));
        const cJSON *n = cJSON_GetObjectItem(p, "devices");
        cJSON_AddNumberToObject(o, "devices", cJSON_IsNumber(n) ? n->valuedouble : 0);
    }
    cJSON *sa = cJSON_AddArrayToObject(o, "settings");
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItem(p, "settings")) {
        cJSON *x = cJSON_CreateObject();
        static const char *const SK[] = { "key", "label", "type", "required" };
        for (size_t i = 0; i < 4; i++) {
            const cJSON *v = cJSON_GetObjectItem(s, SK[i]);
            if (v) cJSON_AddItemToObject(x, SK[i], cJSON_Duplicate(v, false));
        }
        cJSON_AddItemToArray(sa, x);
    }
    if (package_needs_secret(p))
        cJSON_AddStringToObject(o, "installBy", "utilisateur (Système > Modules) : demande une clé");
    return o;
}

static char *tool_list_modules(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    cJSON *doc = packages_doc(err, err_len);
    if (!doc) return NULL;
    cJSON *r = cJSON_CreateObject();
    cJSON *st = web_modules_json();
    cJSON *ma = cJSON_AddArrayToObject(r, "modules");
    const cJSON *mods = cJSON_GetObjectItem(st, "modules");
    for (size_t i = 0; i < sizeof(MODULES) / sizeof(MODULES[0]); i++) {
        const cJSON *m = cJSON_GetObjectItem(mods, MODULES[i].key);
        if (!m) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "key", MODULES[i].key);
        cJSON_AddStringToObject(o, "name", MODULES[i].name);
        cJSON_AddStringToObject(o, "what", MODULES[i].what);
        cJSON_AddBoolToObject(o, "on", cJSON_IsTrue(cJSON_GetObjectItem(m, "on")));
        const cJSON *c = cJSON_GetObjectItem(m, "connected");
        if (c) cJSON_AddBoolToObject(o, "connected", cJSON_IsTrue(c));
        cJSON_AddItemToArray(ma, o);
    }
    cJSON_Delete(st);
    cJSON *pa = cJSON_AddArrayToObject(r, "packages");
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItem(doc, "packages")) cJSON_AddItemToArray(pa, package_summary(p));
    const cJSON *cat = cJSON_GetObjectItem(doc, "catalog");
    const cJSON *ce = cJSON_GetObjectItem(cat, "error");
    if (cJSON_IsString(ce) && ce->valuestring[0]) cJSON_AddStringToObject(r, "catalogError", ce->valuestring);
    cJSON_Delete(doc);
    return finish(r);
}

static char *tool_install_package(const cJSON *args, char *err, size_t err_len)
{
    const cJSON *jid = cJSON_GetObjectItem(args, "id");
    if (!cJSON_IsString(jid) || !jid->valuestring[0]) { snprintf(err, err_len, "Argument 'id' attendu (list_modules)"); return NULL; }
    char id[24];
    strlcpy(id, jid->valuestring, sizeof(id));
    cJSON *doc = packages_doc(err, err_len);
    if (!doc) return NULL;
    const cJSON *p = package_entry(doc, id);
    const cJSON *av = p ? cJSON_GetObjectItem(p, "available") : NULL;
    bool installed = p && cJSON_IsTrue(cJSON_GetObjectItem(p, "installed"));
    // Paquets verifies seulement : catalogue signe ou livres avec le firmware
    if (!cJSON_IsString(av)) {
        snprintf(err, err_len, "Paquet '%s' absent du catalogue LiXee (list_modules)", id);
        cJSON_Delete(doc);
        return NULL;
    }
    if (installed && !cJSON_GetObjectItem(p, "update")) {
        snprintf(err, err_len, "Paquet '%s' déjà installé dans sa dernière version", id);
        cJSON_Delete(doc);
        return NULL;
    }
    // Paquet a cle : jamais par l'assistant, ni installation ni mise a jour ;
    // l'utilisateur s'en charge sur la page
    if (package_needs_secret(p)) {
        snprintf(err, err_len, "Ce paquet demande une clé : l'utilisateur l'installe ou le met à jour depuis Système > Modules");
        cJSON_Delete(doc);
        return NULL;
    }
    cJSON *settings = cJSON_CreateObject();
    const cJSON *given = cJSON_GetObjectItem(args, "settings");
    const cJSON *def;
    cJSON_ArrayForEach(def, cJSON_GetObjectItem(p, "settings")) {
        const cJSON *k = cJSON_GetObjectItem(def, "key"), *t = cJSON_GetObjectItem(def, "type");
        if (!cJSON_IsString(k) || (cJSON_IsString(t) && !strcmp(t->valuestring, "secret"))) continue;
        const cJSON *v = cJSON_GetObjectItem(given, k->valuestring);
        if (cJSON_IsString(v) || cJSON_IsNumber(v)) cJSON_AddItemToObject(settings, k->valuestring, cJSON_Duplicate(v, false));
    }
    // Module requis : Appareils IP (jamais Matter, qui redemarre la box)
    bool ip_started = false;
    const cJSON *rm;
    cJSON_ArrayForEach(rm, cJSON_GetObjectItem(cJSON_GetObjectItem(p, "requires"), "modules")) {
        if (cJSON_IsString(rm) && !strcmp(rm->valuestring, "ip") && !ip_devices_enabled()) {
            if (ip_devices_set_enabled(true) != ESP_OK) {
                snprintf(err, err_len, "Module Appareils IP impossible à activer");
                cJSON_Delete(settings);
                cJSON_Delete(doc);
                return NULL;
            }
            if (packages_is_installed("freebox")) ip_devices_fbx_set_enabled(true);
            ip_started = true;
        }
    }
    cJSON *perm = cJSON_Duplicate(cJSON_GetObjectItem(p, "permissions"), true);
    char name[48];
    const cJSON *jn = cJSON_GetObjectItem(p, "name");
    strlcpy(name, cJSON_IsString(jn) ? jn->valuestring : id, sizeof(name));
    cJSON_Delete(doc);

    char msg[160] = "";
    esp_err_t e = packages_install(id, settings, msg, sizeof(msg));
    cJSON_Delete(settings);
    bool ok = e == ESP_OK;
    // Catalogue : telechargement en tache de fond, attendre sa fin (60 s au plus)
    for (int i = 0; ok && i < 120; i++) {
        cJSON *d = packages_doc(err, err_len);
        if (!d) { ok = false; break; }
        bool busy = cJSON_IsTrue(cJSON_GetObjectItem(d, "busy"));
        if (!busy) {
            ok = cJSON_IsTrue(cJSON_GetObjectItem(d, "ok"));
            const cJSON *m = cJSON_GetObjectItem(d, "message");
            if (cJSON_IsString(m) && m->valuestring[0]) strlcpy(msg, m->valuestring, sizeof(msg));
            cJSON_Delete(d);
            break;
        }
        cJSON_Delete(d);
        vTaskDelay(pdMS_TO_TICKS(500));
        if (i == 119) { snprintf(msg, sizeof(msg), "Installation toujours en cours : revoir list_modules"); }
    }
    if (!ok) {
        snprintf(err, err_len, "%s", msg[0] ? msg : "Installation impossible");
        cJSON_Delete(perm);
        return NULL;
    }

    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "package", name);
    cJSON_AddStringToObject(r, "message", msg);
    if (ip_started) cJSON_AddStringToObject(r, "moduleStarted", "Appareils IP");
    if (perm) cJSON_AddItemToObject(r, "permissions", perm);
    // Appareils du paquet : identifiants pour list_devices, get_rule_catalog, save_rule
    cJSON *da = cJSON_AddArrayToObject(r, "devices");
    char *ls = ip_devices_list_json();
    cJSON *ld = ls ? cJSON_Parse(ls) : NULL;
    free(ls);
    const cJSON *dv;
    cJSON_ArrayForEach(dv, cJSON_GetObjectItem(ld, "devices")) {
        const cJSON *pk = cJSON_GetObjectItem(dv, "pkg");
        if (!cJSON_IsString(pk) || strcmp(pk->valuestring, id)) continue;
        cJSON *o = cJSON_CreateObject();
        static const char *const DK[] = { "id", "alias", "model" };
        for (size_t i = 0; i < 3; i++) {
            const cJSON *v = cJSON_GetObjectItem(dv, DK[i]);
            if (v) cJSON_AddItemToObject(o, DK[i], cJSON_Duplicate(v, false));
        }
        cJSON_AddItemToArray(da, o);
    }
    cJSON_Delete(ld);
    cJSON_AddStringToObject(r, "next", "Premières valeurs dans quelques secondes : get_device, puis get_rule_catalog pour créer la règle");
    return finish(r);
}

static char *tool_notifications(const cJSON *args, char *err, size_t err_len)
{
    const cJSON *l = cJSON_GetObjectItem(args, "limit");
    int limit = cJSON_IsNumber(l) ? (int)l->valuedouble : 20;
    if (limit < 1) limit = 1;
    if (limit > 50) limit = 50;
    return owned(notifications_list_json(0, limit), err, err_len, "Notifications");
}

// ----------------------------------------------------------------------------
// Energie
// ----------------------------------------------------------------------------

static void add_period(cJSON *o, const char *key, energy_cost_period_t p, bool producer)
{
    int64_t wh = 0, prod = 0;
    double eur = 0;
    if (!energy_service_period_cost(p, &wh, &eur, &prod)) return;
    cJSON *x = cJSON_AddObjectToObject(o, key);
    cJSON_AddNumberToObject(x, "wh", (double)wh);
    cJSON_AddNumberToObject(x, "eur", (double)((int64_t)(eur * 100 + (eur >= 0 ? 0.5 : -0.5))) / 100.0);
    if (producer) cJSON_AddNumberToObject(x, "producedWh", (double)prod);
}

static char *tool_energy_now(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    energy_live_t lv;
    if (!energy_service_get_live(&lv)) { snprintf(err, err_len, "Aucun ZLinky configuré"); return NULL; }
    static const char *const TEMPO[] = { NULL, "bleu", "blanc", "rouge" };
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "meterConnected", lv.connected);
    if (lv.valid) {
        cJSON_AddNumberToObject(doc, "apparentPowerVA", lv.total_va);
        if (lv.tri) {
            cJSON *ph = cJSON_AddArrayToObject(doc, "phasesVA");
            for (int i = 0; i < 3; i++) cJSON_AddItemToArray(ph, lv.has_phase[i] ? cJSON_CreateNumber(lv.phase_va[i]) : cJSON_CreateNull());
        }
        if (lv.producer) cJSON_AddNumberToObject(doc, "injectedVA", lv.inj_va);
    }
    cJSON *v = cJSON_CreateArray();
    for (int i = 0; i < 3; i++) if (lv.has_voltage[i]) cJSON_AddItemToArray(v, cJSON_CreateNumber(lv.voltage[i]));
    if (cJSON_GetArraySize(v)) cJSON_AddItemToObject(doc, "voltageV", v); else cJSON_Delete(v);
    if (lv.goal_va) cJSON_AddNumberToObject(doc, "subscribedPowerVA", lv.goal_va);
    cJSON_AddBoolToObject(doc, "overSubscribedPower", lv.overload);
    const char *tf = lv.tariff;
    while (*tf == ' ') tf++;
    cJSON_AddStringToObject(doc, "currentTariff", tf);
    if (lv.tariff_known) cJSON_AddNumberToObject(doc, "currentPriceEurPerKWh", lv.tariff_price);
    if (lv.tempo_today > 0 && lv.tempo_today <= 3) cJSON_AddStringToObject(doc, "tempoToday", TEMPO[lv.tempo_today]);
    if (lv.tempo_tomorrow > 0 && lv.tempo_tomorrow <= 3) cJSON_AddStringToObject(doc, "tempoTomorrow", TEMPO[lv.tempo_tomorrow]);
    cJSON *c = cJSON_AddObjectToObject(doc, "consumption");
    add_period(c, "today", ENERGY_COST_TODAY, lv.producer);
    add_period(c, "yesterday", ENERGY_COST_YESTERDAY, lv.producer);
    add_period(c, "thisMonth", ENERGY_COST_MONTH, lv.producer);
    add_period(c, "thisYear", ENERGY_COST_YEAR, lv.producer);
    return finish(doc);
}

static char *tool_energy_history(const cJSON *args, char *err, size_t err_len)
{
    char gran[8];
    uint32_t from, to;
    if (!history_args(args, gran, sizeof(gran), &from, &to, err, err_len)) return NULL;
    return owned(energy_history_page_json(gran, from, to, 0), err, err_len, "Historique");
}

static char *tool_plug_history(const cJSON *args, char *err, size_t err_len)
{
    char gran[8];
    uint32_t from, to;
    if (!history_args(args, gran, sizeof(gran), &from, &to, err, err_len)) return NULL;
    return owned(onoff_history_archive_json(gran, from, to), err, err_len, "Historique des prises");
}

static char *tool_linky(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(energy_linky_json(), err, err_len, "Données du compteur");
}

static char *tool_tariffs(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(energy_tariff_json(), err, err_len, "Tarifs");
}

static char *tool_advice(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(energy_advice_json(), err, err_len, "Conseils");
}

static char *tool_load_shedding(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(delestage_json(), err, err_len, "Délestage");
}

static bool arg_uint(const cJSON *args, const char *key, long max, long *out);

/** Delestage : paliers, declenchement, rallumage (delestage_save_config), et "tout rallumer". */
static char *tool_set_load_shedding(const cJSON *args, char *err, size_t err_len)
{
    const cJSON *rn = cJSON_GetObjectItem(args, "restoreNow");
    bool restore = cJSON_IsTrue(rn);
    // Reglages : tout sauf restoreNow, passe tel quel
    cJSON *cfg = cJSON_Duplicate(args, true);
    if (!cfg) { snprintf(err, err_len, "Mémoire insuffisante"); return NULL; }
    cJSON_DeleteItemFromObject(cfg, "restoreNow");
    bool change = cJSON_GetArraySize(cfg) > 0;
    if (!change && !restore) {
        cJSON_Delete(cfg);
        snprintf(err, err_len, "Rien à changer : trigger, linkyPercent, anticipationPercent, restoreMinutes, restorePercent, tiers ou restoreNow");
        return NULL;
    }
    char msg[96] = "";
    if (change) {
        esp_err_t e = delestage_save_config(cfg, msg, sizeof(msg));
        if (e != ESP_OK) { cJSON_Delete(cfg); snprintf(err, err_len, "%s", msg); return NULL; }
        ESP_LOGI(TAG, "%s : delestage modifie", mcp_caller_name());
    }
    cJSON_Delete(cfg);
    bool restored = restore && delestage_request_restore();
    if (restored) ESP_LOGI(TAG, "%s : rallumage du delestage", mcp_caller_name());
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "saved", change);
    if (restore) cJSON_AddBoolToObject(doc, "restoreRequested", restored);
    cJSON_AddStringToObject(doc, "next", "Relire l'état avec get_load_shedding.");
    return finish(doc);
}

// ----------------------------------------------------------------------------
// Routeur solaire, bornes de recharge
// ----------------------------------------------------------------------------

static char *tool_solar_router(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    if (!solar_router_enabled()) { snprintf(err, err_len, "Module Routeur solaire désactivé (Système > Modules)"); return NULL; }
    return owned(solar_router_json(), err, err_len, "Routeur solaire");
}

/**
 * Reglages du routeur : on repart des reglages en cours (solar_router_json),
 * on y applique enabled et les champs de config, puis enregistrement complet.
 */
static char *tool_set_solar_router(const cJSON *args, char *err, size_t err_len)
{
    if (!solar_router_enabled()) { snprintf(err, err_len, "Module Routeur solaire désactivé (Système > Modules)"); return NULL; }
    const cJSON *en = cJSON_GetObjectItem(args, "enabled");
    const cJSON *in = cJSON_GetObjectItem(args, "config");
    if (!cJSON_IsBool(en) && !cJSON_IsObject(in)) { snprintf(err, err_len, "Rien à changer : enabled ou config"); return NULL; }
    char *js = solar_router_json();
    cJSON *cur = js ? cJSON_Parse(js) : NULL;
    free(js);
    if (!cur) { snprintf(err, err_len, "Routeur solaire indisponible"); return NULL; }
    static const char *const KEEP[] = { "enabled", "margin", "onDelay", "offDelay", "manualPause", "dayEnd", "charger", "loads" };
    cJSON *cfg = cJSON_CreateObject();
    for (size_t k = 0; k < sizeof(KEEP) / sizeof(KEEP[0]); k++) {
        const cJSON *v = cJSON_IsObject(in) ? cJSON_GetObjectItem(in, KEEP[k]) : NULL;
        if (!v) v = cJSON_GetObjectItem(cur, KEEP[k]);
        if (v) cJSON_AddItemToObject(cfg, KEEP[k], cJSON_Duplicate(v, true));
    }
    cJSON_Delete(cur);
    if (cJSON_IsBool(en)) {
        cJSON_DeleteItemFromObject(cfg, "enabled");
        cJSON_AddBoolToObject(cfg, "enabled", cJSON_IsTrue(en));
    }
    char msg[120] = "";
    esp_err_t e = solar_router_save(cfg, msg, sizeof(msg));
    cJSON_Delete(cfg);
    if (e != ESP_OK) { snprintf(err, err_len, "%s", msg[0] ? msg : esp_err_to_name(e)); return NULL; }
    ESP_LOGI(TAG, "%s : routeur solaire modifie", mcp_caller_name());
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "saved", true);
    cJSON_AddStringToObject(doc, "next", "Relire l'état avec get_solar_router.");
    return finish(doc);
}

static char *tool_ev_chargers(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    if (!ocpp_enabled()) { snprintf(err, err_len, "Module Bornes OCPP désactivé (Système > Modules)"); return NULL; }
    return owned(ocpp_json(), err, err_len, "Bornes OCPP");
}

static char *tool_control_ev_charger(const cJSON *args, char *err, size_t err_len)
{
    if (!ocpp_enabled()) { snprintf(err, err_len, "Module Bornes OCPP désactivé (Système > Modules)"); return NULL; }
    const char *who = arg_str(args, "charger"), *action = arg_str(args, "action");
    if (!who || !action) { snprintf(err, err_len, "'charger' et 'action' requis"); return NULL; }
    if (strcmp(action, "start") && strcmp(action, "stop") && strcmp(action, "limit")) {
        snprintf(err, err_len, "action : start, stop ou limit");
        return NULL;
    }
    long amps = 0;
    if (!strcmp(action, "limit") && !arg_uint(args, "amps", 80, &amps)) { snprintf(err, err_len, "'amps' requis (0 à 80)"); return NULL; }
    // Borne : identifiant OCPP ou nom
    char *js = ocpp_json();
    cJSON *doc = js ? cJSON_Parse(js) : NULL;
    free(js);
    char id[34] = "";
    int matches = 0;
    const cJSON *c;
    cJSON_ArrayForEach(c, cJSON_GetObjectItem(doc, "chargers")) {
        const char *cid = arg_str(c, "id"), *cn = arg_str(c, "name");
        if (!cid || !cJSON_IsTrue(cJSON_GetObjectItem(c, "approved"))) continue;
        if (!strcasecmp(cid, who) || (cn && !strcasecmp(cn, who))) { strlcpy(id, cid, sizeof(id)); matches = 1; break; }
        if (cn && strcasestr(cn, who)) { strlcpy(id, cid, sizeof(id)); matches++; }
    }
    cJSON_Delete(doc);
    if (matches != 1) {
        snprintf(err, err_len, matches ? "Plusieurs bornes correspondent : préciser (voir get_ev_chargers)"
                                       : "Borne inconnue (voir get_ev_chargers)");
        return NULL;
    }
    char msg[96] = "";
    esp_err_t e = ocpp_do(action, id, NULL, NULL, (int)amps, msg, sizeof(msg));
    if (e != ESP_OK) { snprintf(err, err_len, "%s", msg[0] ? msg : esp_err_to_name(e)); return NULL; }
    ESP_LOGI(TAG, "%s : borne %s %s", mcp_caller_name(), id, action);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "charger", id);
    cJSON_AddStringToObject(out, "action", action);
    cJSON_AddBoolToObject(out, "sent", true);
    cJSON_AddStringToObject(out, "next", "La borne répond en quelques secondes : relire avec get_ev_chargers.");
    return finish(out);
}

// ----------------------------------------------------------------------------
// Chauffage, regles, scenes
// ----------------------------------------------------------------------------

static char *tool_heating(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(thermostat_status_json(), err, err_len, "Chauffage");
}

// Les en-tetes d'un webhook portent souvent un jeton (Authorization) : jamais
// montres a l'IA. Une regle relue puis renvoyee avec le masque est refusee.
#define WH_HDR_MASK "(masqué)"

/** Masque "headers" des actions webhook ; mode verification : vrai si un masque est trouve. */
static bool webhook_headers_walk(cJSON *n, bool check)
{
    if (!n) return false;
    if (cJSON_IsObject(n)) {
        const cJSON *ty = cJSON_GetObjectItem(n, "type");
        cJSON *h = cJSON_GetObjectItem(n, "headers");
        if (cJSON_IsString(ty) && !strcmp(ty->valuestring, "webhook") && cJSON_IsString(h) && h->valuestring[0]) {
            if (check) {
                if (strstr(h->valuestring, WH_HDR_MASK)) return true;
            } else {
                cJSON_ReplaceItemInObject(n, "headers", cJSON_CreateString(WH_HDR_MASK));
            }
        }
    }
    for (cJSON *c = n->child; c; c = c->next) {
        if (webhook_headers_walk(c, check)) return true;
    }
    return false;
}

/** "https://hote[:port]/(masqué)" : ni identifiants, ni chemin, ni requete. */
static void wh_url_host_only(const char *url, char *out, size_t cap)
{
    const char *p = strstr(url, "://");
    size_t sl = p ? (size_t)(p - url) + 3 : 0;
    const char *h = url + sl;
    size_t hl = strcspn(h, "/?#");
    const char *at = (const char *)memchr(h, '@', hl);
    if (at) { hl -= (size_t)(at + 1 - h); h = at + 1; }
    snprintf(out, cap, "%.*s%.*s%s", (int)sl, url, (int)hl, h, h[hl] ? "/" WH_HDR_MASK : "");
}

/**
 * Droit lecture ou commande : URL et corps des webhooks masques aussi. Ils
 * portent souvent la cle (IFTTT /with/key/..., webhook_id Home Assistant,
 * bot Telegram, sujet ntfy). Seul le droit avance, qui peut les ecrire,
 * les voit en entier.
 */
static void webhook_url_walk(cJSON *n)
{
    if (!n) return;
    if (cJSON_IsObject(n)) {
        const cJSON *ty = cJSON_GetObjectItem(n, "type");
        if (cJSON_IsString(ty) && !strcmp(ty->valuestring, "webhook")) {
            cJSON *u = cJSON_GetObjectItem(n, "url");
            if (cJSON_IsString(u) && u->valuestring[0]) {
                char h[160];
                wh_url_host_only(u->valuestring, h, sizeof(h));
                cJSON_ReplaceItemInObject(n, "url", cJSON_CreateString(h));
            }
            const cJSON *b = cJSON_GetObjectItem(n, "body");
            if (cJSON_IsString(b) && b->valuestring[0])
                cJSON_ReplaceItemInObject(n, "body", cJSON_CreateString(WH_HDR_MASK));
        }
    }
    for (cJSON *c = n->child; c; c = c->next) webhook_url_walk(c);
}

static char *mask_webhooks(char *js)
{
    if (!js || !strstr(js, "\"webhook\"")) return js;
    cJSON *d = cJSON_Parse(js);
    free(js);
    if (!d) return NULL;
    webhook_headers_walk(d, false);
    if (!mcp_caller_is_admin()) webhook_url_walk(d);
    char *out = cJSON_PrintUnformatted(d);
    cJSON_Delete(d);
    return out;
}

/**
 * Regle renvoyee par l'IA avec des en-tetes masques : chaque action webhook
 * masquee reprend les en-tetes de l'action webhook de meme methode et de meme
 * URL dans la regle enregistree (meme liste actions / elseActions). L'IA peut
 * ainsi modifier une regle (seuil, horaire...) sans jamais voir le jeton.
 * Vrai si tous les masques ont ete resolus.
 */
static bool webhook_headers_restore(cJSON *rule, const char *stored_js)
{
    cJSON *st = stored_js ? cJSON_Parse(stored_js) : NULL;
    bool ok = true;
    static const char *const LISTS[] = { "actions", "elseActions" };
    for (int l = 0; l < 2; l++) {
        cJSON *acts = cJSON_GetObjectItem(rule, LISTS[l]);
        const cJSON *old = st ? cJSON_GetObjectItem(st, LISTS[l]) : NULL;
        cJSON *a;
        cJSON_ArrayForEach(a, acts) {
            const cJSON *ty = cJSON_GetObjectItem(a, "type");
            const cJSON *h = cJSON_GetObjectItem(a, "headers");
            if (!cJSON_IsString(ty) || strcmp(ty->valuestring, "webhook") || !cJSON_IsString(h) ||
                !strstr(h->valuestring, WH_HDR_MASK)) continue;
            const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(a, "url"));
            const char *m = cJSON_GetStringValue(cJSON_GetObjectItem(a, "method"));
            const char *found = NULL;
            const cJSON *o;
            cJSON_ArrayForEach(o, old) {
                const char *ot = cJSON_GetStringValue(cJSON_GetObjectItem(o, "type"));
                const char *ou = cJSON_GetStringValue(cJSON_GetObjectItem(o, "url"));
                const char *om = cJSON_GetStringValue(cJSON_GetObjectItem(o, "method"));
                if (ot && !strcmp(ot, "webhook") && url && ou && !strcmp(url, ou) &&
                    !strcasecmp(m ? m : "POST", om ? om : "POST")) {
                    found = cJSON_GetStringValue(cJSON_GetObjectItem(o, "headers"));
                    break;
                }
            }
            if (!found) { ok = false; continue; }
            cJSON_ReplaceItemInObject(a, "headers", cJSON_CreateString(found));
        }
    }
    cJSON_Delete(st);
    return ok;
}

/** Resultat d'un envoi : jamais d'en-tetes ni d'URL complete (hote seul). */
static char *tool_webhook_results(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    char *js = rules_webhook_results_json(0);
    if (js && !mcp_caller_is_admin()) {
        // Debut de reponse : celle d'une API authentifiee peut contenir des
        // donnees privees. Reserve au droit avance.
        cJSON *d = cJSON_Parse(js);
        free(js);
        js = NULL;
        if (d) {
            cJSON *w;
            cJSON_ArrayForEach(w, cJSON_GetObjectItem(d, "webhooks")) cJSON_DeleteItemFromObject(w, "response");
            js = cJSON_PrintUnformatted(d);
            cJSON_Delete(d);
        }
    }
    return owned(js, err, err_len, "Webhooks");
}

static char *tool_test_webhook(const cJSON *args, char *err, size_t err_len)
{
    cJSON *a = cJSON_CreateObject();
    const char *m = arg_str(args, "method");
    const char *u = arg_str(args, "url");
    const char *h = arg_str(args, "headers");
    const char *b = arg_str(args, "body");
    cJSON_AddStringToObject(a, "type", "webhook");
    cJSON_AddStringToObject(a, "method", m && m[0] ? m : "POST");
    cJSON_AddStringToObject(a, "url", u ? u : "");
    cJSON_AddStringToObject(a, "headers", h ? h : "");
    cJSON_AddStringToObject(a, "body", b ? b : "");
    char *txt = cJSON_PrintUnformatted(a);
    cJSON_Delete(a);
    if (!txt) { snprintf(err, err_len, "Mémoire insuffisante"); return NULL; }
    char werr[128] = "";
    uint32_t id = rules_webhook_test(txt, strlen(txt), werr, sizeof(werr));
    cJSON_free(txt);
    if (!id) { snprintf(err, err_len, "%s", werr[0] ? werr : "Envoi refusé"); return NULL; }
    ESP_LOGI(TAG, "%s : test webhook %lu", mcp_caller_name(), (unsigned long)id);
    // Reponse en general en moins d'une seconde sur le reseau local ; au-dela
    // de 3 s, le resultat se lit ensuite avec webhook_results
    for (int i = 0; i < 12; i++) {
        vTaskDelay(pdMS_TO_TICKS(250));
        char *js = rules_webhook_results_json(id);
        cJSON *d = js ? cJSON_Parse(js) : NULL;
        free(js);
        cJSON *w = cJSON_GetArrayItem(cJSON_GetObjectItem(d, "webhooks"), 0);
        if (cJSON_IsTrue(cJSON_GetObjectItem(w, "done"))) {
            cJSON *doc = cJSON_CreateObject();
            cJSON_AddItemToObject(doc, "result", cJSON_Duplicate(w, true));
            cJSON_Delete(d);
            return finish(doc);
        }
        cJSON_Delete(d);
    }
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddNumberToObject(doc, "id", id);
    cJSON_AddStringToObject(doc, "status", "en cours : relire avec webhook_results");
    return finish(doc);
}

/**
 * Actions "thermostat" envoyees par l'IA : memes refus que l'editeur (zone,
 * reglage, consigne de 5 a 30 °C par pas de 0,5, variable), zone completee
 * (uid et nom) qu'elle soit donnee par son uid ou par son nom.
 */
static bool thermo_actions_check(cJSON *body, char *err, size_t err_len)
{
    static const char *const LISTS[] = { "actions", "elseActions" };
    cJSON *zones = NULL;
    bool ok = true;
    for (const char *list : LISTS) {
        cJSON *a;
        cJSON_ArrayForEach(a, cJSON_GetObjectItem(body, list)) {
            const char *ty = cJSON_GetStringValue(cJSON_GetObjectItem(a, "type"));
            if (!ty || strcmp(ty, "thermostat")) continue;
            if (!zones) {
                char *js = thermostat_status_json();
                zones = js ? cJSON_Parse(js) : NULL;
                free(js);
            }
            // Zone : uid (nombre, ou texte en chiffres), sinon nom dans zone ou actionName
            const cJSON *jz = cJSON_GetObjectItem(a, "zone");
            const char *name = cJSON_GetStringValue(jz);
            double uid = cJSON_IsNumber(jz) ? jz->valuedouble : 0;
            if (name && name[0] && strspn(name, "0123456789") == strlen(name)) { uid = atof(name); name = NULL; }
            if (uid <= 0 && (!name || !name[0])) name = cJSON_GetStringValue(cJSON_GetObjectItem(a, "actionName"));
            const cJSON *z, *hit = NULL;
            int n = 0;
            cJSON_ArrayForEach(z, zones) {
                const char *zn = cJSON_GetStringValue(cJSON_GetObjectItem(z, "name"));
                if (uid > 0 ? cJSON_GetNumberValue(cJSON_GetObjectItem(z, "uid")) == uid
                            : (name && name[0] && zn && !strcasecmp(zn, name))) { hit = z; n++; }
            }
            if (n != 1) {
                snprintf(err, err_len, n ? "Action thermostat : plusieurs zones de ce nom, donner 'zone' = uid (get_heating)"
                                         : "Action thermostat : zone inconnue, donner 'zone' = uid (get_heating)");
                ok = false;
                break;
            }
            const char *op = cJSON_GetStringValue(cJSON_GetObjectItem(a, "op"));
            int o = thermo_act_op(op ? op : "set");
            if (o < 0) {
                snprintf(err, err_len, "Action thermostat : op = set, auto, on, off, frost ou unfrost");
                ok = false;
                break;
            }
            if (o == THERMO_RULE_FROST && cJSON_GetNumberValue(cJSON_GetObjectItem(hit, "heating")) != 1) {
                snprintf(err, err_len, "Action thermostat : pas de hors-gel sur une zone en rafraîchissement");
                ok = false;
                break;
            }
            char val[VAR_NAME_LEN + 8] = "";
            if (o == THERMO_RULE_SETPOINT) {
                const cJSON *v = cJSON_GetObjectItem(a, "value");
                const char *vs = cJSON_GetStringValue(v);
                if (cJSON_IsNumber(v)) snprintf(val, sizeof(val), "%.6g", v->valuedouble);
                else if (vs && strlen(vs) < sizeof(val)) strlcpy(val, vs, sizeof(val));
                size_t l = strlen(val);
                int centi = 0;
                if (!strncmp(val, "{var:", 5) && l > 6 && val[l - 1] == '}') {
                    char vn[VAR_NAME_LEN] = "";
                    variable_t cur;
                    if (l - 6 < sizeof(vn)) { memcpy(vn, val + 5, l - 6); vn[l - 6] = '\0'; }
                    if (!vn[0] || !variables_find(vn, &cur) || cur.type == VAR_BUTTON) {
                        snprintf(err, err_len, "Action thermostat : variable inconnue ou sans valeur (list_variables)");
                        ok = false;
                        break;
                    }
                } else if (!thermo_act_setpoint(val, &centi) || centi % 50) {
                    snprintf(err, err_len, "Action thermostat : consigne de 5 à 30 °C par pas de 0,5, ou {var:Nom}");
                    ok = false;
                    break;
                } else {
                    snprintf(val, sizeof(val), "%g", centi / 100.0);
                }
            }
            static const char *const SET[] = { "zone", "actionName", "op", "value" };
            cJSON *nv[] = { cJSON_Duplicate(cJSON_GetObjectItem(hit, "uid"), false),
                            cJSON_Duplicate(cJSON_GetObjectItem(hit, "name"), false),
                            cJSON_CreateString(op && op[0] ? op : "set"), cJSON_CreateString(val) };
            for (int i = 0; i < 4; i++) {
                cJSON_DeleteItemFromObject(a, SET[i]);
                if (nv[i]) cJSON_AddItemToObject(a, SET[i], nv[i]);
            }
        }
        if (!ok) break;
    }
    cJSON_Delete(zones);
    return ok;
}

static char *tool_rules(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(mask_webhooks(rules_list_json()), err, err_len, "Règles");
}

static char *tool_variables(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(variables_list_json(), err, err_len, "Variables");
}

static char *tool_set_variable(const cJSON *args, char *err, size_t err_len)
{
    const char *nm = arg_str(args, "name");
    if (!nm || !nm[0]) { snprintf(err, err_len, "Argument 'name' manquant (voir list_variables)"); return NULL; }
    const char *op = arg_str(args, "op");
    char val[VAR_VALUE_LEN] = "";
    const cJSON *v = cJSON_GetObjectItem(args, "value");
    if (cJSON_IsString(v)) strlcpy(val, v->valuestring, sizeof(val));
    else if (cJSON_IsNumber(v)) snprintf(val, sizeof(val), "%.6g", v->valuedouble);
    else if (cJSON_IsBool(v)) strlcpy(val, cJSON_IsTrue(v) ? "1" : "0", sizeof(val));
    char msg[96] = "", org[48];
    snprintf(org, sizeof(org), "IA (%s)", mcp_caller_name());
    if (variables_apply(nm, op && op[0] ? op : "set", val, org, msg, sizeof(msg)) != ESP_OK) {
        snprintf(err, err_len, "%s", msg);
        return NULL;
    }
    variable_t cur;
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "ok", true);
    if (variables_find(nm, &cur)) {
        cJSON_AddStringToObject(doc, "name", cur.name);
        cJSON_AddStringToObject(doc, "type", variables_type_key(cur.type));
        if (cur.type == VAR_BUTTON) cJSON_AddNumberToObject(doc, "presses", cur.presses);
        else cJSON_AddStringToObject(doc, "value", cur.value);
    }
    return finish(doc);
}

static char *tool_scenes(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(mask_webhooks(action_groups_list_json()), err, err_len, "Scènes");
}

/**
 * Scene (groupe d'actions) par nom, insensible a la casse : objet complet
 * (non masque, a liberer avec cJSON_Delete) et son index, NULL si inconnue.
 */
static cJSON *scene_find(const char *name, int *index)
{
    if (!name || !name[0]) return NULL;
    char *js = action_groups_list_json();
    cJSON *d = js ? cJSON_Parse(js) : NULL;
    free(js);
    cJSON *g, *found = NULL;
    cJSON_ArrayForEach(g, cJSON_GetObjectItem(d, "groups")) {
        const char *n = cJSON_GetStringValue(cJSON_GetObjectItem(g, "name"));
        if (n && !strcasecmp(n, name)) {
            found = cJSON_Duplicate(g, true);
            if (index) *index = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(g, "index"));
            break;
        }
    }
    cJSON_Delete(d);
    return found;
}

static const char *ag_res_text(rules_res_t r)
{
    switch (r) {
    case RULES_RES_FULL:      return "Nombre maximal de scènes atteint (8)";
    case RULES_RES_NOT_FOUND: return "Scène introuvable";
    case RULES_RES_NO_MEM:    return "Mémoire insuffisante";
    case RULES_RES_IO:        return "Écriture en flash impossible";
    default:                  return "Scène invalide";
    }
}

/** Enregistre l'objet scene (index >= 0 : remplacement) ; renvoie la scene relue, masquee. */
static char *scene_store(cJSON *body, const char *name, int index, char *err, size_t err_len)
{
    if (index >= 0) cJSON_AddNumberToObject(body, "index", index);
    char *txt = cJSON_PrintUnformatted(body);
    if (!txt) { snprintf(err, err_len, "Mémoire insuffisante"); return NULL; }
    char rerr[96] = "";
    rules_res_t res = action_groups_save_json(txt, strlen(txt), rerr, sizeof(rerr));
    cJSON_free(txt);
    if (res != RULES_RES_OK) {
        snprintf(err, err_len, "%s%s%s", ag_res_text(res), rerr[0] ? " : " : "", rerr);
        return NULL;
    }
    cJSON *saved = scene_find(name, NULL);
    if (saved) {
        char *js = cJSON_PrintUnformatted(saved);
        cJSON_Delete(saved);
        js = mask_webhooks(js);
        saved = js ? cJSON_Parse(js) : NULL;
        free(js);
    }
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "saved", true);
    cJSON_AddItemToObject(doc, "scene", saved ? saved : cJSON_CreateNull());
    return finish(doc);
}

static char *tool_save_scene(const cJSON *args, char *err, size_t err_len)
{
    const cJSON *sc = cJSON_GetObjectItem(args, "scene");
    const char *nm = cJSON_GetStringValue(cJSON_GetObjectItem(sc, "name"));
    if (!cJSON_IsObject(sc) || !nm || !nm[0]) {
        snprintf(err, err_len, "'scene' doit être un objet avec un 'name'");
        return NULL;
    }
    const char *old = arg_str(args, "replace");
    // Modification : 'actions' absent garde celles du groupe
    const cJSON *acts = cJSON_GetObjectItem(sc, "actions");
    if ((acts || !old || !old[0]) &&
        (!cJSON_IsArray(acts) || cJSON_GetArraySize(acts) == 0 ||
         cJSON_GetArraySize(acts) > ACTION_GROUPS_MAX_ACTIONS)) {
        snprintf(err, err_len, "'actions' : de 1 à %d actions", ACTION_GROUPS_MAX_ACTIONS);
        return NULL;
    }
    int idx = -1, dup = -1;
    cJSON *cur = (old && old[0]) ? scene_find(old, &idx) : NULL;
    if (old && old[0] && !cur) { snprintf(err, err_len, "Scène '%s' à remplacer inconnue (voir list_scenes)", old); return NULL; }
    cJSON *other = scene_find(nm, &dup);
    cJSON_Delete(other);
    if (other && dup != idx) {
        cJSON_Delete(cur);
        snprintf(err, err_len, "Une scène '%s' existe : passer replace = \"%s\" pour la remplacer", nm, nm);
        return NULL;
    }
    cJSON *body = cJSON_Duplicate(sc, true);
    // Identite Matter et icone : jamais fixees par l'IA (gardees en remplacement)
    cJSON_DeleteItemFromObject(body, "index");
    cJSON_DeleteItemFromObject(body, "matterUid");
    cJSON_DeleteItemFromObject(body, "matterEp");
    cJSON_DeleteItemFromObject(body, "icon");
    if (cur) {
        const char *ic = cJSON_GetStringValue(cJSON_GetObjectItem(cur, "icon"));
        if (ic) cJSON_AddStringToObject(body, "icon", ic);
        // Champs non envoyes : ceux du groupe modifie (sinon couleur perdue, sortie de Matter)
        static const char *const KEEP[] = { "enabled", "color", "matter", "matterOff", "actions" };
        for (const char *k : KEEP) {
            const cJSON *v = cJSON_GetObjectItem(cur, k);
            if (v && !cJSON_HasObjectItem(body, k)) cJSON_AddItemToObject(body, k, cJSON_Duplicate(v, true));
        }
    }
    if (webhook_headers_walk(body, true)) {
        char *cj = cur ? cJSON_PrintUnformatted(cur) : NULL;
        bool ok = cj && webhook_headers_restore(body, cj);
        cJSON_free(cj);
        if (!ok) {
            cJSON_Delete(cur);
            cJSON_Delete(body);
            snprintf(err, err_len, "En-têtes de webhook masqués sans action de même méthode et URL dans la scène "
                     "remplacée : les en-têtes ne se saisissent que dans l'éditeur de la box");
            return NULL;
        }
    }
    cJSON_Delete(cur);
    if (acts && !thermo_actions_check(body, err, err_len)) { cJSON_Delete(body); return NULL; }
    ESP_LOGI(TAG, "%s : scene '%s' %s", mcp_caller_name(), nm, idx >= 0 ? "modifiee" : "creee");
    char *out = scene_store(body, nm, idx, err, err_len);
    cJSON_Delete(body);
    return out;
}

static char *tool_delete_scene(const cJSON *args, char *err, size_t err_len)
{
    const char *nm = arg_str(args, "name");
    int idx = -1;
    cJSON *cur = scene_find(nm, &idx);
    if (!cur) { snprintf(err, err_len, "Scène '%s' inconnue (voir list_scenes)", nm ? nm : ""); return NULL; }
    cJSON_Delete(cur);
    rules_res_t res = action_groups_remove(idx);
    if (res != RULES_RES_OK) { snprintf(err, err_len, "%s", ag_res_text(res)); return NULL; }
    ESP_LOGI(TAG, "%s : scene '%s' supprimee", mcp_caller_name(), nm);
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "deleted", true);
    cJSON_AddStringToObject(doc, "name", nm);
    return finish(doc);
}

static char *tool_enable_scene(const cJSON *args, char *err, size_t err_len)
{
    const char *nm = arg_str(args, "name");
    const cJSON *en = cJSON_GetObjectItem(args, "enabled");
    if (!cJSON_IsBool(en)) { snprintf(err, err_len, "'enabled' (booléen) requis"); return NULL; }
    int idx = -1;
    cJSON *cur = scene_find(nm, &idx);
    if (!cur) { snprintf(err, err_len, "Scène '%s' inconnue (voir list_scenes)", nm ? nm : ""); return NULL; }
    cJSON_ReplaceItemInObject(cur, "enabled", cJSON_CreateBool(cJSON_IsTrue(en)));
    cJSON_DeleteItemFromObject(cur, "index");
    char name[RULES_NAME_LEN];
    snprintf(name, sizeof(name), "%s", cJSON_GetStringValue(cJSON_GetObjectItem(cur, "name")));
    char *out = scene_store(cur, name, idx, err, err_len);
    cJSON_Delete(cur);
    return out;
}

// ----------------------------------------------------------------------------
// Avance (lot 4) : requetes Zigbee
// ----------------------------------------------------------------------------

/** Entier d'un argument : nombre JSON ou texte ("0x0102", "258"). */
static bool arg_uint(const cJSON *args, const char *key, long max, long *out)
{
    const cJSON *v = cJSON_GetObjectItem(args, key);
    long x;
    if (cJSON_IsNumber(v)) {
        x = (long)v->valuedouble;
    } else if (cJSON_IsString(v) && v->valuestring[0]) {
        char *end = NULL;
        x = strtol(v->valuestring, &end, 0);
        if (!end || *end) return false;
    } else {
        return false;
    }
    if (x < 0 || x > max) return false;
    *out = x;
    return true;
}

/** Code fabricant d'un attribut d'apres le template, 0 sinon. */
static uint16_t tmpl_mfr(uint64_t ieee, uint16_t cl, uint16_t at)
{
    const devdata_template_t *t = device_data_get_template(ieee);
    for (int i = 0; t && t->loaded && i < t->state_count; i++) {
        if (t->states[i].cluster == cl && t->states[i].attribute == at) return t->states[i].manufacturer_code;
    }
    return 0;
}

/** Appareil Zigbee, cluster, attribut, endpoint et code fabricant d'une requete. */
static bool zb_request_args(const cJSON *args, dev_ref_t *r, uint16_t *cl, uint16_t *at, uint8_t *ep,
                            uint16_t *mfr, char *err, size_t err_len)
{
    if (!resolve_device(args, r, err, err_len)) return false;
    if (!r->zb) { snprintf(err, err_len, "Requêtes Zigbee : appareil Zigbee uniquement"); return false; }
    if (!zigate_is_detected()) { snprintf(err, err_len, "Le coordinateur Zigbee ne répond pas"); return false; }
    long c, a, e = 0, m = -1;
    if (!arg_uint(args, "cluster", 0xFFFF, &c) || !arg_uint(args, "attribute", 0xFFFF, &a)) {
        snprintf(err, err_len, "'cluster' et 'attribute' requis (nombre ou \"0x0102\")");
        return false;
    }
    if (cJSON_GetObjectItem(args, "endpoint") && !arg_uint(args, "endpoint", 240, &e)) {
        snprintf(err, err_len, "'endpoint' invalide");
        return false;
    }
    if (cJSON_GetObjectItem(args, "manufacturer") && !arg_uint(args, "manufacturer", 0xFFFF, &m)) {
        snprintf(err, err_len, "'manufacturer' invalide");
        return false;
    }
    *cl = (uint16_t)c;
    *at = (uint16_t)a;
    *ep = e > 0 ? (uint8_t)e : zigate_device_cluster_ep(r->zb, *cl);
    if (!*ep) *ep = r->zb->endpoint ? r->zb->endpoint : 1;
    *mfr = m >= 0 ? (uint16_t)m : tmpl_mfr(r->ieee, *cl, *at);
    return true;
}

static char *tool_zb_read(const cJSON *args, char *err, size_t err_len)
{
    dev_ref_t r;
    uint16_t cl, at, mfr;
    uint8_t ep;
    if (!zb_request_args(args, &r, &cl, &at, &ep, &mfr, err, err_len)) return NULL;
    // Valeur rangee sous la cle propre a l'endpoint (voies 2 a 15) ou sous l'attribut
    uint16_t key = devdata_ep_key(at, ep);
    const devdata_attr_t *a = device_data_get_attr(r.ieee, cl, key);
    if (!a && key != at) { key = at; a = device_data_get_attr(r.ieee, cl, key); }
    char prev[DEVDATA_VALUE_LEN] = "";
    uint32_t prev_lu = 0;
    if (a) { strlcpy(prev, a->value, sizeof(prev)); prev_lu = a->last_update; }
    uint32_t t0 = esp_log_timestamp() / 1000;

    ESP_LOGI(TAG, "%s : lecture 0x%04X ep %u cluster 0x%04X attr 0x%04X mfr 0x%04X", mcp_caller_name(),
             r.zb->short_addr, (unsigned)ep, cl, at, mfr);
    esp_err_t e = zigate_read_attribute_mfr(r.zb->short_addr, ep, cl, at, mfr);
    if (e != ESP_OK) { snprintf(err, err_len, "Lecture refusée (%s)", esp_err_to_name(e)); return NULL; }

    // Reponse : jusqu'a 4 s (la tache HTTP attend ; la ZiGate est traitee ailleurs)
    bool fresh = false;
    for (int i = 0; i < 40 && !fresh; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        a = device_data_get_attr(r.ieee, cl, key);
        if (!a && key != at) a = device_data_get_attr(r.ieee, cl, at);
        fresh = a && a->last_update >= t0 && (prev_lu < t0 || a->last_update != prev_lu || strcmp(a->value, prev));
    }
    cJSON *doc = cJSON_CreateObject();
    char hx[8];
    snprintf(hx, sizeof(hx), "0x%04X", cl);
    cJSON_AddStringToObject(doc, "cluster", hx);
    snprintf(hx, sizeof(hx), "0x%04X", at);
    cJSON_AddStringToObject(doc, "attribute", hx);
    cJSON_AddNumberToObject(doc, "endpoint", ep);
    cJSON_AddBoolToObject(doc, "answered", fresh);
    if (a) {
        char txt[96];
        cJSON_AddStringToObject(doc, "rawHex", a->value);
        if (a->type) { snprintf(hx, sizeof(hx), "0x%02X", a->type); cJSON_AddStringToObject(doc, "zclType", hx); }
        device_data_format_value(cl, at, a->value, a->type ? a->type : 0x42, "", 1.0f, txt, sizeof(txt));
        cJSON_AddStringToObject(doc, "decoded", txt);
    }
    if (!fresh) cJSON_AddStringToObject(doc, "note", a ? "Pas de réponse en 4 s : dernière valeur connue. Appareil en veille, "
                                                         "attribut absent ou non pris en charge ?"
                                                       : "Pas de réponse en 4 s (appareil en veille, attribut absent ?)");
    return finish(doc);
}

static char *tool_zb_write(const cJSON *args, char *err, size_t err_len)
{
    dev_ref_t r;
    uint16_t cl, at, mfr;
    uint8_t ep;
    if (!zb_request_args(args, &r, &cl, &at, &ep, &mfr, err, err_len)) return NULL;
    long type;
    if (!arg_uint(args, "type", 0xFF, &type)) {
        snprintf(err, err_len, "'type' requis : type ZCL (0x10 booléen, 0x18 bitmap8, 0x20 uint8, 0x21 uint16, "
                 "0x29 int16, 0x30 enum8, 0x42 texte...) ou, pour le cluster 0xEF00, type de DP Tuya");
        return NULL;
    }
    char text[96];
    const cJSON *v = cJSON_GetObjectItem(args, "value");
    if (cJSON_IsNumber(v)) {
        double dv = v->valuedouble;
        if (type == 0x39) snprintf(text, sizeof(text), "%g", dv);
        else snprintf(text, sizeof(text), "%lld", (long long)(dv < 0 ? dv - 0.5 : dv + 0.5));
    } else if (cJSON_IsString(v)) {
        strlcpy(text, v->valuestring, sizeof(text));
    } else if (cJSON_IsBool(v)) {
        strlcpy(text, cJSON_IsTrue(v) ? "1" : "0", sizeof(text));
    } else {
        snprintf(err, err_len, "'value' requis");
        return NULL;
    }

    esp_err_t e;
    if (cl == 0xEF00) {
        // Datapoint Tuya : attribute = numero de DP, type = type de DP
        char *end;
        long long iv = strtoll(text, &end, 0);
        if (end == text || type > TUYA_DP_BITMAP) { snprintf(err, err_len, "Valeur ou type de DP Tuya invalide"); return NULL; }
        ESP_LOGI(TAG, "%s : Tuya DP%u type %ld = %lld sur 0x%04X", mcp_caller_name(), (unsigned)at, type, iv, r.zb->short_addr);
        e = zigate_tuya_dp_set(r.zb->short_addr, ep, (uint8_t)at, (uint8_t)type, (uint32_t)iv);
    } else {
        uint8_t buf[72];
        int n = zigate_zcl_encode((uint8_t)type, text, buf, sizeof(buf));
        if (n <= 0) { snprintf(err, err_len, "Valeur incompatible avec le type 0x%02lX", type); return NULL; }
        uint8_t kep = 0;
        uint16_t zat = device_data_resolve_key(r.ieee, cl, at, &kep);
        if (kep) ep = kep;
        ESP_LOGI(TAG, "%s : ecriture 0x%04X ep %u cluster 0x%04X attr 0x%04X type 0x%02lX = %s", mcp_caller_name(),
                 r.zb->short_addr, (unsigned)ep, cl, zat, type, text);
        e = zigate_write_attribute_mfr(r.zb->short_addr, ep, cl, zat, (uint8_t)type, buf, (uint16_t)n, mfr);
    }
    if (e != ESP_OK) { snprintf(err, err_len, "Écriture refusée (%s)", esp_err_to_name(e)); return NULL; }
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "sent", true);
    cJSON_AddNumberToObject(doc, "endpoint", ep);
    cJSON_AddStringToObject(doc, "value", text);
    cJSON_AddStringToObject(doc, "note", "Écriture envoyée. Relire l'attribut avec zigbee_read_attribute pour vérifier "
                            "que l'appareil l'a acceptée (certains refusent l'écriture ou l'ignorent).");
    return finish(doc);
}

// ----------------------------------------------------------------------------
// Avance (lot 4) : regles
// ----------------------------------------------------------------------------

static char *tool_rule_catalog(const cJSON *args, char *err, size_t err_len)
{
    char *js = rules_devices_json();
    if (!js) { snprintf(err, err_len, "Catalogue indisponible (mémoire)"); return NULL; }
    const char *q = arg_str(args, "device");
    if (!q || !q[0]) return js;
    dev_ref_t r;
    if (!resolve_device(args, &r, err, err_len)) { free(js); return NULL; }
    cJSON *all = cJSON_Parse(js);
    free(js);
    char id[20];
    snprintf(id, sizeof(id), "%016llX", (unsigned long long)r.ieee);
    cJSON *one = cJSON_DetachItemFromObject(all, id);
    cJSON_Delete(all);
    if (!one) { snprintf(err, err_len, "Appareil absent du catalogue des règles (pas de modèle ?)"); return NULL; }
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddItemToObject(doc, id, one);
    return finish(doc);
}

static const char *rules_res_text(rules_res_t r)
{
    switch (r) {
    case RULES_RES_NOT_FOUND: return "Règle inconnue";
    case RULES_RES_CONFLICT:  return "Une règle porte déjà ce nom";
    case RULES_RES_FULL:      return "Nombre maximal de règles atteint";
    case RULES_RES_NO_MEM:    return "Mémoire insuffisante";
    case RULES_RES_IO:        return "Écriture en flash impossible";
    default:                  return "Règle invalide";
    }
}

static char *tool_save_rule(const cJSON *args, char *err, size_t err_len)
{
    const cJSON *rule = cJSON_GetObjectItem(args, "rule");
    const cJSON *nm = cJSON_GetObjectItem(rule, "name");
    if (!cJSON_IsObject(rule) || !cJSON_IsString(nm) || !nm->valuestring[0]) {
        snprintf(err, err_len, "'rule' doit être un objet avec un 'name'");
        return NULL;
    }
    const char *old = arg_str(args, "replace");
    bool found = false;
    char *cur = rules_get_json(old && old[0] ? old : nm->valuestring, &found);
    if (old && old[0] && !found) { free(cur); snprintf(err, err_len, "Règle '%s' à remplacer inconnue", old); return NULL; }
    if (!(old && old[0]) && found) {
        free(cur);
        snprintf(err, err_len, "Une règle '%s' existe : passer replace = \"%s\" pour la remplacer", nm->valuestring, nm->valuestring);
        return NULL;
    }
    cJSON *body = cJSON_Duplicate(rule, true);
    // En-tetes masques (relus par list_rules) : repris de la regle remplacee
    if (body && webhook_headers_walk(body, true) &&
        !(old && old[0] && webhook_headers_restore(body, cur))) {
        free(cur);
        cJSON_Delete(body);
        snprintf(err, err_len, "En-têtes de webhook masqués sans action de même méthode et URL dans la règle "
                 "remplacée : les en-têtes ne se saisissent que dans l'éditeur de la box");
        return NULL;
    }
    free(cur);
    if (body && !thermo_actions_check(body, err, err_len)) { cJSON_Delete(body); return NULL; }
    if (old && old[0]) cJSON_AddStringToObject(body, "oldName", old);
    char *txt = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!txt) { snprintf(err, err_len, "Mémoire insuffisante"); return NULL; }
    char rerr[160] = "";
    rules_res_t res = (old && old[0]) ? rules_edit_json(txt, strlen(txt), rerr, sizeof(rerr))
                                      : rules_add_json(txt, strlen(txt), rerr, sizeof(rerr));
    cJSON_free(txt);
    if (res != RULES_RES_OK) {
        snprintf(err, err_len, "%s%s%s", rules_res_text(res), rerr[0] ? " : " : "", rerr);
        return NULL;
    }
    ESP_LOGI(TAG, "%s : regle '%s' %s", mcp_caller_name(), nm->valuestring, old && old[0] ? "modifiee" : "creee");
    char *saved = mask_webhooks(rules_get_json(nm->valuestring, &found));
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "saved", true);
    cJSON_AddItemToObject(doc, "rule", saved ? cJSON_Parse(saved) : cJSON_CreateNull());
    free(saved);
    return finish(doc);
}

static char *tool_delete_rule(const cJSON *args, char *err, size_t err_len)
{
    const char *nm = arg_str(args, "name");
    if (!nm || !nm[0]) { snprintf(err, err_len, "'name' requis"); return NULL; }
    rules_res_t res = rules_delete(nm);
    if (res != RULES_RES_OK) { snprintf(err, err_len, "%s", rules_res_text(res)); return NULL; }
    ESP_LOGI(TAG, "%s : regle '%s' supprimee", mcp_caller_name(), nm);
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "deleted", true);
    cJSON_AddStringToObject(doc, "name", nm);
    return finish(doc);
}

static char *tool_enable_rule(const cJSON *args, char *err, size_t err_len)
{
    const char *nm = arg_str(args, "name");
    const cJSON *en = cJSON_GetObjectItem(args, "enabled");
    if (!nm || !nm[0] || !cJSON_IsBool(en)) { snprintf(err, err_len, "'name' et 'enabled' requis"); return NULL; }
    rules_res_t res = rules_set_enabled(nm, cJSON_IsTrue(en));
    if (res != RULES_RES_OK) { snprintf(err, err_len, "%s", rules_res_text(res)); return NULL; }
    ESP_LOGI(TAG, "%s : regle '%s' %s", mcp_caller_name(), nm, cJSON_IsTrue(en) ? "activee" : "desactivee");
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddStringToObject(doc, "name", nm);
    cJSON_AddBoolToObject(doc, "enabled", cJSON_IsTrue(en));
    return finish(doc);
}

// ----------------------------------------------------------------------------
// Appareils IP : modeles (lecture) et creation (avance)
// ----------------------------------------------------------------------------

static char *tool_ip_models(const cJSON *args, char *err, size_t err_len)
{
    (void)args;
    return owned(ip_devices_models_json(), err, err_len, "Liste des modèles IP");
}

static char *tool_ip_model(const cJSON *args, char *err, size_t err_len)
{
    const char *k = arg_str(args, "key");
    if (!k || !k[0]) { snprintf(err, err_len, "'key' requis (voir get_ip_models)"); return NULL; }
    char *js = ip_devices_model_json(k);
    if (!js) snprintf(err, err_len, "Modèle '%s' inconnu (voir get_ip_models)", k);
    return js;
}

static char *tool_ip_fetch(const cJSON *args, char *err, size_t err_len)
{
    const char *ip = arg_str(args, "ip"), *path = arg_str(args, "path");
    long port = 80;
    if (cJSON_GetObjectItem(args, "port") && !arg_uint(args, "port", 65535, &port)) {
        snprintf(err, err_len, "'port' invalide");
        return NULL;
    }
    if (!ip || !path) { snprintf(err, err_len, "'ip' et 'path' requis"); return NULL; }
    ESP_LOGI(TAG, "%s : lecture de http://%s:%ld%s", mcp_caller_name(), ip, port, path);
    return ip_devices_fetch(ip, (uint16_t)port, path, NULL, arg_str(args, "user"), arg_str(args, "password"), err, err_len);
}

static char *tool_ip_save_model(const cJSON *args, char *err, size_t err_len)
{
    const char *k = arg_str(args, "key");
    const cJSON *m = cJSON_GetObjectItem(args, "model");
    if (!k || !cJSON_IsObject(m)) { snprintf(err, err_len, "'key' et 'model' (objet) requis"); return NULL; }
    char *txt = cJSON_PrintUnformatted(m);
    if (!txt) { snprintf(err, err_len, "Mémoire insuffisante"); return NULL; }
    char sum[320];
    esp_err_t e = ip_devices_save_model(k, txt, sum, sizeof(sum));
    cJSON_free(txt);
    if (e != ESP_OK) { snprintf(err, err_len, "%s", sum); return NULL; }
    ESP_LOGI(TAG, "%s : modele IP '%s' enregistre", mcp_caller_name(), k);
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddBoolToObject(doc, "saved", true);
    cJSON_AddStringToObject(doc, "summary", sum);
    cJSON_AddStringToObject(doc, "next", "Ajouter l'appareil avec add_ip_device (la détection doit reconnaître ce modèle), "
                            "puis vérifier ses valeurs avec get_device.");
    return finish(doc);
}

static char *tool_ip_add(const cJSON *args, char *err, size_t err_len)
{
    if (!ip_devices_enabled()) {
        snprintf(err, err_len, "Module Appareils IP désactivé (Appareils > IP)");
        return NULL;
    }
    const char *ip = arg_str(args, "ip");
    long port = 80, interval = 15;
    if (cJSON_GetObjectItem(args, "port") && !arg_uint(args, "port", 65535, &port)) { snprintf(err, err_len, "'port' invalide"); return NULL; }
    if (cJSON_GetObjectItem(args, "interval") && !arg_uint(args, "interval", 600, &interval)) { snprintf(err, err_len, "'interval' invalide"); return NULL; }
    if (!ip) { snprintf(err, err_len, "'ip' requis"); return NULL; }
    uint64_t ieee = 0;
    char e2[120] = "";
    esp_err_t e = ip_devices_add(ip, (uint16_t)port, arg_str(args, "model"), arg_str(args, "user"), arg_str(args, "password"),
                                 (int)interval, arg_str(args, "alias"), &ieee, e2, sizeof(e2));
    if (e != ESP_OK) { snprintf(err, err_len, "%s", e2[0] ? e2 : esp_err_to_name(e)); return NULL; }
    ESP_LOGI(TAG, "%s : appareil IP %s ajoute (%016llX)", mcp_caller_name(), ip, (unsigned long long)ieee);
    cJSON *doc = cJSON_CreateObject();
    char id[20];
    snprintf(id, sizeof(id), "%016llX", (unsigned long long)ieee);
    cJSON_AddBoolToObject(doc, "added", true);
    cJSON_AddStringToObject(doc, "id", id);
    cJSON_AddStringToObject(doc, "next", "Premier relevé dans quelques secondes : vérifier avec get_device.");
    return finish(doc);
}

// ----------------------------------------------------------------------------
// Table
// ----------------------------------------------------------------------------

#define NO_ARGS "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"
#define HISTORY_ARGS \
    "{\"type\":\"object\",\"properties\":{" \
    "\"granularity\":{\"type\":\"string\",\"enum\":[\"hour\",\"day\",\"week\",\"month\",\"year\"]," \
    "\"description\":\"Pas des valeurs (défaut day)\"}," \
    "\"from\":{\"type\":\"string\",\"description\":\"Premier jour AAAA-MM-JJ (défaut selon le pas : hier en heures, 30 jours, 12 semaines, 12 mois, 5 ans)\"}," \
    "\"to\":{\"type\":\"string\",\"description\":\"Dernier jour AAAA-MM-JJ (défaut aujourd'hui)\"}}," \
    "\"additionalProperties\":false}"

static const mcp_tool_t TOOLS[] = {
    { "get_system_status", "État de la box",
      "État général de la LiXee-Box : version, carte, heure locale, coordinateur Zigbee, accès distant, "
      "notifications non lues.",
      NO_ARGS, false, tool_system_status },
    { "list_devices", "Liste des appareils",
      "Tous les appareils (Zigbee, IP, LoRa) avec leur identifiant, nom, modèle, joignabilité et leurs "
      "valeurs courantes (état marche/arrêt, puissance, température...). Point de départ pour toute "
      "question sur un appareil. Pas les modules ni les paquets de la box (voir list_modules).",
      NO_ARGS, false, tool_list_devices },
    { "get_device", "Détail d'un appareil",
      "Détail d'un appareil : valeurs courantes, fabricant, qualité radio, actions disponibles.",
      "{\"type\":\"object\",\"properties\":{\"device\":{\"type\":\"string\","
      "\"description\":\"Identifiant (16 caractères hexadécimaux, voir list_devices) ou nom de l'appareil\"}},"
      "\"required\":[\"device\"],\"additionalProperties\":false}",
      false, tool_get_device },
    { "get_energy_now", "Électricité en ce moment",
      "Compteur Linky (ZLinky) en temps reel : puissance apparente, tension, tarif et prix en cours, "
      "couleur Tempo, et consommation / coût d'aujourd'hui, d'hier, du mois (thisMonth : cycle de "
      "facturation si un jour de relevé est réglé, sinon mois civil) et de l'année. wh : total compté par "
      "le Linky, sous-compteurs déjà compris (ne pas les ajouter) ; eur : coût de ce total, abonnement et "
      "taxes compris.",
      NO_ARGS, false, tool_energy_now },
    { "get_energy_history", "Historique d'énergie",
      "Consommation électrique archivée par heure, jour, semaine, mois ou année (index par tarif, "
      "sous-compteurs, production, gaz, eau, température et présence quand ils existent). Valeurs en Wh. "
      "Les séries de type index (HC, HP, Base...) sont données HORS sous-compteurs : leur consommation en "
      "est déjà retirée, au prorata des index, et figure à part (type submeter). Total du Linky = somme des "
      "séries index et submeter, comme dans get_energy_now : ce n'est pas un double comptage. La "
      "répartition HC / HP est donc approchée quand il y a des sous-compteurs. "
      "Les clés des périodes : 'AAAA-MM-JJ HH' (heure), 'AAAA-MM-JJ' (jour, et lundi de la semaine), "
      "'AAAA-MM' (mois), 'AAAA' (année). Limites : 31 jours en heures, 400 jours en jours ; "
      "la période renvoyée (from, to) peut donc être plus courte que celle demandée.",
      HISTORY_ARGS, false, tool_energy_history },
    { "get_plug_history", "Historique des prises",
      "Temps de fonctionnement des prises suivies (Config Énergie > Prises) par période : minutes "
      "allumées (m) et nombre de commutations (n) par clé de période, totaux, et nombre de périodes "
      "enregistrées (known). A rapprocher de get_energy_history pour relier consommation et prises.",
      HISTORY_ARGS, false, tool_plug_history },
    { "get_linky_meter", "Données du compteur Linky",
      "Toutes les valeurs lues sur le compteur Linky (index par période tarifaire, puissances, "
      "tensions, intensites, mode TIC...).",
      NO_ARGS, false, tool_linky },
    { "get_tariffs", "Tarifs de l'abonnement",
      "Abonnement électrique configuré et prix de chaque période tarifaire.",
      NO_ARGS, false, tool_tariffs },
    { "get_energy_advice", "Conseils d'économie",
      "Conseils et alertes d'économie d'énergie calculés par la box (veille, pics, Tempo, météo...). "
      "Abonnement (subscription) : plus fort appel au sens du Linky (peakVA, filtre de coupure du compteur, "
      "pas les pics de quelques secondes), pic instantané (instantVA, information seulement), seuil de "
      "coupure (cutVA = 1,3 x l'abonnement), verdict et palier conseillé.",
      NO_ARGS, false, tool_advice },
    { "get_load_shedding", "Délestage",
      "Délestage par paliers : état (en cours, paliers appliqués), charge vue par le compteur en % de son "
      "seuil de coupure (cutPercent ; le Linky coupe à 1,3 x l'abonnement tenu plusieurs minutes, "
      "cutVA), paliers dans l'ordre (prise, borne OCPP, routeur solaire, thermostats), déclenchement, "
      "rallumage, journal des délestages et bilan du mois (coupures évitées).",
      NO_ARGS, false, tool_load_shedding },
    { "set_load_shedding", "Régler le délestage",
      "Modifie le délestage (champs facultatifs) ou rallume tout (restoreNow). tiers remplace TOUTE la liste, "
      "dans l'ordre, du moins gênant au plus gênant : relire d'abord get_load_shedding et renvoyer la liste "
      "complète. Types : plug (ieee de list_devices, coupée), evse (id OCPP de get_ev_chargers, amps : courant "
      "réduit, 6 A minimum, 0 = charge suspendue), router (routeur solaire en pause), thermo (mode 1 = -1 °C, "
      "2 = -2 °C, 3 = hors-gel ; zones : uid de get_heating, vide = toutes). trigger : linky (recommandé : "
      "avant que le compteur coupe, à linkyPercent % de son seuil), meter (signal du compteur seulement), "
      "minute (moyenne 1 min >= anticipationPercent % de l'abonnement). Rallumage : un palier après "
      "restoreMinutes min sous restorePercent % de l'abonnement (0 = jamais). Résumer le changement à "
      "l'utilisateur avant de l'appliquer.",
      "{\"type\":\"object\",\"properties\":{"
      "\"trigger\":{\"type\":\"string\",\"enum\":[\"linky\",\"meter\",\"minute\"]},"
      "\"linkyPercent\":{\"type\":\"integer\",\"minimum\":50,\"maximum\":100},"
      "\"anticipationPercent\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100},"
      "\"restoreMinutes\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":240},"
      "\"restorePercent\":{\"type\":\"integer\",\"minimum\":10,\"maximum\":100},"
      "\"tiers\":{\"type\":\"array\",\"maxItems\":12,\"items\":{\"type\":\"object\",\"properties\":{"
        "\"type\":{\"type\":\"string\",\"enum\":[\"plug\",\"evse\",\"router\",\"thermo\"]},"
        "\"ieee\":{\"type\":\"string\"},\"id\":{\"type\":\"string\"},"
        "\"amps\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":80},"
        "\"mode\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":3},"
        "\"zones\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}},"
        "\"required\":[\"type\"]}},"
      "\"restoreNow\":{\"type\":\"boolean\",\"description\":\"Rallumer tout de suite\"}},"
      "\"additionalProperties\":false}",
      true, tool_set_load_shedding },
    { "get_solar_router", "Routeur solaire",
      "Routeur solaire tout ou rien : surplus mesuré, charges allumées sur le surplus par priorité "
      "(état, raison, temps de marche du jour), borne go-e chargée sur le surplus, réglages et appareils "
      "possibles (candidates).",
      NO_ARGS, false, tool_solar_router },
    { "set_solar_router", "Régler le routeur solaire",
      "Arrête le routeur (enabled: false) et/ou modifie ses réglages (config : mêmes champs que "
      "get_solar_router : margin, onDelay, offDelay, manualPause, dayEnd, charger {ieee, enabled}, loads "
      "[{ieee, name, power, minOn, minOff, from, to, goal, hc}] ; loads remplace toute la liste). Le routeur "
      "doit être actif : seul l'utilisateur l'active ou le réactive, depuis Système > Modules. Résumer le "
      "changement à l'utilisateur avant de l'appliquer.",
      "{\"type\":\"object\",\"properties\":{"
      "\"enabled\":{\"type\":\"boolean\"},"
      "\"config\":{\"type\":\"object\"}},\"additionalProperties\":false}",
      true, tool_set_solar_router },
    { "get_ev_chargers", "Bornes de recharge",
      "Bornes de recharge OCPP connectées à la box : état (libre, branchée, en charge, défaut), puissance, "
      "énergie de la session, courant max, approbation.",
      NO_ARGS, false, tool_ev_chargers },
    { "control_ev_charger", "Commander une borne",
      "Commande une borne OCPP (get_ev_chargers) : start (démarrer la charge), stop (arrêter), limit (courant "
      "max en A, amps). Le délestage peut réduire le courant en plus de cette limite.",
      "{\"type\":\"object\",\"properties\":{"
      "\"charger\":{\"type\":\"string\",\"description\":\"Identifiant OCPP ou nom de la borne\"},"
      "\"action\":{\"type\":\"string\",\"enum\":[\"start\",\"stop\",\"limit\"]},"
      "\"amps\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":80}},"
      "\"required\":[\"charger\",\"action\"],\"additionalProperties\":false}",
      true, tool_control_ev_charger },
    { "get_heating", "Chauffage",
      "Thermostats virtuels de la box : zones, température mesurée, consigne, mode et état de chauffe. uid : "
      "identifiant stable de la zone, à mettre dans l'action thermostat d'une règle ou d'une scène. idleTemp : au "
      "repos, la clim n'est pas éteinte, elle reste allumée et réglée sur cette température (absent : l'action "
      "Arrêt choisie s'applique, en général l'extinction).",
      NO_ARGS, false, tool_heating },
    { "list_rules", "Règles",
      "Règles d'automatisation définies sur la box et leur état.",
      NO_ARGS, false, tool_rules },
    { "list_scenes", "Groupes d'actions (scènes)",
      "Groupes d'actions de la box (appelés scènes dans ces outils) : nom, actions, couleur, état. Les créer, "
      "modifier, activer ou supprimer : save_scene, enable_scene, delete_scene (droit avancé).",
      NO_ARGS, false, tool_scenes },
    { "control_device", "Commander un appareil",
      "Commande un appareil : allumer (on), éteindre (off), basculer (toggle), ouvrir (open), fermer (close) "
      "ou arrêter (stop) un volet, position d'un volet (position, value = % d'ouverture, 100 = ouvert), "
      "niveau d'une lumière (level, value 0 à 100), ou une action nommée de get_device. Une commande par "
      "appareil : pour plusieurs volets, appeler l'outil pour chacun. La commande part sans attendre "
      "l'appareil ; relire son état avec get_device quelques secondes après.",
      "{\"type\":\"object\",\"properties\":{"
      "\"device\":{\"type\":\"string\",\"description\":\"Identifiant ou nom de l'appareil (list_devices)\"},"
      "\"action\":{\"type\":\"string\",\"description\":\"on, off, toggle, open, close, stop, position, level, "
      "ou nom d'une action de get_device\"},"
      "\"value\":{\"type\":\"number\",\"description\":\"Pour position et level : 0 à 100\"},"
      "\"way\":{\"type\":\"integer\",\"description\":\"Voie d'un appareil multi-voies (endpoint), facultatif\"}},"
      "\"required\":[\"device\",\"action\"],\"additionalProperties\":false}",
      true, tool_control_device },
    { "run_scene", "Lancer un groupe d'actions (scène)",
      "Lance un groupe d'actions (scène) défini sur la box, par son nom (list_scenes).",
      "{\"type\":\"object\",\"properties\":{\"scene\":{\"type\":\"string\","
      "\"description\":\"Nom du groupe d'actions\"}},\"required\":[\"scene\"],\"additionalProperties\":false}",
      true, tool_run_scene },
    { "list_variables", "Variables",
      "Variables virtuelles de la box (Config > Variables) : nom, type (switch interrupteur \"1\"/\"0\", number "
      "avec min/max/step/unit, list avec options, text, button), valeur, publication Matter/MQTT.",
      NO_ARGS, MCP_RIGHT_READ, tool_variables },
    { "set_variable", "Changer une variable",
      "Change une variable virtuelle (list_variables) : op \"set\" avec value (interrupteur on/off, nombre "
      "borné et arrondi au pas, choix exact d'une liste, texte), \"on\", \"off\", \"toggle\", \"inc\"/\"dec\" (d'un "
      "pas, ou de value), \"press\" (bouton). Les règles qui la surveillent se déclenchent, Matter et MQTT suivent.",
      "{\"type\":\"object\",\"properties\":{"
      "\"name\":{\"type\":\"string\",\"description\":\"Nom de la variable\"},"
      "\"op\":{\"type\":\"string\",\"enum\":[\"set\",\"on\",\"off\",\"toggle\",\"inc\",\"dec\",\"press\"]},"
      "\"value\":{\"type\":[\"string\",\"number\",\"boolean\"]}},"
      "\"required\":[\"name\"],\"additionalProperties\":false}",
      true, tool_set_variable },
    { "save_scene", "Créer ou modifier un groupe d'actions (scène)",
      "Crée un groupe d'actions, appelé ici scène (un bouton de la page Appareils, lancé aussi par run_scene ou "
      "une règle), ou modifie celui nommé dans 'replace' : les champs non envoyés sont gardés, mais "
      "'actions' remplace toute la liste (la lire avant avec list_scenes). Renommer : nouveau 'name', ancien nom "
      "dans 'replace', puis corriger les règles qui l'appellent par son nom. 8 scènes au plus, 10 actions par scène. Format (celui "
      "de list_scenes) : {\"name\", \"enabled\": true, \"color\": \"#0d6efd\" (bouton), \"matter\": false (publier "
      "comme interrupteur Matter), \"matterOff\": nom de la scène lancée à l'extinction (vide : bouton poussoir), "
      "\"actions\": [...]}. Actions : {\"type\":\"device\", IEEE, actionName (nom d'action de get_device), "
      "endpoint (0 = celui de l'action), value (actions à valeur : %, ou °C pour une consigne ; vide = valeur du modèle)} ; {\"type\":\"notification\", title, "
      "message} ; {\"type\":\"webhook\", method, url, headers, body} (variables {rule} = nom de la scène, {date} "
      "{time} {ts} ; les en-têtes relus valent \"(masqué)\" : les renvoyer tels quels garde ceux de la box) ; "
      "{\"type\":\"led\", mode (off, on, blink, breathe), color \"#RRGGBB\", brightness 0-100, period ms, duration s} "
      "(LED de la LiXee-Box Pro) ; {\"type\":\"variable\", var, op (set, on, off, toggle, inc, dec, press), value} "
      "(variable virtuelle) ; {\"type\":\"thermostat\", zone (uid de get_heating), actionName (nom de la zone), op (set, auto, "
      "on, off, frost, unfrost), value (consigne de 5 à 30 °C par pas de 0,5, ou {var:Nom}, pour set)} (thermostat virtuel). Une scène ne lance pas d'autre scène. L'icône se choisit dans l'éditeur de la box. "
      "Résumer la scène à l'utilisateur avant de l'enregistrer.",
      "{\"type\":\"object\",\"properties\":{"
      "\"scene\":{\"type\":\"object\",\"description\":\"Le groupe d'actions ; 'name' toujours requis\"},"
      "\"replace\":{\"type\":\"string\",\"description\":\"Nom de la scène existante à modifier (facultatif)\"}},"
      "\"required\":[\"scene\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_save_scene },
    { "delete_scene", "Supprimer un groupe d'actions (scène)",
      "Supprime définitivement un groupe d'actions (scène de list_scenes), et son interrupteur Matter s'il est publié. Demander "
      "confirmation à l'utilisateur avant.",
      "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"],"
      "\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_delete_scene },
    { "enable_scene", "Activer ou désactiver un groupe d'actions (scène)",
      "Active ou désactive un groupe d'actions (scène) sans le supprimer (désactivé : ni bouton, ni run_scene, ni règle).",
      "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"enabled\":{\"type\":\"boolean\"}},"
      "\"required\":[\"name\",\"enabled\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_enable_scene },
    { "set_heating", "Régler le chauffage",
      "Règle une zone des thermostats virtuels (get_heating) : consigne en °C, mode forcé (auto = suit la "
      "programmation, on = chauffe, off = arrêt), hors-gel. Une nouvelle consigne quitte le hors-gel tout de "
      "suite (dans une règle ou une scène, elle est gardée pour sa sortie). Réglage automatique selon l'heure, une "
      "température, un tarif... : action thermostat de save_rule.",
      "{\"type\":\"object\",\"properties\":{"
      "\"zone\":{\"type\":\"string\",\"description\":\"Nom ou numéro (id) de la zone\"},"
      "\"setpoint\":{\"type\":\"number\",\"minimum\":5,\"maximum\":30,\"description\":\"Consigne en °C\"},"
      "\"mode\":{\"type\":\"string\",\"enum\":[\"auto\",\"on\",\"off\"]},"
      "\"frost\":{\"type\":\"boolean\",\"description\":\"Hors-gel\"}},"
      "\"required\":[\"zone\"],\"additionalProperties\":false}",
      true, tool_set_heating },
    { "get_rule_catalog", "Éléments des règles",
      "Pour écrire une règle : appareils avec leurs états (cluster, attribut, unité, coefficient), leurs "
      "actions de modèle et leurs valeurs courantes. Dans ce catalogue le cluster est en hexadécimal "
      "(\"0006\") ; dans une règle il s'écrit en décimal (6). Filtrer avec 'device' sur une grande installation.",
      "{\"type\":\"object\",\"properties\":{\"device\":{\"type\":\"string\","
      "\"description\":\"Identifiant ou nom d'un appareil (facultatif)\"}},\"additionalProperties\":false}",
      MCP_RIGHT_READ, tool_rule_catalog },
    { "save_rule", "Créer ou modifier une règle",
      "Crée une règle d'automatisation, ou remplace la règle nommée dans 'replace'. Format (celui de list_rules) : "
      "{\"name\", \"enabled\": true, \"trigger\": {\"mode\":\"timer\"} (évaluée chaque minute) ou "
      "{\"mode\":\"event\",\"IEEE\",\"cluster\",\"attribute\"} (à chaque rapport de cet attribut) ou "
      "{\"mode\":\"var\",\"var\":\"Nom\"} (à chaque changement ou appui de la variable), "
      "\"conditions\": [...], \"actions\": [...] (si vraies), \"elseActions\": [...] (si fausses), "
      "\"duration\": secondes pendant lesquelles les conditions doivent rester vraies (0), \"repeat\": false "
      "(rejouer tant qu'elles restent vraies), \"cooldown\": secondes minimum entre deux exécutions, "
      "\"maxExecPerDay\": 0 (illimité)}. Chaque condition a \"logic\": \"AND\" ou \"OR\" (liaison avec la "
      "précédente, évaluée de gauche à droite) et un \"type\" : "
      "device {IEEE, cluster, attribute, operator (== != > >= < <=), value} (valeur dans l'unité affichée, "
      "coefficient du modèle appliqué, ou \"{var:Nom}\" : valeur d'une variable virtuelle, aussi pour energy et variable ; cluster et attribut en décimal, voir get_rule_catalog ; voie N ≥ 2 : "
      "attribute + N × 65536) ; device_compare {IEEE, cluster, attribute, operator, IEEE2, cluster2, attribute2} ; "
      "time {operator, value \"HH:MM\"} ; time_range {operator in|not_in, value \"22:00\", value2 \"06:00\"} ; "
      "sun {operator, value \"rise\" (lever) ou \"set\" (coucher), value2 décalage en minutes \"30\" ou \"-15\"} "
      "(calculé à la position de Système > Horloge) ; "
      "weekday {operator in|not_in, value \"1,2,3,4,5\" (1 lundi … 7 dimanche)} ; date {operator, value "
      "\"JJ/MM\" ou \"JJ/MM/AAAA\"} ; datetime {operator, value \"JJ/MM/AAAA HH:MM\"} ; day (jour du mois) ; "
      "month (1-12) ; variable {var (nom, list_variables), operator (== != ; < <= > >= pour un nombre), value "
      "(\"1\"/\"0\" interrupteur, nombre, choix, texte)} ; energy {metric, operator, value} avec metric : power_va, inj_va, phase1-3, voltage1-3, "
      "overload, tariff_price, tempo_today, tempo_tomorrow (1 bleu, 2 blanc, 3 rouge), tariff (texte du tarif), "
      "wh_today, eur_today, prod_today, wh_yesterday, eur_yesterday, wh_month, eur_month, wh_year, eur_year. "
      "Actions : {\"type\":\"device\", IEEE, actionName (nom d'action de get_device), endpoint (0 = celui de "
      "l'action), value (actions à valeur : %, ou °C pour une consigne ; vide = valeur du modèle)} ; {\"type\":\"notification\", title, message} ; "
      "{\"type\":\"actiongroup\", actionName (nom de scène)} ; {\"type\":\"variable\", var, op (set, on, off, toggle, "
      "inc, dec, press), value (variables {value}, {var:Nom}... admises)} ; {\"type\":\"write\", IEEE, cluster, attribute "
      "(décimal), zclType (type ZCL, ou type de DP Tuya si cluster 61184 = EF00), value (valeur brute, sans coefficient), "
      "endpoint (0 = auto), mfr (0)} : écrit un attribut (valeur réglable d'un appareil IP : cluster et attribut de "
      "get_rule_catalog, entrée \"w\") ; {\"type\":\"webhook\", method (GET, POST, PUT, PATCH, DELETE), "
      "url (http:// ou https://), headers (\"Nom: valeur\", une ligne par en-tête, facultatif), body (corps, "
      "facultatif)} : requête HTTP vers un autre service ; variables {rule} {date} {time} {ts} {value} {device} "
      "{threshold} {value_N} {device_N} remplacées (encodées dans l'URL, échappées dans un corps JSON) ; "
      "{\"type\":\"thermostat\", zone (uid de get_heating), actionName (nom de la zone), op (set = consigne, auto, on, off = "
      "mode, frost, unfrost = activer ou quitter le hors-gel), value (consigne de 5 à 30 °C par pas de 0,5, ou {var:Nom}, pour set)} : "
      "règle un thermostat virtuel ; pendant le hors-gel, la consigne est gardée pour sa sortie ; "
      "les en-têtes de webhook relus valent \"(masqué)\" : les renvoyer tels quels garde ceux de la box (même méthode et URL), "
      "ne jamais demander de jeton à l'utilisateur pour les y mettre. Vérifier une URL avec test_webhook. "
      "Résumer la règle à l'utilisateur avant de "
      "l'enregistrer.",
      "{\"type\":\"object\",\"properties\":{"
      "\"rule\":{\"type\":\"object\",\"description\":\"La règle complète\"},"
      "\"replace\":{\"type\":\"string\",\"description\":\"Nom de la règle existante à remplacer (facultatif)\"}},"
      "\"required\":[\"rule\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_save_rule },
    { "test_webhook", "Tester un webhook",
      "Envoie une requête HTTP depuis la box (celle d'une action webhook) et rend le résultat : statut HTTP, "
      "durée, erreur, début de la réponse. {rule} vaut \"test\". Les en-têtes masqués d'une règle ne sont pas "
      "disponibles ici. Demander l'accord de l'utilisateur avant d'appeler un service externe.",
      "{\"type\":\"object\",\"properties\":{"
      "\"method\":{\"type\":\"string\",\"enum\":[\"GET\",\"POST\",\"PUT\",\"PATCH\",\"DELETE\"]},"
      "\"url\":{\"type\":\"string\",\"description\":\"http:// ou https://\"},"
      "\"headers\":{\"type\":\"string\",\"description\":\"Nom: valeur, une ligne par en-tête (facultatif)\"},"
      "\"body\":{\"type\":\"string\",\"description\":\"Corps (facultatif)\"}},"
      "\"required\":[\"url\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_test_webhook },
    { "webhook_results", "Résultats des webhooks",
      "Derniers envois des actions webhook (règles, scènes, tests) : méthode, hôte, origine, statut HTTP, "
      "durée, erreur, début de la réponse (droit avancé). Jamais les en-têtes ni l'URL complète.",
      NO_ARGS, MCP_RIGHT_READ, tool_webhook_results },
    { "delete_rule", "Supprimer une règle",
      "Supprime définitivement une règle (list_rules). Demander confirmation à l'utilisateur avant.",
      "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"],"
      "\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_delete_rule },
    { "enable_rule", "Activer ou désactiver une règle",
      "Active ou désactive une règle sans la supprimer.",
      "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"enabled\":{\"type\":\"boolean\"}},"
      "\"required\":[\"name\",\"enabled\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_enable_rule },
    { "zigbee_read_attribute", "Lire un attribut Zigbee",
      "Envoie une lecture d'attribut ZCL à un appareil Zigbee et attend la réponse (4 s au plus). Les endpoints "
      "et clusters de l'appareil sont dans get_device. Exemple : sens du moteur d'un volet = cluster 0x0102, "
      "attribut 0x0017 (Mode, bit 0 = moteur inversé).",
      "{\"type\":\"object\",\"properties\":{"
      "\"device\":{\"type\":\"string\",\"description\":\"Identifiant ou nom\"},"
      "\"cluster\":{\"type\":\"string\",\"description\":\"Ex. 258 ou \\\"0x0102\\\"\"},"
      "\"attribute\":{\"type\":\"string\"},"
      "\"endpoint\":{\"type\":\"integer\",\"description\":\"Facultatif : endpoint qui porte le cluster\"},"
      "\"manufacturer\":{\"type\":\"string\",\"description\":\"Code fabricant d'un attribut propriétaire (facultatif)\"}},"
      "\"required\":[\"device\",\"cluster\",\"attribute\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_zb_read },
    { "zigbee_write_attribute", "Écrire un attribut Zigbee",
      "Écrit un attribut ZCL sur un appareil Zigbee (réglage du fabricant, sens du moteur d'un volet...). "
      "type : type ZCL de l'attribut (0x10 booléen, 0x18 bitmap8, 0x20 uint8, 0x21 uint16, 0x29 int16, "
      "0x30 enum8, 0x42 texte). Cluster 0xEF00 (Tuya) : attribute = numéro de DP, type = type de DP (1 bool, "
      "2 valeur, 4 enum). Lire l'attribut avant (zigbee_read_attribute) pour ne changer que ce qui est voulu, "
      "et après pour vérifier. Exemple : inverser le moteur d'un volet = cluster 0x0102, attribut 0x0017, "
      "type 0x18, valeur actuelle avec le bit 0 basculé.",
      "{\"type\":\"object\",\"properties\":{"
      "\"device\":{\"type\":\"string\"},"
      "\"cluster\":{\"type\":\"string\"},"
      "\"attribute\":{\"type\":\"string\"},"
      "\"type\":{\"type\":\"string\",\"description\":\"Type ZCL, ex. \\\"0x18\\\"\"},"
      "\"value\":{\"type\":\"string\",\"description\":\"Valeur (nombre ou texte), ex. \\\"1\\\"\"},"
      "\"endpoint\":{\"type\":\"integer\"},"
      "\"manufacturer\":{\"type\":\"string\"}},"
      "\"required\":[\"device\",\"cluster\",\"attribute\",\"type\",\"value\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_zb_write },
    { "get_ip_models", "Modèles d'appareils IP",
      "Modèles d'appareils IP connus de la box (Shelly, Tasmota, go-e... et modèles personnels).",
      NO_ARGS, MCP_RIGHT_READ, tool_ip_models },
    { "get_ip_model", "Détail d'un modèle IP",
      "Définition complète d'un modèle d'appareil IP : sert d'exemple pour en écrire un nouveau (save_ip_model).",
      "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\"}},\"required\":[\"key\"],"
      "\"additionalProperties\":false}",
      MCP_RIGHT_READ, tool_ip_model },
    { "fetch_ip_device_api", "Lire l'API d'un appareil IP",
      "Lit une URL JSON d'un appareil du réseau local (GET, 8 Ko au plus) pour découvrir son API avant d'écrire "
      "un modèle. Ex. go-e : /api/status?filter=sse,fna,car,nrg ; Shelly : /shelly ; Tasmota : /cm?cmnd=Status%200. "
      "Utiliser les filtres de l'API quand la réponse complète est trop grosse.",
      "{\"type\":\"object\",\"properties\":{"
      "\"ip\":{\"type\":\"string\",\"description\":\"Adresse du réseau local\"},"
      "\"path\":{\"type\":\"string\",\"description\":\"Chemin, commence par /\"},"
      "\"port\":{\"type\":\"integer\"},"
      "\"user\":{\"type\":\"string\",\"description\":\"Identifiant Basic (facultatif)\"},"
      "\"password\":{\"type\":\"string\"}},"
      "\"required\":[\"ip\",\"path\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_ip_fetch },
    { "save_ip_model", "Créer un modèle d'appareil IP",
      "Crée ou remplace un modèle personnel d'appareil IP (fichier tpu/ip.json, jamais écrasé par les mises à jour). "
      "Même format que get_ip_model : {\"http\": {label, vendor, auth (none|basic|digest|tasmota), poll [URL relevées], "
      "detect [{url, path} : chemins qui doivent exister pour reconnaître l'appareil], mac {url, path} ou, sans MAC "
      "dans l'API, serial {url, path} (numéro de série), name {url, path}}, \"status\": [{name (49 car. max), "
      "cluster (hexa), attribut (décimal), json (chemin : a.b[0].c, * = tout enfant), json_sub (facultatif : second chemin de la même réponse, "
      "valeur soustraite de celle de json, ex. puissance nette ; incompatible avec set), default (valeur si le chemin manque), offset (ajouté à la valeur lue, avant "
      "scale), scale (multiplicateur avant rangement), coefficient (affichage), unit, type (numeric|float), visible: 1, map {texte: nombre}, "
      "matter: 0 pour une valeur qui n'est pas une mesure (prévision) et ne doit pas aller au pont Matter, "
      "et pour une valeur réglable : writable: true et set (URL avec {value}, valeur de l'appareil)}], "
      "\"action\": [{name, command, endpoint: 1, value, http (URL ; {value} y est remplacé par la valeur demandée)}]}. "
      "Clusters à utiliser pour que la box reconnaisse les mesures : 0006/0 marche-arrêt (booléen), 0B04/1291 "
      "puissance W, 0B04/1285 tension (scale 10, coefficient 0.1), 0B04/1288 courant (scale 1000, coefficient "
      "0.001), 0702/0 index Wh (historique, sous-compteurs), 0402/0 température (scale 100, coefficient 0.01) ; "
      "autres valeurs : cluster FF10, attributs 0, 1, 2... Commandes : 146 marche-arrêt (value 1 ON, 0 OFF, "
      "2 TOGGLE : utilisées par les règles, le délestage et Matter), 500 action à valeur ({value}), 501+ autres "
      "actions. Limites : 16 mesures, 8 actions, URL de 111 caractères. Lire l'API avec fetch_ip_device_api "
      "avant, et résumer le modèle à l'utilisateur avant de l'enregistrer.",
      "{\"type\":\"object\",\"properties\":{"
      "\"key\":{\"type\":\"string\",\"description\":\"Nom du modèle : lettres, chiffres, - _ . (31 max)\"},"
      "\"model\":{\"type\":\"object\",\"description\":\"Définition {http, status, action}\"}},"
      "\"required\":[\"key\",\"model\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_ip_save_model },
    { "add_ip_device", "Ajouter un appareil IP",
      "Ajoute un appareil IP du réseau local : la box le détecte parmi ses modèles (ou 'model' force le modèle), "
      "puis le relève périodiquement. Le module Appareils IP doit être activé.",
      "{\"type\":\"object\",\"properties\":{"
      "\"ip\":{\"type\":\"string\"},\"port\":{\"type\":\"integer\"},"
      "\"model\":{\"type\":\"string\",\"description\":\"Facultatif : clé du modèle\"},"
      "\"alias\":{\"type\":\"string\",\"description\":\"Nom affiché (facultatif)\"},"
      "\"interval\":{\"type\":\"integer\",\"description\":\"Relevé en secondes (5 à 600, 15 par défaut)\"},"
      "\"user\":{\"type\":\"string\"},\"password\":{\"type\":\"string\"}},"
      "\"required\":[\"ip\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_ip_add },
    { "list_modules", "Modules et paquets",
      "Réponse à « quels modules sont installés ? » : modules de la box (actifs ou non) et paquets "
      "(Météo, Freebox, EcoWatt...), installés et disponibles au catalogue LiXee (signé). "
      "Un paquet ajoute des appareils et des mesures (météo, qualité de l'air et pollens, intensité carbone, "
      "EcoWatt, Freebox...) utilisables dans les règles, l'historique, MQTT et Matter. À consulter quand "
      "une règle demandée a besoin d'une donnée qu'aucun appareil ne fournit, pour proposer le paquet.",
      NO_ARGS, MCP_RIGHT_READ, tool_list_modules },
    { "install_package", "Installer un paquet",
      "Installe ou met à jour un paquet du catalogue LiXee (voir list_modules) et renvoie les appareils créés. "
      "Active le module Appareils IP s'il le faut. Refusé pour un paquet qui demande une clé (installation et mise à jour) : "
      "l'utilisateur s'en charge depuis Système > Modules. Avant l'appel, dire à l'utilisateur ce que "
      "le paquet apporte et quels sites Internet il contacte (permissions).",
      "{\"type\":\"object\",\"properties\":{"
      "\"id\":{\"type\":\"string\",\"description\":\"Identifiant du paquet (list_modules)\"},"
      "\"settings\":{\"type\":\"object\",\"description\":\"Réglages du paquet par clé "
      "(ex. lat, lon en degrés décimaux) ; inutile pour une mise à jour\"}},"
      "\"required\":[\"id\"],\"additionalProperties\":false}",
      MCP_RIGHT_ADMIN, tool_install_package },
    { "get_notifications", "Notifications",
      "Dernières notifications et alertes de la box, plus récentes d'abord.",
      "{\"type\":\"object\",\"properties\":{\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":50,"
      "\"description\":\"Nombre de notifications (défaut 20)\"}},\"additionalProperties\":false}",
      false, tool_notifications },
};

const mcp_tool_t *mcp_tools(int *count)
{
    *count = (int)(sizeof(TOOLS) / sizeof(TOOLS[0]));
    return TOOLS;
}
