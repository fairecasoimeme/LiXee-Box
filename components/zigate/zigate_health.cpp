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
#include "esp_heap_caps.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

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

// Reseau sourd (#156). Ecrits par la tache de traitement ZiGate, lus par la
// boucle principale : valeurs 32 bits, un decalage d'un tour est sans effet.
static volatile uint32_t s_dev_rx_s;           // derniere trame d'un appareil (0 : aucune)
static volatile uint32_t s_dev_fails;          // envois en echec depuis
static volatile uint16_t s_fail_sa[ZH_DEAF_TARGETS];
static volatile int      s_fail_targets;       // appareils differents en echec depuis
static bool     s_deaf;
static uint32_t s_deaf_s;                      // entree en surdite
static uint32_t s_deaf_quiet_since;            // derniere trame d'appareil avant la surdite
static bool     s_deaf_reset_done, s_deaf_power_sent;

void zigate_health_on_device_rx(void)
{
    s_dev_rx_s = zigate_uptime_s();
    s_dev_fails = 0;
    s_fail_targets = 0;
}

/** Appareil entendu il y a moins de ZH_DEAF_RECENT_S (date gardee en flash apres un redemarrage). */
static bool heard_recently(const zigate_device_t *d)
{
    if (d->last_rx_s) return zigate_uptime_s() - d->last_rx_s < ZH_DEAF_RECENT_S;
    const time_t now = time(NULL);
    return now > 1600000000 && d->last_seen && now - (time_t)d->last_seen < ZH_DEAF_RECENT_S;
}

void zigate_health_on_send_fail(uint16_t short_addr)
{
    // Un appareil debranche depuis des jours echoue a chaque envoi : il ne
    // dit rien de l'etat de la radio
    const zigate_device_t *d = zigate_devices_find_by_short(short_addr);
    if (!d || !heard_recently(d)) return;
    s_dev_fails = s_dev_fails + 1;
    int n = s_fail_targets;
    if (n >= ZH_DEAF_TARGETS) return;
    for (int i = 0; i < n; i++) if (s_fail_sa[i] == short_addr) return;
    s_fail_sa[n] = short_addr;
    s_fail_targets = n + 1;
}

// --- Dernieres trames gardees en flash (#156) ---
typedef struct { char *buf; int n; } snap_ctx_t;

static void snap_line(uint32_t seq, const char *line, void *ctx)
{
    snap_ctx_t *c = (snap_ctx_t *)ctx;
    if (c->n >= ZH_SNAPSHOT_LINES) return;
    strlcpy(c->buf + (size_t)c->n * ZIGATE_CONSOLE_LINE_LEN, line, ZIGATE_CONSOLE_LINE_LEN);
    c->n++;
}

/**
 * Copie les dernieres lignes de la console (en PSRAM, verrou de la console
 * tenu le moins longtemps possible), puis les ecrit dans ZH_SNAPSHOT_PATH.
 * Boucle principale : pile interne, ecriture en flash possible.
 * fresh : la panne a commence depuis ce demarrage. Sinon (box redemarree
 * alors que la clé etait deja muette), la console ne contient que des envois
 * sans reponse : les trames gardees avant le redemarrage ne sont pas ecrasees.
 */
static void save_snapshot(const char *why, bool fresh)
{
    struct stat st;
    if (!fresh && stat(ZH_SNAPSHOT_PATH, &st) == 0) {
        ESP_LOGI(TAG, "Panne deja en cours au demarrage : trames precedentes conservees");
        return;
    }
    snap_ctx_t c = {};
    c.buf = (char *)heap_caps_malloc((size_t)ZH_SNAPSHOT_LINES * ZIGATE_CONSOLE_LINE_LEN,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c.buf) return;
    zigate_console_foreach(0, ZH_SNAPSHOT_LINES, snap_line, &c);
    FILE *f = fopen(ZH_SNAPSHOT_PATH, "w");
    if (f) {
        char when[32] = "";
        time_t t = time(NULL);
        if (t > 1600000000) {
            struct tm tm;
            localtime_r(&t, &tm);
            strftime(when, sizeof(when), "%d/%m/%Y %H:%M:%S", &tm);
        }
        fprintf(f, "# %s (%s, %lu s apres le demarrage)\n", why, when[0] ? when : "heure inconnue",
                (unsigned long)zigate_uptime_s());
        for (int i = 0; i < c.n; i++) fprintf(f, "%s\n", c.buf + (size_t)i * ZIGATE_CONSOLE_LINE_LEN);
        fclose(f);
        ESP_LOGI(TAG, "%d dernieres trames enregistrees dans %s", c.n, ZH_SNAPSHOT_PATH);
    }
    free(c.buf);
}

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
    if (known) save_snapshot("Clé Zigbee muette", g_zigate_coord.frames_rx > 0);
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

/**
 * Reseau sourd (#156) : la ZiGate repond, mais plus aucun appareil depuis
 * ZH_DEAF_S alors que les envois vers plusieurs appareils echouent. Seule une
 * coupure d'alimentation l'a relancee chez lboue (redemarrage logiciel sans
 * effet) : reset materiel sur la Pro, sinon l'utilisateur est prevenu.
 */
static void deaf_tick(uint32_t now)
{
    const uint32_t dev_last = s_dev_rx_s;
    char msg[200];
    if (s_deaf) {
        if (dev_last > s_deaf_quiet_since) {
            s_deaf = false;
            s_recoveries++;
            snprintf(msg, sizeof(msg), "Réseau Zigbee de nouveau actif après %lu min sans appareil entendu%s",
                     (unsigned long)((now - s_deaf_quiet_since) / 60),
                     s_deaf_reset_done ? " (redémarrage matériel)" : "");
            emit(ZH_EV_RECOVERED, msg);
            return;
        }
        if (s_deaf_reset_done && !s_deaf_power_sent && now - s_deaf_s >= ZH_DEAF_S) {
            s_deaf_power_sent = true;
            emit(ZH_EV_RESET_FAILED, "Réseau Zigbee toujours muet après le redémarrage de la clé : coupez l'alimentation de la box quelques secondes");
        }
        return;
    }
    if (zigate_devices_count() == 0 || now - dev_last < ZH_DEAF_S) return;
    if (s_dev_fails < ZH_DEAF_FAILS || s_fail_targets < ZH_DEAF_TARGETS) return;

    s_deaf = true;
    s_deaf_s = now;
    s_deaf_quiet_since = dev_last;
    s_deaf_reset_done = s_deaf_power_sent = false;
    save_snapshot("Réseau Zigbee sourd", dev_last > 0);
    const bool pro = board_has_zigate_isp();
    const unsigned long mn = (unsigned long)((now - dev_last) / 60);
    if (pro) {
        snprintf(msg, sizeof(msg), "Réseau Zigbee muet : la clé répond mais n'entend plus aucun appareil depuis %lu min, redémarrage de la clé", mn);
    } else {
        snprintf(msg, sizeof(msg), "Réseau Zigbee muet : la clé répond mais n'entend plus aucun appareil depuis %lu min. S'ils sont bien alimentés, coupez l'alimentation de la box quelques secondes", mn);
    }
    emit(ZH_EV_DEAF, msg);
    ESP_LOGW(TAG, "Reseau sourd : %lu echecs d'envoi vers %d appareils ou plus", (unsigned long)s_dev_fails, (int)s_fail_targets);
    if (pro) {
        s_deaf_reset_done = true;
        zigate_console_printf("Réseau sourd : redémarrage matériel de la ZiGate");
        zigate_reset();
        if (s_restart_cb) s_restart_cb();
        s_probe_s = now;
    }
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
        } else {
            deaf_tick(now);                 // liaison bonne : le reseau, lui, entend-il ?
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
    const uint32_t dev_last = s_dev_rx_s;
    out->deaf = s_deaf;
    out->deaf_for = s_deaf ? now - s_deaf_quiet_since : 0;
    out->dev_rx_ago = now - dev_last;
    out->dev_fails = s_dev_fails;
}

bool zigate_health_is_mute(void) { return s_state == ZH_MUTE; }
bool zigate_health_is_deaf(void) { return s_deaf; }
