#pragma once
// ============================================================================
// Contact sec du Linky : etat prevu au fil de la journee, tire de PJOURF+1
// (FF66/0x0227 du ZLinky, TIC standard). Voir issue #179.
//
// PJOURF+1 ne decrit que le LENDEMAIN : le profil recu la veille est garde (et
// sauvegarde) pour servir le jour venu. Sans lui, l'etat est inconnu.
// ============================================================================
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define LINKY_CONTACT_MAX 11        // creneaux d'un profil de jour (Enedis-NOI-CPT_54E)

/**
 * Manoeuvres du contact dans la journee. L'etat avant minute[0] est celui de
 * la derniere manoeuvre. count vaut 1 si l'etat ne change jamais.
 */
typedef struct {
    int16_t count;
    int16_t minute[LINKY_CONTACT_MAX];     // minutes depuis 00:00, heure locale
    bool    closed[LINKY_CONTACT_MAX];     // true : ferme
} linky_contact_day_t;

/** Pointe mobile en cours (bits 30-31 de STGE) : elle remplace le profil du jour. */
static inline bool linky_contact_peak_active(uint32_t stge) { return (stge >> 30) != 0; }

/** Relit les profils sauvegardes. Au demarrage. */
void linky_contact_init(void);

/**
 * PJOURF+1 recu, en texte brut. A appeler avec la trame complete : la valeur
 * rangee dans device_data est coupee a 35 caracteres.
 */
void linky_contact_on_profile(uint64_t ieee, const uint8_t *data, size_t len);

/** Chaque minute : demande PJOURF+1 au ZLinky et sauvegarde les profils recus. */
void linky_contact_minute_tick(uint64_t zlinky);

/** Profil du jour en cours ; false s'il n'est pas connu. */
bool linky_contact_today(uint64_t zlinky, linky_contact_day_t *out);
