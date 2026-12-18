// ============================================================================
// Serveur MCP - lot 3 : serveur d'autorisation OAuth 2.1 sur la box
//
// Les connecteurs de claude.ai (web, appli mobile, vocal) et de ChatGPT sont
// appeles depuis le cloud : adresse publique du tunnel et OAuth, pas de jeton
// fixe. La box est elle-meme le serveur d'autorisation (spec MCP
// "Authorization", 2025-06-18 / 2025-11-25) ; le relais n'a rien a faire.
//
//   GET  /.well-known/oauth-protected-resource[/mcp]   RFC 9728
//   GET  /.well-known/oauth-authorization-server[/..]   RFC 8414
//   GET  /.well-known/openid-configuration              (meme contenu)
//   POST /oauth/register     enregistrement dynamique du client (RFC 7591)
//   GET  /oauth/authorize    page d'autorisation (identifiants de la box)
//   POST /oauth/authorize    accord ou refus -> redirection vers le client
//   POST /oauth/token        code (PKCE S256 obligatoire) ou renouvellement
//
// Emetteur : https://<sous-domaine>.lixee-box.fr via le tunnel, http://<Host>
// en local (essais). Memes controles que /mcp (mcp_gate_check) : serveur
// actif ; via le tunnel, option "Autoriser via le tunnel" et protection HTTP.
//
// Page d'autorisation : identifiant et mot de passe de la box (protection
// HTTP), case "commandes". Ses parametres sont signes (HMAC, cle tiree au
// demarrage, 15 min) : un formulaire forge ailleurs est refuse. Le POST doit
// venir de la page elle-meme (Origin / Sec-Fetch-Site). 5 echecs de mot de
// passe : 5 min de blocage.
//
// Clients enregistres : /littlefs/mcp_clients.json (8 au plus, le plus ancien
// remplace), adresses de retour https (ou http://localhost) ; secret
// facultatif (client_secret_post / basic), garde en empreinte.
// Codes d'autorisation : en RAM, 2 minutes, usage unique.
// Acces accordes : dans la liste des jetons de la box (web_mcp.cpp), un par
// client, revocables depuis Système > Assistants IA.
// ============================================================================

#include "web_mcp.h"
#include "web_server.h"
#include "web_tunnel.h"
#include "config_manager.h"

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "mbedtls/md.h"
#include "mbedtls/base64.h"
#include "cJSON.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *TAG = "MCP_OAUTH";

#define CLIENTS_FILE      "/littlefs/mcp_clients.json"
#define CLIENTS_FILE_TMP  "/littlefs/mcp_clients.json.tmp"
#define MAX_CLIENTS       8
#define MAX_REDIRECTS     3
#define REDIRECT_LEN      200
#define CLIENT_NAME_LEN   48
#define CLIENT_ID_LEN     32
#define MAX_CODES         4
#define CODE_TTL_US       (120LL * 1000000)
#define FORM_TTL_S        (15 * 60)
#define REG_WINDOW_US     (10LL * 60 * 1000000)
#define REG_MAX           6                      // enregistrements par 10 min

static const char SCOPE_READ[]    = "mcp:read";
static const char SCOPE_CONTROL[] = "mcp:control";
static const char SCOPE_ADMIN[]   = "mcp:admin";

typedef struct {
    char     id[CLIENT_ID_LEN];
    char     name[CLIENT_NAME_LEN];
    char     redirect[MAX_REDIRECTS][REDIRECT_LEN];
    int      redirect_count;
    bool     has_secret;
    uint8_t  secret_hash[32];
    uint32_t created;
} oauth_client_t;

typedef struct {
    bool     used;
    uint8_t  hash[32];
    char     client[CLIENT_ID_LEN];
    char     redirect[REDIRECT_LEN];
    char     challenge[64];
    bool     control;
    bool     admin;
    int64_t  exp_us;
} oauth_code_t;

// Tache HTTP seule : pas de verrou. Tables en PSRAM (RAM interne comptee).
static oauth_client_t *s_cli;
static int             s_cli_count;
static oauth_code_t   *s_codes;
static uint8_t         s_form_key[32];
static int64_t         s_reg_start_us;
static int             s_reg_count;

// ----------------------------------------------------------------------------
// Aides
// ----------------------------------------------------------------------------

static uint32_t now_epoch(void)
{
    time_t t = time(NULL);
    return t > 1600000000 ? (uint32_t)t : 0;
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}

static bool ct_str_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    uint8_t d = (uint8_t)(la != lb);
    for (size_t i = 0; i < la; i++) d |= (uint8_t)a[i] ^ (uint8_t)b[i < lb ? i : 0];
    return d == 0;
}

static char *read_body(httpd_req_t *req, size_t max)
{
    int len = req->content_len;
    if (len <= 0 || (size_t)len > max) return NULL;
    char *buf = (char *)heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (char *)malloc((size_t)len + 1);
    if (!buf) return NULL;
    int got = 0, timeouts = 0;
    while (got < len) {
        int r = httpd_req_recv(req, buf + got, len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) continue;
        if (r <= 0) { free(buf); return NULL; }
        got += r;
    }
    buf[got] = '\0';
    return buf;
}

static void url_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') {
            *o++ = ' ';
        } else if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char hx[3] = { p[1], p[2], 0 };
            *o++ = (char)strtol(hx, NULL, 16);
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = '\0';
}

/** Parametre d'un formulaire ou d'une query ("a=b&c=d"), decode. false si absent ou trop long. */
static bool form_get(const char *qs, const char *key, char *out, size_t len)
{
    out[0] = '\0';
    if (!qs) return false;
    if (httpd_query_key_value(qs, key, out, len) != ESP_OK) { out[0] = '\0'; return false; }
    url_decode(out);
    return true;
}

static void url_encode_append(char *dst, size_t len, const char *s)
{
    size_t k = strlen(dst);
    static const char H[] = "0123456789ABCDEF";
    for (; *s && k + 4 < len; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[k++] = (char)c;
        } else {
            dst[k++] = '%'; dst[k++] = H[c >> 4]; dst[k++] = H[c & 15];
        }
    }
    dst[k] = '\0';
}

/** Echappement HTML (attributs et texte). */
static void html_esc(char *dst, size_t len, const char *s)
{
    size_t k = 0;
    for (; s && *s && k + 7 < len; s++) {
        const char *r = NULL;
        switch (*s) {
        case '&': r = "&amp;"; break;
        case '<': r = "&lt;"; break;
        case '>': r = "&gt;"; break;
        case '"': r = "&quot;"; break;
        case '\'': r = "&#39;"; break;
        }
        if (r) { size_t rl = strlen(r); memcpy(dst + k, r, rl); k += rl; }
        else dst[k++] = *s;
    }
    dst[k] = '\0';
}

static void b64url(const uint8_t *in, size_t n, char *out, size_t len)
{
    unsigned char b[96];
    size_t olen = 0;
    mbedtls_base64_encode(b, sizeof(b), &olen, in, n);
    size_t k = 0;
    for (size_t i = 0; i < olen && k + 1 < len; i++) {
        char c = (char)b[i];
        if (c == '=') break;
        out[k++] = c == '+' ? '-' : (c == '/' ? '_' : c);
    }
    out[k] = '\0';
}

static esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *doc)
{
    mcp_journal_status(status ? atoi(status) : 200);
    char *s = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    if (status) httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    esp_err_t e = httpd_resp_sendstr(req, s ? s : "{}");
    cJSON_free(s);
    return e;
}

static esp_err_t oauth_error(httpd_req_t *req, const char *status, const char *error, const char *desc)
{
    mcp_journal_detail("%s", error);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "error", error);
    if (desc) cJSON_AddStringToObject(r, "error_description", desc);
    return send_json(req, status, r);
}

static bool auth_required(void)
{
    const cfg_general_t *g = cfg_get_general();
    return cfg_get_settings()->enable_secure_http && g->user_http[0] && g->pass_http[0];
}

// ----------------------------------------------------------------------------
// Clients enregistres
// ----------------------------------------------------------------------------

static void clients_load(void)
{
    s_cli_count = 0;
    FILE *f = fopen(CLIENTS_FILE, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (n > 0 && n < 32768) ? (char *)heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM) : NULL;
    if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
        buf[n] = '\0';
        cJSON *doc = cJSON_Parse(buf);
        const cJSON *c;
        cJSON_ArrayForEach(c, doc) {
            if (s_cli_count >= MAX_CLIENTS) break;
            oauth_client_t *k = &s_cli[s_cli_count];
            memset(k, 0, sizeof(*k));
            const cJSON *id = cJSON_GetObjectItem(c, "id"), *nm = cJSON_GetObjectItem(c, "name");
            if (!cJSON_IsString(id)) continue;
            strlcpy(k->id, id->valuestring, sizeof(k->id));
            if (cJSON_IsString(nm)) strlcpy(k->name, nm->valuestring, sizeof(k->name));
            const cJSON *r;
            cJSON_ArrayForEach(r, cJSON_GetObjectItem(c, "redirect")) {
                if (cJSON_IsString(r) && k->redirect_count < MAX_REDIRECTS)
                    strlcpy(k->redirect[k->redirect_count++], r->valuestring, REDIRECT_LEN);
            }
            const cJSON *sh = cJSON_GetObjectItem(c, "secret"), *cr = cJSON_GetObjectItem(c, "created");
            if (cJSON_IsString(sh) && strlen(sh->valuestring) == 64) {
                for (int i = 0; i < 32; i++) {
                    char hx[3] = { sh->valuestring[2 * i], sh->valuestring[2 * i + 1], 0 };
                    k->secret_hash[i] = (uint8_t)strtoul(hx, NULL, 16);
                }
                k->has_secret = true;
            }
            if (cJSON_IsNumber(cr)) k->created = (uint32_t)cr->valuedouble;
            if (k->redirect_count) s_cli_count++;
        }
        cJSON_Delete(doc);
    }
    free(buf);
    fclose(f);
}

static void clients_save(void)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < s_cli_count; i++) {
        const oauth_client_t *k = &s_cli[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", k->id);
        cJSON_AddStringToObject(o, "name", k->name);
        cJSON *r = cJSON_AddArrayToObject(o, "redirect");
        for (int j = 0; j < k->redirect_count; j++) cJSON_AddItemToArray(r, cJSON_CreateString(k->redirect[j]));
        if (k->has_secret) {
            char hx[65];
            static const char H[] = "0123456789abcdef";
            for (int j = 0; j < 32; j++) { hx[2 * j] = H[k->secret_hash[j] >> 4]; hx[2 * j + 1] = H[k->secret_hash[j] & 15]; }
            hx[64] = '\0';
            cJSON_AddStringToObject(o, "secret", hx);
        }
        cJSON_AddNumberToObject(o, "created", k->created);
        cJSON_AddItemToArray(arr, o);
    }
    char *s = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!s) return;
    FILE *f = fopen(CLIENTS_FILE_TMP, "wb");
    bool ok = false;
    if (f) {
        size_t n = strlen(s);
        ok = fwrite(s, 1, n, f) == n;
        ok = (fclose(f) == 0) && ok;
        if (ok) { remove(CLIENTS_FILE); ok = rename(CLIENTS_FILE_TMP, CLIENTS_FILE) == 0; }
    }
    cJSON_free(s);
    if (!ok) ESP_LOGE(TAG, "Enregistrement de %s impossible", CLIENTS_FILE);
}

static oauth_client_t *client_find(const char *id)
{
    for (int i = 0; id && id[0] && i < s_cli_count; i++) if (!strcmp(s_cli[i].id, id)) return &s_cli[i];
    return NULL;
}

static bool client_has_redirect(const oauth_client_t *c, const char *uri)
{
    for (int i = 0; i < c->redirect_count; i++) if (!strcmp(c->redirect[i], uri)) return true;
    return false;
}

/** Adresse de retour admise : https, ou http vers la machine locale (client de bureau). */
static bool redirect_ok(const char *u)
{
    size_t n = strlen(u);
    if (n < 10 || n >= REDIRECT_LEN || strchr(u, '#')) return false;
    for (const char *p = u; *p; p++) if ((unsigned char)*p <= 0x20 || *p == '"' || *p == '<' || *p == '>') return false;
    if (!strncmp(u, "https://", 8)) return true;
    // http seulement vers la machine elle-meme : hote exact, suivi d'un port
    // ou du chemin ("http://localhost.evil.com", "http://localhost@evil.com" refuses)
    static const char *const LOOP[] = { "http://localhost", "http://127.0.0.1", "http://[::1]" };
    for (size_t i = 0; i < sizeof(LOOP) / sizeof(LOOP[0]); i++) {
        size_t n = strlen(LOOP[i]);
        if (strncmp(u, LOOP[i], n)) continue;
        const char *p = u + n;
        if (*p == ':') {
            p++;
            if (*p < '0' || *p > '9') return false;
            while (*p >= '0' && *p <= '9') p++;
        }
        return *p == '\0' || *p == '/';
    }
    return false;
}

/** Hote de l'adresse de retour, affiche sur la page (anti-hameconnage). */
static void redirect_host(const char *u, char *out, size_t len)
{
    const char *p = strstr(u, "://");
    p = p ? p + 3 : u;
    size_t n = strcspn(p, "/?#");
    if (n >= len) n = len - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

// ----------------------------------------------------------------------------
// Metadonnees
// ----------------------------------------------------------------------------

static esp_err_t wellknown_handler(httpd_req_t *req)
{
    mcp_journal_begin(req);
    if (!mcp_gate_check(req, false)) return ESP_OK;
    char iss[160];
    if (!mcp_issuer(req, iss, sizeof(iss))) return oauth_error(req, "503 Service Unavailable", "temporarily_unavailable", "Adresse du tunnel inconnue");
    const char *u = req->uri;
    size_t ul = strcspn(u, "?");
    char url[220];

    if (!strncmp(u, "/.well-known/oauth-protected-resource", 37)) {
        cJSON *r = cJSON_CreateObject();
        snprintf(url, sizeof(url), "%s/mcp", iss);
        cJSON_AddStringToObject(r, "resource", url);
        cJSON *as = cJSON_AddArrayToObject(r, "authorization_servers");
        cJSON_AddItemToArray(as, cJSON_CreateString(iss));
        cJSON *sc = cJSON_AddArrayToObject(r, "scopes_supported");
        cJSON_AddItemToArray(sc, cJSON_CreateString(SCOPE_READ));
        cJSON_AddItemToArray(sc, cJSON_CreateString(SCOPE_CONTROL));
        cJSON_AddItemToArray(sc, cJSON_CreateString(SCOPE_ADMIN));
        cJSON *bm = cJSON_AddArrayToObject(r, "bearer_methods_supported");
        cJSON_AddItemToArray(bm, cJSON_CreateString("header"));
        cJSON_AddStringToObject(r, "resource_name", "LiXee-Box");
        return send_json(req, NULL, r);
    }
    if (!strncmp(u, "/.well-known/oauth-authorization-server", 39) ||
        (ul == 33 && !strncmp(u, "/.well-known/openid-configuration", 33))) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddStringToObject(r, "issuer", iss);
        snprintf(url, sizeof(url), "%s/oauth/authorize", iss);
        cJSON_AddStringToObject(r, "authorization_endpoint", url);
        snprintf(url, sizeof(url), "%s/oauth/token", iss);
        cJSON_AddStringToObject(r, "token_endpoint", url);
        snprintf(url, sizeof(url), "%s/oauth/register", iss);
        cJSON_AddStringToObject(r, "registration_endpoint", url);
        static const char *const RT[] = { "code" }, *const GT[] = { "authorization_code", "refresh_token" },
                                 *const CM[] = { "S256" }, *const AM[] = { "none", "client_secret_post", "client_secret_basic" },
                                 *const SC[] = { SCOPE_READ, SCOPE_CONTROL, SCOPE_ADMIN }, *const RM[] = { "query" };
        cJSON_AddItemToObject(r, "response_types_supported", cJSON_CreateStringArray(RT, 1));
        cJSON_AddItemToObject(r, "response_modes_supported", cJSON_CreateStringArray(RM, 1));
        cJSON_AddItemToObject(r, "grant_types_supported", cJSON_CreateStringArray(GT, 2));
        cJSON_AddItemToObject(r, "code_challenge_methods_supported", cJSON_CreateStringArray(CM, 1));
        cJSON_AddItemToObject(r, "token_endpoint_auth_methods_supported", cJSON_CreateStringArray(AM, 3));
        cJSON_AddItemToObject(r, "scopes_supported", cJSON_CreateStringArray(SC, 3));
        cJSON_AddBoolToObject(r, "authorization_response_iss_parameter_supported", true);
        return send_json(req, NULL, r);
    }
    return oauth_error(req, "404 Not Found", "not_found", NULL);
}

// ----------------------------------------------------------------------------
// Enregistrement dynamique (RFC 7591)
// ----------------------------------------------------------------------------

static esp_err_t register_handler(httpd_req_t *req)
{
    int64_t now_us = esp_timer_get_time();
    if (now_us - s_reg_start_us > REG_WINDOW_US) { s_reg_start_us = now_us; s_reg_count = 0; }
    if (s_reg_count >= REG_MAX) {
        httpd_resp_set_hdr(req, "Retry-After", "600");
        return oauth_error(req, "429 Too Many Requests", "temporarily_unavailable", "Trop d'enregistrements");
    }
    char *body = read_body(req, 4096);
    cJSON *in = body ? cJSON_Parse(body) : NULL;
    free(body);
    if (!cJSON_IsObject(in)) { cJSON_Delete(in); return oauth_error(req, "400 Bad Request", "invalid_client_metadata", "JSON attendu"); }

    oauth_client_t c = {};
    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItem(in, "redirect_uris")) {
        if (!cJSON_IsString(r) || !redirect_ok(r->valuestring) || c.redirect_count >= MAX_REDIRECTS) {
            cJSON_Delete(in);
            return oauth_error(req, "400 Bad Request", "invalid_redirect_uri",
                               "Adresses de retour : https (ou http://localhost), 3 au plus");
        }
        strlcpy(c.redirect[c.redirect_count++], r->valuestring, REDIRECT_LEN);
    }
    if (!c.redirect_count) { cJSON_Delete(in); return oauth_error(req, "400 Bad Request", "invalid_redirect_uri", "redirect_uris requis"); }
    const cJSON *nm = cJSON_GetObjectItem(in, "client_name");
    strlcpy(c.name, cJSON_IsString(nm) && nm->valuestring[0] ? nm->valuestring : "Client MCP", sizeof(c.name));
    for (char *p = c.name; *p; p++) if ((unsigned char)*p < 0x20) *p = ' ';
    const cJSON *am = cJSON_GetObjectItem(in, "token_endpoint_auth_method");
    const char *method = cJSON_IsString(am) ? am->valuestring : "none";
    if (strcmp(method, "none") && strcmp(method, "client_secret_post") && strcmp(method, "client_secret_basic")) {
        cJSON_Delete(in);
        return oauth_error(req, "400 Bad Request", "invalid_client_metadata", "token_endpoint_auth_method non pris en charge");
    }

    char id[CLIENT_ID_LEN], secret[MCP_TOKEN_STR_LEN] = "";
    mcp_random_token("lxc_", id, sizeof(id));
    strlcpy(c.id, id, sizeof(c.id));
    c.created = now_epoch();
    if (strcmp(method, "none")) {
        mcp_random_token("lxs_", secret, sizeof(secret));
        mcp_sha256(secret, strlen(secret), c.secret_hash);
        c.has_secret = true;
    }

    // Plein : le plus ancien client SANS acces accorde laisse la place. Un
    // client qui a un acces n'est jamais evince : sinon quelques
    // enregistrements anonymes casseraient les connecteurs (renouvellement refuse)
    if (s_cli_count >= MAX_CLIENTS) {
        int old = -1;
        for (int i = 0; i < s_cli_count; i++) {
            if (mcp_client_has_grant(s_cli[i].id)) continue;
            if (old < 0 || s_cli[i].created < s_cli[old].created) old = i;
        }
        if (old < 0) {
            cJSON_Delete(in);
            httpd_resp_set_hdr(req, "Retry-After", "600");
            return oauth_error(req, "429 Too Many Requests", "temporarily_unavailable",
                               "Trop d'applications : retirez un accès dans la page Assistants IA");
        }
        ESP_LOGI(TAG, "Client %s (%s) remplace", s_cli[old].id, s_cli[old].name);
        memmove(&s_cli[old], &s_cli[old + 1], sizeof(s_cli[0]) * (size_t)(s_cli_count - old - 1));
        s_cli_count--;
    }
    s_cli[s_cli_count++] = c;
    s_reg_count++;
    clients_save();
    mcp_journal_detail("client enregistré : %.32s (%s)", c.name, method);
    ESP_LOGI(TAG, "Client enregistre : %s (%s, %s)", c.name, c.id, method);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "client_id", c.id);
    cJSON_AddNumberToObject(out, "client_id_issued_at", c.created);
    if (c.has_secret) {
        cJSON_AddStringToObject(out, "client_secret", secret);
        cJSON_AddNumberToObject(out, "client_secret_expires_at", 0);
    }
    cJSON_AddStringToObject(out, "client_name", c.name);
    cJSON *ru = cJSON_AddArrayToObject(out, "redirect_uris");
    for (int i = 0; i < c.redirect_count; i++) cJSON_AddItemToArray(ru, cJSON_CreateString(c.redirect[i]));
    static const char *const GT[] = { "authorization_code", "refresh_token" }, *const RT[] = { "code" };
    cJSON_AddItemToObject(out, "grant_types", cJSON_CreateStringArray(GT, 2));
    cJSON_AddItemToObject(out, "response_types", cJSON_CreateStringArray(RT, 1));
    cJSON_AddStringToObject(out, "token_endpoint_auth_method", method);
    cJSON_AddStringToObject(out, "scope", "mcp:read mcp:control mcp:admin");
    cJSON_Delete(in);
    memset(secret, 0, sizeof(secret));
    return send_json(req, "201 Created", out);
}

// ----------------------------------------------------------------------------
// Page d'autorisation
// ----------------------------------------------------------------------------

typedef struct {
    char client_id[CLIENT_ID_LEN];
    char redirect[REDIRECT_LEN];
    char state[256];
    char challenge[64];
    char scope[96];
    char ts[16];
    char sig[48];
} authz_params_t;

static void form_sig(const authz_params_t *p, char *out, size_t len)
{
    char msg[REDIRECT_LEN + 512];
    snprintf(msg, sizeof(msg), "%s\n%s\n%s\n%s\n%s\n%s", p->client_id, p->redirect, p->state,
             p->challenge, p->scope, p->ts);
    uint8_t mac[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), s_form_key, sizeof(s_form_key),
                    (const unsigned char *)msg, strlen(msg), mac);
    b64url(mac, sizeof(mac), out, len);
}

/** Redirection vers le client (erreur ou code). */
static esp_err_t redirect_client(httpd_req_t *req, const char *uri, const char *code, const char *error,
                                 const char *state)
{
    static char loc[REDIRECT_LEN + 512];       // tache HTTP seule ; vit jusqu'a l'envoi
    strlcpy(loc, uri, sizeof(loc));
    strlcat(loc, strchr(uri, '?') ? "&" : "?", sizeof(loc));
    if (code) { strlcat(loc, "code=", sizeof(loc)); url_encode_append(loc, sizeof(loc), code); }
    else { strlcat(loc, "error=", sizeof(loc)); url_encode_append(loc, sizeof(loc), error); }
    if (state && state[0]) { strlcat(loc, "&state=", sizeof(loc)); url_encode_append(loc, sizeof(loc), state); }
    char iss[160];
    if (mcp_issuer(req, iss, sizeof(iss))) { strlcat(loc, "&iss=", sizeof(loc)); url_encode_append(loc, sizeof(loc), iss); }
    char host[64];
    redirect_host(uri, host, sizeof(host));
    mcp_journal_detail("%s -> %.40s", code ? "code envoyé" : error, host);
    mcp_journal_status(302);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static void page_headers(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "frame-ancestors 'none'");
    // same-origin et non no-referrer : avec no-referrer, le navigateur envoie
    // "Origin: null" au POST du formulaire, refuse par le controle d'origine
    httpd_resp_set_hdr(req, "Referrer-Policy", "same-origin");
}

/** Page d'erreur sans redirection (client ou adresse de retour inconnus : rien de sur ou renvoyer). */
static esp_err_t error_page(httpd_req_t *req, const char *status, const char *msg)
{
    mcp_journal_detail("page d'erreur : %.50s", msg);
    mcp_journal_status(atoi(status));
    page_headers(req);
    httpd_resp_set_status(req, status);
    char m[256];
    html_esc(m, sizeof(m), msg);
    char html[1536];
    snprintf(html, sizeof(html),
             "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width, initial-scale=1'>"
             "<script>(function(){var p='auto';try{p=localStorage.getItem('lxTheme')||'auto'}catch(e){}var d=p==='dark'||(p==='auto'&&window.matchMedia&&matchMedia('(prefers-color-scheme: dark)').matches);document.documentElement.setAttribute('data-bs-theme',d?'dark':'light')})()</script>"
             "<title>LiXee-Box</title><link href='/css/bootstrap.min.css' rel='stylesheet'></head>"
             "<body class='bg-body-tertiary'><div class='container py-5' style='max-width:480px'>"
             "<div class='alert alert-danger'><b>Autorisation impossible</b><br>%s</div></div></body></html>", m);
    return httpd_resp_sendstr(req, html);
}

/** Champs de la page, echappes (en PSRAM : la pile de la tache HTTP est de 8 Ko). */
typedef struct {
    char name[CLIENT_NAME_LEN * 6], host[REDIRECT_LEN], host_e[REDIRECT_LEN * 6];
    char cid[CLIENT_ID_LEN * 6], red[REDIRECT_LEN * 6], st[256 * 6], ch[64 * 6], sc[96 * 6], err[256];
    char user[160];
} consent_esc_t;

static esp_err_t consent_page(httpd_req_t *req, const authz_params_t *p, const oauth_client_t *c, const char *error)
{
    mcp_journal_detail("page d'autorisation : %.32s%s%.30s", c->name, error ? " ; " : "", error ? error : "");
    mcp_journal_status(200);
    page_headers(req);
    size_t cap = 10240;
    char *html = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    consent_esc_t *x = (consent_esc_t *)heap_caps_malloc(sizeof(consent_esc_t), MALLOC_CAP_SPIRAM);
    if (!html || !x) {
        free(html);
        free(x);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Memoire");
    }
    html_esc(x->name, sizeof(x->name), c->name);
    redirect_host(p->redirect, x->host, sizeof(x->host));
    html_esc(x->host_e, sizeof(x->host_e), x->host);
    html_esc(x->cid, sizeof(x->cid), p->client_id);
    html_esc(x->red, sizeof(x->red), p->redirect);
    html_esc(x->st, sizeof(x->st), p->state);
    html_esc(x->ch, sizeof(x->ch), p->challenge);
    html_esc(x->sc, sizeof(x->sc), p->scope);
    html_esc(x->err, sizeof(x->err), error ? error : "");
    bool want_control = strstr(p->scope, SCOPE_CONTROL) != NULL;
    // "Avance" jamais pre-coche : le scope vient du lien de l'application,
    // qu'un tiers peut fabriquer (hameconnage). L'utilisateur le coche lui-meme.
    bool login = auth_required();
    const cfg_general_t *g = cfg_get_general();
    // Identifiant jamais pre-rempli : la page est accessible sans compte
    (void)g;
    x->user[0] = '\0';

    int n = snprintf(html, cap,
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'>"
        "<title>LiXee-Box - Autorisation</title>"
        "<script>(function(){var p='auto';try{p=localStorage.getItem('lxTheme')||'auto'}catch(e){}var d=p==='dark'||(p==='auto'&&window.matchMedia&&matchMedia('(prefers-color-scheme: dark)').matches);document.documentElement.setAttribute('data-bs-theme',d?'dark':'light')})()</script>"
        "<link href='/css/bootstrap.min.css' rel='stylesheet'>"
        "<style>body{background:#f7f9fc;min-height:100vh;display:flex;align-items:center;justify-content:center}"
        "[data-bs-theme=dark] body{background:#16191d}.lg-d{display:none}[data-bs-theme=dark] .lg-l{display:none}[data-bs-theme=dark] .lg-d{display:inline}"
        ".c{width:100%%;max-width:440px;border-radius:1rem;box-shadow:0 4px 24px rgba(0,0,0,.1)}</style></head><body>"
        "<div class='card c m-3'><div class='card-body p-4'>"
        "<div class='text-center mb-3'><img class='lg-l' src='/img/logo.png' alt='' style='height:44px' onerror=\"this.style.display='none'\">"
        "<img class='lg-d' src='/img/logo_dark.png' alt='' style='height:44px' onerror=\"this.style.display='none'\"></div>"
        "<h5 class='text-center mb-3'>Autoriser l'accès à votre LiXee-Box</h5>"
        "<p><b>%s</b> demande à accéder à votre box.</p>"
        "<p class='small text-muted'>Après votre réponse, vous serez renvoyé vers <b>%s</b>. "
        "Si vous n'êtes pas à l'origine de cette demande, refusez.</p>"
        "%s%s%s"
        "<form method='post' action='/oauth/authorize' autocomplete='off'>"
        "<input type='hidden' name='client_id' value='%s'><input type='hidden' name='redirect_uri' value='%s'>"
        "<input type='hidden' name='state' value='%s'><input type='hidden' name='code_challenge' value='%s'>"
        "<input type='hidden' name='scope' value='%s'><input type='hidden' name='ts' value='%s'>"
        "<input type='hidden' name='sig' value='%s'>"
        "<div class='form-check mb-1'><input class='form-check-input' type='checkbox' checked disabled id='r'>"
        "<label class='form-check-label' for='r'>Lire les appareils, l'énergie, le chauffage, les règles</label></div>"
        "<div class='form-check mb-1'><input class='form-check-input' type='checkbox' name='control' value='1' id='w'%s>"
        "<label class='form-check-label' for='w'>Commander : allumer, éteindre, volets, groupes d'actions, chauffage</label></div>"
        "<div class='form-check mb-3'><input class='form-check-input' type='checkbox' name='admin' value='1' id='a'%s "
        "onchange=\"if(this.checked)document.getElementById('w').checked=true\">"
        "<label class='form-check-label' for='a'>Avancé : créer, modifier ou supprimer des règles et des groupes d'actions, requêtes Zigbee</label></div>",
        x->name, x->host_e,
        error ? "<div class='alert alert-danger py-2 small'>" : "", x->err, error ? "</div>" : "",
        x->cid, x->red, x->st, x->ch, x->sc, p->ts, p->sig, want_control ? " checked" : "", "");
    if (n > 0 && (size_t)n < cap && login) {
        n += snprintf(html + n, cap - n,
            "<div class='mb-2'><label class='form-label small' for='u'>Identifiant de la box</label>"
            "<input class='form-control' type='text' name='username' id='u' value='%s' autocapitalize='none'></div>"
            "<div class='mb-3'><label class='form-label small' for='p'>Mot de passe</label>"
            "<input class='form-control' type='password' name='password' id='p' autofocus></div>", x->user);
    }
    if (n > 0 && (size_t)n < cap) {
        n += snprintf(html + n, cap - n,
            "<div class='d-flex gap-2'>"
            "<button class='btn btn-outline-secondary flex-fill' type='submit' name='action' value='deny'>Refuser</button>"
            "<button class='btn btn-warning flex-fill' type='submit' name='action' value='allow'>Autoriser</button></div>"
            "<p class='small text-muted mt-3 mb-0'>L'accès se retire à tout moment dans Système &gt; Assistants IA.</p>"
            "</form></div></div></body></html>");
    }
    esp_err_t e = (n > 0 && (size_t)n < cap) ? httpd_resp_send(req, html, n)
                                             : httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Page");
    free(html);
    free(x);
    return e;
}

static esp_err_t authorize_get(httpd_req_t *req)
{
    if (!mcp_gate_check(req, false)) return ESP_OK;          // navigation depuis le site du client
    char *qs = NULL;
    size_t ql = httpd_req_get_url_query_len(req);
    if (ql) {
        qs = (char *)heap_caps_malloc(ql + 1, MALLOC_CAP_SPIRAM);
        if (qs && httpd_req_get_url_query_str(req, qs, ql + 1) != ESP_OK) { free(qs); qs = NULL; }
    }
    authz_params_t p = {};
    char rt[16], method[16];
    form_get(qs, "response_type", rt, sizeof(rt));
    form_get(qs, "client_id", p.client_id, sizeof(p.client_id));
    form_get(qs, "redirect_uri", p.redirect, sizeof(p.redirect));
    bool state_ok = form_get(qs, "state", p.state, sizeof(p.state)) || !strstr(qs ? qs : "", "state=");
    form_get(qs, "code_challenge", p.challenge, sizeof(p.challenge));
    form_get(qs, "code_challenge_method", method, sizeof(method));
    form_get(qs, "scope", p.scope, sizeof(p.scope));
    free(qs);

    const oauth_client_t *c = client_find(p.client_id);
    if (!c) return error_page(req, "400 Bad Request", "Application inconnue de la box : relancez la connexion depuis l'assistant.");
    if (!p.redirect[0] && c->redirect_count == 1) strlcpy(p.redirect, c->redirect[0], sizeof(p.redirect));
    if (!client_has_redirect(c, p.redirect)) return error_page(req, "400 Bad Request", "Adresse de retour non enregistrée pour cette application.");
    if (!state_ok) return error_page(req, "400 Bad Request", "Paramètre state trop long.");
    if (strcmp(rt, "code")) return redirect_client(req, p.redirect, NULL, "unsupported_response_type", p.state);
    if (strlen(p.challenge) < 43 || strcmp(method, "S256"))
        return redirect_client(req, p.redirect, NULL, "invalid_request", p.state);      // PKCE S256 obligatoire

    snprintf(p.ts, sizeof(p.ts), "%lld", (long long)(esp_timer_get_time() / 1000000));
    form_sig(&p, p.sig, sizeof(p.sig));
    return consent_page(req, &p, c, NULL);
}

static esp_err_t authorize_post(httpd_req_t *req)
{
    if (!mcp_gate_check(req, true)) return ESP_OK;           // formulaire de la page elle-meme
    char *body = read_body(req, 4096);
    if (!body) return error_page(req, "400 Bad Request", "Formulaire invalide.");
    authz_params_t p = {};
    // Valeurs lues encodees (%XX) avant decodage : 3 octets par caractere au
    // plus (identifiants de 50 caracteres)
    char action[8], control[4], admin[4], user[160], pass[160];
    form_get(body, "client_id", p.client_id, sizeof(p.client_id));
    form_get(body, "redirect_uri", p.redirect, sizeof(p.redirect));
    form_get(body, "state", p.state, sizeof(p.state));
    form_get(body, "code_challenge", p.challenge, sizeof(p.challenge));
    form_get(body, "scope", p.scope, sizeof(p.scope));
    form_get(body, "ts", p.ts, sizeof(p.ts));
    char sig[48];
    form_get(body, "sig", sig, sizeof(sig));
    form_get(body, "action", action, sizeof(action));
    form_get(body, "control", control, sizeof(control));
    form_get(body, "admin", admin, sizeof(admin));
    form_get(body, "username", user, sizeof(user));
    form_get(body, "password", pass, sizeof(pass));
    memset(body, 0, strlen(body));
    free(body);

    // Parametres signes par authorize_get, depuis moins de 15 min
    form_sig(&p, p.sig, sizeof(p.sig));
    long long ts = atoll(p.ts), now_s = esp_timer_get_time() / 1000000;
    if (!sig[0] || !ct_str_equal(sig, p.sig) || ts <= 0 || now_s - ts > FORM_TTL_S || now_s < ts) {
        memset(pass, 0, sizeof(pass));
        return error_page(req, "400 Bad Request", "Page expirée : relancez la connexion depuis l'assistant.");
    }
    const oauth_client_t *c = client_find(p.client_id);
    if (!c || !client_has_redirect(c, p.redirect)) {
        memset(pass, 0, sizeof(pass));
        return error_page(req, "400 Bad Request", "Application inconnue de la box.");
    }
    if (strcmp(action, "allow")) {
        memset(pass, 0, sizeof(pass));
        ESP_LOGI(TAG, "Acces refuse par l'utilisateur pour %s", c->name);
        return redirect_client(req, p.redirect, NULL, "access_denied", p.state);
    }

    if (auth_required()) {
        // Memes essais que la page de connexion (/login), local et tunnel a
        // part : un attaquant n'a pas deux reserves d'essais
        uint32_t wait = web_login_wait_s(req);
        if (wait) {
            memset(pass, 0, sizeof(pass));
            char m[96];
            snprintf(m, sizeof(m), "Trop d'essais : réessayez dans %u s.", (unsigned)wait);
            return consent_page(req, &p, c, m);
        }
        const cfg_general_t *g = cfg_get_general();
        bool ok = ct_str_equal(user, g->user_http) & ct_str_equal(pass, g->pass_http);
        bool old = !ok && web_server_is_old_credentials(user, pass);
        memset(pass, 0, sizeof(pass));
        if (old) {
            // Ancien mot de passe : refuse sans freiner les autres (voir web_server.h)
            ESP_LOGW(TAG, "Autorisation : ancien mot de passe (%s)", web_tunnel_req_is_tunnel(req) ? "tunnel" : "local");
            return consent_page(req, &p, c, "Ce mot de passe a été changé : saisissez le nouveau.");
        }
        if (!ok) {
            web_login_failed(req);
            ESP_LOGW(TAG, "Autorisation : identifiants invalides (%s)", web_tunnel_req_is_tunnel(req) ? "tunnel" : "local");
            return consent_page(req, &p, c, "Identifiant ou mot de passe incorrect.");
        }
        web_login_succeeded(req);
    }

    // Code a usage unique, 2 minutes
    int slot = 0;
    for (int i = 0; i < MAX_CODES; i++) {
        if (!s_codes[i].used || s_codes[i].exp_us < esp_timer_get_time()) { slot = i; break; }
        if (s_codes[i].exp_us < s_codes[slot].exp_us) slot = i;
    }
    oauth_code_t *k = &s_codes[slot];
    memset(k, 0, sizeof(*k));
    char code[MCP_TOKEN_STR_LEN];
    mcp_random_token("lxk_", code, sizeof(code));
    mcp_sha256(code, strlen(code), k->hash);
    strlcpy(k->client, c->id, sizeof(k->client));
    strlcpy(k->redirect, p.redirect, sizeof(k->redirect));
    strlcpy(k->challenge, p.challenge, sizeof(k->challenge));
    k->admin = admin[0] == '1';
    k->control = k->admin || control[0] == '1';
    k->exp_us = esp_timer_get_time() + CODE_TTL_US;
    k->used = true;
    ESP_LOGI(TAG, "Code d'autorisation emis pour %s (%s)", c->name,
             k->admin ? "lecture, commande et avance" : k->control ? "lecture et commande" : "lecture");
    esp_err_t e = redirect_client(req, p.redirect, code, NULL, p.state);
    memset(code, 0, sizeof(code));
    return e;
}

// ----------------------------------------------------------------------------
// Jetons
// ----------------------------------------------------------------------------

static esp_err_t token_response(httpd_req_t *req, const char *access, const char *refresh, bool control, bool admin)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "access_token", access);
    cJSON_AddStringToObject(r, "token_type", "Bearer");
    cJSON_AddNumberToObject(r, "expires_in", MCP_ACCESS_TTL_S);
    cJSON_AddStringToObject(r, "refresh_token", refresh);
    cJSON_AddStringToObject(r, "scope", admin ? "mcp:read mcp:control mcp:admin" : control ? "mcp:read mcp:control" : "mcp:read");
    return send_json(req, NULL, r);
}

static esp_err_t token_handler(httpd_req_t *req)
{
    char *body = read_body(req, 4096);
    if (!body) return oauth_error(req, "400 Bad Request", "invalid_request", "Corps attendu");
    char grant[32], client_id[CLIENT_ID_LEN], secret[MCP_TOKEN_STR_LEN];
    form_get(body, "grant_type", grant, sizeof(grant));
    form_get(body, "client_id", client_id, sizeof(client_id));
    form_get(body, "client_secret", secret, sizeof(secret));

    // client_secret_basic : Authorization: Basic base64(id:secret)
    char hdr[160];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK && !strncasecmp(hdr, "Basic ", 6)) {
        unsigned char dec[128];
        size_t dl = 0;
        if (mbedtls_base64_decode(dec, sizeof(dec) - 1, &dl, (const unsigned char *)hdr + 6, strlen(hdr + 6)) == 0) {
            dec[dl] = '\0';
            char *colon = strchr((char *)dec, ':');
            if (colon) {
                *colon = '\0';
                strlcpy(client_id, (char *)dec, sizeof(client_id));
                strlcpy(secret, colon + 1, sizeof(secret));
                url_decode(client_id);
                url_decode(secret);
            }
            memset(dec, 0, sizeof(dec));
        }
    }

    const oauth_client_t *c = client_find(client_id);
    bool client_ok = c != NULL;
    if (c && c->has_secret) {
        uint8_t h[32];
        mcp_sha256(secret, strlen(secret), h);
        client_ok = secret[0] && ct_equal(h, c->secret_hash, 32);
    }
    memset(secret, 0, sizeof(secret));
    mcp_journal_detail("%.20s, client %.30s", grant, c ? c->name : "inconnu");
    if (!client_ok) {
        free(body);
        ESP_LOGW(TAG, "Jeton : client inconnu ou secret invalide");
        return oauth_error(req, "401 Unauthorized", "invalid_client", NULL);
    }

    char access[MCP_TOKEN_STR_LEN], refresh[MCP_TOKEN_STR_LEN];
    esp_err_t e;
    if (!strcmp(grant, "authorization_code")) {
        char code[MCP_TOKEN_STR_LEN], redirect[REDIRECT_LEN], verifier[160];
        form_get(body, "code", code, sizeof(code));
        form_get(body, "redirect_uri", redirect, sizeof(redirect));
        form_get(body, "code_verifier", verifier, sizeof(verifier));
        free(body);
        uint8_t h[32];
        mcp_sha256(code, strlen(code), h);
        oauth_code_t *k = NULL;
        for (int i = 0; i < MAX_CODES; i++) if (s_codes[i].used && ct_equal(h, s_codes[i].hash, 32)) k = &s_codes[i];
        if (!k || k->exp_us < esp_timer_get_time() || strcmp(k->client, c->id) ||
            (redirect[0] && strcmp(redirect, k->redirect))) {
            if (k) memset(k, 0, sizeof(*k));
            return oauth_error(req, "400 Bad Request", "invalid_grant", "Code invalide ou expiré");
        }
        // PKCE : BASE64URL(SHA256(code_verifier)) == code_challenge
        uint8_t vh[32];
        char calc[64];
        size_t vl = strlen(verifier);
        mcp_sha256(verifier, vl, vh);
        b64url(vh, sizeof(vh), calc, sizeof(calc));
        bool pkce = vl >= 43 && vl <= 128 && ct_str_equal(calc, k->challenge);
        bool control = k->control, admin = k->admin;
        memset(k, 0, sizeof(*k));                            // usage unique, meme en cas d'echec
        if (!pkce) return oauth_error(req, "400 Bad Request", "invalid_grant", "code_verifier invalide");
        int gi = mcp_grant_issue(c->id, c->name, control, admin, access, refresh, sizeof(access));
        if (gi == MCP_GRANT_NO_TIME)
            return oauth_error(req, "503 Service Unavailable", "temporarily_unavailable",
                               "Heure de la box pas encore à jour : réessayez dans une minute");
        if (gi != 0)
            return oauth_error(req, "400 Bad Request", "invalid_grant",
                               "Liste des accès pleine : en révoquer un dans Système > Assistants IA");
        e = token_response(req, access, refresh, control, admin);
    } else if (!strcmp(grant, "refresh_token")) {
        char rt[MCP_TOKEN_STR_LEN];
        form_get(body, "refresh_token", rt, sizeof(rt));
        free(body);
        bool control = false, admin = false;
        int gr = mcp_grant_refresh(c->id, rt, access, refresh, sizeof(access), &control, &admin);
        if (gr != 0) {
            memset(rt, 0, sizeof(rt));
            if (gr == MCP_GRANT_NO_TIME)
                return oauth_error(req, "503 Service Unavailable", "temporarily_unavailable",
                                   "Heure de la box pas encore à jour : réessayez dans une minute");
            return oauth_error(req, "400 Bad Request", "invalid_grant", "Jeton de renouvellement invalide ou révoqué");
        }
        memset(rt, 0, sizeof(rt));
        e = token_response(req, access, refresh, control, admin);
    } else {
        free(body);
        return oauth_error(req, "400 Bad Request", "unsupported_grant_type", NULL);
    }
    memset(access, 0, sizeof(access));
    memset(refresh, 0, sizeof(refresh));
    return e;
}

// ----------------------------------------------------------------------------
// Aiguillage et enregistrement
// ----------------------------------------------------------------------------

static esp_err_t oauth_get_handler(httpd_req_t *req)
{
    mcp_journal_begin(req);
    size_t n = strcspn(req->uri, "?");
    if (n == 16 && !strncmp(req->uri, "/oauth/authorize", 16)) return authorize_get(req);
    return oauth_error(req, "404 Not Found", "not_found", NULL);
}

static esp_err_t oauth_post_handler(httpd_req_t *req)
{
    mcp_journal_begin(req);
    size_t n = strcspn(req->uri, "?");
    if (n == 16 && !strncmp(req->uri, "/oauth/authorize", 16)) return authorize_post(req);
    // Jetons et enregistrement : appels du serveur du client (ou d'une page
    // MCP Inspector), proteges par le code + PKCE ou le jeton de
    // renouvellement, sans identifiant ambiant : pas de controle d'origine
    if (!mcp_gate_check(req, false)) return ESP_OK;
    if (n == 12 && !strncmp(req->uri, "/oauth/token", 12)) return token_handler(req);
    if (n == 15 && !strncmp(req->uri, "/oauth/register", 15)) return register_handler(req);
    return oauth_error(req, "404 Not Found", "not_found", NULL);
}

void web_mcp_oauth_register(httpd_handle_t server)
{
    s_cli = (oauth_client_t *)heap_caps_calloc(MAX_CLIENTS, sizeof(oauth_client_t), MALLOC_CAP_SPIRAM);
    s_codes = (oauth_code_t *)heap_caps_calloc(MAX_CODES, sizeof(oauth_code_t), MALLOC_CAP_SPIRAM);
    if (!s_cli || !s_codes) {
        ESP_LOGE(TAG, "Memoire insuffisante : OAuth desactive");
        return;
    }
    esp_fill_random(s_form_key, sizeof(s_form_key));
    clients_load();
    ESP_LOGI(TAG, "OAuth : %d client(s) enregistre(s)", s_cli_count);

    httpd_uri_t u = {};
    u.uri = "/.well-known/*"; u.method = HTTP_GET;  u.handler = wellknown_handler;
    web_server_register_public(server, &u);
    u.uri = "/oauth/*";       u.method = HTTP_GET;  u.handler = oauth_get_handler;
    web_server_register_public(server, &u);
    u.uri = "/oauth/*";       u.method = HTTP_POST; u.handler = oauth_post_handler;
    web_server_register_public(server, &u);
}
