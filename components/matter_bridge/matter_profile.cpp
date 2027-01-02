// ============================================================================
// Profil Matter d'un appareil - voir matter_profile.h
// ============================================================================

#include "matter_profile.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "MATTER_PROFILE";

// Numeros de commande des templates (zigate_actions.h)
#define CMD_ONOFF          146
#define CMD_COVER          250
#define CMD_COVER_POS      251
#define CMD_COVER_POS_INV  252
#define CMD_TUYA_BOOL      300
#define CMD_HVAC_MODE      310
#define CMD_HVAC_SP_BOTH   311
#define CMD_HVAC_FAN       312
#define CMD_HVAC_COOL_SP   314
#define CMD_HVAC_HEAT_SP   315

// ----------------------------------------------------------------------------
// Outils
// ----------------------------------------------------------------------------

static bool icontains(const char *s, const char *needle)
{
    if (!s || !needle) return false;
    size_t n = strlen(needle);
    for (; *s; s++) {
        if (strncasecmp(s, needle, n) == 0) return true;
    }
    return false;
}

static bool ieq(const char *a, const char *b) { return a && b && strcasecmp(a, b) == 0; }

// "°C" (UTF-8 ou Latin-1 selon l'editeur du template) : se termine par 'C',
// precede d'un octet non ASCII
static bool unit_is_celsius(const char *u)
{
    size_t n = u ? strlen(u) : 0;
    return n >= 2 && n <= 4 && u[n - 1] == 'C' && (unsigned char)u[n - 2] >= 0x80;
}

// Facteur de l'unite du template vers l'unite de base de la cible
static float unit_factor(const char *u)
{
    if (!u || !u[0]) return 1.0f;
    if (!strcmp(u, "mA") || !strcmp(u, "mV") || !strcmp(u, "mW")) return 0.001f;
    if (!strcmp(u, "kW") || !strcmp(u, "kVA") || !strcmp(u, "kWh") || !strcmp(u, "kV")) return 1000.0f;
    if (!strcmp(u, "kPa")) return 10.0f;     // -> hPa
    return 1.0f;
}

static bool unit_is_energy(const char *u)
{
    return !u || !u[0] || !strcmp(u, "Wh") || !strcmp(u, "kWh");
}

static bool is_onoff_action(const devdata_template_action_t *a)
{
    return a->command == CMD_ONOFF || a->command == CMD_TUYA_BOOL;
}

// Coefficient a utiliser : celui du template, sauf coefficient neutre sur un
// attribut ZCL standard dont l'echelle est fixee par la norme (un template
// qui n'indique pas 0.01 pour 0402 affiche la valeur brute, mais la valeur
// Matter doit rester juste).
static float spec_scale(uint16_t cluster, uint16_t attr, float coef)
{
    if (coef != 1.0f && coef != 0.0f) return coef;
    switch (cluster) {
    case 0x0402: case 0x0405: return 0.01f;
    case 0x0201: return (attr == 0x0000 || attr == 0x0011 || attr == 0x0012) ? 0.01f : 1.0f;
    case 0x0001: return attr == 0x0020 ? 0.1f : (attr == 0x0021 ? 0.5f : 1.0f);
    default: return coef == 0.0f ? 1.0f : coef;
    }
}

// ----------------------------------------------------------------------------
// Classification d'un etat
// ----------------------------------------------------------------------------

typedef struct {
    uint8_t  target;
    bool     invert;
    uint16_t energy_attr;
    uint8_t  phase;
} cls_t;

static bool name_is_setpoint(const char *n)
{
    return icontains(n, "setpoint") || icontains(n, "consigne");
}

static bool name_is_cooling(const char *n)
{
    return icontains(n, "cool") || icontains(n, "froid");
}

static bool name_is_export(const char *n)
{
    return icontains(n, "reverse") || icontains(n, "inject") || icontains(n, "export") ||
           icontains(n, "produc");
}

// Clusters standard : liaison par attribut. *handled = true si le cluster est
// connu (ses autres attributs ne sont alors pas exposes).
static cls_t classify_standard(const devdata_template_state_t *s, bool has_onoff_action,
                               bool zlinky, matter_meter_role_t role, bool *handled)
{
    cls_t c = {};
    *handled = true;
    const uint16_t a = s->attribute;
    const char *dc = s->mqtt_device_class;

    switch (s->cluster) {
    case 0x0006:
        if (a == 0x0000) c.target = has_onoff_action ? ML_ONOFF : ML_SWITCH_PRESS;
        break;
    case 0x0402: if (a == 0x0000) c.target = ML_TEMPERATURE; break;
    case 0x0405: if (a == 0x0000) c.target = ML_HUMIDITY; break;
    case 0x0403: if (a == 0x0000) c.target = ML_PRESSURE; break;
    case 0x0400: if (a == 0x0000) c.target = ML_ILLUMINANCE_ZCL; break;
    case 0x0406: if (a == 0x0000) c.target = ML_OCCUPANCY; break;
    case 0x0500:
        // ZoneStatus, bit 0 (alarme 1) : sens selon la classe de l'etat
        if (a != 0x0002) break;
        if (ieq(dc, "moisture") || icontains(s->name, "leak") || icontains(s->name, "fuite")) {
            c.target = ML_LEAK;
        } else if (ieq(dc, "motion") || ieq(dc, "occupancy") || ieq(dc, "presence")) {
            c.target = ML_OCCUPANCY;
        } else if (!dc[0] || ieq(dc, "door") || ieq(dc, "window") || ieq(dc, "opening") ||
                   ieq(dc, "garage_door")) {
            c.target = ML_CONTACT;
            c.invert = true;
        }
        break;
    case 0x000F: if (a == 0x0055) c.target = ML_CONTACT; break;
    case 0x0012: if (a == 0x0055) c.target = ML_SWITCH_MULTI; break;
    case 0x0000: if (a == 0x8000) c.target = ML_SWITCH_MULTI; break;   // multi-clic Aqara
    case 0x0001:
        if (a == 0x0020) c.target = ML_BAT_VOLTAGE;
        else if (a == 0x0021) c.target = ML_BAT_PERCENT;
        break;
    case 0x0102: if (a == 0x0008) c.target = ML_COVER_LIFT; break;
    case 0x0201:
        if (a == 0x0000) c.target = ML_TH_LOCAL_TEMP;
        else if (a == 0x0011) c.target = ML_TH_COOL_SP;
        else if (a == 0x0012) c.target = ML_TH_HEAT_SP;
        else if (a == 0x001C) c.target = ML_TH_SYSTEM_MODE;
        else if (a == 0x0029) c.target = ML_TH_RUNNING;
        break;
    case 0x0202: if (a == 0x0000) c.target = ML_FAN_MODE; break;
    case 0x0702:
        if (a == 0x0000 || (a >= 0x0100 && a <= 0x0112 && !(a & 1))) {
            // Index : le role de la configuration Energie prime sur le template
            // (un ZiPulses declare en eau peut compter de l'electricite)
            bool elec = (role == MATTER_METER_ELECTRIC) ||
                        (role == MATTER_METER_AUTO && unit_is_energy(s->unit) &&
                         !ieq(dc, "water") && !ieq(dc, "gas"));
            if (elec) {
                c.target = ML_EL_ENERGY;
                c.energy_attr = a;
            }
        } else if (a == 0x0400) {
            c.target = ML_EL_ACTIVE_POWER;
        }
        break;
    case 0x0B04: {
        // Phases A, B, C : attributs 05xx, 09xx, 0Axx. Matter n'a qu'une
        // tension / un courant par endpoint : celui de la premiere phase qui
        // a une tension (Shelly Pro 3EM branche sur la seule phase C...)
        const uint8_t ph = (a >> 8) == 0x05 ? 1 : (a >> 8) == 0x09 ? 2 : (a >> 8) == 0x0A ? 3 : 0;
        const uint8_t lo = a & 0xFF;
        if (ph && lo == 0x05) { c.target = ML_EL_VOLTAGE; c.phase = ph; }
        else if (ph && lo == 0x08) { c.target = ML_EL_CURRENT; c.phase = ph; }
        // ZLinky : 0x050B est CCASN (courbe de charge moyenne), pas une puissance
        else if (ph && lo == 0x0B && !zlinky) { c.target = ML_EL_ACTIVE_POWER; c.phase = ph; }
        else if (a == 0x050F) c.target = ML_EL_APPARENT_POWER;
        else if (a == 0x0306) c.target = ML_EL_TOTAL_APPARENT;
        else if (a == 0x0510) c.target = ML_EL_POWER_FACTOR;
        else if (a == 0x0304 && !zlinky) c.target = ML_EL_TOTAL_ACTIVE;
        break;
    }
    // Concentrations en ug/m3 (clusters Matter, PM2.5 aussi en ZCL) et
    // qualite de l'air (enum Matter)
    case 0x042A: if (a == 0x0000) c.target = ML_PM25; break;
    case 0x042D: if (a == 0x0000) c.target = ML_PM10; break;
    case 0x0413: if (a == 0x0000) c.target = ML_NO2; break;
    case 0x0415: if (a == 0x0000) c.target = ML_O3; break;
    case 0x005B:        // unite "EAQI" : indice europeen, sinon enum Matter
        if (a == 0x0000) c.target = ieq(s->unit, "EAQI") ? ML_AIR_EAQI : ML_AIR_QUALITY;
        break;
    case 0x00A0:        // Electrical Grid Conditions : CurrentConditions, en gCO2/kWh
        if (a == 0x0001) c.target = ML_GRID_CARBON;
        break;
    case 0x0B01:        // Meter Identification (ZLinky)
    case 0xFF66:        // TIC du ZLinky : pas d'equivalent Matter
        break;
    default:
        *handled = false;
        break;
    }
    return c;
}

// Clusters fabricant et Analog Input : liaison par classe, unite ou nom
static cls_t classify_generic(const devdata_template_state_t *s)
{
    cls_t c = {};
    const char *dc = s->mqtt_device_class;
    const char *u = s->unit;
    const char *n = s->name;

    if (ieq(dc, "temperature") || (!dc[0] && unit_is_celsius(u))) {
        if (name_is_setpoint(n)) c.target = name_is_cooling(n) ? ML_TH_COOL_SP : ML_TH_HEAT_SP;
        else if (icontains(n, "local")) c.target = ML_TH_LOCAL_TEMP;
        else c.target = ML_TEMPERATURE;
    } else if (ieq(dc, "humidity")) {
        c.target = ML_HUMIDITY;
    } else if (ieq(dc, "pressure") || (!dc[0] && (!strcmp(u, "hPa") || !strcmp(u, "kPa")))) {
        c.target = ML_PRESSURE;
    } else if (ieq(dc, "illuminance") || (!dc[0] && (ieq(u, "lux") || ieq(u, "lx")))) {
        c.target = ML_ILLUMINANCE;
    } else if (ieq(dc, "occupancy") || ieq(dc, "motion") || ieq(dc, "presence") ||
               (!dc[0] && !u[0] && (icontains(n, "presence") || icontains(n, "occupancy")))) {
        c.target = ML_OCCUPANCY;
    } else if (ieq(dc, "moisture")) {
        c.target = ML_LEAK;
    } else if (ieq(dc, "door") || ieq(dc, "window") || ieq(dc, "garage_door")) {
        c.target = ML_CONTACT;
    } else if (ieq(dc, "battery")) {
        c.target = ML_BAT_PERCENT;
    } else if (ieq(dc, "voltage") || (!dc[0] && (!strcmp(u, "V") || !strcmp(u, "mV")))) {
        c.target = ML_EL_VOLTAGE;
    } else if (ieq(dc, "current") || (!dc[0] && (!strcmp(u, "A") || !strcmp(u, "mA")))) {
        c.target = ML_EL_CURRENT;
    } else if (ieq(dc, "power") || (!dc[0] && (!strcmp(u, "W") || !strcmp(u, "kW")))) {
        c.target = ML_EL_ACTIVE_POWER;
    } else if (ieq(dc, "apparent_power") || (!dc[0] && (!strcmp(u, "VA") || !strcmp(u, "kVA")))) {
        c.target = ML_EL_APPARENT_POWER;
    } else if (ieq(dc, "power_factor")) {
        c.target = ML_EL_POWER_FACTOR;
    } else if ((ieq(dc, "energy") || (!dc[0] && (!strcmp(u, "Wh") || !strcmp(u, "kWh")))) &&
               !name_is_export(n)) {
        c.target = ML_EL_ENERGY;
        c.energy_attr = 0x0000;
    }

    // Etat inscriptible : un reglage (calibration, seuil, temporisation...),
    // sauf une consigne de thermostat
    if (s->writable && c.target != ML_TH_HEAT_SP && c.target != ML_TH_COOL_SP) c.target = ML_NONE;
    return c;
}

// ----------------------------------------------------------------------------
// Actions du template
// ----------------------------------------------------------------------------

static void set_cmd(matter_cmd_t *cmd, const devdata_template_action_t *a)
{
    if (cmd->valid) return;     // premiere action retenue (appareil multi-voies : voie 1)
    cmd->valid = true;
    cmd->command = a->command;
    cmd->endpoint = a->endpoint;
    cmd->value = a->value;
    cmd->cluster = a->cluster;
    cmd->mfr = a->manufacturer_code;
}

// Endpoint Zigbee d'une ligne d'etat : 0 = endpoint de l'appareil (pas de
// champ "endpoint", ou endpoint 1), 2..15 sinon (voir devdata_ep_key)
static uint8_t state_ep(const devdata_template_state_t *s)
{
    return (s->endpoint >= 2 && s->endpoint <= 15 && s->attribute >= 0x2000) ? s->endpoint : 0;
}

// Interrupteur Tuya : datapoint EF00 que le template commande en marche ET en
// arret (commande 300, dont le champ "endpoint" est le numero du DP)
static bool is_tuya_switch(const devdata_template_t *t, const devdata_template_state_t *s)
{
    if (s->cluster != 0xEF00) return false;
    bool on = false, off = false;
    for (int i = 0; i < t->action_count; i++) {
        const devdata_template_action_t *a = &t->actions[i];
        if (a->command != CMD_TUYA_BOOL || a->endpoint != s->attribute) continue;
        if (a->value == 1) on = true;
        else if (a->value == 0) off = true;
    }
    return on && off;
}

// Voie d'une ligne d'etat : son endpoint Zigbee, ou le numero du DP pour un
// interrupteur Tuya (tous ses DP arrivent par l'endpoint 1). Meme regle que
// action_ep() : DP 1, ou hors 2..15 = endpoint principal.
static uint8_t state_way(const devdata_template_t *t, const devdata_template_state_t *s)
{
    if (is_tuya_switch(t, s)) return (s->attribute >= 2 && s->attribute <= 15) ? (uint8_t)s->attribute : 0;
    return state_ep(s);
}

static uint8_t action_ep(const devdata_template_action_t *a)
{
    return (a->endpoint >= 2 && a->endpoint <= 15) ? a->endpoint : 0;
}

// Ligne (etat ou action) d'endpoint 'ep' retenue pour l'endpoint Matter
// construit : way = voie exposee seule (endpoint Zigbee), 0 = endpoint
// principal, sans les voies exposees a part (bits de 'ways')
static bool keep_ep(uint8_t ep, uint8_t way, uint16_t ways)
{
    return way ? ep == way : !(ep && (ways & (1u << ep)));
}

static void scan_actions(const devdata_template_t *t, matter_profile_t *p, uint8_t way, uint16_t ways)
{
    for (int i = 0; i < t->action_count; i++) {
        const devdata_template_action_t *a = &t->actions[i];
        if (!keep_ep(action_ep(a), way, ways)) continue;
        switch (a->command) {
        case CMD_ONOFF:
        case CMD_TUYA_BOOL:
            if (a->value == 1) set_cmd(&p->on, a);
            else if (a->value == 0) set_cmd(&p->off, a);
            break;
        case CMD_COVER: {
            // Valeurs propres a chaque template (TS130F : 1 = monter) : le nom fait foi
            const char *n = a->name;
            if (icontains(n, "stop")) set_cmd(&p->cover_stop, a);
            else if (icontains(n, "up") || icontains(n, "ouvr") || icontains(n, "mont") ||
                     icontains(n, "open")) set_cmd(&p->cover_up, a);
            else if (icontains(n, "down") || icontains(n, "ferm") || icontains(n, "desc") ||
                     icontains(n, "clos")) set_cmd(&p->cover_down, a);
            break;
        }
        case CMD_COVER_POS:
        case CMD_COVER_POS_INV:
            set_cmd(&p->cover_pos, a);
            p->cover_inverted = (a->command == CMD_COVER_POS_INV);
            break;
        case CMD_HVAC_MODE:    set_cmd(&p->sys_mode, a); break;
        case CMD_HVAC_SP_BOTH: set_cmd(&p->both_sp, a); break;
        case CMD_HVAC_COOL_SP: set_cmd(&p->cool_sp, a); break;
        case CMD_HVAC_HEAT_SP: set_cmd(&p->heat_sp, a); break;
        case CMD_HVAC_FAN:     set_cmd(&p->fan_mode, a); break;
        default: break;
        }
    }
}

// ----------------------------------------------------------------------------
// Construction
// ----------------------------------------------------------------------------

static uint32_t cap_of(uint8_t target)
{
    switch (target) {
    case ML_ONOFF:             return MCAP_ONOFF;
    case ML_TEMPERATURE:       return MCAP_TEMPERATURE;
    case ML_HUMIDITY:          return MCAP_HUMIDITY;
    case ML_PRESSURE:          return MCAP_PRESSURE;
    case ML_ILLUMINANCE:
    case ML_ILLUMINANCE_ZCL:   return MCAP_ILLUMINANCE;
    case ML_OCCUPANCY:         return MCAP_OCCUPANCY;
    case ML_CONTACT:           return MCAP_CONTACT;
    case ML_LEAK:              return MCAP_LEAK;
    case ML_BAT_PERCENT:
    case ML_BAT_VOLTAGE:       return MCAP_BATTERY;
    case ML_COVER_LIFT:        return MCAP_COVER;
    case ML_TH_LOCAL_TEMP:
    case ML_TH_HEAT_SP:
    case ML_TH_COOL_SP:
    case ML_TH_SYSTEM_MODE:
    case ML_TH_RUNNING:        return MCAP_THERMOSTAT;
    case ML_FAN_MODE:          return MCAP_FAN;
    case ML_EL_ACTIVE_POWER:
    case ML_EL_TOTAL_ACTIVE:
    case ML_EL_APPARENT_POWER:
    case ML_EL_TOTAL_APPARENT:
    case ML_EL_VOLTAGE:
    case ML_EL_CURRENT:
    case ML_EL_POWER_FACTOR:   return MCAP_ELECTRICAL;
    case ML_EL_ENERGY:         return MCAP_ENERGY;
    case ML_SWITCH_PRESS:
    case ML_SWITCH_MULTI:      return MCAP_SWITCH;
    case ML_GRID_CARBON:       return MCAP_GRID_CONDITIONS;
    case ML_PM25:
    case ML_PM10:
    case ML_NO2:
    case ML_O3:
    case ML_AIR_QUALITY:
    case ML_AIR_EAQI:          return MCAP_AIR_QUALITY;
    default:                   return 0;
    }
}

bool matter_profile_has_target(const matter_profile_t *p, uint8_t target)
{
    for (int i = 0; i < p->link_count; i++)
        if (p->links[i].target == target) return true;
    return false;
}

static void retarget(matter_profile_t *p, uint8_t from, uint8_t to)
{
    for (int i = 0; i < p->link_count; i++)
        if (p->links[i].target == from) p->links[i].target = to;
}

static void drop_target(matter_profile_t *p, uint8_t target)
{
    int j = 0;
    for (int i = 0; i < p->link_count; i++)
        if (p->links[i].target != target) p->links[j++] = p->links[i];
    p->link_count = j;
}

/** Cible qui n'existe qu'une fois par endpoint Matter (une seule source) */
static bool target_is_single(uint8_t t)
{
    switch (t) {
    case ML_ONOFF:
    case ML_TEMPERATURE:
    case ML_HUMIDITY:
    case ML_PRESSURE:
    case ML_ILLUMINANCE:
    case ML_ILLUMINANCE_ZCL:
    case ML_OCCUPANCY:
    case ML_CONTACT:
    case ML_LEAK:
    case ML_BAT_PERCENT:
    case ML_BAT_VOLTAGE:
    case ML_COVER_LIFT:
    case ML_FAN_MODE:
    case ML_GRID_CARBON:
    case ML_PM25:
    case ML_PM10:
    case ML_NO2:
    case ML_O3:
    case ML_AIR_QUALITY:
    case ML_AIR_EAQI:
        return true;
    default:
        return false;
    }
}

// Mesures electriques instantanees : une valeur par phase et par endpoint
// Matter (les index d'energie, eux, sont distincts par attribut)
static bool target_is_elec_measure(uint8_t t)
{
    switch (t) {
    case ML_EL_ACTIVE_POWER:
    case ML_EL_TOTAL_ACTIVE:
    case ML_EL_APPARENT_POWER:
    case ML_EL_TOTAL_APPARENT:
    case ML_EL_VOLTAGE:
    case ML_EL_CURRENT:
    case ML_EL_POWER_FACTOR:
        return true;
    default:
        return false;
    }
}

// Classe une ligne d'etat d'apres son attribut reel. Ligne propre a un
// endpoint ("endpoint": 3) : cle composee 0x3000 | attribut, sinon jamais
// reconnue (0402/0x3000 n'est pas une temperature) ; la liaison garde la cle
// composee, celle des valeurs enregistrees.
static cls_t classify_state(const devdata_template_t *t, const devdata_template_state_t *s, bool has_onoff_action, bool zlinky,
                            matter_meter_role_t meter_role, devdata_template_state_t *real)
{
    if (s->no_matter) return cls_t{};            // "matter": 0 dans le template (#141)
    if (is_tuya_switch(t, s)) {
        cls_t sw = {};
        sw.target = ML_ONOFF;
        return sw;
    }
    const devdata_template_state_t *cs = s;
    if (s->endpoint && s->attribute >= 0x2000) {
        *real = *s;
        real->attribute = s->attribute & 0x0FFF;
        cs = real;
    }
    bool handled = false;
    cls_t c = classify_standard(cs, has_onoff_action, zlinky, meter_role, &handled);
    if (!handled) c = classify_generic(cs);
    return c;
}

static bool any_onoff_action(const devdata_template_t *tmpl, uint8_t way, uint16_t ways)
{
    for (int i = 0; i < tmpl->action_count; i++)
        if (is_onoff_action(&tmpl->actions[i]) && keep_ep(action_ep(&tmpl->actions[i]), way, ways))
            return true;
    return false;
}

uint16_t matter_profile_ways(const devdata_template_t *tmpl, const char *model,
                             matter_meter_role_t meter_role)
{
    if (!tmpl || !tmpl->loaded || tmpl->dyn_only) return 0;
    const bool zlinky = model && strncmp(model, "ZLinky", 6) == 0;
    const bool has_onoff_action = any_onoff_action(tmpl, 0, 0);
    // Endpoints Zigbee (bits 0..15, 0 = endpoint de l'appareil) qui portent
    // chaque mesure unique d'un endpoint Matter
    uint16_t eps_of[ML_EL_TOTAL_ACTIVE + 1] = {};
    for (int i = 0; i < tmpl->state_count; i++) {
        const devdata_template_state_t *s = &tmpl->states[i];
        devdata_template_state_t real;
        cls_t c = classify_state(tmpl, s, has_onoff_action, zlinky, meter_role, &real);
        if (c.target == ML_NONE || c.target > ML_EL_TOTAL_ACTIVE || !target_is_single(c.target)) continue;
        eps_of[c.target] |= (uint16_t)(1u << state_way(tmpl, s));
    }
    // Une mesure sur plusieurs endpoints : chaque endpoint secondaire qui la
    // porte devient une voie exposee a part (deux voies On/Off, deux sondes)
    uint16_t ways = 0;
    for (size_t k = 0; k < sizeof(eps_of) / sizeof(eps_of[0]); k++)
        if (eps_of[k] & (eps_of[k] - 1)) ways |= eps_of[k];
    return ways & ~1u;
}

static matter_profile_t *build(const devdata_template_t *tmpl, const char *model,
                               uint16_t zcl_device_id, matter_meter_role_t meter_role,
                               uint8_t way, uint16_t ways)
{
    if (!tmpl || !tmpl->loaded || tmpl->dyn_only) return NULL;   // dyn_only : codes IR seuls

    matter_profile_t *p = (matter_profile_t *)heap_caps_calloc(1, sizeof(*p),
                                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = (matter_profile_t *)calloc(1, sizeof(*p));
    if (!p) return NULL;

    p->zlinky = model && strncmp(model, "ZLinky", 6) == 0;
    p->way = way;
    scan_actions(tmpl, p, way, ways);
    const bool has_onoff_action = any_onoff_action(tmpl, way, ways);

    for (int i = 0; i < tmpl->state_count; i++) {
        const devdata_template_state_t *s = &tmpl->states[i];
        if (!keep_ep(state_way(tmpl, s), way, ways)) continue;
        devdata_template_state_t real;
        const devdata_template_state_t *cs = (s->endpoint && s->attribute >= 0x2000) ? &real : s;
        cls_t c = classify_state(tmpl, s, has_onoff_action, p->zlinky, meter_role, &real);
        if (c.target == ML_NONE) continue;

        // Un meme attribut n'est lie qu'une fois
        bool dup = false;
        for (int k = 0; k < p->link_count; k++)
            if (p->links[k].cluster == s->cluster && p->links[k].attr == s->attribute) dup = true;
        // Une mesure unique de l'endpoint Matter (temperature, humidite, etat
        // on/off...) n'a qu'une source : la premiere ligne. Deux sondes sur
        // deux endpoints Zigbee (Ztriac : ballon et etage de puissance) ou
        // deux voies On/Off s'ecrasaient sinon a chaque rapport.
        if (!dup && target_is_single(c.target)) {
            for (int k = 0; k < p->link_count; k++) {
                if (p->links[k].target == c.target) {
                    ESP_LOGI(TAG, "'%s' : %s deja lie, ligne ignoree pour Matter",
                             s->name, matter_link_target_name(c.target));
                    dup = true;
                }
            }
        }
        // Mesure electrique (hors index d'energie) : une source par phase.
        // Toutes les lignes en W d'un appareil IP (sortie, MPPT, charge,
        // decharge...) tombaient sur ActivePower et s'ecrasaient a chaque
        // releve ; la premiere ligne du template est la mesure exposee.
        if (!dup && target_is_elec_measure(c.target)) {
            const uint8_t ph = c.phase ? c.phase : 1;
            for (int k = 0; k < p->link_count && !dup; k++) {
                const matter_link_t *o = &p->links[k];
                if (o->target == c.target && (o->phase ? o->phase : 1) == ph) {
                    ESP_LOGI(TAG, "'%s' : %s (phase %u) deja lie, ligne ignoree pour Matter",
                             s->name, matter_link_target_name(c.target), (unsigned)ph);
                    dup = true;
                }
            }
        }
        if (dup) continue;
        if (p->link_count >= MATTER_PROFILE_MAX_LINKS) {
            ESP_LOGW(TAG, "Plus de %d liaisons : '%s' ignore", MATTER_PROFILE_MAX_LINKS, s->name);
            continue;
        }

        // Endpoint principal : nom de la voie 1 d'un interrupteur Tuya (EF00)
        if (!p->way_name[0] && (way || (c.target == ML_ONOFF && s->cluster == 0xEF00))) {
            strlcpy(p->way_name, s->name, sizeof(p->way_name));
            // "Voie 2 (0 Off 1 On)" : la legende n'a pas sa place dans un nom
            char *legend = s->cluster == 0xEF00 ? strstr(p->way_name, " (") : NULL;
            if (legend) *legend = '\0';
        }
        matter_link_t *l = &p->links[p->link_count++];
        l->cluster = s->cluster;
        l->attr = s->attribute;
        l->target = c.target;
        l->invert = c.invert;
        l->energy_attr = c.energy_attr;
        l->phase = c.phase;
        l->writable = s->writable;
        l->write_type = (uint8_t)(s->type_writable > 0 ? s->type_writable : 0);
        l->mfr = s->manufacturer_code;
        l->scale = spec_scale(s->cluster, cs->attribute, s->coefficient);
        if (s->matter_negate) l->scale = -l->scale;   // "matter": -1 (write_link divise aussi)
        l->unit_mul = (c.target == ML_EL_ENERGY && !unit_is_energy(s->unit)) ? 1.0f : unit_factor(s->unit);
    }

    // Coherence de l'endpoint :
    //  - un thermostat suppose une consigne ; sinon la temperature locale est
    //    un simple capteur ;
    //  - une seule fonction BooleanState par endpoint : la fuite l'emporte ;
    //  - un bouton qui remonte le nombre d'appuis ne compte pas deux fois
    p->heat = matter_profile_has_target(p, ML_TH_HEAT_SP);
    p->cool = matter_profile_has_target(p, ML_TH_COOL_SP);
    if (!p->heat && !p->cool) {
        retarget(p, ML_TH_LOCAL_TEMP, ML_TEMPERATURE);
        drop_target(p, ML_TH_SYSTEM_MODE);
        drop_target(p, ML_TH_RUNNING);
    }
    if (matter_profile_has_target(p, ML_LEAK)) drop_target(p, ML_CONTACT);
    if (matter_profile_has_target(p, ML_SWITCH_MULTI)) drop_target(p, ML_SWITCH_PRESS);

    for (int i = 0; i < p->link_count; i++) p->caps |= cap_of(p->links[i].target);

    // Prix courant du kWh (CommodityPrice) sur l'EP du ZLinky (issue #67)
    if (p->zlinky) p->caps |= MCAP_LINKY_PRICE;

    // Techno du capteur Occupancy Sensing, champ "occupancy_tech" du template
    // (issue #97) ; PIR par defaut si absent/inconnu.
    p->occupancy_tech = MATTER_OCC_TECH_PIR;
    if (strcmp(tmpl->occupancy_tech, "radar") == 0) p->occupancy_tech = MATTER_OCC_TECH_RADAR;
    else if (strcmp(tmpl->occupancy_tech, "ultrasonic") == 0) p->occupancy_tech = MATTER_OCC_TECH_ULTRASONIC;

    // Lampe : DeviceId d'eclairage ZCL (le ZLinky s'annonce a tort en 0x0101)
    p->light = (p->caps & MCAP_ONOFF) && !p->zlinky &&
               (zcl_device_id == 0x0100 || zcl_device_id == 0x0101 || zcl_device_id == 0x0102 ||
                zcl_device_id == 0x010C || zcl_device_id == 0x010D);

    if (!p->caps) {
        free(p);
        return NULL;
    }
    ESP_LOGI(TAG, "Profil '%s'%s%.0u : %d liaison(s), capacites 0x%04lX", model ? model : "",
             way ? " voie " : "", (unsigned)way, p->link_count, (unsigned long)p->caps);
    for (int i = 0; i < p->link_count; i++) {
        ESP_LOGD(TAG, "  %04X/%04X -> %s (x%g)", p->links[i].cluster, p->links[i].attr,
                 matter_link_target_name(p->links[i].target),
                 (double)(p->links[i].scale * p->links[i].unit_mul));
    }
    return p;
}

matter_profile_t *matter_profile_build(const devdata_template_t *tmpl, const char *model,
                                       uint16_t zcl_device_id, matter_meter_role_t meter_role)
{
    return build(tmpl, model, zcl_device_id, meter_role, 0, matter_profile_ways(tmpl, model, meter_role));
}

matter_profile_t *matter_profile_build_way(const devdata_template_t *tmpl, const char *model,
                                           uint16_t zcl_device_id, matter_meter_role_t meter_role,
                                           uint8_t zb_ep)
{
    if (zb_ep < 2 || zb_ep > 15) return NULL;
    return build(tmpl, model, zcl_device_id, meter_role, zb_ep, 0);
}

// ----------------------------------------------------------------------------
// Valeurs
// ----------------------------------------------------------------------------

bool matter_profile_raw_value(const uint8_t *data, uint16_t len, uint8_t t, double *out)
{
    if (!data || !out || len == 0) return false;
    if (t == 0x39 && len >= 4) {                       // flottant simple precision
        uint32_t u = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                     ((uint32_t)data[2] << 8) | data[3];
        float f;
        memcpy(&f, &u, sizeof(f));
        if (isnan(f) || isinf(f)) return false;
        *out = f;
        return true;
    }
    if (t == 0x41 || t == 0x42 || t == 0x43 || t == 0x44) return false;   // chaines
    // int16 0x8000 : mesure invalide ZCL (sonde absente), pas -327,68 degC
    if (t == 0x29 && len == 2 && data[0] == 0x80 && data[1] == 0x00) return false;
    int n = len > 8 ? 8 : len;
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 8) | data[i];
    if (t >= 0x28 && t <= 0x2F && n < 8) {             // entier signe : extension du signe
        uint64_t sign = 1ULL << (n * 8 - 1);
        if (v & sign) v |= ~((sign << 1) - 1);
    }
    *out = (t >= 0x28 && t <= 0x2F) ? (double)(int64_t)v : (double)v;
    return true;
}

const char *matter_link_target_name(uint8_t t)
{
    switch (t) {
    case ML_ONOFF:             return "OnOff";
    case ML_TEMPERATURE:       return "Temperature";
    case ML_HUMIDITY:          return "Humidite";
    case ML_PRESSURE:          return "Pression";
    case ML_ILLUMINANCE:
    case ML_ILLUMINANCE_ZCL:   return "Eclairement";
    case ML_OCCUPANCY:         return "Occupation";
    case ML_CONTACT:           return "Contact";
    case ML_LEAK:              return "Fuite";
    case ML_BAT_PERCENT:       return "Batterie %";
    case ML_BAT_VOLTAGE:       return "Batterie V";
    case ML_COVER_LIFT:        return "Volet";
    case ML_TH_LOCAL_TEMP:     return "Thermostat temp";
    case ML_TH_HEAT_SP:        return "Consigne chaud";
    case ML_TH_COOL_SP:        return "Consigne froid";
    case ML_TH_SYSTEM_MODE:    return "Mode thermostat";
    case ML_TH_RUNNING:        return "Etat thermostat";
    case ML_FAN_MODE:          return "Ventilation";
    case ML_EL_ACTIVE_POWER:   return "Puissance active";
    case ML_EL_TOTAL_ACTIVE:   return "Puissance active totale";
    case ML_EL_APPARENT_POWER: return "Puissance apparente";
    case ML_EL_TOTAL_APPARENT: return "Puissance apparente totale";
    case ML_EL_VOLTAGE:        return "Tension";
    case ML_EL_CURRENT:        return "Courant";
    case ML_EL_POWER_FACTOR:   return "Facteur de puissance";
    case ML_EL_ENERGY:         return "Energie";
    case ML_SWITCH_PRESS:      return "Bouton";
    case ML_SWITCH_MULTI:      return "Bouton multi";
    case ML_GRID_CARBON:       return "Intensite carbone";
    case ML_PM25:              return "PM2.5";
    case ML_PM10:              return "PM10";
    case ML_NO2:               return "NO2";
    case ML_O3:                return "Ozone";
    case ML_AIR_QUALITY:       return "Qualite de l'air";
    case ML_AIR_EAQI:          return "Indice europeen";
    default:                   return "?";
    }
}
