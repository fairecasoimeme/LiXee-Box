// ============================================================================
// Degres-jours unifies (DJU) - voir energy_dju.h
// ============================================================================

#include "energy_dju.h"
#include "energy_archive.h"
#include "energy_internal.h"
#include "config_manager.h"
#include "ntp_sync.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "DJU";

#define OM_PATH        "/littlefs/hst/dju_om.json"
#define RING           768                     // jours de temperature Open-Meteo gardes
#define HIST_DAYS      730                     // jours analyses (deux ans)
#define RECENT_DAYS    10                      // relus chaque jour (corrections incluses)
#define T_NONE         INT16_MIN
#define RESP_MAX       (48 * 1024)
#define FILE_MAX       (40 * 1024)
#define MIN_FIT_DAYS   30                      // jours pour la droite kWh / DJU
#define MIN_CMP_DAYS   20                      // jours de la periode comparee a l'an dernier
#define CMP_DAYS       30                      // periode comparee : 30 derniers jours
#define RETRY_S        3600                    // Open-Meteo injoignable : nouvel essai dans 1 h
#define CACHE_S        1800                    // bilan recalcule au plus toutes les 30 min

// ----------------------------------------------------------------------------
// Cache Open-Meteo : anneau indexe par numero de jour, en PSRAM (.bss)
// ----------------------------------------------------------------------------

static int32_t s_dn[RING];
static int16_t s_t[RING];                      // moyenne du jour en 0,1 degC
static float   s_lat = NAN, s_lon = NAN;       // position du cache
static volatile bool s_busy;                   // lecture Open-Meteo en cours
static volatile bool s_file_dirty;
static volatile uint32_t s_version;            // change a chaque mise a jour du cache
static bool     s_loaded;
static uint32_t s_recent_ymd;                  // jour de la derniere lecture reussie
static uint32_t s_archive_try_ymd;             // jour du dernier essai sur l'historique
static int64_t  s_next_try;
static volatile int s_state;                   // 0 en attente, 1 ok, 2 erreur
static char     s_err[64];
static volatile int64_t s_last_ok;

static SemaphoreHandle_t mx(void)
{
    static SemaphoreHandle_t m = xSemaphoreCreateMutex();
    return m;
}

static int slot(int32_t dn) { return (int)(((dn % RING) + RING) % RING); }
static int16_t om_get(int32_t dn) { int i = slot(dn); return s_dn[i] == dn ? s_t[i] : T_NONE; }
static void om_put(int32_t dn, int16_t t) { int i = slot(dn); s_dn[i] = dn; s_t[i] = t; }

static bool today_dn(int32_t *dn, struct tm *out)
{
    if (!ntp_sync_is_synced()) return false;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year < 120) return false;
    if (out) *out = t;
    *dn = energy_archive_daynum((uint32_t)((t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday));
    return true;
}

static void ymd_text(int32_t dn, char *out, size_t len)
{
    uint32_t y = energy_archive_ymd(dn);
    snprintf(out, len, "%04u-%02u-%02u", (unsigned)(y / 10000), (unsigned)(y / 100 % 100), (unsigned)(y % 100));
}

// ----------------------------------------------------------------------------
// Fichier du cache
// ----------------------------------------------------------------------------

static void om_load_file(void)
{
    FILE *f = fopen(OM_PATH, "r");
    if (!f) return;
    char *buf = (char *)heap_caps_malloc(FILE_MAX, MALLOC_CAP_SPIRAM);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, FILE_MAX - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *r = cJSON_Parse(buf);
    free(buf);
    if (!r) return;
    const cJSON *la = cJSON_GetObjectItem(r, "lat"), *lo = cJSON_GetObjectItem(r, "lon");
    const cJSON *from = cJSON_GetObjectItem(r, "from"), *arr = cJSON_GetObjectItem(r, "t");
    if (cJSON_IsNumber(la) && cJSON_IsNumber(lo) && cJSON_IsNumber(from) && cJSON_IsArray(arr)) {
        int32_t dn = energy_archive_daynum((uint32_t)from->valuedouble);
        int k = 0;
        xSemaphoreTake(mx(), portMAX_DELAY);
        s_lat = (float)la->valuedouble;
        s_lon = (float)lo->valuedouble;
        const cJSON *v;
        cJSON_ArrayForEach(v, arr) {
            if (cJSON_IsNumber(v)) { om_put(dn + k, (int16_t)v->valuedouble); }
            k++;
        }
        s_version++;
        xSemaphoreGive(mx());
        ESP_LOGI(TAG, "Cache Open-Meteo relu : %d jour(s)", k);
    }
    cJSON_Delete(r);
}

static void om_save_file(int32_t today)
{
    int32_t first = 0;
    for (int32_t dn = today - RING + 1; dn < today; dn++) {
        if (om_get(dn) != T_NONE) { first = dn; break; }
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "lat", round(s_lat * 1e4) / 1e4);
    cJSON_AddNumberToObject(r, "lon", round(s_lon * 1e4) / 1e4);
    cJSON_AddNumberToObject(r, "from", first ? energy_archive_ymd(first) : 0);
    cJSON *arr = cJSON_AddArrayToObject(r, "t");
    for (int32_t dn = first; first && dn < today; dn++) {
        int16_t v = om_get(dn);
        cJSON_AddItemToArray(arr, v == T_NONE ? cJSON_CreateNull() : cJSON_CreateNumber(v));
    }
    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);
    if (!s) return;
    if (cfg_write_file(OM_PATH, s) == ESP_OK) s_file_dirty = false;
    free(s);
}

// ----------------------------------------------------------------------------
// Lecture d'Open-Meteo (tache a pile en PSRAM : ne touche pas la flash)
// ----------------------------------------------------------------------------

typedef struct { char *buf; size_t cap, len; bool over; } body_t;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    body_t *b = (body_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && esp_http_client_get_status_code(e->client) == 200) {
        if (b->len + e->data_len >= b->cap) { b->over = true; return ESP_OK; }
        memcpy(b->buf + b->len, e->data, e->data_len);
        b->len += e->data_len;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

static esp_err_t om_http(const char *url, char *buf, size_t cap, int *status)
{
    body_t b = { buf, cap, 0, false };
    buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 15000;
    cfg.event_handler = http_evt;
    cfg.user_data = &b;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.keep_alive_enable = false;
    cfg.user_agent = "LiXee-Box";
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_perform(c);
    *status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (err != ESP_OK) return err;
    if (*status != 200) return ESP_FAIL;
    if (b.over) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

/** Ajoute les moyennes journalieres d'une reponse ; nombre de jours lus, -1 si illisible. */
static int om_parse(const char *buf, int32_t today)
{
    cJSON *r = cJSON_Parse(buf);
    if (!r) return -1;
    const cJSON *d = cJSON_GetObjectItem(r, "daily");
    const cJSON *tm = cJSON_GetObjectItem(d, "time"), *tv = cJSON_GetObjectItem(d, "temperature_2m_mean");
    int n = -1;
    if (cJSON_IsArray(tm) && cJSON_IsArray(tv)) {
        n = 0;
        xSemaphoreTake(mx(), portMAX_DELAY);
        for (const cJSON *a = tm->child, *b = tv->child; a && b; a = a->next, b = b->next) {
            int y, m, dd;
            if (!cJSON_IsString(a) || !cJSON_IsNumber(b) || sscanf(a->valuestring, "%d-%d-%d", &y, &m, &dd) != 3) continue;
            int32_t dn = energy_archive_daynum((uint32_t)(y * 10000 + m * 100 + dd));
            if (dn >= today || dn <= today - RING) continue;       // jour en cours : incomplet
            om_put(dn, (int16_t)lround(b->valuedouble * 10.0));
            n++;
        }
        if (n) s_version++;
        xSemaphoreGive(mx());
    }
    cJSON_Delete(r);
    return n;
}

typedef struct { float lat, lon; int32_t today; bool archive; } job_t;
static job_t s_job;

static void error_text(esp_err_t err, int status, char *out, size_t len)
{
    if (status == 429) strlcpy(out, "trop de requêtes (429)", len);
    else if (status && status != 200) snprintf(out, len, "réponse HTTP %d", status);
    else if (err == ESP_ERR_INVALID_SIZE) strlcpy(out, "réponse trop longue", len);
    else strlcpy(out, "injoignable", len);
}

static void fetch_task(void *arg)
{
    job_t j = s_job;
    char *buf = (char *)heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
    char url[320], a[12], b[12];
    int st = 0, added = 0;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (buf && j.archive) {
        // Historique (Open-Meteo archive, ERA5) : une fois, puis seulement s'il manque des jours
        ymd_text(j.today - HIST_DAYS - 5, a, sizeof(a));
        ymd_text(j.today - RECENT_DAYS - 1, b, sizeof(b));
        snprintf(url, sizeof(url), "https://archive-api.open-meteo.com/v1/archive?latitude=%.4f&longitude=%.4f"
                 "&start_date=%s&end_date=%s&daily=temperature_2m_mean&timezone=auto", j.lat, j.lon, a, b);
        err = om_http(url, buf, RESP_MAX, &st);
        int n = err == ESP_OK ? om_parse(buf, j.today) : -1;
        if (n > 0) added += n;
        ESP_LOGI(TAG, "Historique Open-Meteo : %d jour(s) (%s, HTTP %d)", n, esp_err_to_name(err), st);
    }
    if (buf) {
        // Derniers jours jusqu'a hier (l'archive est a jour a un jour pres ; l'API de
        // prevision, elle, ne donne plus de moyenne au-dela de deux mois)
        ymd_text(j.today - RECENT_DAYS, a, sizeof(a));
        ymd_text(j.today - 1, b, sizeof(b));
        snprintf(url, sizeof(url), "https://archive-api.open-meteo.com/v1/archive?latitude=%.4f&longitude=%.4f"
                 "&start_date=%s&end_date=%s&daily=temperature_2m_mean&timezone=auto", j.lat, j.lon, a, b);
        st = 0;
        err = om_http(url, buf, RESP_MAX, &st);
        int n = err == ESP_OK ? om_parse(buf, j.today) : -1;
        if (n > 0) added += n;
        if (n < 0 && err == ESP_OK) err = ESP_FAIL;
    }
    free(buf);
    if (err == ESP_OK) {
        s_recent_ymd = energy_archive_ymd(j.today);
        s_last_ok = time(NULL);
        s_state = 1;
        s_err[0] = '\0';
        s_next_try = 0;
    } else {
        error_text(err, st, s_err, sizeof(s_err));
        s_state = 2;
        s_next_try = (int64_t)time(NULL) + RETRY_S;
        ESP_LOGW(TAG, "Open-Meteo : %s", s_err);
    }
    if (added) s_file_dirty = true;
    s_busy = false;
    vTaskDeleteWithCaps(NULL);                        // pile en PSRAM : liberee avec la tache
}

// ----------------------------------------------------------------------------
// Source des temperatures
// ----------------------------------------------------------------------------

typedef enum { SRC_NONE, SRC_OM, SRC_SENSOR } src_t;

static src_t source_of(const cfg_general_t *g, uint64_t *ieee, const char **reason)
{
    const char *s = g->dju_source;
    *reason = "";
    if (!strcmp(s, "off")) { *reason = "off"; return SRC_NONE; }
    if (strlen(s) == 16) {
        bool hex = true;
        for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)s[i])) hex = false;
        if (hex) { *ieee = strtoull(s, NULL, 16); return SRC_SENSOR; }
    }
    if (!isfinite(g->latitude) || !isfinite(g->longitude)) { *reason = "position"; return SRC_NONE; }
    return SRC_OM;
}

/** Cache relu une fois : au premier passage de la minute ou a la premiere demande. */
static void load_once(void)
{
    static SemaphoreHandle_t m = xSemaphoreCreateMutex();
    xSemaphoreTake(m, portMAX_DELAY);
    if (!s_loaded) {
        s_loaded = true;
        om_load_file();
    }
    xSemaphoreGive(m);
}

void energy_dju_tick(void)
{
    load_once();
    int32_t today;
    if (s_busy || !today_dn(&today, NULL)) return;
    if (s_file_dirty) om_save_file(today);
    const cfg_general_t *g = cfg_get_general();
    uint64_t ieee = 0;
    const char *reason;
    if (source_of(g, &ieee, &reason) != SRC_OM) return;
    // Position changee : le cache ne vaut plus
    if (!isfinite(s_lat) || fabsf(s_lat - g->latitude) > 0.005f || fabsf(s_lon - g->longitude) > 0.005f) {
        xSemaphoreTake(mx(), portMAX_DELAY);
        memset(s_dn, 0, sizeof(s_dn));
        s_lat = g->latitude;
        s_lon = g->longitude;
        s_version++;
        xSemaphoreGive(mx());
        s_recent_ymd = 0;
        s_archive_try_ymd = 0;
        s_next_try = 0;
        s_state = 0;
        s_file_dirty = true;
    }
    if ((int64_t)time(NULL) < s_next_try) return;
    uint32_t ty = energy_archive_ymd(today);
    int missing = 0;
    for (int32_t dn = today - HIST_DAYS; dn < today - RECENT_DAYS; dn++) if (om_get(dn) == T_NONE) missing++;
    bool archive = missing > 3 && s_archive_try_ymd != ty;
    if (s_recent_ymd == ty && !archive) return;
    s_job.lat = s_lat;
    s_job.lon = s_lon;
    s_job.today = today;
    s_job.archive = archive;
    if (archive) s_archive_try_ymd = ty;
    s_busy = true;
    if (xTaskCreatePinnedToCoreWithCaps(fetch_task, "dju", 8192, NULL, 2, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        s_busy = false;
        s_next_try = (int64_t)time(NULL) + 300;
    }
}

// ----------------------------------------------------------------------------
// Bilan
// ----------------------------------------------------------------------------

/** Consommation d'un creneau de l'archive (Wh) : index de soutirage, sinon attribut 0. */
static double slot_wh(const cJSON *slot_obj)
{
    double sum = 0, zero = 0;
    bool any = false;
    const cJSON *at;
    cJSON_ArrayForEach(at, slot_obj) {
        int a = atoi(at->string);
        double v = cJSON_IsNumber(at) ? at->valuedouble : 0;
        if (v <= 0) continue;
        if (a == 0) { zero += v; continue; }
        if (a < 256 || a > 274 || (a & 1)) continue;
        any = true;
        sum += v;
    }
    return any ? sum : zero;
}

typedef struct { int n; double a, b, r2, sx, sy; } fit_t;

/** Droite kWh = a + b x DJU sur les jours [from, to) ayant les deux valeurs. */
static bool fit_days(const float *kwh, const float *dju, int from, int to, fit_t *f)
{
    double sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
    int n = 0;
    for (int i = from < 0 ? 0 : from; i < to; i++) {
        if (isnan(kwh[i]) || isnan(dju[i])) continue;
        double x = dju[i], y = kwh[i];
        sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y;
        n++;
    }
    memset(f, 0, sizeof(*f));
    f->n = n;
    if (n < MIN_FIT_DAYS) return false;
    double vx = sxx - sx * sx / n, vy = syy - sy * sy / n, cv = sxy - sx * sy / n;
    if (vx <= 1e-9 || vy <= 1e-9) return false;
    f->b = cv / vx;
    f->a = (sy - f->b * sx) / n;
    f->r2 = cv * cv / (vx * vy);
    f->sx = sx;
    f->sy = sy;
    return true;
}

static double r1(double v) { return round(v * 10.0) / 10.0; }
static double r2(double v) { return round(v * 100.0) / 100.0; }

/** Premier jour (numero) du mois ym (annee x 12 + mois - 1). */
static int32_t month_dn(int ym)
{
    return energy_archive_daynum((uint32_t)((ym / 12) * 10000 + (ym % 12 + 1) * 100 + 1));
}

/** Sommes d'une periode [from, to) : jours ayant consommation et DJU ; false s'il en manque plus de 3. */
static bool period_sum(const float *kwh, const float *dju, int from, int to, double *k, double *d, int *n)
{
    *k = 0; *d = 0; *n = 0;
    if (from < 0 || to > HIST_DAYS || to <= from) return false;
    for (int i = from; i < to; i++) {
        if (isnan(kwh[i]) || isnan(dju[i])) continue;
        *k += kwh[i];
        *d += dju[i];
        (*n)++;
    }
    return *n >= (to - from) - 3 && *n > 0;
}

/**
 * Verdict du mois dernier : ecart de consommation face a la reference (meme mois
 * de l'an dernier avec le comportement de cette annee-la, sinon mois d'avant avec
 * celui des 12 derniers mois), ramene a la meme duree, partage en :
 *   meteo     = kWh par DJU x (DJU du mois - DJU de la reference)
 *   habitudes = ecart total - meteo
 */
static void verdict_json(cJSON *root, const float *kwh, const float *dju, int32_t d0, int cur_ym,
                         const fit_t *fr, bool have_r, const fit_t *fl, bool have_l)
{
    int lm = cur_ym - 1;
    int a = (int)(month_dn(lm) - d0), b = (int)(month_dn(cur_ym) - d0);
    double ck, cd, rk, rd;
    int cn, rn;
    if (!period_sum(kwh, dju, a, b, &ck, &cd, &cn)) return;
    const fit_t *m = NULL;
    const char *mode = NULL;
    int ref_ym = 0;
    bool year_ok = have_l && fl->r2 >= 0.3 && fl->b > 0;
    if (year_ok && period_sum(kwh, dju, (int)(month_dn(lm - 12) - d0), (int)(month_dn(lm - 11) - d0), &rk, &rd, &rn)) {
        m = fl; mode = "year"; ref_ym = lm - 12;
    } else if (have_r && period_sum(kwh, dju, (int)(month_dn(lm - 1) - d0), a, &rk, &rd, &rn)) {
        m = fr; mode = "month"; ref_ym = lm - 1;
    }
    if (!m) return;
    cJSON *v = cJSON_AddObjectToObject(root, "verdict");
    char mk[24];
    snprintf(mk, sizeof(mk), "%04d-%02d", lm / 12, lm % 12 + 1);
    cJSON_AddStringToObject(v, "cur", mk);
    snprintf(mk, sizeof(mk), "%04d-%02d", ref_ym / 12, ref_ym % 12 + 1);
    cJSON_AddStringToObject(v, "ref", mk);
    cJSON_AddStringToObject(v, "mode", mode);
    if (m->r2 < 0.3 || m->b < 0.05) {
        // Consommation qui ne suit pas le froid : pas de partage
        cJSON_AddBoolToObject(v, "weak", true);
        return;
    }
    double scale = (double)cn / rn;                 // reference ramenee a la duree du mois
    double ref_k = rk * scale, ref_d = rd * scale;
    double total = ck - ref_k;
    double weather = m->b * (cd - ref_d);
    double habits = total - weather;
    double expected = ref_k + weather;              // sans changement d'habitudes
    cJSON_AddNumberToObject(v, "kwh", r1(ck));
    cJSON_AddNumberToObject(v, "refKwh", r1(ref_k));
    cJSON_AddNumberToObject(v, "dju", r1(cd));
    cJSON_AddNumberToObject(v, "refDju", r1(ref_d));
    cJSON_AddNumberToObject(v, "weather", r1(weather));
    cJSON_AddNumberToObject(v, "habits", r1(habits));
    if (ref_k > 0) cJSON_AddNumberToObject(v, "pct", r1(total / ref_k * 100.0));
    if (expected > 0) cJSON_AddNumberToObject(v, "habitsPct", r1(habits / expected * 100.0));
    cJSON_AddNumberToObject(v, "days", cn);
}

static void add_fit(cJSON *root, const char *key, const fit_t *f)
{
    cJSON *o = cJSON_AddObjectToObject(root, key);
    cJSON_AddNumberToObject(o, "n", f->n);
    cJSON_AddNumberToObject(o, "slope", r2(f->b));
    cJSON_AddNumberToObject(o, "intercept", r1(f->a));
    cJSON_AddNumberToObject(o, "r2", r2(f->r2));
    if (f->b > 0 && f->sy > 0) {
        double share = f->b * f->sx / f->sy;
        cJSON_AddNumberToObject(o, "heatShare", r2(share < 0 ? 0 : (share > 1 ? 1 : share)));
    }
}

static cJSON *compute(int32_t today, const struct tm *now)
{
    uint64_t zl = es_zlinky();
    if (!zl) return NULL;
    const cfg_general_t *g = cfg_get_general();
    uint64_t sensor = 0;
    const char *reason;
    src_t src = source_of(g, &sensor, &reason);
    int base = g->dju_base >= 10 && g->dju_base <= 22 ? g->dju_base : 18;

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "source", src == SRC_OM ? "openmeteo" : (src == SRC_SENSOR ? "sensor" : "none"));
    cJSON_AddNumberToObject(root, "base", base);
    if (src == SRC_NONE) {
        cJSON_AddStringToObject(root, "reason", reason);
        return root;
    }
    char id[20], sid[20];
    snprintf(id, sizeof(id), "%016llX", (unsigned long long)zl);
    snprintf(sid, sizeof(sid), "%016llX", (unsigned long long)sensor);
    if (src == SRC_SENSOR) cJSON_AddStringToObject(root, "sensor", sid);
    if (src == SRC_OM) {
        cJSON *om = cJSON_AddObjectToObject(root, "om");
        cJSON_AddStringToObject(om, "state", s_state == 1 ? "ok" : (s_state == 2 ? "error" : "pending"));
        if (s_state == 2) cJSON_AddStringToObject(om, "error", s_err);
        if (s_last_ok) cJSON_AddNumberToObject(om, "lastOk", (double)s_last_ok);
    }

    // Jours [today - HIST_DAYS, today - 1] : indice i = dn - d0
    const int32_t d0 = today - HIST_DAYS;
    float *kwh = (float *)heap_caps_malloc(HIST_DAYS * sizeof(float), MALLOC_CAP_SPIRAM);
    float *dju = (float *)heap_caps_malloc(HIST_DAYS * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!kwh || !dju) { free(kwh); free(dju); cJSON_Delete(root); return NULL; }
    for (int i = 0; i < HIST_DAYS; i++) { kwh[i] = NAN; dju[i] = NAN; }

    // Consommation (et sonde) : fichiers du mois de l'archive
    uint32_t y0 = energy_archive_ymd(d0), y1 = energy_archive_ymd(today - 1);
    int ym = (int)(y0 / 10000) * 12 + (int)(y0 / 100 % 100) - 1, ym_end = (int)(y1 / 10000) * 12 + (int)(y1 / 100 % 100) - 1;
    int32_t energy_from = 0;
    for (; ym <= ym_end; ym++) {
        uint32_t key = (uint32_t)((ym / 12) * 100 + ym % 12 + 1);
        cJSON *f = energy_archive_load('d', key);
        if (!f) continue;
        const cJSON *e = cJSON_GetObjectItem(cJSON_GetObjectItem(f, "e"), id), *d;
        cJSON_ArrayForEach(d, e) {
            int32_t dn = energy_archive_daynum(key * 100 + (uint32_t)atoi(d->string));
            int i = (int)(dn - d0);
            if (i < 0 || i >= HIST_DAYS) continue;
            double wh = slot_wh(d);
            if (wh <= 0) continue;
            kwh[i] = (float)(wh / 1000.0);
            if (!energy_from || dn < energy_from) energy_from = dn;
        }
        if (src == SRC_SENSOR) {
            const cJSON *t = cJSON_GetObjectItem(cJSON_GetObjectItem(f, "t"), sid);
            cJSON_ArrayForEach(d, t) {
                int32_t dn = energy_archive_daynum(key * 100 + (uint32_t)atoi(d->string));
                int i = (int)(dn - d0);
                const cJSON *avg = cJSON_GetArrayItem(d, 0);
                if (i < 0 || i >= HIST_DAYS || !cJSON_IsNumber(avg)) continue;
                double x = base - avg->valuedouble / 10.0;
                dju[i] = (float)(x > 0 ? x : 0);
            }
        }
        cJSON_Delete(f);
    }
    if (src == SRC_OM) {
        xSemaphoreTake(mx(), portMAX_DELAY);
        for (int i = 0; i < HIST_DAYS; i++) {
            int16_t t = om_get(d0 + i);
            if (t == T_NONE) continue;
            double x = base - t / 10.0;
            dju[i] = (float)(x > 0 ? x : 0);
        }
        xSemaphoreGive(mx());
    }
    if (energy_from) cJSON_AddNumberToObject(root, "energyFrom", energy_archive_ymd(energy_from));
    int temp_days = 0;
    for (int i = HIST_DAYS - 365; i < HIST_DAYS; i++) if (!isnan(dju[i])) temp_days++;
    cJSON_AddNumberToObject(root, "tempDays", temp_days);

    // Mois : les 12 derniers et le mois en cours (jusqu'a hier)
    int cur_ym = (now->tm_year + 1900) * 12 + now->tm_mon;
    int32_t month_start = today - (now->tm_mday - 1);
    cJSON *months = cJSON_AddArrayToObject(root, "months");
    double m_dju[13], m_kwh[13];
    int m_dt[13], m_de[13];
    for (int k = 0; k < 13; k++) {
        int mym = cur_ym - 12 + k, yy = mym / 12, mm = mym % 12 + 1;
        int32_t a = energy_archive_daynum((uint32_t)(yy * 10000 + mm * 100 + 1));
        int32_t b = k == 12 ? today : energy_archive_daynum((uint32_t)((mym + 1) / 12 * 10000 + ((mym + 1) % 12 + 1) * 100 + 1));
        double sd = 0, se = 0;
        int nt = 0, ne = 0;
        for (int32_t dn = a; dn < b; dn++) {
            int i = (int)(dn - d0);
            if (i < 0 || i >= HIST_DAYS) continue;
            if (!isnan(dju[i])) { sd += dju[i]; nt++; }
            if (!isnan(kwh[i])) { se += kwh[i]; ne++; }
        }
        m_dju[k] = sd; m_kwh[k] = se; m_dt[k] = nt; m_de[k] = ne;
        cJSON *o = cJSON_CreateObject();
        char mk[24];
        snprintf(mk, sizeof(mk), "%04d-%02d", yy, mm);
        cJSON_AddStringToObject(o, "m", mk);
        cJSON_AddNumberToObject(o, "dju", r1(sd));
        cJSON_AddNumberToObject(o, "kwh", r1(se));
        cJSON_AddNumberToObject(o, "dT", nt);
        cJSON_AddNumberToObject(o, "dE", ne);
        cJSON_AddNumberToObject(o, "days", (int)(b - a));
        if (k == 12) cJSON_AddBoolToObject(o, "partial", true);
        cJSON_AddItemToArray(months, o);
    }

    // Mois dernier et le meme mois un an plus tot (DJU)
    {
        int yy = (cur_ym - 1) / 12, mm = (cur_ym - 1) % 12 + 1;
        int32_t a = energy_archive_daynum((uint32_t)(yy * 10000 + mm * 100 + 1));
        int32_t a1 = energy_archive_daynum((uint32_t)((yy - 1) * 10000 + mm * 100 + 1));
        int len = (int)(month_start - a);
        double sd1 = 0;
        int n1 = 0;
        for (int32_t dn = a1; dn < a1 + len; dn++) {
            int i = (int)(dn - d0);
            if (i >= 0 && i < HIST_DAYS && !isnan(dju[i])) { sd1 += dju[i]; n1++; }
        }
        if (m_dt[11] >= len - 3) {
            cJSON *o = cJSON_AddObjectToObject(root, "lastMonth");
            char mk[24];
            snprintf(mk, sizeof(mk), "%04d-%02d", yy, mm);
            cJSON_AddStringToObject(o, "m", mk);
            cJSON_AddNumberToObject(o, "dju", r1(m_dju[11]));
            if (n1 >= len - 3) cJSON_AddNumberToObject(o, "djuLastYear", r1(sd1));
        }
    }

    // Droite des 12 derniers mois (sans le mois en cours) et de l'annee d'avant
    int ms = (int)(month_start - d0);
    fit_t fr, fl;
    bool have_r = fit_days(kwh, dju, HIST_DAYS - 365, ms, &fr);
    bool have_l = fit_days(kwh, dju, 0, HIST_DAYS - 365, &fl);
    if (have_r) {
        add_fit(root, "fit", &fr);
        bool weak = fr.r2 < 0.3 || fr.b < 0.05;
        cJSON_AddBoolToObject(root, "weak", weak);
    } else {
        int need = MIN_FIT_DAYS - fr.n;
        cJSON_AddNumberToObject(root, "needDays", need > 1 ? need : 1);
    }
    if (have_l && fl.r2 >= 0.3 && fl.b > 0) add_fit(root, "fitLast", &fl);

    // A meteo egale : 30 derniers jours compares au modele de l'an dernier
    if (have_l && fl.r2 >= 0.3 && fl.b > 0) {
        double act = 0, exp_ = 0;
        int n = 0;
        for (int i = HIST_DAYS - CMP_DAYS; i < HIST_DAYS; i++) {
            if (isnan(kwh[i]) || isnan(dju[i])) continue;
            act += kwh[i];
            exp_ += fl.a + fl.b * dju[i];
            n++;
        }
        if (n >= MIN_CMP_DAYS && exp_ > 0) {
            cJSON *o = cJSON_AddObjectToObject(root, "compare");
            cJSON_AddNumberToObject(o, "days", n);
            cJSON_AddNumberToObject(o, "kwh", r1(act));
            cJSON_AddNumberToObject(o, "expected", r1(exp_));
            cJSON_AddNumberToObject(o, "pct", r1((act / exp_ - 1.0) * 100.0));
        }
    }

    // Mois en cours (jusqu'a hier) : attendu avec ce froid d'apres les 12 derniers mois
    if (now->tm_mday > 1) {
        double act = 0, exp_ = 0, sd = 0;
        int n = 0;
        for (int i = ms; i < HIST_DAYS; i++) {
            if (i < 0 || isnan(kwh[i]) || isnan(dju[i])) continue;
            act += kwh[i];
            sd += dju[i];
            if (have_r) exp_ += fr.a + fr.b * dju[i];
            n++;
        }
        if (n) {
            cJSON *o = cJSON_AddObjectToObject(root, "current");
            cJSON_AddNumberToObject(o, "days", n);
            cJSON_AddNumberToObject(o, "dju", r1(sd));
            cJSON_AddNumberToObject(o, "kwh", r1(act));
            if (have_r && exp_ > 0) {
                cJSON_AddNumberToObject(o, "expected", r1(exp_));
                cJSON_AddNumberToObject(o, "pct", r1((act / exp_ - 1.0) * 100.0));
            }
        }
    }

    // Verdict : l'ecart du mois dernier, face au meme mois de l'an dernier (sinon
    // au mois d'avant), partage entre la meteo et les habitudes
    verdict_json(root, kwh, dju, d0, cur_ym, &fr, have_r, &fl, have_l);
    free(kwh);
    free(dju);
    return root;
}

cJSON *energy_dju_object(void)
{
    static char *s_cache;
    static uint32_t s_key_ver, s_key_ymd;
    static int64_t s_at;
    static char s_key_src[20];
    static int s_key_base;
    static bool s_key_pos;                      // position reglee (source "auto")
    static SemaphoreHandle_t s_cmx = xSemaphoreCreateMutex();

    int32_t today;
    struct tm now;
    load_once();                                // cache Open-Meteo, meme avant la premiere minute
    if (!today_dn(&today, &now)) return NULL;
    const cfg_general_t *g = cfg_get_general();
    uint32_t ty = energy_archive_ymd(today);
    int64_t t = (int64_t)time(NULL);
    cJSON *out = NULL;
    bool pos = isfinite(g->latitude) && isfinite(g->longitude);
    xSemaphoreTake(s_cmx, portMAX_DELAY);
    bool fresh = s_cache && s_key_ymd == ty && s_key_ver == s_version && s_key_base == g->dju_base &&
                 s_key_pos == pos && !strcmp(s_key_src, g->dju_source) && t - s_at < CACHE_S;
    if (!fresh) {
        cJSON *r = compute(today, &now);
        free(s_cache);
        s_cache = r ? cJSON_PrintUnformatted(r) : NULL;
        cJSON_Delete(r);
        s_key_ymd = ty;
        s_key_ver = s_version;
        s_key_base = g->dju_base;
        s_key_pos = pos;
        strlcpy(s_key_src, g->dju_source, sizeof(s_key_src));
        s_at = t;
    }
    if (s_cache) out = cJSON_Parse(s_cache);
    xSemaphoreGive(s_cmx);
    // Etat d'Open-Meteo a jour, meme avec un bilan en cache
    cJSON *om = out ? cJSON_GetObjectItem(out, "om") : NULL;
    if (om) {
        cJSON_ReplaceItemInObject(om, "state", cJSON_CreateString(s_state == 1 ? "ok" : (s_state == 2 ? "error" : "pending")));
        cJSON_DeleteItemFromObject(om, "error");
        if (s_state == 2) cJSON_AddStringToObject(om, "error", s_err);
    }
    return out;
}
