#pragma once
#include <stddef.h>
#include <stdint.h>

// Identifiants du calendrier tarifaire Matter (Commodity Tariff, issue #180).
//
// Un identifiant deja publie ne doit jamais designer un autre contenu (Matter
// 1.5.1, 9.12.5.10.1, 9.12.5.12.1 et 9.12.5.16.1) : il est donc calcule a
// partir du contenu. Le meme contenu redonne le meme identifiant, y compris
// apres un redemarrage, sans rien garder en NVS.
//
// Le SDK (GetListEntryById) arrete sa recherche au premier identifiant plus
// grand que celui demande : les listes DayEntries et TariffComponents doivent
// etre publiees par identifiant croissant.

// DayEntryID : contenu range tel quel (11 + 11 + 7 bits), donc sans collision
// possible. Croissant avec l'heure de debut, jamais nul (duree >= 1).
static inline uint32_t tariff_day_entry_id(uint16_t start_min, uint16_t duration_min, uint8_t days_of_week)
{
    return ((uint32_t)(start_min & 0x7FF) << 18) | ((uint32_t)(duration_min & 0x7FF) << 7) |
           (uint32_t)(days_of_week & 0x7F);
}

// Hachage FNV-1a 32 bits, alimente par mots de 32 bits.
#define TARIFF_HASH_INIT 2166136261u

static inline uint32_t tariff_hash_u32(uint32_t h, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        h ^= (v >> (8 * i)) & 0xFF;
        h *= 16777619u;
    }
    return h;
}

static inline uint32_t tariff_hash_ids(uint32_t h, const uint32_t *ids, size_t count)
{
    h = tariff_hash_u32(h, (uint32_t)count);
    for (size_t i = 0; i < count; i++) h = tariff_hash_u32(h, ids[i]);
    return h;
}

// DayPatternID, jamais nul.
static inline uint32_t tariff_day_pattern_id(uint8_t days_of_week, const uint32_t *entry_ids, size_t count)
{
    uint32_t h = tariff_hash_ids(tariff_hash_u32(TARIFF_HASH_INIT, days_of_week), entry_ids, count);
    return h ? h : 1;
}

// TariffComponentID a partir du hachage du contenu. Bit 31 : hors des
// identifiants fixes 1 a 10 de Commodity Metering. Bit 30 : HP, pour que les
// deux composantes soient toujours distinctes et dans l'ordre HC, HP.
static inline uint32_t tariff_component_id(uint32_t content_hash, bool is_hp)
{
    uint32_t h = (content_hash ^ (content_hash >> 30)) & 0x3FFFFFFFu;
    return 0x80000000u | (is_hp ? 0x40000000u : 0u) | h;
}
