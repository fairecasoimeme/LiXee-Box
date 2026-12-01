// ============================================================================
// Pilote Freebox (Freebox OS) du module Appareils IP
//
// La Freebox et chaque telephone suivi sont des appareils IP ordinaires
// (modeles "Freebox" et "Freebox-Presence" de tp/ip.json, "driver":"freebox") :
// fiche, regles, delestage, Matter, MCP sans code de plus. Seule la facon de
// les relever change : au lieu d'un GET HTTP, ip_devices appelle fbx_fetch(),
// qui interroge l'API Freebox OS et rend un JSON synthetique ; les chemins du
// modele s'y appliquent comme d'habitude. Les actions "fbx:..." passent par
// fbx_action().
//
// API (https://dev.freebox.fr/sdk/os/) :
//  - decouverte : GET http://<freebox>/api_version (api_base_url, api_version) ;
//  - HTTPS obligatoire, chaine verifiee contre les racines Freebox (fbx_ca.h),
//    nom du certificat non controle (adresse IP ou mafreebox.freebox.fr) ;
//  - autorisation : POST login/authorize/ -> app_token + track_id, validee par
//    l'utilisateur sur l'ecran de la Freebox ; suivi par GET login/authorize/<id> ;
//  - session : GET login/ (challenge), POST login/session/ avec
//    password = hex(HMAC-SHA1(app_token, challenge)) ; en-tete X-Fbx-App-Auth ;
//    "auth_required" : session expiree, rouverte une fois ;
//  - connection/, wifi/config/ (GET/PUT), system/, system/reboot/,
//    lan/browser/pub/ et lan/browser/pub/<id>/.
// WiFi et redemarrage demandent le droit "Modification des reglages", que
// l'utilisateur accorde dans Freebox OS (gestion des acces).
//
// Le jeton d'application (secret) est dans /littlefs/config/freebox.json sous
// la cle "key", masquee par l'API fichiers comme les autres secrets.
// ============================================================================

#include "sdkconfig.h"
#if CONFIG_LIXEE_IP_DEVICES

#include "fbx.h"
#include "fbx_ca.h"

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "mbedtls/md.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "cJSON.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "FBX";

#define CFG_FILE        "/littlefs/config/freebox.json"
#define APP_ID          "fr.lixee.box"
#define APP_NAME        "LiXee-Box"
#define BUF_CAP         (16 * 1024)
#define HOSTS_CAP       (256 * 1024)
#define AUTH_WAIT_US    (180LL * 1000000)       // validation sur l'ecran : 3 min
#define AUTH_POLL_US    (2LL * 1000000)
#define IDLE_CLOSE_US   (60LL * 1000000)
#define PRES_MAX        16

typedef struct {
    // Configuration (enregistree)
    bool     enabled;           // module Freebox (Système > Modules)
    char     host[64];
    char     token[80];
    int      track_id;
    int      away_min;
    // Decouverte
    int      api_major;
    char     base[24];
    char     device_name[48];
    // Autorisation et session
    char     auth[12];          // none, pending, granted, denied, timeout, unknown, error
    int64_t  auth_next_us, auth_deadline_us;
    char     session[80];
    bool     settings;          // droit "Modification des reglages"
    char     last_error[112];
    // Liste des hotes (page)
    char    *hosts_json;
    int64_t  hosts_at_us;
} fbx_state_t;

typedef struct { char ref[40]; bool present; int64_t at_us; } pres_t;

static fbx_state_t       S;                  // fbx_init : awayMin 15, acces "none"
static pres_t            s_pres[PRES_MAX];
static SemaphoreHandle_t s_mx;
static char             *s_buf;                // reponses ordinaires (PSRAM)

static void lock(void)   { if (s_mx) xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
static void unlock(void) { if (s_mx) xSemaphoreGiveRecursive(s_mx); }
static int64_t now_us(void) { return esp_timer_get_time(); }

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...)
{
    lock();
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(S.last_error, sizeof(S.last_error), fmt, ap);
    va_end(ap);
    unlock();
}

// ----------------------------------------------------------------------------
// Configuration
// ----------------------------------------------------------------------------

static void save_config(void)
{
    cJSON *o = cJSON_CreateObject();
    lock();
    cJSON_AddBoolToObject(o, "enabled", S.enabled);
    cJSON_AddStringToObject(o, "host", S.host);
    cJSON_AddStringToObject(o, "key", S.token);           // masque par l'API fichiers
    cJSON_AddNumberToObject(o, "trackId", S.track_id);
    cJSON_AddNumberToObject(o, "awayMin", S.away_min);
    cJSON_AddStringToObject(o, "auth", S.auth);
    unlock();
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!txt) return;
    FILE *f = fopen(CFG_FILE ".tmp", "w");
    bool ok = false;
    if (f) {
        size_t n = strlen(txt);
        ok = fwrite(txt, 1, n, f) == n;
        ok = (fclose(f) == 0) && ok;
        if (ok) { remove(CFG_FILE); ok = rename(CFG_FILE ".tmp", CFG_FILE) == 0; }
    }
    if (!ok) ESP_LOGE(TAG, "Enregistrement de %s impossible", CFG_FILE);
    cJSON_free(txt);
}

void fbx_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutex();
    S.away_min = 15;
    strlcpy(S.auth, "none", sizeof(S.auth));
    FILE *f = fopen(CFG_FILE, "r");
    if (!f) return;
    char txt[512];
    size_t n = fread(txt, 1, sizeof(txt) - 1, f);
    fclose(f);
    txt[n] = '\0';
    cJSON *o = cJSON_Parse(txt);
    const cJSON *v;
    if (cJSON_IsString(v = cJSON_GetObjectItem(o, "host"))) strlcpy(S.host, v->valuestring, sizeof(S.host));
    if (cJSON_IsString(v = cJSON_GetObjectItem(o, "key"))) strlcpy(S.token, v->valuestring, sizeof(S.token));
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "trackId"))) S.track_id = v->valueint;
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(o, "awayMin")) && v->valueint >= 1) S.away_min = v->valueint;
    if (cJSON_IsString(v = cJSON_GetObjectItem(o, "auth"))) strlcpy(S.auth, v->valuestring, sizeof(S.auth));
    // Module : actif par defaut si une Freebox etait deja autorisee (fichier d'avant Système > Modules)
    v = cJSON_GetObjectItem(o, "enabled");
    S.enabled = cJSON_IsBool(v) ? cJSON_IsTrue(v) : S.token[0] != '\0';
    // Attente interrompue par un redemarrage : a refaire
    if (!strcmp(S.auth, "pending")) strlcpy(S.auth, S.token[0] ? "timeout" : "none", sizeof(S.auth));
    cJSON_Delete(o);
    ESP_LOGI(TAG, "Module Freebox %s : %s, acces %s", S.enabled ? "actif" : "inactif",
             S.host[0] ? S.host : "non configuree", S.auth);
}

bool fbx_enabled(void) { return S.enabled; }

void fbx_set_enabled(bool on)
{
    lock();
    S.enabled = on;
    if (!on) {
        S.session[0] = '\0';
        if (!strcmp(S.auth, "pending")) strlcpy(S.auth, S.token[0] ? "timeout" : "none", sizeof(S.auth));
        free(S.hosts_json);
        S.hosts_json = NULL;
    }
    unlock();
    save_config();
    ESP_LOGI(TAG, "Module Freebox %s", on ? "actif" : "inactif");
}

const char *fbx_host(void) { return S.host; }

esp_err_t fbx_set_host(const char *host)
{
    if (!host || !host[0] || strlen(host) >= sizeof(S.host)) return ESP_ERR_INVALID_ARG;
    lock();
    bool changed = strcmp(S.host, host) != 0;
    strlcpy(S.host, host, sizeof(S.host));
    if (changed) { S.api_major = 0; S.session[0] = '\0'; }
    unlock();
    if (changed) save_config();
    return ESP_OK;
}

void fbx_set_away_min(int minutes)
{
    if (minutes < 1) minutes = 1;
    if (minutes > 240) minutes = 240;
    lock();
    S.away_min = minutes;
    unlock();
    save_config();
}

void fbx_forget(void)
{
    lock();
    memset(S.token, 0, sizeof(S.token));
    S.track_id = 0;
    S.session[0] = '\0';
    S.settings = false;
    strlcpy(S.auth, "none", sizeof(S.auth));
    unlock();
    save_config();
    ESP_LOGI(TAG, "Acces a la Freebox oublie");
}

// ----------------------------------------------------------------------------
// HTTP(S)
// ----------------------------------------------------------------------------

typedef struct { char *buf; size_t cap, len; bool overflow; } body_t;
static body_t s_body;
static esp_http_client_handle_t s_cli;          // connexion TLS gardee (tache ipdev)
static char    s_cli_host[64];
static int64_t s_cli_used_us;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    body_t *b = (body_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && b->buf) {
        if (b->len + e->data_len >= b->cap) { b->overflow = true; return ESP_OK; }
        memcpy(b->buf + b->len, e->data, e->data_len);
        b->len += e->data_len;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

static void cli_close(void)
{
    if (s_cli) { esp_http_client_cleanup(s_cli); s_cli = NULL; }
    s_cli_host[0] = '\0';
}

/** Decouverte (HTTP simple, seule requete documentee hors HTTPS). */
static bool discover(char *err, size_t err_len)
{
    if (S.api_major > 0) return true;
    if (!S.host[0]) { snprintf(err, err_len, "Freebox non configurée"); return false; }
    char url[96];
    snprintf(url, sizeof(url), "http://%s/api_version", S.host);
    body_t b = { s_buf, BUF_CAP, 0, false };
    s_buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 4000;
    cfg.event_handler = http_evt;
    cfg.user_data = &b;
    cfg.disable_auto_redirect = true;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { snprintf(err, err_len, "mémoire"); return false; }
    esp_err_t e = esp_http_client_perform(c);
    int st = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (e != ESP_OK || st != 200) { snprintf(err, err_len, "Freebox injoignable (%s)", e != ESP_OK ? esp_err_to_name(e) : "réponse"); return false; }
    cJSON *o = cJSON_Parse(s_buf);
    const cJSON *base = cJSON_GetObjectItem(o, "api_base_url"), *ver = cJSON_GetObjectItem(o, "api_version"),
                *name = cJSON_GetObjectItem(o, "device_name");
    bool ok = cJSON_IsString(ver) && atoi(ver->valuestring) > 0;
    if (ok) {
        lock();
        S.api_major = atoi(ver->valuestring);
        strlcpy(S.base, cJSON_IsString(base) ? base->valuestring : "/api/", sizeof(S.base));
        if (cJSON_IsString(name)) strlcpy(S.device_name, name->valuestring, sizeof(S.device_name));
        unlock();
        ESP_LOGI(TAG, "%s, API v%d", S.device_name, S.api_major);
    } else {
        snprintf(err, err_len, "Réponse api_version inattendue");
    }
    cJSON_Delete(o);
    return ok;
}

typedef enum { M_GET, M_POST, M_PUT } method_t;

/**
 * Requete HTTPS a l'API (path relatif, ex "connection/"). Corps de reponse
 * dans buf. Renvoie le code HTTP (0 : pas de reponse).
 */
static int https_req(method_t m, const char *path, const char *body, bool session, char *buf, size_t cap)
{
    char url[192];
    snprintf(url, sizeof(url), "https://%s%sv%d/%s", S.host, S.base, S.api_major, path);
    s_body.buf = buf;
    s_body.cap = cap;
    s_body.len = 0;
    s_body.overflow = false;
    buf[0] = '\0';
    if (s_cli && strcmp(s_cli_host, S.host)) cli_close();
    if (!s_cli) {
        esp_http_client_config_t cfg = {};
        cfg.url = url;
        cfg.cert_pem = FBX_CA_PEM;
        // Nom attendu, que la box s'adresse a la Freebox par son IP ou par
        // mafreebox.freebox.fr : il est envoye (SNI) et verifie. Sans SNI
        // (ancien skip_cert_common_name_check), certaines Freebox presentent
        // leur certificat Let's Encrypt au lieu de la chaine Freebox (#129).
        // Le certificat local contient mafreebox.freebox.fr dans ses noms.
        cfg.common_name = "mafreebox.freebox.fr";
        cfg.timeout_ms = 8000;
        cfg.event_handler = http_evt;
        cfg.user_data = &s_body;
        cfg.keep_alive_enable = true;
        cfg.buffer_size = 2048;
        cfg.buffer_size_tx = 1024;
        cfg.disable_auto_redirect = true;
        s_cli = esp_http_client_init(&cfg);
        if (!s_cli) return 0;
        strlcpy(s_cli_host, S.host, sizeof(s_cli_host));
    } else {
        esp_http_client_set_url(s_cli, url);
    }
    esp_http_client_set_method(s_cli, m == M_POST ? HTTP_METHOD_POST : m == M_PUT ? HTTP_METHOD_PUT : HTTP_METHOD_GET);
    if (body) esp_http_client_set_header(s_cli, "Content-Type", "application/json");
    else esp_http_client_delete_header(s_cli, "Content-Type");
    if (session && S.session[0]) esp_http_client_set_header(s_cli, "X-Fbx-App-Auth", S.session);
    else esp_http_client_delete_header(s_cli, "X-Fbx-App-Auth");
    esp_http_client_set_post_field(s_cli, body, body ? (int)strlen(body) : 0);
    esp_err_t e = esp_http_client_perform(s_cli);
    int st = esp_http_client_get_status_code(s_cli);
    s_cli_used_us = now_us();
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "%s : %s", path, esp_err_to_name(e));
        cli_close();
        return 0;
    }
    if (s_body.overflow) { ESP_LOGW(TAG, "%s : réponse trop grande", path); return 0; }
    return st;
}

/** Enveloppe {"success","result","error_code","msg"} ; result detache (a liberer), NULL sinon. */
static cJSON *envelope(const char *buf, char *code, size_t code_len, char *err, size_t err_len)
{
    code[0] = '\0';
    cJSON *o = cJSON_Parse(buf);
    if (!o) { snprintf(err, err_len, "Réponse illisible"); return NULL; }
    if (cJSON_IsTrue(cJSON_GetObjectItem(o, "success"))) {
        cJSON *r = cJSON_DetachItemFromObject(o, "result");
        cJSON_Delete(o);
        return r ? r : cJSON_CreateObject();
    }
    const cJSON *ec = cJSON_GetObjectItem(o, "error_code"), *msg = cJSON_GetObjectItem(o, "msg");
    if (cJSON_IsString(ec)) strlcpy(code, ec->valuestring, code_len);
    snprintf(err, err_len, "%s", cJSON_IsString(msg) ? msg->valuestring : (code[0] ? code : "erreur"));
    if (!strcmp(code, "insufficient_rights"))
        snprintf(err, err_len, "Droit « Modification des réglages » à accorder à LiXee-Box dans Freebox OS "
                 "(Paramètres > Gestion des accès > Applications)");
    cJSON_Delete(o);
    return NULL;
}

/** Session ouverte (challenge signe avec le jeton d'application). */
static bool open_session(char *err, size_t err_len)
{
    if (S.session[0]) return true;
    if (!S.token[0] || strcmp(S.auth, "granted")) { snprintf(err, err_len, "Accès à la Freebox non autorisé"); return false; }
    char code[32];
    if (https_req(M_GET, "login/", NULL, false, s_buf, BUF_CAP) == 0) { snprintf(err, err_len, "Freebox injoignable en HTTPS"); return false; }
    cJSON *r = envelope(s_buf, code, sizeof(code), err, err_len);
    const cJSON *ch = cJSON_GetObjectItem(r, "challenge");
    if (!cJSON_IsString(ch)) { cJSON_Delete(r); if (!err[0]) snprintf(err, err_len, "Challenge absent"); return false; }
    uint8_t mac[20];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), (const unsigned char *)S.token, strlen(S.token),
                    (const unsigned char *)ch->valuestring, strlen(ch->valuestring), mac);
    cJSON_Delete(r);
    char hex[41];
    for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", mac[i]);
    char body[160];
    snprintf(body, sizeof(body), "{\"app_id\":\"" APP_ID "\",\"password\":\"%s\"}", hex);
    if (https_req(M_POST, "login/session/", body, false, s_buf, BUF_CAP) == 0) { snprintf(err, err_len, "Freebox injoignable"); return false; }
    r = envelope(s_buf, code, sizeof(code), err, err_len);
    const cJSON *tok = cJSON_GetObjectItem(r, "session_token");
    if (!cJSON_IsString(tok)) {
        cJSON_Delete(r);
        if (!strcmp(code, "invalid_token")) {
            // Jeton revoque dans Freebox OS : nouvelle autorisation necessaire
            lock();
            strlcpy(S.auth, "unknown", sizeof(S.auth));
            unlock();
            save_config();
            snprintf(err, err_len, "Accès révoqué dans Freebox OS : demander une nouvelle autorisation");
        }
        return false;
    }
    lock();
    strlcpy(S.session, tok->valuestring, sizeof(S.session));
    S.settings = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "permissions"), "settings"));
    unlock();
    cJSON_Delete(r);
    ESP_LOGI(TAG, "Session ouverte (droit réglages : %s)", S.settings ? "oui" : "non");
    return true;
}

/** Appel authentifie ; session rouverte une fois si expiree. result detache ou NULL. */
static cJSON *api(method_t m, const char *path, const char *body, char *buf, size_t cap, char *err, size_t err_len)
{
    err[0] = '\0';
    if (!discover(err, err_len) || !open_session(err, err_len)) return NULL;
    for (int attempt = 0; attempt < 2; attempt++) {
        int st = https_req(m, path, body, true, buf, cap);
        if (st == 0) { snprintf(err, err_len, "Freebox injoignable en HTTPS"); return NULL; }
        char code[32];
        cJSON *r = envelope(buf, code, sizeof(code), err, err_len);
        if (r) return r;
        if (attempt == 0 && (!strcmp(code, "auth_required") || !strcmp(code, "invalid_session"))) {
            lock();
            S.session[0] = '\0';
            unlock();
            if (!open_session(err, err_len)) return NULL;
            continue;
        }
        return NULL;
    }
    return NULL;
}

// ----------------------------------------------------------------------------
// Releves et commandes
// ----------------------------------------------------------------------------

static void copy_field(cJSON *dst, const cJSON *src, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(src, key);
    if (v) cJSON_AddItemToObject(dst, key, cJSON_Duplicate(v, true));
}

/**
 * Temperature du processeur (system.temp_cpum). Les Freebox recentes (Ultra)
 * n'ont plus temp_cpum a la racine de system/ : les temperatures sont dans
 * un tableau sensors [{id, name, value}], dont les id varient selon le
 * modele (#132). Ordre : temp_cpum, puis sensors (id temp_cpum, puis le
 * premier temp_cpu*, puis le premier temp_*).
 */
static void copy_cpu_temp(cJSON *dst, const cJSON *sys)
{
    const cJSON *v = cJSON_GetObjectItem(sys, "temp_cpum");
    if (cJSON_IsNumber(v)) { cJSON_AddNumberToObject(dst, "temp_cpum", v->valuedouble); return; }
    const cJSON *best = NULL;
    int best_rank = 99;
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItem(sys, "sensors")) {
        const cJSON *id = cJSON_GetObjectItem(s, "id"), *val = cJSON_GetObjectItem(s, "value");
        if (!cJSON_IsString(id) || !cJSON_IsNumber(val)) continue;
        int rank = !strcmp(id->valuestring, "temp_cpum") ? 0
                 : !strncmp(id->valuestring, "temp_cpu", 8) ? 1
                 : !strncmp(id->valuestring, "temp_", 5) ? 2 : 99;
        if (rank < best_rank) { best_rank = rank; best = val; }
    }
    if (best) cJSON_AddNumberToObject(dst, "temp_cpum", best->valuedouble);
}

static int present_count(void)
{
    int n = 0;
    int64_t t = now_us();
    lock();
    for (int i = 0; i < PRES_MAX; i++) {
        if (s_pres[i].ref[0] && s_pres[i].present && t - s_pres[i].at_us < 15LL * 60 * 1000000) n++;
    }
    unlock();
    return n;
}

static void note_presence(const char *ref, bool present)
{
    lock();
    int slot = -1;
    for (int i = 0; i < PRES_MAX && slot < 0; i++) if (!strcmp(s_pres[i].ref, ref)) slot = i;
    for (int i = 0; i < PRES_MAX && slot < 0; i++) if (!s_pres[i].ref[0]) slot = i;
    if (slot < 0) slot = 0;
    strlcpy(s_pres[slot].ref, ref, sizeof(s_pres[slot].ref));
    s_pres[slot].present = present;
    s_pres[slot].at_us = now_us();
    unlock();
}

esp_err_t fbx_fetch(const char *host, const char *what, const char *ref, char *buf, size_t cap,
                    char *err, size_t err_len)
{
    if (!S.enabled) { snprintf(err, err_len, "module Freebox désactivé"); return ESP_ERR_INVALID_STATE; }
    if (!s_buf) s_buf = (char *)heap_caps_malloc(BUF_CAP, MALLOC_CAP_SPIRAM);
    if (!s_buf) { snprintf(err, err_len, "mémoire"); return ESP_ERR_NO_MEM; }
    // Adresse de la page Freebox, seule source : celle d'une fiche (presence,
    // ancienne adresse) ne la remplace plus a chaque releve
    if (host && host[0] && !S.host[0]) fbx_set_host(host);
    cJSON *out = cJSON_CreateObject();
    esp_err_t ret = ESP_OK;
    if (!strcmp(what, "freebox")) {
        cJSON *c = api(M_GET, "connection/", NULL, s_buf, BUF_CAP, err, err_len);
        if (!c) { ret = ESP_FAIL; goto done; }
        cJSON *conn = cJSON_AddObjectToObject(out, "connection");
        static const char *const CK[] = { "state", "media", "type", "rate_down", "rate_up", "bandwidth_down", "bandwidth_up" };
        for (size_t i = 0; i < sizeof(CK) / sizeof(CK[0]); i++) copy_field(conn, c, CK[i]);
        cJSON_Delete(c);
        cJSON *w = api(M_GET, "wifi/config/", NULL, s_buf, BUF_CAP, err, err_len);
        if (w) {
            cJSON *wo = cJSON_AddObjectToObject(out, "wifi");
            copy_field(wo, w, "enabled");
            cJSON_Delete(w);
        }
        cJSON *s = api(M_GET, "system/", NULL, s_buf, BUF_CAP, err, err_len);
        if (s) {
            cJSON *so = cJSON_AddObjectToObject(out, "system");
            copy_field(so, s, "uptime_val");
            copy_cpu_temp(so, s);
            copy_field(so, s, "firmware_version");
            cJSON_Delete(s);
        }
        err[0] = '\0';
        cJSON *h = cJSON_AddObjectToObject(out, "home");
        cJSON_AddNumberToObject(h, "any", present_count() > 0 ? 1 : 0);
        cJSON_AddNumberToObject(h, "count", present_count());
    } else if (!strcmp(what, "host")) {
        if (!ref || !ref[0]) { snprintf(err, err_len, "hôte non précisé"); ret = ESP_ERR_INVALID_ARG; goto done; }
        char path[96];
        snprintf(path, sizeof(path), "lan/browser/pub/%s/", ref);
        cJSON *h = api(M_GET, path, NULL, s_buf, BUF_CAP, err, err_len);
        if (!h) { ret = ESP_FAIL; goto done; }
        bool active = cJSON_IsTrue(cJSON_GetObjectItem(h, "active"));
        bool reach = cJSON_IsTrue(cJSON_GetObjectItem(h, "reachable"));
        const cJSON *la = cJSON_GetObjectItem(h, "last_activity");
        double last = cJSON_IsNumber(la) ? la->valuedouble : 0;
        time_t t = time(NULL);
        // Un telephone en veille se tait : present s'il a parle il y a moins de awayMin
        bool present = active || reach || (last > 0 && t > 1600000000 && (double)t - last < S.away_min * 60.0);
        note_presence(ref, present);
        cJSON_AddNumberToObject(out, "present", present ? 1 : 0);
        cJSON_AddBoolToObject(out, "active", active);
        cJSON_AddBoolToObject(out, "reachable", reach);
        cJSON_AddNumberToObject(out, "last_activity", last);
        if (last > 0 && t > 1600000000) cJSON_AddNumberToObject(out, "minutes_since", ((double)t - last) / 60.0);
        copy_field(out, h, "primary_name");
        const cJSON *l3;
        cJSON_ArrayForEach(l3, cJSON_GetObjectItem(h, "l3connectivities")) {
            const cJSON *af = cJSON_GetObjectItem(l3, "af"), *addr = cJSON_GetObjectItem(l3, "addr");
            if (cJSON_IsString(af) && !strcmp(af->valuestring, "ipv4") && cJSON_IsString(addr)) {
                cJSON_AddStringToObject(out, "ip", addr->valuestring);
                break;
            }
        }
        cJSON_Delete(h);
    } else {
        snprintf(err, err_len, "relevé inconnu");
        ret = ESP_ERR_INVALID_ARG;
    }
done:
    if (ret == ESP_OK) {
        if (!cJSON_PrintPreallocated(out, buf, (int)cap, false)) { snprintf(err, err_len, "réponse trop grande"); ret = ESP_ERR_INVALID_SIZE; }
        else set_error("%s", "");
    } else {
        set_error("%s", err);
    }
    cJSON_Delete(out);
    return ret;
}

esp_err_t fbx_action(const char *host, const char *cmd, char *err, size_t err_len)
{
    if (!S.enabled) { snprintf(err, err_len, "module Freebox désactivé"); return ESP_ERR_INVALID_STATE; }
    if (!s_buf) s_buf = (char *)heap_caps_malloc(BUF_CAP, MALLOC_CAP_SPIRAM);
    if (!s_buf) { snprintf(err, err_len, "mémoire"); return ESP_ERR_NO_MEM; }
    // Adresse de la page Freebox, seule source : celle d'une fiche (presence,
    // ancienne adresse) ne la remplace plus a chaque releve
    if (host && host[0] && !S.host[0]) fbx_set_host(host);
    cJSON *r = NULL;
    if (!strcmp(cmd, "wifi_on") || !strcmp(cmd, "wifi_off")) {
        r = api(M_PUT, "wifi/config/", !strcmp(cmd, "wifi_on") ? "{\"enabled\":true}" : "{\"enabled\":false}",
                s_buf, BUF_CAP, err, err_len);
    } else if (!strcmp(cmd, "reboot")) {
        r = api(M_POST, "system/reboot/", NULL, s_buf, BUF_CAP, err, err_len);
    } else {
        snprintf(err, err_len, "commande Freebox inconnue : %s", cmd);
        return ESP_ERR_INVALID_ARG;
    }
    if (!r) { set_error("%s", err); ESP_LOGW(TAG, "%s : %s", cmd, err); return ESP_FAIL; }
    cJSON_Delete(r);
    ESP_LOGI(TAG, "Commande %s envoyée", cmd);
    if (!strcmp(cmd, "reboot")) { lock(); S.session[0] = '\0'; unlock(); cli_close(); }
    return ESP_OK;
}

// ----------------------------------------------------------------------------
// Autorisation et liste des hotes (operations de la page, tache ipdev)
// ----------------------------------------------------------------------------

static void authorize_start(void)
{
    char err[112] = "";
    if (!discover(err, sizeof(err))) { set_error("%s", err); lock(); strlcpy(S.auth, "error", sizeof(S.auth)); unlock(); return; }
    char body[200];
    snprintf(body, sizeof(body),
             "{\"app_id\":\"" APP_ID "\",\"app_name\":\"" APP_NAME "\",\"app_version\":\"%s\",\"device_name\":\"LiXee-Box\"}",
             esp_app_get_description()->version);
    char code[32];
    if (https_req(M_POST, "login/authorize/", body, false, s_buf, BUF_CAP) == 0) {
        set_error("Freebox injoignable en HTTPS");
        lock(); strlcpy(S.auth, "error", sizeof(S.auth)); unlock();
        return;
    }
    cJSON *r = envelope(s_buf, code, sizeof(code), err, sizeof(err));
    const cJSON *tok = cJSON_GetObjectItem(r, "app_token"), *tid = cJSON_GetObjectItem(r, "track_id");
    if (!cJSON_IsString(tok) || !cJSON_IsNumber(tid)) {
        cJSON_Delete(r);
        set_error("Demande refusée : %s", err[0] ? err : "réponse inattendue");
        lock(); strlcpy(S.auth, "error", sizeof(S.auth)); unlock();
        return;
    }
    lock();
    strlcpy(S.token, tok->valuestring, sizeof(S.token));
    S.track_id = tid->valueint;
    S.session[0] = '\0';
    strlcpy(S.auth, "pending", sizeof(S.auth));
    S.auth_deadline_us = now_us() + AUTH_WAIT_US;
    S.auth_next_us = now_us() + AUTH_POLL_US;
    S.last_error[0] = '\0';
    unlock();
    cJSON_Delete(r);
    save_config();
    ESP_LOGI(TAG, "Autorisation demandée (suivi %d) : à valider sur l'écran de la Freebox", S.track_id);
}

static void authorize_poll(void)
{
    char path[48], code[32], err[112] = "";
    snprintf(path, sizeof(path), "login/authorize/%d", S.track_id);
    if (https_req(M_GET, path, NULL, false, s_buf, BUF_CAP) == 0) return;   // nouvel essai au prochain tour
    cJSON *r = envelope(s_buf, code, sizeof(code), err, sizeof(err));
    const cJSON *st = cJSON_GetObjectItem(r, "status");
    const char *s = cJSON_IsString(st) ? st->valuestring : "unknown";
    bool done = strcmp(s, "pending") != 0;
    if (!done && now_us() > S.auth_deadline_us) { s = "timeout"; done = true; }
    if (done) {
        lock();
        strlcpy(S.auth, s, sizeof(S.auth));
        if (strcmp(s, "granted")) memset(S.token, 0, sizeof(S.token));   // jeton inutilisable
        S.session[0] = '\0';
        unlock();
        save_config();
        ESP_LOGI(TAG, "Autorisation : %s", s);
    } else {
        S.auth_next_us = now_us() + AUTH_POLL_US;
    }
    cJSON_Delete(r);
}

static void hosts_refresh(void)
{
    char *big = (char *)heap_caps_malloc(HOSTS_CAP, MALLOC_CAP_SPIRAM);
    if (!big) { set_error("mémoire"); return; }
    char err[112] = "";
    cJSON *list = api(M_GET, "lan/browser/pub/", NULL, big, HOSTS_CAP, err, sizeof(err));
    free(big);
    if (!list) { set_error("%s", err[0] ? err : "Liste des appareils indisponible"); return; }
    cJSON *out = cJSON_CreateArray();
    const cJSON *h;
    cJSON_ArrayForEach(h, list) {
        const cJSON *id = cJSON_GetObjectItem(h, "id"), *l2 = cJSON_GetObjectItem(h, "l2ident");
        if (!cJSON_IsString(id)) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", id->valuestring);
        const cJSON *mac = cJSON_GetObjectItem(l2, "id");
        if (cJSON_IsString(mac)) cJSON_AddStringToObject(o, "mac", mac->valuestring);
        copy_field(o, h, "primary_name");
        copy_field(o, h, "host_type");
        copy_field(o, h, "vendor_name");
        copy_field(o, h, "active");
        copy_field(o, h, "reachable");
        copy_field(o, h, "last_activity");
        cJSON_AddItemToArray(out, o);
    }
    cJSON_Delete(list);
    char *txt = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    lock();
    free(S.hosts_json);
    S.hosts_json = txt;
    S.hosts_at_us = now_us();
    S.last_error[0] = '\0';
    unlock();
}

void fbx_run_op(int op)
{
    if (!S.enabled) return;
    if (!s_buf) s_buf = (char *)heap_caps_malloc(BUF_CAP, MALLOC_CAP_SPIRAM);
    if (!s_buf) return;
    if (op == FBX_OP_AUTHORIZE) authorize_start();
    else if (op == FBX_OP_HOSTS) hosts_refresh();
}

void fbx_tick(void)
{
    if (S.enabled && !strcmp(S.auth, "pending") && now_us() >= S.auth_next_us && s_buf) authorize_poll();
    if (s_cli && now_us() - s_cli_used_us > IDLE_CLOSE_US) cli_close();
}

// ----------------------------------------------------------------------------
// Etat pour la page
// ----------------------------------------------------------------------------

void fbx_status_json(cJSON *out)
{
    lock();
    cJSON_AddBoolToObject(out, "enabled", S.enabled);
    cJSON_AddStringToObject(out, "host", S.host);
    cJSON_AddStringToObject(out, "auth", S.auth);
    cJSON_AddBoolToObject(out, "session", S.session[0] != '\0');
    cJSON_AddBoolToObject(out, "settings", S.settings);
    cJSON_AddNumberToObject(out, "apiVersion", S.api_major);
    cJSON_AddStringToObject(out, "deviceName", S.device_name);
    cJSON_AddStringToObject(out, "lastError", S.last_error);
    cJSON_AddNumberToObject(out, "awayMin", S.away_min);
    cJSON_AddNumberToObject(out, "hostsAge", S.hosts_json ? (double)((now_us() - S.hosts_at_us) / 1000000) : -1);
    if (!strcmp(S.auth, "pending"))
        cJSON_AddNumberToObject(out, "authLeft", (double)((S.auth_deadline_us - now_us()) / 1000000));
    unlock();
}

char *fbx_hosts_json(void)
{
    lock();
    char *s = S.hosts_json ? strdup(S.hosts_json) : NULL;
    unlock();
    return s;
}

#else  // !CONFIG_LIXEE_IP_DEVICES : module retire, fonctions vides

#include "fbx.h"
#include <string.h>
void fbx_init(void) {}
bool fbx_enabled(void) { return false; }
void fbx_set_enabled(bool) {}
esp_err_t fbx_fetch(const char *, const char *, const char *, char *, size_t, char *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t fbx_action(const char *, const char *, char *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
void fbx_tick(void) {}
void fbx_run_op(int) {}
void fbx_status_json(cJSON *) {}
char *fbx_hosts_json(void) { return NULL; }
esp_err_t fbx_set_host(const char *) { return ESP_ERR_NOT_SUPPORTED; }
void fbx_set_away_min(int) {}
void fbx_forget(void) {}
const char *fbx_host(void) { return ""; }

#endif  // CONFIG_LIXEE_IP_DEVICES
