// ============================================================================
// Action "webhook" des regles et des groupes d'actions : requete HTTP(S) vers une
// URL quelconque (Home Assistant, Jeedom, ntfy, n8n, IFTTT...).
//
// Les variables ({rule}, {value}, {device}...) sont remplacees par l'appelant
// (rules.cpp pour une regle, rules_webhook_run_simple pour un groupe ou un test),
// avec echappement URL dans l'URL et JSON dans un corps JSON. L'envoi se fait dans
// une tache dediee (pile en PSRAM, creee au premier webhook) : une URL lente ou
// injoignable ne bloque ni la tache des regles ni le serveur web.
// ============================================================================

#include "rules_internal.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *TAG = "rules_webhook";

#define WH_QUEUE_MAX     8        // requetes en attente
#define WH_RESULTS       8        // derniers resultats gardes (test, diagnostic)
#define WH_TIMEOUT_MS    8000
#define WH_RESP_MAX      200      // debut de la reponse garde pour le test
#define WH_TASK_STACK    12288    // TLS (meme taille que la tache des notifications)

typedef struct {
    uint32_t id;
    char     method[RULES_WH_METHOD_LEN];
    char     url[RULES_WH_URL_OUT];
    char     headers[RULES_WH_HDR_LEN];
    char     body[RULES_WH_BODY_OUT];
    char     origin[RULES_ORIGIN_LEN];
} wh_job_t;

typedef struct {
    uint32_t id;
    bool     done;
    int      status;              // code HTTP, 0 si pas de reponse
    int32_t  ms;                  // duree de la requete
    int64_t  when;                // heure (s depuis 1970), 0 si inconnue
    char     method[RULES_WH_METHOD_LEN];
    char     host[64];
    char     origin[RULES_ORIGIN_LEN];
    char     err[64];
    char     resp[WH_RESP_MAX];
} wh_res_t;

static SemaphoreHandle_t s_lock;
static TaskHandle_t      s_task;
static wh_job_t         *s_q;        // anneau de WH_QUEUE_MAX
static int               s_head, s_count;
static wh_job_t         *s_cur;      // requete en cours (copie hors verrou)
static wh_res_t         *s_res;      // anneau de WH_RESULTS
static int               s_res_next;
static uint32_t          s_next_id = 1;

// ----------------------------------------------------------------------------
// Echappement des variables
// ----------------------------------------------------------------------------

size_t rules_put_escaped(char *out, size_t o, size_t cap, const char *val, rules_esc_t esc)
{
    static const char HEX[] = "0123456789ABCDEF";
    if (!val) return o;
    for (const unsigned char *p = (const unsigned char *)val; *p; p++) {
        unsigned char c = *p;
        char tmp[8];
        size_t n = 0;
        if (esc == RULES_ESC_URL) {
            if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') tmp[n++] = (char)c;
            else { tmp[n++] = '%'; tmp[n++] = HEX[c >> 4]; tmp[n++] = HEX[c & 15]; }
        } else if (esc == RULES_ESC_JSON) {
            if (c == '"' || c == '\\') { tmp[n++] = '\\'; tmp[n++] = (char)c; }
            else if (c == '\n') { tmp[n++] = '\\'; tmp[n++] = 'n'; }
            else if (c == '\r') { tmp[n++] = '\\'; tmp[n++] = 'r'; }
            else if (c == '\t') { tmp[n++] = '\\'; tmp[n++] = 't'; }
            else if (c < 0x20) n = (size_t)snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            else tmp[n++] = (char)c;
        } else {
            tmp[n++] = (char)c;
        }
        if (o + n + 1 > cap) break;          // jamais de sequence coupee
        memcpy(out + o, tmp, n);
        o += n;
    }
    out[o < cap ? o : cap - 1] = '\0';
    return o;
}

rules_esc_t rules_webhook_body_esc(const char *body)
{
    while (body && (*body == ' ' || *body == '\n' || *body == '\r' || *body == '\t')) body++;
    return (body && (*body == '{' || *body == '[')) ? RULES_ESC_JSON : RULES_ESC_NONE;
}

/** Variables d'un groupe ou d'un test : {rule} (origine), {date}, {time}, {ts}. */
static void simple_subst(const char *in, const char *origin, char *out, size_t cap, rules_esc_t esc)
{
    size_t o = 0;
    char vb[96];                                   // valeur d'une {var:} (locale : appels concurrents)
    out[0] = '\0';
    for (const char *p = in; *p && o + 1 < cap;) {
        char tmp[24];
        const char *rep = NULL;
        size_t skip = 0;
        if (!strncmp(p, "{rule}", 6)) {
            rep = origin;
            skip = 6;
        } else if (!strncmp(p, "{date}", 6)) {
            rules_formatted_date(tmp, sizeof(tmp));
            rep = tmp;
            skip = 6;
        } else if (!strncmp(p, "{time}", 6)) {
            rules_formatted_date(tmp, sizeof(tmp));
            rep = strlen(tmp) >= 16 ? tmp + 11 : tmp;
            skip = 6;
        } else if (!strncmp(p, "{ts}", 4)) {
            snprintf(tmp, sizeof(tmp), "%lld", (long long)time(NULL));
            rep = tmp;
            skip = 4;
        } else if (!strncmp(p, "{var:", 5)) {
            const char *e = strchr(p, '}');
            char tok[48];
            if (e && (size_t)(e - p - 1) < sizeof(tok)) {
                memcpy(tok, p + 1, (size_t)(e - p - 1));
                tok[e - p - 1] = '\0';
                if (rules_var_token(tok, vb, sizeof(vb))) { rep = vb; skip = (size_t)(e - p + 1); }
            }
        }
        if (rep) {
            o = rules_put_escaped(out, o, cap, rep, esc);
            p += skip;
            continue;
        }
        out[o++] = *p++;
    }
    out[o < cap ? o : cap - 1] = '\0';
}

// ----------------------------------------------------------------------------
// Validation
// ----------------------------------------------------------------------------

static esp_http_client_method_t method_of(const char *m)
{
    if (!strcasecmp(m, "GET"))    return HTTP_METHOD_GET;
    if (!strcasecmp(m, "PUT"))    return HTTP_METHOD_PUT;
    if (!strcasecmp(m, "PATCH"))  return HTTP_METHOD_PATCH;
    if (!strcasecmp(m, "DELETE")) return HTTP_METHOD_DELETE;
    return HTTP_METHOD_POST;
}

bool rules_webhook_check(const rule_action_t *a, char *err, size_t errlen)
{
    static const char *const METHODS[] = { "GET", "POST", "PUT", "PATCH", "DELETE" };
    bool m_ok = false;
    for (size_t i = 0; i < sizeof(METHODS) / sizeof(METHODS[0]); i++) {
        if (!strcasecmp(a->method, METHODS[i])) m_ok = true;
    }
    if (!m_ok) {
        snprintf(err, errlen, "M\xC3\xA9thode inconnue '%s' (GET, POST, PUT, PATCH, DELETE)", a->method);
        return false;
    }
    if (strncasecmp(a->url, "http://", 7) && strncasecmp(a->url, "https://", 8)) {
        snprintf(err, errlen, "URL invalide (http:// ou https:// attendu)");
        return false;
    }
    if (strlen(a->url) < 10) {
        snprintf(err, errlen, "URL incompl\xC3\xA8te");
        return false;
    }
    return true;
}

// ----------------------------------------------------------------------------
// File et tache d'envoi
// ----------------------------------------------------------------------------

static void host_of(const char *url, char *out, size_t len)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *at = strchr(p, '@');
    const char *slash = strchr(p, '/');
    if (at && (!slash || at < slash)) p = at + 1;       // pas d'identifiants dans le journal
    size_t n = strcspn(p, "/?#");
    if (n >= len) n = len - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

typedef struct { char *buf; size_t len; } wh_body_t;

static esp_err_t wh_evt(esp_http_client_event_t *e)
{
    wh_body_t *b = (wh_body_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && b->buf && b->len + 1 < WH_RESP_MAX) {
        size_t n = (size_t)e->data_len;
        if (b->len + n >= WH_RESP_MAX) n = WH_RESP_MAX - 1 - b->len;
        memcpy(b->buf + b->len, e->data, n);
        b->len += n;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

static wh_res_t *res_slot(uint32_t id)
{
    for (int i = 0; i < WH_RESULTS; i++) {
        if (s_res[i].id == id) return &s_res[i];
    }
    return NULL;
}

/** En-tetes "Nom: valeur" (une ligne chacun). Vrai si un Content-Type est donne. */
static bool apply_headers(esp_http_client_handle_t c, char *hdrs)
{
    bool has_ct = false;
    char *save = NULL;
    for (char *line = strtok_r(hdrs, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(line, ':');
        if (!colon || colon == line) continue;
        *colon = '\0';
        char *name = line, *val = colon + 1;
        while (*name == ' ') name++;
        char *end = colon - 1;
        while (end > name && *end == ' ') *end-- = '\0';
        while (*val == ' ') val++;
        if (!*name) continue;
        if (!strcasecmp(name, "Content-Type")) has_ct = true;
        esp_http_client_set_header(c, name, val);
    }
    return has_ct;
}

static void send_one(wh_job_t *j)
{
    wh_res_t r = {};
    r.id = j->id;
    r.when = (int64_t)time(NULL);
    if (r.when < 1600000000) r.when = 0;
    strlcpy(r.method, j->method, sizeof(r.method));
    host_of(j->url, r.host, sizeof(r.host));
    strlcpy(r.origin, j->origin, sizeof(r.origin));

    char *resp = (char *)rules_psram_calloc(1, WH_RESP_MAX);
    wh_body_t b = { resp, 0 };
    esp_http_client_config_t cfg = {};
    cfg.url = j->url;
    cfg.method = method_of(j->method);
    cfg.timeout_ms = WH_TIMEOUT_MS;
    cfg.event_handler = wh_evt;
    cfg.user_data = &b;
    cfg.keep_alive_enable = false;
    cfg.user_agent = "LiXee-Box";
    cfg.buffer_size_tx = 2048;                          // ligne de requete + en-tetes
    // Redirection jamais suivie : le client renverrait les en-tetes (jeton
    // Authorization) et le corps a l'hote de destination, eventuellement en
    // http. Le 3xx est rendu tel quel : l'URL de la regle est a corriger.
    cfg.disable_auto_redirect = true;
    if (!strncasecmp(j->url, "https://", 8)) cfg.crt_bundle_attach = esp_crt_bundle_attach;

    int64_t t0 = rules_now_ms();
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        strlcpy(r.err, "URL invalide ou m\xC3\xA9moire insuffisante", sizeof(r.err));
    } else {
        bool has_ct = apply_headers(c, j->headers);
        size_t blen = strlen(j->body);
        if (blen && cfg.method != HTTP_METHOD_GET) {
            if (!has_ct) {
                esp_http_client_set_header(c, "Content-Type",
                    rules_webhook_body_esc(j->body) == RULES_ESC_JSON ? "application/json" : "text/plain; charset=utf-8");
            }
            esp_http_client_set_post_field(c, j->body, (int)blen);
        }
        esp_err_t e = esp_http_client_perform(c);
        r.status = esp_http_client_get_status_code(c);
        if (e != ESP_OK) {
            if (e == ESP_ERR_HTTP_CONNECT) strlcpy(r.err, "Connexion impossible", sizeof(r.err));
            else if (e == ESP_ERR_TIMEOUT || e == ESP_ERR_HTTP_EAGAIN) strlcpy(r.err, "Pas de r\xC3\xA9ponse (d\xC3\xA9lai d\xC3\xA9pass\xC3\xA9)", sizeof(r.err));
            else snprintf(r.err, sizeof(r.err), "%s", esp_err_to_name(e));
            r.status = 0;
        }
        esp_http_client_cleanup(c);
    }
    r.ms = (int32_t)(rules_now_ms() - t0);
    if (resp) strlcpy(r.resp, resp, sizeof(r.resp));
    free(resp);
    r.done = true;

    if (r.err[0]) ESP_LOGW(TAG, "%s %s (%s) : %s", r.method, r.host, r.origin, r.err);
    else if (r.status >= 200 && r.status < 300) ESP_LOGI(TAG, "%s %s (%s) : %d en %ld ms", r.method, r.host, r.origin, r.status, (long)r.ms);
    else ESP_LOGW(TAG, "%s %s (%s) : HTTP %d", r.method, r.host, r.origin, r.status);

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) == pdTRUE) {
        wh_res_t *slot = res_slot(r.id);
        if (slot) *slot = r;
        xSemaphoreGive(s_lock);
    }
    // Rien ne doit trainer en memoire (jeton d'un en-tete, cle dans l'URL)
    memset(j, 0, sizeof(*j));
}

static void wh_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            bool got = false;
            if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
                if (s_count > 0) {
                    *s_cur = s_q[s_head];
                    memset(&s_q[s_head], 0, sizeof(wh_job_t));
                    s_head = (s_head + 1) % WH_QUEUE_MAX;
                    s_count--;
                    got = true;
                }
                xSemaphoreGive(s_lock);
            }
            if (!got) break;
            send_one(s_cur);
        }
    }
}

static bool ensure_started(void)
{
    if (s_task) return true;
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    static bool starting = false;
    portENTER_CRITICAL(&mux);
    bool mine = !starting;
    starting = true;
    portEXIT_CRITICAL(&mux);
    if (!mine) return s_task != NULL;
    s_q = (wh_job_t *)rules_psram_calloc(WH_QUEUE_MAX, sizeof(wh_job_t));
    s_cur = (wh_job_t *)rules_psram_calloc(1, sizeof(wh_job_t));
    s_res = (wh_res_t *)rules_psram_calloc(WH_RESULTS, sizeof(wh_res_t));
    s_lock = xSemaphoreCreateMutex();
    if (!s_q || !s_cur || !s_res || !s_lock) {
        ESP_LOGE(TAG, "M\xC3\xA9moire insuffisante pour les webhooks");
        return false;
    }
    TaskHandle_t t = NULL;
    if (xTaskCreatePinnedToCoreWithCaps(wh_task, "webhook", WH_TASK_STACK, NULL, 3, &t,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "Cr\xC3\xA9" "ation de la t\xC3\xA2" "che webhook impossible");
        return false;
    }
    s_task = t;
    return true;
}

uint32_t rules_webhook_enqueue(const char *method, const char *url, const char *headers,
                               const char *body, const char *origin)
{
    if (!ensure_started()) return 0;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(100)) != pdTRUE) return 0;
    if (s_count >= WH_QUEUE_MAX) {
        xSemaphoreGive(s_lock);
        ESP_LOGW(TAG, "Webhook ignor\xC3\xA9 (file pleine) : %s", origin ? origin : "");
        return 0;
    }
    wh_job_t *j = &s_q[(s_head + s_count) % WH_QUEUE_MAX];
    memset(j, 0, sizeof(*j));
    j->id = s_next_id++;
    if (!s_next_id) s_next_id = 1;
    jcopy(j->method, sizeof(j->method), method && method[0] ? method : "POST");
    for (char *p = j->method; *p; p++) *p = (char)toupper((unsigned char)*p);
    jcopy(j->url, sizeof(j->url), url);
    jcopy(j->headers, sizeof(j->headers), headers);
    jcopy(j->body, sizeof(j->body), body);
    jcopy(j->origin, sizeof(j->origin), origin);
    // Place de resultat reservee des maintenant (le test la lit avant l'envoi)
    wh_res_t *slot = &s_res[s_res_next];
    s_res_next = (s_res_next + 1) % WH_RESULTS;
    memset(slot, 0, sizeof(*slot));
    slot->id = j->id;
    jcopy(slot->method, sizeof(slot->method), j->method);
    host_of(j->url, slot->host, sizeof(slot->host));
    jcopy(slot->origin, sizeof(slot->origin), origin);
    s_count++;
    uint32_t id = j->id;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_task);
    return id;
}

uint32_t rules_webhook_run_simple(const rule_action_t *a, const char *origin)
{
    char err[96];
    if (!rules_webhook_check(a, err, sizeof(err))) {
        ESP_LOGW(TAG, "%s : %s", origin, err);
        return 0;
    }
    char *url = (char *)rules_psram_malloc(RULES_WH_URL_OUT);
    char *body = (char *)rules_psram_malloc(RULES_WH_BODY_OUT);
    uint32_t id = 0;
    if (url && body) {
        simple_subst(a->url, origin, url, RULES_WH_URL_OUT, RULES_ESC_URL);
        simple_subst(a->message, origin, body, RULES_WH_BODY_OUT, rules_webhook_body_esc(a->message));
        id = rules_webhook_enqueue(a->method, url, a->headers, body, origin);
    }
    free(url);
    free(body);
    return id;
}

// ----------------------------------------------------------------------------
// API (bouton "Tester" de l'editeur, diagnostic)
// ----------------------------------------------------------------------------

uint32_t rules_webhook_test(const char *json, size_t len, char *err, size_t errlen)
{
    rule_action_t *a = (rule_action_t *)rules_psram_calloc(1, sizeof(rule_action_t));
    if (!a) { jcopy(err, errlen, "M\xC3\xA9moire insuffisante"); return 0; }
    uint32_t id = 0;
    cJSON *j = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsObject(j)) {
        jcopy(err, errlen, "JSON invalide");
    } else {
        // Champs du webhook lus seulement pour ce type : impose meme s'il manque
        cJSON_DeleteItemFromObject(j, "type");
        cJSON_AddStringToObject(j, "type", "webhook");
        rule_action_from_json(j, a);
        if (rules_webhook_check(a, err, errlen)) {
            id = rules_webhook_run_simple(a, "test");
            if (!id) jcopy(err, errlen, "File des webhooks pleine, r\xC3\xA9" "essayez");
        }
    }
    cJSON_Delete(j);
    memset(a, 0, sizeof(*a));
    free(a);
    return id;
}

char *rules_webhook_results_json(uint32_t id)
{
    sb_t sb;
    sb_init(&sb, 1024);
    sb_puts(&sb, "{\"webhooks\":[");
    if (s_res && s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) == pdTRUE) {
        // Du plus recent au plus ancien
        for (int k = 1; k <= WH_RESULTS; k++) {
            const wh_res_t *r = &s_res[(s_res_next - k + WH_RESULTS) % WH_RESULTS];
            if (!r->id || (id && r->id != id)) continue;
            sb_putc(&sb, '{');
            sb_kint(&sb, "id", r->id);
            sb_kbool(&sb, "done", r->done);
            sb_kint(&sb, "status", r->status);
            sb_kint(&sb, "ms", r->ms);
            sb_kint(&sb, "time", r->when);
            sb_kstr(&sb, "method", r->method);
            sb_kstr(&sb, "host", r->host);
            sb_kstr(&sb, "origin", r->origin);
            sb_kstr(&sb, "error", r->err);
            sb_kstr(&sb, "response", r->resp);
            sb_close(&sb, '}');
            sb_putc(&sb, ',');
        }
        xSemaphoreGive(s_lock);
    }
    sb_close(&sb, ']');
    sb_putc(&sb, '}');
    return sb_take(&sb);
}
