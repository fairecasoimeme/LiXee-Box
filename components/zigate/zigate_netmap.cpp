// ============================================================================
// Carte du reseau Zigbee - voir zigate_netmap.h
// ============================================================================

#include "zigate_netmap.h"
#include "zigate_driver.h"
#include "zigate_devices.h"
#include "zigate_console.h"

#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>
#include <sys/time.h>

static const char *TAG = "ZIGATE_NETMAP";

#define CMD_MGMT_LQI      0x004E
#define ANSWER_TIMEOUT_MS 6000      // reponse d'un routeur eloigne (plusieurs sauts)
#define SPACING_MS        400       // entre deux requetes : la file de la ZiGate reste libre
#define MAX_PAGES         16        // pages d'une table (2 a 3 entrees par reponse)
#define ENTRY_LEN         21        // adresse(2) PAN etendu(8) IEEE(8) profondeur(1) LQI(1) bitmap(1)

EXT_RAM_BSS_ATTR static netmap_node_t s_nodes[NETMAP_MAX_NODES];
EXT_RAM_BSS_ATTR static netmap_link_t s_links[NETMAP_MAX_LINKS];
static netmap_info_t s_info;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

// Reponse attendue : copiee par la tache de reception, lue par la tache d'analyse
static TaskHandle_t s_task;
static volatile bool s_waiting;
// Numero de sequence de la demande en cours (statut 0x8000), et de la derniere
// restee sans reponse : une reponse en retard n'est jamais prise pour la suivante
static volatile int  s_expect_seq = -1;
static volatile int  s_stale_seq = -1;
static uint8_t  s_resp[5 + 12 * ENTRY_LEN + 2];
static uint16_t s_resp_len;

// ----------------------------------------------------------------------------
// Noeuds et liens (sous s_mux)
// ----------------------------------------------------------------------------

static netmap_node_t *node_find(uint16_t sa)
{
    for (int i = 0; i < s_info.node_count; i++)
        if (s_nodes[i].short_addr == sa) return &s_nodes[i];
    return NULL;
}

static netmap_node_t *node_add(uint16_t sa, uint64_t ieee, uint8_t type, bool known)
{
    netmap_node_t *n = node_find(sa);
    if (n) {
        if (ieee && !n->ieee) n->ieee = ieee;
        // Type appris d'une table de voisinage : plus sur que "inconnu"
        if (type != NETMAP_UNKNOWN && n->type == NETMAP_UNKNOWN) n->type = type;
        return n;
    }
    if (s_info.node_count >= NETMAP_MAX_NODES) return NULL;
    n = &s_nodes[s_info.node_count++];
    memset(n, 0, sizeof(*n));
    n->short_addr = sa;
    n->ieee = ieee;
    n->type = type;
    n->known = known;
    n->status = NETMAP_NODE_PENDING;
    return n;
}

static void link_add(const netmap_link_t *l)
{
    for (int i = 0; i < s_info.link_count; i++) {
        if (s_links[i].from == l->from && s_links[i].to == l->to) {
            s_links[i] = *l;
            return;
        }
    }
    if (s_info.link_count < NETMAP_MAX_LINKS) s_links[s_info.link_count++] = *l;
}

static int pending_count(void)
{
    int n = 0;
    for (int i = 0; i < s_info.node_count; i++)
        if (s_nodes[i].status == NETMAP_NODE_PENDING) n++;
    return n;
}

// ----------------------------------------------------------------------------
// Requete et reponse
// ----------------------------------------------------------------------------

void zigate_netmap_on_status(uint8_t status, uint8_t seq, uint16_t cmd)
{
    if (cmd != CMD_MGMT_LQI || !s_waiting || s_expect_seq >= 0) return;
    (void)status;
    s_expect_seq = seq;
}

void zigate_netmap_on_response(const uint8_t *payload, uint16_t len)
{
    if (!s_waiting || !s_task || !payload) return;      // reponse non demandee (ZiGate elle-meme)
    // Reponse d'une autre demande (arrivee apres son delai) : ignoree
    if (len >= 1 && (payload[0] == s_stale_seq || (s_expect_seq >= 0 && payload[0] != s_expect_seq))) {
        ESP_LOGW(TAG, "Reponse 0x804E en retard (sequence %u) ignoree", payload[0]);
        return;
    }
    if (len > sizeof(s_resp)) len = sizeof(s_resp);
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_resp, payload, len);
    s_resp_len = len;
    s_waiting = false;
    taskEXIT_CRITICAL(&s_mux);
    xTaskNotifyGive(s_task);
}

/** Une page de la table de 'sa' : nombre d'entrees lues, -1 sans reponse */
static int query_page(uint16_t sa, uint8_t start, uint8_t *total)
{
    uint8_t data[3] = { (uint8_t)(sa >> 8), (uint8_t)(sa & 0xFF), start };
    ulTaskNotifyTake(pdTRUE, 0);
    s_expect_seq = -1;
    s_waiting = true;
    if (zigate_send_command(CMD_MGMT_LQI, data, sizeof(data)) != ESP_OK) {
        s_waiting = false;
        return -1;
    }
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ANSWER_TIMEOUT_MS))) {
        s_waiting = false;
        if (s_expect_seq >= 0) s_stale_seq = s_expect_seq;    // sa reponse peut encore arriver
        return -1;
    }

    uint8_t r[sizeof(s_resp)];
    uint16_t n;
    taskENTER_CRITICAL(&s_mux);
    n = s_resp_len;
    memcpy(r, s_resp, n);
    taskEXIT_CRITICAL(&s_mux);

    // seq(1) status(1) entrees de la table(1) entrees de cette reponse(1) index(1) entrees...
    if (n < 5 || r[1] != 0x00) {
        ESP_LOGW(TAG, "0x%04X : reponse 0x804E status 0x%02X", sa, n >= 2 ? r[1] : 0xFF);
        return -1;
    }
    *total = r[2];
    int count = r[3];
    if (5 + count * ENTRY_LEN > n) count = (n - 5) / ENTRY_LEN;

    for (int i = 0; i < count; i++) {
        const uint8_t *e = &r[5 + i * ENTRY_LEN];
        uint16_t nwk = (uint16_t)((e[0] << 8) | e[1]);
        uint64_t ieee = 0;
        for (int k = 0; k < 8; k++) ieee = (ieee << 8) | e[10 + k];
        const uint8_t depth = e[18], lqi = e[19], bm = e[20];
        // Bitmap ZiGate : bits 0-1 type, 2-3 association permise, 4-5 relation, 6-7 a l'ecoute
        netmap_link_t l = {};
        l.from = sa;
        l.to = nwk;
        l.lqi = lqi;
        l.depth = depth;
        l.type = bm & 0x03;
        l.permit_join = ((bm >> 2) & 0x03) == 1;
        l.rel = (bm >> 4) & 0x03;
        l.rx_idle = ((bm >> 6) & 0x03) == 1;
        const bool known = zigate_devices_find_by_ieee(ieee) != NULL;   // hors section critique (verrou)
        taskENTER_CRITICAL(&s_mux);
        link_add(&l);
        netmap_node_t *nn = node_add(nwk, ieee, l.type, known);
        // Routeur decouvert : interroge a son tour ; terminal : jamais
        if (nn && nn->status == NETMAP_NODE_PENDING && l.type == NETMAP_END_DEVICE)
            nn->status = NETMAP_NODE_SKIPPED;
        taskEXIT_CRITICAL(&s_mux);
    }
    return count;
}

static void query_node(netmap_node_t *node)
{
    const uint16_t sa = node->short_addr;
    uint8_t start = 0, total = 0;
    int pages = 0, read = 0;
    bool answered = false;
    while (pages++ < MAX_PAGES) {
        int got = query_page(sa, start, &total);
        if (got < 0 && !answered) {
            vTaskDelay(pdMS_TO_TICKS(SPACING_MS));
            got = query_page(sa, start, &total);         // un second essai
        }
        if (got < 0) break;
        answered = true;
        read += got;
        start = (uint8_t)(start + got);
        if (got == 0 || start >= total) break;
        vTaskDelay(pdMS_TO_TICKS(SPACING_MS));
    }
    taskENTER_CRITICAL(&s_mux);
    node->status = answered ? NETMAP_NODE_OK : NETMAP_NODE_NO_ANSWER;
    node->entries = answered ? total : 0;
    s_info.queried++;
    s_info.to_query = s_info.queried + pending_count();
    taskEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "0x%04X : %s, %d/%u voisin(s)", sa, answered ? "table lue" : "sans reponse",
             read, (unsigned)total);
}

// ----------------------------------------------------------------------------
// Analyse
// ----------------------------------------------------------------------------

static void scan_task(void *arg)
{
    for (;;) {
        netmap_node_t *next = NULL;
        taskENTER_CRITICAL(&s_mux);
        for (int i = 0; i < s_info.node_count && !next; i++) {
            if (s_nodes[i].status == NETMAP_NODE_PENDING) next = &s_nodes[i];
        }
        taskEXIT_CRITICAL(&s_mux);
        if (!next) break;
        query_node(next);
        vTaskDelay(pdMS_TO_TICKS(SPACING_MS));
    }
    // Etat termine et tache liberee ensemble : une analyse relancee juste
    // apres (nouvelle tache) ne voit plus son s_task efface par celle-ci
    taskENTER_CRITICAL(&s_mux);
    s_info.state = NETMAP_DONE;
    s_info.ended_s = zigate_uptime_s();
    s_task = NULL;
    taskEXIT_CRITICAL(&s_mux);
    zigate_console_printf("Carte du reseau : %d appareil(s), %d lien(s), en %lu s", s_info.node_count,
                          s_info.link_count, (unsigned long)(s_info.ended_s - s_info.started_s));
    ESP_LOGI(TAG, "Analyse terminee : %d noeud(s), %d lien(s)", s_info.node_count, s_info.link_count);
    vTaskDelete(NULL);
}

esp_err_t zigate_netmap_start(void)
{
    zigate_coord_info_t ci;
    zigate_get_coord_info(&ci);
    if (ci.short_addr == 0xFFFF) return ESP_ERR_INVALID_STATE;        // reseau non demarre

    taskENTER_CRITICAL(&s_mux);
    if (s_info.state == NETMAP_RUNNING) {
        taskEXIT_CRITICAL(&s_mux);
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_info, 0, sizeof(s_info));
    s_info.state = NETMAP_RUNNING;
    s_info.started_s = zigate_uptime_s();
    taskEXIT_CRITICAL(&s_mux);

    struct timeval tv;
    gettimeofday(&tv, NULL);
    s_info.started_epoch = tv.tv_sec > 1700000000 ? (int64_t)tv.tv_sec : 0;

    // Coordinateur d'abord, puis les appareils connus qui ne dorment pas
    // (routeurs, et routeurs que plus aucun voisin n'entend). Les autres
    // routeurs s'ajoutent au fil des tables lues.
    taskENTER_CRITICAL(&s_mux);
    node_add(ci.short_addr, ci.ieee, NETMAP_COORD, true);
    taskEXIT_CRITICAL(&s_mux);
    const int count = zigate_devices_count();
    for (int i = 0; i < count; i++) {
        const zigate_device_t *d = zigate_devices_get(i);
        if (!d || !d->short_addr || d->short_addr == 0xFFFF) continue;
        const bool sleepy = zigate_device_is_sleepy(d->ieee_addr);
        taskENTER_CRITICAL(&s_mux);
        // Sur pile : terminal (pastille T meme s'il n'apparait dans aucune table)
        netmap_node_t *n = node_add(d->short_addr, d->ieee_addr, sleepy ? NETMAP_END_DEVICE : NETMAP_UNKNOWN, true);
        if (n && sleepy) n->status = NETMAP_NODE_SKIPPED;
        taskEXIT_CRITICAL(&s_mux);
    }
    taskENTER_CRITICAL(&s_mux);
    s_info.to_query = pending_count();
    taskEXIT_CRITICAL(&s_mux);

    if (xTaskCreate(scan_task, "zg_netmap", 3584, NULL, 4, &s_task) != pdPASS) {
        s_task = NULL;
        s_info.state = NETMAP_IDLE;
        return ESP_ERR_NO_MEM;
    }
    zigate_console_printf("Carte du reseau : analyse de %d appareil(s)", s_info.to_query);
    return ESP_OK;
}

void zigate_netmap_copy(netmap_info_t *info, netmap_node_t *nodes, int max_nodes,
                        netmap_link_t *links, int max_links)
{
    taskENTER_CRITICAL(&s_mux);
    *info = s_info;
    if (nodes) {
        info->node_count = s_info.node_count < max_nodes ? s_info.node_count : max_nodes;
        memcpy(nodes, s_nodes, info->node_count * sizeof(*nodes));
    }
    if (links) {
        info->link_count = s_info.link_count < max_links ? s_info.link_count : max_links;
        memcpy(links, s_links, info->link_count * sizeof(*links));
    }
    taskEXIT_CRITICAL(&s_mux);
}
