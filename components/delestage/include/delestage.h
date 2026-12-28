#pragma once
// ============================================================================
// Delestage par paliers (page Config > Delestage)
//
// Paliers ordonnes, du moins genant au plus genant : prise (coupee), borne
// OCPP (courant reduit ou suspendue, profil de charge a part retire ensuite),
// routeur solaire (en pause), thermostats (-1 °C, -2 °C ou hors-gel, sans
// toucher a la consigne enregistree). Un palier a la fois, le suivant apres
// 30 s (60 s en moyenne 1 min) si la charge reste trop haute.
//
// Declenchement ("trigger") :
//   - "linky" (defaut) : la box reproduit le filtre de coupure du Linky
//     (power_stats, Enedis-NOI-CPT_54E par. 7) et deleste quand il atteint
//     linkyPercent % du seuil de coupure (1,3 x l'abonnement) alors que la
//     charge du moment y est encore ; un pic de quelques secondes ne declenche
//     rien. Sans mesure du filtre : signal du compteur ;
//   - "meter" : signal du compteur seulement (ADPS historique, STGE bit 7) ;
//   - "minute" : moyenne sur 1 minute >= delestageAnticipPct % de
//     l'abonnement, ou signal du compteur.
// Rallumage : un palier a la fois, dans l'ordre inverse, apres
// delestageRestoreMin minutes sous delestageRestorePct % (0 : jamais), ou
// manuel (tout). Une prise eteinte avant le delestage reste eteinte ; une
// prise rallumee a la main pendant le delestage est recoupee (1 fois/min).
// Fichiers : /littlefs/config/delestage_cfg.json (paliers), delestage.json
// (etat), delestage_log.json (journal, 30 derniers).
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Relit l'etat (delestage en cours au redemarrage) ; tache creee seulement s'il y a des paliers. */
esp_err_t delestage_init(void);

/** Boucle principale, chaque seconde : tient la moyenne sur 1 minute quand la tache n'existe pas. */
void delestage_idle_tick(void);

/** Delestage en cours (au moins un palier applique). */
bool delestage_is_active(void);

/** Routeur solaire en pause : son palier est applique (ou, sans palier routeur, tout delestage). */
bool delestage_router_paused(void);

/**
 * Configuration (page, IA) : champs facultatifs trigger ("linky" | "meter" |
 * "minute"), linkyPercent (50..100), anticipationPercent, restoreMinutes,
 * restorePercent, tiers [{type "plug" ieee | "evse" id amps | "router" |
 * "thermo" mode zones[]}]. Paliers changes pendant un delestage : tout est
 * d'abord retabli.
 */
esp_err_t delestage_save_config(const cJSON *cfg, char *msg, size_t len);

/** Demande de rallumage manuel (route web), executee par la tache. false si aucun delestage. */
bool delestage_request_restore(void);

/** Etat, paliers, journal et bilan du mois pour GET /api/delestage, a liberer par free(). */
char *delestage_json(void);

/**
 * Carte de depassement (GET /api/energy/overload) : les 4 appareils
 * commutables qui consomment le plus (prises Zigbee / IP, bornes OCPP), et le
 * delestage (configure, en cours, paliers appliques, palier suivant).
 * cJSON_Delete().
 */
cJSON *delestage_overload_json(void);

/** Prise coupee par un palier de delestage applique (pas de rallumage automatique par la minuterie). */
bool delestage_holds_plug(uint64_t ieee);

/** Eteint une prise (kind "plug", id IEEE) ou arrete la charge d'une borne (kind "evse", id OCPP). */
esp_err_t delestage_consumer_off(const char *kind, const char *id, char *msg, size_t len);

#ifdef __cplusplus
}
#endif
