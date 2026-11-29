// ============================================================================
// Page Config > Modules : modules optionnels actives ou non, materiel detecte.
// Les interrupteurs sont ceux des pages de chaque module (memes reglages) ;
// un module inactif ne demarre ni tache ni connexion et ses menus sont masques
// (app.js, data-mod, d'apres /api/system/info "modules").
//
// GET  /api/modules   {"internalFree","psramFree",
//                      "hardware":{"zigbee","lora","ethernet"},
//                      "modules":{"matter":{"on","reboot"},"ip":{"on","devices"},
//                                 "fbx":{"on","avail"},"mcp":{"on"},
//                                 "mqtt":{"on","setup","connected"},"push":{"on","setup"}}}
// POST /api/modules   {"module":"mqtt","on":true}  -> meme reponse + "message"
//
// Matter s'applique au redemarrage ("reboot" : reglage different de celui du
// demarrage) ; les autres modules tout de suite.
// ============================================================================
#include "web_modules.h"
#include "web_server.h"
#include "web_mcp.h"
#include "ip_devices.h"
#include "packages.h"
#include "config_manager.h"
#include "mqtt_manager.h"
#include "zigate_driver.h"
#include "lora.h"
#include "eth_manager.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "WEB_MOD";

extern "C" bool main_is_matter_enabled(void);
extern "C" esp_err_t main_set_matter_enabled(bool enabled);

static bool s_matter_boot;            // reglage Matter au demarrage

static cJSON *modules_json(void)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "internalFree", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(r, "psramFree", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    eth_mgr_status_t eth = {};
    eth_mgr_get_status(&eth);
    cJSON *hw = cJSON_AddObjectToObject(r, "hardware");
    cJSON_AddBoolToObject(hw, "zigbee", zigate_is_detected());
    cJSON_AddBoolToObject(hw, "lora", lora_is_detected());
    cJSON_AddBoolToObject(hw, "ethernet", eth.detected);

    const cfg_settings_t *s = cfg_get_settings();
    const cfg_general_t *g = cfg_get_general();
    cJSON *m = cJSON_AddObjectToObject(r, "modules");
    cJSON *o;
    o = cJSON_AddObjectToObject(m, "matter");
    cJSON_AddBoolToObject(o, "on", main_is_matter_enabled());
    cJSON_AddBoolToObject(o, "reboot", main_is_matter_enabled() != s_matter_boot);
    o = cJSON_AddObjectToObject(m, "ip");
    cJSON_AddBoolToObject(o, "on", ip_devices_enabled());
    cJSON_AddNumberToObject(o, "devices", ip_devices_count());
    o = cJSON_AddObjectToObject(m, "fbx");
    cJSON_AddBoolToObject(o, "on", ip_devices_fbx_enabled());
    cJSON_AddBoolToObject(o, "avail", ip_devices_enabled());
    o = cJSON_AddObjectToObject(m, "mcp");
    cJSON_AddBoolToObject(o, "on", web_mcp_enabled());
    o = cJSON_AddObjectToObject(m, "mqtt");
    cJSON_AddBoolToObject(o, "on", s->enable_mqtt);
    cJSON_AddBoolToObject(o, "setup", g->serv_mqtt[0] != '\0');
    cJSON_AddBoolToObject(o, "connected", s->enable_mqtt && mqtt_manager_is_connected());
    o = cJSON_AddObjectToObject(m, "push");
    cJSON_AddBoolToObject(o, "on", s->enable_webpush);
    cJSON_AddBoolToObject(o, "setup", g->serv_webpush[0] != '\0');
    return r;
}

static esp_err_t send_obj(httpd_req_t *req, cJSON *o, const char *status)
{
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (status) httpd_resp_set_status(req, status);
    if (!txt) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Mémoire\"}");
    }
    esp_err_t e = httpd_resp_sendstr(req, txt);
    free(txt);
    return e;
}

static esp_err_t error_reply(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "status", "error");
    cJSON_AddStringToObject(o, "message", msg);
    return send_obj(req, o, status);
}

static esp_err_t modules_get(httpd_req_t *req)
{
    return send_obj(req, modules_json(), NULL);
}

static esp_err_t modules_post(httpd_req_t *req)
{
    char body[128];
    if (req->content_len == 0 || req->content_len >= sizeof(body))
        return error_reply(req, "400 Bad Request", "Corps JSON attendu");
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) return ESP_FAIL;
        got += (size_t)n;
    }
    body[got] = '\0';
    cJSON *in = cJSON_Parse(body);
    const cJSON *jm = cJSON_GetObjectItem(in, "module"), *jo = cJSON_GetObjectItem(in, "on");
    if (!cJSON_IsString(jm) || !cJSON_IsBool(jo)) {
        cJSON_Delete(in);
        return error_reply(req, "400 Bad Request", "Champs \"module\" et \"on\" attendus");
    }
    char mod[12];
    strlcpy(mod, jm->valuestring, sizeof(mod));
    bool on = cJSON_IsTrue(jo);
    cJSON_Delete(in);

    cfg_settings_t *s = cfg_get_settings_mut();
    const cfg_general_t *g = cfg_get_general();
    esp_err_t e = ESP_OK;
    const char *msg = NULL;
    if (!strcmp(mod, "matter")) {
        e = main_set_matter_enabled(on);
        msg = on == s_matter_boot ? (on ? "Matter actif" : "Matter inactif")
                                  : "Matter : s'appliquera au prochain redémarrage";
    } else if (!strcmp(mod, "ip")) {
        if (!on && ip_devices_fbx_enabled()) ip_devices_fbx_set_enabled(false);   // la Freebox en depend
        e = ip_devices_set_enabled(on);
        // Pilote Freebox rallume si son paquet est installe
        if (e == ESP_OK && on && packages_is_installed("freebox")) ip_devices_fbx_set_enabled(true);
        msg = on ? "Appareils IP actifs" : "Appareils IP arrêtés";
    } else if (!strcmp(mod, "fbx")) {
        e = ip_devices_fbx_set_enabled(on);
        if (e == ESP_ERR_INVALID_STATE)
            return error_reply(req, "409 Conflict", "Activer d'abord le module Appareils IP");
        msg = on ? "Freebox active" : "Freebox inactive";
    } else if (!strcmp(mod, "mcp")) {
        e = web_mcp_set_enabled(on);
        msg = on ? "Assistants IA actifs" : "Assistants IA arrêtés";
    } else if (!strcmp(mod, "mqtt")) {
        s->enable_mqtt = on;
        e = cfg_save_general();
        if (e == ESP_OK) mqtt_manager_request_reload();
        msg = !on ? "MQTT arrêté" : g->serv_mqtt[0] ? "MQTT actif" : "MQTT actif : serveur à régler";
    } else if (!strcmp(mod, "push")) {
        // Meme regle que la page Web Push : pas d'activation sans adresse de serveur
        if (on && !g->serv_webpush[0])
            return error_reply(req, "409 Conflict", "Adresse du serveur Web Push à régler d'abord");
        s->enable_webpush = on;
        e = cfg_save_general();
        msg = on ? "Notifications push actives" : "Notifications push arrêtées";
    } else {
        return error_reply(req, "404 Not Found", "Module inconnu");
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "%s -> %s : %s", mod, on ? "on" : "off", esp_err_to_name(e));
        return error_reply(req, "500 Internal Server Error",
                           e == ESP_ERR_NOT_SUPPORTED ? "Module absent de ce firmware" : "Enregistrement impossible");
    }
    ESP_LOGI(TAG, "Module %s %s", mod, on ? "active" : "desactive");
    cJSON *r = modules_json();
    cJSON_AddStringToObject(r, "status", "ok");
    cJSON_AddStringToObject(r, "message", msg);
    return send_obj(req, r, NULL);
}

void web_modules_register(httpd_handle_t server)
{
    s_matter_boot = main_is_matter_enabled();
    httpd_uri_t g = {};
    g.uri = "/api/modules";
    g.method = HTTP_GET;
    g.handler = modules_get;
    web_server_register_uri(server, &g);
    httpd_uri_t p = {};
    p.uri = "/api/modules";
    p.method = HTTP_POST;
    p.handler = modules_post;
    web_server_register_uri(server, &p);
}
