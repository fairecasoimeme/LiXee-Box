#pragma once
// ============================================================================
// Profil Matter d'un appareil, deduit de son template LiXee-Box
//
// Chaque etat ("status") du template designe un attribut Zigbee (cluster,
// attribut, coefficient, unite, mqtt_device_class). Le profil relie chacun de
// ceux qui ont un equivalent Matter a sa cible (cluster/attribut Matter) et
// en deduit les capacites de l'endpoint : un capteur temperature + humidite +
// batterie devient UN endpoint avec les types d'appareil correspondants.
//
// Liaison :
//   - clusters ZCL standard (0402, 0405, 0406, 0500, 0001, 0102, 0201, 0202,
//     0702, 0B04...) : par (cluster, attribut), les autres attributs de ces
//     clusters ne sont pas exposes (ex. tension phase 2 du ZLinky : Matter n'a
//     qu'une tension par endpoint) ;
//   - clusters fabricant (EF00 Tuya, FCxx) et Analog Input (000C) : par
//     mqtt_device_class, a defaut par l'unite ou le nom de l'etat. Un etat
//     inscriptible n'y est expose que s'il s'agit d'une consigne (les autres
//     sont des reglages : calibration, seuils...).
//
// Valeur : valeur physique du template (brute x coefficient, dans l'unite du
// template), ramenee a l'unite de base de la cible (V, A, W, VA, Wh, degC, %,
// lux, hPa) puis convertie dans l'unite Matter.
//
// Commandes Matter -> Zigbee : par les actions du template (marche/arret,
// volet, modes et consignes de climatisation) ; a defaut, par ecriture de
// l'attribut lie (ou du datapoint Tuya).
// ============================================================================

#include <stdbool.h>
#include <stdint.h>
#include "device_data.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ML_NONE = 0,
    ML_ONOFF,
    ML_TEMPERATURE,
    ML_HUMIDITY,
    ML_PRESSURE,
    ML_ILLUMINANCE,         // lux
    ML_ILLUMINANCE_ZCL,     // 0400/0000 : deja au format Matter (10000 log10(lux) + 1)
    ML_OCCUPANCY,
    ML_CONTACT,             // BooleanState : vrai = contact ferme
    ML_LEAK,                // BooleanState : vrai = fuite
    ML_BAT_PERCENT,
    ML_BAT_VOLTAGE,
    ML_COVER_LIFT,          // fermeture en %, convention ZCL (0 = ouvert)
    ML_TH_LOCAL_TEMP,
    ML_TH_HEAT_SP,
    ML_TH_COOL_SP,
    ML_TH_SYSTEM_MODE,
    ML_TH_RUNNING,
    ML_FAN_MODE,
    ML_EL_ACTIVE_POWER,
    ML_EL_APPARENT_POWER,
    ML_EL_TOTAL_APPARENT,
    ML_EL_VOLTAGE,
    ML_EL_CURRENT,
    ML_EL_POWER_FACTOR,
    ML_EL_ENERGY,           // energie cumulee importee
    ML_SWITCH_PRESS,        // bouton : un appui par rapport
    ML_SWITCH_MULTI,        // bouton : valeur = nombre d'appuis (0 = appui long)
    ML_EL_TOTAL_ACTIVE,     // puissance active totale (0B04/0x0304), prioritaire sur les phases
    ML_GRID_CARBON,         // intensite carbone du reseau, gCO2/kWh (00A0/0x0001, issue #134)
    ML_PM25,                // particules fines PM2.5, ug/m3 (042A/0x0000)
    ML_PM10,                // particules PM10, ug/m3 (042D/0x0000)
    ML_NO2,                 // dioxyde d'azote, ug/m3 (0413/0x0000)
    ML_O3,                  // ozone, ug/m3 (0415/0x0000)
    ML_AIR_QUALITY,         // qualite de l'air, enum Matter 0..6 (005B/0x0000)
    ML_AIR_EAQI,            // indice europeen 0..100+ (005B/0x0000, unite "EAQI")
} matter_link_target_t;

// Capacites de l'endpoint (types d'appareil / clusters Matter a creer)
#define MCAP_ONOFF        (1u << 0)
#define MCAP_TEMPERATURE  (1u << 1)
#define MCAP_HUMIDITY     (1u << 2)
#define MCAP_PRESSURE     (1u << 3)
#define MCAP_ILLUMINANCE  (1u << 4)
#define MCAP_OCCUPANCY    (1u << 5)
#define MCAP_CONTACT      (1u << 6)
#define MCAP_LEAK         (1u << 7)
#define MCAP_BATTERY      (1u << 8)
#define MCAP_COVER        (1u << 9)
#define MCAP_THERMOSTAT   (1u << 10)
#define MCAP_FAN          (1u << 11)
#define MCAP_ELECTRICAL   (1u << 12)   // puissance, tension, courant
#define MCAP_ENERGY       (1u << 13)   // energie cumulee importee
#define MCAP_SWITCH       (1u << 14)
// Cluster standard CommodityPrice (0x0095, device type compose Electrical
// Energy Tariff 0x0513) pour le Linky : prix courant du kWh d'apres la
// configuration tarifaire de la page Energie (energy_service_get_live()).
// Issue #67. Sur un endpoint enfant de l'EP du compteur, qui porte deja
// Electrical Utility Meter (0x0511) : un seul device type "simple" par
// endpoint (issue #167).
#define MCAP_LINKY_PRICE  (1u << 15)
// Cluster standard Electrical Grid Conditions (0x00A0, device type Electrical
// Energy Tariff 0x0513) : intensite carbone du reseau, d'apres un modele dont
// un etat porte 00A0/0x0001 en gCO2/kWh (paquet RTE eCO2mix). Issue #134.
#define MCAP_GRID_CONDITIONS (1u << 16)
// Capteur de qualite de l'air (Air Quality Sensor 0x002C) : cluster Air Quality
// (0x005B) et un cluster de concentration (PM2.5, PM10, NO2, ozone, en ug/m3)
// par polluant lie. Sans etat 005B, la qualite est deduite des polluants
// (indice europeen EAQI : le pire des sous-indices). Paquet Qualite de l'air.
#define MCAP_AIR_QUALITY  (1u << 17)
#define MCAP_WATER_HEATER (1u << 18)   // Water Heater (0x050F) : Thermostat HEAT seul + WaterHeaterManagement + WaterHeaterMode
// Borne de recharge OCPP (issue #165) : Energy EVSE (0x050C) + Energy EVSE
// Mode, avec MCAP_ELECTRICAL | MCAP_ENERGY pour l'Electrical Sensor compose
#define MCAP_EVSE         (1u << 19)

#define MATTER_PROFILE_MAX_LINKS  32

typedef struct {
    uint16_t cluster;
    uint16_t attr;
    uint8_t  target;        // matter_link_target_t
    bool     invert;        // ML_CONTACT : etat Zigbee 1 = ouvert (zone IAS)
    bool     writable;      // etat inscriptible du template
    uint8_t  write_type;    // type ZCL d'ecriture (type de DP pour EF00), 0 = defaut
    uint16_t mfr;           // code fabricant de l'etat
    uint16_t energy_attr;   // ML_EL_ENERGY : attribut 0702 transmis (0x0000 hors 0702)
    uint8_t  phase;         // tension / courant / puissance : 1..3 (0B04 05xx, 09xx, 0Axx), 0 sinon
    float    scale;         // physique = brute x scale (coefficient du template)
    float    unit_mul;      // unite du template -> unite de base de la cible
} matter_link_t;

/** Action de template retenue pour une commande Matter. */
typedef struct {
    bool     valid;
    uint16_t command;
    uint8_t  endpoint;      // 0 : endpoint de l'appareil
    int32_t  value;
    uint16_t cluster;
    uint16_t mfr;
} matter_cmd_t;

/**
 * Techno declaree par le template pour un capteur Occupancy Sensing (cluster
 * 0406), champ "occupancy_tech" ("pir"/"ultrasonic"/"radar"). PIR par defaut
 * (absent du template, ou chemin "sans template" qui couvre tout DeviceId
 * 0x0107 generique -- la plupart des capteurs rencontres sont des PIR, voir
 * matter_bridge.cpp:add_device_type_clusters). Decide le FeatureMap et
 * l'attribut legacy OccupancySensorType(Bitmap) du cluster Matter (issue #97).
 */
typedef enum {
    MATTER_OCC_TECH_PIR = 0,
    MATTER_OCC_TECH_ULTRASONIC,
    MATTER_OCC_TECH_RADAR,           // mmWave (ex: SONOFF SNZB-06P24)
} matter_occupancy_tech_t;

typedef struct {
    uint32_t      caps;
    bool          light;            // MCAP_ONOFF : lampe (sinon prise)
    bool          heat;             // MCAP_THERMOSTAT : consigne de chauffage
    bool          cool;             //                   consigne de refroidissement
    bool          presets;          // MCAP_THERMOSTAT : feature Matter Presets (zones virtuelles uniquement)
    bool          virtual_zone;     //                   endpoint de zone virtuelle (matter_sync_zone), pas un
                                     //                   vrai thermostat Zigbee (TRVZB, tetes Tuya, AC201A...)
    bool          ltne;             //                   feature LocalTemperatureNotExposed : zone sans capteur
                                     //                   de temperature assigne (issue #109)
    bool          occ;              //                   feature OCC (capteur de presence assigne)
    bool          cover_inverted;   // volet dont la position remontee est l'ouverture (252)
    bool          zlinky;
    matter_occupancy_tech_t occupancy_tech;  // MCAP_OCCUPANCY (issue #97)
    uint8_t       way;              // voie exposee a part : son endpoint Zigbee (0 : endpoint principal)
    char          way_name[50];     // voie : nom du premier etat lie (nom de l'endpoint Matter)
    int           link_count;
    matter_link_t links[MATTER_PROFILE_MAX_LINKS];
    matter_cmd_t  on, off;
    matter_cmd_t  cover_up, cover_down, cover_stop, cover_pos;
    matter_cmd_t  sys_mode;         // 310 : valeur = mode
    matter_cmd_t  heat_sp;          // 315
    matter_cmd_t  cool_sp;          // 314
    matter_cmd_t  both_sp;          // 311
    matter_cmd_t  fan_mode;         // 312
} matter_profile_t;

/**
 * Role de l'index d'energie (0702) d'un appareil, d'apres la configuration
 * Energie : un compteur d'impulsions (ZiPulses) compte l'eau, le gaz ou
 * l'electricite selon son branchement, et son template ne peut pas le dire.
 */
typedef enum {
    MATTER_METER_AUTO = 0,      // non affecte : l'unite du template decide
    MATTER_METER_ELECTRIC,      // sous-compteur electrique / production : energie Matter
    MATTER_METER_OTHER,         // compteur de gaz ou d'eau : rien en Matter 1.4
} matter_meter_role_t;

/**
 * Construit le profil d'un appareil (alloue en PSRAM, a liberer par free()).
 * A appeler par la tache qui vient de charger le template (pas d'acces
 * concurrent) : le profil est une copie, il ne relit plus le template.
 * @return NULL si le template est absent ou si aucun etat n'a d'equivalent Matter
 */
matter_profile_t *matter_profile_build(const devdata_template_t *tmpl, const char *model,
                                       uint16_t zcl_device_id, matter_meter_role_t meter_role);

/**
 * Voies d'un appareil multi-voies exposees chacune par son propre endpoint
 * Matter (issue #120) : endpoints Zigbee secondaires (bits 2..15) qui portent
 * une mesure ou une commande unique (etat On/Off, temperature...) deja
 * presente sur un autre endpoint. Aqara T2 : voie 2 ; Ztriac : sondes 3 et 4.
 * Le profil principal (matter_profile_build) ne contient plus ces voies.
 */
uint16_t matter_profile_ways(const devdata_template_t *tmpl, const char *model,
                             matter_meter_role_t meter_role);

/**
 * Profil d'une voie (endpoint Zigbee zb_ep, 2..15) : ses etats et ses actions
 * seulement. NULL si aucun n'a d'equivalent Matter.
 */
matter_profile_t *matter_profile_build_way(const devdata_template_t *tmpl, const char *model,
                                           uint16_t zcl_device_id, matter_meter_role_t meter_role,
                                           uint8_t zb_ep);

/**
 * Valeur numerique brute d'un rapport (entiers signes ou non, booleen, enum,
 * bitmap, flottant simple precision), octets dans l'ordre de la ZiGate
 * (big-endian). false pour une chaine ou une donnee trop courte.
 */
bool matter_profile_raw_value(const uint8_t *data, uint16_t len, uint8_t zcl_type, double *out);

/** Nom court d'une cible (journal). */
const char *matter_link_target_name(uint8_t target);

/** Vrai si le profil a une liaison vers cette cible (matter_link_target_t). */
bool matter_profile_has_target(const matter_profile_t *p, uint8_t target);

#ifdef __cplusplus
}
#endif
