// ============================================================================
// Surveillance de la liaison avec la ZiGate - voir zigate_health.h (#125)
// ============================================================================
#include "zigate_health.h"
#include "zigate_driver.h"
#include "zigate_console.h"
#include "zigate_devices.h"
#include "zigate_protocol.h"
#include "board.h"

#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "ZIGATE_HEALTH";

// Resets materiels d'un episode : immediat, puis 2 min, 10 min, puis toutes
// les 30 min (une ZiGate figee ne se relance pas seule)
static const uint32_t RESET_DELAY_S[] = { 0, 120, 600, 1800 };
#define RESET_FAILED_AFTER   3       // essais sans effet avant de prevenir
#define PROC_STUCK_AFTER_S   300     // traitement bloque : attente avant redemarrage
#define MUTE_PROBE_S         30      // clé muette : demande de version renvoyee

extern zigate_coord_info_t g_zigate_coord;

static void (*s_restart_cb)(void);
static void (*s_event_cb)(zh_event_t, const char *);

static zh_state_t s_state = ZH_OK;
static uint32_t   s_probe_s;          // derniere demande de version
static uint32_t   s_probe_start_s;    // premiere demande de la serie
static int        s_probes;
static uint32_t   s_dropped_at_probe; // trames perdues au debut des demandes
static uint32_t   s_mute_s;           // entree dans l'etat muet
static uint32_t   s_silent_since_s;   // derniere trame avant le silence
static bool       s_proc_cause;
static int        s_attempts;
static uint32_t   s_last_attempt_s;
static int        s_recoveries;
static bool       s_failed_sent, s_stuck_sent;
static bool       s_signalled;        // episode signale a l'utilisateur

void zigate_health_set_restart_cb(void (*cb)(void)) { s_restart_cb = cb; }
void zigate_health_set_event_cb(void (*cb)(zh_event_t, const char *)) { s_event_cb = cb; }

static void emit(zh_event_t ev, const char *msg)
{
    zigate_console_printf("%s", msg);
    ESP_LOGW(TAG, "%s", msg);
    if (s_event_cb) s_event_cb(ev, msg);
}

/** Secondes depuis la derniere trame (depuis le demarrage si aucune). */
static uint32_t last_rx_s(void) { return g_zigate_coord.frames_rx ? g_zigate_coord.last_rx_s : 0; }

static void enter_mute(uint32_t now, const zigate_link_stats_t *ls)
{
    s_state = ZH_MUTE;
    s_mute_s = now;
    s_silent_since_s = last_rx_s();
    // Trames decodees mais perdues pendant les demandes (file pleine) : la
    // ZiGate repond, c'est le traitement de la box qui est bloque. Des octets
    // sans trame valide (bootloader, parasites) restent une ZiGate en cause.
    s_proc_cause = ls->dropped > s_dropped_at_probe;
    s_attempts = 0;
    s_last_attempt_s = 0;
    s_failed_sent = s_stuck_sent = false;
    bool pro = board_has_zigate_isp();
    char msg[200];
    uint32_t quiet = now - s_silent_since_s;
    if (s_proc_cause) {
        snprintf(msg, sizeof(msg), "Clé Zigbee : trames reçues mais non traitées depuis %lu min",
                 (unsigned long)(quiet / 60));
    } else if (pro) {
        snprintf(msg, sizeof(msg), "Clé Zigbee muette depuis %lu min : redémarrage de la clé",
                 (unsigned long)(quiet / 60));
    } else {
        snprintf(msg, sizeof(msg), "Clé Zigbee muette depuis %lu min : débranchez puis rebranchez la box pour la relancer",
                 (unsigned long)(quiet / 60));
    }
    // Sans aucune trame depuis le demarrage ni appareil appaire, une carte
    // sans ZiGate (ou ZiGate pas encore programmee) : rien a signaler
    bool known = g_zigate_coord.frames_rx > 0 || zigate_devices_count() > 0;
    s_signalled = known;
    if (known) emit(ZH_EV_MUTE, msg);
    else ESP_LOGI(TAG, "%s (aucun appareil, non signale)", msg);
}

static void hard_reset(uint32_t now)
{
    s_attempts++;
    s_last_attempt_s = now;
    zigate_console_printf("Clé muette : redémarrage matériel de la ZiGate (essai %d)", s_attempts);
    ESP_LOGW(TAG, "Reset materiel de la ZiGate (essai %d)", s_attempts);
    zigate_reset();                         // reset, attente du demarrage
    if (s_restart_cb) s_restart_cb();       // reseau, LED, version
    s_probe_s = now;
}

void zigate_health_tick(void)
{
    uint32_t now = zigate_uptime_s();
    zigate_link_stats_t ls;
    zigate_link_stats(&ls);
    if (ls.suspended) {                     // programmation du module : pas de verdict
        if (s_state == ZH_PROBING) s_state = ZH_OK;
        return;
    }
    uint32_t last = last_rx_s();

    switch (s_state) {
    case ZH_OK:
        if (now - last >= ZH_QUIET_S) {
            s_state = ZH_PROBING;
            s_probes = 1;
            s_probe_s = s_probe_start_s = now;
            s_dropped_at_probe = ls.dropped;
            zigate_get_version();
        }
        break;

    case ZH_PROBING:
        if (g_zigate_coord.frames_rx && last >= s_probe_start_s) { s_state = ZH_OK; break; }
        if (now - s_probe_s < ZH_PROBE_S) break;
        if (s_probes < ZH_PROBES) {
            s_probes++;
            s_probe_s = now;
            zigate_get_version();
        } else {
            enter_mute(now, &ls);
        }
        break;

    case ZH_MUTE: {
        if (g_zigate_coord.frames_rx && last > s_mute_s) {
            s_state = ZH_OK;
            s_recoveries++;
            char msg[160];
            snprintf(msg, sizeof(msg), "Clé Zigbee de nouveau joignable après %lu min de silence%s",
                     (unsigned long)((now - s_silent_since_s) / 60),
                     s_attempts ? " (redémarrage matériel)" : "");
            if (s_signalled) emit(ZH_EV_RECOVERED, msg);
            s_attempts = 0;
            break;
        }
        if (s_proc_cause) {
            if (!s_stuck_sent && now - s_mute_s >= PROC_STUCK_AFTER_S) {
                s_stuck_sent = true;
                emit(ZH_EV_PROC_STUCK, "Clé Zigbee : traitement des trames bloqué, redémarrage de la box");
            }
            break;
        }
        if (board_has_zigate_isp()) {
            int k = s_attempts < 4 ? s_attempts : 3;
            if (s_attempts == 0 || now - s_last_attempt_s >= RESET_DELAY_S[k]) { hard_reset(now); break; }
            // Episode non signale (carte sans ZiGate programmee ni appareil) : pas d'alerte
            if (s_signalled && s_attempts >= RESET_FAILED_AFTER && !s_failed_sent && now - s_last_attempt_s >= 60) {
                s_failed_sent = true;
                char msg[160];
                snprintf(msg, sizeof(msg), "Clé Zigbee toujours muette après %d redémarrages : coupez l'alimentation de la box quelques secondes",
                         s_attempts);
                emit(ZH_EV_RESET_FAILED, msg);
            }
        }
        // Demande de version periodique : reprise vue au plus vite (clé rebranchee)
        if (now - s_probe_s >= MUTE_PROBE_S) {
            s_probe_s = now;
            zigate_get_version();
        }
        break;
    }
    }
}

void zigate_health_get(zigate_health_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t now = zigate_uptime_s();
    zigate_link_stats_t ls;
    zigate_link_stats(&ls);
    out->state = s_state;
    out->ever_rx = g_zigate_coord.frames_rx > 0;
    out->can_reset = board_has_zigate_isp();
    out->last_rx_ago = now - last_rx_s();
    out->mute_for = s_state == ZH_MUTE ? now - s_silent_since_s : 0;
    out->cause = s_state != ZH_MUTE ? "" : s_proc_cause ? "traitement" : "zigate";
    out->attempts = s_attempts;
    out->recoveries = s_recoveries;
    out->bytes_rx = ls.bytes_rx;
    out->bad_frames = ls.bad_frames;
    out->dropped = ls.dropped;
}

bool zigate_health_is_mute(void) { return s_state == ZH_MUTE; }
