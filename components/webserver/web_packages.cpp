// ============================================================================
// Paquets (Système > Modules) : catalogue, installation, reglages.
//
// GET  /api/packages  etat (components/packages : packages_list_json)
// POST /api/packages  {"action":"install","id","settings":{}}
//                     {"action":"file","package":{...},"settings":{}}   paquet non verifie
//                     {"action":"uninstall","id"}
//                     {"action":"settings","id","settings":{}}
//                     {"action":"refresh"[,"url"]}   url : catalogue d'essai, "default" : LiXee
// Reponse : etat complet + "status" et "message". Une operation reseau
// (catalogue, telechargement) se poursuit en fond : "busy" dans l'etat.
// ============================================================================
#include "web_packages.h"
#include "web_server.h"
#include "packages.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "WEB_PKG";

#define PKG_BODY_MAX (56 * 1024)

static esp_err_t send_state(httpd_req_t *req, const char *status, const char *http_status, const char *msg)
{
    char *js = packages_list_json();
    cJSON *o = js ? cJSON_Parse(js) : cJSON_CreateObject();
    free(js);
    if (!o) o = cJSON_CreateObject();
    if (status) {
        cJSON_DeleteItemFromObject(o, "status");
        cJSON_AddStringToObject(o, "status", status);
        cJSON_DeleteItemFromObject(o, "message");
        cJSON_AddStringToObject(o, "message", msg ? msg : "");
    }
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (http_status) httpd_resp_set_status(req, http_status);
    if (!txt) return httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Mémoire\"}");
    esp_err_t e = httpd_resp_sendstr(req, txt);
    cJSON_free(txt);
    return e;
}

static esp_err_t packages_get(httpd_req_t *req) { return send_state(req, NULL, NULL, NULL); }

static const char *http_status_of(esp_err_t e)
{
    switch (e) {
    case ESP_OK:                return NULL;
    case ESP_ERR_NOT_FOUND:     return "404 Not Found";
    case ESP_ERR_INVALID_STATE: return "409 Conflict";
    case ESP_ERR_NO_MEM:        return "500 Internal Server Error";
    case ESP_FAIL:              return "500 Internal Server Error";
    default:                    return "400 Bad Request";
    }
}

static esp_err_t packages_post(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > PKG_BODY_MAX)
        return send_state(req, "error", "400 Bad Request", "Corps JSON attendu (56 Ko au plus)");
    char *body = (char *)heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
    if (!body) return send_state(req, "error", "500 Internal Server Error", "Mémoire insuffisante");
    size_t got = 0;
    int timeouts = 0;              // client muet : abandon, le serveur web n'est pas bloque
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 1) continue;
        if (n <= 0) { free(body); return ESP_FAIL; }
        got += (size_t)n;
    }
    body[got] = '\0';
    cJSON *in = cJSON_Parse(body);
    free(body);
    const char *action = cJSON_GetStringValue(cJSON_GetObjectItem(in, "action"));
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(in, "id"));
    const cJSON *settings = cJSON_GetObjectItem(in, "settings");
    char msg[192] = "";
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (!action) {
        strlcpy(msg, "Champ \"action\" attendu", sizeof(msg));
    } else if (!strcmp(action, "install")) {
        e = packages_install(id, settings, msg, sizeof(msg));
    } else if (!strcmp(action, "file")) {
        const cJSON *p = cJSON_GetObjectItem(in, "package");
        char *txt = cJSON_IsObject(p) ? cJSON_PrintUnformatted(p) : NULL;
        if (!txt && cJSON_IsString(p)) txt = strdup(p->valuestring);
        if (txt) {
            e = packages_install_text(txt, strlen(txt), settings, msg, sizeof(msg));
            cJSON_free(txt);
        } else {
            strlcpy(msg, "Champ \"package\" attendu", sizeof(msg));
        }
    } else if (!strcmp(action, "uninstall")) {
        e = packages_uninstall(id, msg, sizeof(msg));
    } else if (!strcmp(action, "settings")) {
        e = packages_set_settings(id, settings, msg, sizeof(msg));
    } else if (!strcmp(action, "refresh")) {
        e = packages_refresh(cJSON_GetStringValue(cJSON_GetObjectItem(in, "url")), msg, sizeof(msg));
    } else {
        strlcpy(msg, "Action inconnue", sizeof(msg));
    }
    ESP_LOGI(TAG, "%s %s : %s", action ? action : "?", id ? id : "", msg);   // avant cJSON_Delete : action et id y pointent
    cJSON_Delete(in);
    return send_state(req, e == ESP_OK ? "ok" : "error", http_status_of(e), msg);
}

void web_packages_register(httpd_handle_t server)
{
    httpd_uri_t g = {};
    g.uri = "/api/packages";
    g.method = HTTP_GET;
    g.handler = packages_get;
    web_server_register_uri(server, &g);
    httpd_uri_t p = {};
    p.uri = "/api/packages";
    p.method = HTTP_POST;
    p.handler = packages_post;
    web_server_register_uri(server, &p);
}
