// ============================================================================
// Routeur solaire (page #router) - logique dans components/solar_router
//
// GET  /api/router   reglages, mesure en direct, charges, appareils possibles
// POST /api/router   reglages complets {enabled, margin, onDelay, offDelay,
//                    manualPause, dayEnd, loads:[{ieee, name, power, minOn,
//                    minOff, from, to, goal, hc}]} -> etat complet + status
// POST /api/router/sim  {net, hc, seconds} simulation (mode developpeur)
// ============================================================================
#include "web_router.h"
#include "web_server.h"
#include "solar_router.h"
#include "config_manager.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

#define BODY_MAX (8 * 1024)

static esp_err_t send_state(httpd_req_t *req, const char *status, const char *http_status, const char *msg)
{
    char *js = solar_router_json();
    cJSON *o = js ? cJSON_Parse(js) : NULL;
    free(js);
    if (!o) o = cJSON_CreateObject();
    if (status) {
        cJSON_AddStringToObject(o, "status", status);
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

static esp_err_t router_get(httpd_req_t *req) { return send_state(req, NULL, NULL, NULL); }

static esp_err_t router_post(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > BODY_MAX)
        return send_state(req, "error", "400 Bad Request", "Corps JSON attendu (8 Ko au plus)");
    char *body = (char *)heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
    if (!body) return send_state(req, "error", "500 Internal Server Error", "Mémoire insuffisante");
    size_t got = 0;
    int timeouts = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 1) continue;
        if (n <= 0) { free(body); return ESP_FAIL; }
        got += (size_t)n;
    }
    body[got] = '\0';
    cJSON *in = cJSON_Parse(body);
    free(body);
    if (!cJSON_IsObject(in)) {
        cJSON_Delete(in);
        return send_state(req, "error", "400 Bad Request", "JSON invalide");
    }
    char msg[128] = "";
    esp_err_t e = solar_router_save(in, msg, sizeof(msg));
    cJSON_Delete(in);
    return send_state(req, e == ESP_OK ? "ok" : "error",
                      e == ESP_OK ? NULL : (e == ESP_ERR_INVALID_ARG ? "400 Bad Request" : "500 Internal Server Error"), msg);
}

static esp_err_t router_sim(httpd_req_t *req)
{
    if (!cfg_get_general()->developer_mode)
        return send_state(req, "error", "403 Forbidden", "Mode développeur requis (Paramètres généraux)");
    char body[160];
    if (req->content_len == 0 || req->content_len >= sizeof(body))
        return send_state(req, "error", "400 Bad Request", "Corps JSON attendu");
    int got = httpd_req_recv(req, body, req->content_len);
    if (got <= 0) return ESP_FAIL;
    body[got] = '\0';
    cJSON *in = cJSON_Parse(body);
    const cJSON *n = cJSON_GetObjectItem(in, "net"), *s = cJSON_GetObjectItem(in, "seconds");
    int secs = cJSON_IsNumber(s) ? s->valueint : 0;
    solar_router_simulate(cJSON_IsNumber(n) ? n->valueint : 0, cJSON_IsTrue(cJSON_GetObjectItem(in, "hc")),
                          cJSON_IsNumber(n) ? secs : 0);
    cJSON_Delete(in);
    return send_state(req, "ok", NULL, secs > 0 ? "Simulation active" : "Simulation terminée");
}

void web_router_register(httpd_handle_t server)
{
    httpd_uri_t sm = {};
    sm.uri = "/api/router/sim";
    sm.method = HTTP_POST;
    sm.handler = router_sim;
    web_server_register_uri(server, &sm);
    httpd_uri_t g = {};
    g.uri = "/api/router";
    g.method = HTTP_GET;
    g.handler = router_get;
    web_server_register_uri(server, &g);
    httpd_uri_t p = {};
    p.uri = "/api/router";
    p.method = HTTP_POST;
    p.handler = router_post;
    web_server_register_uri(server, &p);
}
