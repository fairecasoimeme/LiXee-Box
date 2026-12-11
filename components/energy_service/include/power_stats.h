#pragma once

// ============================================================================
// Statistiques de puissance du ZLinky (powerStats.cpp de la LiXee-Box v2.26)
//
// Trois niveaux, un pic isole ne disant rien du risque de coupure (le Linky
// coupe sur un depassement d'environ une minute) :
//  - pic instantane : la plus forte puissance apparente mesuree ;
//  - moyenne sur 1 min glissante : ce qui fait couper le Linky ;
//  - plateau sur 10 min : la charge durable, pour juger de l'abonnement.
// En Standard s'y ajoute SMAXSN du jour (0B04/1293), la veille close par
// SMAXSN-1 (FF66/530..532). Triphase : tout aussi par phase, rapporte au tiers
// de la puissance souscrite. Minutes par tranche de charge (50..100 %), par
// jour (90 j) et par mois (24 mois), plancher nocturne (1 h - 5 h) et heures
// de bascule tarifaire observees.
// Persistance : /littlefs/hst/powerStats.json (format de la Box), une fois par heure.
// ============================================================================

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Allocation (PSRAM) et relecture du fichier : tache principale. */
void power_stats_init(void);

/** Traitement toutes les 10 s : tache principale (ecrit la flash une fois par heure). */
void power_stats_loop(void);

/** Ecrit les statistiques modifiees sans attendre l'heure (avant un redemarrage). */
void power_stats_flush(void);

/** Rapport d'un attribut du ZLinky configure (tache ZiGate / LoRa, RAM seule). */
void power_stats_on_attribute(uint64_t ieee, uint16_t cluster, uint16_t attr, int64_t value);

/** JSON de /api/power/peaks, /api/power/floor et /api/power/summary (a liberer par free()). */
char *power_stats_peaks_json(int days);
char *power_stats_floor_json(int days);
char *power_stats_summary_json(void);

/**
 * Charge de la derniere minute en % de la limite (phase la plus chargee en
 * triphase, rendue dans *phase, 1..3 ; 0 en monophase), -1 si inconnue. Une
 * moyenne absente un instant est remplacee par la derniere, 3 min au plus.
 */
int power_stats_minute_load_pct(int *phase);

/**
 * Filtre de coupure du Linky (meme calcul que le compteur) : sortie du filtre
 * (filt) et charge du moment (now), en % du seuil de coupure (1,3 x
 * l'abonnement ; triphase : la phase la plus haute). false si inconnu
 * (abonnement non saisi, pas de mesure depuis 1 min).
 */
bool power_stats_cut_state(int *filt, int *now);

/**
 * Detail du filtre de coupure pour la carte de depassement (page Energie) :
 * meme calcul que power_stats_cut_state(), plus le delai avant coupure si la
 * charge du moment reste la meme, et chaque phase en triphase.
 */
typedef struct {
    int  pct;           // sortie du filtre, % du seuil de coupure (phase la plus haute)
    int  now_pct;       // charge du moment, % du seuil de coupure
    int  eta_s;         // secondes avant coupure a charge constante, -1 si pas de coupure
    int  phase;         // phase la plus haute (1..3), 0 en monophase
    int  phase_pct[3];  // triphase : filtre de chaque phase (%), -1 si inconnu
    long phase_va[3];   // triphase : charge du moment par phase (VA), -1 si inconnue
    long sub_va;        // limite de la voie la plus haute (abonnement, ou son tiers en triphase)
} ps_cut_detail_t;

bool power_stats_cut_detail(ps_cut_detail_t *out);

/** Prochain changement de tarif observe "HH:MM" ; false si inconnu (Base, pas assez d'observations). */
bool power_stats_next_change(char *out, size_t len);

/**
 * Horaires de bascule HC/HP appris (minutes depuis minuit, tries), pour
 * construire un calendrier tarifaire complet (cluster Matter Commodity
 * Tariff, issue #140). Seules les bascules confirmees comptent : vues deux
 * jours differents, et revues dans les 7 derniers jours. 0 copie si moins de
 * 2 bascules confirmees (meme regle que power_stats_next_change) ;
 * max_count >= 8 pour tout recevoir.
 */
int power_stats_transitions(int16_t *out, int max_count);

#ifdef __cplusplus
}
#endif
