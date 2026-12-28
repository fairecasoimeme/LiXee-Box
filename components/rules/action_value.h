#pragma once
// ============================================================================
// Valeur choisie d'une action d'appareil (regles, groupes d'actions) : position
// d'un volet, niveau en %, consigne en degC. Sans dependance a l'ESP-IDF
// (testable sur PC). La valeur est rangee dans l'unite affichee (20.5 pour
// 20,5 degC) et convertie ici en valeur envoyee (2050).
// ============================================================================
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct {
    double      lo, hi, step;
    double      scale;       // valeur envoyee = valeur affichee x scale
    const char *unit;
    bool        has_def;     // valeur du modele utilisable sans choix
    double      def;         // dans l'unite affichee
} action_adj_t;

/**
 * Reglage d'une action, false si sa valeur ne se choisit pas. rmin / rmax :
 * "min" / "max" du modele (egaux : absents). ip : appareil IP, dont le modele
 * fixe lui-meme l'unite des consignes.
 */
static inline bool action_adjust(int command, int32_t value, int rmin, int rmax, bool ip, action_adj_t *o)
{
    const bool range = rmin < rmax;
    o->scale = 1;
    o->step = 1;
    o->unit = "%";
    o->has_def = true;
    switch (command) {
    case 251: case 252:              // volet : la valeur du modele (0) le fermerait
        o->lo = 0; o->hi = 100;
        o->has_def = false;
        break;
    case 253:                        // niveau (variateur, routeur solaire, ampoule)
        o->lo = range ? rmin : 0;
        o->hi = range ? rmax : 100;
        break;
    case 311:                        // chaud et froid : modeles a temperatures fixes ("18°C")
        if (!range) return false;
        // fallthrough
    case 314: case 315:              // consigne froid, consigne chaud
        if (ip) return false;
        o->lo = range ? rmin : (command == 314 ? 16 : 7);
        o->hi = range ? rmax : (command == 314 ? 32 : 30);
        o->scale = 100;
        o->step = 0.5;
        o->unit = "\xC2\xB0" "C";
        break;
    default:
        return false;
    }
    o->def = o->has_def ? value / o->scale : 0;
    return true;
}

/**
 * Valeur a envoyer pour le texte enregistre dans l'action, bornee.
 * Retourne 1 (*raw rempli), 0 si aucune valeur n'est choisie, -1 si illisible.
 */
static inline int action_adjust_raw(const action_adj_t *o, const char *text, long *raw)
{
    char buf[32];
    size_t n = 0;
    if (!text) return 0;
    while (*text == ' ') text++;
    for (; text[n] && n < sizeof(buf) - 1; n++) buf[n] = text[n] == ',' ? '.' : text[n];
    buf[n] = '\0';
    if (!n) return 0;
    char *end;
    double v = strtod(buf, &end);
    while (*end == ' ') end++;
    if (end == buf || *end || !isfinite(v)) return -1;
    // Consigne donnee en centiemes, comme dans le modele (2100) : 21 degC
    if (o->scale > 1 && v > o->scale) v /= o->scale;
    if (v < o->lo) v = o->lo;
    if (v > o->hi) v = o->hi;
    *raw = lround(v * o->scale);
    return 1;
}
