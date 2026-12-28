#pragma once
// ============================================================================
// Action "thermostat" des regles et des groupes d'actions : operation et
// consigne. Sans dependance a l'ESP-IDF (testable sur PC).
// ============================================================================
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define THERMO_ACT_SP_MIN  5
#define THERMO_ACT_SP_MAX  30

/** Rang de l'operation (thermo_rule_op_t), -1 si inconnue. Vide : consigne. */
static inline int thermo_act_op(const char *op)
{
    static const char *const OPS[] = { "set", "auto", "on", "off", "frost", "unfrost" };
    if (!op[0]) return 0;
    for (int i = 0; i < (int)(sizeof(OPS) / sizeof(OPS[0])); i++)
        if (!strcmp(op, OPS[i])) return i;
    return -1;
}

/**
 * Consigne en centiemes de degre depuis un texte deja substitue : "20", "20,5",
 * ou la valeur affichee d'une variable ("20.5 °C"). false si ce n'est pas une
 * temperature de 5 a 30 °C : la consigne n'est alors pas touchee.
 */
static inline bool thermo_act_setpoint(const char *s, int *centi)
{
    char t[24];
    while (*s == ' ') s++;
    size_t n = strlen(s);
    if (n == 0 || n >= sizeof(t)) return false;
    memcpy(t, s, n + 1);
    for (char *c = t; *c; c++) if (*c == ',') *c = '.';
    if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) return false;
    char *end;
    double v = strtod(t, &end);
    if (end == t || !isfinite(v)) return false;
    while (*end == ' ') end++;
    if (!strncmp(end, "\xC2\xB0", 2)) end += 2;
    if (*end == 'C') end++;
    while (*end == ' ') end++;
    if (*end || v < THERMO_ACT_SP_MIN || v > THERMO_ACT_SP_MAX) return false;
    *centi = (int)lround(v * 100.0);
    return true;
}
