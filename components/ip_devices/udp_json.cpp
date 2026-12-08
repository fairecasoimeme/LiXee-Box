// ============================================================================
// Transport UDP JSON des appareils IP : voir udp_json.h et IP_DEVICES.md.
//
// Memoire : aucune tache, aucune socket gardee. Le .bss de ce fichier (tampon
// d'envoi, verrou statique) est en PSRAM (libip_devices.a dans
// main/psram_bss.lf) ; la pile de l'appelant ne porte que quelques dizaines
// d'octets. Seuls les pbuf lwIP d'un datagramme passent en RAM interne, le
// temps de l'echange.
// ============================================================================
#include "sdkconfig.h"
#if CONFIG_LIXEE_IP_DEVICES

#include "udp_json.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "UDPJ";

#define TX_MAX  400                     // requete la plus longue (POLL_LEN + id)

static StaticSemaphore_t s_mx_buf;      // PSRAM (bss) : objet FreeRTOS statique admis
static SemaphoreHandle_t s_mx;
static char              s_tx[TX_MAX];  // requete renumerotee (sous le verrou)
static uint16_t          s_seq;

void udpj_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateMutexStatic(&s_mx_buf);
}

/** Id en tete d'un JSON-RPC : '{"id":123,...' (espaces admis). false sinon. */
static bool lead_id(const char *s, long *id, const char **after)
{
    while (*s == ' ') s++;
    if (*s++ != '{') return false;
    while (*s == ' ') s++;
    if (strncmp(s, "\"id\"", 4)) return false;
    s += 4;
    while (*s == ' ') s++;
    if (*s++ != ':') return false;
    while (*s == ' ') s++;
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s) return false;
    *id = v;
    if (after) *after = end;
    return true;
}

/** Requete a envoyer : id renumerote si la requete en porte un (s_tx, sous le verrou). */
static const char *number_request(const char *req, long *want)
{
    long old;
    const char *rest;
    *want = -1;
    if (!lead_id(req, &old, &rest)) return req;
    if (++s_seq == 0 || s_seq > 30000) s_seq = 1;
    int n = snprintf(s_tx, sizeof(s_tx), "{\"id\":%u%s", (unsigned)s_seq, rest);
    if (n <= 0 || n >= (int)sizeof(s_tx)) return req;         // trop long : tel quel, sans controle d'id
    *want = s_seq;
    return s_tx;
}

static int open_socket(uint16_t src_port, bool broadcast)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    int one = 1;
    if (broadcast) setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    if (src_port) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_port = htons(src_port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
            ESP_LOGW(TAG, "Port source %u indisponible (%d)", (unsigned)src_port, errno);
            close(fd);
            return -1;
        }
    }
    return fd;
}

/** Datagramme suivant avant end_us ; longueur, -1 au bout du delai. */
static int recv_until(int fd, int64_t end_us, char *buf, size_t cap, uint32_t *from_be)
{
    int64_t left = end_us - esp_timer_get_time();
    if (left <= 0) return -1;
    struct timeval tv = { (time_t)(left / 1000000), (suseconds_t)(left % 1000000) };
    if (tv.tv_sec == 0 && tv.tv_usec < 1000) tv.tv_usec = 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in from = {};
    socklen_t fl = sizeof(from);
    int n = recvfrom(fd, buf, cap - 1, 0, (struct sockaddr *)&from, &fl);
    if (n < 0) return -1;
    buf[n] = '\0';
    *from_be = from.sin_addr.s_addr;
    return n;
}

esp_err_t udpj_request(const char *ip, uint16_t port, bool same_src, const char *req,
                       char *buf, size_t cap, int timeout_ms, int tries)
{
    if (!ip || !req || req[0] != '{' || !port || !buf || cap < 64) return ESP_ERR_INVALID_ARG;
    struct in_addr dst;
    if (!inet_aton(ip, &dst)) return ESP_ERR_INVALID_ARG;    // adresse IPv4 (pas de DNS pour UDP)
    buf[0] = '\0';
    if (!s_mx) udpj_init();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    esp_err_t res = ESP_ERR_TIMEOUT;
    int fd = open_socket(same_src ? port : 0, false);
    if (fd < 0) {
        xSemaphoreGive(s_mx);
        return ESP_ERR_NO_MEM;
    }
    long want;
    const char *tx = number_request(req, &want);
    size_t txl = strlen(tx);
    struct sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr = dst;
    for (int t = 0; t < (tries > 0 ? tries : 1) && res == ESP_ERR_TIMEOUT; t++) {
        if (sendto(fd, tx, txl, 0, (struct sockaddr *)&to, sizeof(to)) < 0) { res = ESP_FAIL; break; }
        int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
        for (;;) {
            uint32_t from;
            int n = recv_until(fd, end, buf, cap, &from);
            if (n < 0) break;
            if (from != dst.s_addr) continue;                 // autre appareil (diffusion, pulsation)
            long id;
            if (want >= 0 && lead_id(buf, &id, NULL) && id != want) continue;   // reponse en retard
            res = (size_t)n >= cap - 1 ? ESP_ERR_INVALID_SIZE : ESP_OK;
            break;
        }
    }
    close(fd);
    xSemaphoreGive(s_mx);
    if (res != ESP_OK) buf[0] = '\0';
    return res;
}

int udpj_broadcast(uint16_t port, bool same_src, const char *req, int wait_ms,
                   char *buf, size_t cap, udpj_found_cb_t cb, void *ctx)
{
    if (!req || !port || !buf || cap < 64) return -1;
    if (!s_mx) udpj_init();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int fd = open_socket(same_src ? port : 0, true);
    if (fd < 0) { xSemaphoreGive(s_mx); return -1; }
    struct sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    size_t txl = strlen(req);
    int found = 0;
    // Deux envois (un datagramme perdu ne cache pas un appareil), le second a mi-delai
    int64_t start = esp_timer_get_time(), end = start + (int64_t)wait_ms * 1000;
    bool second = false;
    if (sendto(fd, req, txl, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
        ESP_LOGW(TAG, "Diffusion sur le port %u impossible (%d)", (unsigned)port, errno);
        close(fd);
        xSemaphoreGive(s_mx);
        return -1;
    }
    for (;;) {
        int64_t half = start + (int64_t)wait_ms * 500;
        uint32_t from;
        int n = recv_until(fd, second ? end : half, buf, cap, &from);
        if (n < 0) {
            if (second) break;
            second = true;
            sendto(fd, req, txl, 0, (struct sockaddr *)&to, sizeof(to));
            continue;
        }
        if (!strcmp(buf, req)) continue;                      // notre propre diffusion (port lie)
        if ((size_t)n >= cap - 1) continue;                   // tronquee : ignoree
        found++;
        if (cb) cb(from, buf, ctx);
    }
    close(fd);
    xSemaphoreGive(s_mx);
    return found;
}

#endif  // CONFIG_LIXEE_IP_DEVICES
