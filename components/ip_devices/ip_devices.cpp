// ============================================================================
// Appareils IP (Shelly, Tasmota...) - voir ip_devices.h et IP_DEVICES.md
// ============================================================================
#include "ip_devices.h"
#include "sdkconfig.h"

#if !CONFIG_LIXEE_IP_DEVICES
// Module retire a la compilation : fonctions vides
esp_err_t ip_devices_init(void) { return ESP_OK; }
void ip_devices_register_report_cb(ipdev_report_cb_t) {}
bool ip_devices_enabled(void) { return false; }
esp_err_t ip_devices_set_enabled(bool) { return ESP_ERR_NOT_SUPPORTED; }
bool ip_devices_is_ip(uint64_t) { return false; }
int  ip_devices_count(void) { return 0; }
bool ip_devices_get(int, ipdev_info_t *) { return false; }
bool ip_devices_find(uint64_t, ipdev_info_t *) { return false; }
esp_err_t ip_devices_send_action(uint64_t, int, uint8_t, int32_t) { return ESP_ERR_NOT_SUPPORTED; }
void ip_devices_poll_now(uint64_t) {}
char *ip_devices_list_json(void) { return NULL; }
char *ip_devices_models_json(void) { return NULL; }
char *ip_devices_probe_json(const char *, uint16_t, const char *, const char *) { return NULL; }
esp_err_t ip_devices_add(const char *, uint16_t, const char *, const char *, const char *, int, const char *,
                         uint64_t *, char *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ip_devices_update(uint64_t, const char *, uint16_t, const char *, const char *, const char *, int,
                            char *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ip_devices_remove(uint64_t, bool) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ip_devices_set_matter_endpoint(uint64_t, uint16_t) { return ESP_ERR_NOT_SUPPORTED; }
void ip_devices_register_removed_cb(ipdev_removed_cb_t) {}
bool ip_devices_has_cluster(uint64_t, uint16_t) { return false; }
esp_err_t ip_devices_send_onoff(uint64_t, bool) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ip_devices_send_named_action(uint64_t, const char *) { return ESP_ERR_NOT_SUPPORTED; }
char *ip_devices_model_json(const char *) { return NULL; }
esp_err_t ip_devices_add_ref(const char *, const char *, const char *, const char *, const char *, int, uint64_t *,
                             char *err, size_t err_len) { if (err && err_len) strlcpy(err, "module IP absent", err_len); return ESP_ERR_NOT_SUPPORTED; }
uint64_t ip_devices_mac_key(const char *) { return 0; }
void ip_devices_set_ocpp_driver(ipdev_drv_fetch_t, ipdev_drv_action_t) {}
esp_err_t ip_devices_fbx_op(int) { return ESP_ERR_NOT_SUPPORTED; }
bool ip_devices_fbx_enabled(void) { return false; }
esp_err_t ip_devices_fbx_set_enabled(bool) { return ESP_ERR_NOT_SUPPORTED; }
void ip_devices_set_var_cb(ipdev_var_cb_t) {}
void ip_devices_set_icon_cb(ipdev_icon_cb_t) {}
bool ip_devices_model_icon(const char *, char *, size_t) { return false; }
void ip_devices_reload_models(void) {}
esp_err_t ip_devices_add_service(const char *, const char *, const char *, uint64_t *, char *err, size_t err_len)
{ if (err && err_len) strlcpy(err, "module IP absent", err_len); return ESP_ERR_NOT_SUPPORTED; }
int ip_devices_remove_model(const char *) { return 0; }
int ip_devices_count_model(const char *) { return 0; }
void ip_devices_poll_model(const char *) {}
bool ip_devices_has_model(const char *) { return false; }
bool ip_devices_base_host(const char *, char *, size_t) { return false; }
esp_err_t ip_devices_scan_start(void) { return ESP_ERR_NOT_SUPPORTED; }
char *ip_devices_scan_json(void) { return NULL; }
esp_err_t ip_devices_write(uint64_t, uint16_t, uint16_t, const char *, char *err, size_t err_len)
{ if (err && err_len) strlcpy(err, "module IP absent", err_len); return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ip_devices_save_model(const char *, const char *, char *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
char *ip_devices_fetch(const char *, uint16_t, const char *, const char *, const char *, const char *, char *err, size_t err_len)
{ if (err && err_len) strlcpy(err, "module IP absent", err_len); return NULL; }
#else

#include "device_data.h"
#include "fbx.h"
#include "udp_json.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include "mbedtls/sha256.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "esp_netif.h"
#include "esp_attr.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <dirent.h>
#include <time.h>

static const char *TAG = "IPDEV";

#define LIST_FILE      "/littlefs/db/ip_devices.json"
#define TPL_USER       "/littlefs/tpu/" IPDEV_TEMPLATE_FILE
#define TPL_BASE       "/littlefs/tp/" IPDEV_TEMPLATE_FILE
#define HTTP_TIMEOUT   3000
#define HTTPS_TIMEOUT  10000        // service Internet : DNS + poignee de main TLS
#define PKG_DIR        "/littlefs/pkg"
#define PKG_MODELS_SUFFIX ".models.json"
#define RESP_MAX       8192
#define RESEND_S       300          // valeur inchangee republiee au moins toutes les 5 min
#define BACKOFF_MAX_S  300

#define M_MAX     32
#define ST_MAX    16
#define ACT_MAX   8
#define POLL_MAX  6
#define DET_MAX   3
#define MAP_MAX   6                 // texte -> nombre (modes Marstek : Auto, AI, Manual, Passive, UPS)
#define URL_LEN   112
#define ACT_LEN   160               // action : URL, ou requete JSON d'un appareil UDP (ES.SetMode Marstek)
#define UDP_TIMEOUT_MS  500         // reseau local : reponse en quelques ms, datagramme perdu renvoye
#define UDP_TRIES       3
#define UDP_PROBE_MS    400         // detection : deux essais, un appareil HTTP n'attend pas longtemps
#define UDP_PROBE_TRIES 2
#define UDP_SCAN_MS     1500        // recherche : reponses a une diffusion
#define POLL_LEN  320               // URL de releve (service Internet : longue requete)
#define PATH_LEN  64

// ----------------------------------------------------------------------------
// Modeles (tp/ip.json)
// ----------------------------------------------------------------------------

typedef enum { AUTH_NONE = 0, AUTH_BASIC, AUTH_DIGEST, AUTH_TASMOTA } auth_t;

typedef struct { char url[URL_LEN]; char path[PATH_LEN]; bool has_gt; double gt; } urlpath_t;

typedef struct {
    uint16_t cluster, attr;
    int8_t   src;               // index de l'URL de releve ("src"), -1 : n'importe laquelle
    char     path[PATH_LEN];
    char     path_sub[PATH_LEN]; // "json_sub" : valeur soustraite, lue dans la meme reponse ("" : aucune)
    double   scale;
    double   offset;            // ajoute a la valeur lue avant scale (ex. -2731 : dixiemes de kelvin -> de degre)
    bool     has_def;           // "default" : valeur de l'appareil quand le chemin manque (reponse lue)
    double   def;
    bool     is_bool;
    int      nmap;
    char     mtxt[MAP_MAX][12];
    int32_t  mval[MAP_MAX];
    char     set[URL_LEN];      // mesure modifiable : URL avec {value} (valeur de l'appareil)
    char     set0[URL_LEN];     // "set0" : commande envoyee pour la valeur 0 (WiZ : scene 0 = retour au blanc)
} mstatus_t;

typedef struct {
    int      command;
    int32_t  value;
    uint8_t  endpoint;
    bool     no_poll;           // "poll": false : pas de releve apres (envoi periodique, go-e ids)
    bool     has_range;         // "min" / "max" : valeur {value} bornee (WiZ : luminosite 10 a 100 %)
    int32_t  vmin, vmax;
    char     url[ACT_LEN];
} maction_t;

typedef struct {
    char      key[32];
    char      label[48];
    char      vendor[24];
    auth_t    auth;
    int       npoll;
    char      poll[POLL_MAX][POLL_LEN];
    int       ndet;
    urlpath_t det[DET_MAX];
    urlpath_t mac, name;
    urlpath_t serial;           // sans MAC dans l'API : numero de serie (cle derivee)
    bool      fbx;              // "driver":"freebox" : releves et commandes par le pilote Freebox (fbx.cpp)
    bool      ocpp;             // "driver":"ocpp" : borne de recharge, composant ocpp (ip_devices_set_ocpp_driver)
    uint16_t  udp;              // "udp" : transport UDP JSON sur ce port (WiZ 38899, Marstek 30000) ;
                                // releves, detection et actions sont des requetes JSON, pas des URL
    bool      udp_src;          // port source = port de l'appareil (Marstek ne repond qu'a lui)
    char      base[72];         // service Internet : "https://hote" (paquet), URL = base + chemin
    // OAuth2 "client credentials" (http.auth) : jeton demande en POST au
    // chemin tok_path de la meme base, avec "Authorization: Basic <tok_basic>"
    // (variables {reglage} du paquet, sans encodage), garde jusqu'a expiration
    char      tok_path[48];
    char      tok_basic[24];
    char      token[384];
    int64_t   token_exp_us;
    char      pkg[24];          // paquet qui fournit le modele ("" : tp/ ou tpu/)
    char      tfile[64];        // fichier de template de la fiche ("" : ip.json de tp/ ou tpu/)
    uint16_t  interval;         // intervalle de releve propose (s), 0 : defaut
    bool      quota;            // service a quota : jamais releve plus souvent que son intervalle
    bool      user;             // modele personnel (tpu/)
    int       nst;
    mstatus_t st[ST_MAX];
    int       nact;
    maction_t act[ACT_MAX];
} model_t;

static model_t *s_models;
static int      s_nmodels;

// ----------------------------------------------------------------------------
// Appareils
// ----------------------------------------------------------------------------

typedef struct {
    bool     used;
    uint64_t ieee;
    char     ip[40];
    uint16_t port;
    char     model[32];
    char     user[32];
    char     pass[64];
    uint16_t interval;
    char     key[33];               // cle de reveil (lot 3)
    char     ref[40];               // reference du pilote (Freebox : id de l'hote suivi)
    uint16_t matter_ep;
    // Etat (non enregistre)
    bool     online;
    int64_t  last_ok_us;
    int64_t  next_us;
    uint8_t  fails;
    uint32_t polls, errors;
    char     last_error[48];
    int64_t  last_req_us;           // derniere requete a un service a quota (0 : aucune)
    bool     has_val[ST_MAX];
    int32_t  last_val[ST_MAX];
    int64_t  sent_us[ST_MAX];
} ipdev_entry_t;

static ipdev_entry_t            *s_dev;
static SemaphoreHandle_t s_mx;
static bool              s_enabled;
static TaskHandle_t      s_task;
static QueueHandle_t     s_q;
static ipdev_report_cb_t s_cb;
static ipdev_removed_cb_t s_removed_cb;

typedef enum { JOB_POLL = 1, JOB_ACTION, JOB_RELOAD, JOB_FBX, JOB_WRITE } job_kind_t;
typedef struct { job_kind_t kind; uint64_t ieee; int command; uint8_t endpoint; int32_t value; } job_t;

static void reload_models_now(void);
static SemaphoreHandle_t s_reload_done;     // rechargement fait par la tache ipdev

static void lock(void)   { xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGiveRecursive(s_mx); }
static int64_t now_us(void) { return esp_timer_get_time(); }

static void jstr(const cJSON *o, const char *k, char *out, size_t len)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    if (cJSON_IsString(v) && v->valuestring) strlcpy(out, v->valuestring, len);
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static char *read_file(const char *path, size_t max)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *buf = (char *)heap_caps_malloc(max + 1, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (char *)malloc(max + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, max, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static const model_t *find_model(const char *key)
{
    for (int i = 0; i < s_nmodels; i++) if (!strcmp(s_models[i].key, key)) return &s_models[i];
    return NULL;
}

static void parse_urlpath(const cJSON *o, urlpath_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(o)) return;
    jstr(o, "url", out->url, sizeof(out->url));
    jstr(o, "path", out->path, sizeof(out->path));
    // "gt" : la valeur doit aussi etre un nombre superieur (ex. num_meters > 0)
    const cJSON *g = cJSON_GetObjectItem(o, "gt");
    if (cJSON_IsNumber(g)) { out->has_gt = true; out->gt = g->valuedouble; }
}

/**
 * Modeles d'un fichier de templates. Un modele deja connu (meme cle) est
 * remplace a sa place : tpu/ip.json, lu apres tp/ip.json, ajoute ses modeles
 * et remplace ceux du meme nom, comme device_data le fait modele par modele.
 */
static void add_models(const char *path, const char *pkg)
{
    char *txt = read_file(path, 64 * 1024);
    if (!txt) return;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) { ESP_LOGE(TAG, "%s illisible", path); return; }
    const cJSON *it;
    cJSON_ArrayForEach(it, root) {
        const cJSON *m = cJSON_GetArrayItem(it, 0);
        const cJSON *h = cJSON_GetObjectItem(m, "http");
        if (!it->string || !cJSON_IsObject(h)) continue;
        int slot = -1;
        for (int i = 0; i < s_nmodels && slot < 0; i++) if (!strcmp(s_models[i].key, it->string)) slot = i;
        if (slot < 0) {
            if (s_nmodels >= M_MAX) { ESP_LOGW(TAG, "Plus de %d modeles : %s ignore", M_MAX, it->string); continue; }
            slot = s_nmodels++;
        }
        model_t *md = &s_models[slot];
        memset(md, 0, sizeof(*md));
        strlcpy(md->key, it->string, sizeof(md->key));
        jstr(h, "label", md->label, sizeof(md->label));
        if (!md->label[0]) strlcpy(md->label, md->key, sizeof(md->label));
        jstr(h, "vendor", md->vendor, sizeof(md->vendor));
        jstr(h, "base", md->base, sizeof(md->base));
        const cJSON *au = cJSON_GetObjectItem(h, "auth");
        if (cJSON_IsObject(au)) {
            jstr(au, "token", md->tok_path, sizeof(md->tok_path));
            jstr(au, "basic", md->tok_basic, sizeof(md->tok_basic));
        }
        md->interval = (uint16_t)jnum(h, "interval", 0);
        // Quota du service : API a cle (jeton OAuth, EcoWatt) ou "quota": true
        md->quota = md->tok_path[0] || cJSON_IsTrue(cJSON_GetObjectItem(h, "quota"));
        md->user = !pkg && !strcmp(path, TPL_USER);
        if (pkg) {
            strlcpy(md->pkg, pkg, sizeof(md->pkg));
            strlcpy(md->tfile, path, sizeof(md->tfile));
        }
        char drv[16] = "";
        jstr(h, "driver", drv, sizeof(drv));
        md->fbx = !strcmp(drv, "freebox");
        md->ocpp = !strcmp(drv, "ocpp");
        // Transport UDP JSON : "udp": 38899, ou {"port": 30000, "src": true}
        const cJSON *u = cJSON_GetObjectItem(h, "udp");
        if (cJSON_IsNumber(u)) md->udp = (uint16_t)u->valueint;
        else if (cJSON_IsObject(u)) {
            md->udp = (uint16_t)jnum(u, "port", 0);
            md->udp_src = cJSON_IsTrue(cJSON_GetObjectItem(u, "src"));
        }
        char a[12] = "";
        jstr(h, "auth", a, sizeof(a));
        md->auth = !strcmp(a, "basic") ? AUTH_BASIC : !strcmp(a, "digest") ? AUTH_DIGEST
                 : !strcmp(a, "tasmota") ? AUTH_TASMOTA : AUTH_NONE;
        const cJSON *p;
        cJSON_ArrayForEach(p, cJSON_GetObjectItem(h, "poll")) {
            if (md->npoll < POLL_MAX && cJSON_IsString(p)) strlcpy(md->poll[md->npoll++], p->valuestring, POLL_LEN);
        }
        cJSON_ArrayForEach(p, cJSON_GetObjectItem(h, "detect")) {
            if (md->ndet < DET_MAX) parse_urlpath(p, &md->det[md->ndet++]);
        }
        parse_urlpath(cJSON_GetObjectItem(h, "mac"), &md->mac);
        parse_urlpath(cJSON_GetObjectItem(h, "name"), &md->name);
        parse_urlpath(cJSON_GetObjectItem(h, "serial"), &md->serial);
        cJSON_ArrayForEach(p, cJSON_GetObjectItem(m, "status")) {
            const cJSON *path = cJSON_GetObjectItem(p, "json");
            const cJSON *cl = cJSON_GetObjectItem(p, "cluster");
            if (md->nst >= ST_MAX || !cJSON_IsString(path) || !cJSON_IsString(cl)) continue;
            mstatus_t *s = &md->st[md->nst++];
            s->cluster = (uint16_t)strtoul(cl->valuestring, NULL, 16);
            s->attr = (uint16_t)jnum(p, "attribut", 0);
            strlcpy(s->path, path->valuestring, sizeof(s->path));
            jstr(p, "json_sub", s->path_sub, sizeof(s->path_sub));
            s->scale = jnum(p, "scale", 1);
            s->offset = jnum(p, "offset", 0);
            const cJSON *df = cJSON_GetObjectItem(p, "default");
            s->has_def = cJSON_IsNumber(df);
            s->def = s->has_def ? df->valuedouble : 0;
            // "src" (et non "poll", lu par device_data pour la scrutation Zigbee) :
            // reponse a lire quand plusieurs URL donnent les memes noms (voies EM1)
            s->src = (int8_t)jnum(p, "src", -1);
            s->is_bool = s->cluster == 0x0006 && s->attr == 0x0000;
            jstr(p, "set", s->set, sizeof(s->set));
            jstr(p, "set0", s->set0, sizeof(s->set0));
            const cJSON *mp, *e;
            if (cJSON_IsObject(mp = cJSON_GetObjectItem(p, "map"))) {
                cJSON_ArrayForEach(e, mp) {
                    if (s->nmap >= MAP_MAX || !cJSON_IsNumber(e)) continue;
                    strlcpy(s->mtxt[s->nmap], e->string, sizeof(s->mtxt[0]));
                    s->mval[s->nmap++] = e->valueint;
                }
            }
        }
        cJSON_ArrayForEach(p, cJSON_GetObjectItem(m, "action")) {
            const cJSON *u = cJSON_GetObjectItem(p, "http");
            if (!cJSON_IsString(u)) u = cJSON_GetObjectItem(p, "udp");      // requete d'un appareil UDP
            if (md->nact >= ACT_MAX || !cJSON_IsString(u)) continue;
            maction_t *ac = &md->act[md->nact++];
            ac->command = (int)jnum(p, "command", 0);
            ac->value = (int32_t)jnum(p, "value", 0);
            ac->endpoint = (uint8_t)jnum(p, "endpoint", 0);
            ac->no_poll = cJSON_IsFalse(cJSON_GetObjectItem(p, "poll"));
            const cJSON *lo = cJSON_GetObjectItem(p, "min"), *hi = cJSON_GetObjectItem(p, "max");
            if (cJSON_IsNumber(lo) && cJSON_IsNumber(hi) && lo->valuedouble <= hi->valuedouble) {
                ac->has_range = true;
                ac->vmin = (int32_t)lo->valuedouble;
                ac->vmax = (int32_t)hi->valuedouble;
            }
            strlcpy(ac->url, u->valuestring, sizeof(ac->url));
        }
    }
    cJSON_Delete(root);
}

static void load_models(void)
{
    if (!s_models) {
        s_models = (model_t *)heap_caps_calloc(M_MAX, sizeof(model_t), MALLOC_CAP_SPIRAM);
        if (!s_models) s_models = (model_t *)calloc(M_MAX, sizeof(model_t));
        if (!s_models) return;
    }
    s_nmodels = 0;
    add_models(TPL_BASE, NULL);
    add_models(TPL_USER, NULL);
    // Modeles des paquets installes
    DIR *dir = opendir(PKG_DIR);
    if (dir) {
        struct dirent *e;
        const size_t sl = strlen(PKG_MODELS_SUFFIX);
        while ((e = readdir(dir)) != NULL) {
            size_t n = strlen(e->d_name);
            if (n <= sl || n - sl >= 24 || strcmp(e->d_name + n - sl, PKG_MODELS_SUFFIX)) continue;
            char id[24], path[64];
            memcpy(id, e->d_name, n - sl);
            id[n - sl] = '\0';
            snprintf(path, sizeof(path), PKG_DIR "/%s" PKG_MODELS_SUFFIX, id);
            add_models(path, id);
        }
        closedir(dir);
    }
    if (!s_nmodels) ESP_LOGW(TAG, "Templates %s introuvables", IPDEV_TEMPLATE_FILE);
    else ESP_LOGI(TAG, "%d modele(s) d'appareil IP", s_nmodels);
}

// ----------------------------------------------------------------------------
// Chemins JSON : "a.b[0].c", "*" = n'importe quel enfant
// ----------------------------------------------------------------------------

static const cJSON *jpath(const cJSON *node, const char *path)
{
    if (!node) return NULL;
    if (!*path) return node;
    // Segment courant
    char seg[PATH_LEN];
    size_t n = strcspn(path, ".");
    if (n >= sizeof(seg)) return NULL;
    memcpy(seg, path, n);
    seg[n] = '\0';
    const char *rest = path[n] == '.' ? path + n + 1 : path + n;
    // Index de tableau : "nom[2]" ; ou premier element dont un champ vaut
    // une valeur : "nom[cle=valeur]" (texte : commence par valeur ; nombre :
    // egal), par exemple "signals[jour={date}].values[pas={hour}].hvalue"
    char *br = strchr(seg, '[');
    int idx = -1;
    char fkey[24] = "", fval[40] = "";
    if (br) {
        char *eq = strchr(br + 1, '=');
        char *cl = strchr(br + 1, ']');
        if (eq && cl && eq < cl) {
            size_t kl = (size_t)(eq - br - 1), vl = (size_t)(cl - eq - 1);
            if (kl >= sizeof(fkey) || vl >= sizeof(fval)) return NULL;
            memcpy(fkey, br + 1, kl); fkey[kl] = '\0';
            memcpy(fval, eq + 1, vl); fval[vl] = '\0';
        } else {
            idx = atoi(br + 1);
        }
        *br = '\0';
    }
    const cJSON *next;
    if (!strcmp(seg, "*")) {
        const cJSON *c;
        cJSON_ArrayForEach(c, node) {
            const cJSON *x = c;
            if (idx >= 0) x = cJSON_GetArrayItem(c, idx);
            const cJSON *r = jpath(x, rest);
            if (r) return r;
        }
        return NULL;
    }
    next = seg[0] ? cJSON_GetObjectItemCaseSensitive(node, seg) : node;
    if (idx >= 0) next = cJSON_GetArrayItem(next, idx);
    if (fkey[0]) {
        const cJSON *c, *hit = NULL;
        cJSON_ArrayForEach(c, next) {
            const cJSON *f = cJSON_GetObjectItemCaseSensitive(c, fkey);
            if ((cJSON_IsString(f) && !strncmp(f->valuestring, fval, strlen(fval))) ||
                (cJSON_IsNumber(f) && fval[0] && f->valuedouble == atof(fval))) { hit = c; break; }
        }
        next = hit;
    }
    return next ? jpath(next, rest) : NULL;
}

/** Heure lue en texte : "2026-12-04T08:26" (ISO, heure locale) ou "08:26",
 *  rendue en minutes depuis minuit (affichee HH:MM par le type "time"). */
static bool clock_minutes(const char *v, double *out)
{
    const char *h = v;
    if (strlen(v) >= 16 && v[4] == '-' && v[7] == '-' && v[10] == 'T') h = v + 11;
    if (!isdigit((unsigned char)h[0]) || !isdigit((unsigned char)h[1]) || h[2] != ':' ||
        !isdigit((unsigned char)h[3]) || !isdigit((unsigned char)h[4])) return false;
    if (h == v && h[5] && h[5] != ':') return false;
    int hh = (h[0] - '0') * 10 + (h[1] - '0'), mm = (h[3] - '0') * 10 + (h[4] - '0');
    if (hh > 23 || mm > 59) return false;
    *out = hh * 60 + mm;
    return true;
}

/** Valeur d'un etat ; false si absente ou illisible. */
static bool status_value(const mstatus_t *s, const cJSON *v, int32_t *out)
{
    double d;
    if (cJSON_IsBool(v)) d = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) d = v->valuedouble;
    else if (cJSON_IsString(v) && v->valuestring) {
        for (int i = 0; i < s->nmap; i++) {
            if (!strcasecmp(v->valuestring, s->mtxt[i])) { *out = s->mval[i]; return true; }
        }
        char *end;
        if (!clock_minutes(v->valuestring, &d)) {
            d = strtod(v->valuestring, &end);
            if (end == v->valuestring) return false;
        }
    } else return false;
    if (s->is_bool) { *out = d != 0 ? 1 : 0; return true; }
    double x = (d + s->offset) * s->scale;
    if (!isfinite(x) || x > 2147483647.0 || x < -2147483648.0) return false;
    *out = (int32_t)lround(x);
    return true;
}

// ----------------------------------------------------------------------------
// HTTP
// ----------------------------------------------------------------------------

typedef struct { char *buf; size_t cap, len; bool overflow; } body_t;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    body_t *b = (body_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && esp_http_client_get_status_code(e->client) == 200) {
        if (!b->buf) return ESP_OK;                     // commande : la reponse ne sert pas
        if (b->len + e->data_len >= b->cap) { b->overflow = true; return ESP_OK; }
        memcpy(b->buf + b->len, e->data, e->data_len);
        b->len += e->data_len;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

static void url_encode(const char *in, char *out, size_t len)
{
    static const char HEX[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < len; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[o++] = (char)c;
        else { out[o++] = '%'; out[o++] = HEX[c >> 4]; out[o++] = HEX[c & 15]; }
    }
    out[o] = '\0';
}

/**
 * GET http://ip:port/path ; corps (200 seulement) dans buf. *status : code HTTP
 * (401 : identifiants), 0 si l'appareil ne repond pas.
 */
static esp_err_t http_get(const char *ip, uint16_t port, const char *path, auth_t auth,
                          const char *user, const char *pass, char *buf, size_t cap, int *status)
{
    char url[256];
    // Chemin local obligatoire : "@hote/x" ferait de l'IP un nom d'utilisateur et
    // enverrait la requete (et les identifiants) vers un autre serveur
    if (!path || path[0] != '/') return ESP_ERR_INVALID_ARG;
    for (const char *c = path; *c; c++) if ((unsigned char)*c < 0x20) return ESP_ERR_INVALID_ARG;
    int n = snprintf(url, sizeof(url), "http://%s:%u%s", ip, (unsigned)(port ? port : 80), path);
    if (auth == AUTH_TASMOTA && user && user[0] && n > 0 && n < (int)sizeof(url)) {
        char u[64], p[96];
        url_encode(user, u, sizeof(u));
        url_encode(pass ? pass : "", p, sizeof(p));
        n += snprintf(url + n, sizeof(url) - n, "%suser=%s&password=%s", strchr(path, '?') ? "&" : "?", u, p);
    }
    if (n <= 0 || n >= (int)sizeof(url)) return ESP_ERR_INVALID_SIZE;
    body_t b = { buf, cap, 0, false };
    if (buf && cap) buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = HTTP_TIMEOUT;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = http_evt;
    cfg.user_data = &b;
    cfg.buffer_size = 1024;
    cfg.keep_alive_enable = false;
    if ((auth == AUTH_BASIC || auth == AUTH_DIGEST) && user && user[0]) {
        cfg.username = user;
        cfg.password = pass ? pass : "";
        // Basic : envoye d'emblee ; Digest : sur le defi 401 (Shelly Gen2, SHA-256)
        cfg.auth_type = auth == AUTH_BASIC ? HTTP_AUTH_TYPE_BASIC : HTTP_AUTH_TYPE_NONE;
    }
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_http_client_perform(c);
    int st = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    // Code recu meme si la lecture echoue ensuite (404 sans longueur, connexion
    // fermee) : l'appareil repond, la detection peut essayer les autres modeles
    if (status) *status = (err == ESP_OK || (st >= 100 && st != 200)) ? st : 0;
    if (err != ESP_OK) return err;
    if (st != 200) return ESP_FAIL;
    if (b.overflow) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

static ipdev_var_cb_t s_var_cb;
static ipdev_icon_cb_t s_icon_cb;
static ipdev_drv_fetch_t  s_ocpp_fetch;
static ipdev_drv_action_t s_ocpp_action;

/**
 * Variables {nom} d'une URL de paquet : {date} et {date+1} (AAAA-MM-JJ,
 * heure locale), sinon reglage du paquet (encode pour l'URL). Une variable
 * inconnue reste telle quelle.
 */
/**
 * Variable de temps : {date}, {date+N} (AAAA-MM-JJ, heure locale), {hour} (0 a 23),
 * {hh}, {hh+N} (00 a 23, sur deux chiffres ; +N : heure suivante, modulo 24).
 */
static bool time_var(const char *name, char *val, size_t len)
{
    time_t t = time(NULL);
    struct tm tm;
    if (!strcmp(name, "hour")) {
        localtime_r(&t, &tm);
        snprintf(val, len, "%d", tm.tm_hour);
        return true;
    }
    if (name[0] == 'h' && name[1] == 'h') {
        int add = 0;
        if (name[2] == '+' && name[3] >= '1' && name[3] <= '9' && !name[4]) add = name[3] - '0';
        else if (name[2]) return false;
        localtime_r(&t, &tm);
        snprintf(val, len, "%02d", (tm.tm_hour + add) % 24);
        return true;
    }
    if (strncmp(name, "date", 4)) return false;
    int days = 0;
    if (name[4] == '+' && name[5] >= '1' && name[5] <= '9' && !name[6]) days = name[5] - '0';
    else if (name[4]) return false;
    t += (time_t)days * 86400;
    localtime_r(&t, &tm);
    strftime(val, len, "%Y-%m-%d", &tm);
    return true;
}

static void expand_vars_enc(const model_t *m, const char *in, char *out, size_t len, bool enc);
static void expand_vars(const model_t *m, const char *in, char *out, size_t len)
{
    expand_vars_enc(m, in, out, len, true);
}

/** enc : reglages encodes pour une URL ; sinon tels quels (en-tete, chemin JSON). */
static void expand_vars_enc(const model_t *m, const char *in, char *out, size_t len, bool enc)
{
    size_t o = 0;
    while (*in && o + 1 < len) {
        const char *close = *in == '{' ? strchr(in, '}') : NULL;
        if (close && close - in < 32) {
            char name[32], val[200] = "";   // cle en base 64 (identifiant:secret) : ~100 car.
            memcpy(name, in + 1, close - in - 1);
            name[close - in - 1] = '\0';
            bool ok = time_var(name, val, sizeof(val));
            if (!ok && m && m->pkg[0] && s_var_cb) {
                char raw[200];
                if (s_var_cb(m->pkg, name, raw, sizeof(raw))) {
                    if (enc) url_encode(raw, val, sizeof(val)); else strlcpy(val, raw, sizeof(val));
                    ok = true;
                }
            }
            if (ok) {
                o += strlcpy(out + o, val, len - o);
                if (o >= len) o = len - 1;
                in = close + 1;
                continue;
            }
        }
        out[o++] = *in++;
    }
    out[o] = '\0';
}

/** GET d'une URL complete (service Internet), certificats du bundle en HTTPS. */
static esp_err_t https_get(const char *url, char *buf, size_t cap, int *status, const char *bearer = NULL)
{
    body_t b = { buf, cap, 0, false };
    if (buf && cap) buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = HTTPS_TIMEOUT;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = http_evt;
    cfg.user_data = &b;
    cfg.buffer_size = 1024;
    cfg.buffer_size_tx = 1024;              // ligne de requete longue (parametres)
    cfg.keep_alive_enable = false;
    cfg.user_agent = "LiXee-Box";
    if (!strncmp(url, "https://", 8)) cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;
    if (bearer && bearer[0]) {
        char h[400];
        snprintf(h, sizeof(h), "Bearer %s", bearer);
        esp_http_client_set_header(c, "Authorization", h);
    }
    esp_err_t err = esp_http_client_perform(c);
    int st = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (status) *status = (err == ESP_OK || (st >= 100 && st != 200)) ? st : 0;
    if (err != ESP_OK) return err;
    if (st != 200) return ESP_FAIL;
    if (b.overflow) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

static char *resp_buf(void)
{
    char *b = (char *)heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
    return b ? b : (char *)malloc(RESP_MAX);
}

/** Message d'erreur lisible d'un GET. */
static void http_error_text(esp_err_t err, int status, char *out, size_t len)
{
    if (status == 401) strlcpy(out, "identifiants refus\u00e9s (401)", len);
    else if (status == 403) strlcpy(out, "acc\u00e8s refus\u00e9 (403) : abonnement \u00e0 l'API ?", len);
    else if (status == 429) strlcpy(out, "trop de requ\u00eates (429) : quota du service", len);
    else if (status) snprintf(out, len, "r\u00e9ponse HTTP %d", status);
    else if (err == ESP_ERR_INVALID_SIZE) strlcpy(out, "r\u00e9ponse trop longue", len);
    else strlcpy(out, "appareil injoignable", len);
}

// ----------------------------------------------------------------------------
// Fiche device_data
// ----------------------------------------------------------------------------

/** MAC (12 chiffres hexa, separateurs ignores) -> EUI-64 AA:BB:CC:FF:FE:DD:EE:FF. */
static uint64_t mac_to_eui64(const char *mac)
{
    uint8_t b[6];
    int n = 0;
    for (const char *p = mac; *p && n < 12; p++) {
        if (!isxdigit((unsigned char)*p)) continue;
        int v = isdigit((unsigned char)*p) ? *p - '0' : (toupper((unsigned char)*p) - 'A' + 10);
        if (n % 2 == 0) b[n / 2] = (uint8_t)(v << 4);
        else b[n / 2] |= (uint8_t)v;
        n++;
    }
    if (n != 12) return 0;
    return ((uint64_t)b[0] << 56) | ((uint64_t)b[1] << 48) | ((uint64_t)b[2] << 40) |
           (0xFFULL << 32) | (0xFEULL << 24) | ((uint64_t)b[3] << 16) | ((uint64_t)b[4] << 8) | b[5];
}

/**
 * Cle d'un appareil dont l'API ne donne pas de MAC (chargeur go-e...) :
 * SHA-256 de "<fabricant>:<numero de serie>", 8 octets, premier octet marque
 * "administre localement" (bit 1) et individuel (bit 0 a 0), comme une MAC
 * locale : jamais une adresse IEEE attribuee a un fabricant. Stable tant que
 * le numero de serie ne change pas, meme si l'IP change.
 */
static uint64_t hash_key(const char *src)
{
    uint8_t h[32];
    mbedtls_sha256((const unsigned char *)src, strlen(src), h, 0);
    h[0] = (uint8_t)((h[0] & 0xFC) | 0x02);
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | h[i];
    return v;
}

static uint64_t serial_to_eui64(const model_t *m, const char *serial)
{
    if (!serial || !serial[0]) return 0;
    char src[96];
    snprintf(src, sizeof(src), "%s:%s", m->vendor[0] ? m->vendor : m->key, serial);
    return hash_key(src);
}

/** Cle de l'appareil : MAC si le modele en donne une, sinon numero de serie. */
static uint64_t device_key(const model_t *m, const char *mac, const char *serial)
{
    uint64_t k = mac_to_eui64(mac);
    return k ? k : serial_to_eui64(m, serial);
}

static void set_basic_string(uint64_t ieee, uint16_t attr, const char *s)
{
    char hex[2 * 32 + 1];
    size_t n = 0;
    for (; *s && n + 2 < sizeof(hex); s++) n += snprintf(hex + n, sizeof(hex) - n, "%02X", (unsigned char)*s);
    hex[n] = '\0';
    device_data_set_value_typed(ieee, 0x0000, attr, hex, 0x42);
}

/** Cree/complete la fiche et charge le template du modele. */
static void ensure_device_data(const ipdev_entry_t *d, const char *alias)
{
    device_data_t *dd = device_data_get_or_create(d->ieee);
    if (!dd) { ESP_LOGE(TAG, "Fiche impossible pour %016llX", (unsigned long long)d->ieee); return; }
    const model_t *m = find_model(d->model);
    set_basic_string(d->ieee, 0x0004, m && m->vendor[0] ? m->vendor : "IP");
    set_basic_string(d->ieee, 0x0005, m ? m->label : d->model);
    if (alias && alias[0]) strlcpy(dd->info.alias, alias, sizeof(dd->info.alias));
    const char *tf = m && m->tfile[0] ? m->tfile : IPDEV_TEMPLATE_FILE;
    if (device_data_load_template(d->ieee, tf, d->model) != ESP_OK)
        ESP_LOGW(TAG, "Template %s / %s non charge", tf, d->model);
    dd->dirty = true;
}

// ----------------------------------------------------------------------------
// Liste (db/ip_devices.json)
// ----------------------------------------------------------------------------

static ipdev_entry_t *find_dev(uint64_t ieee)
{
    for (int i = 0; i < IPDEV_MAX; i++) if (s_dev[i].used && s_dev[i].ieee == ieee) return &s_dev[i];
    return NULL;
}

static void save_list(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "enabled", s_enabled);
    cJSON *arr = cJSON_AddArrayToObject(root, "devices");
    lock();
    for (int i = 0; i < IPDEV_MAX; i++) {
        const ipdev_entry_t *d = &s_dev[i];
        if (!d->used) continue;
        char id[20];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)d->ieee);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", id);
        cJSON_AddStringToObject(o, "ip", d->ip);
        cJSON_AddNumberToObject(o, "port", d->port);
        cJSON_AddStringToObject(o, "model", d->model);
        cJSON_AddStringToObject(o, "user", d->user);
        cJSON_AddStringToObject(o, "pass", d->pass);      // masque par l'API fichiers ("pass*")
        cJSON_AddNumberToObject(o, "interval", d->interval);
        cJSON_AddStringToObject(o, "key", d->key);        // masque aussi ("key")
        if (d->ref[0]) cJSON_AddStringToObject(o, "ref", d->ref);
        cJSON_AddNumberToObject(o, "ep", d->matter_ep);
        cJSON_AddItemToArray(arr, o);
    }
    unlock();
    char *js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!js) return;
    FILE *f = fopen(LIST_FILE ".tmp", "w");
    if (f) {
        bool ok = fputs(js, f) >= 0;
        ok = (fclose(f) == 0) && ok;
        if (ok) { remove(LIST_FILE); rename(LIST_FILE ".tmp", LIST_FILE); }
    }
    free(js);
}

static void load_list(void)
{
    char *txt = read_file(LIST_FILE, 32 * 1024);
    if (!txt) return;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) { ESP_LOGE(TAG, "%s illisible", LIST_FILE); return; }
    s_enabled = cJSON_IsTrue(cJSON_GetObjectItem(root, "enabled"));
    int k = 0;
    const cJSON *o;
    cJSON_ArrayForEach(o, cJSON_GetObjectItem(root, "devices")) {
        if (k >= IPDEV_MAX) break;
        char id[20] = "";
        jstr(o, "id", id, sizeof(id));
        uint64_t ieee = strtoull(id, NULL, 16);
        if (!ieee) continue;
        ipdev_entry_t *d = &s_dev[k++];
        memset(d, 0, sizeof(*d));
        d->used = true;
        d->ieee = ieee;
        jstr(o, "ip", d->ip, sizeof(d->ip));
        d->port = (uint16_t)jnum(o, "port", 80);
        jstr(o, "model", d->model, sizeof(d->model));
        jstr(o, "user", d->user, sizeof(d->user));
        jstr(o, "pass", d->pass, sizeof(d->pass));
        d->interval = (uint16_t)jnum(o, "interval", 15);
        jstr(o, "key", d->key, sizeof(d->key));
        jstr(o, "ref", d->ref, sizeof(d->ref));
        d->matter_ep = (uint16_t)jnum(o, "ep", 0);
        d->next_us = now_us() + (int64_t)(2 + k) * 1000000;   // premiers releves echelonnes
    }
    cJSON_Delete(root);
}

// ----------------------------------------------------------------------------
// Releve et commandes (tache "ipdev")
// ----------------------------------------------------------------------------

static void emit(uint64_t ieee, const mstatus_t *s, int32_t v)
{
    if (!s_cb) return;
    ipdev_report_t r = {};
    r.ieee = ieee;
    r.cluster = s->cluster;
    r.attr = s->attr;
    if (s->is_bool) {
        r.type = 0x10;
        r.len = 1;
        r.data[0] = v ? 1 : 0;
    } else {
        r.type = 0x2B;
        r.len = 4;
        r.data[0] = (uint8_t)((uint32_t)v >> 24);
        r.data[1] = (uint8_t)((uint32_t)v >> 16);
        r.data[2] = (uint8_t)((uint32_t)v >> 8);
        r.data[3] = (uint8_t)v;
    }
    s_cb(&r);
}

/** Copie des parametres d'un appareil (la requete HTTP se fait sans verrou). */
typedef struct { uint64_t ieee; char ip[40]; uint16_t port; char model[32]; char user[32]; char pass[64]; char ref[40];
                 uint16_t interval; int64_t last_req_us; } dev_ref_t;

// ----------------------------------------------------------------------------
// Services a quota (EcoWatt : 1 requete / 15 min, sinon HTTP 429). Un service
// Internet a quota (API a cle OAuth, ou "quota": true dans son bloc http)
// releve toutes les QUOTA_MIN_S ou plus n'est jamais interroge plus
// souvent que son intervalle : ni au demarrage (heure de la derniere requete
// gardee en RTC, conservee par un redemarrage logiciel : mise a jour,
// restauration...), ni par « Relever maintenant » ou un changement de reglage.
// ----------------------------------------------------------------------------
#define QUOTA_MIN_S   600
#define QUOTA_SLOTS   8
#define QUOTA_MAGIC   0x51554F54u
typedef struct { uint64_t ieee; int64_t epoch; } quota_slot_t;
static RTC_NOINIT_ATTR uint32_t     s_quota_magic;
static RTC_NOINIT_ATTR quota_slot_t s_quota[QUOTA_SLOTS];

static bool time_valid(time_t t) { return t > 1700000000; }

static void quota_mark(uint64_t ieee)
{
    time_t now = time(NULL);
    if (!time_valid(now)) return;
    if (s_quota_magic != QUOTA_MAGIC) {
        memset(s_quota, 0, sizeof(s_quota));
        s_quota_magic = QUOTA_MAGIC;
    }
    int slot = -1;
    for (int i = 0; i < QUOTA_SLOTS && slot < 0; i++) if (s_quota[i].ieee == ieee) slot = i;
    for (int i = 0; i < QUOTA_SLOTS && slot < 0; i++) if (!s_quota[i].ieee) slot = i;
    if (slot < 0) {                                    // plein : la plus ancienne
        slot = 0;
        for (int i = 1; i < QUOTA_SLOTS; i++) if (s_quota[i].epoch < s_quota[slot].epoch) slot = i;
    }
    s_quota[slot].ieee = ieee;
    s_quota[slot].epoch = now;
}

/** Secondes a attendre avant la prochaine requete permise (0 : tout de suite). */
static int quota_wait_s(uint64_t ieee, int interval, int64_t last_req_us)
{
    int64_t wait = 0;
    if (last_req_us) {
        int64_t el = (now_us() - last_req_us) / 1000000;
        if (el < interval) wait = interval - el;
    }
    time_t now = time(NULL);
    if (s_quota_magic == QUOTA_MAGIC && time_valid(now)) {
        for (int i = 0; i < QUOTA_SLOTS; i++) {
            if (s_quota[i].ieee != ieee || !time_valid((time_t)s_quota[i].epoch)) continue;
            int64_t el = (int64_t)now - s_quota[i].epoch;
            if (el >= 0 && el < interval && interval - el > wait) wait = interval - el;
        }
    }
    return (int)wait;
}

static bool take_ref(uint64_t ieee, dev_ref_t *r)
{
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    if (d) {
        r->ieee = d->ieee;
        strlcpy(r->ip, d->ip, sizeof(r->ip));
        r->port = d->port;
        strlcpy(r->model, d->model, sizeof(r->model));
        strlcpy(r->user, d->user, sizeof(r->user));
        strlcpy(r->pass, d->pass, sizeof(r->pass));
        strlcpy(r->ref, d->ref, sizeof(r->ref));
        r->interval = d->interval;
        r->last_req_us = d->last_req_us;
    }
    unlock();
    return d != NULL;
}

/**
 * Jeton OAuth2 "client credentials" d'un modele de service (http.auth) :
 * POST base + tok_path, "Authorization: Basic <tok_basic>" (cle du paquet,
 * identifiant:secret en base 64), corps grant_type=client_credentials.
 * Garde jusqu'a 1 min avant son expiration (expires_in, 2 h a defaut).
 */
static esp_err_t oauth_token(model_t *m, int *status)
{
    if (m->token[0] && now_us() < m->token_exp_us) return ESP_OK;
    m->token[0] = '\0';
    char url[160], basic[160], hdr[176];
    snprintf(url, sizeof(url), "%s%s", m->base, m->tok_path);
    expand_vars_enc(m, m->tok_basic, basic, sizeof(basic), false);
    if (!basic[0] || basic[0] == '{') { if (status) *status = 401; return ESP_ERR_INVALID_STATE; }
    snprintf(hdr, sizeof(hdr), "Basic %s", basic);
    char *buf = resp_buf();
    if (!buf) return ESP_ERR_NO_MEM;
    body_t b = { buf, RESP_MAX, 0, false };
    buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = HTTPS_TIMEOUT;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = http_evt;
    cfg.user_data = &b;
    cfg.keep_alive_enable = false;
    cfg.user_agent = "LiXee-Box";
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    // Corps standard grant_type=client_credentials ; refuse (400) : corps vide,
    // comme les exemples de RTE
    static const char *const BODIES[2] = { "grant_type=client_credentials", "" };
    esp_err_t err = ESP_FAIL;
    int st = 0;
    for (int k = 0; k < 2; k++) {
        b.len = 0;
        b.overflow = false;
        buf[0] = '\0';
        esp_http_client_handle_t c = esp_http_client_init(&cfg);
        if (!c) { free(buf); return ESP_ERR_NO_MEM; }
        esp_http_client_set_header(c, "Authorization", hdr);
        esp_http_client_set_header(c, "Content-Type", "application/x-www-form-urlencoded");
        esp_http_client_set_post_field(c, BODIES[k], (int)strlen(BODIES[k]));
        err = esp_http_client_perform(c);
        st = esp_http_client_get_status_code(c);
        esp_http_client_cleanup(c);
        if (!(err == ESP_OK && st == 400)) break;
    }
    memset(basic, 0, sizeof(basic));
    memset(hdr, 0, sizeof(hdr));
    if (status) *status = st;
    if (err == ESP_OK && st == 200) {
        cJSON *j = cJSON_Parse(buf);
        const cJSON *tk = cJSON_GetObjectItem(j, "access_token");
        const cJSON *ex = cJSON_GetObjectItem(j, "expires_in");
        if (cJSON_IsString(tk) && strlen(tk->valuestring) < sizeof(m->token)) {
            strlcpy(m->token, tk->valuestring, sizeof(m->token));
            int64_t s = cJSON_IsNumber(ex) && ex->valuedouble > 120 ? (int64_t)ex->valuedouble : 7200;
            m->token_exp_us = now_us() + (s - 60) * 1000000LL;
        }
        cJSON_Delete(j);
    }
    free(buf);
    if (m->token[0]) {
        ESP_LOGI(TAG, "%s : jeton OAuth2 obtenu", m->key);
        return ESP_OK;
    }
    ESP_LOGW(TAG, "%s : jeton OAuth2 refuse (HTTP %d, %s)", m->key, st, esp_err_to_name(err));
    if (status && st == 400) *status = 401;      // cle invalide : meme message que 401
    return err != ESP_OK ? err : ESP_FAIL;
}

/** GET d'un chemin de l'appareil : reseau local, ou service Internet (base du modele). */
/**
 * Echange UDP JSON (modele "udp") : la requete est le "chemin". Sans tampon
 * (commande), la reponse est lue dans un petit tampon PSRAM et un refus de
 * l'appareil ("error" sans "result") fait echouer la commande ; un releve
 * garde la reponse telle quelle (une methode non prise en charge par ce
 * modele de batterie ne rend pas l'appareil injoignable).
 */
static esp_err_t udp_get(const model_t *m, const dev_ref_t *r, const char *req, char *buf, size_t cap, int *status)
{
    uint16_t port = r->port && r->port != 80 ? r->port : m->udp;
    char *own = NULL;
    if (!buf) {
        cap = 512;
        own = buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
        if (!buf) return ESP_ERR_NO_MEM;
    }
    esp_err_t e = udpj_request(r->ip, port, m->udp_src, req, buf, cap, UDP_TIMEOUT_MS, UDP_TRIES);
    if (status) *status = e == ESP_OK ? 200 : 0;
    if (e == ESP_OK && own && strstr(buf, "\"error\"") && !strstr(buf, "\"result\"")) {
        ESP_LOGW(TAG, "%s : commande refusee par l'appareil : %.120s", m->key, buf);
        if (status) *status = 400;
        e = ESP_FAIL;
    }
    free(own);
    return e;
}

static esp_err_t dev_get(const model_t *m, const dev_ref_t *r, const char *path, char *buf, size_t cap, int *status)
{
    if (m->udp) return udp_get(m, r, path, buf, cap, status);
    if (!m->base[0]) return http_get(r->ip, r->port, path, m->auth, r->user, r->pass, buf, cap, status);
    // Le chemin s'ajoute a la base : il doit commencer par / ou ?, sinon
    // "@autre-hote/" ou ".autre-hote/" enverrait la requete ailleurs
    char host[64];
    if (!ip_devices_base_host(m->base, host, sizeof(host)) || !path || (path[0] != '/' && path[0] != '?')) {
        ESP_LOGW(TAG, "%s : URL de service refus\u00e9e", m->key);
        if (status) *status = 0;
        return ESP_ERR_INVALID_ARG;
    }
    char *url = (char *)heap_caps_malloc(512, MALLOC_CAP_SPIRAM);   // PSRAM : RAM interne rare
    if (!url) url = (char *)malloc(512);
    if (!url) return ESP_ERR_NO_MEM;
    size_t n = strlcpy(url, m->base, 512);
    expand_vars(m, path, url + n, 512 - n);
    esp_err_t e;
    if (m->tok_path[0]) {
        model_t *mm = (model_t *)m;            // jeton garde dans le modele (tache ipdev seule)
        e = oauth_token(mm, status);
        if (e == ESP_OK) {
            e = https_get(url, buf, cap, status, mm->token);
            if (e != ESP_OK && status && *status == 401) {
                mm->token[0] = '\0';                // jeton refuse : un nouveau, une fois
                e = oauth_token(mm, status);
                if (e == ESP_OK) e = https_get(url, buf, cap, status, mm->token);
            }
        }
    } else {
        e = https_get(url, buf, cap, status);
    }
    if (e != ESP_OK) ESP_LOGW(TAG, "%s : %s (HTTP %d)", m->key, esp_err_to_name(e), status ? *status : 0);
    free(url);
    return e;
}

static void poll_device(uint64_t ieee)
{
    dev_ref_t r;
    if (!take_ref(ieee, &r)) return;
    const model_t *m = find_model(r.model);
    if (m && m->base[0] && m->quota && r.interval >= QUOTA_MIN_S) {
        int wait = quota_wait_s(ieee, r.interval, r.last_req_us);
        lock();
        ipdev_entry_t *d = find_dev(ieee);
        if (d && wait > 0) {
            // Trop tot pour le quota du service : releve reporte, sans erreur
            d->next_us = now_us() + (int64_t)wait * 1000000;
            if (!d->last_ok_us && !d->last_error[0])
                snprintf(d->last_error, sizeof(d->last_error), "premier relev\u00e9 dans %d min (quota)", (wait + 59) / 60);
        } else if (d) {
            d->last_req_us = now_us();
        }
        unlock();
        if (wait > 0) {
            ESP_LOGI(TAG, "%016llX : quota du service, releve dans %d s", (unsigned long long)ieee, wait);
            return;
        }
        quota_mark(ieee);                    // la requete compte, meme en echec
    }
    char err_txt[48] = "";
    bool ok = m && m->npoll > 0;
    if (!m) strlcpy(err_txt, "mod\u00e8le inconnu", sizeof(err_txt));
    // Valeurs relevees, comparees et emises apres coup (sans verrou pendant HTTP)
    int32_t vals[ST_MAX];
    bool got[ST_MAX] = {};
    char *buf = ok ? resp_buf() : NULL;
    if (ok && !buf) { ok = false; strlcpy(err_txt, "m\u00e9moire", sizeof(err_txt)); }
    for (int p = 0; ok && p < m->npoll; p++) {
        int status = 0;
        esp_err_t e;
        if (m->fbx) {
            // Pilote Freebox : "freebox" ou "host" (ref = hote suivi), JSON synthetique
            e = fbx_fetch(r.ip, m->poll[p], r.ref, buf, RESP_MAX, err_txt, sizeof(err_txt));
            if (e != ESP_OK) { ok = false; break; }
        } else if (m->ocpp) {
            // Pilote OCPP : etat de la borne (ref = identifiant OCPP), JSON synthetique
            e = s_ocpp_fetch ? s_ocpp_fetch(r.ref, m->poll[p], buf, RESP_MAX, err_txt, sizeof(err_txt))
                             : ESP_ERR_NOT_SUPPORTED;
            if (e != ESP_OK) {
                ok = false;
                if (!err_txt[0]) strlcpy(err_txt, "module OCPP arr\u00eat\u00e9", sizeof(err_txt));
                break;
            }
        } else {
            e = dev_get(m, &r, m->poll[p], buf, RESP_MAX, &status);
            if (e != ESP_OK) { ok = false; http_error_text(e, status, err_txt, sizeof(err_txt)); break; }
        }
        cJSON *root = cJSON_Parse(buf);
        if (!root) { ok = false; strlcpy(err_txt, "r\u00e9ponse non JSON", sizeof(err_txt)); break; }
        for (int s = 0; s < m->nst; s++) {
            if (got[s] || (m->st[s].src >= 0 && m->st[s].src != p)) continue;
            char pth[PATH_LEN + 24];
            expand_vars_enc(m, m->st[s].path, pth, sizeof(pth), false);   // {date+1}, {hour}...
            const cJSON *v = jpath(root, pth);
            if (m->st[s].path_sub[0]) {
                // Difference de deux nombres (ex. puissance nette = charge - sortie) :
                // sans l'un des deux, la mesure garde sa derniere valeur
                expand_vars_enc(m, m->st[s].path_sub, pth, sizeof(pth), false);
                const cJSON *w = jpath(root, pth);
                if (!cJSON_IsNumber(v) || !cJSON_IsNumber(w)) continue;
                cJSON *n = cJSON_CreateNumber(v->valuedouble - w->valuedouble);
                if (n && status_value(&m->st[s], n, &vals[s])) got[s] = true;
                cJSON_Delete(n);
                continue;
            }
            if (v && status_value(&m->st[s], v, &vals[s])) got[s] = true;
        }
        cJSON_Delete(root);
    }
    // Chemin absent d'une reponse lue : valeur "default" du modele (ex. puissance
    // prevue la nuit, heure absente de la prevision)
    for (int s = 0; ok && s < m->nst; s++) {
        if (got[s] || !m->st[s].has_def) continue;
        cJSON *n = cJSON_CreateNumber(m->st[s].def);
        if (n && status_value(&m->st[s], n, &vals[s])) got[s] = true;
        cJSON_Delete(n);
    }
    free(buf);

    int64_t t = now_us();
    bool send[ST_MAX] = {};
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    if (d) {
        d->polls++;
        if (ok) {
            d->online = true;
            d->fails = 0;
            d->last_ok_us = t;
            d->last_error[0] = '\0';
            for (int s = 0; m && s < m->nst; s++) {
                if (!got[s]) continue;
                if (!d->has_val[s] || d->last_val[s] != vals[s] || t - d->sent_us[s] > (int64_t)RESEND_S * 1000000) {
                    d->has_val[s] = true;
                    d->last_val[s] = vals[s];
                    d->sent_us[s] = t;
                    send[s] = true;
                }
            }
            d->next_us = t + (int64_t)d->interval * 1000000;
        } else {
            d->errors++;
            if (d->fails < 255) d->fails++;
            if (d->fails >= 3) d->online = false;
            strlcpy(d->last_error, err_txt, sizeof(d->last_error));
            // Attente doublee apres 3 echecs, 5 min au plus
            int64_t wait = d->interval;
            for (int k = 3; k <= d->fails && wait < BACKOFF_MAX_S; k++) wait *= 2;
            // Plafond de 5 min, mais jamais sous l'intervalle du modele : un
            // service a quota (EcoWatt : 1 requete / 15 min) n'est pas relance plus tot
            if (wait > BACKOFF_MAX_S) wait = BACKOFF_MAX_S > d->interval ? BACKOFF_MAX_S : d->interval;
            d->next_us = t + wait * 1000000;
        }
    }
    unlock();
    if (!ok) ESP_LOGD(TAG, "%016llX : %s", (unsigned long long)ieee, err_txt);
    for (int s = 0; m && s < m->nst; s++) if (send[s]) emit(ieee, &m->st[s], vals[s]);
}

static void run_action(const job_t *j)
{
    dev_ref_t r;
    if (!take_ref(j->ieee, &r)) return;
    const model_t *m = find_model(r.model);
    const maction_t *a = NULL;
    for (int i = 0; m && i < m->nact; i++) {
        const maction_t *x = &m->act[i];
        // Action a valeur ("{value}" dans l'URL) : toute valeur de cette commande
        bool any = strstr(x->url, "{value}") != NULL;
        if (x->command != j->command || (!any && x->value != j->value)) continue;
        if (j->endpoint && x->endpoint && x->endpoint != j->endpoint) continue;
        a = x;
        break;
    }
    if (!a) {
        ESP_LOGW(TAG, "%016llX : pas d'action pour la commande %d valeur %ld", (unsigned long long)j->ieee,
                 j->command, (long)j->value);
        return;
    }
    // "{value}" remplace par la valeur demandee (courant de charge, consigne...),
    // bornee par "min" / "max" du modele (WiZ : luminosite 10 a 100 %)
    char url[ACT_LEN + 16];
    const char *ph = strstr(a->url, "{value}");
    if (ph) {
        long v = j->value;
        if (a->has_range) v = v < a->vmin ? a->vmin : v > a->vmax ? a->vmax : v;
        snprintf(url, sizeof(url), "%.*s%ld%s", (int)(ph - a->url), a->url, v, ph + 7);
    } else {
        strlcpy(url, a->url, sizeof(url));
    }
    int status = 0;
    esp_err_t e;
    if (!strncmp(url, "fbx:", 4)) {
        char ferr[112] = "";
        e = fbx_action(r.ip, url + 4, ferr, sizeof(ferr));
        status = e == ESP_OK ? 200 : 400;
    } else if (!strncmp(url, "ocpp:", 5)) {
        char oerr[96] = "";
        e = s_ocpp_action ? s_ocpp_action(r.ref, url + 5, oerr, sizeof(oerr)) : ESP_ERR_NOT_SUPPORTED;
        status = e == ESP_OK ? 200 : 400;
        if (e != ESP_OK) ESP_LOGW(TAG, "%016llX : %s : %s", (unsigned long long)j->ieee, url, oerr);
    } else {
        e = dev_get(m, &r, url, NULL, 0, &status);
    }
    if (a->no_poll) {
        // Envoi periodique (puissance reseau vers la go-e toutes les 5 s) : journal discret, pas de releve
        ESP_LOGD(TAG, "%016llX : %s -> %s", (unsigned long long)j->ieee, url, e == ESP_OK ? "ok" : "echec");
        return;
    }
    ESP_LOGI(TAG, "%016llX : %s -> %s", (unsigned long long)j->ieee, url,
             e == ESP_OK ? "ok" : (status ? "refus" : "injoignable"));
    // Etat relu aussitot
    poll_device(j->ieee);
}

/** Ecriture d'une mesure (job : command = index de la mesure, value = valeur brute). */
static void run_write(const job_t *j)
{
    dev_ref_t r;
    if (!take_ref(j->ieee, &r)) return;
    const model_t *m = find_model(r.model);
    if (!m || j->command < 0 || j->command >= m->nst || !m->st[j->command].set[0]) return;
    const mstatus_t *s = &m->st[j->command];
    // Valeur de l'appareil : brute / scale - offset (entier si possible)
    double v = (s->scale != 0 ? (double)j->value / s->scale : (double)j->value) - s->offset;
    char num[24];
    if (fabs(v - lround(v)) < 1e-9) snprintf(num, sizeof(num), "%ld", lround(v));
    else snprintf(num, sizeof(num), "%g", v);
    char url[URL_LEN + 24];
    const char *ph = strstr(s->set, "{value}");
    if (j->value == 0 && s->set0[0]) strlcpy(url, s->set0, sizeof(url));   // valeur 0 : commande a part
    else if (ph) snprintf(url, sizeof(url), "%.*s%s%s", (int)(ph - s->set), s->set, num, ph + 7);
    else strlcpy(url, s->set, sizeof(url));
    int status = 0;
    esp_err_t e = dev_get(m, &r, url, NULL, 0, &status);
    ESP_LOGI(TAG, "%016llX : %s -> %s", (unsigned long long)j->ieee, url,
             e == ESP_OK ? "ok" : (status ? "refus" : "injoignable"));
    poll_device(j->ieee);
}

static void ipdev_task(void *arg)
{
    for (;;) {
        fbx_tick();
        // Prochain releve du
        int64_t t = now_us(), next = t + 1000000;
        uint64_t due = 0;
        lock();
        if (s_enabled) {
            for (int i = 0; i < IPDEV_MAX; i++) {
                if (!s_dev[i].used) continue;
                if (s_dev[i].next_us <= t && !due) due = s_dev[i].ieee;
                if (s_dev[i].next_us < next) next = s_dev[i].next_us;
            }
        }
        unlock();
        job_t j;
        TickType_t wait = due ? 0 : pdMS_TO_TICKS((next - t) / 1000 > 0 ? (next - t) / 1000 : 10);
        if (wait > pdMS_TO_TICKS(1000)) wait = pdMS_TO_TICKS(1000);
        if (xQueueReceive(s_q, &j, wait) == pdTRUE) {
            if (j.kind == JOB_RELOAD) { reload_models_now(); if (s_reload_done) xSemaphoreGive(s_reload_done); continue; }
            if (j.kind == JOB_FBX) { fbx_run_op(j.command); continue; }
            if (!s_enabled) continue;
            if (j.kind == JOB_ACTION) run_action(&j);
            else if (j.kind == JOB_WRITE) run_write(&j);
            else poll_device(j.ieee);
            continue;
        }
        if (due) poll_device(due);
    }
}

/**
 * Modeles relus et fiches des appareils rechargees : par la tache ipdev
 * (seule a utiliser les modeles pendant un releve), ou directement si elle
 * ne tourne pas.
 */
static void reload_models_now(void)
{
    load_models();
    ipdev_entry_t copy[1];
    for (int i = 0; i < IPDEV_MAX; i++) {
        lock();
        bool used = s_dev[i].used;
        // Valeurs retenues par position de mesure : un modele modifie peut
        // changer l'attribut d'une position. Oubliees, elles sont toutes
        // rangees au releve suivant, meme inchangees (sinon jusqu'a 5 min
        // sans valeur sous le nouvel attribut, #139).
        if (used) {
            memset(s_dev[i].has_val, 0, sizeof(s_dev[i].has_val));
            copy[0] = s_dev[i];
        }
        unlock();
        if (used) ensure_device_data(&copy[0], NULL);
    }
}

static void start_task(void)
{
    if (s_task) return;
    if (!s_q) s_q = xQueueCreate(16, sizeof(job_t));
    // Pile interne : la tache ecrit la flash (fiche, liste), fait du reseau et
    // cree l'endpoint Matter d'un appareil ajoute (7 Ko, comme la tache LoRa)
    // 8,5 Ko : TLS vers les services des paquets (chaine RSA possible) ;
    // 5,7 Ko utilises sur la Pro (Shelly, Tasmota, go-e, Open-Meteo)
    if (xTaskCreate(ipdev_task, "ipdev", 8704, NULL, 3, &s_task) != pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "Tache ipdev impossible");
    }
}

// ----------------------------------------------------------------------------
// API
// ----------------------------------------------------------------------------

esp_err_t ip_devices_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutex();
    udpj_init();
    if (!s_dev) {
        s_dev = (ipdev_entry_t *)heap_caps_calloc(IPDEV_MAX, sizeof(ipdev_entry_t), MALLOC_CAP_SPIRAM);
        if (!s_dev) s_dev = (ipdev_entry_t *)calloc(IPDEV_MAX, sizeof(ipdev_entry_t));
        if (!s_dev) return ESP_ERR_NO_MEM;
    }
    fbx_init();
    load_models();
    load_list();
    for (int i = 0; i < IPDEV_MAX; i++) if (s_dev[i].used) ensure_device_data(&s_dev[i], NULL);
    if (!s_q) s_q = xQueueCreate(16, sizeof(job_t));
    if (s_enabled) start_task();
    ESP_LOGI(TAG, "%d appareil(s) IP, module %s", ip_devices_count(), s_enabled ? "actif" : "inactif");
    return ESP_OK;
}

void ip_devices_register_report_cb(ipdev_report_cb_t cb) { s_cb = cb; }

bool ip_devices_enabled(void) { return s_enabled; }

esp_err_t ip_devices_set_enabled(bool on)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    s_enabled = on;
    save_list();
    if (on) start_task();
    return ESP_OK;
}

bool ip_devices_is_ip(uint64_t ieee)
{
    if (!s_dev || !ieee) return false;
    lock();
    bool r = find_dev(ieee) != NULL;
    unlock();
    return r;
}

int ip_devices_count(void)
{
    if (!s_dev) return 0;
    int n = 0;
    lock();
    for (int i = 0; i < IPDEV_MAX; i++) if (s_dev[i].used) n++;
    unlock();
    return n;
}

static void fill_info(const ipdev_entry_t *d, ipdev_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->ieee = d->ieee;
    strlcpy(out->ip, d->ip, sizeof(out->ip));
    out->port = d->port;
    strlcpy(out->model, d->model, sizeof(out->model));
    strlcpy(out->user, d->user, sizeof(out->user));
    out->has_pass = d->pass[0] != '\0';
    out->interval_s = d->interval;
    out->online = d->online;
    out->age_s = d->last_ok_us ? (int32_t)((now_us() - d->last_ok_us) / 1000000) : -1;
    out->polls = d->polls;
    out->errors = d->errors;
    strlcpy(out->last_error, d->last_error, sizeof(out->last_error));
    out->matter_ep = d->matter_ep;
}

bool ip_devices_get(int index, ipdev_info_t *out)
{
    if (!s_dev) return false;
    lock();
    int n = 0;
    for (int i = 0; i < IPDEV_MAX; i++) {
        if (!s_dev[i].used) continue;
        if (n++ == index) { fill_info(&s_dev[i], out); unlock(); return true; }
    }
    unlock();
    return false;
}

bool ip_devices_find(uint64_t ieee, ipdev_info_t *out)
{
    if (!s_dev) return false;
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    if (d && out) fill_info(d, out);
    unlock();
    return d != NULL;
}

esp_err_t ip_devices_send_action(uint64_t ieee, int command, uint8_t endpoint, int32_t value)
{
    if (!s_enabled || !s_q) return ESP_ERR_INVALID_STATE;
    if (!ip_devices_is_ip(ieee)) return ESP_ERR_NOT_FOUND;
    job_t j = { JOB_ACTION, ieee, command, endpoint, value };
    return xQueueSend(s_q, &j, pdMS_TO_TICKS(100)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

void ip_devices_poll_now(uint64_t ieee)
{
    if (!s_enabled || !s_q) return;
    job_t j = { JOB_POLL, ieee, 0, 0, 0 };
    xQueueSend(s_q, &j, 0);
}

char *ip_devices_list_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "enabled", s_enabled);
    cJSON *arr = cJSON_AddArrayToObject(root, "devices");
    int n = ip_devices_count();
    for (int i = 0; i < n; i++) {
        ipdev_info_t in;
        if (!ip_devices_get(i, &in)) continue;
        char id[20];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)in.ieee);
        const model_t *m = find_model(in.model);
        const device_data_t *dd = device_data_find(in.ieee);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", id);
        cJSON_AddStringToObject(o, "alias", dd ? dd->info.alias : "");
        cJSON_AddStringToObject(o, "ip", in.ip);
        cJSON_AddNumberToObject(o, "port", in.port);
        cJSON_AddStringToObject(o, "model", in.model);
        cJSON_AddStringToObject(o, "label", m ? m->label : in.model);
        cJSON_AddStringToObject(o, "user", in.user);
        cJSON_AddBoolToObject(o, "hasPass", in.has_pass);
        cJSON_AddNumberToObject(o, "interval", in.interval_s);
        cJSON_AddBoolToObject(o, "online", in.online);
        cJSON_AddNumberToObject(o, "age", in.age_s);
        cJSON_AddNumberToObject(o, "polls", in.polls);
        cJSON_AddNumberToObject(o, "errors", in.errors);
        cJSON_AddStringToObject(o, "lastError", in.last_error);
        cJSON_AddBoolToObject(o, "onoff", ip_devices_has_cluster(in.ieee, 0x0006));
        cJSON_AddBoolToObject(o, "temperature", ip_devices_has_cluster(in.ieee, 0x0402));
        cJSON_AddBoolToObject(o, "energy", ip_devices_has_cluster(in.ieee, 0x0702));
        cJSON_AddNumberToObject(o, "matterEndpoint", in.matter_ep);
        if (m && m->pkg[0]) cJSON_AddStringToObject(o, "pkg", m->pkg);
        char icon[20];
        if (m && m->pkg[0] && s_icon_cb && s_icon_cb(m->pkg, icon, sizeof(icon)))
            cJSON_AddStringToObject(o, "icon", icon);         // icone du paquet
        cJSON_AddItemToArray(arr, o);
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

char *ip_devices_models_json(void)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < s_nmodels; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "key", s_models[i].key);
        cJSON_AddStringToObject(o, "label", s_models[i].label);
        if (s_models[i].vendor[0]) cJSON_AddStringToObject(o, "vendor", s_models[i].vendor);
        if (s_models[i].pkg[0]) cJSON_AddStringToObject(o, "pkg", s_models[i].pkg);
        if (s_models[i].user) cJSON_AddBoolToObject(o, "user", true);
        if (s_models[i].base[0]) cJSON_AddBoolToObject(o, "service", true);
        cJSON_AddItemToArray(arr, o);
    }
    char *s = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return s;
}

// ----------------------------------------------------------------------------
// Detection
// ----------------------------------------------------------------------------

#define PROBE_CACHE 8
#define PROBE_HTTP  1               // modeles HTTP (port 80 ouvert)
#define PROBE_UDP   2               // modeles UDP JSON (reponse a une diffusion)
typedef struct { char url[URL_LEN]; auth_t auth; uint16_t udp; cJSON *doc; int status; bool done; } probe_entry_t;

typedef struct {
    const char *ip; uint16_t port; const char *user; const char *pass;
    probe_entry_t e[PROBE_CACHE];
    int n;
    char *buf;
    int modes;                      // PROBE_HTTP | PROBE_UDP
    bool unreachable, auth_needed;  // unreachable : HTTP seulement (port ferme : rien a essayer en HTTP)
    bool udp_answer;                // un appareil a repondu en UDP
} probe_t;

/** Port UDP d'un modele pour cet appareil : celui saisi (hors 80), sinon celui du modele. */
static uint16_t probe_udp_port(const probe_t *p, const model_t *m)
{
    return p->port && p->port != 80 ? p->port : m->udp;
}

static const cJSON *probe_get(probe_t *p, const model_t *m, const char *url)
{
    uint16_t udp = m->udp ? probe_udp_port(p, m) : 0;
    int cached = p->n < PROBE_CACHE ? p->n : PROBE_CACHE;
    for (int i = 0; i < cached; i++)
        if (!strcmp(p->e[i].url, url) && p->e[i].auth == m->auth && p->e[i].udp == udp) return p->e[i].doc;
    if (!udp && p->unreachable) return NULL;
    // Cache plein : l'entree la plus ancienne est remplacee. Il retenait
    // NULL sans meme interroger l'appareil : un modele place loin dans la
    // liste (Freebox) n'etait jamais detecte (#127)
    probe_entry_t *e = &p->e[p->n++ % PROBE_CACHE];
    if (e->doc) { cJSON_Delete(e->doc); e->doc = NULL; }
    strlcpy(e->url, url, sizeof(e->url));
    e->auth = m->auth;
    e->udp = udp;
    esp_err_t err;
    if (udp) {
        // Pas de reponse : ce n'est pas ce modele, les autres restent possibles
        err = udpj_request(p->ip, udp, m->udp_src, url, p->buf, RESP_MAX, UDP_PROBE_MS, UDP_PROBE_TRIES);
        e->status = err == ESP_OK ? 200 : 0;
        e->done = true;
        if (err != ESP_OK) return NULL;
        p->udp_answer = true;
    } else {
        err = http_get(p->ip, p->port, url, m->auth, p->user, p->pass, p->buf, RESP_MAX, &e->status);
        e->done = true;
        if (err != ESP_OK) {
            if (e->status == 401) p->auth_needed = true;
            else if (!e->status) p->unreachable = true;     // plus rien a essayer en HTTP
            return NULL;
        }
    }
    e->doc = cJSON_Parse(p->buf);
    return e->doc;
}

/** Modele detecte (premier du fichier dont toutes les conditions sont vraies). */
static const model_t *probe_model(probe_t *p)
{
    for (int i = 0; i < s_nmodels; i++) {
        const model_t *m = &s_models[i];
        if (!m->ndet || (m->fbx && !fbx_enabled())) continue;     // module Freebox inactif
        if (!(p->modes & (m->udp ? PROBE_UDP : PROBE_HTTP))) continue;
        if (!m->udp && p->unreachable) continue;                  // port HTTP ferme : modeles UDP seulement
        bool all = true;
        for (int k = 0; k < m->ndet && all; k++) {
            const cJSON *doc = probe_get(p, m, m->det[k].url);
            const cJSON *v = doc ? jpath(doc, m->det[k].path) : NULL;
            all = v && (!m->det[k].has_gt || (cJSON_IsNumber(v) && v->valuedouble > m->det[k].gt));
        }
        if (all) return m;
    }
    return NULL;
}

static void probe_text(probe_t *p, const model_t *m, const urlpath_t *up, char *out, size_t len)
{
    out[0] = '\0';
    if (!up->url[0]) return;
    const cJSON *v = jpath(probe_get(p, m, up->url), up->path);
    if (cJSON_IsString(v) && v->valuestring) strlcpy(out, v->valuestring, len);
    else if (cJSON_IsNumber(v)) snprintf(out, len, "%.0f", v->valuedouble);
}

static void probe_free(probe_t *p)
{
    for (int i = 0; i < p->n && i < PROBE_CACHE; i++) if (p->e[i].doc) cJSON_Delete(p->e[i].doc);
    free(p->buf);
}

/**
 * Detection : modele, MAC, nom. false si l'appareil n'est pas reconnu.
 * modes : PROBE_HTTP, PROBE_UDP ou les deux (adresse saisie : HTTP d'abord,
 * les modeles UDP sont a la fin du fichier).
 */
static bool probe(const char *ip, uint16_t port, const char *user, const char *pass, int modes,
                  const model_t **m_out, char *mac, size_t mac_len, char *name, size_t name_len,
                  char *serial, size_t serial_len, char *err, size_t err_len)
{
    serial[0] = '\0';
    probe_t p = {};
    p.ip = ip; p.port = port; p.user = user; p.pass = pass;
    p.modes = modes;
    p.buf = resp_buf();
    if (!p.buf) { strlcpy(err, "m\u00e9moire", err_len); return false; }
    const model_t *m = probe_model(&p);
    if (m) {
        probe_text(&p, m, &m->mac, mac, mac_len);
        probe_text(&p, m, &m->name, name, name_len);
        probe_text(&p, m, &m->serial, serial, serial_len);
    } else if ((p.unreachable || !(modes & PROBE_HTTP)) && !p.udp_answer) {
        strlcpy(err, "Appareil injoignable \u00e0 cette adresse", err_len);
    } else if (p.auth_needed) {
        strlcpy(err, "Identifiants requis ou refus\u00e9s", err_len);
    } else {
        strlcpy(err, "Mod\u00e8le non reconnu : choisissez-le dans la liste", err_len);
    }
    probe_free(&p);
    *m_out = m;
    return m != NULL;
}

/**
 * Adresse privee (RFC 1918, lien local) ou nom du reseau local : nom simple
 * sans point ou nom finissant par .local, lettres, chiffres et tirets
 * seulement. Avant la v3.6, ".local" n'importe ou suffisait :
 * "shelly.local.exemple.fr" ou "exemple.fr/.local" envoyaient les
 * identifiants de l'appareil a un hote d'Internet.
 */
static bool local_address(const char *ip)
{
    struct in_addr a;
    if (!inet_aton(ip, &a)) {
        if (!strcasecmp(ip, "mafreebox.freebox.fr")) return true;
        if (!ip[0] || !strcasecmp(ip, "localhost")) return false;
        for (const char *p = ip; *p; p++) {
            char c = *p;
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '-' || c == '.';
            if (!ok) return false;
        }
        if (!strchr(ip, '.')) return true;
        size_t n = strlen(ip);
        return n > 6 && !strcasecmp(ip + n - 6, ".local");
    }
    uint32_t h = ntohl(a.s_addr);
    return (h >> 24) == 10 || (h >> 20) == 0xAC1 || (h >> 16) == 0xC0A8 || (h >> 16) == 0xA9FE;
}

char *ip_devices_probe_json(const char *ip, uint16_t port, const char *user, const char *pass)
{
    cJSON *root = cJSON_CreateObject();
    char err[96] = "", mac[24] = "", name[48] = "", serial[40] = "";
    const model_t *m = NULL;
    if (!ip || !ip[0] || !local_address(ip)) {
        strlcpy(err, "Adresse du r\u00e9seau local attendue", sizeof(err));
    } else if (probe(ip, port, user, pass, PROBE_HTTP | PROBE_UDP, &m, mac, sizeof(mac), name, sizeof(name),
                     serial, sizeof(serial), err, sizeof(err))) {
        cJSON_AddStringToObject(root, "model", m->key);
        cJSON_AddStringToObject(root, "label", m->label);
        cJSON_AddStringToObject(root, "mac", mac);
        if (serial[0]) cJSON_AddStringToObject(root, "serial", serial);
        cJSON_AddStringToObject(root, "name", name);
        uint64_t ieee = device_key(m, mac, serial);
        if (ieee) {
            char id[20];
            snprintf(id, sizeof(id), "%016llX", (unsigned long long)ieee);
            cJSON_AddStringToObject(root, "id", id);
            cJSON_AddBoolToObject(root, "known", ip_devices_is_ip(ieee));
        }
    }
    cJSON_AddBoolToObject(root, "ok", m != NULL);
    if (err[0]) cJSON_AddStringToObject(root, "error", err);
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

// ----------------------------------------------------------------------------
// Recherche sur le reseau local : port 80 ouvert sur le /24 de la box, puis
// detection du modele (comme /api/ip/probe). Tache a part, pile en PSRAM
// (ni flash ni NVS) ; une recherche a la fois.
// ----------------------------------------------------------------------------

#define SCAN_MAX        32          // hotes au port 80 ouvert retenus
#define SCAN_BATCH      4           // connexions simultanees (16 sockets lwIP en tout)
#define SCAN_WAIT_MS    500         // reseau local ; une prise WiFi en economie d'energie (Tasmota)
                                    // repond parfois en plus de 200 ms : 300 ms la manquait (~32 s en tout)

typedef struct {
    char ip[16];
    uint16_t udp;                   // 0 : trouve au port 80 ; sinon port UDP de la reponse a la diffusion
    bool ok, known;
    char model[32], label[48], name[48], mac[24], err[64];
} scan_res_t;

static scan_res_t   *s_scan;
static volatile int  s_scan_n, s_scan_done, s_scan_total;
static volatile bool s_scan_running;
static const char   *s_scan_phase = "";
static char          s_scan_net[24];

static bool own_ipv4(uint32_t *ip_h)
{
    static const char *const KEYS[] = { "ETH_DEF", "WIFI_STA_DEF" };
    for (size_t i = 0; i < sizeof(KEYS) / sizeof(KEYS[0]); i++) {
        esp_netif_t *nif = esp_netif_get_handle_from_ifkey(KEYS[i]);
        esp_netif_ip_info_t ii;
        if (nif && esp_netif_get_ip_info(nif, &ii) == ESP_OK && ii.ip.addr) {
            *ip_h = ntohl(ii.ip.addr);
            return true;
        }
    }
    return false;
}

static void scan_add_open(uint32_t host)
{
    if (s_scan_n >= SCAN_MAX) return;
    scan_res_t *r = &s_scan[s_scan_n];
    memset(r, 0, sizeof(*r));
    snprintf(r->ip, sizeof(r->ip), "%lu.%lu.%lu.%lu", (unsigned long)(host >> 24), (unsigned long)((host >> 16) & 255),
             (unsigned long)((host >> 8) & 255), (unsigned long)(host & 255));
    s_scan_n = s_scan_n + 1;
}

// Diffusion UDP : chaque modele UDP envoie sa premiere requete de detection
// sur son port (une fois par couple port + requete), les appareils qui
// repondent sont ajoutes a la liste, puis detectes en UDP seulement.
typedef struct { uint32_t me_be; uint16_t port; } scan_udp_ctx_t;

static void scan_udp_found(uint32_t ip_be, const char *resp, void *arg)
{
    const scan_udp_ctx_t *c = (const scan_udp_ctx_t *)arg;
    if (ip_be == c->me_be || s_scan_n >= SCAN_MAX) return;
    char ip[16];
    uint32_t h = ntohl(ip_be);
    snprintf(ip, sizeof(ip), "%lu.%lu.%lu.%lu", (unsigned long)(h >> 24), (unsigned long)((h >> 16) & 255),
             (unsigned long)((h >> 8) & 255), (unsigned long)(h & 255));
    for (int i = 0; i < s_scan_n; i++) if (s_scan[i].udp == c->port && !strcmp(s_scan[i].ip, ip)) return;
    scan_add_open(h);
    s_scan[s_scan_n - 1].udp = c->port;
}

static void scan_udp(uint32_t me)
{
    char *buf = (char *)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM);
    if (!buf) return;
    for (int i = 0; i < s_nmodels; i++) {
        const model_t *m = &s_models[i];
        if (!m->udp || !m->ndet || !m->det[0].url[0]) continue;
        bool done = false;                                 // meme diffusion deja faite
        for (int k = 0; k < i && !done; k++)
            done = s_models[k].udp == m->udp && s_models[k].ndet && !strcmp(s_models[k].det[0].url, m->det[0].url);
        if (done) continue;
        scan_udp_ctx_t c = { htonl(me), m->udp };
        int n = udpj_broadcast(m->udp, m->udp_src, m->det[0].url, UDP_SCAN_MS, buf, 2048, scan_udp_found, &c);
        ESP_LOGI(TAG, "Recherche UDP port %u (%s) : %d reponse(s)", (unsigned)m->udp, m->key, n < 0 ? 0 : n);
    }
    free(buf);
}

static void scan_ports(uint32_t base, uint32_t me)
{
    for (uint32_t h = 1; h <= 254; h += SCAN_BATCH) {
        int fds[SCAN_BATCH];
        uint32_t hosts[SCAN_BATCH];
        int nf = 0;
        for (uint32_t k = h; k < h + SCAN_BATCH && k <= 254; k++) {
            uint32_t ip = base | k;
            if (ip == me) continue;
            int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (fd < 0) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
            struct sockaddr_in a = {};
            a.sin_family = AF_INET;
            a.sin_port = htons(80);
            a.sin_addr.s_addr = htonl(ip);
            int r = connect(fd, (struct sockaddr *)&a, sizeof(a));
            if (r == 0) { scan_add_open(ip); close(fd); continue; }
            if (errno != EINPROGRESS) { close(fd); continue; }
            fds[nf] = fd;
            hosts[nf++] = ip;
        }
        int64_t end = esp_timer_get_time() + SCAN_WAIT_MS * 1000LL;
        int pending = nf;
        while (pending > 0) {
            int64_t left = end - esp_timer_get_time();
            if (left <= 0) break;
            fd_set w;
            FD_ZERO(&w);
            int maxfd = -1;
            for (int i = 0; i < nf; i++) if (fds[i] >= 0) { FD_SET(fds[i], &w); if (fds[i] > maxfd) maxfd = fds[i]; }
            struct timeval tv = { (time_t)(left / 1000000), (suseconds_t)(left % 1000000) };
            if (select(maxfd + 1, NULL, &w, NULL, &tv) <= 0) break;
            for (int i = 0; i < nf; i++) {
                if (fds[i] < 0 || !FD_ISSET(fds[i], &w)) continue;
                int err = 0;
                socklen_t l = sizeof(err);
                getsockopt(fds[i], SOL_SOCKET, SO_ERROR, &err, &l);
                if (!err) scan_add_open(hosts[i]);
                close(fds[i]);
                fds[i] = -1;
                pending--;
            }
        }
        for (int i = 0; i < nf; i++) if (fds[i] >= 0) close(fds[i]);
        s_scan_done = (int)(h + SCAN_BATCH - 1 > 254 ? 254 : h + SCAN_BATCH - 1);
    }
}

static void scan_task(void *arg)
{
    uint32_t me = 0;
    if (!own_ipv4(&me)) {
        s_scan_phase = "erreur";
        s_scan_running = false;
        vTaskDeleteWithCaps(NULL);                       // pile en PSRAM : liberee avec la tache
        return;
    }
    uint32_t base = me & 0xFFFFFF00u;
    snprintf(s_scan_net, sizeof(s_scan_net), "%lu.%lu.%lu.0/24", (unsigned long)(base >> 24),
             (unsigned long)((base >> 16) & 255), (unsigned long)((base >> 8) & 255));
    s_scan_phase = "ports";
    s_scan_total = 254;
    scan_ports(base, me);
    ESP_LOGI(TAG, "Recherche : %d hote(s) au port 80 sur %s", s_scan_n, s_scan_net);
    s_scan_phase = "udp";
    scan_udp(me);

    // Detection, appareil par appareil
    s_scan_phase = "detection";
    s_scan_done = 0;
    s_scan_total = s_scan_n;
    for (int i = 0; i < s_scan_n; i++) {
        scan_res_t *r = &s_scan[i];
        const model_t *m = NULL;
        char serial[40] = "";
        r->ok = probe(r->ip, r->udp ? r->udp : 80, "", "", r->udp ? PROBE_UDP : PROBE_HTTP, &m, r->mac,
                      sizeof(r->mac), r->name, sizeof(r->name), serial, sizeof(serial), r->err, sizeof(r->err));
        if (r->ok && m) {
            strlcpy(r->model, m->key, sizeof(r->model));
            strlcpy(r->label, m->label, sizeof(r->label));
            uint64_t key = device_key(m, r->mac, serial);
            r->known = key && ip_devices_is_ip(key);
        }
        if (!r->known) {
            // Deja ajoute a cette adresse (protege par mot de passe : non reconnu sans identifiants)
            lock();
            for (int k = 0; k < IPDEV_MAX && !r->known; k++) {
                if (s_dev[k].used && !strcmp(s_dev[k].ip, r->ip) && s_dev[k].port == (r->udp ? r->udp : 80))
                    r->known = true;
            }
            unlock();
        }
        s_scan_done = i + 1;
    }
    s_scan_phase = "fini";
    s_scan_running = false;
    vTaskDeleteWithCaps(NULL);
}

esp_err_t ip_devices_scan_start(void)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    if (s_scan_running) return ESP_ERR_INVALID_STATE;
    if (!s_scan) s_scan = (scan_res_t *)heap_caps_calloc(SCAN_MAX, sizeof(scan_res_t), MALLOC_CAP_SPIRAM);
    if (!s_scan) return ESP_ERR_NO_MEM;
    s_scan_n = 0;
    s_scan_done = 0;
    s_scan_total = 254;
    s_scan_net[0] = '\0';
    s_scan_phase = "ports";
    s_scan_running = true;
    if (xTaskCreatePinnedToCoreWithCaps(scan_task, "ipscan", 6144, NULL, 2, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        s_scan_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

char *ip_devices_scan_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "running", s_scan_running);
    cJSON_AddStringToObject(root, "phase", s_scan_phase);
    cJSON_AddStringToObject(root, "net", s_scan_net);
    cJSON_AddNumberToObject(root, "done", s_scan_done);
    cJSON_AddNumberToObject(root, "total", s_scan_total);
    cJSON *arr = cJSON_AddArrayToObject(root, "results");
    int n = s_scan_running && (!strcmp(s_scan_phase, "ports") || !strcmp(s_scan_phase, "udp")) ? 0 : s_scan_n;
    for (int i = 0; s_scan && i < n && i < s_scan_done + (s_scan_running ? 0 : SCAN_MAX); i++) {
        const scan_res_t *r = &s_scan[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ip", r->ip);
        cJSON_AddBoolToObject(o, "ok", r->ok);
        cJSON_AddBoolToObject(o, "known", r->known);
        if (r->ok) {
            cJSON_AddStringToObject(o, "model", r->model);
            cJSON_AddStringToObject(o, "label", r->label);
            cJSON_AddStringToObject(o, "name", r->name);
            cJSON_AddStringToObject(o, "mac", r->mac);
        } else {
            cJSON_AddStringToObject(o, "error", r->err);
        }
        cJSON_AddItemToArray(arr, o);
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

esp_err_t ip_devices_add(const char *ip, uint16_t port, const char *model, const char *user,
                         const char *pass, int interval_s, const char *alias,
                         uint64_t *ieee_out, char *err, size_t err_len)
{
    if (!s_dev) { strlcpy(err, "module non initialis\u00e9", err_len); return ESP_ERR_INVALID_STATE; }
    if (!ip || !ip[0] || strlen(ip) >= sizeof(s_dev[0].ip) || !local_address(ip)) {
        strlcpy(err, "Adresse du r\u00e9seau local attendue", err_len);
        return ESP_ERR_INVALID_ARG;
    }
    if (interval_s < 5 || interval_s > 600) interval_s = 15;
    // Detection : modele et MAC (la MAC fait la cle de l'appareil ; a defaut,
    // le numero de serie, voir serial_to_eui64)
    const model_t *m = NULL;
    char mac[24] = "", name[48] = "", serial[40] = "";
    if (!probe(ip, port, user, pass, PROBE_HTTP | PROBE_UDP, &m, mac, sizeof(mac), name, sizeof(name),
               serial, sizeof(serial), err, err_len)) {
        return ESP_FAIL;
    }
    uint64_t ieee = device_key(m, mac, serial);       // modele detecte : meme cle que l'apercu
    if (model && model[0]) {
        const model_t *forced = find_model(model);
        if (!forced) { strlcpy(err, "Mod\u00e8le inconnu", err_len); return ESP_ERR_INVALID_ARG; }
        m = forced;
    }
    if (!ieee) { strlcpy(err, "Ni adresse MAC ni num\u00e9ro de s\u00e9rie dans l'API de l'appareil", err_len); return ESP_FAIL; }

    lock();
    if (find_dev(ieee)) { unlock(); strlcpy(err, "Appareil d\u00e9j\u00e0 ajout\u00e9", err_len); return ESP_ERR_INVALID_STATE; }
    ipdev_entry_t *d = NULL;
    for (int i = 0; i < IPDEV_MAX && !d; i++) if (!s_dev[i].used) d = &s_dev[i];
    if (!d) { unlock(); snprintf(err, err_len, "%d appareils IP au plus", IPDEV_MAX); return ESP_ERR_NO_MEM; }
    memset(d, 0, sizeof(*d));
    d->used = true;
    d->ieee = ieee;
    strlcpy(d->ip, ip, sizeof(d->ip));
    // Appareil UDP : port du modele, sauf port saisi (Marstek : port choisi dans l'application)
    d->port = m->udp && (!port || port == 80) ? m->udp : (port ? port : 80);
    strlcpy(d->model, m->key, sizeof(d->model));
    strlcpy(d->user, user ? user : "", sizeof(d->user));
    strlcpy(d->pass, pass ? pass : "", sizeof(d->pass));
    d->interval = (uint16_t)interval_s;
    uint8_t rnd[16];
    esp_fill_random(rnd, sizeof(rnd));
    for (int i = 0; i < 16; i++) snprintf(d->key + 2 * i, 3, "%02x", rnd[i]);
    d->next_us = now_us();
    ipdev_entry_t copy = *d;
    unlock();

    ensure_device_data(&copy, (alias && alias[0]) ? alias : name);
    device_data_save(ieee);
    save_list();
    ip_devices_poll_now(ieee);
    if (ieee_out) *ieee_out = ieee;
    ESP_LOGI(TAG, "Appareil IP ajoute : %016llX %s (%s)", (unsigned long long)ieee, ip, m->key);
    return ESP_OK;
}

esp_err_t ip_devices_update(uint64_t ieee, const char *ip, uint16_t port, const char *model,
                            const char *user, const char *pass, int interval_s,
                            char *err, size_t err_len)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    if (ip && ip[0] && (strlen(ip) >= sizeof(s_dev[0].ip) || !local_address(ip))) {
        strlcpy(err, "Adresse du r\u00e9seau local attendue", err_len);
        return ESP_ERR_INVALID_ARG;
    }
    if (model && model[0] && !find_model(model)) { strlcpy(err, "Mod\u00e8le inconnu", err_len); return ESP_ERR_INVALID_ARG; }
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    if (!d) { unlock(); strlcpy(err, "Appareil inconnu", err_len); return ESP_ERR_NOT_FOUND; }
    bool model_changed = model && model[0] && strcmp(model, d->model) != 0;
    if (ip && ip[0]) strlcpy(d->ip, ip, sizeof(d->ip));
    if (port) d->port = port;
    if (model && model[0]) strlcpy(d->model, model, sizeof(d->model));
    const model_t *um = find_model(d->model);
    if (um && um->udp && d->port == 80) d->port = um->udp;   // modele UDP : jamais le port HTTP par defaut
    if (user) strlcpy(d->user, user, sizeof(d->user));
    if (pass) strlcpy(d->pass, pass, sizeof(d->pass));
    if (interval_s >= 5 && interval_s <= 3600) d->interval = (uint16_t)interval_s;
    d->fails = 0;
    d->next_us = now_us();
    if (model_changed) memset(d->has_val, 0, sizeof(d->has_val));
    ipdev_entry_t copy = *d;
    unlock();
    if (model_changed) { ensure_device_data(&copy, NULL); device_data_save(ieee); }
    save_list();
    ip_devices_poll_now(ieee);
    return ESP_OK;
}

esp_err_t ip_devices_remove(uint64_t ieee, bool remove_data)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    if (d) memset(d, 0, sizeof(*d));
    unlock();
    if (!d) return ESP_ERR_NOT_FOUND;
    save_list();
    if (s_removed_cb) s_removed_cb(ieee);        // endpoint Matter retire (main.cpp)
    if (remove_data) device_data_remove(ieee);
    ESP_LOGI(TAG, "Appareil IP supprime : %016llX", (unsigned long long)ieee);
    return ESP_OK;
}

esp_err_t ip_devices_set_matter_endpoint(uint64_t ieee, uint16_t ep)
{
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    bool changed = d && d->matter_ep != ep;
    if (d) d->matter_ep = ep;
    unlock();
    if (!d) return ESP_ERR_NOT_FOUND;
    if (changed) save_list();
    return ESP_OK;
}

void ip_devices_register_removed_cb(ipdev_removed_cb_t cb) { s_removed_cb = cb; }

bool ip_devices_has_cluster(uint64_t ieee, uint16_t cluster)
{
    if (!ip_devices_is_ip(ieee)) return false;
    if (device_data_get_attr(ieee, cluster, 0x0000)) return true;
    const devdata_template_t *t = device_data_get_template(ieee);
    for (int i = 0; t && i < t->state_count; i++)
        if (t->states[i].cluster == cluster) return true;
    return false;
}

esp_err_t ip_devices_send_onoff(uint64_t ieee, bool on)
{
    return ip_devices_send_action(ieee, 146, 0, on ? 1 : 0);
}

esp_err_t ip_devices_send_named_action(uint64_t ieee, const char *name)
{
    const devdata_template_t *t = device_data_get_template(ieee);
    if (!t || !name || !name[0]) return ESP_ERR_NOT_FOUND;
    for (int i = 0; i < t->action_count; i++) {
        const devdata_template_action_t *a = &t->actions[i];
        if (strcasecmp(a->name, name) == 0) return ip_devices_send_action(ieee, a->command, a->endpoint, a->value);
    }
    return ESP_ERR_NOT_FOUND;
}

// ----------------------------------------------------------------------------
// Modeles personnels (assistant IA, MCP)
// ----------------------------------------------------------------------------

static cJSON *read_json_file(const char *path)
{
    char *txt = read_file(path, 64 * 1024);
    if (!txt) return NULL;
    cJSON *j = cJSON_Parse(txt);
    free(txt);
    return j;
}

char *ip_devices_model_json(const char *key)
{
    if (!key || !key[0]) return NULL;
    const char *files[] = { TPL_USER, TPL_BASE };
    for (int f = 0; f < 2; f++) {
        cJSON *root = read_json_file(files[f]);
        const cJSON *m = cJSON_GetObjectItem(root, key);
        if (m) {
            cJSON *out = cJSON_CreateObject();
            cJSON_AddStringToObject(out, "key", key);
            cJSON_AddStringToObject(out, "source", f == 0 ? "personnel (tpu/ip.json)" : "livre (tp/ip.json)");
            cJSON_AddItemToObject(out, "model", cJSON_Duplicate(cJSON_IsArray(m) ? cJSON_GetArrayItem(m, 0) : m, true));
            cJSON_Delete(root);
            char *s = cJSON_PrintUnformatted(out);
            cJSON_Delete(out);
            return s;
        }
        cJSON_Delete(root);
    }
    return NULL;
}

/** Ajoute une ligne au bilan. */
static void sum_add(char *s, size_t len, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void sum_add(char *s, size_t len, const char *fmt, ...)
{
    size_t l = strlen(s);
    if (l + 2 >= len) return;
    if (l) { s[l++] = ' '; s[l] = '\0'; }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s + l, len - l, fmt, ap);
    va_end(ap);
}

esp_err_t ip_devices_save_model(const char *key, const char *json, char *summary, size_t len)
{
    summary[0] = '\0';
    if (!key || !key[0] || strlen(key) >= sizeof(((model_t *)0)->key)) {
        strlcpy(summary, "Cl\u00e9 du mod\u00e8le : 1 \u00e0 31 caract\u00e8res", len);
        return ESP_ERR_INVALID_ARG;
    }
    for (const char *p = key; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '.') {
            strlcpy(summary, "Cl\u00e9 du mod\u00e8le : lettres, chiffres, - _ . seulement", len);
            return ESP_ERR_INVALID_ARG;
        }
    }
    cJSON *m = cJSON_Parse(json);
    if (cJSON_IsArray(m) && cJSON_GetArraySize(m) == 1) {      // forme du fichier : [ {...} ]
        cJSON *o = cJSON_DetachItemFromArray(m, 0);
        cJSON_Delete(m);
        m = o;
    }
    const cJSON *h = cJSON_GetObjectItem(m, "http");
    const char *bad = NULL;
    if (!cJSON_IsObject(m) || !cJSON_IsObject(h)) bad = "Objet {\"http\", \"status\", \"action\"} attendu";
    else if (cJSON_GetArraySize(cJSON_GetObjectItem(h, "poll")) < 1) bad = "http.poll : au moins une URL de relev\u00e9";
    else if (cJSON_GetArraySize(cJSON_GetObjectItem(h, "detect")) < 1) bad = "http.detect : au moins une condition de d\u00e9tection";
    else if (!cJSON_IsObject(cJSON_GetObjectItem(h, "mac")) && !cJSON_IsObject(cJSON_GetObjectItem(h, "serial")))
        bad = "http.mac ou http.serial requis (identit\u00e9 de l'appareil)";
    if (bad) { strlcpy(summary, bad, len); cJSON_Delete(m); return ESP_ERR_INVALID_ARG; }

    // Limites du format (sinon la valeur serait tronquee ou ignoree en silence)
    char warn[256] = "";
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(h, "poll")) {
        if (!cJSON_IsString(e) || strlen(e->valuestring) >= URL_LEN) { bad = "URL de relev\u00e9 trop longue (111 caract\u00e8res au plus)"; break; }
    }
    int nst = 0, nact = 0;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(m, "status")) {
        const cJSON *js = cJSON_GetObjectItem(e, "json"), *cl = cJSON_GetObjectItem(e, "cluster"), *nm = cJSON_GetObjectItem(e, "name");
        if (!cJSON_IsString(js) || !cJSON_IsString(cl) || !cJSON_IsString(nm)) { bad = "status : name, cluster (hexa, ex. \"0B04\") et json requis"; break; }
        if (strlen(js->valuestring) >= PATH_LEN) { bad = "status.json : chemin trop long (63 au plus)"; break; }
        const cJSON *sb = cJSON_GetObjectItem(e, "json_sub");
        if (sb && (!cJSON_IsString(sb) || strlen(sb->valuestring) >= PATH_LEN)) { bad = "status.json_sub : chemin texte de 63 caract\u00e8res au plus"; break; }
        const cJSON *st = cJSON_GetObjectItem(e, "set");
        if (st && (!cJSON_IsString(st) || strlen(st->valuestring) >= URL_LEN)) { bad = "status.set : URL trop longue (111 au plus)"; break; }
        // L'ecriture part d'une seule valeur : une difference ne se renvoie pas a l'appareil
        if (sb && sb->valuestring[0] && st && st->valuestring[0]) { bad = "status : json_sub et set incompatibles (une diff\u00e9rence n'est pas r\u00e9glable)"; break; }
        if (strlen(nm->valuestring) >= DEVDATA_NAME_LEN) sum_add(warn, sizeof(warn), "Nom tronqu\u00e9 : %.20s...", nm->valuestring);
        nst++;
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(m, "action")) {
        const cJSON *u = cJSON_GetObjectItem(e, "http");
        if (!cJSON_IsString(u) || !cJSON_IsNumber(cJSON_GetObjectItem(e, "command"))) { bad = "action : name, command, value et http requis"; break; }
        if (strlen(u->valuestring) >= ACT_LEN) { bad = "action.http : URL trop longue (159 au plus)"; break; }
        nact++;
    }
    if (!bad && nst > ST_MAX) bad = "16 mesures au plus";
    if (!bad && nact > ACT_MAX) bad = "8 actions au plus";
    if (bad) { strlcpy(summary, bad, len); cJSON_Delete(m); return ESP_ERR_INVALID_ARG; }

    // Enregistrement dans tpu/ip.json (les autres modeles personnels sont gardes)
    cJSON *root = read_json_file(TPL_USER);
    if (!cJSON_IsObject(root)) { cJSON_Delete(root); root = cJSON_CreateObject(); }
    cJSON *arr = cJSON_CreateArray();
    cJSON_AddItemToArray(arr, m);
    if (cJSON_GetObjectItem(root, key)) cJSON_ReplaceItemInObject(root, key, arr);
    else cJSON_AddItemToObject(root, key, arr);
    char *txt = cJSON_Print(root);
    cJSON_Delete(root);
    if (!txt) { strlcpy(summary, "M\u00e9moire insuffisante", len); return ESP_ERR_NO_MEM; }
    mkdir("/littlefs/tpu", 0775);
    bool ok = false;
    FILE *f = fopen(TPL_USER ".tmp", "w");
    if (f) {
        size_t n = strlen(txt);
        ok = fwrite(txt, 1, n, f) == n;
        ok = (fclose(f) == 0) && ok;
        if (ok) { remove(TPL_USER); ok = rename(TPL_USER ".tmp", TPL_USER) == 0; }
    }
    cJSON_free(txt);
    if (!ok) { strlcpy(summary, "\u00c9criture de tpu/ip.json impossible", len); return ESP_FAIL; }

    // Rechargement par la tache (qui lit les modeles pendant les releves)
    job_t j = { JOB_RELOAD, 0, 0, 0, 0 };
    if (!s_task || !s_q || xQueueSend(s_q, &j, pdMS_TO_TICKS(500)) != pdTRUE) reload_models_now();
    ESP_LOGI(TAG, "Modele personnel %s enregistre (%d mesures, %d actions)", key, nst, nact);
    snprintf(summary, len, "Mod\u00e8le %s enregistr\u00e9 : %d mesure(s), %d action(s).%s%s", key, nst, nact,
             warn[0] ? " " : "", warn);
    return ESP_OK;
}

char *ip_devices_fetch(const char *ip, uint16_t port, const char *path, const char *auth,
                       const char *user, const char *pass, char *err, size_t err_len)
{
    err[0] = '\0';
    if (!ip || !ip[0] || !local_address(ip)) { strlcpy(err, "Adresse du r\u00e9seau local attendue", err_len); return NULL; }
    if (!path || path[0] != '/' || strlen(path) >= 200) { strlcpy(err, "Chemin attendu, commen\u00e7ant par /", err_len); return NULL; }
    char *buf = resp_buf();
    if (!buf) { strlcpy(err, "M\u00e9moire insuffisante", err_len); return NULL; }
    int status = 0;
    auth_t a = user && user[0] ? AUTH_BASIC : AUTH_NONE;
    if (auth && auth[0]) {
        a = !strcmp(auth, "basic") ? AUTH_BASIC : !strcmp(auth, "digest") ? AUTH_DIGEST
          : !strcmp(auth, "tasmota") ? AUTH_TASMOTA : AUTH_NONE;
    }
    esp_err_t e = http_get(ip, port, path, a, user, pass, buf, RESP_MAX, &status);
    if (e != ESP_OK) {
        http_error_text(e, status, err, err_len);
        free(buf);
        return NULL;
    }
    return buf;
}

// ----------------------------------------------------------------------------
// Pilote Freebox : appareils ajoutes par la page Freebox
// ----------------------------------------------------------------------------

uint64_t ip_devices_mac_key(const char *mac) { return mac ? mac_to_eui64(mac) : 0; }

esp_err_t ip_devices_write(uint64_t ieee, uint16_t cluster, uint16_t attr, const char *raw, char *err, size_t err_len)
{
    if (!s_dev) { strlcpy(err, "module non initialis\u00e9", err_len); return ESP_ERR_INVALID_STATE; }
    char model[32] = "";
    lock();
    ipdev_entry_t *d = find_dev(ieee);
    if (d) strlcpy(model, d->model, sizeof(model));
    unlock();
    if (!d) { strlcpy(err, "Appareil inconnu", err_len); return ESP_ERR_NOT_FOUND; }
    const model_t *m = find_model(model);
    int idx = -1;
    for (int i = 0; m && i < m->nst && idx < 0; i++) if (m->st[i].cluster == cluster && m->st[i].attr == attr) idx = i;
    if (idx < 0 || !m->st[idx].set[0]) { strlcpy(err, "Valeur non modifiable sur cet appareil", err_len); return ESP_ERR_NOT_SUPPORTED; }
    char *end = NULL;
    double v = raw ? strtod(raw, &end) : 0;
    if (!raw || end == raw || (*end && *end != ' ')) { strlcpy(err, "Valeur num\u00e9rique attendue", err_len); return ESP_ERR_INVALID_ARG; }
    if (!(v >= -2147483000.0 && v <= 2147483000.0)) { strlcpy(err, "Valeur hors limites", err_len); return ESP_ERR_INVALID_ARG; }
    if (!s_task || !s_q) { strlcpy(err, "Module Appareils IP arr\u00eat\u00e9", err_len); return ESP_ERR_INVALID_STATE; }
    job_t j = { JOB_WRITE, ieee, idx, 0, (int32_t)lround(v) };
    return xQueueSend(s_q, &j, pdMS_TO_TICKS(200)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t ip_devices_add_ref(const char *ip, const char *model, const char *ref, const char *mac,
                             const char *alias, int interval_s, uint64_t *ieee_out, char *err, size_t err_len)
{
    if (!s_dev) { strlcpy(err, "module non initialis\u00e9", err_len); return ESP_ERR_INVALID_STATE; }
    const model_t *m = model ? find_model(model) : NULL;
    if (!m) { strlcpy(err, "Mod\u00e8le inconnu", err_len); return ESP_ERR_INVALID_ARG; }
    if (!ip || !ip[0] || strlen(ip) >= sizeof(s_dev[0].ip) || !ref || !ref[0] || strlen(ref) >= sizeof(s_dev[0].ref)) {
        strlcpy(err, "Param\u00e8tres invalides", err_len);
        return ESP_ERR_INVALID_ARG;
    }
    uint64_t ieee = mac_to_eui64(mac ? mac : "");
    if (!ieee) { strlcpy(err, "Adresse MAC invalide", err_len); return ESP_ERR_INVALID_ARG; }
    if (interval_s < 5 || interval_s > 600) interval_s = 30;
    lock();
    if (find_dev(ieee)) { unlock(); strlcpy(err, "Appareil d\u00e9j\u00e0 suivi", err_len); return ESP_ERR_INVALID_STATE; }
    ipdev_entry_t *d = NULL;
    for (int i = 0; i < IPDEV_MAX && !d; i++) if (!s_dev[i].used) d = &s_dev[i];
    if (!d) { unlock(); snprintf(err, err_len, "%d appareils IP au plus", IPDEV_MAX); return ESP_ERR_NO_MEM; }
    memset(d, 0, sizeof(*d));
    d->used = true;
    d->ieee = ieee;
    strlcpy(d->ip, ip, sizeof(d->ip));
    d->port = m->ocpp ? 80 : 443;          // borne OCPP : c'est elle qui se connecte (ws:// port 80)
    strlcpy(d->model, m->key, sizeof(d->model));
    strlcpy(d->ref, ref, sizeof(d->ref));
    d->interval = (uint16_t)interval_s;
    d->next_us = now_us() + 2000000;
    ipdev_entry_t copy = *d;
    unlock();
    save_list();
    ensure_device_data(&copy, alias);
    device_data_save(ieee);
    if (ieee_out) *ieee_out = ieee;
    ESP_LOGI(TAG, "%016llX ajout\u00e9 (%s, %s)", (unsigned long long)ieee, m->key, ref);
    return ESP_OK;
}

// ----------------------------------------------------------------------------
// Paquets : services Internet, modeles des paquets
// ----------------------------------------------------------------------------

void ip_devices_set_var_cb(ipdev_var_cb_t cb) { s_var_cb = cb; }
void ip_devices_set_icon_cb(ipdev_icon_cb_t cb) { s_icon_cb = cb; }

// Sans verrou des appareils tenu : le callback prend celui des paquets
bool ip_devices_model_icon(const char *model, char *out, size_t len)
{
    const model_t *m = model ? find_model(model) : NULL;
    return m && m->pkg[0] && s_icon_cb && s_icon_cb(m->pkg, out, len);
}

void ip_devices_set_ocpp_driver(ipdev_drv_fetch_t fetch, ipdev_drv_action_t action)
{
    s_ocpp_fetch = fetch;
    s_ocpp_action = action;
}

void ip_devices_reload_models(void)
{
    // Attendu : l'appelant (installation d'un paquet) cree ensuite ses
    // services et lit la liste des modeles, qui ne doit plus etre en cours
    // de rechargement
    if (!s_reload_done) s_reload_done = xSemaphoreCreateBinary();
    job_t j = { JOB_RELOAD, 0, 0, 0, 0 };
    if (!s_task || !s_q || xTaskGetCurrentTaskHandle() == s_task) { reload_models_now(); return; }
    if (s_reload_done) xSemaphoreTake(s_reload_done, 0);
    if (xQueueSend(s_q, &j, pdMS_TO_TICKS(500)) != pdTRUE) { reload_models_now(); return; }
    if (s_reload_done && xSemaphoreTake(s_reload_done, pdMS_TO_TICKS(10000)) != pdTRUE)
        ESP_LOGW(TAG, "Rechargement des modeles : pas de fin en 10 s");
}

esp_err_t ip_devices_add_service(const char *model, const char *uid, const char *alias,
                                 uint64_t *ieee_out, char *err, size_t err_len)
{
    if (!s_dev) { strlcpy(err, "module non initialis\u00e9", err_len); return ESP_ERR_INVALID_STATE; }
    const model_t *m = model ? find_model(model) : NULL;
    if (!m || !m->base[0]) { strlcpy(err, "Mod\u00e8le de service inconnu", err_len); return ESP_ERR_INVALID_ARG; }
    char src[64];
    snprintf(src, sizeof(src), "service:%s", uid && uid[0] ? uid : m->key);
    uint64_t ieee = hash_key(src);
    // Adresse affichee : l'hote du service
    const char *h = strstr(m->base, "://");
    h = h ? h + 3 : m->base;
    char host[40];
    size_t n = strcspn(h, "/:");
    if (n >= sizeof(host)) n = sizeof(host) - 1;
    memcpy(host, h, n);
    host[n] = '\0';
    lock();
    if (find_dev(ieee)) {
        unlock();
        if (ieee_out) *ieee_out = ieee;
        strlcpy(err, "Service d\u00e9j\u00e0 pr\u00e9sent", err_len);
        return ESP_ERR_INVALID_STATE;
    }
    ipdev_entry_t *d = NULL;
    for (int i = 0; i < IPDEV_MAX && !d; i++) if (!s_dev[i].used) d = &s_dev[i];
    if (!d) { unlock(); snprintf(err, err_len, "%d appareils IP au plus", IPDEV_MAX); return ESP_ERR_NO_MEM; }
    memset(d, 0, sizeof(*d));
    d->used = true;
    d->ieee = ieee;
    strlcpy(d->ip, host, sizeof(d->ip));
    d->port = 443;
    strlcpy(d->model, m->key, sizeof(d->model));
    snprintf(d->ref, sizeof(d->ref), "pkg:%s", m->pkg);
    d->interval = m->interval >= 60 && m->interval <= 3600 ? m->interval : 900;
    d->next_us = now_us() + 1000000;
    ipdev_entry_t copy = *d;
    unlock();
    save_list();
    ensure_device_data(&copy, alias);
    device_data_save(ieee);
    if (ieee_out) *ieee_out = ieee;
    ESP_LOGI(TAG, "Service %016llX ajout\u00e9 (%s, %s)", (unsigned long long)ieee, m->key, host);
    return ESP_OK;
}

int ip_devices_count_model(const char *model)
{
    if (!s_dev || !model) return 0;
    int n = 0;
    lock();
    for (int i = 0; i < IPDEV_MAX; i++) if (s_dev[i].used && !strcmp(s_dev[i].model, model)) n++;
    unlock();
    return n;
}

void ip_devices_poll_model(const char *model)
{
    if (!s_dev || !model) return;
    uint64_t list[IPDEV_MAX];
    int n = 0;
    lock();
    for (int i = 0; i < IPDEV_MAX; i++) if (s_dev[i].used && !strcmp(s_dev[i].model, model)) list[n++] = s_dev[i].ieee;
    unlock();
    for (int i = 0; i < n; i++) ip_devices_poll_now(list[i]);
}

bool ip_devices_has_model(const char *key) { return key && find_model(key) != NULL; }

bool ip_devices_base_host(const char *base, char *host, size_t len)
{
    if (!base || strncmp(base, "https://", 8)) return false;
    const char *h = base + 8, *p = h;
    while (isalnum((unsigned char)*p) || *p == '-' || *p == '.') p++;
    size_t n = (size_t)(p - h);
    if (!n || n >= len) return false;
    if (*p == ':') {                                   // port
        const char *q = ++p;
        while (isdigit((unsigned char)*p)) p++;
        if (p == q || p - q > 5) return false;
    }
    if (*p && !(*p == '/' && !p[1])) return false;     // rien apres (sauf un / final)
    memcpy(host, h, n);
    host[n] = '\0';
    return true;
}

int ip_devices_remove_model(const char *model)
{
    if (!s_dev || !model) return 0;
    int n = 0;
    for (;;) {
        uint64_t ieee = 0;
        lock();
        for (int i = 0; i < IPDEV_MAX && !ieee; i++) if (s_dev[i].used && !strcmp(s_dev[i].model, model)) ieee = s_dev[i].ieee;
        unlock();
        if (!ieee || ip_devices_remove(ieee, true) != ESP_OK) break;
        n++;
    }
    return n;
}

bool ip_devices_fbx_enabled(void) { return fbx_enabled(); }

esp_err_t ip_devices_fbx_set_enabled(bool on)
{
    if (on && !s_enabled) return ESP_ERR_INVALID_STATE;         // necessite Appareils IP
    fbx_set_enabled(on);
    return ESP_OK;
}

esp_err_t ip_devices_fbx_op(int op)
{
    if (!fbx_enabled()) return ESP_ERR_NOT_SUPPORTED;            // module Freebox inactif
    if (!s_task || !s_q) return ESP_ERR_INVALID_STATE;          // module Appareils IP arrete
    job_t j = { JOB_FBX, 0, op, 0, 0 };
    return xQueueSend(s_q, &j, pdMS_TO_TICKS(200)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

#endif  // CONFIG_LIXEE_IP_DEVICES
