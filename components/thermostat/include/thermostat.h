#pragma once
// ============================================================================
// Thermostats virtuels (portage de virtualThermostat.cpp de la LiXee-Box v2.25)
//
// Jusqu'a 8 zones. Chaque zone lit un capteur de temperature Zigbee et pilote
// un appareil principal (prise on/off, clim, radiateur fil pilote) plus des
// prises supplementaires. Regulation toutes les 30 s :
//   - prise on/off : TPI (temps de chauffe proportionnel sur un cycle) ;
//   - appareil pilote par actions de template (HEAT/COOL/OFF, CONFORT/ECO...) :
//     hysteresis de 0,3 degC, commande envoyee au seul changement ;
//   - hors-gel prioritaire (chauffage), marche / arret forces, suspension
//     fenetre ouverte, absence (presence) ou hors plage horaire / tarif Linky ;
//   - anti court-cycle (temps ON / OFF minimaux).
// Configuration : /littlefs/config/thermostats.json (format de la LiXee-Box).
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define THERMO_MAX_ZONES    8
#define THERMO_MAX_OPEN     4
#define THERMO_MAX_EXTRA    4

/** Charge la configuration et demarre la regulation (premier passage a 30 s). */
esp_err_t thermostat_init(void);

/**
 * Pont Matter demarre : chaque zone devient un thermostat ponte (temperature,
 * consigne, mode arret / chaud / froid), pilotable depuis le controleur.
 */
void thermostat_matter_start(void);

/** Republie les zones dans Matter (zone retiree ou remise). */
void thermostat_matter_refresh(void);

/** Rapport d'occupation (0406/0000) : alimente la presence des zones. */
void thermostat_note_occupancy(uint64_t ieee, bool occupied);

/**
 * Presence vue dans les 30 dernieres minutes (detection positive), pour un
 * capteur ou, ieee = 0, pour n'importe lequel (/getPresenceStatus de la Box).
 */
bool thermostat_presence_recent(uint64_t ieee);

/** Etat des zones (/loadThermostats de la LiXee-Box), a liberer par free(). */
char *thermostat_status_json(void);

/** Configuration des zones (pages Config), a liberer par free(). */
char *thermostat_config_json(void);

/** Appareils proposables par role, periodes tarifaires (formulaire), a liberer par free(). */
char *thermostat_options_json(void);

/**
 * Actions du template d'un appareil (/deviceActions), a liberer par free() : noms
 * seuls, ou detail = objets {name, k, opt, lo, hi, st, df} (consigne reglable, #193).
 */
char *thermostat_device_actions_json(uint64_t ieee, bool detail);

/**
 * Cree (id < 0) ou met a jour une zone depuis le formulaire (cles du fichier
 * de configuration). @return id de la zone, ou -1 (zones pleines, id invalide)
 */
int thermostat_save_zone(int id, const cJSON *form);

bool thermostat_set_setpoint(int id, float value);
bool thermostat_set_force(int id, int mode);       // 0 auto, 1 marche, 2 arret
bool thermostat_set_mode(int id, bool heating);
bool thermostat_set_frost(int id, bool on);
/**
 * Delestage : zone d'uid (0 = toutes) regulee sur une consigne reduite, sans
 * toucher a la consigne enregistree. mode 0 aucun, 1 -1 °C, 2 -2 °C,
 * 3 hors-gel (en froid : +1 / +2 °C, arret).
 */
void thermostat_set_shed(uint32_t uid, int mode);

/** Reglages accessibles aux regles et aux groupes d'actions. */
typedef enum {
    THERMO_RULE_SETPOINT, THERMO_RULE_AUTO, THERMO_RULE_ON, THERMO_RULE_OFF,
    THERMO_RULE_FROST, THERMO_RULE_UNFROST
} thermo_rule_op_t;

/**
 * Reglage demande par une regle ou un groupe d'actions, sur la zone d'uid (ou,
 * si uid vaut 0, sur celle de ce nom). Applique par la tache des thermostats :
 * l'appelant (pile en PSRAM) n'ecrit pas en flash. Une consigne recue pendant
 * le hors-gel est gardee pour la sortie du hors-gel, sans l'interrompre.
 * @param centi consigne en centiemes de degre (THERMO_RULE_SETPOINT)
 * @param err motif d'un refus
 */
bool thermostat_rule_action(uint32_t uid, const char *name, thermo_rule_op_t op, int centi,
                            char *err, size_t err_len);
bool thermostat_toggle(int id);
bool thermostat_delete(int id);

#ifdef __cplusplus
}
#endif
