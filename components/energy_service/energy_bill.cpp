// ============================================================================
// Verifier une facture (page Energie > Economies) - voir energy_service.h
//
// Les factures d'electricite vont d'un releve a l'autre (du 14/10 au 13/12...),
// pas du 1er au 1er. Pour une periode donnee, par index de l'abonnement :
//   - index de debut : minuit du premier jour ; index de fin : minuit apres le
//     dernier jour (l'index du lendemain), ou l'index actuel si la facture
//     finit aujourd'hui ;
//   - index fige par l'archive ("i" des fichiers dy_, ecrit chaque nuit), sinon
//     reconstitue : index actuel moins les consommations archivees depuis ce
//     jour. Une coupure de la box ne perd rien (la consommation de la panne va
//     au jour du retour) : le total est juste, seule la repartition entre les
//     jours qui encadrent la coupure peut etre decalee ;
//   - cout avec la grille de la box : energie (prix TTC des index), accise,
//     abonnement et CTA au prorata des jours.
// ============================================================================
#include "energy_service.h"
#include "energy_archive.h"
#include "energy_internal.h"
#include "energy_history.h"
#include "ntp_sync.h"
#include "esp_heap_caps.h"
#include "cJSON.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BILL_MAX_DAYS   400          // periode facturee
#define BILL_BACK_DAYS  430          // premier jour au plus loin
#define BILL_MAX_IDX    6            // Tempo : 6 index

// Jours depuis le 01/01/1970 (calendrier civil)
static int32_t days_of(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_of(int32_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const int doe = z - era * 146097;
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yoe + era * 400 + (*m <= 2);
}

static bool ymd_valid(uint32_t ymd, int32_t *out)
{
    int y = (int)(ymd / 10000), m = (int)(ymd / 100 % 100), d = (int)(ymd % 100);
    if (y < 2020 || y > 2100 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    int32_t z = days_of(y, m, d);
    int y2, m2, d2;
    civil_of(z, &y2, &m2, &d2);
    if (y2 != y || m2 != m || d2 != d) return false;     // 31/11...
    *out = z;
    return true;
}

static char *error_json(const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "error", msg);
    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);
    return s;
}

static double r1(double v) { return round(v * 10.0) / 10.0; }

/**
 * Premier jour archive du compteur (jours d'avant : totaux par mois seulement,
 * l'archive jour par jour recopie a sa creation les 31 jours de l'anneau).
 * -1 sans archive.
 */
static int32_t first_day_of(uint64_t zl)
{
    uint32_t f = energy_archive_first_day();
    if (!f) return -1;
    char id[20];
    snprintf(id, sizeof(id), "%016llX", (unsigned long long)zl);
    int y = (int)(f / 10000), m = (int)(f / 100 % 100);
    for (int n = 0; n < 36; n++) {                       // le compteur a pu arriver apres
        cJSON *doc = energy_archive_load('d', (uint32_t)(y * 100 + m));
        const cJSON *de = cJSON_GetObjectItem(cJSON_GetObjectItem(doc, "e"), id);
        int best = 0;
        const cJSON *dd;
        cJSON_ArrayForEach(dd, de) {
            int v = dd->string ? atoi(dd->string) : 0;
            if (v >= 1 && v <= 31 && dd->child && (!best || v < best)) best = v;
        }
        cJSON_Delete(doc);
        if (best) return days_of(y, m, best) + 1;          // premier jour peut-etre partiel
        if (++m > 12) { m = 1; y++; }
    }
    return -1;
}

static void iso_of(int32_t z, char *out, size_t len)
{
    int y, m, d;
    civil_of(z, &y, &m, &d);
    snprintf(out, len, "%04d-%02d-%02d", y, m, d);
}

char *energy_bill_info_json(void)
{
    cJSON *r = cJSON_CreateObject();
    const uint64_t zl = es_zlinky();
    int32_t f = zl ? first_day_of(zl) : -1;
    if (f >= 0) {
        char s[32];
        iso_of(f, s, sizeof(s));
        cJSON_AddStringToObject(r, "availableFrom", s);
    } else {
        cJSON_AddNullToObject(r, "availableFrom");
    }
    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);
    return s;
}
static double r2(double v) { return round(v * 100.0) / 100.0; }

char *energy_bill_json(uint32_t from_ymd, uint32_t to_ymd)
{
    const uint64_t zl = es_zlinky();
    if (!zl) return error_json("Aucun Linky configuré (Config Énergie)");
    struct tm now;
    if (!ntp_sync_is_synced() || ntp_sync_get_local_time(&now) != ESP_OK)
        return error_json("Heure de la box inconnue");
    const int32_t today = days_of(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday);
    int32_t d0, d1;
    if (!ymd_valid(from_ymd, &d0) || !ymd_valid(to_ymd, &d1)) return error_json("Dates invalides");
    if (d1 < d0) return error_json("La fin de la facture précède son début");
    if (d1 > today) return error_json("La facture finit après aujourd'hui");
    if (d1 - d0 + 1 > BILL_MAX_DAYS) return error_json("Période de plus de 400 jours");
    if (today - d0 > BILL_BACK_DAYS) return error_json("Début trop ancien pour l'archive");
    // Avant l'archive jour par jour : pas de verification (totaux par mois seulement)
    const int32_t first = first_day_of(zl);
    if (first < 0) return error_json("La box n'a pas encore de consommation archivée jour par jour");
    if (d0 < first) {
        char msg[160];
        int fy, fm, fd;
        civil_of(first, &fy, &fm, &fd);
        snprintf(msg, sizeof(msg), "Vérification possible pour une facture qui commence le %02d/%02d/%04d ou après : "
                 "la box n'a pas de relevé jour par jour avant cette date", fd, fm, fy);
        return error_json(msg);
    }

    // Index de l'abonnement
    uint16_t attrs[BILL_MAX_IDX];
    const int na = energy_tariff_periods(attrs, BILL_MAX_IDX);
    if (na <= 0) return error_json("Abonnement du Linky inconnu");

    // Jours suivis : du premier jour de la facture a aujourd'hui
    const int n = today - d0 + 1;
    int32_t (*e)[BILL_MAX_IDX] = (int32_t (*)[BILL_MAX_IDX])heap_caps_calloc(n, sizeof(*e), MALLOC_CAP_SPIRAM);
    int32_t (*fi)[BILL_MAX_IDX] = (int32_t (*)[BILL_MAX_IDX])heap_caps_calloc(n, sizeof(*fi), MALLOC_CAP_SPIRAM);
    uint8_t *has_e = (uint8_t *)heap_caps_calloc(n, 1, MALLOC_CAP_SPIRAM);
    uint8_t *has_i = (uint8_t *)heap_caps_calloc(n, 1, MALLOC_CAP_SPIRAM);   // bit a : index a fige
    if (!e || !fi || !has_e || !has_i) {
        free(e); free(fi); free(has_e); free(has_i);
        return error_json("Mémoire insuffisante");
    }

    // Archive : un fichier dy_ par mois
    char id[20];
    snprintf(id, sizeof(id), "%016llX", (unsigned long long)zl);
    int y, m, d;
    civil_of(d0, &y, &m, &d);
    for (;;) {
        cJSON *doc = energy_archive_load('d', (uint32_t)(y * 100 + m));
        const cJSON *de = cJSON_GetObjectItem(cJSON_GetObjectItem(doc, "e"), id);
        const cJSON *di = cJSON_GetObjectItem(cJSON_GetObjectItem(doc, "i"), id);
        for (int dd = 1; dd <= 31; dd++) {
            const int32_t z = days_of(y, m, dd);
            int yy, mm, dx;
            civil_of(z, &yy, &mm, &dx);
            if (mm != m || z < d0 || z >= today) continue;    // aujourd'hui : l'anneau, plus frais
            const int k = z - d0;
            char key[4];
            snprintf(key, sizeof(key), "%d", dd);
            const cJSON *ve = cJSON_GetObjectItem(de, key), *vi = cJSON_GetObjectItem(di, key);
            for (int a = 0; a < na; a++) {
                char ak[8];
                snprintf(ak, sizeof(ak), "%u", attrs[a]);
                const cJSON *x = cJSON_GetObjectItem(ve, ak);
                if (cJSON_IsNumber(x)) { e[k][a] = (int32_t)x->valuedouble; has_e[k] = 1; }
                x = cJSON_GetObjectItem(vi, ak);
                if (cJSON_IsNumber(x)) { fi[k][a] = (int32_t)x->valuedouble; has_i[k] |= (uint8_t)(1u << a); }
            }
            if (ve && ve->child) has_e[k] = 1;
        }
        cJSON_Delete(doc);
        if (y * 100 + m >= (now.tm_year + 1900) * 100 + now.tm_mon + 1) break;
        if (++m > 12) { m = 1; y++; }
    }

    // Index actuel et consommation du jour (anneau des jours)
    int32_t cur[BILL_MAX_IDX] = {};
    uint8_t has_cur = 0;
    energy_history_lock();
    const energy_history_t *h = energy_history_find(zl);
    if (h) {
        const int ts = now.tm_mday - 1;
        for (int a = 0; a < na; a++) {
            for (int i = 0; i < h->attr_count; i++) {
                if (h->attr_ids[i] != attrs[a]) continue;
                if (h->days.last_mask & (1u << i)) { cur[a] = h->days.last.values[i]; has_cur |= (uint8_t)(1u << a); }
                if (h->days.ref_slot == ts) {
                    e[n - 1][a] = h->days.graph[ts].values[i];
                    if (h->days.ref_mask & (1u << i)) { fi[n - 1][a] = h->days.ref.values[i]; has_i[n - 1] |= (uint8_t)(1u << a); }
                }
            }
        }
        has_e[n - 1] = 1;
    }
    energy_history_unlock();
    if (!has_cur) {
        free(e); free(fi); free(has_e); free(has_i);
        return error_json("Index du Linky pas encore reçus");
    }

    // Index a minuit du jour k (k = n : maintenant)
    const int ks = 0, ke = d1 - d0 + 1;

    // Donnees completes exigees : un jour sans releve (box arretee) fausserait
    // la periode si la coupure deborde sur une borne
    {
        char msg[200];
        int nm = 0, len = 0;
        for (int k = ks; k < ke && k < n; k++) {
            // Jour a 0 kWh (non ecrit dans l'archive) : complet si ses deux
            // minuits ont un index fige (box en marche du debut a la fin)
            if (has_e[k] || (has_i[k] && k + 1 < n && has_i[k + 1])) continue;
            if (nm++ < 8) {
                int yy, mm, dd;
                civil_of(d0 + k, &yy, &mm, &dd);
                len += snprintf(msg + len, sizeof(msg) - len, "%s%02d/%02d", nm > 1 ? ", " : "", dd, mm);
                if (len >= (int)sizeof(msg)) len = sizeof(msg) - 1;
            }
        }
        if (nm) {
            char err[300];
            snprintf(err, sizeof(err), "Comparaison impossible : la box n'a pas de relevé pour %d jour%s de la facture (%s%s)",
                     nm, nm > 1 ? "s" : "", msg, nm > 8 ? "…" : "");
            free(e); free(fi); free(has_e); free(has_i);
            return error_json(err);
        }
    }
    cJSON *root = cJSON_CreateObject();
    {
        char s[32];
        civil_of(d0, &y, &m, &d);
        snprintf(s, sizeof(s), "%04d-%02d-%02d", y, m, d);
        cJSON_AddStringToObject(root, "from", s);
        civil_of(d1, &y, &m, &d);
        snprintf(s, sizeof(s), "%04d-%02d-%02d", y, m, d);
        cJSON_AddStringToObject(root, "to", s);
    }
    const int days = d1 - d0 + 1;
    cJSON_AddNumberToObject(root, "days", days);
    cJSON_AddBoolToObject(root, "ongoing", ke == n);              // facture qui finit aujourd'hui
    cJSON *ca = cJSON_AddArrayToObject(root, "cadrans");
    double tot_kwh = 0, energy_eur = 0;
    bool start_frozen = true, end_frozen = true;            // fin du jour : index actuel, lu
    for (int a = 0; a < na; a++) {
        if (!(has_cur & (1u << a))) continue;
        double idx[2];
        bool frozen[2];
        const int ks2[2] = { ks, ke };
        for (int q = 0; q < 2; q++) {
            const int k = ks2[q];
            if (k < n && (has_i[k] & (1u << a))) {
                idx[q] = fi[k][a];
                frozen[q] = true;
            } else {
                double v = cur[a];
                for (int j = k; j < n; j++) v -= e[j][a];
                idx[q] = v;
                frozen[q] = k == n;                                  // index actuel : lu, pas reconstitue
            }
        }
        if (!frozen[0]) start_frozen = false;
        if (!frozen[1]) end_frozen = false;
        const double kwh = (idx[1] - idx[0]) / 1000.0;
        const double price = es_price(attrs[a]);
        char label[32];
        energy_tariff_label(attrs[a], label, sizeof(label));
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "attr", attrs[a]);
        cJSON_AddStringToObject(o, "label", label);
        cJSON_AddNumberToObject(o, "start", r1(idx[0] / 1000.0));
        cJSON_AddNumberToObject(o, "end", r1(idx[1] / 1000.0));
        cJSON_AddBoolToObject(o, "startFrozen", frozen[0]);
        cJSON_AddBoolToObject(o, "endFrozen", frozen[1]);
        cJSON_AddNumberToObject(o, "kwh", r1(kwh));
        cJSON_AddNumberToObject(o, "price", price);
        cJSON_AddNumberToObject(o, "priceHT", price / es_vat_factor(NULL));
        cJSON_AddNumberToObject(o, "eur", r2(kwh * price));
        cJSON_AddItemToArray(ca, o);
        tot_kwh += kwh;
        energy_eur += kwh * price;
    }
    cJSON_AddNumberToObject(root, "kwh", r1(tot_kwh));

    // Fiabilite : jours de la facture a index fige, jours sans consommation archivee
    int frozen_days = 0;
    cJSON *empty = cJSON_CreateArray();
    int n_empty = 0;
    for (int k = ks; k < ke && k < n; k++) {
        if (has_i[k]) frozen_days++;
        if (!has_e[k]) {
            if (n_empty++ < 12) {
                char s[32];
                civil_of(d0 + k, &y, &m, &d);
                snprintf(s, sizeof(s), "%04d-%02d-%02d", y, m, d);
                cJSON_AddItemToArray(empty, cJSON_CreateString(s));
            }
        }
    }
    cJSON *cov = cJSON_AddObjectToObject(root, "coverage");
    cJSON_AddNumberToObject(cov, "frozenDays", frozen_days);
    cJSON_AddBoolToObject(cov, "startFrozen", start_frozen);
    cJSON_AddBoolToObject(cov, "endFrozen", end_frozen);
    cJSON_AddNumberToObject(cov, "emptyCount", n_empty);
    cJSON_AddItemToObject(cov, "empty", empty);

    // Cout avec la grille de la box
    double abo_m, cspe, cta_m;
    es_tariff_costs(&abo_m, &cspe, &cta_m);
    const double frac = days * 12.0 / 365.0;                       // mois au prorata des jours
    cJSON *cost = cJSON_AddObjectToObject(root, "cost");
    cJSON_AddNumberToObject(cost, "energy", r2(energy_eur));
    cJSON_AddNumberToObject(cost, "accise", r2(tot_kwh * cspe));
    cJSON_AddNumberToObject(cost, "abo", r2(abo_m * frac));
    cJSON_AddNumberToObject(cost, "cta", r2(cta_m * frac));
    cJSON_AddNumberToObject(cost, "total", r2(energy_eur + tot_kwh * cspe + (abo_m + cta_m) * frac));
    cJSON_AddBoolToObject(cost, "pricesMissing", energy_eur <= 0 && tot_kwh > 0);
    // Prix saisis HT : lignes de la facture hors TVA, puis TVA et TTC
    bool ht = false;
    const double vf = es_vat_factor(&ht);
    cJSON_AddBoolToObject(cost, "ht", ht);
    if (ht && vf > 0) {
        cJSON_AddNumberToObject(cost, "vatRate", r2((vf - 1.0) * 100.0));
        cJSON_AddNumberToObject(cost, "energyHT", r2(energy_eur / vf));
        cJSON_AddNumberToObject(cost, "acciseHT", r2(tot_kwh * cspe / vf));
        cJSON_AddNumberToObject(cost, "aboHT", r2(abo_m * frac / vf));
        cJSON_AddNumberToObject(cost, "ctaHT", r2(cta_m * frac / vf));
        const double tot = energy_eur + tot_kwh * cspe + (abo_m + cta_m) * frac;
        cJSON_AddNumberToObject(cost, "totalHT", r2(tot / vf));
        cJSON_AddNumberToObject(cost, "vat", r2(tot - tot / vf));
        cJSON_AddNumberToObject(cost, "cspeHT", cspe / vf);
    }

    free(e); free(fi); free(has_e); free(has_i);
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}
