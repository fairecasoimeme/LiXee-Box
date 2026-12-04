// ============================================================================
// Paquets : installation, catalogue signe, reglages. Voir packages.h et
// PACKAGES.md.
//
// Fichiers :
//   stock/<id>.json (dans le binaire)   paquets livres avec le firmware
//   /littlefs/pkg/<id>.json             paquet installe (manifeste complet)
//   /littlefs/pkg/<id>.models.json      ses modeles, lus par ip_devices
//   /littlefs/pkg/<id>.state.json       origine, verification, reglages
//                                       (secrets sous "pass_<cle>", masques
//                                       par l'API fichiers)
//   /littlefs/pkg/catalog.json          catalogue signe en cache (index + signature)
//   /littlefs/config/packages.json      {"catalog": url} (catalogue d'essai)
//
// Confiance : l'index du catalogue est signe (ECDSA P-256, SHA-256) par la
// cle LiXee ; il donne le SHA-256 de chaque paquet. Paquets livres : signes
// par le fait d'etre dans l'image du firmware. Fichier : non verifie.
// ============================================================================
#include "packages.h"
#include "ip_devices.h"

#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <ctype.h>

static const char *TAG = "PKG";

#define PKG_DIR       "/littlefs/pkg"
#define PKG_CFG       "/littlefs/config/packages.json"
#define CATALOG_FILE  PKG_DIR "/catalog.json"     // catalogue signe en cache
#define CATALOG_URL   "https://raw.githubusercontent.com/fairecasoimeme/LiXee-Box-packages/main/"
#define PKG_MAX       16
#define PKG_TEXT_MAX  (48 * 1024)
#define INDEX_MAX     (64 * 1024)
#define MODELS_MAX    8

// Cles publiques LiXee des paquets (les cles privees ne sont dans aucun depot) :
// la cle courante, puis une cle de secours gardee hors ligne, pour changer de
// cle (perte, fuite) sans mise a jour du firmware.
static const char PKG_PUBKEY[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEfFHhFl/KQJ4z6Ob/4cKYsCXoe7a9\n"
    "XxWRuwmb/gE0HWsCGe0yES/dCuwd5XwnyPUUn7fv+vQR0gUVfWlGxvtK8w==\n"
    "-----END PUBLIC KEY-----\n";
static const char PKG_PUBKEY_BACKUP[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEMOv+1XAAkfIsyB2sVZ0+Fm8zs45Z\n"
    "oIqsKUyO5VGV0rBVXpLkBNSO63yn+YlrNonpSFrqrwRaTTY+bGQ+9aB8BA==\n"
    "-----END PUBLIC KEY-----\n";
static const char *const PKG_PUBKEYS[] = { PKG_PUBKEY, PKG_PUBKEY_BACKUP };
static const size_t PKG_PUBKEY_LEN[] = { sizeof(PKG_PUBKEY), sizeof(PKG_PUBKEY_BACKUP) };

typedef struct {
    char   id[24];
    char   name[48];
    char   version[16];
    char   source[12];              // "catalogue", "livre", "fichier"
    bool   verified;
    char   driver[12];
    char   icon[20];                // icone du manifeste, reprise par ses appareils
    int    nmodels;
    char   models[MODELS_MAX][32];
    cJSON *state;                   // contenu de <id>.state.json
} inst_t;

static inst_t           s_inst[PKG_MAX];
static int              s_ninst;
static cJSON           *s_index;            // index verifie (NULL : aucun)
static char             s_catalog[160] = CATALOG_URL;
static char             s_cat_err[96];
static long long        s_cat_epoch;
static double           s_seq_max;          // plus grand "seq" d'index accepte (anti-rejeu)
static SemaphoreHandle_t s_mx;
static SemaphoreHandle_t s_inst_mx;        // une installation ou desinstallation a la fois

// Operation de fond (reseau)
static volatile bool s_busy;
static bool          s_ok = true;
static char          s_msg[192];
typedef enum { JOB_REFRESH = 1, JOB_INSTALL } job_kind_t;
static job_kind_t    s_job_kind;
static char          s_job_id[24];
static cJSON        *s_job_settings;

static void lock(void)   { xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGiveRecursive(s_mx); }

// ----------------------------------------------------------------------------
// Outils
// ----------------------------------------------------------------------------

static char *read_file(const char *path, size_t max, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = (char *)heap_caps_malloc(max + 1, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (char *)malloc(max + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, max, f);
    fclose(f);
    buf[n] = '\0';
    if (len_out) *len_out = n;
    return buf;
}

static cJSON *read_json(const char *path)
{
    char *t = read_file(path, PKG_TEXT_MAX, NULL);
    if (!t) return NULL;
    cJSON *j = cJSON_Parse(t);
    free(t);
    return j;
}

static bool write_file(const char *path, const char *data, size_t len)
{
    char tmp[80];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    if (!ok) { remove(tmp); return false; }
    remove(path);
    return rename(tmp, path) == 0;
}

static bool write_json(const char *path, const cJSON *j)
{
    char *t = cJSON_Print(j);
    if (!t) return false;
    bool ok = write_file(path, t, strlen(t));
    cJSON_free(t);
    return ok;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : NULL;
}

static void pkg_path(char *out, size_t len, const char *id, const char *suffix)
{
    snprintf(out, len, PKG_DIR "/%s%s", id, suffix);
}

/** Compare deux versions "1.2.3" : <0, 0, >0. */
static int vcmp(const char *a, const char *b)
{
    while ((a && *a) || (b && *b)) {
        long x = a && *a ? strtol(a, (char **)&a, 10) : 0;
        long y = b && *b ? strtol(b, (char **)&b, 10) : 0;
        if (x != y) return x < y ? -1 : 1;
        if (a && *a == '.') a++; else if (a && *a) a = NULL;
        if (b && *b == '.') b++; else if (b && *b) b = NULL;
    }
    return 0;
}

static void sha256_hex(const void *data, size_t len, char out[65])
{
    uint8_t h[32];
    mbedtls_sha256((const unsigned char *)data, len, h, 0);
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static bool verify_sig(const char *data, size_t len, const uint8_t *sig, size_t sig_len)
{
    uint8_t h[32];
    mbedtls_sha256((const unsigned char *)data, len, h, 0);
    bool ok = false;
    for (size_t k = 0; !ok && k < sizeof(PKG_PUBKEYS) / sizeof(PKG_PUBKEYS[0]); k++) {
        mbedtls_pk_context pk;
        mbedtls_pk_init(&pk);
        ok = mbedtls_pk_parse_public_key(&pk, (const unsigned char *)PKG_PUBKEYS[k], PKG_PUBKEY_LEN[k]) == 0 &&
             mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, h, sizeof(h), sig, sig_len) == 0;
        mbedtls_pk_free(&pk);
    }
    return ok;
}

static bool valid_id(const char *id)
{
    if (!id || !islower((unsigned char)id[0]) || strlen(id) >= sizeof(s_inst[0].id)) return false;
    if (!strcmp(id, "catalog") || !strcmp(id, "index")) return false;   // fichiers du module
    for (const char *p = id; *p; p++) if (!islower((unsigned char)*p) && !isdigit((unsigned char)*p) && *p != '-') return false;
    return true;
}

static inst_t *find_inst(const char *id)
{
    for (int i = 0; i < s_ninst; i++) if (!strcmp(s_inst[i].id, id)) return &s_inst[i];
    return NULL;
}

// ----------------------------------------------------------------------------
// HTTP (catalogue)
// ----------------------------------------------------------------------------

typedef struct { char *buf; size_t cap, len; bool overflow; } body_t;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    body_t *b = (body_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && esp_http_client_get_status_code(e->client) == 200) {
        if (b->len + e->data_len > b->cap) { b->overflow = true; return ESP_OK; }
        memcpy(b->buf + b->len, e->data, e->data_len);
        b->len += e->data_len;
    }
    return ESP_OK;
}

/** GET d'une URL du catalogue, corps en PSRAM (termine par '\0'). */
static char *http_fetch(const char *url, size_t max, size_t *len_out, char *err, size_t err_len)
{
    body_t b = {};
    b.cap = max;
    b.buf = (char *)heap_caps_malloc(max + 1, MALLOC_CAP_SPIRAM);
    if (!b.buf) { strlcpy(err, "mémoire insuffisante", err_len); return NULL; }
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 15000;
    cfg.event_handler = http_evt;
    cfg.user_data = &b;
    cfg.buffer_size = 2048;
    cfg.keep_alive_enable = false;
    cfg.user_agent = "LiXee-Box";
    if (!strncmp(url, "https://", 8)) cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t e = c ? esp_http_client_perform(c) : ESP_ERR_NO_MEM;
    int st = c ? esp_http_client_get_status_code(c) : 0;
    if (c) esp_http_client_cleanup(c);
    if (e != ESP_OK || st != 200 || b.overflow) {
        if (b.overflow) strlcpy(err, "fichier trop grand", err_len);
        else if (st && st != 200) snprintf(err, err_len, "réponse HTTP %d", st);
        else snprintf(err, err_len, "catalogue injoignable (%s)", esp_err_to_name(e));
        free(b.buf);
        return NULL;
    }
    b.buf[b.len] = '\0';
    if (len_out) *len_out = b.len;
    return b.buf;
}

// ----------------------------------------------------------------------------
// Etat en memoire
// ----------------------------------------------------------------------------

/** Champs utiles d'un manifeste (installe) dans inst. */
static void fill_inst(inst_t *in, const cJSON *pkg, cJSON *state)
{
    const char *s;
    strlcpy(in->id, jstr(pkg, "id") ? jstr(pkg, "id") : "", sizeof(in->id));
    strlcpy(in->name, (s = jstr(pkg, "name")) ? s : in->id, sizeof(in->name));
    strlcpy(in->version, (s = jstr(pkg, "version")) ? s : "0", sizeof(in->version));
    const cJSON *rq = cJSON_GetObjectItem(pkg, "requires");
    strlcpy(in->driver, (s = jstr(rq, "driver")) ? s : "", sizeof(in->driver));
    strlcpy(in->icon, (s = jstr(pkg, "icon")) ? s : "", sizeof(in->icon));
    in->nmodels = 0;
    const cJSON *m;
    cJSON_ArrayForEach(m, cJSON_GetObjectItem(pkg, "models")) {
        if (in->nmodels < MODELS_MAX && m->string) strlcpy(in->models[in->nmodels++], m->string, sizeof(in->models[0]));
    }
    if (in->state && in->state != state) cJSON_Delete(in->state);
    in->state = state;
    strlcpy(in->source, (s = jstr(state, "source")) ? s : "fichier", sizeof(in->source));
    in->verified = cJSON_IsTrue(cJSON_GetObjectItem(state, "verified"));
}

static void load_installed(void)
{
    DIR *d = opendir(PKG_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && s_ninst < PKG_MAX) {
        size_t n = strlen(e->d_name);
        // <id>.json seulement (pas .models.json, .state.json, index.json)
        if (n < 6 || strcmp(e->d_name + n - 5, ".json") || strchr(e->d_name, '.') != e->d_name + n - 5) continue;
        char id[24];
        if (n - 5 >= sizeof(id)) continue;
        memcpy(id, e->d_name, n - 5);
        id[n - 5] = '\0';
        if (!valid_id(id)) continue;
        char path[80];
        pkg_path(path, sizeof(path), id, ".json");
        cJSON *pkg = read_json(path);
        pkg_path(path, sizeof(path), id, ".state.json");
        cJSON *st = read_json(path);
        if (!pkg || !st) { cJSON_Delete(pkg); cJSON_Delete(st); continue; }
        inst_t *in = &s_inst[s_ninst++];
        memset(in, 0, sizeof(*in));
        fill_inst(in, pkg, st);
        cJSON_Delete(pkg);
        ESP_LOGI(TAG, "Paquet %s %s (%s)", in->id, in->version, in->source);
    }
    closedir(d);
}

/**
 * Catalogue signe en un seul fichier (un CDN met en cache chaque fichier a
 * part : index et signature separes pouvaient se desaccorder apres une
 * publication) : {"format":2, "index":"<texte JSON de l'index>", "sig":"<DER base64>"}.
 * La signature porte sur les octets du texte de l'index. Renvoie l'index analyse.
 */
static cJSON *verify_catalog(const char *text, size_t len, char *err, size_t err_len)
{
    cJSON *outer = cJSON_ParseWithLength(text, len);
    const char *idx = jstr(outer, "index"), *sig64 = jstr(outer, "sig");
    cJSON *r = NULL;
    uint8_t sig[160];
    size_t sn = 0;
    if (!idx || !sig64) strlcpy(err, "catalogue illisible", err_len);
    else if (mbedtls_base64_decode(sig, sizeof(sig), &sn, (const unsigned char *)sig64, strlen(sig64)) != 0 ||
             !verify_sig(idx, strlen(idx), sig, sn)) strlcpy(err, "signature du catalogue invalide", err_len);
    else if (!(r = cJSON_Parse(idx))) strlcpy(err, "index illisible", err_len);
    cJSON_Delete(outer);
    return r;
}

/** Numero de l'index signe ("seq", croissant a chaque publication ; 0 si absent). */
static double index_seq(const cJSON *idx)
{
    const cJSON *s = cJSON_GetObjectItem(idx, "seq");
    return cJSON_IsNumber(s) ? s->valuedouble : 0;
}

/** config/packages.json : catalogue d'essai et plus grand numero d'index vu. */
static void save_cfg(void)
{
    cJSON *cfg = cJSON_CreateObject();
    if (strcmp(s_catalog, CATALOG_URL)) cJSON_AddStringToObject(cfg, "catalog", s_catalog);
    if (s_seq_max > 0) cJSON_AddNumberToObject(cfg, "seq", s_seq_max);
    write_json(PKG_CFG, cfg);
    cJSON_Delete(cfg);
}

static void load_index_cache(void)
{
    size_t n = 0;
    char err[64];
    char *t = read_file(CATALOG_FILE, INDEX_MAX, &n);
    if (t) {
        s_index = verify_catalog(t, n, err, sizeof(err));
        if (s_index && index_seq(s_index) > s_seq_max) s_seq_max = index_seq(s_index);
        struct stat st;
        if (s_index && stat(CATALOG_FILE, &st) == 0) s_cat_epoch = (long long)st.st_mtime;
        if (!s_index) ESP_LOGW(TAG, "Catalogue en cache ignore : %s", err);
    }
    free(t);
    remove(PKG_DIR "/index.json");          // ancien format (index et signature separes)
    remove(PKG_DIR "/index.sig");
}

/** Reglage d'un paquet pour les URL ({cle}) : valeur ou secret ("pass_<cle>"). */
static bool var_cb(const char *pkg, const char *name, char *out, size_t len)
{
    bool ok = false;
    lock();
    inst_t *in = find_inst(pkg);
    const cJSON *set = in ? cJSON_GetObjectItem(in->state, "settings") : NULL;
    const cJSON *v = cJSON_GetObjectItem(set, name);
    if (!v) {
        char k[40];
        snprintf(k, sizeof(k), "pass_%s", name);
        v = cJSON_GetObjectItem(set, k);
    }
    if (cJSON_IsString(v)) { strlcpy(out, v->valuestring, len); ok = true; }
    else if (cJSON_IsNumber(v)) { snprintf(out, len, "%g", v->valuedouble); ok = true; }
    unlock();
    return ok;
}

// ----------------------------------------------------------------------------
// Installation
// ----------------------------------------------------------------------------

/**
 * Nom d'hote public : pas d'adresse IP, pas de nom sans point, pas de domaine
 * local. Un hote "Internet" ne doit pas atteindre le reseau local (permission
 * "lan" affichee a part).
 */
static bool public_host(const char *h)
{
    const char *dot = strrchr(h, '.');
    if (!dot || !dot[1] || h[0] == '.' || h[0] == '-') return false;
    bool digits = true;                                  // 192.168.1.1 : adresse IP
    for (const char *p = h; *p; p++) if (!isdigit((unsigned char)*p) && *p != '.') { digits = false; break; }
    if (digits) return false;
    static const char *const LOCAL[] = { ".local", ".lan", ".home", ".box", ".internal", ".localdomain",
                                         ".home.arpa", ".localhost", ".intranet", ".corp", ".private" };
    size_t n = strlen(h);
    for (size_t i = 0; i < sizeof(LOCAL) / sizeof(LOCAL[0]); i++) {
        size_t l = strlen(LOCAL[i]);
        if (n >= l && !strcasecmp(h + n - l, LOCAL[i])) return false;
    }
    return true;
}

static bool host_allowed(const cJSON *perm, const char *base)
{
    char host[64];
    if (!ip_devices_base_host(base, host, sizeof(host))) return false;   // https://hote[:port] seulement
    if (!public_host(host)) return false;
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(perm, "internet")) {
        if (cJSON_IsString(x) && !strcasecmp(x->valuestring, host)) return true;
    }
    return false;
}

/** Chemins d'un modele de service : ajoutes a la base, ils commencent par / ou ?. */
static bool path_ok(const cJSON *v) { return cJSON_IsString(v) && (v->valuestring[0] == '/' || v->valuestring[0] == '?'); }

static bool service_paths_ok(const cJSON *model)
{
    const cJSON *h = cJSON_GetObjectItem(model, "http"), *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(h, "poll")) if (!path_ok(x)) return false;
    // OAuth2 : jeton demande sur la meme base (le secret ne part que vers l'hote declare)
    const cJSON *au = cJSON_GetObjectItem(h, "auth");
    if (au && (!cJSON_IsObject(au) || !path_ok(cJSON_GetObjectItem(au, "token")) ||
               !cJSON_IsString(cJSON_GetObjectItem(au, "basic")))) return false;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(model, "action")) {
        const cJSON *u = cJSON_GetObjectItem(x, "http");
        if (u && !path_ok(u)) return false;
    }
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(model, "status")) {
        const cJSON *u = cJSON_GetObjectItem(x, "set");
        if (u && !path_ok(u)) return false;
    }
    return true;
}

/** Le modele commande-t-il des appareils (actions, mesures modifiables) ? */
static bool model_controls(const cJSON *model)
{
    if (cJSON_GetArraySize(cJSON_GetObjectItem(model, "action")) > 0) return true;
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(model, "status")) if (cJSON_GetObjectItem(x, "set")) return true;
    return false;
}

static bool model_taken_elsewhere(const char *key, const char *id, bool verified)
{
    // Modele personnel (tpu/) ou d'un autre paquet : refuse. Modele livre
    // (tp/) : un paquet verifie le remplace (Freebox : ancien tp/ip.json
    // revenu par une sauvegarde), un paquet non verifie non.
    char *js = ip_devices_models_json();
    cJSON *arr = js ? cJSON_Parse(js) : NULL;
    free(js);
    bool taken = false;
    const cJSON *o;
    cJSON_ArrayForEach(o, arr) {
        const char *k = jstr(o, "key"), *p = jstr(o, "pkg");
        if (!k || strcmp(k, key)) continue;
        if (p) taken = taken || strcmp(p, id) != 0;
        else taken = taken || cJSON_IsTrue(cJSON_GetObjectItem(o, "user")) || !verified;
    }
    cJSON_Delete(arr);
    return taken;
}

/** Reglages : anciens conserves, nouveaux appliques ; secret vide = inchange. */
static const char *merge_settings(const cJSON *defs, const cJSON *old, const cJSON *given, cJSON *out)
{
    const cJSON *d;
    cJSON_ArrayForEach(d, defs) {
        const char *key = jstr(d, "key");
        if (!key || strlen(key) > 30) continue;
        const char *type = jstr(d, "type");
        bool secret = type && !strcmp(type, "secret");
        char sk[40];
        snprintf(sk, sizeof(sk), "%s%s", secret ? "pass_" : "", key);
        const cJSON *g = cJSON_GetObjectItem(given, key);
        const cJSON *o = cJSON_GetObjectItem(old, sk);
        char val[200] = "";             // cle d API en base 64 : ~100 caracteres
        if (cJSON_IsString(g) && (g->valuestring[0] || !secret)) strlcpy(val, g->valuestring, sizeof(val));
        else if (cJSON_IsNumber(g)) snprintf(val, sizeof(val), "%.6g", g->valuedouble);
        else if (cJSON_IsString(o)) strlcpy(val, o->valuestring, sizeof(val));
        else if (jstr(d, "default")) strlcpy(val, jstr(d, "default"), sizeof(val));
        if (!val[0] && cJSON_IsTrue(cJSON_GetObjectItem(d, "required"))) {
            const char *lab = jstr(d, "label");
            return lab ? lab : key;
        }
        // Caracteres de controle refuses : un retour a la ligne dans un reglage
        // passe dans un en-tete (Authorization) y ajouterait d'autres en-tetes
        for (const char *c = val; *c; c++) {
            if ((unsigned char)*c < 0x20 || *c == 0x7F) { const char *lab = jstr(d, "label"); return lab ? lab : key; }
        }
        if (type && !strcmp(type, "number") && val[0]) {
            char *end;
            strtod(val, &end);
            if (*end) { const char *lab = jstr(d, "label"); return lab ? lab : key; }
        }
        cJSON_AddStringToObject(out, sk, val);
    }
    return NULL;
}

static bool wait_model(const char *key)
{
    for (int i = 0; i < 50; i++) {
        if (ip_devices_has_model(key)) return true;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
}

/**
 * Verifie puis installe un paquet (pkg : objet, garde par l'appelant).
 * Ecrit ses fichiers, recharge les modeles, cree ses services, allume son pilote.
 */
static esp_err_t install_doc_locked(const cJSON *pkg, const char *source, bool verified, const cJSON *settings,
                                    bool migrate, char *msg, size_t len);

/** migrate : paquet livre installe au demarrage, meme module Appareils IP coupe. */
static esp_err_t install_doc(const cJSON *pkg, const char *source, bool verified, const cJSON *settings,
                             bool migrate, char *msg, size_t len)
{
    xSemaphoreTake(s_inst_mx, portMAX_DELAY);
    esp_err_t e = install_doc_locked(pkg, source, verified, settings, migrate, msg, len);
    xSemaphoreGive(s_inst_mx);
    return e;
}

/** Attribution d'un service : {name, url}, lien https affiche avec le paquet. */
static bool valid_attribution(const cJSON *a)
{
    const char *n = jstr(a, "name"), *u = jstr(a, "url");
    if (!cJSON_IsObject(a) || !n || !u || !n[0] || strlen(n) > 40 || strlen(u) > 120) return false;
    if (strncmp(u, "https://", 8) || !u[8]) return false;
    for (const char *c = n; *c; c++) if ((unsigned char)*c < 0x20 || *c == '<' || *c == '>') return false;
    for (const char *c = u; *c; c++) {
        if ((unsigned char)*c <= 0x20 || *c == '"' || *c == '\'' || *c == '<' || *c == '>' || *c == '\\') return false;
    }
    return true;
}

static bool valid_page(const char *p)
{
    if (!p || p[0] != '#' || !p[1] || strlen(p) > 32) return false;
    for (const char *c = p + 1; *c; c++) if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') return false;
    return true;
}

static esp_err_t install_doc_locked(const cJSON *pkg, const char *source, bool verified, const cJSON *settings,
                                    bool migrate, char *msg, size_t len)
{
    const char *id = jstr(pkg, "id"), *name = jstr(pkg, "name"), *ver = jstr(pkg, "version");
    if (!valid_id(id)) { strlcpy(msg, "Identifiant du paquet invalide (minuscules, chiffres, tirets, 23 au plus)", len); return ESP_ERR_INVALID_ARG; }
    if (!name || !ver) { strlcpy(msg, "Paquet incomplet : name et version attendus", len); return ESP_ERR_INVALID_ARG; }
    if (cJSON_GetObjectItem(pkg, "page") && !valid_page(jstr(pkg, "page"))) {
        strlcpy(msg, "page : #nom d'une page de la box attendu", len);
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *attr = cJSON_GetObjectItem(pkg, "attribution");
    if (attr && !valid_attribution(attr)) {
        strlcpy(msg, "attribution : {name, url https} attendu", len);
        return ESP_ERR_INVALID_ARG;
    }
    const char *minfw = jstr(pkg, "minFirmware");
    if (minfw && vcmp(esp_app_get_description()->version, minfw) < 0) {
        snprintf(msg, len, "%s demande le firmware %s ou plus récent", name, minfw);
        return ESP_ERR_NOT_SUPPORTED;
    }
    const cJSON *rq = cJSON_GetObjectItem(pkg, "requires");
    const cJSON *x;
    cJSON_ArrayForEach(x, cJSON_GetObjectItem(rq, "modules")) {
        if (!cJSON_IsString(x)) continue;
        if (!strcmp(x->valuestring, "ip")) {
            if (!migrate && !ip_devices_enabled()) { snprintf(msg, len, "%s nécessite le module Appareils IP : activez-le d'abord", name); return ESP_ERR_INVALID_STATE; }
        } else {
            snprintf(msg, len, "Module %s inconnu de ce firmware", x->valuestring);
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    const char *driver = jstr(rq, "driver");
    if (driver && strcmp(driver, "freebox")) { snprintf(msg, len, "Pilote %s absent de ce firmware", driver); return ESP_ERR_NOT_SUPPORTED; }

    // Modeles : Internet en HTTPS vers les hotes declares seulement
    const cJSON *perm = cJSON_GetObjectItem(pkg, "permissions");
    const cJSON *models = cJSON_GetObjectItem(pkg, "models");
    if (models && !cJSON_IsObject(models)) { strlcpy(msg, "models : objet attendu", len); return ESP_ERR_INVALID_ARG; }
    int nm = 0;
    const cJSON *m;
    cJSON_ArrayForEach(m, models) {
        const cJSON *h = cJSON_GetObjectItem(cJSON_GetArrayItem(m, 0), "http");
        if (!m->string || strlen(m->string) >= 32 || !cJSON_IsObject(h)) { strlcpy(msg, "Modèle invalide", len); return ESP_ERR_INVALID_ARG; }
        if (++nm > MODELS_MAX) { snprintf(msg, len, "%d modèles au plus", MODELS_MAX); return ESP_ERR_INVALID_ARG; }
        const char *base = jstr(h, "base"), *drv = jstr(h, "driver");
        if (base) {
            if (!host_allowed(perm, base)) { snprintf(msg, len, "%s : %s absent de permissions.internet, ou hôte non public (https://nom.domaine attendu, ni IP ni nom local)", m->string, base); return ESP_ERR_INVALID_ARG; }
            if (!service_paths_ok(cJSON_GetArrayItem(m, 0))) { snprintf(msg, len, "%s : chemins de service attendus (commencent par / ou ?)", m->string); return ESP_ERR_INVALID_ARG; }
        } else if (!(drv && driver && !strcmp(drv, driver)) && !cJSON_IsTrue(cJSON_GetObjectItem(perm, "lan"))) {
            snprintf(msg, len, "%s : appareil du réseau local sans permissions.lan", m->string);
            return ESP_ERR_INVALID_ARG;
        }
        if (!cJSON_IsTrue(cJSON_GetObjectItem(perm, "control")) && model_controls(cJSON_GetArrayItem(m, 0))) {
            snprintf(msg, len, "%s : actions ou écritures sans permissions.control", m->string);
            return ESP_ERR_INVALID_ARG;
        }
        if (model_taken_elsewhere(m->string, id, verified)) { snprintf(msg, len, "Le modèle %s existe déjà sur la box", m->string); return ESP_ERR_INVALID_STATE; }
    }
    const cJSON *dev;
    cJSON_ArrayForEach(dev, cJSON_GetObjectItem(pkg, "devices")) {
        const char *mk = jstr(dev, "model");
        const cJSON *h = mk ? cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(models, mk), 0), "http") : NULL;
        if (!jstr(h, "base")) { strlcpy(msg, "devices : modèle de service du paquet attendu", len); return ESP_ERR_INVALID_ARG; }
    }

    char opath[80];
    pkg_path(opath, sizeof(opath), id, ".json");
    cJSON *old_pkg = read_json(opath);             // version installee (hotes), NULL sinon
    lock();
    inst_t *old = find_inst(id);
    if (!old && s_ninst >= PKG_MAX) { unlock(); cJSON_Delete(old_pkg); snprintf(msg, len, "%d paquets au plus", PKG_MAX); return ESP_ERR_NO_MEM; }
    // Un fichier ne remplace pas un paquet verifie : il reprendrait ses
    // appareils et ses secrets (cle d'API) pour les envoyer ailleurs
    if (old && old->verified && !verified) {
        unlock();
        cJSON_Delete(old_pkg);
        snprintf(msg, len, "%s (paquet vérifié) est déjà installé : désinstallez-le avant d'installer un fichier du même nom", old->name);
        return ESP_ERR_INVALID_STATE;
    }
    // Pas de retour a une version plus ancienne (corrigee depuis)
    if (old && verified && !migrate && vcmp(ver, old->version) < 0) {
        unlock();
        cJSON_Delete(old_pkg);
        snprintf(msg, len, "%s %s est déjà installé : version %s plus ancienne refusée", name, old->version, ver);
        return ESP_ERR_INVALID_STATE;
    }
    // Secrets repris seulement s'ils partent vers les memes destinations
    const cJSON *old_set = old ? cJSON_GetObjectItem(old->state, "settings") : NULL;
    const cJSON *operm = cJSON_GetObjectItem(old_pkg, "permissions");
    const cJSON *oi = cJSON_GetObjectItem(operm, "internet"), *ni = cJSON_GetObjectItem(perm, "internet");
    bool same_dest = old_pkg && ((!oi && !ni) || (oi && ni && cJSON_Compare(oi, ni, true))) &&
                     cJSON_IsTrue(cJSON_GetObjectItem(operm, "lan")) == cJSON_IsTrue(cJSON_GetObjectItem(perm, "lan"));
    cJSON *kept = NULL;
    if (old_set && !same_dest) {
        kept = cJSON_Duplicate(old_set, true);
        for (cJSON *it = kept ? kept->child : NULL, *nx; it; it = nx) {
            nx = it->next;
            if (it->string && !strncmp(it->string, "pass_", 5)) cJSON_Delete(cJSON_DetachItemViaPointer(kept, it));
        }
        old_set = kept;
        ESP_LOGW(TAG, "%s : destinations changées, secrets enregistrés non repris", id);
    }
    cJSON_Delete(old_pkg);
    cJSON *set = cJSON_CreateObject();
    const char *missing = merge_settings(cJSON_GetObjectItem(pkg, "settings"), old_set, settings, set);
    cJSON_Delete(kept);                             // missing pointe dans pkg, pas dans kept
    // Modeles disparus d'une version a l'autre
    char gone[MODELS_MAX][32];
    int ngone = 0;
    for (int i = 0; old && i < old->nmodels; i++) {
        if (!cJSON_GetObjectItem(models, old->models[i])) strlcpy(gone[ngone++], old->models[i], sizeof(gone[0]));
    }
    unlock();
    if (missing) { cJSON_Delete(set); snprintf(msg, len, "Réglage « %s » manquant ou invalide", missing); return ESP_ERR_INVALID_ARG; }

    // Fichiers
    mkdir(PKG_DIR, 0775);
    char path[80];
    cJSON *state = cJSON_CreateObject();
    cJSON_AddStringToObject(state, "source", source);
    cJSON_AddBoolToObject(state, "verified", verified);
    cJSON_AddNumberToObject(state, "installed", (double)time(NULL));
    cJSON_AddItemToObject(state, "settings", set);
    static const char *const SUF[3] = { ".json", ".models.json", ".state.json" };
    char *prev[3] = {};
    size_t prev_len[3] = {};
    for (int i = 0; old && i < 3; i++) {
        pkg_path(path, sizeof(path), id, SUF[i]);
        prev[i] = read_file(path, PKG_TEXT_MAX, &prev_len[i]);
    }
    pkg_path(path, sizeof(path), id, SUF[0]);
    bool ok = write_json(path, pkg);
    pkg_path(path, sizeof(path), id, SUF[1]);
    if (ok) ok = models ? write_json(path, models) : (remove(path), true);
    pkg_path(path, sizeof(path), id, SUF[2]);
    if (ok) ok = write_json(path, state);
    if (!ok) {
        // Retour a la version precedente (ou rien) : jamais de paquet a moitie installe
        for (int i = 0; i < 3; i++) {
            pkg_path(path, sizeof(path), id, SUF[i]);
            if (!prev[i] || !write_file(path, prev[i], prev_len[i])) remove(path);
        }
    }
    for (int i = 0; i < 3; i++) free(prev[i]);
    if (!ok) { cJSON_Delete(state); strlcpy(msg, "Écriture en flash impossible", len); return ESP_FAIL; }

    lock();
    inst_t *in = find_inst(id);
    if (!in && s_ninst < PKG_MAX) { in = &s_inst[s_ninst++]; memset(in, 0, sizeof(*in)); }
    if (in) fill_inst(in, pkg, state);
    else cJSON_Delete(state);       // impossible : installations serialisees, place verifiee
    unlock();

    for (int i = 0; i < ngone; i++) ip_devices_remove_model(gone[i]);
    ip_devices_reload_models();
    cJSON_ArrayForEach(m, models) if (m->string && !wait_model(m->string)) ESP_LOGW(TAG, "Modèle %s non chargé", m->string);
    if (driver && !strcmp(driver, "freebox")) ip_devices_fbx_set_enabled(true);

    // Services (appareils virtuels)
    char err[96] = "";
    int idx = 0, created = 0;
    cJSON_ArrayForEach(dev, cJSON_GetObjectItem(pkg, "devices")) {
        char uid[48];
        const char *u = jstr(dev, "uid");
        snprintf(uid, sizeof(uid), "%s:%s", id, u ? u : jstr(dev, "model"));
        (void)idx++;
        uint64_t ieee = 0;
        esp_err_t e = ip_devices_add_service(jstr(dev, "model"), uid, jstr(dev, "alias"), &ieee, err, sizeof(err));
        if (e == ESP_OK) created++;
        else if (e != ESP_ERR_INVALID_STATE) ESP_LOGW(TAG, "%s : service %s : %s", id, jstr(dev, "model"), err);
        else ip_devices_poll_now(ieee);                   // deja la : reglages peut-etre changes
    }
    if (old) snprintf(msg, len, "%s mis à jour (%s)", name, ver);
    else snprintf(msg, len, "%s installé%s", name, created ? " : appareil créé" : "");
    ESP_LOGI(TAG, "Paquet %s %s installé (%s%s)", id, ver, source, verified ? ", vérifié" : ", non vérifié");
    return ESP_OK;
}

static esp_err_t install_text(const char *text, size_t n, const char *source, bool verified, const char *expect_id,
                              const cJSON *settings, char *msg, size_t len)
{
    cJSON *pkg = cJSON_ParseWithLength(text, n);
    if (!cJSON_IsObject(pkg)) { cJSON_Delete(pkg); strlcpy(msg, "Paquet illisible (JSON attendu)", len); return ESP_ERR_INVALID_ARG; }
    if (expect_id && (!jstr(pkg, "id") || strcmp(jstr(pkg, "id"), expect_id))) {
        cJSON_Delete(pkg);
        strlcpy(msg, "Paquet différent de celui du catalogue", len);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = install_doc(pkg, source, verified, settings, false, msg, len);
    cJSON_Delete(pkg);
    return e;
}

// ----------------------------------------------------------------------------
// Catalogue et paquets livres
// ----------------------------------------------------------------------------

static const cJSON *index_entry(const char *id)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(s_index, "packages")) {
        const char *x = jstr(e, "id");
        if (x && !strcmp(x, id)) return e;
    }
    return NULL;
}

// Paquets livres (EMBED_TXTFILES, termines par '\0')
extern const char stock_freebox_start[] asm("_binary_freebox_json_start");
static const struct { const char *id; const char *text; } STOCK[] = {
    { "freebox", stock_freebox_start },
};
#define STOCK_N (sizeof(STOCK) / sizeof(STOCK[0]))

static cJSON *stock_pkg(const char *id)
{
    for (size_t i = 0; id && i < STOCK_N; i++) if (!strcmp(STOCK[i].id, id)) return cJSON_Parse(STOCK[i].text);
    return NULL;
}

static void job_refresh(void)
{
    char url[200], err[96] = "";
    size_t n = 0;
    lock();
    snprintf(url, sizeof(url), "%scatalog.json", s_catalog);
    unlock();
    char *t = http_fetch(url, INDEX_MAX, &n, err, sizeof(err));
    cJSON *idx = t ? verify_catalog(t, n, err, sizeof(err)) : NULL;
    // Rejeu : un index signe plus ancien que le dernier accepte (ancien
    // catalogue resservi, versions de paquets corrigees depuis) est refuse
    lock();
    const double seq_max = s_seq_max;
    unlock();
    if (idx && index_seq(idx) < seq_max) {
        cJSON_Delete(idx);
        idx = NULL;
        strlcpy(err, "catalogue plus ancien que celui déjà lu : refusé", sizeof(err));
    }
    if (idx) {
        mkdir(PKG_DIR, 0775);
        write_file(CATALOG_FILE, t, n);
    }
    free(t);
    lock();
    if (idx && index_seq(idx) > s_seq_max) { s_seq_max = index_seq(idx); save_cfg(); }
    if (idx) { cJSON_Delete(s_index); s_index = idx; s_cat_epoch = (long long)time(NULL); s_cat_err[0] = '\0'; }
    else strlcpy(s_cat_err, err, sizeof(s_cat_err));
    s_ok = idx != NULL;
    snprintf(s_msg, sizeof(s_msg), idx ? "Catalogue à jour" : "Catalogue : %s", err);
    unlock();
}

static void job_install(void)
{
    char err[96] = "", url[264], expect[65] = "", fbuf[96] = "";
    lock();
    const cJSON *e = index_entry(s_job_id);
    const char *file = e ? jstr(e, "file") : NULL;
    if (file) {
        strlcpy(fbuf, file, sizeof(fbuf));          // l'index peut changer apres unlock()
        file = fbuf;
        snprintf(url, sizeof(url), "%s%s", s_catalog, file);
        strlcpy(expect, jstr(e, "sha256") ? jstr(e, "sha256") : "", sizeof(expect));
    }
    unlock();
    if (!file || strstr(file, "..") || strlen(expect) != 64) {
        s_ok = false;
        strlcpy(s_msg, "Paquet absent du catalogue", sizeof(s_msg));
        return;
    }
    size_t n = 0;
    char *t = http_fetch(url, PKG_TEXT_MAX, &n, err, sizeof(err));
    if (!t) { s_ok = false; snprintf(s_msg, sizeof(s_msg), "Téléchargement impossible : %s", err); return; }
    char got[65];
    sha256_hex(t, n, got);
    if (strcasecmp(got, expect)) {
        free(t);
        s_ok = false;
        strlcpy(s_msg, "Empreinte du paquet différente de celle du catalogue signé : installation refusée", sizeof(s_msg));
        return;
    }
    char msg[160];
    s_ok = install_text(t, n, "catalogue", true, s_job_id, s_job_settings, msg, sizeof(msg)) == ESP_OK;
    free(t);
    strlcpy(s_msg, msg, sizeof(s_msg));
}

static void worker(void *arg)
{
    if (s_job_kind == JOB_REFRESH) job_refresh();
    else job_install();
    cJSON_Delete(s_job_settings);
    s_job_settings = NULL;
    s_busy = false;
    vTaskDelete(NULL);
}

static esp_err_t start_job(job_kind_t kind, const char *id, const cJSON *settings, char *msg, size_t len)
{
    lock();
    if (s_busy) { unlock(); strlcpy(msg, "Opération déjà en cours", len); return ESP_ERR_INVALID_STATE; }
    s_busy = true;
    s_job_kind = kind;
    strlcpy(s_job_id, id ? id : "", sizeof(s_job_id));
    s_job_settings = settings ? cJSON_Duplicate(settings, true) : NULL;
    strlcpy(s_msg, kind == JOB_REFRESH ? "Lecture du catalogue..." : "Téléchargement...", sizeof(s_msg));
    unlock();
    // Pile interne : poignee de main TLS (comme la tache ipdev)
    if (xTaskCreate(worker, "pkg", 10240, NULL, 3, NULL) != pdPASS) {
        cJSON_Delete(s_job_settings);
        s_job_settings = NULL;
        s_busy = false;
        strlcpy(msg, "Mémoire insuffisante", len);
        return ESP_ERR_NO_MEM;
    }
    strlcpy(msg, s_msg, len);
    return ESP_OK;
}

// ----------------------------------------------------------------------------
// API
// ----------------------------------------------------------------------------

static esp_err_t uninstall_locked(const char *id, char *msg, size_t len);

/**
 * Fichiers de pkg/ sans paquet complet (manifeste + etat), restes d'une
 * ecriture interrompue : supprimes, sinon ip_devices chargerait des modeles
 * qu'aucun paquet ne permet de retirer. Renvoie le nombre supprime.
 */
static int remove_orphans(void)
{
    DIR *d = opendir(PKG_DIR);
    if (!d) return 0;
    char (*gone)[64] = (char (*)[64])heap_caps_calloc(24, 64, MALLOC_CAP_SPIRAM);
    int n = 0;
    struct dirent *e;
    while (gone && (e = readdir(d)) != NULL && n < 24) {
        const char *f = e->d_name;
        if (!strcmp(f, "catalog.json")) continue;
        size_t l = strlen(f);
        bool tmp = l > 4 && !strcmp(f + l - 4, ".tmp");
        char id[24];
        size_t k = strcspn(f, ".");
        if (!tmp && k < sizeof(id)) {
            memcpy(id, f, k);
            id[k] = '\0';
            if (find_inst(id)) continue;
        }
        if (l < 64) strlcpy(gone[n++], f, 64);
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        char path[96];
        snprintf(path, sizeof(path), PKG_DIR "/%s", gone[i]);
        remove(path);
        ESP_LOGW(TAG, "Fichier orphelin supprimé : %s", gone[i]);
    }
    free(gone);
    return n;
}

/** Icone d'un paquet installe, pour les appareils de ses modeles. */
static bool icon_cb(const char *pkg, char *out, size_t len)
{
    lock();
    const inst_t *in = pkg ? find_inst(pkg) : NULL;
    bool ok = in && in->icon[0];
    if (ok) strlcpy(out, in->icon, len);
    unlock();
    return ok;
}

esp_err_t packages_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutex();
    if (!s_inst_mx) s_inst_mx = xSemaphoreCreateMutex();
    cJSON *cfg = read_json(PKG_CFG);
    if (jstr(cfg, "catalog")) strlcpy(s_catalog, jstr(cfg, "catalog"), sizeof(s_catalog));
    const cJSON *sq = cJSON_GetObjectItem(cfg, "seq");
    if (cJSON_IsNumber(sq)) s_seq_max = sq->valuedouble;
    cJSON_Delete(cfg);
    load_installed();
    int orphans = remove_orphans();
    load_index_cache();
    ip_devices_set_var_cb(var_cb);
    ip_devices_set_icon_cb(icon_cb);
    if (s_ninst || orphans) ip_devices_reload_models();     // reglages disponibles pour les URL

    // Freebox : pilote integre devenu paquet. Une box qui l'utilisait (acces
    // accorde ou appareils Freebox) recoit le paquet livre, sans rien perdre.
    if (!find_inst("freebox") && (ip_devices_fbx_enabled() || ip_devices_count_model("Freebox") ||
                                  ip_devices_count_model("Freebox-Presence"))) {
        cJSON *p = stock_pkg("freebox");
        char msg[128];
        if (p && install_doc(p, "livre", true, NULL, true, msg, sizeof(msg)) == ESP_OK)
            ESP_LOGI(TAG, "Freebox : paquet livré installé (migration)");
        else ESP_LOGW(TAG, "Freebox : migration impossible : %s", p ? msg : "paquet livré illisible");
        cJSON_Delete(p);
    }
    ESP_LOGI(TAG, "%d paquet(s), catalogue %s", s_ninst, s_index ? "en cache" : "jamais lu");
    return ESP_OK;
}

/** Description d'un paquet pour la page : depuis son manifeste, ou l'entree d'index. */
static void add_meta(cJSON *o, const cJSON *src)
{
    static const char *const KEYS[] = { "name", "author", "category", "icon", "description", "minFirmware", "page" };
    for (size_t i = 0; i < sizeof(KEYS) / sizeof(KEYS[0]); i++) {
        const char *v = jstr(src, KEYS[i]);
        if (v && !cJSON_GetObjectItem(o, KEYS[i])) cJSON_AddStringToObject(o, KEYS[i], v);
    }
    static const char *const OBJ[] = { "permissions", "requires", "settings", "attribution" };
    for (size_t i = 0; i < sizeof(OBJ) / sizeof(OBJ[0]); i++) {
        const cJSON *v = cJSON_GetObjectItem(src, OBJ[i]);
        if (v && !cJSON_GetObjectItem(o, OBJ[i])) cJSON_AddItemToObject(o, OBJ[i], cJSON_Duplicate(v, true));
    }
}

static cJSON *entry_for(cJSON *arr, const char *id)
{
    cJSON *o;
    cJSON_ArrayForEach(o, arr) if (!strcmp(jstr(o, "id"), id)) return o;
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddItemToArray(arr, o);
    return o;
}

/** Version disponible la plus recente (catalogue ou livree). */
static void set_avail(cJSON *o, const char *ver, const char *source)
{
    const char *cur = jstr(o, "available");
    if (cur && vcmp(cur, ver) >= 0) return;
    cJSON_DeleteItemFromObject(o, "available");
    cJSON_DeleteItemFromObject(o, "availableFrom");
    cJSON_AddStringToObject(o, "available", ver);
    cJSON_AddStringToObject(o, "availableFrom", source);
}

char *packages_list_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "packages");
    lock();
    cJSON_AddBoolToObject(root, "busy", s_busy);
    cJSON_AddBoolToObject(root, "ok", s_ok);
    cJSON_AddStringToObject(root, "message", s_msg);
    cJSON *cat = cJSON_AddObjectToObject(root, "catalog");
    cJSON_AddBoolToObject(cat, "custom", strcmp(s_catalog, CATALOG_URL) != 0);
    cJSON_AddNumberToObject(cat, "fetched", (double)s_cat_epoch);
    cJSON_AddStringToObject(cat, "error", s_cat_err);
    cJSON_AddBoolToObject(root, "ipOn", ip_devices_enabled());

    // Installes
    for (int i = 0; i < s_ninst; i++) {
        const inst_t *in = &s_inst[i];
        cJSON *o = entry_for(arr, in->id);
        cJSON_AddBoolToObject(o, "installed", true);
        cJSON_AddStringToObject(o, "version", in->version);
        cJSON_AddStringToObject(o, "source", in->source);
        cJSON_AddBoolToObject(o, "verified", in->verified);
        cJSON_AddStringToObject(o, "name", in->name);
        int ndev = 0;
        for (int k = 0; k < in->nmodels; k++) ndev += ip_devices_count_model(in->models[k]);
        cJSON_AddNumberToObject(o, "devices", ndev);
        // Reglages : valeurs, secrets seulement signales
        cJSON *vals = cJSON_AddObjectToObject(o, "values");
        const cJSON *s;
        cJSON_ArrayForEach(s, cJSON_GetObjectItem(in->state, "settings")) {
            if (!s->string) continue;
            if (!strncmp(s->string, "pass_", 5)) cJSON_AddBoolToObject(vals, s->string + 5, cJSON_IsString(s) && s->valuestring[0]);
            else if (cJSON_IsString(s)) cJSON_AddStringToObject(vals, s->string, s->valuestring);
        }
        char path[80];
        pkg_path(path, sizeof(path), in->id, ".json");
        cJSON *pkg = read_json(path);
        add_meta(o, pkg);
        cJSON_Delete(pkg);
    }
    // Catalogue
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(s_index, "packages")) {
        const char *id = jstr(e, "id"), *ver = jstr(e, "version");
        if (!valid_id(id) || !ver) continue;
        cJSON *o = entry_for(arr, id);
        set_avail(o, ver, "catalogue");
        add_meta(o, e);
    }
    unlock();
    // Livres avec le firmware
    for (size_t i = 0; i < STOCK_N; i++) {
        cJSON *p = stock_pkg(STOCK[i].id);
        if (p && jstr(p, "version")) {
            cJSON *o = entry_for(arr, STOCK[i].id);
            set_avail(o, jstr(p, "version"), "livre");
            add_meta(o, p);
        }
        cJSON_Delete(p);
    }
    // Mise a jour proposee. Un paquet installe depuis un fichier peut etre
    // remplace par la version verifiee de meme numero (memes appareils)
    cJSON *o;
    cJSON_ArrayForEach(o, arr) {
        const char *av = jstr(o, "available"), *ver = jstr(o, "version");
        if (!cJSON_IsTrue(cJSON_GetObjectItem(o, "installed")) || !av || !ver) continue;
        bool unverified = !cJSON_IsTrue(cJSON_GetObjectItem(o, "verified"));
        if (vcmp(av, ver) > 0 || (unverified && vcmp(av, ver) == 0)) {
            cJSON_AddStringToObject(o, "update", av);
            if (unverified) cJSON_AddBoolToObject(o, "toVerified", true);
        }
    }
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return txt;
}

esp_err_t packages_install(const char *id, const cJSON *settings, char *msg, size_t len)
{
    if (!valid_id(id)) { strlcpy(msg, "Paquet inconnu", len); return ESP_ERR_NOT_FOUND; }
    if (s_busy) { strlcpy(msg, "Opération déjà en cours", len); return ESP_ERR_INVALID_STATE; }
    cJSON *stock = stock_pkg(id);
    lock();
    const cJSON *e = index_entry(id);
    const char *cv = e ? jstr(e, "version") : NULL;
    bool from_cat = cv && (!stock || vcmp(cv, jstr(stock, "version")) > 0);
    unlock();
    if (!stock && !from_cat) { strlcpy(msg, "Paquet inconnu", len); return ESP_ERR_NOT_FOUND; }
    if (from_cat) {
        cJSON_Delete(stock);
        return start_job(JOB_INSTALL, id, settings, msg, len);
    }
    esp_err_t r = install_doc(stock, "livre", true, settings, false, msg, len);
    cJSON_Delete(stock);
    lock();
    s_ok = r == ESP_OK;
    strlcpy(s_msg, msg, sizeof(s_msg));
    unlock();
    return r;
}

esp_err_t packages_install_text(const char *text, size_t text_len, const cJSON *settings, char *msg, size_t len)
{
    if (text_len > PKG_TEXT_MAX) { strlcpy(msg, "Paquet trop grand (48 Ko au plus)", len); return ESP_ERR_INVALID_SIZE; }
    return install_text(text, text_len, "fichier", false, NULL, settings, msg, len);
}

bool packages_is_installed(const char *id)
{
    if (!s_mx || !id) return false;
    lock();
    bool r = find_inst(id) != NULL;
    unlock();
    return r;
}

esp_err_t packages_uninstall(const char *id, char *msg, size_t len)
{
    xSemaphoreTake(s_inst_mx, portMAX_DELAY);
    esp_err_t e = uninstall_locked(id, msg, len);
    xSemaphoreGive(s_inst_mx);
    return e;
}

static esp_err_t uninstall_locked(const char *id, char *msg, size_t len)
{
    lock();
    inst_t *in = id ? find_inst(id) : NULL;
    if (!in) { unlock(); strlcpy(msg, "Paquet non installé", len); return ESP_ERR_NOT_FOUND; }
    inst_t copy = *in;
    cJSON_Delete(in->state);
    *in = s_inst[--s_ninst];
    memset(&s_inst[s_ninst], 0, sizeof(s_inst[0]));
    unlock();
    int removed = 0;
    for (int k = 0; k < copy.nmodels; k++) removed += ip_devices_remove_model(copy.models[k]);
    if (!strcmp(copy.driver, "freebox")) ip_devices_fbx_set_enabled(false);
    static const char *const SUF[] = { ".json", ".models.json", ".state.json" };
    char path[80];
    for (size_t i = 0; i < 3; i++) { pkg_path(path, sizeof(path), copy.id, SUF[i]); remove(path); }
    ip_devices_reload_models();
    snprintf(msg, len, "%s désinstallé%s", copy.name, removed ? " (appareils retirés)" : "");
    ESP_LOGI(TAG, "Paquet %s désinstallé, %d appareil(s) retiré(s)", copy.id, removed);
    return ESP_OK;
}

esp_err_t packages_set_settings(const char *id, const cJSON *settings, char *msg, size_t len)
{
    char path[80];
    pkg_path(path, sizeof(path), id ? id : "", ".json");
    cJSON *pkg = valid_id(id) ? read_json(path) : NULL;
    lock();
    inst_t *in = pkg ? find_inst(id) : NULL;
    if (!in) { unlock(); cJSON_Delete(pkg); strlcpy(msg, "Paquet non installé", len); return ESP_ERR_NOT_FOUND; }
    cJSON *set = cJSON_CreateObject();
    const char *missing = merge_settings(cJSON_GetObjectItem(pkg, "settings"), cJSON_GetObjectItem(in->state, "settings"),
                                         settings, set);
    if (missing) {
        unlock();
        snprintf(msg, len, "Réglage « %s » manquant ou invalide", missing);   // missing pointe dans pkg
        cJSON_Delete(set);
        cJSON_Delete(pkg);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_ReplaceItemInObject(in->state, "settings", set);
    pkg_path(path, sizeof(path), id, ".state.json");
    bool ok = write_json(path, in->state);
    char models[MODELS_MAX][32];
    int nm = in->nmodels;
    memcpy(models, in->models, sizeof(models));
    unlock();
    cJSON_Delete(pkg);
    if (!ok) { strlcpy(msg, "Écriture en flash impossible", len); return ESP_FAIL; }
    // Releve immediat des services du paquet (nouvelle ville, nouvelle cle...)
    for (int k = 0; k < nm; k++) ip_devices_poll_model(models[k]);
    strlcpy(msg, "Réglages enregistrés", len);
    return ESP_OK;
}

esp_err_t packages_refresh(const char *url, char *msg, size_t len)
{
    if (url && !strcmp(url, "default")) url = CATALOG_URL;           // retour au catalogue LiXee
    if (url && url[0] && ((strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) || strlen(url) >= sizeof(s_catalog) - 1)) {
        strlcpy(msg, "Adresse de catalogue invalide", len);
        return ESP_ERR_INVALID_ARG;
    }
    // Verrou garde jusqu'au lancement : une installation en cours garde son index
    lock();
    if (s_busy) { unlock(); strlcpy(msg, "Opération déjà en cours", len); return ESP_ERR_INVALID_STATE; }
    if (url && url[0]) {
        snprintf(s_catalog, sizeof(s_catalog), "%s%s", url, url[strlen(url) - 1] == '/' ? "" : "/");
        save_cfg();                 // le numero d'index vu reste : pas de rejeu en changeant d'adresse
        cJSON_Delete(s_index);
        s_index = NULL;
    }
    esp_err_t e = start_job(JOB_REFRESH, NULL, NULL, msg, len);
    unlock();
    return e;
}
