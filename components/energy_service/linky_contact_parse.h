#pragma once
// Decodage de PJOURF+1, sans dependance a l'ESP-IDF (testable sur PC).
#include "linky_contact.h"
#include <string.h>

/**
 * PJOURF+1 : 11 blocs "HHMMSSSS" separes par un espace, completes par
 * "NONUTILE". Bits 15-14 de SSSS : 10 ouvert, 11 ferme, 00 aucune manoeuvre,
 * 01 idem hors contrat Tempo (Enedis-NOI-CPT_54E, 6.2.3.22).
 *
 * Le ZLinky n'envoie que 72 caracteres, soit 8 blocs : sans "NONUTILE" ni 11e
 * bloc, la fin de la journee est inconnue et le profil est refuse.
 */
static inline bool linky_contact_parse(const uint8_t *s, size_t len, linky_contact_day_t *out)
{
    int16_t minute[LINKY_CONTACT_MAX];
    int8_t  state[LINKY_CONTACT_MAX];       // 1 ferme, 0 ouvert, -1 aucune manoeuvre
    int n = 0;
    bool complete = false;
    size_t pos = 0;
    while (n < LINKY_CONTACT_MAX) {
        while (pos < len && s[pos] == ' ') pos++;
        size_t left = len - pos;
        if (left == 0 || s[pos] == '\0') break;
        // "NONUTILE" peut etre coupe par la limite du ZLinky
        if (memcmp(&s[pos], "NONUTILE", left < 8 ? left : 8) == 0) { complete = true; break; }
        if (left < 8) return false;
        uint32_t v = 0;
        int hhmm = 0;
        for (int i = 0; i < 8; i++) {
            char c = (char)s[pos + i];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (i >= 4 && c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return false;
            if (i < 4) hhmm = hhmm * 10 + d;
            else v = (v << 4) | (uint32_t)d;
        }
        pos += 8;
        if (hhmm / 100 > 23 || hhmm % 100 > 59) return false;
        int16_t m = (int16_t)(hhmm / 100 * 60 + hhmm % 100);
        if (n > 0 && m <= minute[n - 1]) return false;
        minute[n] = m;
        state[n] = (v & 0x8000) ? ((v & 0x4000) ? 1 : 0) : -1;
        n++;
    }
    if (!complete && n < LINKY_CONTACT_MAX) return false;

    // Etat a 00:00 : celui de la derniere manoeuvre (meme profil la veille)
    int cur = -1;
    for (int i = 0; i < n; i++) if (state[i] >= 0) cur = state[i];
    if (cur < 0) return false;              // jamais pilote : etat inconnu
    memset(out, 0, sizeof(*out));           // compare par memcmp
    for (int i = 0; i < n; i++) {
        if (state[i] < 0 || state[i] == cur) continue;
        cur = state[i];
        out->minute[out->count] = minute[i];
        out->closed[out->count] = cur != 0;
        out->count++;
    }
    if (out->count == 0) {
        out->count = 1;
        out->closed[0] = cur != 0;
    }
    return true;
}
