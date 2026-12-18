// ============================================================================
// Page Système > Modules : modules optionnels actives ou non, materiel detecte.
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
#include "solar_router.h"
#include "ocpp.h"
#include "config_manager.h"
#include "mqtt_manager.h"
#include "zigate_driver.h"
#include "zigate_health.h"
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

cJSON *web_modules_json(void)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "internalFree", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(r, "psramFree", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    eth_mgr_status_t eth = {};
    eth_mgr_get_status(&eth);
    cJSON *hw = cJSON_AddObjectToObject(r, "hardware");
    cJSON_AddBoolToObject(hw, "zigbee", zigate_is_detected());
    {
        // Clé muette (#125) : depuis quand, relance en cours ou non
        zigate_health_t zh;
        zigate_health_get(&zh);
        cJSON_AddBoolToObject(hw, "zigbeeMute", zh.state == ZH_MUTE);
        cJSON_AddNumberToObject(hw, "zigbeeMuteFor", zh.mute_for);
        cJSON_AddNumberToObject(hw, "zigbeeResets", zh.attempts);
        cJSON_AddBoolToObject(hw, "zigbeeCanReset", zh.can_reset);
        // Reseau sourd (#156) : la clé repond, plus aucun appareil entendu
        cJSON_AddBoolToObject(hw, "zigbeeDeaf", zh.deaf);
        cJSON_AddNumberToObject(hw, "zigbeeDeafFor", zh.deaf_for);
    }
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
    o = cJSON_AddObjectToObject(m, "router");
    cJSON_AddBoolToObject(o, "on", solar_router_enabled());
    o = cJSON_AddObjectToObject(m, "ocpp");
    cJSON_AddBoolToObject(o, "on", ocpp_enabled());
    cJSON_AddBoolToObject(o, "avail", ip_devices_enabled());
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
    return send_obj(req, web_modules_json(), NULL);
}

static esp_err_t modules_post(httpd_req_t *req)
{
    char body[128];
    if (req->content_len == 0 || req->content_len >= sizeof(body))
        return error_reply(req, "400 Bad Request", "Corps JSON attendu");
    size_t got = 0;
    int timeouts = 0;              // client muet : abandon, le serveur web n'est pas bloque
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 1) continue;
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
        if (e == ESP_ERR_INVALID_STATE)
            return error_reply(req, "409 Conflict", "Définir d'abord un mot de passe (Système › Sécurité)");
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
    } else if (!strcmp(mod, "ocpp")) {
        e = ocpp_set_enabled(on);
        if (e == ESP_ERR_INVALID_STATE)
            return error_reply(req, "409 Conflict", "Activer d'abord le module Appareils IP");
        msg = on ? "Bornes OCPP actives" : "Bornes OCPP arrêtées";
    } else if (!strcmp(mod, "router")) {
        e = solar_router_set_enabled(on);
        msg = on ? "Routeur solaire actif" : "Routeur solaire arrêté";
    } else {
        return error_reply(req, "404 Not Found", "Module inconnu");
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "%s -> %s : %s", mod, on ? "on" : "off", esp_err_to_name(e));
        return error_reply(req, "500 Internal Server Error",
                           e == ESP_ERR_NOT_SUPPORTED ? "Module absent de ce firmware" : "Enregistrement impossible");
    }
    ESP_LOGI(TAG, "Module %s %s", mod, on ? "active" : "desactive");
    cJSON *r = web_modules_json();
    cJSON_AddStringToObject(r, "status", "ok");
    cJSON_AddStringToObject(r, "message", msg);
    return send_obj(req, r, NULL);
}

// ----------------------------------------------------------------------------
// GET /api/system/memory : ou part la RAM interne (diagnostic).
//  - "internal" : total, libre, plus grand bloc, minimum atteint ;
//  - "tasks" : pile de chaque tache (taille du bloc du tas qui la contient,
//    0 si statique), en PSRAM ou non, marge jamais utilisee ;
//  - "blocks" : blocs utilises du tas interne par taille, et les plus gros
//    (proprietaire : pile ou TCB d'une tache si reconnu).
// ----------------------------------------------------------------------------
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_private/freertos_debug.h"
#include "esp_memory_utils.h"

#define MEM_TASKS  48
#define MEM_TOP    24

typedef struct { uintptr_t ptr; size_t size; } mem_blk_t;
typedef struct {
    mem_blk_t top[MEM_TOP];
    int       ntop;
    size_t    used, count, bsz[5], bcnt[5];
    const uintptr_t *stk; const char *const *stkname; int nstk;   // piles des taches (recherche du bloc)
    size_t   *stksize;
    struct { intptr_t start, end; size_t used, free; } heaps[12];      // regions du tas (reserve DMA...)
    int       nheaps;
} mem_walk_t;

static bool mem_walk_cb(walker_heap_into_t hi, walker_block_info_t b, void *u)
{
    mem_walk_t *w = (mem_walk_t *)u;
    int h = 0;
    while (h < w->nheaps && w->heaps[h].start != hi.start) h++;
    if (h == w->nheaps && h < 12) { w->heaps[h].start = hi.start; w->heaps[h].end = hi.end; w->nheaps++; }
    if (h < 12) { if (b.used) w->heaps[h].used += b.size; else w->heaps[h].free += b.size; }
    if (!b.used) return true;
    w->used += b.size;
    w->count++;
    static const size_t LIM[] = { 64, 256, 1024, 4096, SIZE_MAX };
    for (int i = 0; i < 5; i++) if (b.size <= LIM[i]) { w->bsz[i] += b.size; w->bcnt[i]++; break; }
    uintptr_t p = (uintptr_t)b.ptr;
    for (int i = 0; i < w->nstk; i++) if (w->stk[i] >= p && w->stk[i] < p + b.size) w->stksize[i] = b.size;
    // Plus gros blocs (tri par insertion)
    int k = w->ntop < MEM_TOP ? w->ntop++ : MEM_TOP - 1;
    if (k == MEM_TOP - 1 && w->ntop == MEM_TOP && w->top[k].size >= b.size) return true;
    while (k > 0 && w->top[k - 1].size < b.size) { w->top[k] = w->top[k - 1]; k--; }
    w->top[k].ptr = p;
    w->top[k].size = b.size;
    return true;
}

static esp_err_t memory_get(httpd_req_t *req)
{
    TaskSnapshot_t *snap = (TaskSnapshot_t *)heap_caps_calloc(MEM_TASKS, sizeof(TaskSnapshot_t), MALLOC_CAP_SPIRAM);
    uintptr_t *stk = (uintptr_t *)heap_caps_calloc(MEM_TASKS, sizeof(uintptr_t), MALLOC_CAP_SPIRAM);
    uintptr_t *tcb = (uintptr_t *)heap_caps_calloc(MEM_TASKS, sizeof(uintptr_t), MALLOC_CAP_SPIRAM);
    size_t *stksize = (size_t *)heap_caps_calloc(MEM_TASKS, sizeof(size_t), MALLOC_CAP_SPIRAM);
    const char **names = (const char **)heap_caps_calloc(MEM_TASKS, sizeof(char *), MALLOC_CAP_SPIRAM);
    mem_walk_t *w = (mem_walk_t *)heap_caps_calloc(1, sizeof(mem_walk_t), MALLOC_CAP_SPIRAM);
    if (!snap || !stk || !tcb || !stksize || !names || !w) {
        free(snap); free(stk); free(tcb); free(stksize); free(names); free(w);
        return error_reply(req, "500 Internal Server Error", "Mémoire");
    }
    UBaseType_t tcb_size = 0;
    uxTaskGetSnapshotAll(snap, 1, &tcb_size);          // taille d'un TCB seulement
    // Copies faites par le noyau (nom, base de pile, marge) : une tache qui
    // se termine pendant la requete ne laisse aucun pointeur perime
    TaskStatus_t *ts = (TaskStatus_t *)heap_caps_calloc(MEM_TASKS, sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    char (*nbuf)[configMAX_TASK_NAME_LEN] = (char (*)[configMAX_TASK_NAME_LEN])heap_caps_calloc(MEM_TASKS, configMAX_TASK_NAME_LEN, MALLOC_CAP_SPIRAM);
    uint32_t *hwm = (uint32_t *)heap_caps_calloc(MEM_TASKS, sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    int n = ts && nbuf && hwm ? (int)uxTaskGetSystemState(ts, MEM_TASKS, NULL) : 0;
    for (int i = 0; i < n; i++) {
        strlcpy(nbuf[i], ts[i].pcTaskName ? ts[i].pcTaskName : "?", configMAX_TASK_NAME_LEN);
        names[i] = nbuf[i];
        stk[i] = (uintptr_t)ts[i].pxStackBase;
        tcb[i] = (uintptr_t)ts[i].xHandle;              // adresse comparee seulement, jamais lue
        hwm[i] = ts[i].usStackHighWaterMark;
    }
    free(ts);
    w->stk = stk; w->stkname = names; w->nstk = n; w->stksize = stksize;
    heap_caps_walk(MALLOC_CAP_INTERNAL, mem_walk_cb, w);

    cJSON *o = cJSON_CreateObject();
    cJSON *in = cJSON_AddObjectToObject(o, "internal");
    cJSON_AddNumberToObject(in, "total", (double)heap_caps_get_total_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(in, "free", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(in, "largest", (double)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(in, "minFree", (double)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(in, "used", (double)w->used);
    cJSON_AddNumberToObject(in, "usedBlocks", (double)w->count);
    cJSON_AddNumberToObject(in, "dmaFree", (double)heap_caps_get_free_size(MALLOC_CAP_DMA));
    cJSON_AddNumberToObject(in, "tcbSize", (double)tcb_size);
    cJSON *hp = cJSON_AddArrayToObject(o, "heaps");
    for (int i = 0; i < w->nheaps; i++) {
        cJSON *x = cJSON_CreateObject();
        char a[12];
        snprintf(a, sizeof(a), "%08X", (unsigned)w->heaps[i].start);
        cJSON_AddStringToObject(x, "start", a);
        cJSON_AddNumberToObject(x, "size", (double)(w->heaps[i].end - w->heaps[i].start));
        cJSON_AddNumberToObject(x, "used", (double)w->heaps[i].used);
        cJSON_AddNumberToObject(x, "free", (double)w->heaps[i].free);
        cJSON_AddBoolToObject(x, "dma", esp_ptr_dma_capable((void *)w->heaps[i].start));
        cJSON_AddItemToArray(hp, x);
    }
    cJSON *bk = cJSON_AddArrayToObject(o, "bySize");
    static const char *const LAB[] = { "<=64", "<=256", "<=1K", "<=4K", ">4K" };
    for (int i = 0; i < 5; i++) {
        cJSON *b = cJSON_CreateObject();
        cJSON_AddStringToObject(b, "size", LAB[i]);
        cJSON_AddNumberToObject(b, "count", (double)w->bcnt[i]);
        cJSON_AddNumberToObject(b, "bytes", (double)w->bsz[i]);
        cJSON_AddItemToArray(bk, b);
    }
    size_t stk_int = 0;
    cJSON *ta = cJSON_AddArrayToObject(o, "tasks");
    for (int i = 0; i < n; i++) {
        bool ext = esp_ptr_external_ram((void *)stk[i]);
        if (!ext) stk_int += stksize[i];
        cJSON *t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "name", names[i] ? names[i] : "?");
        cJSON_AddNumberToObject(t, "stack", (double)stksize[i]);
        cJSON_AddStringToObject(t, "where", ext ? "psram" : stksize[i] ? "interne" : "statique");
        cJSON_AddNumberToObject(t, "unused", (double)hwm[i]);
        cJSON_AddItemToArray(ta, t);
    }
    cJSON_AddNumberToObject(in, "taskStacks", (double)stk_int);
    cJSON *tp = cJSON_AddArrayToObject(o, "largest");
    for (int i = 0; i < w->ntop; i++) {
        const char *own = "";
        char buf[40] = "";
        for (int k = 0; k < n && !own[0]; k++) {
            if (stk[k] >= w->top[i].ptr && stk[k] < w->top[i].ptr + w->top[i].size) { snprintf(buf, sizeof(buf), "pile %s", names[k]); own = buf; }
            else if (tcb[k] >= w->top[i].ptr && tcb[k] < w->top[i].ptr + w->top[i].size) { snprintf(buf, sizeof(buf), "TCB %s", names[k]); own = buf; }
        }
        cJSON *b = cJSON_CreateObject();
        cJSON_AddNumberToObject(b, "size", (double)w->top[i].size);
        char addr[12];
        snprintf(addr, sizeof(addr), "%08X", (unsigned)w->top[i].ptr);
        cJSON_AddStringToObject(b, "addr", addr);
        cJSON_AddStringToObject(b, "owner", own);
        cJSON_AddItemToArray(tp, b);
    }
    free(snap); free(stk); free(tcb); free(stksize); free(names); free(w); free(nbuf); free(hwm);
    return send_obj(req, o, NULL);
}

void web_modules_register(httpd_handle_t server)
{
    s_matter_boot = main_is_matter_enabled();
    httpd_uri_t mg = {};
    mg.uri = "/api/system/memory";
    mg.method = HTTP_GET;
    mg.handler = memory_get;
    web_server_register_uri(server, &mg);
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
