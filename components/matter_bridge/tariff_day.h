#pragma once
// Decoupage de la journee tarifaire, sans dependance a l'ESP-IDF (testable sur PC).
#include <stdint.h>
#include <algorithm>

#define TARIFF_MAX_TRANSITIONS 8
#define TARIFF_MAX_CONTACT     11
#define TARIFF_MAX_PIECES      (1 + TARIFF_MAX_TRANSITIONS + TARIFF_MAX_CONTACT)
#define TARIFF_SNAP_MIN        10     // tolerance des bascules apprises (PS_TR_TOL_MIN)

typedef struct {
    uint16_t start, end;      // minutes, [start, end)
    bool     hc;
    int8_t   contact;         // 1 ferme, 0 ouvert, -1 inconnu
} tariff_piece_t;

/**
 * Coupe [0, 1440) aux bascules HC/HP (tr, triees, l'etat s'inversant a chacune)
 * et aux manoeuvres du contact (cm / cc, cn = 0 : inconnu). Tous les horaires
 * sont dans le meme repere. Une manoeuvre a moins de TARIFF_SNAP_MIN d'une
 * bascule est alignee dessus : les bascules sont apprises a quelques minutes
 * pres, ce qui creerait sinon un creneau parasite.
 * out : TARIFF_MAX_PIECES elements. Retourne le nombre de creneaux.
 */
static inline int tariff_cut_day(const int16_t *tr, int n, bool piece0_is_hc,
                                 const int16_t *cm, const bool *cc, int cn, tariff_piece_t *out)
{
    int16_t at[TARIFF_MAX_CONTACT];
    int16_t cuts[TARIFF_MAX_PIECES];
    int nc = 0;
    cuts[nc++] = 0;
    for (int i = 0; i < n; i++) cuts[nc++] = tr[i];
    for (int i = 0; i < cn; i++) {
        at[i] = cm[i];
        int best = TARIFF_SNAP_MIN + 1;
        for (int j = 0; j < n; j++) {
            int d = cm[i] > tr[j] ? cm[i] - tr[j] : tr[j] - cm[i];
            if (d > 720) d = 1440 - d;
            if (d < best) { best = d; at[i] = tr[j]; }
        }
        cuts[nc++] = at[i];
    }
    std::sort(cuts, cuts + nc);
    nc = (int)(std::unique(cuts, cuts + nc) - cuts);

    int k = 0;
    for (int i = 0; i < nc; i++) {
        tariff_piece_t p;
        p.start = (uint16_t)cuts[i];
        p.end = (uint16_t)(i + 1 < nc ? cuts[i + 1] : 1440);
        int passed = 0;
        for (int j = 0; j < n; j++) if (tr[j] <= p.start) passed++;
        p.hc = piece0_is_hc != ((passed & 1) != 0);
        // Derniere manoeuvre, en remontant au besoin a la veille
        p.contact = -1;
        int best = 1440;
        for (int j = 0; j < cn; j++) {
            int d = (p.start - at[j] + 1440) % 1440;
            if (d <= best) { best = d; p.contact = cc[j] ? 1 : 0; }
        }
        if (k > 0 && out[k - 1].hc == p.hc && out[k - 1].contact == p.contact) out[k - 1].end = p.end;
        else out[k++] = p;
    }
    return k;
}
