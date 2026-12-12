// ============================================================================
// Web Server - Serveur HTTP pour configuration et monitoring
// Sert les fichiers statiques depuis LittleFS + API REST
// ============================================================================

#include "web_server.h"
#include "web_api.h"
#include "web_tunnel.h"
#include "web_mcp.h"
#include "tunnel.h"
#include "config_manager.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_vfs.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <ctype.h>
#include <strings.h>
#include <string.h>
#include <sys/stat.h>
#include <stdlib.h>

static const char *TAG = "WEB_SRV";

static httpd_handle_t s_server = NULL;

// ============================================================================
// Authentification HTTP (Basic)
//
// Avant ce bloc, les champs user_http / pass_http / enable_secure_http etaient
// saisis dans l'interface, persistes et modifiables par l'API, mais lus par
// AUCUN code : activer "Securite HTTP" ne protegeait rien. Tous les endpoints
// etaient anonymes, y compris ceux qui rendent le mot de passe du broker MQTT,
// redemarrent l'appareil ou reecrivent les identifiants WiFi.
//
// Le controle est pose par web_server_register_uri() : le handler reel voyage
// dans user_ctx et un trampoline commun l'appelle seulement apres validation.
// Aucun endpoint ne peut etre oublie sans contourner cette fonction.
//
// Limite assumee : Basic transmet les identifiants en base64, donc en clair
// sur le reseau local, faute de TLS sur ce serveur. Cela protege contre
// l'acces trivial, pas contre un attaquant capable d'ecouter le trafic.
// ============================================================================

typedef esp_err_t (*web_handler_fn)(httpd_req_t *);

/** Comparaison a temps constant, pour ne pas fuir le prefixe correct. */
static bool const_time_equals(const char *a, const char *b)
{
    size_t la = strlen(a);
    if (la != strlen(b)) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < la; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}

/**
 * Valide l'en-tete Authorization contre les identifiants configures.
 *
 * On encode l'attendu et on le compare a ce qui arrive, plutot que de decoder
 * l'entree : aucun decodeur base64 n'est expose a une donnee hostile, et le
 * dimensionnement reste trivialement sur.
 */
static bool basic_auth_ok(httpd_req_t *req, const char *user, const char *pass)
{
    size_t hlen = httpd_req_get_hdr_value_len(req, "Authorization");
    if (hlen == 0 || hlen >= 256) return false;

    char hdr[264];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) {
        return false;
    }
    if (strncmp(hdr, "Basic ", 6) != 0) return false;

    // user_http[50] + ':' + pass_http[50] tient dans 104 octets
    char plain[104];
    int n = snprintf(plain, sizeof(plain), "%s:%s", user, pass);
    if (n < 0 || n >= (int)sizeof(plain)) return false;

    char b64[144];
    size_t olen = 0;
    int rc = mbedtls_base64_encode((unsigned char *)b64, sizeof(b64) - 1, &olen,
                                   (const unsigned char *)plain, (size_t)n);
    memset(plain, 0, sizeof(plain));   // ne pas laisser le secret sur la pile
    if (rc != 0) return false;
    b64[olen] = '\0';

    bool ok = const_time_equals(hdr + 6, b64);
    memset(b64, 0, sizeof(b64));
    return ok;
}

// ============================================================================
// Anciens identifiants, 24 h apres un changement (voir web_server.h)
//
// Apres un changement de mot de passe, les sessions des autres clients sont
// fermees et ceux qui gardent l'ancien mot de passe se reconnectent en boucle.
// Par le tunnel, leurs echecs alimentaient le frein commun (jusqu'a 10 min
// d'attente) et bloquaient aussi le proprietaire, bon mot de passe compris.
// Ces essais-la ne comptent plus : seul l'ancien couple exact est exempte,
// toute autre tentative reste freinee. On garde une empreinte salee de
// "user:pass" en base 64 (la forme de l'en-tete Basic, compare sans decoder
// l'entree), en RAM : un redemarrage l'oublie et remet aussi les freins a zero.
// ============================================================================

#define OLD_CREDS_US  (24LL * 3600 * 1000000)
static uint8_t s_old_salt[16];
static uint8_t s_old_hash[32];
static int64_t s_old_until_us;   // 0 : aucun

static void old_hash(const char *b64, size_t n, uint8_t out[32])
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, s_old_salt, sizeof(s_old_salt));
    mbedtls_sha256_update(&c, (const unsigned char *)b64, n);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
}

/** "user:pass" en base 64, comme l'en-tete Basic. false si trop long. */
static bool creds_b64(const char *user, const char *pass, char *b64, size_t cap, size_t *olen)
{
    char plain[160];
    int n = snprintf(plain, sizeof(plain), "%s:%s", user, pass);
    bool ok = n > 0 && n < (int)sizeof(plain) &&
              mbedtls_base64_encode((unsigned char *)b64, cap - 1, olen,
                                    (const unsigned char *)plain, (size_t)n) == 0;
    memset(plain, 0, sizeof(plain));
    if (ok) b64[*olen] = '\0';
    return ok;
}

static bool old_b64_match(const char *b64, size_t n)
{
    if (!s_old_until_us || esp_timer_get_time() > s_old_until_us) return false;
    uint8_t h[32];
    old_hash(b64, n, h);
    uint8_t d = 0;
    for (size_t i = 0; i < sizeof(h); i++) d |= (uint8_t)(h[i] ^ s_old_hash[i]);
    memset(h, 0, sizeof(h));
    return d == 0;
}

void web_server_note_old_credentials(const char *user, const char *pass)
{
    char b64[224];
    size_t olen = 0;
    s_old_until_us = 0;
    if (!user || !pass || !pass[0] || !creds_b64(user, pass, b64, sizeof(b64), &olen)) return;
    esp_fill_random(s_old_salt, sizeof(s_old_salt));
    old_hash(b64, olen, s_old_hash);
    memset(b64, 0, sizeof(b64));
    s_old_until_us = esp_timer_get_time() + OLD_CREDS_US;
}

bool web_server_is_old_credentials(const char *user, const char *pass)
{
    if (!s_old_until_us || !user || !pass) return false;
    char b64[224];
    size_t olen = 0;
    bool r = creds_b64(user, pass, b64, sizeof(b64), &olen) && old_b64_match(b64, olen);
    memset(b64, 0, sizeof(b64));
    return r;
}

/** En-tete Basic porteur des anciens identifiants. */
static bool basic_is_old_credentials(httpd_req_t *req)
{
    if (!s_old_until_us) return false;
    char hdr[264];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) return false;
    bool r = strncmp(hdr, "Basic ", 6) == 0 && old_b64_match(hdr + 6, strlen(hdr + 6));
    memset(hdr, 0, sizeof(hdr));
    return r;
}

static const char *channel_name(httpd_req_t *req)
{
    return web_tunnel_req_is_tunnel(req) ? "via le tunnel" : "en local";
}

// ============================================================================
// Sessions (cookie) et protection CSRF -- portage de checkAuth() LiXee-Box
//
// Un navigateur se connecte par la page /login et recoit un cookie de session
// (24 h, 16 sessions au plus). Basic reste accepte pour les clients API et
// LiXee-Assist. Les requetes qui modifient l'etat (POST/PUT/DELETE) venant
// d'un navigateur doivent provenir du pont lui-meme (Origin/Referer == Host) :
// une page tierce ouverte par l'utilisateur ne peut donc pas les declencher
// avec son cookie.
// ============================================================================

// 16 places : LiXee-Assist ouvre une session par usage (appli, kiosque,
// widget, WebView) et se reconnecte sur 401. Avec 4 places, ces connexions
// chassaient les sessions encore utilisees, d'ou des 401 en boucle.
#define SESSION_MAX        16
#define SESSION_TOKEN_LEN  32                      // hexadecimal
#define SESSION_LIFETIME_US (24LL * 3600 * 1000000)

typedef struct {
    char    token[SESSION_TOKEN_LEN + 1];
    int64_t expires_us;
} web_session_t;

// Acces depuis la seule tache du serveur HTTP : pas de verrou necessaire
static web_session_t s_sessions[SESSION_MAX];

static bool auth_required(void)
{
    const cfg_settings_t *st = cfg_get_settings();
    if (!st->enable_secure_http) return false;   // protection desactivee
    const cfg_general_t *gen = cfg_get_general();
    if (gen->user_http[0] == '\0' || gen->pass_http[0] == '\0') {
        // Protection demandee mais identifiants incomplets. On laisse passer
        // volontairement : le seul moyen de corriger les identifiants est
        // l'interface web elle-meme, donc refuser rendrait l'appareil
        // inaccessible sans reprovisionnement BLE ou reflashage.
        ESP_LOGE(TAG, "enableSecureHttp=1 mais identifiants vides : acces LAISSE OUVERT");
        return false;
    }
    return true;
}

static const char *session_create(void)
{
    int64_t now = esp_timer_get_time();
    int slot = 0;
    for (int i = 0; i < SESSION_MAX; i++) {
        // Une place libre ou expiree, sinon la session la plus ancienne
        if (s_sessions[i].token[0] == '\0' || s_sessions[i].expires_us < now) { slot = i; break; }
        if (s_sessions[i].expires_us < s_sessions[slot].expires_us) slot = i;
    }
    if (s_sessions[slot].token[0] && s_sessions[slot].expires_us >= now) {
        ESP_LOGW(TAG, "Sessions pleines : la plus ancienne est remplacee");
    }
    uint8_t rnd[SESSION_TOKEN_LEN / 2];
    esp_fill_random(rnd, sizeof(rnd));
    for (size_t i = 0; i < sizeof(rnd); i++) {
        snprintf(&s_sessions[slot].token[i * 2], 3, "%02x", rnd[i]);
    }
    s_sessions[slot].expires_us = now + SESSION_LIFETIME_US;
    return s_sessions[slot].token;
}

/**
 * Connexion reussie, au niveau W : le journal de debug ne garde que W/E, et
 * sans cette ligne un refus suivi d'une reconnexion normale ne se distingue
 * pas d'un client bloque.
 */
static void log_login(httpd_req_t *req, const char *user)
{
    char ua[48] = "?";
    httpd_req_get_hdr_value_str(req, "User-Agent", ua, sizeof(ua));
    int64_t now = esp_timer_get_time();
    int used = 0;
    for (int i = 0; i < SESSION_MAX; i++) {
        if (s_sessions[i].token[0] && s_sessions[i].expires_us > now) used++;
    }
    ESP_LOGW(TAG, "Connexion de '%s' (%s, %d/%d sessions)", user, ua, used, SESSION_MAX);
}

/*
 * Cookie de session par canal. Tunnel : "__Host-session", Secure, qu'une page
 * d'un autre sous-domaine de lixee-box.fr ne peut ni poser ni ecraser
 * (cookie tossing, Domain=.lixee-box.fr) ; le cookie "session" n'y est pas
 * lu. Local : "session" (http, ou un cookie Secure serait ignore).
 */
#define COOKIE_LAN     "session"
#define COOKIE_TUNNEL  "__Host-session"

static const char *session_cookie_name(httpd_req_t *req)
{
    return web_tunnel_req_is_tunnel(req) ? COOKIE_TUNNEL : COOKIE_LAN;
}

/** Index de la session portee par le cookie de la requete, -1 si aucune. */
static int session_find(httpd_req_t *req)
{
    char tok[SESSION_TOKEN_LEN + 8];
    size_t len = sizeof(tok);
    if (httpd_req_get_cookie_val(req, session_cookie_name(req), tok, &len) != ESP_OK) return -1;
    if (strlen(tok) != SESSION_TOKEN_LEN) return -1;
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < SESSION_MAX; i++) {
        if (s_sessions[i].token[0] && s_sessions[i].expires_us > now &&
            const_time_equals(s_sessions[i].token, tok)) {
            return i;
        }
    }
    return -1;
}

void web_server_sessions_revoke(httpd_req_t *keep)
{
    int k = keep ? session_find(keep) : -1;
    int n = 0;
    for (int i = 0; i < SESSION_MAX; i++) {
        if (i == k || !s_sessions[i].token[0]) continue;
        memset(&s_sessions[i], 0, sizeof(s_sessions[i]));
        n++;
    }
    if (n) ESP_LOGW(TAG, "Identifiants modifies : %d autre(s) session(s) fermee(s)", n);
}

/** Cookie de session neuf pour la requete (nom et attributs selon le canal). */
static void make_session_cookie(httpd_req_t *req, char *out, size_t len)
{
    if (web_tunnel_req_is_tunnel(req)) {
        snprintf(out, len, COOKIE_TUNNEL "=%s; Path=/; Max-Age=86400; Secure; HttpOnly; SameSite=Strict",
                 session_create());
    } else {
        snprintf(out, len, COOKIE_LAN "=%s; Path=/; Max-Age=86400; HttpOnly; SameSite=Strict",
                 session_create());
    }
}

/** Hote d'une URL "http://hote[:port]/..." compare a l'en-tete Host. */
static bool url_host_matches(const char *url, const char *host)
{
    const char *p = strstr(url, "://");
    if (!p) return false;
    p += 3;
    size_t n = strcspn(p, "/");
    return n == strlen(host) && strncasecmp(p, host, n) == 0;
}

/**
 * Origine de bouclage (127.0.0.1, localhost, [::1], tout port) : le proxy de
 * LiXee-Assist sert les pages du pont depuis http://127.0.0.1:<port> et
 * relaie vers LIXEEBOX-xxxx.local, d'ou un Origin different du Host. Seul un
 * programme du telephone lui-meme peut presenter cette origine, pas une page
 * d'un site tiers.
 */
static bool url_is_loopback(const char *url)
{
    const char *p = strstr(url, "://");
    if (!p) return false;
    p += 3;
    static const char *const LOOP[] = { "127.0.0.1", "localhost", "[::1]" };
    for (size_t i = 0; i < sizeof(LOOP) / sizeof(LOOP[0]); i++) {
        size_t n = strlen(LOOP[i]);
        if (strncasecmp(p, LOOP[i], n) == 0 && (p[n] == '\0' || p[n] == ':' || p[n] == '/')) {
            return true;
        }
    }
    return false;
}

/**
 * CSRF : une requete qui modifie l'etat doit venir d'une page du pont.
 * Sans Origin ni Referer (client API, LiXee-Assist, curl), on laisse passer :
 * ces clients s'authentifient par Basic, que le navigateur d'une victime
 * n'envoie pas de lui-meme a un site tiers.
 */
static bool origin_ok(httpd_req_t *req);
static bool tunnel_origin_ok(httpd_req_t *req);

bool web_server_origin_ok(httpd_req_t *req)
{
    if (web_tunnel_req_is_tunnel(req)) return tunnel_origin_ok(req);
    return origin_ok(req);
}

static bool csrf_ok(httpd_req_t *req)
{
    if (req->method != HTTP_POST && req->method != HTTP_PUT && req->method != HTTP_DELETE) {
        return true;
    }
    return origin_ok(req);
}

/** Origin (ou Referer) absent, ou egal a l'hote du pont. */
static bool origin_ok(httpd_req_t *req)
{
    char host[96], src[256];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    if (httpd_req_get_hdr_value_str(req, "Origin", src, sizeof(src)) == ESP_OK) {
        return url_host_matches(src, host) || url_is_loopback(src);
    }
    if (httpd_req_get_hdr_value_str(req, "Referer", src, sizeof(src)) == ESP_OK) {
        return url_host_matches(src, host) || url_is_loopback(src);
    }
    return true;
}

/**
 * Origine d'une requete relayee par le tunnel. Toutes les box sont servies
 * sous *.lixee-box.fr, qui n'est pas un suffixe public : pour le navigateur,
 * une page d'un AUTRE sous-domaine est du meme site et le cookie
 * SameSite=Strict lui est joint. L'Origin (sinon le Referer) doit donc etre
 * https://<notre sous-domaine>. Sans l'un ni l'autre (LiXee-Assist, client
 * non navigateur), la requete passe ; un en-tete tronque est refuse.
 * Sec-Fetch-Site, s'il est relaye, ferme aussi les requetes sans Origin ni
 * Referer d'une page tierce (<img referrerpolicy="no-referrer">).
 */
static bool tunnel_origin_ok(httpd_req_t *req)
{
    char sfs[24];
    esp_err_t e = httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", sfs, sizeof(sfs));
    if (e == ESP_OK) {
        if (strcasecmp(sfs, "same-origin") != 0 && strcasecmp(sfs, "none") != 0) return false;
    } else if (e != ESP_ERR_NOT_FOUND) {
        return false;
    }
    char src[256];
    e = httpd_req_get_hdr_value_str(req, "Origin", src, sizeof(src));
    if (e == ESP_ERR_NOT_FOUND) e = httpd_req_get_hdr_value_str(req, "Referer", src, sizeof(src));
    if (e == ESP_ERR_NOT_FOUND) return true;
    if (e != ESP_OK) return false;                 // tronque : origine inconnue
    if (url_is_loopback(src)) return true;         // proxy local de LiXee-Assist
    char sub[128];
    tunnel_get_subdomain(sub, sizeof(sub));
    return sub[0] && url_host_matches(src, sub);
}

/**
 * Toute requete relayee par le tunnel. Modification (POST, PUT, DELETE) :
 * tunnel_origin_ok. GET / HEAD : une page d'un autre sous-domaine peut aussi
 * declencher un GET avec le cookie (<img>, <script>, fetch no-cors) vers une
 * route qui agit ; d'apres Sec-Fetch-Site, seuls passent les GET de la page
 * elle-meme et la navigation vers l'accueil depuis un lien (portail, favori).
 * Sans Sec-Fetch-Site (LiXee-Assist, ancien navigateur) : admis, les routes
 * GET qui agissent controlent l'origine (web_server_origin_ok).
 */
static bool tunnel_fetch_ok(httpd_req_t *req)
{
    if (req->method != HTTP_GET && req->method != HTTP_HEAD) return tunnel_origin_ok(req);
    char sfs[24], mode[24];
    esp_err_t e = httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", sfs, sizeof(sfs));
    if (e == ESP_ERR_NOT_FOUND) return true;
    if (e != ESP_OK) return false;
    if (strcasecmp(sfs, "same-origin") == 0 || strcasecmp(sfs, "none") == 0) return true;
    if (httpd_req_get_hdr_value_str(req, "Sec-Fetch-Mode", mode, sizeof(mode)) != ESP_OK ||
        strcasecmp(mode, "navigate") != 0) {
        return false;
    }
    size_t n = strcspn(req->uri, "?#");
    return (n == 1 && req->uri[0] == '/') || (n == 11 && strncmp(req->uri, "/index.html", 11) == 0);
}

/** Navigation d'un navigateur vers une page (pas un appel XHR ni un fichier). */
/**
 * Navigation (regle checkAuth de la LiXee-Box) : ni XHR, ni demande de JSON,
 * et page HTML demandee ou requete sans Referer (lien, favori, widget
 * LiXee-Assist qui se reconnecte par "/poll -> 302 -> POST /login").
 */
static bool is_page_navigation(httpd_req_t *req)
{
    if (req->method != HTTP_GET) return false;
    char xrw[32], accept[128], ref[8];
    if (httpd_req_get_hdr_value_str(req, "X-Requested-With", xrw, sizeof(xrw)) == ESP_OK) return false;
    bool has_accept = httpd_req_get_hdr_value_str(req, "Accept", accept, sizeof(accept)) != ESP_ERR_NOT_FOUND;
    if (has_accept && strstr(accept, "application/json")) return false;
    bool wants_html = has_accept && strstr(accept, "text/html") != NULL;
    bool from_page = httpd_req_get_hdr_value_str(req, "Referer", ref, sizeof(ref)) != ESP_ERR_NOT_FOUND;
    return wants_html || !from_page;
}

/**
 * Page de retour apres connexion (champ "next", sanitizeNext de la Box) :
 * chemin local uniquement, jamais /login ni /logout.
 */
static void sanitize_next(const char *in, char *out, size_t len)
{
    strlcpy(out, "/", len);
    if (!in || in[0] != '/' || in[1] == '/' || in[1] == '\\') return;
    for (const char *c = in; *c; c++) if ((unsigned char)*c < 0x20 || *c == '\\') return;
    if (strncmp(in, "/login", 6) == 0 || strncmp(in, "/logout", 7) == 0) return;
    strlcpy(out, in, len);
}

/**
 * Ajoute 'src' a 'dst' comme valeur d'un parametre d'URL : les caracteres des
 * chemins locaux sont surs, sauf & ? % # + (encodes en %XX).
 */
static void append_param(char *dst, size_t len, const char *src)
{
    size_t n = strlen(dst);
    for (const char *c = src; *c && n + 4 < len; c++) {
        if (*c == '&' || *c == '?' || *c == '%' || *c == '#' || *c == '+') {
            n += snprintf(dst + n, len - n, "%%%02X", (unsigned char)*c);
        } else {
            dst[n++] = *c;
            dst[n] = '\0';
        }
    }
}

/** Decodage d'un champ de formulaire (+ et %xx), en place. */
static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') { *o++ = ' '; continue; }
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char hx[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(hx, NULL, 16);
            s += 2;
            continue;
        }
        *o++ = *s;
    }
    *o = '\0';
}

/**
 * Requete locale (hors tunnel). Les navigateurs recents disent d'ou vient la
 * requete (Sec-Fetch-Site) : une page d'un autre site ne passe jamais, meme en
 * GET (<img>, fetch no-cors, sans Origin ni Referer), sauf la navigation vers
 * l'accueil depuis un lien. Le proxy de LiXee-Assist (origine de bouclage)
 * passe. Sans Sec-Fetch-Site (client API, LiXee-Assist, ancien navigateur) :
 * controle d'origine des modifications (csrf_ok).
 */
static bool local_fetch_ok(httpd_req_t *req)
{
    char sfs[24], src[256];
    esp_err_t e = httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", sfs, sizeof(sfs));
    if (e == ESP_ERR_NOT_FOUND) return csrf_ok(req);
    if (e != ESP_OK) return false;
    if (strcasecmp(sfs, "same-origin") == 0 || strcasecmp(sfs, "none") == 0) return csrf_ok(req);
    esp_err_t o = httpd_req_get_hdr_value_str(req, "Origin", src, sizeof(src));
    if (o == ESP_ERR_NOT_FOUND) o = httpd_req_get_hdr_value_str(req, "Referer", src, sizeof(src));
    if (o == ESP_OK && url_is_loopback(src)) return true;
    if (req->method != HTTP_GET && req->method != HTTP_HEAD) return false;
    char mode[24];
    if (httpd_req_get_hdr_value_str(req, "Sec-Fetch-Mode", mode, sizeof(mode)) != ESP_OK ||
        strcasecmp(mode, "navigate") != 0) {
        return false;
    }
    size_t n = strcspn(req->uri, "?#");
    return (n == 1 && req->uri[0] == '/') || (n == 11 && strncmp(req->uri, "/index.html", 11) == 0);
}

static uint32_t basic_wait_s(void);
static void basic_failed(void);
static void basic_guard_reset(void);

/**
 * Rebinding DNS : sans mot de passe, un site dont le nom est ensuite resolu
 * vers le pont serait vu par le navigateur comme "meme origine" que lui. Sans
 * protection HTTP, seuls sont admis les Host qu'un tel site ne peut pas
 * presenter : adresse IP, nom sans point (LIXEEBOX-xxxx, localhost), .local,
 * ou un suffixe reserve aux reseaux prives, qu'aucun site ne peut obtenir
 * (.home.arpa, RFC 8375 ; .internal, reserve par l'ICANN ; .home, .lan,
 * .localdomain, jamais delegues, ceux des box internet). Un vrai nom de
 * domaine (reverse proxy) demande un mot de passe.
 */
static bool private_suffix(const char *host, size_t n)
{
    static const char *const SFX[] = { ".local", ".home", ".lan", ".internal", ".localdomain", ".home.arpa" };
    for (size_t i = 0; i < sizeof(SFX) / sizeof(SFX[0]); i++) {
        size_t k = strlen(SFX[i]);
        if (n > k && strcasecmp(host + n - k, SFX[i]) == 0) return true;
    }
    return false;
}

static bool host_ok(httpd_req_t *req)
{
    char host[96];
    esp_err_t e = httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
    if (e == ESP_ERR_NOT_FOUND) return true;           // HTTP/1.0 : pas un navigateur
    if (e != ESP_OK || !host[0]) return false;
    if (host[0] == '[') return true;                   // IPv6 litterale
    char *colon = strchr(host, ':');
    if (colon) *colon = '\0';
    size_t n = strlen(host);
    if (n && host[n - 1] == '.') host[--n] = '\0';
    if (!strchr(host, '.')) return n > 0;              // nom sans point
    bool ipv4 = true;
    for (const char *c = host; *c; c++) if (!isdigit((unsigned char)*c) && *c != '.') ipv4 = false;
    if (ipv4) return true;
    return private_suffix(host, n);
}

/**
 * @return true si la requete peut poursuivre. Sinon la reponse (401, 403 ou
 *         redirection vers /login) a deja ete emise par cette fonction.
 */
static bool login_asset(const char *uri);

/**
 * Interdit l'affichage du pont dans un cadre d'un autre site (clickjacking) :
 * via le tunnel, une page d'un autre sous-domaine de lixee-box.fr l'aurait
 * charge avec le cookie de session et fait cliquer sur ses commandes.
 */
static void set_frame_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "X-Frame-Options", "SAMEORIGIN");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "frame-ancestors 'self'");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
}

static bool auth_check(httpd_req_t *req)
{
    // Feuille de style et logo de la page de connexion : sans session (rien de prive)
    if (req->method == HTTP_GET && login_asset(req->uri)) return true;
    // Requete relayee par le tunnel distant (connexion locale 127.0.0.1,
    // qu'un client du reseau ne peut pas usurper) : comme sur la LiXee-Box,
    // jamais d'acces sans identifiants par ce chemin, pas de Basic. Le relais
    // envoie l'Origin de son sous-domaine avec Host 127.0.0.1 : l'origine est
    // comparee au sous-domaine annonce par le relais (tunnel_origin_ok).
    const bool via_tunnel = web_tunnel_req_is_tunnel(req);
    if (via_tunnel && !tunnel_security_ok()) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_sendstr(req, "Forbidden");
        return false;
    }
    if (!auth_required()) {
        // Sans protection HTTP, une page tierce ouverte sur le reseau local
        // pouvait encore poster vers le pont (WiFi efface, reboot...) : l'origine
        // est controlee dans tous les cas (requetes sans Origin ni Referer admises)
        if (!via_tunnel && !host_ok(req)) {
            ESP_LOGW(TAG, "Requete refusee (nom d'hote sans mot de passe) sur %s", req->uri);
            httpd_resp_set_status(req, "421 Misdirected Request");
            httpd_resp_set_type(req, "text/plain; charset=utf-8");
            httpd_resp_sendstr(req, "Acces par un nom de domaine : definissez d'abord un mot de passe "
                                    "(Systeme > Securite), ou utilisez l'adresse IP de la box.");
            return false;
        }
        if (!via_tunnel && !local_fetch_ok(req)) {
            ESP_LOGW(TAG, "Requete refusee (origine etrangere) sur %s", req->uri);
            httpd_resp_set_status(req, "403 Forbidden");
            httpd_resp_sendstr(req, "Forbidden");
            return false;
        }
        return true;
    }

    const cfg_general_t *gen = cfg_get_general();
    bool by_session = session_find(req) >= 0;
    bool by_basic = false;
    bool old_basic = false;   // anciens identifiants : refuses, sans frein
    if (!by_session && !via_tunnel && httpd_req_get_hdr_value_len(req, "Authorization")) {
        // Basic : memes freins que /login (essais en serie depuis le reseau local)
        uint32_t wait = basic_wait_s();
        if (wait) {
            char ra[12];
            snprintf(ra, sizeof(ra), "%u", (unsigned)wait);
            httpd_resp_set_status(req, "429 Too Many Requests");
            httpd_resp_set_hdr(req, "Retry-After", ra);
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"error\":\"too_many_attempts\"}");
            return false;
        }
        by_basic = basic_auth_ok(req, gen->user_http, gen->pass_http);
        if (by_basic) basic_guard_reset();
        else if ((old_basic = basic_is_old_credentials(req)))
            ESP_LOGW(TAG, "Basic refuse : ancien mot de passe (pas compte dans le frein)");
        else basic_failed();
    }
    if (!by_session && !by_basic) {
        // Raison et client dans le journal : sans cela, le premier appel normal
        // d'un client qui va se connecter ne se distingue pas d'un mot de passe
        // errone (le journal de debug ne garde que W/E, pas "Connexion de").
        {
            char ua[48] = "?";
            httpd_req_get_hdr_value_str(req, "User-Agent", ua, sizeof(ua));
            char ck[SESSION_TOKEN_LEN + 8];
            size_t cklen = sizeof(ck);
            const char *why =
                httpd_req_get_hdr_value_len(req, "Authorization") ? "identifiants Basic invalides" :
                httpd_req_get_cookie_val(req, session_cookie_name(req), ck, &cklen) != ESP_ERR_NOT_FOUND
                    ? "session inconnue ou expiree" : "sans identifiants";
            ESP_LOGW(TAG, "Acces refuse sur %s (%s, %s)", req->uri, why, ua);
        }
        if (is_page_navigation(req)) {
            // Navigateur : page de connexion, avec retour a la page demandee
            static char loc[CONFIG_HTTPD_MAX_URI_LEN + 24];   // tache HTTP seule
            const char *u = req->uri;
            if (strcmp(u, "/") == 0 || strncmp(u, "/index.html", 11) == 0) {
                strlcpy(loc, "/login", sizeof(loc));
            } else {
                strlcpy(loc, "/login?next=", sizeof(loc));
                append_param(loc, sizeof(loc), u);
            }
            httpd_resp_set_status(req, "302 Found");
            httpd_resp_set_hdr(req, "Location", loc);
            httpd_resp_send(req, NULL, 0);
        } else {
            // 401 JSON sans WWW-Authenticate, comme la LiXee-Box : le navigateur
            // n'ouvre pas sa fenetre Basic, l'application renvoie vers /login ;
            // un client API envoie ses identifiants Basic d'emblee
            httpd_resp_set_status(req, "401 Unauthorized");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, old_basic
                ? "{\"error\":\"unauthorized\",\"reason\":\"password_changed\","
                  "\"message\":\"Mot de passe modifie sur la box : saisissez le nouveau\"}"
                : "{\"error\":\"unauthorized\"}");
        }
        return false;
    }

    // Origine controlee pour la session ET pour Basic (comme checkCsrf de la
    // LiXee-Box) : un navigateur rejoue seul des identifiants Basic memorises.
    // Sans Origin ni Referer (client non navigateur), la requete passe.
    if ((by_session || by_basic) && !via_tunnel && !local_fetch_ok(req)) {
        ESP_LOGW(TAG, "Requete refusee (origine etrangere) sur %s", req->uri);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_sendstr(req, "Forbidden");
        return false;
    }
    // Tunnel : une page d'un autre sous-domaine de lixee-box.fr porte le
    // cookie de session ; ses requetes sont refusees (tunnel_fetch_ok)
    if (via_tunnel && !tunnel_fetch_ok(req)) {
        ESP_LOGW(TAG, "Requete refusee via le tunnel (origine etrangere) sur %s", req->uri);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_sendstr(req, "Forbidden");
        return false;
    }
    return true;
}

// ----------------------------------------------------------------------------
// Page de connexion : autonome (aucune ressource externe), donc servie sans
// authentification.
// ----------------------------------------------------------------------------

// Page de la LiXee-Box (HTTP_LOGIN de web.cpp), a l'identique : Bootstrap,
// logo, bouton oeil du mot de passe, formulaire classique (POST -> 303).
// Format snprintf : next, classe du message d'erreur, message, version
// ('%' du CSS doubles).
static const char LOGIN_HTML[] =
    "<!DOCTYPE html>\n<html>\n<head>\n"
    "  <meta charset='utf-8'>\n"
    "  <meta name='viewport' content='width=device-width, initial-scale=1'>\n"
    "  <title>Box - Connexion</title>\n"
    "  <link rel='icon' type='image/x-icon' href='/favicon.ico'>\n"
    "  " "<script>(function(){var p='auto';try{p=localStorage.getItem('lxTheme')||'auto'}catch(e){}var d=p==='dark'||(p==='auto'&&window.matchMedia&&matchMedia('(prefers-color-scheme: dark)').matches);document.documentElement.setAttribute('data-bs-theme',d?'dark':'light')})()</script>\n"
    "  <link href='/css/bootstrap.min.css' rel='stylesheet'>\n"
    "  <style>\n"
    "    body { background-color: #f7f9fc; font-family: 'Inter', sans-serif; min-height: 100vh;"
    " display: flex; align-items: center; justify-content: center; }\n"
    "    [data-bs-theme=dark] body { background-color: #16191d; }\n"
    "    .lg-d { display: none; } [data-bs-theme=dark] .lg-l { display: none; } [data-bs-theme=dark] .lg-d { display: inline; }\n"
    "    .login-card { width: 100%%; max-width: 400px; border-radius: 1rem; box-shadow: 0 4px 24px rgba(0,0,0,0.10); }\n"
    "    .login-logo { text-align: center; margin-bottom: 1.5rem; }\n"
    "    .login-logo img { height: 48px; }\n"
    "  </style>\n"
    "</head>\n<body>\n"
    "  <div class='card login-card'>\n"
    "    <div class='card-body p-4'>\n"
    "      <div class='login-logo'>\n"
    "        <img class='lg-l' src='/img/logo.png' alt='Box' onerror=\"this.style.display='none'\">\n"
    "        <img class='lg-d' src='/img/logo_dark.png' alt='Box' onerror=\"this.style.display='none'\">\n"
    "        <h4 class='mt-2'>Box</h4>\n"
    "      </div>\n"
    "      <div id='error' class='alert alert-danger %s'>%s</div>\n"
    "      <form method='POST' action='/login'>\n"
    "        <input type='hidden' name='next' value='%s'>\n"
    "        <div class='mb-3'>\n"
    "          <label for='user' class='form-label'>Identifiant</label>\n"
    "          <input class='form-control' id='user' type='text' name='user' autocomplete='username' required autofocus>\n"
    "        </div>\n"
    "        <div class='mb-3'>\n"
    "          <label for='pass' class='form-label'>Mot de passe</label>\n"
    "          <div class='input-group'>\n"
    "            <input class='form-control' id='pass' type='password' name='pass' autocomplete='current-password' required>\n"
    "            <button class='btn btn-outline-secondary' type='button' id='togglePass' tabindex='-1'>\n"
    "              <svg id='eyeIcon' xmlns='http://www.w3.org/2000/svg' width='16' height='16' fill='currentColor' viewBox='0 0 16 16'>\n"
    "                <path d='M16 8s-3-5.5-8-5.5S0 8 0 8s3 5.5 8 5.5S16 8 16 8zM1.173 8a13.133 13.133 0 0 1 1.66-2.043C4.12 4.668 5.88 3.5 8 3.5c2.12 0 3.879 1.168 5.168 2.457A13.133 13.133 0 0 1 14.828 8c-.058.087-.122.183-.195.288-.335.48-.83 1.12-1.465 1.755C11.879 11.332 10.119 12.5 8 12.5c-2.12 0-3.879-1.168-5.168-2.457A13.134 13.134 0 0 1 1.172 8z'/>\n"
    "                <path d='M8 5.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5zM4.5 8a3.5 3.5 0 1 1 7 0 3.5 3.5 0 0 1-7 0z'/>\n"
    "              </svg>\n"
    "            </button>\n"
    "          </div>\n"
    "        </div>\n"
    "        <button type='submit' class='btn btn-warning w-100 btn-lg'>Se connecter</button>\n"
    "      </form>\n"
    "      <div class='text-center text-muted mt-3' style='font-size:0.8rem;'>v%s</div>\n"
    "    </div>\n"
    "  </div>\n"
    "  <script>\n"
    "    document.getElementById('togglePass').addEventListener('click',function(){\n"
    "      var p=document.getElementById('pass'),e=document.getElementById('eyeIcon');\n"
    "      if(p.type==='password'){p.type='text';e.innerHTML='<path d=\"M13.359 11.238C15.06 9.72 16 8 16 8s-3-5.5-8-5.5a7.028 7.028 0 0 0-2.79.588l.77.771A5.944 5.944 0 0 1 8 3.5c2.12 0 3.879 1.168 5.168 2.457A13.134 13.134 0 0 1 14.828 8c-.058.087-.122.183-.195.288-.335.48-.83 1.12-1.465 1.755-.165.165-.337.328-.517.486l.708.709z\"/><path d=\"M11.297 9.176a3.5 3.5 0 0 0-4.474-4.474l.823.823a2.5 2.5 0 0 1 2.829 2.829l.822.822zm-2.943 1.299l.822.822a3.5 3.5 0 0 1-4.474-4.474l.823.823a2.5 2.5 0 0 0 2.829 2.829z\"/><path d=\"M3.35 5.47c-.18.16-.353.322-.518.487A13.134 13.134 0 0 0 1.172 8l.195.288c.335.48.83 1.12 1.465 1.755C4.121 11.332 5.881 12.5 8 12.5c.716 0 1.39-.133 2.02-.36l.77.772A7.029 7.029 0 0 1 8 13.5C3 13.5 0 8 0 8s.939-1.721 2.641-3.238l.708.709z\"/><path d=\"M13.646 14.354l-12-12 .708-.708 12 12-.708.708z\"/>';}\n"
    "      else{p.type='password';e.innerHTML='<path d=\"M16 8s-3-5.5-8-5.5S0 8 0 8s3 5.5 8 5.5S16 8 16 8zM1.173 8a13.133 13.133 0 0 1 1.66-2.043C4.12 4.668 5.88 3.5 8 3.5c2.12 0 3.879 1.168 5.168 2.457A13.133 13.133 0 0 1 14.828 8c-.058.087-.122.183-.195.288-.335.48-.83 1.12-1.465 1.755C11.879 11.332 10.119 12.5 8 12.5c-2.12 0-3.879-1.168-5.168-2.457A13.134 13.134 0 0 1 1.172 8z\"/><path d=\"M8 5.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5zM4.5 8a3.5 3.5 0 1 1 7 0 3.5 3.5 0 0 1-7 0z\"/>';}\n"
    "    });\n"
    "  </script>\n"
    "</body>\n</html>\n";

/** Echappement pour un attribut HTML entre apostrophes (htmlAttrEscape de la Box). */
static void attr_escape(const char *in, char *out, size_t len)
{
    size_t n = 0;
    for (; *in && n + 7 < len; in++) {
        const char *r = NULL;
        switch (*in) {
        case '&':  r = "&amp;"; break;
        case '<':  r = "&lt;"; break;
        case '>':  r = "&gt;"; break;
        case '"':  r = "&quot;"; break;
        case '\'': r = "&#39;"; break;
        default: break;
        }
        if (r) { size_t l = strlen(r); memcpy(out + n, r, l); n += l; }
        else out[n++] = *in;
    }
    out[n] = '\0';
}

/** Fichiers servis sans session : ceux de la page de connexion. */
static bool login_asset(const char *uri)
{
    return !strcmp(uri, "/css/bootstrap.min.css") || !strcmp(uri, "/img/logo.png") ||
           !strcmp(uri, "/img/logo_dark.png") ||
           !strcmp(uri, "/favicon.ico");
}

static esp_err_t login_get_handler(httpd_req_t *req)
{
    set_frame_headers(req);
    if (!auth_required()) {
        // Protection desactivee : rien a saisir
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "/");
        return httpd_resp_send(req, NULL, 0);
    }
    if (session_find(req) >= 0) {
        // Deja connecte (autre onglet) : directement a la page demandee
        static char q[3 * 128], dest[128];   // tache HTTP seule
        q[0] = '\0';
        if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
            char v[3 * 128] = "";
            if (httpd_query_key_value(q, "next", v, sizeof(v)) == ESP_OK) {
                url_decode(v);
                strlcpy(q, v, sizeof(q));
            } else {
                q[0] = '\0';
            }
        }
        sanitize_next(q, dest, sizeof(dest));
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", dest);
        return httpd_resp_send(req, NULL, 0);
    }
    // Page de retour (champ cache) et message d'erreur ecrits par le serveur,
    // comme la Box : la page n'a plus besoin de JavaScript pour se connecter
    static char q[3 * 128], nx[128], nx_html[6 * 128];   // tache HTTP seule
    int error = 0;               // 1 identifiants, 2 trop d'essais, 3 ancien mot de passe
    q[0] = '\0';
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char v[3 * 128] = "";
        if (httpd_query_key_value(q, "error", v, sizeof(v)) == ESP_OK)
            error = strcmp(v, "2") == 0 ? 2 : strcmp(v, "3") == 0 ? 3 : 1;
        if (httpd_query_key_value(q, "next", v, sizeof(v)) == ESP_OK) url_decode(v);
        else v[0] = '\0';
        strlcpy(q, v, sizeof(q));
    }
    sanitize_next(q, nx, sizeof(nx));
    attr_escape(nx, nx_html, sizeof(nx_html));
    const size_t cap = sizeof(LOGIN_HTML) + sizeof(nx_html) + 128;
    char *page = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!page) return httpd_resp_send_500(req);
    int n = snprintf(page, cap, LOGIN_HTML, error ? "" : "d-none",
                     error == 2 ? "Trop de tentatives : r&eacute;essayez dans quelques minutes" :
                     error == 3 ? "Ce mot de passe a &eacute;t&eacute; chang&eacute; : saisissez le nouveau" :
                     error ? "Identifiant ou mot de passe incorrect" : "", nx_html,
                     esp_app_get_description()->version);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_send(req, page, n > 0 && (size_t)n < cap ? n : (ssize_t)strlen(page));
    heap_caps_free(page);
    return r;
}

/*
 * Echecs de connexion, par canal : le tunnel (tous ses clients arrivent de
 * 127.0.0.1) et le reseau local ; un attaquant sur Internet ne bloque donc pas
 * la connexion locale. 5 echecs : 1 s entre deux essais, puis un delai qui
 * double (2 s, 4 s ... 10 min). Remis a zero par une connexion reussie ou
 * apres 30 min sans echec.
 */
#define LOGIN_FREE_FAILS   5
#define LOGIN_MAX_DELAY_S  600
#define LOGIN_FORGET_US    (30LL * 60 * 1000000)
typedef struct { int64_t last_us; int64_t until_us; uint32_t fails; } login_guard_t;
static login_guard_t s_login_guard[2];   // 0 local, 1 tunnel (tache HTTP seule)

static login_guard_t *login_guard(httpd_req_t *req)
{
    return &s_login_guard[web_tunnel_req_is_tunnel(req) ? 1 : 0];
}

/** Secondes d'attente avant le prochain essai, 0 si autorise. */
static uint32_t login_wait_s(httpd_req_t *req)
{
    login_guard_t *g = login_guard(req);
    int64_t now = esp_timer_get_time();
    if (g->fails && now - g->last_us > LOGIN_FORGET_US) { g->fails = 0; g->until_us = 0; }
    return g->until_us > now ? (uint32_t)((g->until_us - now + 999999) / 1000000) : 0;
}

static void login_failed(httpd_req_t *req)
{
    login_guard_t *g = login_guard(req);
    int64_t now = esp_timer_get_time();
    g->fails++;
    g->last_us = now;
    uint32_t d = 1;
    if (g->fails > LOGIN_FREE_FAILS) {
        uint32_t k = g->fails - LOGIN_FREE_FAILS;
        d = k >= 10 ? LOGIN_MAX_DELAY_S : (1u << k);
        if (d > LOGIN_MAX_DELAY_S) d = LOGIN_MAX_DELAY_S;
    }
    g->until_us = now + (int64_t)d * 1000000;
    ESP_LOGW(TAG, "Echec de connexion %s (%u de suite) : prochain essai dans %u s",
             g == &s_login_guard[1] ? "via le tunnel" : "en local", (unsigned)g->fails, (unsigned)d);
}

static void login_succeeded(httpd_req_t *req)
{
    login_guard_t *g = login_guard(req);
    g->fails = 0;
    g->until_us = 0;
}

// Basic (clients API, LiXee-Assist) : compteur a part, pour qu'un client reste
// sur un ancien mot de passe ne bloque pas la page de connexion du proprietaire
static login_guard_t s_basic_guard;

static uint32_t basic_wait_s(void)
{
    int64_t now = esp_timer_get_time();
    login_guard_t *g = &s_basic_guard;
    if (g->fails && now - g->last_us > LOGIN_FORGET_US) { g->fails = 0; g->until_us = 0; }
    return g->until_us > now ? (uint32_t)((g->until_us - now + 999999) / 1000000) : 0;
}

static void basic_failed(void)
{
    login_guard_t *g = &s_basic_guard;
    int64_t now = esp_timer_get_time();
    g->fails++;
    g->last_us = now;
    uint32_t d = 1;
    if (g->fails > LOGIN_FREE_FAILS) {
        uint32_t k = g->fails - LOGIN_FREE_FAILS;
        d = k >= 10 ? LOGIN_MAX_DELAY_S : (1u << k);
        if (d > LOGIN_MAX_DELAY_S) d = LOGIN_MAX_DELAY_S;
    }
    g->until_us = now + (int64_t)d * 1000000;
    ESP_LOGW(TAG, "Echec Basic (%u de suite) : prochain essai dans %u s", (unsigned)g->fails, (unsigned)d);
}

static void basic_guard_reset(void) { s_basic_guard.fails = 0; s_basic_guard.until_us = 0; }

// Memes freins pour la page d'autorisation OAuth (web_mcp_oauth.cpp)
uint32_t web_login_wait_s(httpd_req_t *req) { return login_wait_s(req); }
void web_login_failed(httpd_req_t *req) { login_failed(req); }
void web_login_succeeded(httpd_req_t *req) { login_succeeded(req); }

// Corps "chunked" (voir plus bas, avec chunked_body_end)
static bool is_chunked(httpd_req_t *req);
static int chunked_read(httpd_req_t *req, char *out, size_t cap, int timeout_ms);
static bool s_chunk_consumed;

static esp_err_t login_post_handler(httpd_req_t *req)
{
    if (!auth_required()) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    }
    // Frein aux essais en serie sans bloquer la seule tache HTTP : un essai
    // avant la fin du delai (login_failed) est refuse tout de suite
    uint32_t wait = login_wait_s(req);
    if (wait) {
        char ra[12];
        snprintf(ra, sizeof(ra), "%u", (unsigned)wait);
        httpd_resp_set_hdr(req, "Retry-After", ra);
        char ct[64] = "";
        httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct));
        if (strstr(ct, "x-www-form-urlencoded")) {
            // Formulaire : retour a la page de connexion, avec le message
            httpd_resp_set_status(req, "303 See Other");
            httpd_resp_set_hdr(req, "Location", "/login?error=2");
            return httpd_resp_send(req, NULL, 0);
        }
        httpd_resp_set_status(req, "429 Too Many Requests");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Trop de tentatives\"}");
    }
    static char body[768];                  // tache HTTP seule
    int len = req->content_len;
    int got = 0;
    if (len == 0 && is_chunked(req)) {
        // Corps "chunked" (LiXee-Assist, client Dart) : decode ici
        s_chunk_consumed = true;
        got = chunked_read(req, body, sizeof(body), 1000);
        if (got <= 0 || got >= (int)sizeof(body) - 1) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad request");
            return ESP_FAIL;
        }
    } else {
        if (len <= 0 || len >= (int)sizeof(body)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad request");
            return ESP_FAIL;
        }
        // Nombre d'attentes borne : un client qui annonce un corps puis se tait
        // bloquait la seule tache du serveur (interface et tunnel), sans login
        int timeouts = 0;
        while (got < len) {
            int r = httpd_req_recv(req, body + got, len - got);
            if (r <= 0) {
                if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) continue;
                return ESP_FAIL;
            }
            got += r;
        }
    }
    body[got] = '\0';

    // Formulaire classique (LiXee-Box) : user, pass, next -> redirection 303
    char ctype[64] = "";
    httpd_req_get_hdr_value_str(req, "Content-Type", ctype, sizeof(ctype));
    if (strstr(ctype, "x-www-form-urlencoded")) {
        // Champs encodes jusqu'a 3 fois plus longs que decodes (%XX)
        static char fu[3 * 64], fp[3 * 96], fn[3 * 128];
        char next[128];
        fu[0] = fp[0] = fn[0] = '\0';
        bool trunc = httpd_query_key_value(body, "user", fu, sizeof(fu)) == ESP_ERR_HTTPD_RESULT_TRUNC ||
                     httpd_query_key_value(body, "pass", fp, sizeof(fp)) == ESP_ERR_HTTPD_RESULT_TRUNC;
        httpd_query_key_value(body, "next", fn, sizeof(fn));
        if (trunc) fp[0] = '\0';
        memset(body, 0, sizeof(body));
        url_decode(fu);
        url_decode(fp);
        url_decode(fn);
        sanitize_next(fn, next, sizeof(next));
        const cfg_general_t *gen = cfg_get_general();
        bool fok = const_time_equals(fu, gen->user_http) && const_time_equals(fp, gen->pass_http);
        bool fold = !fok && web_server_is_old_credentials(fu, fp);
        memset(fp, 0, sizeof(fp));
        httpd_resp_set_status(req, "303 See Other");
        if (!fok) {
            if (fold) ESP_LOGW(TAG, "Connexion refusee %s : ancien mot de passe (pas compte dans le frein)",
                               channel_name(req));
            else login_failed(req);
            static char loc[3 * 128 + 24];
            strlcpy(loc, fold ? "/login?error=3" : "/login?error=1", sizeof(loc));
            if (strcmp(next, "/")) {
                strlcat(loc, "&next=", sizeof(loc));
                append_param(loc, sizeof(loc), next);   // "next" decode : re-encode
            }
            httpd_resp_set_hdr(req, "Location", loc);
            return httpd_resp_send(req, NULL, 0);
        }
        static char cookie[160], dest[128];
        login_succeeded(req);
        make_session_cookie(req, cookie, sizeof(cookie));
        strlcpy(dest, next, sizeof(dest));
        httpd_resp_set_hdr(req, "Set-Cookie", cookie);
        httpd_resp_set_hdr(req, "Location", dest);
        log_login(req, gen->user_http);
        return httpd_resp_send(req, NULL, 0);
    }

    cJSON *json = cJSON_Parse(body);
    memset(body, 0, sizeof(body));
    const cJSON *u = json ? cJSON_GetObjectItem(json, "user") : NULL;
    const cJSON *p = json ? cJSON_GetObjectItem(json, "pass") : NULL;
    const cfg_general_t *gen = cfg_get_general();
    bool ok = cJSON_IsString(u) && cJSON_IsString(p) &&
              const_time_equals(u->valuestring, gen->user_http) &&
              const_time_equals(p->valuestring, gen->pass_http);
    bool old = !ok && cJSON_IsString(u) && cJSON_IsString(p) &&
               web_server_is_old_credentials(u->valuestring, p->valuestring);
    cJSON_Delete(json);

    if (!ok) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_type(req, "application/json");
        if (old) {
            // Client reste sur l'ancien mot de passe (LiXee-Assist...) : refuse,
            // sans freiner les autres (dont le proprietaire, par le tunnel)
            ESP_LOGW(TAG, "Connexion refusee %s : ancien mot de passe (pas compte dans le frein)",
                     channel_name(req));
            return httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"password_changed\","
                                           "\"message\":\"Mot de passe modifie sur la box : saisissez le nouveau\"}");
        }
        login_failed(req);   // freine les essais en serie
        return httpd_resp_sendstr(req, "{\"status\":\"error\"}");
    }

    char cookie[160];
    login_succeeded(req);
    make_session_cookie(req, cookie, sizeof(cookie));
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    httpd_resp_set_type(req, "application/json");
    log_login(req, gen->user_http);
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
}

/** Pre-requete CORS : 204, sans authentification (aucune donnee renvoyee). */
/** Access-Control-Allow-Origin pour une origine de bouclage seulement (proxy de LiXee-Assist). */
static void cors_loopback(httpd_req_t *req)
{
    static char origin[96];                         // tache HTTP seule
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) == ESP_OK && url_is_loopback(origin)) {
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", origin);
        httpd_resp_set_hdr(req, "Vary", "Origin");
    }
}

static esp_err_t options_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    // Routes publiques des assistants IA (MCP Inspector, clients OAuth web) :
    // toute origine, elles s'authentifient par jeton. Le reste : bouclage seul.
    if (!strncmp(req->uri, "/mcp", 4) || !strncmp(req->uri, "/oauth", 6) || !strncmp(req->uri, "/.well-known", 12)) {
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    } else {
        cors_loopback(req);
    }
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS");
    // MCP-Protocol-Version et Mcp-Session-Id : client MCP d'une page web (MCP Inspector)
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers",
                       "Content-Type, Authorization, X-Requested-With, MCP-Protocol-Version, Mcp-Session-Id");
    httpd_resp_set_hdr(req, "Access-Control-Max-Age", "600");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t logout_handler(httpd_req_t *req)
{
    int i = session_find(req);
    if (i >= 0) memset(&s_sessions[i], 0, sizeof(s_sessions[i]));
    httpd_resp_set_hdr(req, "Set-Cookie", web_tunnel_req_is_tunnel(req)
        ? COOKIE_TUNNEL "=; Path=/; Max-Age=0; Secure; HttpOnly; SameSite=Strict"
        : COOKIE_LAN "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/login");
    return httpd_resp_send(req, NULL, 0);
}

/*
 * Requete au corps "chunked" : le proxy de LiXee-Assist (shelf_proxy) envoie
 * ses GET sans corps avec Transfer-Encoding: chunked, donc suivis du
 * terminateur "0\r\n\r\n". Le serveur ne lit pas ce corps : ces 5 octets
 * restaient sur la connexion et la requete suivante echouait (400, "parser
 * error = 16"), d'ou des fichiers et appels manquants dans l'application. La
 * reponse annonce donc la fermeture (Connection: close) : le client ferme la
 * connexion et en ouvre une neuve pour la requete suivante. Le serveur ne la
 * ferme pas lui-meme : httpd_sess_trigger_close agit en differe, et si la
 * session a deja ete fermee entre-temps, sa place reprise par une nouvelle
 * connexion etait fermee a tort (RST sans reponse, fichiers manquants).
 */
static bool is_chunked(httpd_req_t *req)
{
    char te[16];
    return httpd_req_get_hdr_value_str(req, "Transfer-Encoding", te, sizeof(te)) == ESP_OK &&
           strncasecmp(te, "chunked", 7) == 0;
}

static bool chunked_body_begin(httpd_req_t *req)
{
    if (!is_chunked(req)) return false;
    httpd_resp_set_hdr(req, "Connection", "close");
    return true;
}

// Lecture d'un corps "chunked", que le serveur de l'IDF ne sait pas lire
// (content_len vaut 0). httpd_recv() (interne a esp_http_server, non statique)
// rend d'abord les octets deja lus avec les en-tetes, puis la socket : un
// recv() direct manquait ces octets, et le terminateur arrive parfois
// apres l'attente de 20 ms d'avant (400 "parser error = 16" en rafale avec
// LiXee-Assist). Socket non bloquante pendant la lecture, attente bornee.
extern "C" int httpd_recv(httpd_req_t *r, char *buf, size_t buf_len);

typedef struct {
    httpd_req_t *req;
    int fd;
    int64_t deadline_us;
    char buf[64];
    int pos, len;
} chunk_rd_t;

static int chunk_getc(chunk_rd_t *c)
{
    while (c->pos >= c->len) {
        int n = httpd_recv(c->req, c->buf, sizeof(c->buf));
        if (n > 0) { c->pos = 0; c->len = n; break; }
        if (n != HTTPD_SOCK_ERR_TIMEOUT) return -1;     // fermee ou erreur
        int64_t left = c->deadline_us - esp_timer_get_time();
        if (left <= 0) return -1;
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(c->fd, &rd);
        struct timeval tv = { (time_t)(left / 1000000), (suseconds_t)(left % 1000000) };
        if (select(c->fd + 1, &rd, NULL, NULL, &tv) <= 0) return -1;
    }
    return (unsigned char)c->buf[c->pos++];
}

static bool chunk_line(chunk_rd_t *c, char *line, size_t cap)
{
    size_t n = 0;
    for (;;) {
        int ch = chunk_getc(c);
        if (ch < 0) return false;
        if (ch == '\n') break;
        if (ch != '\r' && n + 1 < cap) line[n++] = (char)ch;
    }
    line[n] = '\0';
    return true;
}

/**
 * Lit et decode le corps chunked jusqu'au terminateur. Les octets au-dela de
 * cap - 1 sont lus et jetes. @return longueur du corps, -1 si incomplet.
 */
static int chunked_read(httpd_req_t *req, char *out, size_t cap, int timeout_ms)
{
    chunk_rd_t c = {};
    c.req = req;
    c.fd = httpd_req_to_sockfd(req);
    c.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    // Socket non bloquante : httpd_recv rend alors la main sans attendre, et
    // son avertissement "error in recv : 11" (EAGAIN, attendu ici) est tu
    int fl = fcntl(c.fd, F_GETFL, 0);
    fcntl(c.fd, F_SETFL, fl | O_NONBLOCK);
    esp_log_level_t lvl = esp_log_level_get("httpd_txrx");
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);

    int total = -1;
    size_t n = 0;
    char line[24];
    // Le serveur a deja lu la ligne de taille du 1er bloc (son analyseur
    // s'arrete au premier octet de donnees) : ce qui reste commence par les
    // donnees de ce bloc, jusqu'au CRLF. Une premiere ligne faite seulement
    // de chiffres hexa est au contraire une ligne de taille (donnees pas
    // encore arrivees quand le serveur a lu les en-tetes).
    bool first = true;
    for (;;) {
        unsigned long sz;
        if (first) {
            first = false;
            static char head[256];          // tache HTTP seule
            if (!chunk_line(&c, head, sizeof(head))) break;
            size_t hl = strlen(head), k = 0;
            while (k < hl && isxdigit((unsigned char)head[k])) k++;
            if (hl == 0 || (k < hl && head[k] != ';')) {
                for (size_t j = 0; j < hl; j++) if (out && n + 1 < cap) out[n++] = head[j];
                continue;                   // donnees du 1er bloc lues, CRLF compris
            }
            sz = strtoul(head, NULL, 16);
        } else {
            if (!chunk_line(&c, line, sizeof(line))) break;
            sz = strtoul(line, NULL, 16);                    // ";extension" ignoree
        }
        if (sz == 0) {
            while (chunk_line(&c, line, sizeof(line)) && line[0]) {}   // en-tetes de fin
            total = (int)n;
            break;
        }
        bool ok = true;
        for (unsigned long k = 0; k < sz; k++) {
            int ch = chunk_getc(&c);
            if (ch < 0) { ok = false; break; }
            if (out && n + 1 < cap) out[n++] = (char)ch;
        }
        if (!ok || !chunk_line(&c, line, sizeof(line))) break;   // CRLF de fin de bloc
    }
    if (out && cap) out[n < cap ? n : cap - 1] = '\0';

    esp_log_level_set("httpd_txrx", lvl);
    fcntl(c.fd, F_SETFL, fl);
    return total;
}

// s_chunk_consumed : corps deja lu par le handler (tache HTTP seule)

static void chunked_body_end(httpd_req_t *req, bool chunked)
{
    if (!chunked) return;
    if (s_chunk_consumed) { s_chunk_consumed = false; return; }
    // Corps non lu par le handler (GET de LiXee-Assist : terminateur seul) :
    // le lire, sinon le serveur le prend pour une requete (400), et une
    // socket fermee avec des octets non lus envoie un RST qui peut faire
    // perdre la reponse au client. Il part juste apres les en-tetes : deja la,
    // ou deja lu par le serveur avec les en-tetes (rien a lire), sinon une
    // courte attente suffit. Une attente plus longue retarderait chaque
    // requete de l'application quand le serveur l'a deja lu ; un terminateur
    // plus tardif donne un 400 sans consequence (Connection: close), dont
    // l'avertissement est tu (web_server_start).
    int fd = httpd_req_to_sockfd(req);
    char buf[5];
    size_t got = 0;
    bool waited = false;
    while (got < 5) {
        int n = recv(fd, buf, 5 - got, MSG_DONTWAIT);   // rien au-dela du terminateur
        if (n > 0) { got += n; continue; }
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK) || waited) break;
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        struct timeval tv = { 0, 20 * 1000 };
        select(fd + 1, &rd, NULL, NULL, &tv);
        waited = true;
    }
}

/** Authentifie puis delegue au handler reel. */
static esp_err_t auth_dispatch(httpd_req_t *req)
{
    // Lecture depuis une autre origine : seulement le proxy local de LiXee-Assist.
    // Un "*" laissait toute page ouverte sur le reseau local lire le pont sans
    // mot de passe (sauvegarde, jeton du tunnel, code d'appairage Matter).
    cors_loopback(req);
    set_frame_headers(req);
    if (!auth_check(req)) return ESP_OK;   // 401 deja envoye

    web_handler_fn real = (web_handler_fn)req->user_ctx;
    if (!real) {
        ESP_LOGE(TAG, "Handler absent pour %s", req->uri);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No handler");
        return ESP_FAIL;
    }
    return real(req);
}

/** Trampoline commun : authentifie puis delegue au handler reel. */
static esp_err_t auth_trampoline(httpd_req_t *req)
{
    bool chunked = chunked_body_begin(req);
    esp_err_t ret = auth_dispatch(req);
    chunked_body_end(req, chunked);
    return ret;
}

/** Trampoline des pages sans authentification (connexion, deconnexion). */
static esp_err_t plain_trampoline(httpd_req_t *req)
{
    bool chunked = chunked_body_begin(req);
    esp_err_t ret = ((web_handler_fn)req->user_ctx)(req);
    chunked_body_end(req, chunked);
    return ret;
}

esp_err_t web_server_register_public(httpd_handle_t server, const httpd_uri_t *uri)
{
    if (!uri || !uri->handler) return ESP_ERR_INVALID_ARG;

    httpd_uri_t wrapped = *uri;
    wrapped.handler  = plain_trampoline;
    wrapped.user_ctx = (void *)uri->handler;
    return httpd_register_uri_handler(server, &wrapped);
}

esp_err_t web_server_register_uri(httpd_handle_t server, const httpd_uri_t *uri)
{
    if (!uri || !uri->handler) return ESP_ERR_INVALID_ARG;

    httpd_uri_t wrapped = *uri;
    wrapped.handler  = auth_trampoline;
    wrapped.user_ctx = (void *)uri->handler;
    return httpd_register_uri_handler(server, &wrapped);
}

// ============================================================================
// Servir les fichiers statiques depuis LittleFS
// ============================================================================

static const char* get_content_type(const char *path)
{
    if (strstr(path, ".html")) return "text/html";
    if (strstr(path, ".css"))  return "text/css";
    if (strstr(path, ".js"))   return "application/javascript";
    if (strstr(path, ".json")) return "application/json";
    if (strstr(path, ".png"))  return "image/png";
    if (strstr(path, ".gif"))  return "image/gif";
    if (strstr(path, ".ico"))  return "image/x-icon";
    return "application/octet-stream";
}

/**
 * Refuse toute URI capable de sortir de /littlefs/web.
 *
 * LittleFS RESOUT les ".." au lieu de les rejeter : lfs_dir_find annule la
 * composante precedente, si bien que "/../config/configWifi.json" devenait
 * "/config/configWifi.json" et servait le mot de passe WiFi en clair. Les
 * fichiers de /littlefs/config/ contiennent aussi passMQTT, passSMTP,
 * passWebPush et passHTTP, et /littlefs/db/ et /littlefs/hst/ etaient
 * accessibles de la meme facon.
 *
 * On REFUSE les ".." au lieu de normaliser le chemin : un site statique n'a
 * aucun besoin legitime de remonter, donc le rejet est plus simple et plus sur
 * qu'une normalisation qu'il faudrait prouver exacte.
 *
 * Note : esp_http_server ne decode pas le pourcent-encodage du chemin. Un
 * "%2e%2e" arrive donc litteralement et designe un nom de fichier inexistant,
 * pas une remontee : inutile de le traiter a part.
 */
static bool uri_path_is_safe(const char *uri)
{
    if (!uri || uri[0] != '/') return false;

    // Rejeter ".." uniquement en tant que composante COMPLETE de chemin :
    // un nom de fichier comme "jquery..min.js" reste legitime.
    for (const char *p = uri; *p; p++) {
        if (p[0] == '.' && p[1] == '.' &&
            (p == uri || p[-1] == '/') &&
            (p[2] == '\0' || p[2] == '/')) {
            return false;
        }
    }
    return true;
}

// Anciennes pages de la LiXee-Box -> route de l'interface (favoris, liens,
// LiXee-Assist). Les parametres de la requete suivent la route (#device?id=...).
static const struct { const char *page; const char *route; } LEGACY_PAGES[] = {
    { "/dashboard", "dashboard" },          { "/statusEnergy", "energy" },
    { "/statusEnergyTV", "energy" },        { "/statusNetwork", "network" },
    { "/statusDevices", "devices" },        { "/thermostats", "thermostats" },
    { "/configThermostats", "configThermostats" }, { "/editThermostat", "editThermostat" },
    { "/configLora", "configLora" },        { "/configLoraSettings", "configLoraSettings" },
    { "/loraOta", "loraOta" },              { "/configGeneral", "configGeneral" },
    { "/configZigbee", "configZigbee" },    { "/configHorloge", "configHorloge" },
    { "/configEnergy", "configEnergy" },    { "/configNotifications", "configNotifications" },
    { "/configGaz", "configEnergy" },       { "/configWater", "configEnergy" },
    { "/configMQTT", "mqtt" },              { "/configHTTP", "configHTTP" },
    { "/configRules", "configRules" },      { "/editRule", "editRule" },
    { "/addRule", "addRule" },              { "/configActionGroups", "configActionGroups" },
    { "/configWebPush", "webpush" },        { "/configTunnel", "configTunnel" },
    { "/configUdpClient", "configUdp" },    { "/configNotifMail", "configNotifMail" },
    { "/configWiFi", "wifi" },              { "/configDevices", "configDevices" },
    { "/configDevice", "device" },          { "/assistDevice", "assistDevice" },
    { "/update", "update" },                { "/backup", "backup" },
    { "/notifications", "notifications" },  { "/tools", "tools" },
    { "/help", "help" },                    { "/ota", "ota" },
    { "/logs", "logs" },                    { "/debugFiles", "files?dir=debug" },
    { "/configFiles", "files?dir=config" }, { "/fsbrowser", "files?dir=db" },
    { "/fsbrowserBackup", "files?dir=bk" }, { "/hst", "files?dir=hst" },
    { "/tp", "files?dir=tp" },              { "/rules", "files?dir=config&only=rules" },
    { "/javascript", "files?dir=web/js" },  { "/createDevice", "files?dir=db" },
    { "/createHistory", "files?dir=hst" },  { "/createTemplate", "files?dir=tp" },
    { "/filesManager", "files?dir=config" }, { "/reboot", "system" },
};

/** Redirection d'une ancienne page ; false si l'URI n'en est pas une. */
static bool legacy_redirect(httpd_req_t *req, const char *path)
{
    if (strcmp(path, "/web/backup.tar") == 0) {
        // Lien "Telecharger" des sauvegardes de la LiXee-Box
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "/api/maint/backup/download?name=backup.tar");
        httpd_resp_send(req, NULL, 0);
        return true;
    }
    for (size_t i = 0; i < sizeof(LEGACY_PAGES) / sizeof(LEGACY_PAGES[0]); i++) {
        if (strcmp(path, LEGACY_PAGES[i].page) != 0) continue;
        static char loc[CONFIG_HTTPD_MAX_URI_LEN + 48];   // tache HTTP seule
        const char *q = strchr(req->uri, '?');
        const char *route = LEGACY_PAGES[i].route;
        snprintf(loc, sizeof(loc), "/#%s%s%s", route, q ? (strchr(route, '?') ? "&" : "?") : "",
                 q ? q + 1 : "");
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", loc);
        httpd_resp_send(req, NULL, 0);
        return true;
    }
    return false;
}

static esp_err_t static_file_handler(httpd_req_t *req)
{
    char filepath[CONFIG_HTTPD_MAX_URI_LEN + 16];

    // Copier l'URI et supprimer la query string (?xxx) et le fragment (#xxx)
    char uri_clean[CONFIG_HTTPD_MAX_URI_LEN];
    strncpy(uri_clean, req->uri, sizeof(uri_clean) - 1);
    uri_clean[sizeof(uri_clean) - 1] = '\0';
    char *q = strchr(uri_clean, '?');
    if (q) *q = '\0';
    char *h = strchr(uri_clean, '#');
    if (h) *h = '\0';

    // Valider AVANT de construire le chemin, sur l'URI deja debarrassee de sa
    // query string et de son fragment : le controle ne porte donc que sur la
    // partie qui sera effectivement concatenee au prefixe /littlefs/web.
    if (!uri_path_is_safe(uri_clean)) {
        ESP_LOGW(TAG, "Traversee de repertoire refusee: %s", req->uri);
        httpd_resp_send_404(req);
        return ESP_FAIL;
    }

    const char *uri = uri_clean;

    // Redirect / -> /index.html
    if (strcmp(uri, "/") == 0) {
        uri = "/index.html";
    }
    // Chemin de la LiXee-Box, lu par LiXee-Assist
    if (strcmp(uri, "/agicons.js") == 0) {
        uri = "/js/agicons.js";
    }

    // Construire le chemin LittleFS
    snprintf(filepath, sizeof(filepath), "/littlefs/web%s", uri);

    // Essayer d'abord la version .gz
    char gz_path[CONFIG_HTTPD_MAX_URI_LEN + 20];
    snprintf(gz_path, sizeof(gz_path), "%s.gz", filepath);

    FILE *f = fopen(gz_path, "r");
    bool is_gzip = (f != NULL);

    if (!f) {
        f = fopen(filepath, "r");
    }

    if (!f) {
        if (legacy_redirect(req, uri)) return ESP_OK;
        // Icone absente : normal (la page essaie l'icone du modele, puis
        // celle du DeviceId, puis l'icone par defaut), pas d'avertissement (#122)
        if (strncmp(uri, "/img/icon_", 10)) ESP_LOGW(TAG, "File not found: %s (uri=%s)", filepath, req->uri);
        httpd_resp_send_404(req);
        return ESP_OK;   // reponse envoyee : ESP_FAIL fermerait la connexion
    }

    // Content-Type (base sur le chemin original, pas le .gz)
    httpd_resp_set_type(req, get_content_type(filepath));

    // Pas de cache — le proxy shelf_proxy de LiXee-Assist peut cacher
    // des reponses partielles/corrompues, ce qui oblige a rafraichir
    // plusieurs fois pour que la page se charge correctement.
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    // Forcer Connection: close — le proxy shelf_proxy auto-decompress
    // le gzip et re-encode en chunked. Sur une connexion keep-alive,
    // le stream decompresse peut ne jamais signaler sa fin, ce qui
    // bloque le WebView indefiniment. Connection: close force le proxy
    // a detecter la fin de reponse via la fermeture de la socket.
    httpd_resp_set_hdr(req, "Connection", "close");

    // Si c'est un .gz, indiquer Content-Encoding: gzip
    if (is_gzip) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    }

    // Lire le fichier entier en memoire et envoyer avec Content-Length
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (file_size <= 0 || file_size > 512 * 1024) {
        ESP_LOGE(TAG, "File too large or empty: %s (%ld bytes)", filepath, file_size);
        fclose(f);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "File too large");
        return ESP_FAIL;
    }

    char *file_buf = (char *)malloc(file_size);
    if (!file_buf) {
        ESP_LOGE(TAG, "Failed to allocate %ld bytes for %s", file_size, filepath);
        fclose(f);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    size_t read_bytes = fread(file_buf, 1, file_size, f);
    fclose(f);

    ESP_LOGD(TAG, "Serving: %s (%lu bytes%s)", uri, (unsigned long)read_bytes,
             is_gzip ? ", gzip" : "");

    esp_err_t err = httpd_resp_send(req, file_buf, read_bytes);
    free(file_buf);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_resp_send failed for %s: %s", filepath, esp_err_to_name(err));
    }

    // Forcer la fermeture de la socket apres envoi.
    // Le header "Connection: close" est un hint pour le client mais
    // esp_http_server ne ferme PAS la socket tout seul — il reste en
    // keep-alive et attend une nouvelle requete. Le proxy shelf_proxy
    // de LiXee-Assist ne detecte la fin du stream gzip decompresse
    // que via le EOF de la socket. Sans fermeture explicite, le proxy
    // attend indefiniment et le WebView bloque.
    httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));

    return err;
}

// ============================================================================
// Init
// ============================================================================

esp_err_t web_server_init(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 180;  // ~150 enregistres (API, alias de la LiXee-Box) + marge
    config.max_resp_headers = 12;   // CORS + cache + cookie + disposition
    config.stack_size = 8192;
    config.uri_match_fn = httpd_uri_match_wildcard;

    // LiXee-Assist utilise un proxy HTTP (shelf_proxy) qui ouvre
    // plusieurs connexions keep-alive en parallele. LRU purge recycle
    // la socket la plus ancienne quand toutes sont occupees.
    config.lru_purge_enable = true;
    config.send_wait_timeout = 20;   // Default=5s, augmente pour gros fichiers
    config.recv_wait_timeout = 20;   // Default=5s

    ESP_LOGI(TAG, "Starting web server on port %d", config.server_port);

    // Avertissements du serveur IDF sur des requetes de client mal formees :
    // le terminateur "0\r\n\r\n" tardif d'un GET chunked de LiXee-Assist
    // ("parse_block: incomplete (0/5) with parser error = 16" puis
    // "httpd_resp_send_err: 400"), sans consequence (Connection: close), en
    // rafale a chaque rafraichissement de l'application. Ils remplissaient le
    // journal de debug et en chassaient les autres lignes. Erreurs gardees.
    esp_log_level_set("httpd_parse", ESP_LOG_ERROR);
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);

    esp_err_t ret = httpd_start(&s_server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start web server: %s", esp_err_to_name(ret));
        return ret;
    }

    // Connexion / deconnexion : hors trampoline, accessibles sans session
    httpd_uri_t login_get = {};
    login_get.uri = "/login";  login_get.method = HTTP_GET;  login_get.handler = plain_trampoline;
    login_get.user_ctx = (void *)login_get_handler;
    httpd_uri_t login_post = {};
    login_post.uri = "/login"; login_post.method = HTTP_POST; login_post.handler = plain_trampoline;
    login_post.user_ctx = (void *)login_post_handler;
    httpd_uri_t logout = {};
    logout.uri = "/logout";    logout.method = HTTP_GET;     logout.handler = plain_trampoline;
    logout.user_ctx = (void *)logout_handler;
    httpd_register_uri_handler(s_server, &login_get);
    httpd_register_uri_handler(s_server, &login_post);
    httpd_register_uri_handler(s_server, &logout);
    httpd_uri_t opts = {};
    opts.uri = "/*";          opts.method = HTTP_OPTIONS;   opts.handler = options_handler;
    httpd_register_uri_handler(s_server, &opts);

    // Enregistrer les handlers API
    web_api_register_handlers(s_server);
    web_mcp_register(s_server);         // serveur MCP (assistants IA), jeton Bearer

    // Handler generique pour les fichiers statiques (wildcard, doit etre le dernier)
    httpd_uri_t static_uri = {
        .uri = "/*",
        .method = HTTP_GET,
        .handler = static_file_handler,
        .user_ctx = NULL,
    };
    web_server_register_uri(s_server, &static_uri);

    // Rendre l'etat de la protection visible : un serveur ouvert ne doit pas
    // l'etre silencieusement.
    const cfg_settings_t *st  = cfg_get_settings();
    const cfg_general_t  *gen = cfg_get_general();
    if (!st->enable_secure_http) {
        ESP_LOGW(TAG, "Authentification HTTP DESACTIVEE (enableSecureHttp=0) : "
                      "tous les endpoints sont anonymes");
    } else if (gen->user_http[0] == '\0' || gen->pass_http[0] == '\0') {
        ESP_LOGE(TAG, "Authentification HTTP demandee mais identifiants vides : "
                      "acces laisse ouvert");
    } else {
        ESP_LOGI(TAG, "Authentification HTTP active (Basic, utilisateur '%s')",
                 gen->user_http);
    }

    ESP_LOGI(TAG, "Web server started");
    return ESP_OK;
}

esp_err_t web_server_stop(void)
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    return ESP_OK;
}

httpd_handle_t web_server_get_handle(void)
{
    return s_server;
}
