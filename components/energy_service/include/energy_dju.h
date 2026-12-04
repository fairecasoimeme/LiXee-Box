#pragma once
// ============================================================================
// Degres-jours unifies (DJU) : consommation de chauffage a meteo egale
//
// DJU d'un jour = base (18 degC par defaut) - temperature moyenne exterieure,
// 0 s'il fait plus chaud. Temperatures, au choix (Config Energie > Graphiques) :
//   - "auto" : Open-Meteo a la position de la box (Systeme > Horloge), lu une
//     fois par jour (10 derniers jours) et une fois pour l'historique (2 ans),
//     garde dans /littlefs/hst/dju_om.json. Aucun appel sans position ;
//   - IEEE d'une sonde des graphiques : moyennes du jour de l'archive (dy_) ;
//   - "off" : rien.
// Consommation : jours de l'archive (dy_) du ZLinky principal.
// ============================================================================

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Chaque minute, tache principale : cache Open-Meteo (lecture, mise a jour, fichier). */
void energy_dju_tick(void);

/** Bilan DJU (objet "dju" des conseils) ; NULL sans ZLinky. A liberer par cJSON_Delete. */
cJSON *energy_dju_object(void);

#ifdef __cplusplus
}
#endif
