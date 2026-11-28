// ============================================================================
// Historique marche / arret des prises - voir onoff_history.h
// ============================================================================

#include "onoff_history.h"
#include "config_manager.h"
#include "ntp_sync.h"
#include "energy_archive.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "cJSON.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "ONOFF_HST";

#define OH_PATH         "/littlefs/hst/onoff.bin"
#define OH_TMP          "/littlefs/hst/tmpOnoff.bin"
#define OH_MAGIC        0x31484F4Fu            // "OOH1"
#define OH_MAX_DEV      16                     // voies gardees dans l'historique
#define OH_MAX_CFG      6                      // prises affichables (Config Energie)
#define OH_HOURS        48                     // heures gardees a la minute
#define SAVE_PERIOD_US  (15LL * 60 * 1000000)  // enregistrement au plus tous les 1/4 h

typedef struct {
    uint32_t key;                              // heure (aaaammjjhh), 0 = vide
    uint8_t  sw;                               // commutations dans l'heure
    uint8_t  pad[3];
    uint64_t bits;                             // bit m : minute m allumee
} oh_hour_t;

typedef struct {
    uint64_t  ieee;
    uint8_t   ep;
    int8_t    state;                           // -1 inconnu, 0 eteint, 1 allume
    uint8_t   pad[2];
    uint32_t  since;                           // dernier changement (epoch), 0 inconnu
    uint32_t  seen;                            // dernier rapport (epoch), 0 inconnu
    uint32_t  first;                           // premier etat connu (epoch) : debut de l'historique
    uint32_t  date[31];                        // jour de la ligne (aaaammjj, 0 = vide)
    uint8_t   on[31][24];                      // minutes allumees par heure
    uint8_t   sw[31][24];                      // commutations par heure
    oh_hour_t hr[OH_HOURS];
} oh_dev_t;

typedef struct {
    uint32_t magic;
    uint16_t dev_size;                         // sizeof(oh_dev_t) : format du fichier
    uint16_t count;
} oh_file_hdr_t;

static oh_dev_t *s_dev;                        // PSRAM
static int s_count;
static SemaphoreHandle_t s_lock;
static bool s_dirty;
static int64_t s_last_save;
static int s_last_min = -1;                    // minute deja relevee
static uint32_t s_last_hour;                   // heure du dernier releve (aaaammjjhh)
static onoff_history_name_cb_t s_name_cb;

static uint32_t ymd(const struct tm *t) { return (uint32_t)((t->tm_year + 1900) * 10000 + (t->tm_mon + 1) * 100 + t->tm_mday); }

static bool local_time(struct tm *t, time_t *epoch)
{
    if (!ntp_sync_is_synced()) return false;
    time_t now = time(NULL);
    if (epoch) *epoch = now;
    localtime_r(&now, t);
    return true;
}

/** Jour decale de delta jours (calendrier, juste aux changements d'heure). */
static void shift_day(const struct tm *t, int delta, struct tm *out)
{
    *out = *t;
    out->tm_mday += delta;
    out->tm_hour = 12;
    out->tm_min = out->tm_sec = 0;
    out->tm_isdst = -1;
    mktime(out);
}

static int popcount64(uint64_t v)
{
    int n = 0;
    while (v) { v &= v - 1; n++; }
    return n;
}

static void clear_dev(oh_dev_t *d, uint64_t ieee, uint8_t ep)
{
    memset(d, 0, sizeof(*d));
    d->ieee = ieee;
    d->ep = ep;
    d->state = -1;
}

static oh_dev_t *find_dev(uint64_t ieee, uint8_t ep)
{
    for (int i = 0; i < s_count; i++) if (s_dev[i].ieee == ieee && s_dev[i].ep == ep) return &s_dev[i];
    return NULL;
}

/** Prises configurees (IEEE separes par des virgules), sans doublon. */
static int configured(uint64_t out[OH_MAX_CFG])
{
    const char *s = cfg_get_general()->plugs;
    int n = 0;
    while (*s && n < OH_MAX_CFG) {
        while (*s == ',' || *s == ' ') s++;
        const char *b = s;
        while (*s && *s != ',') s++;
        size_t len = (size_t)(s - b);
        while (len && b[len - 1] == ' ') len--;
        if (len != 16) continue;
        bool hex = true;
        for (size_t i = 0; i < len; i++) if (!isxdigit((unsigned char)b[i])) hex = false;
        if (!hex) continue;
        char tmp[17];
        memcpy(tmp, b, 16);
        tmp[16] = '\0';
        uint64_t ieee = strtoull(tmp, NULL, 16);
        bool dup = !ieee;
        for (int i = 0; i < n; i++) if (out[i] == ieee) dup = true;
        if (!dup) out[n++] = ieee;
    }
    return n;
}

/**
 * Emplacement d'une voie : existant, libre, ou celui de la voie non affichee
 * la moins recemment entendue.
 */
static oh_dev_t *slot_for(uint64_t ieee, uint8_t ep, const uint64_t *cfg, int ncfg)
{
    oh_dev_t *d = find_dev(ieee, ep);
    if (d) return d;
    if (s_count < OH_MAX_DEV) {
        d = &s_dev[s_count++];
        clear_dev(d, ieee, ep);
        return d;
    }
    oh_dev_t *old = NULL;
    for (int i = 0; i < s_count; i++) {
        bool used = false;
        for (int k = 0; k < ncfg; k++) if (cfg[k] == s_dev[i].ieee) used = true;
        if (!used && (!old || s_dev[i].seen < old->seen)) old = &s_dev[i];
    }
    if (old) clear_dev(old, ieee, ep);
    return old;
}

/** Heure 'key' de la voie (creee a la place de la plus ancienne si absente). */
static oh_hour_t *hour_slot(oh_dev_t *d, uint32_t key)
{
    oh_hour_t *old = &d->hr[0];
    for (int i = 0; i < OH_HOURS; i++) {
        if (d->hr[i].key == key) return &d->hr[i];
        if (d->hr[i].key < old->key) old = &d->hr[i];
    }
    memset(old, 0, sizeof(*old));
    old->key = key;
    return old;
}

/** Ligne du jour de t (remise a vide si elle porte un autre jour). */
static int day_row(oh_dev_t *d, const struct tm *t)
{
    int idx = t->tm_mday - 1;
    uint32_t day = ymd(t);
    if (d->date[idx] != day) {
        memset(d->on[idx], 0, sizeof(d->on[idx]));
        memset(d->sw[idx], 0, sizeof(d->sw[idx]));
        d->date[idx] = day;
    }
    return idx;
}

/** Minute courante allumee : bit de la minute et total de l'heure. */
static void mark_minute(oh_dev_t *d, const struct tm *t)
{
    oh_hour_t *h = hour_slot(d, ymd(t) * 100 + (uint32_t)t->tm_hour);
    h->bits |= 1ULL << t->tm_min;
    d->on[day_row(d, t)][t->tm_hour] = (uint8_t)popcount64(h->bits);
}

static void count_switch(oh_dev_t *d, const struct tm *t)
{
    oh_hour_t *h = hour_slot(d, ymd(t) * 100 + (uint32_t)t->tm_hour);
    if (h->sw < 0xFF) h->sw++;
    int idx = day_row(d, t);
    if (d->sw[idx][t->tm_hour] < 0xFF) d->sw[idx][t->tm_hour]++;
}

// ----------------------------------------------------------------------------
// Chargement et enregistrement
// ----------------------------------------------------------------------------

static void archive_provider(uint32_t day, cJSON *hf, cJSON *df);

void onoff_history_init(onoff_history_name_cb_t name_cb)
{
    s_name_cb = name_cb;
    energy_archive_register(archive_provider);
    if (s_dev) return;
    s_lock = xSemaphoreCreateMutex();
    s_dev = (oh_dev_t *)heap_caps_calloc(OH_MAX_DEV, sizeof(oh_dev_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_dev) s_dev = (oh_dev_t *)calloc(OH_MAX_DEV, sizeof(oh_dev_t));
    if (!s_dev || !s_lock) return;
    FILE *f = fopen(OH_PATH, "rb");
    if (!f) return;
    oh_file_hdr_t h;
    if (fread(&h, sizeof(h), 1, f) == 1 && h.magic == OH_MAGIC && h.dev_size == sizeof(oh_dev_t) &&
        h.count <= OH_MAX_DEV) {
        size_t n = fread(s_dev, sizeof(oh_dev_t), h.count, f);
        s_count = (int)n;
        // Un etat ancien n'est plus sur apres un arret de la box : il reste
        // affiche (dernier connu), le prochain rapport le confirme
    } else {
        ESP_LOGW(TAG, "%s : format inconnu, historique ignore", OH_PATH);
    }
    fclose(f);
    ESP_LOGI(TAG, "%d voie(s) dans l'historique marche / arret", s_count);
}

static void save(void)
{
    // Copie sous verrou, ecriture hors verrou
    oh_dev_t *copy = (oh_dev_t *)heap_caps_malloc(sizeof(oh_dev_t) * OH_MAX_DEV, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_count;
    memcpy(copy, s_dev, sizeof(oh_dev_t) * n);
    s_dirty = false;
    xSemaphoreGive(s_lock);
    oh_file_hdr_t h = { OH_MAGIC, (uint16_t)sizeof(oh_dev_t), (uint16_t)n };
    FILE *f = fopen(OH_TMP, "wb");
    bool ok = false;
    if (f) {
        ok = fwrite(&h, sizeof(h), 1, f) == 1;
        if (ok && n) ok = fwrite(copy, sizeof(oh_dev_t), n, f) == (size_t)n;
        ok = (fclose(f) == 0) && ok;
        if (ok) {
            remove(OH_PATH);
            ok = rename(OH_TMP, OH_PATH) == 0;
        }
    }
    free(copy);
    if (!ok) ESP_LOGW(TAG, "Echec d'enregistrement de %s", OH_PATH);
}

// ----------------------------------------------------------------------------
// Releves
// ----------------------------------------------------------------------------

void onoff_history_note(uint64_t ieee, uint8_t endpoint, bool on)
{
    if (!s_dev || !s_lock || !ieee) return;
    struct tm t;
    time_t now = 0;
    const bool timed = local_time(&t, &now);
    uint64_t cfg[OH_MAX_CFG];
    const int ncfg = configured(cfg);
    const int8_t st = on ? 1 : 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    oh_dev_t *d = slot_for(ieee, endpoint ? endpoint : 1, cfg, ncfg);
    if (d) {
        if (timed) d->seen = (uint32_t)now;
        if (timed && !d->first) d->first = (uint32_t)now;
        if (d->state != st) {
            // Premier etat connu : pas une commutation (box neuve ou voie nouvelle)
            if (d->state >= 0 && timed) count_switch(d, &t);
            if (timed) d->since = (uint32_t)now;
            d->state = st;
            if (st && timed) mark_minute(d, &t);
            s_dirty = true;
            ESP_LOGI(TAG, "%016llX/%u : %s", (unsigned long long)ieee, (unsigned)d->ep, st ? "allume" : "eteint");
        }
    }
    xSemaphoreGive(s_lock);
}

void onoff_history_flush(void)
{
    if (s_dev && s_lock && s_dirty) save();
}

void onoff_history_tick(void)
{
    if (!s_dev || !s_lock) return;
    struct tm t;
    if (!local_time(&t, NULL)) return;                   // heure inconnue : creneau inconnu
    int minute = t.tm_hour * 60 + t.tm_min;
    if (minute == s_last_min) return;                    // un releve par minute
    s_last_min = minute;
    uint32_t key = ymd(&t) * 100 + (uint32_t)t.tm_hour;
    bool new_hour = s_last_hour && key != s_last_hour;
    s_last_hour = key;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_count; i++) {
        oh_dev_t *d = &s_dev[i];
        if (d->state == 1) {
            mark_minute(d, &t);
            s_dirty = true;
        } else if (d->state == 0 && d->date[t.tm_mday - 1] != ymd(&t)) {
            // Jour connu meme eteint toute la journee (archive : 0 min, pas "inconnu")
            day_row(d, &t);
            s_dirty = true;
        }
    }
    xSemaphoreGive(s_lock);
    int64_t now = esp_timer_get_time();
    if (!s_last_save) s_last_save = now;
    if (s_dirty && (new_hour || now - s_last_save >= SAVE_PERIOD_US)) {
        s_last_save = now;
        save();
    }
}

// ----------------------------------------------------------------------------
// Frise du graphe
// ----------------------------------------------------------------------------

static void hour_cell(const oh_dev_t *d, const struct tm *day, int h, cJSON *m, cJSON *n, cJSON *b)
{
    const uint32_t key = ymd(day) * 100 + (uint32_t)h;
    const oh_hour_t *hr = NULL;
    for (int i = 0; d && i < OH_HOURS && !hr; i++) if (d->hr[i].key == key) hr = &d->hr[i];
    char hex[20];
    snprintf(hex, sizeof(hex), "%015llX", (unsigned long long)(hr ? hr->bits & 0x0FFFFFFFFFFFFFFFULL : 0));
    cJSON_AddItemToArray(m, cJSON_CreateNumber(hr ? popcount64(hr->bits) : 0));
    cJSON_AddItemToArray(n, cJSON_CreateNumber(hr ? hr->sw : 0));
    cJSON_AddItemToArray(b, cJSON_CreateString(hex));
}

char *onoff_history_chart_json(const char *time_s)
{
    const cfg_general_t *g = cfg_get_general();
    uint64_t cfg[OH_MAX_CFG];
    int ncfg = configured(cfg);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "enabled", ncfg > 0 && g->enable_plugs_graph);
    cJSON *plugs = cJSON_AddArrayToObject(root, "plugs");
    struct tm t;
    memset(&t, 0, sizeof(t));
    // Copie d'une voie sur le tas : 2,4 Ko, trop pour la pile du serveur HTTP
    oh_dev_t *d = (oh_dev_t *)heap_caps_malloc(sizeof(oh_dev_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    time_t now_s = 0;
    const bool ok = local_time(&t, &now_s) && s_dev && s_lock && d;
    const bool by_day = time_s && !strcmp(time_s, "day");
    const bool by_min = time_s && !strcmp(time_s, "minute");
    for (int c = 0; c < ncfg; c++) {
        char id[20];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)cfg[c]);
        char name[64] = "";
        if (s_name_cb) s_name_cb(cfg[c], name, sizeof(name));
        if (!name[0]) strlcpy(name, id, sizeof(name));
        // Voies de l'appareil, par endpoint croissant (au moins une ligne, meme vide)
        uint8_t eps[OH_MAX_DEV];
        int neps = 0;
        if (s_dev && s_lock) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (int i = 0; i < s_count; i++) if (s_dev[i].ieee == cfg[c] && neps < OH_MAX_DEV) eps[neps++] = s_dev[i].ep;
            xSemaphoreGive(s_lock);
        }
        for (int a = 0; a < neps; a++)
            for (int b2 = a + 1; b2 < neps; b2++)
                if (eps[b2] < eps[a]) { uint8_t x = eps[a]; eps[a] = eps[b2]; eps[b2] = x; }
        if (!neps) eps[neps++] = 0;
        for (int e = 0; e < neps; e++) {
            bool have = false;
            if (ok && eps[e]) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                const oh_dev_t *src = find_dev(cfg[c], eps[e]);
                if (src) { *d = *src; have = true; }
                xSemaphoreGive(s_lock);
            }
            cJSON *o = cJSON_CreateObject();
            cJSON_AddItemToArray(plugs, o);
            cJSON_AddStringToObject(o, "ieee", id);
            cJSON_AddNumberToObject(o, "ep", eps[e] ? eps[e] : 1);
            if (neps > 1) {
                char nm[80];
                snprintf(nm, sizeof(nm), "%s (voie %u)", name, (unsigned)eps[e]);
                cJSON_AddStringToObject(o, "name", nm);
            } else {
                cJSON_AddStringToObject(o, "name", name);
            }
            if (have && d->state >= 0) cJSON_AddNumberToObject(o, "state", d->state);
            else cJSON_AddNullToObject(o, "state");
            cJSON_AddNumberToObject(o, "since", have ? d->since : 0);
            const oh_dev_t *src = have ? d : NULL;
            if (by_min) {
                // 1440 minutes alignees sur le graphique de puissance : index
                // 1439 = minute courante. Plages allumees [debut, fin[ en index.
                // Debut de l'historique dans la fenetre (avant : etat inconnu)
                long from = 1440;
                if (src && src->first && now_s >= (time_t)src->first) {
                    long ago = (long)((now_s - (time_t)src->first) / 60);
                    from = ago >= 1439 ? 0 : 1439 - ago;
                }
                cJSON_AddNumberToObject(o, "from", from);
                cJSON *on = cJSON_AddArrayToObject(o, "on");
                cJSON *swl = cJSON_AddArrayToObject(o, "sw");
                int run = -1;
                uint32_t key = 0;
                const oh_hour_t *hr = NULL;
                struct tm mt;
                memset(&mt, 0, sizeof(mt));
                for (int j = 0; ok && src && j <= 1440; j++) {
                    bool lit = false;
                    if (j < 1440) {
                        if (j == 0 || mt.tm_min == 59) {
                            time_t tj = now_s - (time_t)(1439 - j) * 60;
                            localtime_r(&tj, &mt);
                        } else {
                            mt.tm_min++;
                        }
                        uint32_t k = ymd(&mt) * 100 + (uint32_t)mt.tm_hour;
                        if (k != key) {
                            key = k;
                            hr = NULL;
                            for (int i = 0; i < OH_HOURS && !hr; i++) if (src->hr[i].key == k) hr = &src->hr[i];
                            // Commutations de l'heure : index de sa premiere minute affichee
                            if (hr && hr->sw) {
                                cJSON *x = cJSON_CreateArray();
                                cJSON_AddItemToArray(x, cJSON_CreateNumber(j));
                                cJSON_AddItemToArray(x, cJSON_CreateNumber(hr->sw));
                                cJSON_AddItemToArray(swl, x);
                            }
                        }
                        lit = hr && ((hr->bits >> mt.tm_min) & 1ULL);
                    }
                    if (lit && run < 0) run = j;
                    if (!lit && run >= 0) {
                        cJSON *x = cJSON_CreateArray();
                        cJSON_AddItemToArray(x, cJSON_CreateNumber(run));
                        cJSON_AddItemToArray(x, cJSON_CreateNumber(j));
                        cJSON_AddItemToArray(on, x);
                        run = -1;
                    }
                }
            } else if (by_day) {
                // 30 derniers jours, cles "jj/mm" comme les libelles du graphe.
                // "from" : jour du premier etat connu ; "" s'il precede la
                // fenetre ; null si aucun (etat inconnu avant)
                if (ok && src && src->first) {
                    time_t ft = (time_t)src->first;
                    struct tm f, d0;
                    localtime_r(&ft, &f);
                    shift_day(&t, -29, &d0);
                    if (ymd(&f) <= ymd(&d0)) {
                        cJSON_AddStringToObject(o, "from", "");
                    } else {
                        char fk[24];
                        snprintf(fk, sizeof(fk), "%02d/%02d", f.tm_mday, f.tm_mon + 1);
                        cJSON_AddStringToObject(o, "from", fk);
                    }
                } else {
                    cJSON_AddNullToObject(o, "from");
                }
                cJSON *day = cJSON_AddObjectToObject(o, "day");
                for (int k = 29; src && k >= 0; k--) {
                    struct tm dt;
                    shift_day(&t, -k, &dt);
                    int idx = dt.tm_mday - 1;
                    if (src->date[idx] != ymd(&dt)) continue;
                    int on = 0, sw = 0;
                    for (int h = 0; h < 24; h++) { on += src->on[idx][h]; sw += src->sw[idx][h]; }
                    char key[24];
                    snprintf(key, sizeof(key), "%02d/%02d", dt.tm_mday, dt.tm_mon + 1);
                    cJSON *x = cJSON_AddObjectToObject(day, key);
                    cJSON_AddNumberToObject(x, "m", on);
                    cJSON_AddNumberToObject(x, "n", sw);
                }
            } else {
                // 24 h glissantes alignees sur le graphe : index 0 = heure courante + 1
                // de la veille, index 23 = heure courante (en cours)
                cJSON *m = cJSON_AddArrayToObject(o, "m");
                cJSON *n = cJSON_AddArrayToObject(o, "n");
                cJSON *b = cJSON_AddArrayToObject(o, "b");
                struct tm ty = t;
                if (ok) shift_day(&t, -1, &ty);
                int h0 = ok ? t.tm_hour : 23;
                for (int h = h0 + 1; h <= 23; h++) hour_cell(src, &ty, h, m, n, b);
                for (int h = 0; h <= h0; h++) hour_cell(src, &t, h, m, n, b);
                // "from" : index de l'heure du premier etat connu (24 : aucun)
                int from = 24;
                if (ok && src && src->first) {
                    time_t ft = (time_t)src->first;
                    struct tm f;
                    localtime_r(&ft, &f);
                    const uint32_t fk = ymd(&f) * 100 + (uint32_t)f.tm_hour;
                    int i = 0;
                    for (int h = h0 + 1; h <= 23 && from == 24; h++, i++) if (ymd(&ty) * 100 + (uint32_t)h >= fk) from = i;
                    for (int h = 0; h <= h0 && from == 24; h++, i++) if (ymd(&t) * 100 + (uint32_t)h >= fk) from = i;
                }
                cJSON_AddNumberToObject(o, "from", from);
            }
        }
    }
    free(d);
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

// ----------------------------------------------------------------------------
// Archive datee (page Energie > Historique)
// ----------------------------------------------------------------------------

static void way_id(char *out, size_t len, uint64_t ieee, uint8_t ep)
{
    snprintf(out, len, "%016llX-%u", (unsigned long long)ieee, (unsigned)ep);
}

/**
 * Archive du jour 'day' (aaaammjj) sous "o" :
 *   fichier de la journee : {"<IEEE-ep>":{"m":[24 minutes|null],"n":[24 commutations|null]}}
 *   fichier du mois       : {"<IEEE-ep>":{"<jour>":[minutes, commutations]}}
 * null : heure non enregistree (avant le premier etat connu, ou a venir).
 */
static void archive_provider(uint32_t day, cJSON *hf, cJSON *df)
{
    if (!s_dev || !s_lock) return;
    const int idx = (int)(day % 100) - 1;
    if (idx < 0 || idx > 30) return;
    typedef struct { uint64_t ieee; uint8_t ep; uint32_t first; uint8_t on[24]; uint8_t sw[24]; } row_t;
    row_t *rows = (row_t *)heap_caps_malloc(sizeof(row_t) * OH_MAX_DEV, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rows) return;
    int n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_count; i++) {
        const oh_dev_t *d = &s_dev[i];
        if (d->date[idx] != day) continue;
        rows[n].ieee = d->ieee;
        rows[n].ep = d->ep;
        rows[n].first = d->first;
        memcpy(rows[n].on, d->on[idx], 24);
        memcpy(rows[n].sw, d->sw[idx], 24);
        n++;
    }
    xSemaphoreGive(s_lock);

    // Heures connues : a partir du premier etat connu, jusqu'a l'heure courante
    struct tm now;
    const bool timed = local_time(&now, NULL);
    const uint32_t today = timed ? ymd(&now) : 0;
    char dk[4];
    snprintf(dk, sizeof(dk), "%d", (int)(day % 100));
    for (int i = 0; i < n; i++) {
        uint32_t first_key = 0;
        if (rows[i].first) {
            time_t ft = (time_t)rows[i].first;
            struct tm f;
            localtime_r(&ft, &f);
            first_key = ymd(&f) * 100 + (uint32_t)f.tm_hour;
        }
        char id[24];
        way_id(id, sizeof(id), rows[i].ieee, rows[i].ep);
        cJSON *m = cJSON_CreateArray(), *sw = cJSON_CreateArray();
        int tot_m = 0, tot_n = 0;
        for (int h = 0; h < 24; h++) {
            const uint32_t k = day * 100 + (uint32_t)h;
            const bool known = (!first_key || k >= first_key) && (day != today || h <= now.tm_hour);
            cJSON_AddItemToArray(m, known ? cJSON_CreateNumber(rows[i].on[h]) : cJSON_CreateNull());
            cJSON_AddItemToArray(sw, known ? cJSON_CreateNumber(rows[i].sw[h]) : cJSON_CreateNull());
            tot_m += rows[i].on[h];
            tot_n += rows[i].sw[h];
        }
        cJSON *ho = cJSON_GetObjectItem(hf, "o");
        if (!ho) ho = cJSON_AddObjectToObject(hf, "o");
        cJSON_DeleteItemFromObject(ho, id);
        cJSON *e = cJSON_AddObjectToObject(ho, id);
        cJSON_AddItemToObject(e, "m", m);
        cJSON_AddItemToObject(e, "n", sw);

        cJSON *dobj = cJSON_GetObjectItem(df, "o");
        if (!dobj) dobj = cJSON_AddObjectToObject(df, "o");
        cJSON *ds = cJSON_GetObjectItem(dobj, id);
        if (!ds) ds = cJSON_AddObjectToObject(dobj, id);
        cJSON_DeleteItemFromObject(ds, dk);
        cJSON *a = cJSON_AddArrayToObject(ds, dk);
        cJSON_AddItemToArray(a, cJSON_CreateNumber(tot_m));
        cJSON_AddItemToArray(a, cJSON_CreateNumber(tot_n));
    }
    free(rows);
}

/** Ajoute [m, n] au point 'key' (cree au besoin). */
static void acc_point(cJSON *data, const char *key, double m, double n)
{
    cJSON *a = cJSON_GetObjectItem(data, key);
    if (!a) {
        a = cJSON_AddArrayToObject(data, key);
        cJSON_AddItemToArray(a, cJSON_CreateNumber(m));
        cJSON_AddItemToArray(a, cJSON_CreateNumber(n));
        return;
    }
    cJSON *x = cJSON_GetArrayItem(a, 0), *y = cJSON_GetArrayItem(a, 1);
    if (x) cJSON_SetNumberValue(x, x->valuedouble + m);
    if (y) cJSON_SetNumberValue(y, y->valuedouble + n);
}

char *onoff_history_archive_json(const char *gran_s, uint32_t from, uint32_t to)
{
    enum { G_HOUR, G_DAY, G_WEEK, G_MONTH, G_YEAR };
    static const char *const GN[5] = { "hour", "day", "week", "month", "year" };
    static const int32_t MAX_SPAN[5] = { 31, 400, 742, 3653, 7305 };   // jours, comme la page
    int gran = G_DAY;
    for (int i = 0; gran_s && i < 5; i++) if (!strcmp(gran_s, GN[i])) gran = i;

    const cfg_general_t *g = cfg_get_general();
    uint64_t cfg[OH_MAX_CFG];
    const int ncfg = configured(cfg);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "enabled", ncfg > 0 && g->enable_plugs_graph);
    cJSON_AddStringToObject(root, "gran", GN[gran]);
    cJSON *plugs = cJSON_AddArrayToObject(root, "plugs");
    struct tm t;
    if (!ncfg || !local_time(&t, NULL)) {
        char *s = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        return s;
    }

    // Periode, alignee comme celle de la page (semaines du lundi, mois, annees)
    const uint32_t today = ymd(&t);
    const int32_t dnow = energy_archive_daynum(today);
    if (from < 20000101 || from > 21001231) from = today;
    if (to < 20000101 || to > 21001231) to = from;
    int32_t d0 = energy_archive_daynum(from), d1 = energy_archive_daynum(to);
    if (d1 < d0) { int32_t x = d0; d0 = d1; d1 = x; }
    if (d1 - d0 >= MAX_SPAN[gran]) d1 = d0 + MAX_SPAN[gran] - 1;
    if (gran == G_WEEK) {
        d0 -= (d0 + 3) % 7;                                  // lundi (le 01/01/1970 etait un jeudi)
        d1 += 6 - (d1 + 3) % 7;
    } else if (gran == G_MONTH) {
        uint32_t a = energy_archive_ymd(d0), z = energy_archive_ymd(d1);
        d0 = energy_archive_daynum(a / 100 * 100 + 1);
        uint32_t zm = z / 100 % 100, zy = z / 10000;
        d1 = energy_archive_daynum((zm == 12 ? zy + 1 : zy) * 10000 + (zm == 12 ? 1 : zm + 1) * 100 + 1) - 1;
    } else if (gran == G_YEAR) {
        d0 = energy_archive_daynum(energy_archive_ymd(d0) / 10000 * 10000 + 101);
        d1 = energy_archive_daynum(energy_archive_ymd(d1) / 10000 * 10000 + 1231);
    }
    if (d1 > dnow) d1 = dnow;

    // Voies des prises configurees (une ligne au moins par prise)
    typedef struct { char id[24]; cJSON *data; double m, n; int known; } way_t;
    way_t *w = (way_t *)heap_caps_calloc(OH_MAX_DEV, sizeof(way_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int nw = 0;
    for (int c = 0; w && c < ncfg && nw < OH_MAX_DEV; c++) {
        char name[64] = "", id16[20];
        snprintf(id16, sizeof(id16), "%016llX", (unsigned long long)cfg[c]);
        if (s_name_cb) s_name_cb(cfg[c], name, sizeof(name));
        if (!name[0]) strlcpy(name, id16, sizeof(name));
        uint8_t eps[OH_MAX_DEV];
        int neps = 0;
        if (s_dev && s_lock) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (int i = 0; i < s_count; i++) if (s_dev[i].ieee == cfg[c] && neps < OH_MAX_DEV) eps[neps++] = s_dev[i].ep;
            xSemaphoreGive(s_lock);
        }
        for (int a = 0; a < neps; a++)
            for (int b = a + 1; b < neps; b++)
                if (eps[b] < eps[a]) { uint8_t x = eps[a]; eps[a] = eps[b]; eps[b] = x; }
        if (!neps) eps[neps++] = 1;
        for (int e = 0; e < neps && nw < OH_MAX_DEV; e++) {
            way_t *x = &w[nw++];
            way_id(x->id, sizeof(x->id), cfg[c], eps[e]);
            cJSON *o = cJSON_CreateObject();
            cJSON_AddItemToArray(plugs, o);
            cJSON_AddStringToObject(o, "ieee", id16);
            cJSON_AddNumberToObject(o, "ep", eps[e]);
            if (neps > 1) {
                char nm[80];
                snprintf(nm, sizeof(nm), "%s (voie %u)", name, (unsigned)eps[e]);
                cJSON_AddStringToObject(o, "name", nm);
            } else {
                cJSON_AddStringToObject(o, "name", name);
            }
            x->data = cJSON_AddObjectToObject(o, "data");
        }
    }

    // Jours de la periode : fichiers de la journee (vue heure) ou du mois
    cJSON *dyf = NULL;
    uint32_t dykey = 0;
    for (int32_t d = d0; w && d <= d1; d++) {
        const uint32_t y = energy_archive_ymd(d);
        char key[20];
        if (gran == G_HOUR) {
            cJSON *hf = energy_archive_load('h', y);
            const cJSON *ho = cJSON_GetObjectItem(hf, "o");
            for (int k = 0; ho && k < nw; k++) {
                const cJSON *e = cJSON_GetObjectItem(ho, w[k].id);
                const cJSON *m = cJSON_GetObjectItem(e, "m"), *sw = cJSON_GetObjectItem(e, "n");
                for (int h = 0; h < 24; h++) {
                    const cJSON *vm = cJSON_GetArrayItem(m, h), *vn = cJSON_GetArrayItem(sw, h);
                    if (!cJSON_IsNumber(vm)) continue;
                    snprintf(key, sizeof(key), "%04lu-%02lu-%02lu %02d", (unsigned long)(y / 10000),
                             (unsigned long)(y / 100 % 100), (unsigned long)(y % 100), h);
                    const double nv = cJSON_IsNumber(vn) ? vn->valuedouble : 0;
                    acc_point(w[k].data, key, vm->valuedouble, nv);
                    w[k].m += vm->valuedouble;
                    w[k].n += nv;
                    w[k].known++;
                }
            }
            cJSON_Delete(hf);
            continue;
        }
        if (y / 100 != dykey) {
            cJSON_Delete(dyf);
            dykey = y / 100;
            dyf = energy_archive_load('d', dykey);
        }
        const cJSON *dobj = cJSON_GetObjectItem(dyf, "o");
        if (!dobj) continue;
        char dk[4];
        snprintf(dk, sizeof(dk), "%d", (int)(y % 100));
        switch (gran) {
        case G_WEEK: {
            uint32_t mo = energy_archive_ymd(d - (d + 3) % 7);
            snprintf(key, sizeof(key), "%04lu-%02lu-%02lu", (unsigned long)(mo / 10000), (unsigned long)(mo / 100 % 100),
                     (unsigned long)(mo % 100));
            break;
        }
        case G_MONTH:
            snprintf(key, sizeof(key), "%04lu-%02lu", (unsigned long)(y / 10000), (unsigned long)(y / 100 % 100));
            break;
        case G_YEAR:
            snprintf(key, sizeof(key), "%04lu", (unsigned long)(y / 10000));
            break;
        default:
            snprintf(key, sizeof(key), "%04lu-%02lu-%02lu", (unsigned long)(y / 10000), (unsigned long)(y / 100 % 100),
                     (unsigned long)(y % 100));
            break;
        }
        for (int k = 0; k < nw; k++) {
            const cJSON *a = cJSON_GetObjectItem(cJSON_GetObjectItem(dobj, w[k].id), dk);
            const cJSON *vm = cJSON_GetArrayItem(a, 0), *vn = cJSON_GetArrayItem(a, 1);
            if (!cJSON_IsNumber(vm)) continue;
            const double nv = cJSON_IsNumber(vn) ? vn->valuedouble : 0;
            acc_point(w[k].data, key, vm->valuedouble, nv);
            w[k].m += vm->valuedouble;
            w[k].n += nv;
            w[k].known++;
        }
    }
    cJSON_Delete(dyf);

    // Totaux de la periode : minutes allumees, commutations, creneaux connus
    // (heures en vue heure, jours sinon)
    int k = 0;
    cJSON *o;
    cJSON_ArrayForEach(o, plugs) {
        if (!w || k >= nw) break;
        cJSON_AddNumberToObject(o, "m", w[k].m);
        cJSON_AddNumberToObject(o, "n", w[k].n);
        cJSON_AddNumberToObject(o, "known", w[k].known);
        k++;
    }
    free(w);
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}
