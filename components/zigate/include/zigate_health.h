#pragma once
// ============================================================================
// Surveillance de la liaison avec la ZiGate (#125).
//
// Une ZiGate peut se taire sans que rien ne le montre : reseau "monte",
// appareils "online", mais plus aucune trame recue. Sans trafic pendant
// ZH_QUIET_S, la box lui demande sa version (reponse immediate par l'UART,
// sans radio) ; trois demandes sans reponse : la clé est declaree muette.
//
//   - ZiGate silencieuse (aucun octet recu) : sur la LiXee-Box Pro, reset
//     materiel du JN5189 puis sequence de demarrage, essais espaces. La
//     ZiWiFi32 ne peut pas reinitialiser sa ZiGate (signaux tenus par son
//     FTDI) : l'utilisateur est prevenu (debrancher, rebrancher).
//   - Octets recus mais aucune trame traitee : traitement bloque cote box,
//     signale (ZH_EV_PROC_STUCK) pour redemarrer la box.
//
// Reseau "sourd" (#156) : la ZiGate repond sur l'UART, mais plus aucun
// appareil ne lui parle depuis ZH_DEAF_S alors que les envois echouent
// (ZH_DEAF_FAILS echecs 0x8702 vers au moins ZH_DEAF_TARGETS appareils
// differents, entendus depuis moins de ZH_DEAF_RECENT_S : ni un appareil
// debranche, ni des appareils absents depuis des jours ne suffisent). Sur la Pro, un
// reset materiel de la clé ; sur la ZiWiFi32, l'utilisateur est prevenu.
//
// A l'entree en silence ou en surdite, les dernieres lignes de la console
// des trames sont enregistrees en flash (ZH_SNAPSHOT_PATH) : elles survivent
// au redemarrage qui suit (GET /api/zigbee/console?saved=1).
//
// zigate_health_tick() : boucle principale, chaque seconde.
// ============================================================================
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZH_QUIET_S     120     // silence avant une demande de version
#define ZH_PROBE_S     10      // attente d'une reponse
#define ZH_PROBES      3       // demandes sans reponse avant "muette"
#define ZH_DEAF_S      600     // aucun appareil entendu depuis... (reseau sourd)
#define ZH_DEAF_FAILS  5       // ...et au moins autant d'envois en echec
#define ZH_DEAF_TARGETS 2      // ...vers au moins autant d'appareils differents
#define ZH_DEAF_RECENT_S 86400 // ...entendus depuis moins longtemps que ca
#define ZH_SNAPSHOT_PATH  "/littlefs/zigate_last.log"
#define ZH_SNAPSHOT_LINES 80

typedef enum { ZH_OK = 0, ZH_PROBING, ZH_MUTE } zh_state_t;

typedef enum {
    ZH_EV_MUTE = 1,        // clé muette (msg : texte pour l'utilisateur)
    ZH_EV_RECOVERED,       // trames de nouveau recues
    ZH_EV_RESET_FAILED,    // resets materiels sans effet
    ZH_EV_PROC_STUCK,      // octets recus, aucune trame traitee : redemarrer la box
    ZH_EV_DEAF,            // ZiGate joignable, plus aucun appareil entendu (#156)
} zh_event_t;

typedef struct {
    zh_state_t state;
    bool       ever_rx;          // une trame recue depuis le demarrage
    bool       can_reset;        // reset materiel possible (Pro)
    uint32_t   last_rx_ago;      // s depuis la derniere trame (depuis le demarrage si aucune)
    uint32_t   mute_for;         // s depuis l'entree en silence (0 si pas muette)
    const char *cause;           // "zigate" (aucun octet) ou "traitement", "" sinon
    int        attempts;         // resets materiels de l'episode en cours
    int        recoveries;       // episodes resolus depuis le demarrage
    uint32_t   bytes_rx;         // octets recus de l'UART
    uint32_t   bad_frames;       // trames rejetees (somme de controle)
    uint32_t   dropped;          // trames perdues (file de traitement pleine)
    bool       deaf;             // reseau sourd (#156)
    uint32_t   deaf_for;         // s depuis le dernier appareil entendu (0 si pas sourd)
    uint32_t   dev_rx_ago;       // s depuis la derniere trame d'un appareil (depuis le demarrage si aucune)
    uint32_t   dev_fails;        // envois en echec depuis, vers des appareils entendus il y a moins de 24 h
} zigate_health_t;

/** Sequence de demarrage de la ZiGate a rejouer apres un reset materiel (main). */
void zigate_health_set_restart_cb(void (*cb)(void));
/** Evenements pour l'utilisateur (notifications, main). Appele dans la boucle principale. */
void zigate_health_set_event_cb(void (*cb)(zh_event_t ev, const char *msg));

void zigate_health_tick(void);
void zigate_health_get(zigate_health_t *out);
bool zigate_health_is_mute(void);
/** Reseau sourd (#156). */
bool zigate_health_is_deaf(void);

/** Trame recue d'un appareil (tache de traitement ZiGate, zigate_protocol). */
void zigate_health_on_device_rx(void);
/** Envoi en echec vers un appareil (0x8702 hors requetes reseau d'appareils sur pile). */
void zigate_health_on_send_fail(uint16_t short_addr);

#ifdef __cplusplus
}
#endif
