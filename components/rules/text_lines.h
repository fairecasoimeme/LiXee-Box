#pragma once
// Lignes d'un texte, sans dependance ESP-IDF (testable sur PC).

#include <string.h>

/** Vrai si `line` est deja une ligne entiere de `text` (lignes separees par \n). */
static inline bool text_has_line(const char *text, const char *line)
{
    size_t n = strlen(line);
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && memcmp(p, line, n) == 0) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}
