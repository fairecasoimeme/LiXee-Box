#pragma once
// ============================================================================
// Consigne envoyee a la clim par un thermostat virtuel (issue #193). Sans
// dependance a l'ESP-IDF (testable sur PC) : A est l'action d'un modele
// (command, value, endpoint, rmin, rmax).
//   - action "consigne" (314 froid, 315 chaud, 311 les deux) : temperature choisie
//     dans la zone, a defaut celle du modele ;
//   - mode HEAT ou COOL (310) : consigne facultative, envoyee juste apres par
//     l'action "consigne" du meme appareil.
// Appareils IP : leur modele fixe l'unite des consignes, rien ne se regle ici.
// ============================================================================
#include "action_value.h"

#define THERMO_CMD_MODE      310
#define THERMO_CMD_SP_BOTH   311
#define THERMO_CMD_SP_COOL   314
#define THERMO_CMD_SP_HEAT   315

typedef struct {
    char         kind;       // 'h' chaud, 'c' froid, 'b' les deux
    bool         field;      // temperature a choisir dans la zone
    bool         optional;   // mode : la consigne peut rester vide
    int          idx;        // action qui porte la consigne
    action_adj_t adj;        // bornes et pas (si field)
} thermo_sp_t;

typedef struct {
    int     n;               // 1 ou 2 envois
    int     idx[2];
    int32_t val[2];
    int     sp;              // envoi qui porte une consigne, -1 aucun
} thermo_plan_t;

static inline bool thermo_is_setpoint(int command)
{
    return command == THERMO_CMD_SP_BOTH || command == THERMO_CMD_SP_COOL || command == THERMO_CMD_SP_HEAT;
}

/** Consigne reglable avec l'action i, false si elle n'en porte pas. */
template <typename A>
static bool thermo_setpoint(const A *a, int n, int i, bool ip, thermo_sp_t *o)
{
    if (ip || i < 0 || i >= n) return false;
    const int cmd = a[i].command;
    o->idx = i;
    o->optional = false;
    if (thermo_is_setpoint(cmd)) {
        o->kind = cmd == THERMO_CMD_SP_HEAT ? 'h' : cmd == THERMO_CMD_SP_COOL ? 'c' : 'b';
        o->field = action_adjust(cmd, a[i].value, a[i].rmin, a[i].rmax, false, &o->adj);   // "18°C" : fixe
        return true;
    }
    if (cmd != THERMO_CMD_MODE || (a[i].value != 3 && a[i].value != 4)) return false;
    o->kind = a[i].value == 4 ? 'h' : 'c';
    o->optional = true;
    const int want[2] = { a[i].value == 4 ? THERMO_CMD_SP_HEAT : THERMO_CMD_SP_COOL, THERMO_CMD_SP_BOTH };
    for (int w = 0; w < 2; w++) {
        for (int k = 0; k < n; k++) {
            if (a[k].command != want[w]) continue;
            if (a[k].endpoint && a[i].endpoint && a[k].endpoint != a[i].endpoint) continue;
            const bool range = a[k].rmin < a[k].rmax;
            // Modele a temperatures fixes : meme commande, bornes usuelles d'une clim
            o->field = action_adjust(want[w], a[k].value, range ? a[k].rmin : (w ? 16 : 0),
                                     range ? a[k].rmax : (w ? 30 : 0), false, &o->adj);
            o->idx = k;
            if (o->field) return true;
        }
    }
    return false;
}

/** Envois de l'action i avec la temperature v de la zone (NAN : non choisie). */
template <typename A>
static void thermo_plan(const A *a, int n, int i, float v, bool ip, thermo_plan_t *p)
{
    p->n = 1;
    p->idx[0] = i;
    p->val[0] = a[i].value;
    p->sp = -1;
    thermo_sp_t s;
    if (!thermo_setpoint(a, n, i, ip, &s)) return;
    if (!s.optional) p->sp = 0;
    if (!s.field || !isfinite(v)) return;
    double d = v < s.adj.lo ? s.adj.lo : (v > s.adj.hi ? s.adj.hi : v);
    int k = s.optional ? 1 : 0;
    p->idx[k] = s.idx;
    p->val[k] = (int32_t)lround(d * s.adj.scale);
    p->n = k + 1;
    p->sp = k;
}
