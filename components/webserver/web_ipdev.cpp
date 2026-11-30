// ============================================================================
// Routes des appareils IP - voir web_ipdev.h et IP_DEVICES.md
//
// GET  /api/ip/devices                      liste, etat, module actif
// GET  /api/ip/models                       modeles connus (choix manuel)
// POST /api/ip/probe   {ip,port,user,pass}  detection : modele, MAC, nom
// POST /api/ip/add     {ip,port,model,user,pass,interval,alias}
// POST /api/ip/update  {id,ip,port,model,user,pass,interval}  (pass absent : inchange)
// POST /api/ip/delete  {id,removeData}
// POST /api/ip/poll    {id}
// POST /api/ip/enable  {enabled}
// POST /api/ip/scan                         recherche sur le reseau local
// GET  /api/ip/scan                         avancement et appareils trouves
// ============================================================================
#include "web_ipdev.h"
#include "web_server.h"
#include "ip_devices.h"
#include "fbx.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "WEB_IP";

#define IP_API_PREFIX "/api/ip/"
#define BODY_MAX      1024
#define MODEL_BODY_MAX (12 * 1024)              // modele envoye par la page "Creer un modele"

static esp_err_t send_json_owned(httpd_req_t *req, char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!json) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Module IP indisponible\"}");
    }
    esp_err_t err = httpd_resp_sendstr(req, json);
    free(json);
    return err;
}

static esp_err_t send_result(httpd_req_t *req, bool ok, const char *msg, const char *id)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "status", ok ? "ok" : "error");
    cJSON_AddBoolToObject(o, "ok", ok);
    if (msg && msg[0]) cJSON_AddStringToObject(o, "message", msg);
    if (id && id[0]) cJSON_AddStringToObject(o, "id", id);
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!ok) httpd_resp_set_status(req, "400 Bad Request");
    return send_json_owned(req, txt);
}

static bool sub_is_model(httpd_req_t *req);

static cJSON *read_json(httpd_req_t *req)
{
    // Corps en PSRAM : un modele depasse largement 1 Ko (pile HTTP de 8 Ko)
    size_t max = sub_is_model(req) ? MODEL_BODY_MAX : BODY_MAX;
    if (req->content_len == 0 || req->content_len > max) return NULL;
    char *buf = (char *)heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (char *)malloc(req->content_len + 1);
    if (!buf) return NULL;
    size_t got = 0;
    int timeouts = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) continue;
        if (r <= 0) { free(buf); return NULL; }
        got += (size_t)r;
    }
    buf[got] = '\0';
    cJSON *j = cJSON_Parse(buf);
    free(buf);
    return j;
}

static bool sub_is(httpd_req_t *req, const char *name);
static bool sub_is_model(httpd_req_t *req) { return sub_is(req, "model"); }

static const char *jstr(const cJSON *j, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(j, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static int jint(const cJSON *j, const char *k, int def)
{
    const cJSON *v = cJSON_GetObjectItem(j, k);
    if (cJSON_IsNumber(v)) return v->valueint;
    if (cJSON_IsString(v) && v->valuestring[0]) return atoi(v->valuestring);
    return def;
}

static uint64_t jid(const cJSON *j)
{
    const char *s = jstr(j, "id");
    return s ? strtoull(s, NULL, 16) : 0;
}

static const char *sub_path(httpd_req_t *req)
{
    const char *p = req->uri + strlen(IP_API_PREFIX);
    return p;
}

static bool sub_is(httpd_req_t *req, const char *name)
{
    const char *p = sub_path(req);
    size_t n = strlen(name);
    return strncmp(p, name, n) == 0 && (p[n] == '\0' || p[n] == '?');
}

static esp_err_t ip_get_handler(httpd_req_t *req)
{
    if (sub_is(req, "devices")) return send_json_owned(req, ip_devices_list_json());
    if (sub_is(req, "models"))  return send_json_owned(req, ip_devices_models_json());
    if (sub_is(req, "scan"))    return send_json_owned(req, ip_devices_scan_json());
    if (sub_is(req, "fbx/status")) {
        // Page Freebox : acces, version de l'API, droit "reglages", derniere erreur
        cJSON *o = cJSON_CreateObject();
        fbx_status_json(o);
        cJSON_AddBoolToObject(o, "module", ip_devices_enabled());
        char *txt = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        return send_json_owned(req, txt);
    }
    if (sub_is(req, "fbx/hosts")) {
        char *h = fbx_hosts_json();
        return send_json_owned(req, h ? h : strdup("null"));
    }
    if (sub_is(req, "model")) {
        // GET /api/ip/model?key= : definition d'un modele (personnel, sinon livre)
        char q[96], key[40] = "";
        if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) httpd_query_key_value(q, "key", key, sizeof(key));
        char *js = ip_devices_model_json(key);
        if (!js) {
            httpd_resp_set_status(req, "404 Not Found");
            return httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Mod\u00e8le inconnu\"}");
        }
        return send_json_owned(req, js);
    }
    httpd_resp_set_status(req, "404 Not Found");
    return httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Route inconnue\"}");
}

static esp_err_t ip_post_handler(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return send_result(req, false, "Corps JSON attendu", NULL);
    esp_err_t ret;
    char err[96] = "";

    if (sub_is(req, "enable")) {
        bool on = cJSON_IsTrue(cJSON_GetObjectItem(j, "enabled"));
        esp_err_t e = ip_devices_set_enabled(on);
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? (on ? "Module IP actif" : "Module IP arr\u00eat\u00e9")
                                                        : "Module IP non disponible", NULL);
    } else if (sub_is(req, "scan")) {
        esp_err_t e = ip_devices_scan_start();
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Recherche lancée" :
                          e == ESP_ERR_INVALID_STATE ? "Recherche déjà en cours ou module inactif" : "Mémoire insuffisante", NULL);
    } else if (sub_is(req, "probe")) {
        const char *ip = jstr(j, "ip");
        ret = send_json_owned(req, ip_devices_probe_json(ip ? ip : "", (uint16_t)jint(j, "port", 80),
                                                         jstr(j, "user"), jstr(j, "pass")));
    } else if (sub_is(req, "add")) {
        uint64_t ieee = 0;
        const char *ip = jstr(j, "ip");
        esp_err_t e = ip_devices_add(ip ? ip : "", (uint16_t)jint(j, "port", 80), jstr(j, "model"),
                                     jstr(j, "user"), jstr(j, "pass"), jint(j, "interval", 15),
                                     jstr(j, "alias"), &ieee, err, sizeof(err));
        char id[20] = "";
        if (e == ESP_OK) snprintf(id, sizeof(id), "%016llX", (unsigned long long)ieee);
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Appareil ajout\u00e9" : err, id);
    } else if (sub_is(req, "update")) {
        // Mot de passe absent du corps : inchange ; chaine vide : efface
        esp_err_t e = ip_devices_update(jid(j), jstr(j, "ip"), (uint16_t)jint(j, "port", 0), jstr(j, "model"),
                                        jstr(j, "user"), jstr(j, "pass"), jint(j, "interval", 0),
                                        err, sizeof(err));
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Appareil modifi\u00e9" : err, NULL);
    } else if (sub_is(req, "delete")) {
        esp_err_t e = ip_devices_remove(jid(j), cJSON_IsTrue(cJSON_GetObjectItem(j, "removeData")));
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Appareil supprim\u00e9" : "Appareil inconnu", NULL);
    } else if (!strncmp(req->uri + strlen(IP_API_PREFIX), "fbx/", 4) && !ip_devices_fbx_enabled()) {
        ret = send_result(req, false, "Paquet Freebox non install\u00e9 : l'installer dans Système > Modules", NULL);
    } else if (sub_is(req, "fbx/setup")) {
        // Adresse de la Freebox, puis appareil "Freebox" ajoute (detection par /api_version)
        const char *host = jstr(j, "host");
        if (!host || !host[0]) host = "mafreebox.freebox.fr";
        if (!ip_devices_enabled()) {
            ret = send_result(req, false, "Activer d'abord le module Appareils IP", NULL);
        } else if (fbx_set_host(host) != ESP_OK) {
            ret = send_result(req, false, "Adresse invalide", NULL);
        } else {
            uint64_t ieee = 0;
            esp_err_t e = ip_devices_add(host, 80, "Freebox", NULL, NULL, 30, jstr(j, "alias"), &ieee, err, sizeof(err));
            char id[20] = "";
            if (e == ESP_OK) snprintf(id, sizeof(id), "%016llX", (unsigned long long)ieee);
            bool known = e == ESP_ERR_INVALID_STATE;                  // deja ajoutee : adresse simplement enregistree
            ret = send_result(req, e == ESP_OK || known, e == ESP_OK ? "Freebox ajout\u00e9e" : known ? "Freebox d\u00e9j\u00e0 ajout\u00e9e" : err, id);
            if (known) err[0] = '\0';
        }
    } else if (sub_is(req, "fbx/authorize")) {
        esp_err_t e = ip_devices_fbx_op(FBX_OP_AUTHORIZE);
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Demande envoy\u00e9e : validez sur l'\u00e9cran de la Freebox"
                                                        : "Module Appareils IP arr\u00eat\u00e9", NULL);
    } else if (sub_is(req, "fbx/hosts")) {
        esp_err_t e = ip_devices_fbx_op(FBX_OP_HOSTS);
        ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Actualisation demand\u00e9e" : "Module Appareils IP arr\u00eat\u00e9", NULL);
    } else if (sub_is(req, "fbx/track")) {
        // Suivi de presence d'un appareil du reseau (telephone) : appareil "Freebox-Presence"
        const char *ref = jstr(j, "ref"), *mac = jstr(j, "mac");
        if (cJSON_IsTrue(cJSON_GetObjectItem(j, "on"))) {
            uint64_t ieee = 0;
            esp_err_t e = ip_devices_add_ref(fbx_host(), "Freebox-Presence", ref, mac, jstr(j, "name"), 30, &ieee, err, sizeof(err));
            char id[20] = "";
            if (e == ESP_OK) snprintf(id, sizeof(id), "%016llX", (unsigned long long)ieee);
            ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Pr\u00e9sence suivie" : err, id);
        } else {
            esp_err_t e = ip_devices_remove(ip_devices_mac_key(mac), true);
            ret = send_result(req, e == ESP_OK, e == ESP_OK ? "Suivi arr\u00eat\u00e9" : "Appareil non suivi", NULL);
        }
    } else if (sub_is(req, "fbx/config")) {
        int away = jint(j, "awayMin", 0);
        if (away > 0) fbx_set_away_min(away);
        ret = send_result(req, true, "R\u00e9glage enregistr\u00e9", NULL);
    } else if (sub_is(req, "fbx/forget")) {
        fbx_forget();
        ret = send_result(req, true, "Acc\u00e8s oubli\u00e9 : r\u00e9voquez aussi LiXee-Box dans Freebox OS", NULL);
    } else if (sub_is(req, "fetch")) {
        // Page "Creer un modele" : GET d'une URL de l'appareil (reseau local), corps et duree
        const char *ip = jstr(j, "ip"), *path = jstr(j, "path");
        int64_t t0 = esp_timer_get_time();
        char *body = ip_devices_fetch(ip ? ip : "", (uint16_t)jint(j, "port", 80), path ? path : "", jstr(j, "auth"),
                                      jstr(j, "user"), jstr(j, "pass"), err, sizeof(err));
        int ms = (int)((esp_timer_get_time() - t0) / 1000);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", body != NULL);
        cJSON_AddNumberToObject(o, "ms", ms);
        if (body) {
            cJSON_AddNumberToObject(o, "size", (double)strlen(body));
            cJSON *parsed = cJSON_Parse(body);
            if (parsed) cJSON_AddItemToObject(o, "json", parsed);
            else cJSON_AddStringToObject(o, "text", body);
            free(body);
        } else {
            cJSON_AddStringToObject(o, "message", err);
        }
        err[0] = '\0';                                    // echec de l'appareil : pas un avertissement de la box
        char *txt = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        ret = send_json_owned(req, txt);
    } else if (sub_is(req, "model")) {
        // Page "Creer un modele" : {key, model} -> tpu/ip.json
        const cJSON *m = cJSON_GetObjectItem(j, "model");
        char *txt = cJSON_IsObject(m) ? cJSON_PrintUnformatted(m) : NULL;
        char sum[320] = "Mod\u00e8le attendu";
        esp_err_t e = txt ? ip_devices_save_model(jstr(j, "key"), txt, sum, sizeof(sum)) : ESP_ERR_INVALID_ARG;
        cJSON_free(txt);
        ret = send_result(req, e == ESP_OK, sum, NULL);
    } else if (sub_is(req, "poll")) {
        uint64_t id = jid(j);
        bool known = ip_devices_is_ip(id);
        if (known) ip_devices_poll_now(id);
        ret = send_result(req, known, known ? "Relev\u00e9 demand\u00e9" : "Appareil inconnu", NULL);
    } else {
        httpd_resp_set_status(req, "404 Not Found");
        ret = httpd_resp_sendstr(req, "{\"status\":\"error\",\"message\":\"Route inconnue\"}");
    }
    cJSON_Delete(j);
    if (err[0]) ESP_LOGW(TAG, "%s : %s", req->uri, err);
    return ret;
}

void web_ipdev_register(httpd_handle_t server)
{
    httpd_uri_t g = {};
    g.uri = IP_API_PREFIX "*";
    g.method = HTTP_GET;
    g.handler = ip_get_handler;
    web_server_register_uri(server, &g);

    httpd_uri_t p = {};
    p.uri = IP_API_PREFIX "*";
    p.method = HTTP_POST;
    p.handler = ip_post_handler;
    web_server_register_uri(server, &p);
}
