#pragma once
// ============================================================================
// Historique marche / arret des prises et relais (cluster On/Off 0x0006)
//
// Chaque changement d'etat d'un appareil On/Off (Zigbee, ou appareil IP) est
// enregistre, voie par voie (endpoint), pour 16 voies au plus. Les prises
// choisies dans Config Energie > Prises s'affichent en frise sous le
// graphique "Puissance apparente" (a la minute) et sous le graphe "Usage
// d'electricite" (vues heure et jour), en face de la consommation.
//
// Par voie :
//   - 48 dernieres heures a la minute (bit par minute allumee) et nombre de
//     commutations de chaque heure ;
//   - 31 jours x 24 h : minutes allumees et commutations par heure (anneau
//     mensuel, chaque jour date aaaammjj comme l'historique de temperature).
// Une commutation plus courte qu'une minute marque sa minute.
// Fichier : /littlefs/hst/onoff.bin (ecrit au plus tous les 1/4 h, et a
// chaque changement d'heure).
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Nom affiche d'un appareil (alias, modele...) : fourni par l'application. */
typedef void (*onoff_history_name_cb_t)(uint64_t ieee, char *out, size_t len);

/** Charge l'historique (tache principale : lecture de la flash). */
void onoff_history_init(onoff_history_name_cb_t name_cb);

/**
 * Etat On/Off rapporte (rapport ou lecture de 0x0006/0x0000). Appelable de
 * toute tache, non bloquant au-dela d'un verrou court ; un etat inchange ne
 * fait que dater le dernier rapport.
 */
void onoff_history_note(uint64_t ieee, uint8_t endpoint, bool on);

/** Releve minute et enregistrement differe (tache principale, chaque seconde). */
void onoff_history_tick(void);

/** Ecrit tout de suite l'historique s'il a change (avant un redemarrage). */
void onoff_history_flush(void);

/**
 * Donnees de la frise, a liberer par free() :
 *   {"enabled":b,"plugs":[{"ieee","ep","name","state":0|1|null,"since":epoch|0, ...}]}
 *   time "minute" : "on":[[debut,fin[...]] en index des 1440 minutes du graphique
 *                 de puissance (1439 = minute courante), "sw":[[index,commutations]] par heure,
 *                 "from" : index du premier etat connu (1440 : aucun, etat inconnu avant)
 *   time "hour" : "m":[24 minutes allumees], "n":[24 commutations],
 *                 "b":[24 x 15 chiffres hexa, bit m = minute m allumee]
 *                 (index 0 = heure courante + 1 de la veille, 23 = heure courante),
 *                 "from" : index de l'heure du premier etat connu (24 : aucun)
 *   time "day"  : "day":{"jj/mm":{"m":minutes,"n":commutations}} (30 derniers jours),
 *                 "from" : "jj/mm" du premier etat connu, "" s'il precede, null si aucun
 * enabled : au moins une prise configuree et frise active (Config Energie).
 */
char *onoff_history_chart_json(const char *time);

/**
 * Page Energie > Historique : prises sur la periode, depuis l'archive datee
 * (fichiers hr_ / dy_ de /littlefs/hst, cle "o"). A liberer par free() :
 *   {"enabled":b,"gran","plugs":[{"ieee","ep","name","data":{"<cle>":[minutes, commutations]},
 *    "m":minutes,"n":commutations,"known":creneaux connus}]}
 * Cles des points comme celles de /api/energy/history (aaaa-mm-jj hh, aaaa-mm-jj,
 * lundi de la semaine, aaaa-mm, aaaa) ; point absent = non enregistre.
 */
char *onoff_history_archive_json(const char *gran, uint32_t from, uint32_t to);

#ifdef __cplusplus
}
#endif
