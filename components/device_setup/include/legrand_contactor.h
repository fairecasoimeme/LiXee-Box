#pragma once

// ============================================================================
// Contacteur Legrand 412171 (modele " Contactor", fabricant " Legrand")
//
// Deux modes, attribut FC01/0x0000 (code fabricant 0x1021, type data16) :
//   3  commande par la radio : On/Off (0x0006) obeit, 0006/0 est l'etat reel ;
//   4  heures creuses : la sortie suit le contact du compteur (bornes C1/C2).
//      On/Off est refuse (Default Response 0x81) et 0006/0 reste a l'ancienne
//      valeur. Seule la commande 0x00 du cluster FC41 agit : 0 arret force,
//      1 marche forcee, 2 automatique, 3 marche jusqu'a la prochaine bascule.
//      FC41/0 rend ce choix, FC41/1 l'etat de la sortie.
//
// Le mode est change tout seul avant une commande qui en demande un autre :
// boutons, regles, delestage, chauffe-eau, routeur solaire et Matter n'ont
// rien a savoir de ce contacteur.
// ============================================================================

#include "zigate_driver.h"

/** Branche la preparation des commandes (zigate_set_command_prepare). */
void legrand_contactor_init(void);

/**
 * En mode heures creuses, 0006/0 n'est pas l'etat de la sortie. Remplit 'out'
 * avec le rapport 0006/0 exact a traiter a la place (rapport 0006/0 recu) ou en
 * plus (rapport FC41/1 recu). false : rien a faire.
 */
bool legrand_contactor_real_onoff(const zigate_attribute_report_t *report, zigate_attribute_report_t *out);
