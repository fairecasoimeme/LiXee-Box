// ============================================================================
// Passerelle OCPP 1.6J (page #ocpp) - protocole dans components/ocpp
//
// WS   /ocpp/<id>    point d'acces des bornes (sous-protocole "ocpp1.6"),
//                    hors session de la box (une borne ne se connecte pas
//                    comme un utilisateur), refuse par le tunnel ; protege par
//                    l'approbation de la borne et son mot de passe OCPP.
// GET  /api/ocpp     etat des bornes
// POST /api/ocpp     {action, id, name, password, value} : approve, reject,
//                    unblock, delete, settings, start, stop, limit, reset,
//                    enable (value = courant max), disable (0 A, session gardee) ;
//                    settings accepte aussi circuit, minA, maxA, matterEvse
// ============================================================================
#include "web_ocpp.h"
#include "web_server.h"
#include "web_tunnel.h"
#include "ocpp.h"

#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/sockets.h"

#include <stdio.h>
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "WEB_OCPP";

#define FRAME_MAX 8192

// ESP-IDF 5.5.5 n'appelle plus le handler a l'ouverture d'un WebSocket : sans
// ws_post_handshake_cb, aucune borne ne s'enregistre (#205)
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 5) && ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0) && \
    !defined(CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT)
#error "ESP-IDF 5.5.5 : CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y est necessaire aux bornes OCPP (#205)"
#endif

// ----------------------------------------------------------------------------
// WebSocket des bornes
// ----------------------------------------------------------------------------

static esp_err_t ws_send(void *hd, int fd, const char *text)
{
    httpd_ws_frame_t f = {};
    f.type = HTTPD_WS_TYPE_TEXT;
    f.final = true;
    f.payload = (uint8_t *)text;
    f.len = strlen(text);
    return httpd_ws_send_frame_async((httpd_handle_t)hd, fd, &f);
}

static bool ws_alive(void *hd, int fd)
{
    return httpd_ws_get_fd_info((httpd_handle_t)hd, fd) == HTTPD_WS_CLIENT_WEBSOCKET;
}

static void ws_close(void *hd, int fd)
{
    httpd_sess_trigger_close((httpd_handle_t)hd, fd);
}

static void peer_ip(int fd, char *out, size_t len)
{
    struct sockaddr_storage a = {};
    socklen_t n = sizeof(a);
    out[0] = '\0';
    if (getpeername(fd, (struct sockaddr *)&a, &n) != 0) return;
    if (a.ss_family == AF_INET) {
        inet_ntop(AF_INET, &((struct sockaddr_in *)&a)->sin_addr, out, len);
    } else if (a.ss_family == AF_INET6) {
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&a;
        // IPv4 vue en IPv6 (::ffff:a.b.c.d) : forme IPv4
        if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
            struct in_addr v4;
            memcpy(&v4, &s6->sin6_addr.s6_addr[12], 4);
            inet_ntop(AF_INET, &v4, out, len);
        } else {
            inet_ntop(AF_INET6, &s6->sin6_addr, out, len);
        }
    }
}

/** Poignee de main WebSocket faite : borne connue, approuvee ou nouvelle. ESP_FAIL : connexion fermee. */
static esp_err_t ocpp_ws_opened(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    char cpid[40] = "", auth[128] = "", ip[48], why[64] = "";
    const char *p = req->uri + strlen("/ocpp/");
    size_t n = strcspn(p, "/?");
    if (n < sizeof(cpid)) { memcpy(cpid, p, n); cpid[n] = '\0'; }
    if (web_tunnel_req_is_tunnel(req)) {
        ESP_LOGW(TAG, "%s : connexion par le tunnel refusee", cpid);
        return ESP_FAIL;
    }
    if (httpd_req_get_hdr_value_str(req, "Authorization", auth, sizeof(auth)) != ESP_OK) auth[0] = '\0';
    peer_ip(fd, ip, sizeof(ip));
    if (!ocpp_ws_open(req->handle, fd, cpid, ip, auth[0] ? auth : NULL, why, sizeof(why))) {
        ESP_LOGW(TAG, "Borne %s (%s) refusee : %s", cpid, ip, why);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t ocpp_ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) return ocpp_ws_opened(req);   // ouverture, jusqu'a ESP-IDF 5.5.4
    int fd = httpd_req_to_sockfd(req);
    httpd_ws_frame_t f = {};
    esp_err_t e = httpd_ws_recv_frame(req, &f, 0);
    if (e != ESP_OK) return e;
    if (f.type == HTTPD_WS_TYPE_CLOSE) { ocpp_ws_closed(fd); return ESP_OK; }
    if (f.len == 0) return ESP_OK;
    if (f.len > FRAME_MAX) { ESP_LOGW(TAG, "Trame de %u octets refusee", (unsigned)f.len); return ESP_FAIL; }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(f.len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return ESP_ERR_NO_MEM;
    f.payload = buf;
    e = httpd_ws_recv_frame(req, &f, f.len);
    if (e == ESP_OK && f.type == HTTPD_WS_TYPE_TEXT) {
        buf[f.len] = '\0';
        ocpp_ws_rx(fd, (const char *)buf, f.len);
    }
    free(buf);
    return e;
}

// ----------------------------------------------------------------------------
// API de la page
// ----------------------------------------------------------------------------

// Adresse locale de la box (Ethernet, sinon Wi-Fi) : l'adresse a saisir dans la
// borne, meme quand la page est ouverte par l'URL distante (tunnel)
static void local_ip(char *out, size_t len)
{
    static const char *const KEYS[] = { "ETH_DEF", "WIFI_STA_DEF" };
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(KEYS) / sizeof(KEYS[0]); i++) {
        esp_netif_t *nif = esp_netif_get_handle_from_ifkey(KEYS[i]);
        esp_netif_ip_info_t ii;
        if (nif && esp_netif_get_ip_info(nif, &ii) == ESP_OK && ii.ip.addr) {
            snprintf(out, len, IPSTR, IP2STR(&ii.ip));
            return;
        }
    }
}

static esp_err_t send_state(httpd_req_t *req, const char *status, const char *http_status, const char *msg)
{
    char *js = ocpp_json();
    cJSON *o = js ? cJSON_Parse(js) : NULL;
    free(js);
    if (!o) o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "wsPath", "/ocpp/");
    char ip[16];
    local_ip(ip, sizeof(ip));
    if (ip[0]) cJSON_AddStringToObject(o, "localIp", ip);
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

static esp_err_t api_get(httpd_req_t *req) { return send_state(req, NULL, NULL, NULL); }

static esp_err_t api_post(httpd_req_t *req)
{
    char body[512];
    if (req->content_len == 0 || req->content_len >= sizeof(body))
        return send_state(req, "error", "400 Bad Request", "Corps JSON attendu");
    int got = 0, timeouts = 0;
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 1) continue;
        if (n <= 0) return ESP_FAIL;
        got += n;
    }
    body[got] = '\0';
    cJSON *in = cJSON_Parse(body);
    const char *action = cJSON_GetStringValue(cJSON_GetObjectItem(in, "action"));
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(in, "id"));
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(in, "name"));
    const cJSON *pw = cJSON_GetObjectItem(in, "password");
    const cJSON *v = cJSON_GetObjectItem(in, "value");
    char msg[128] = "";
    esp_err_t e = ESP_OK;
    // Reglages : courants (et option borne Matter) verifies avant le nom
    const cJSON *ci = cJSON_GetObjectItem(in, "circuit"), *mi = cJSON_GetObjectItem(in, "minA"),
                *ma = cJSON_GetObjectItem(in, "maxA"), *me = cJSON_GetObjectItem(in, "matterEvse");
    if (action && !strcmp(action, "settings") && cJSON_IsNumber(ci) && cJSON_IsNumber(mi) && cJSON_IsNumber(ma))
        e = ocpp_set_currents(id, ci->valueint, mi->valueint, ma->valueint, cJSON_IsBool(me) ? cJSON_IsTrue(me) : -1,
                              msg, sizeof(msg));
    if (e == ESP_OK)
        e = ocpp_do(action, id, name, cJSON_IsString(pw) ? pw->valuestring : NULL,
                    cJSON_IsNumber(v) ? v->valueint : 0, msg, sizeof(msg));
    cJSON_Delete(in);
    return send_state(req, e == ESP_OK ? "ok" : "error",
                      e == ESP_OK ? NULL : (e == ESP_ERR_NOT_FOUND ? "404 Not Found" : "400 Bad Request"), msg);
}

void web_ocpp_register(httpd_handle_t server)
{
    ocpp_set_transport(ws_send, ws_alive, ws_close);

    // Point d'acces des bornes : enregistre sans la session de la box
    httpd_uri_t ws = {};
    ws.uri = "/ocpp/*";
    ws.method = HTTP_GET;
    ws.handler = ocpp_ws_handler;
    ws.is_websocket = true;
    ws.supported_subprotocol = "ocpp1.6";
#ifdef CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
    ws.ws_post_handshake_cb = ocpp_ws_opened;                  // ouverture, depuis ESP-IDF 5.5.5
#endif
    if (httpd_register_uri_handler(server, &ws) != ESP_OK) ESP_LOGE(TAG, "Point d'acces /ocpp/ non enregistre");

    httpd_uri_t g = {};
    g.uri = "/api/ocpp";
    g.method = HTTP_GET;
    g.handler = api_get;
    web_server_register_uri(server, &g);
    httpd_uri_t p = {};
    p.uri = "/api/ocpp";
    p.method = HTTP_POST;
    p.handler = api_post;
    web_server_register_uri(server, &p);
}
