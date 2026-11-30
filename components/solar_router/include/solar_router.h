#pragma once
// ============================================================================
// Routeur solaire tout ou rien (module "router", Système > Modules)
//
// Allume des appareils marche / arret (prises, relais Zigbee ou IP) quand le
// compteur montre un surplus, par ordre de priorite, et les coupe dans
// l'ordre inverse quand on soutire. Puissance signee du Linky :
// energy_service_get_grid() (SINSTI en standard producteur, sinon injection
// estimee quand la puissance soutiree est a 0 avec un courant).
//
// Par charge : puissance saisie ou mesuree, durees minimales allumee /
// eteinte, plage horaire, objectif journalier complete en heures creuses.
// Le delestage reste prioritaire ; une action manuelle met la charge en pause.
//
// Fichiers : /littlefs/config/routeur.json (reglages),
//            /littlefs/config/routeurDay.json (compteurs du jour).
// ============================================================================

#include <stdbool.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ROUTER_MAX_LOADS 8

/** Lit les reglages et les compteurs du jour, demarre la tache. */
esp_err_t solar_router_init(void);

bool solar_router_enabled(void);
esp_err_t solar_router_set_enabled(bool on);

/** Etat complet pour GET /api/router (reglages, mesure, charges, appareils possibles). free(). */
char *solar_router_json(void);

/**
 * Enregistre les reglages (corps de POST /api/router). msg : raison du refus.
 * Les compteurs du jour des charges gardees sont conserves.
 */
esp_err_t solar_router_save(const cJSON *cfg, char *msg, size_t len);

/**
 * Simulation (mode developpeur, essais sans soleil) : puissance reseau imposee
 * (W, < 0 : injection) pendant seconds s, heures creuses forcees ou non. Le
 * routeur y ajoute lui-meme la puissance des charges qu'il allume, comme le
 * compteur la verrait. seconds = 0 : fin de la simulation.
 */
void solar_router_simulate(int net_w, bool hc, int seconds);

#ifdef __cplusplus
}
#endif
