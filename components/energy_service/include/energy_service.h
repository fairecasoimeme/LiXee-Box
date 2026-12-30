#pragma once

// ============================================================================
// Energy Service - calculs de la page Energie (portage statusEnergy V2 de la
// LiXee-Box) : couts (tarifs, abonnement, CSPE, CTA), revenu de production,
// etiquette kWh/m2.an, repartition, jauges, carte tarif, courbe de puissance
// des dernieres 24 h et exports CSV.
//
// Les valeurs instantanees sont lues dans device_data (dernier rapport de
// chaque attribut), sans dependre de Matter. Le contrat JSON est decrit dans
// docs/energy_api.md.
//
// Toutes les fonctions *_json / *_csv renvoient une chaine allouee (PSRAM de
// preference) a liberer par free(), ou NULL en cas de memoire insuffisante.
// ============================================================================

#include "linky_contact.h"
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Alloue la courbe de puissance 24 h (PSRAM) et la recharge depuis la flash. */
esp_err_t energy_service_init(void);

/**
 * A appeler une fois par minute : echantillonne la puissance du ZLinky dans
 * la courbe 24 h, et la sauvegarde periodiquement.
 */
void energy_service_minute_tick(void);

/** Ecrit la courbe 24 h en flash sans attendre (avant un redemarrage). */
void energy_service_flush(void);

/**
 * Tableau de bord d'un autre ZLinky que celui de Config Energie (site a
 * plusieurs compteurs Linky) : jusqu'a energy_service_view_end(), les calculs
 * faits par la tache appelante portent sur ce ZLinky. Les sous-compteurs et
 * le compteur de production, rattaches au ZLinky principal, n'y entrent pas,
 * et la courbe de puissance 24 h n'existe que pour le ZLinky principal.
 * 0 ou le ZLinky principal : sans effet. Les autres taches ne sont pas
 * concernees (regles, alertes, MQTT gardent le ZLinky principal).
 */
void energy_service_view_begin(uint64_t zlinky);
void energy_service_view_end(void);

/** Efface la courbe de puissance 24 h (avec l'historique de consommation). */
void energy_service_clear_power(void);

// ----------------------------------------------------------------------------
// Valeurs pour les autres modules (alertes, regles, MQTT...)
// ----------------------------------------------------------------------------

typedef struct {
    bool    valid;              // ZLinky configure et au moins une puissance connue
    bool    connected;          // puissance recue depuis moins de 10 min
    int     mode;               // mode TIC (0 histo mono ... 7 std tri prod)
    bool    tri;
    bool    producer;
    bool    has_phase[3];
    int32_t phase_va[3];        // VA soutires par phase
    int32_t total_va;           // VA soutires (toutes phases)
    int32_t inj_va;             // VA injectes (estimation ou SINSTI)
    bool    has_voltage[3];
    int32_t voltage[3];         // V par phase (URMS)
    int32_t goal_va;            // puissance souscrite, 0 si inconnue
    bool    overload;           // depassement de puissance souscrite (ADPS / STGE)
    char    tariff[24];         // tarif en cours (PTEC / LTARF)
    uint16_t tariff_index;      // attribut d'index en cours (256...)
    bool    tariff_known;       // tarif identifie : sinon index 256 par defaut, prix 0
    double  tariff_price;       // EUR/kWh de l'index en cours, 0 si tarif non identifie
    int     tempo_today;        // 0 aucun, 1 bleu, 2 blanc, 3 rouge
    int     tempo_tomorrow;
} energy_live_t;

/** Dernieres valeurs du ZLinky configure. false si aucun ZLinky. */
bool energy_service_get_live(energy_live_t *out);

/**
 * Puissance au point de livraison, signee (routeur solaire) : soutirage moins
 * injection. Injection lue (SINSTI, standard producteur : exact) ou estimee
 * quand la puissance soutiree d'une phase est a 0 avec un courant : U x I en
 * standard, 200 V x I en historique. Estimee meme sans production declaree.
 */
typedef struct {
    bool    valid;              // au moins une puissance connue
    bool    connected;          // ZLinky entendu depuis moins de 10 min
    bool    exact;              // injection lue (SINSTI), pas estimee
    bool    tri;
    int     mode;               // mode TIC (comme energy_live_t)
    int32_t import_va;          // soutire (>= 0)
    int32_t inject_va;          // injecte (>= 0)
    int32_t net_va;             // import - injection (< 0 : surplus)
    int32_t phase_net[3];       // par phase (estimation : phases a 0 seulement)
} energy_grid_t;

/** false si aucun ZLinky configure. */
bool energy_service_get_grid(energy_grid_t *out);

typedef enum {
    ENERGY_COST_TODAY = 0,
    ENERGY_COST_YESTERDAY,
    ENERGY_COST_MONTH,
    ENERGY_COST_YEAR,
} energy_cost_period_t;

/**
 * Consommation (Wh, sous-compteurs inclus), cout total (EUR : energie, taxes
 * et part d'abonnement) et production (Wh) d'une periode.
 * Les pointeurs peuvent etre NULL. false si aucun ZLinky.
 */
bool energy_service_period_cost(energy_cost_period_t period, int64_t *wh, double *eur, int64_t *prod_wh);

char *energy_summary_json(const char *period);

/**
 * Ajoute "overload" a root (carte de depassement, comme dans le resume) :
 * signal du compteur, puissance, abonnement, filtre de coupure (%), delai
 * avant coupure, phases ; null sans depassement ni filtre a 90 %.
 */
struct cJSON;
void energy_service_add_overload(struct cJSON *root);

char *energy_gauge_json(const char *period);
char *energy_distribution_json(const char *period, bool euro);
/** ieee = 0 : ZLinky configure. */
char *energy_chart_json(const char *period, uint64_t ieee);
char *energy_chart_csv(const char *period, uint64_t ieee);

/**
 * Page Energie > Historique : energie de l'archive (energy_archive.h) par
 * heure, jour, semaine, mois ou annee, de la date from a la date to (aaaammjj,
 * plafonnees : 31 jours en heures, 400 jours, 106 semaines, 120 mois, 20 ans).
 * ieee = 0 : ZLinky (index, sous-compteurs, production, gaz, temperature,
 * presence) ; sinon un compteur de gaz ou d'eau seul. A liberer par free().
 */
char *energy_history_page_json(const char *gran, uint32_t from, uint32_t to, uint64_t ieee);

/**
 * Verifier une facture (page Economies) : par index de l'abonnement du
 * ZLinky configure, index a minuit au debut du premier jour et a la fin du
 * dernier (aaaammjj), figes par l'archive ou reconstitues, kWh et cout avec
 * la grille de la box. {"error":...} si impossible. A liberer par free().
 */
char *energy_bill_json(uint32_t from_ymd, uint32_t to_ymd);
/** {"availableFrom":"aaaa-mm-jj"|null} : premier jour verifiable (debut de l'archive). */
char *energy_bill_info_json(void);

/** Facteur TTC des prix saisis : 1 + TVA s'ils sont saisis HT (Config Energie), sinon 1. */
double energy_vat_factor(void);

/**
 * Format historique de /loadEnergyChart (LiXee-Box) : tableau de lignes
 * {"y":"14H","256":120,...,"sub_0":45,"_psub":0.1834,"1":-200}. Index en Wh
 * (part des sous-compteurs retiree), production en negatif, "0" pour un
 * compteur de gaz ou d'eau ; seules les valeurs non nulles figurent.
 */
char *energy_chart_legacy_json(const char *period, uint64_t ieee);
char *energy_power_json(void);
char *energy_power_csv(void);
char *energy_tariff_json(void);

// ----------------------------------------------------------------------------
// Periodes tarifaires du Linky (thermostats : fonctionnement "selon tarif")
// Une periode est designee par l'attribut de son index : 256, 258... 266.
// ----------------------------------------------------------------------------

/** true si un ZLinky est configure et connu. */
bool energy_tariff_available(void);

/** Periode en cours (getCurrentTariffAttributeId de la LiXee-Box), 256 sans ZLinky. */
uint16_t energy_tariff_current_index(void);

/**
 * Libelle du tarif en cours (FF66/16) recu d'un ZLinky Zigbee : en standard,
 * NTARF (FF66/513) est relu ~2 s apres un nouveau libelle et donne l'index.
 */
void energy_tariff_label_received(uint64_t ieee);

/** NTARF (FF66/513) recu d'un ZLinky. */
void energy_tariff_ntarf_received(uint64_t ieee, int ntarf);

/** Periodes de l'abonnement : Base {256}, HC/HP et EJP {256,258}, Tempo {256..266}. */
int energy_tariff_periods(uint16_t *out, int max);

/** Vrai si l'abonnement est HC/HP (famille 1, pas Base/EJP/Tempo), pour le cluster Matter Commodity Tariff (issue #140). */
bool energy_tariff_is_hchp(void);

/**
 * Contact sec du Linky aujourd'hui, prevu par le compteur (#179). false si le
 * profil est inconnu, ou pendant une pointe mobile, qu'il ne decrit pas.
 */
bool energy_tariff_contact_today(linky_contact_day_t *out);

/** Prix au kWh d'un index tarifaire (256 HC, 258 HP...), 0 si non saisi. */
double energy_tariff_price_for_index(uint16_t attr);

/** Libelle d'une periode selon l'abonnement ("Heures Creuses", "HP Blanc"...), "P<id>" sinon. */
void energy_tariff_label(uint16_t attr, char *out, size_t len);

/**
 * Index(es) Heures Creuses a presequelectionner pour une regulation
 * automatique (chauffe-eau, issue PR #57) : uniquement si c'est fiable, donc
 * en TIC Historique (PTEC standardise) et abonnement HC/HP ou Tempo. En TIC
 * Standard, la box ne peut pas garantir que ces index correspondent bien aux
 * heures creuses (libelle NGTF/EASFxx moins normalise) : renvoie 0, l'appelant
 * doit alors laisser le choix a l'utilisateur (et l'avertir).
 * HC/HP : {256}. Tempo : {256, 260, 264} (HC Bleu/Blanc/Rouge) - les trois
 * sont valables toute l'annee, pas seulement celle du jour (revue PR #57).
 * @return nombre d'index ecrits dans out (0 si pas fiable), max elements max.
 */
int energy_tariff_hc_index(uint16_t *out, int max);
char *energy_linky_json(void);

#ifdef __cplusplus
}
#endif
