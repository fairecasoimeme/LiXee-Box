#pragma once
// ============================================================================
// Comparaisons des conditions de regles, et valeur prise dans une variable
// virtuelle : "{var:Nom}". Sans dependance a l'ESP-IDF (testable sur PC).
// ============================================================================
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * Coefficient d'un modele, range en simple precision, rendu a sa valeur
 * decimale : 0,01 et non 0,0099999998 (2150 x 0,01 donne alors 21,5).
 */
static inline double coef_dec(float k)
{
    char b[24];
    snprintf(b, sizeof(b), "%.7g", (double)k);
    return strtod(b, NULL);
}

/** Egalite a l'arrondi du calcul pres (0,3 = 3 x 0,1), exacte pour des entiers. */
static inline bool num_near(double a, double b)
{
    if (a == b) return true;
    if (a == floor(a) && b == floor(b)) return false;   // index : pas de tolerance
    return fabs(a - b) <= 1e-14 * fmax(1.0, fmax(fabs(a), fabs(b)));
}

static inline bool cmp_num(const char *op, double a, double b)
{
    bool eq = num_near(a, b);
    if (!strcmp(op, "==")) return eq;
    if (!strcmp(op, "!=")) return !eq;
    if (!strcmp(op, "<"))  return a < b && !eq;
    if (!strcmp(op, "<=")) return a < b || eq;
    if (!strcmp(op, ">"))  return a > b && !eq;
    if (!strcmp(op, ">=")) return a > b || eq;
    return false;
}

/** Nom de la variable si s vaut exactement "{var:Nom}" (espaces autour admis). */
static inline bool var_ref_name(const char *s, char *name, size_t len)
{
    while (*s == ' ') s++;
    if (strncmp(s, "{var:", 5) != 0) return false;
    s += 5;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') n--;
    if (n < 2 || s[n - 1] != '}' || n - 1 >= len) return false;
    n--;
    memcpy(name, s, n);
    name[n] = '\0';
    return true;
}

/** Retire l'unite (et les espaces) a la fin d'une valeur affichee : "21.50 °C" -> "21.50". */
static inline void strip_unit(char *s, const char *unit)
{
    while (*unit == ' ') unit++;
    size_t l = strlen(s), u = strlen(unit);
    while (l && s[l - 1] == ' ') l--;
    if (u && l > u && strncmp(s + l - u, unit, u) == 0) l -= u;
    while (l && s[l - 1] == ' ') l--;
    s[l] = '\0';
}
