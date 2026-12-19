#pragma once
// ============================================================================
// Passerelle OCPP 1.6J : la box est le "Central System" local des bornes de
// recharge (module "ocpp", Système > Modules, page Passerelle > Bornes OCPP).
//
// La borne se connecte en WebSocket a ws://<box>/ocpp/<identifiant> (le
// serveur web, web_ocpp.cpp, passe les trames a ce composant). Une borne
// inconnue attend d'etre approuvee ; approuvee, elle devient un appareil IP
// du modele "OCPP-Borne" (pilote "ocpp" d'ip_devices) : fiche, historique,
// regles, MQTT, Matter, assistants IA.
//
// Echanges : BootNotification, Heartbeat, StatusNotification, MeterValues,
// Authorize, Start/StopTransaction ; commandes RemoteStart/StopTransaction,
// SetChargingProfile (courant max), ChangeConfiguration, TriggerMessage.
//
// Fichier : /littlefs/config/ocpp.json (module, bornes approuvees ou refusees).
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OCPP_MAX_CP 4

esp_err_t ocpp_init(void);

bool ocpp_enabled(void);
esp_err_t ocpp_set_enabled(bool on);

// --- Transport (serveur web) ------------------------------------------------
/** Envoi d'une trame texte a une borne (WebSocket). */
typedef esp_err_t (*ocpp_send_fn)(void *hd, int fd, const char *text);
/** La connexion est-elle encore un WebSocket ouvert ? */
typedef bool (*ocpp_alive_fn)(void *hd, int fd);
/** Ferme la connexion (borne remplacee, module arrete). */
typedef void (*ocpp_close_fn)(void *hd, int fd);
void ocpp_set_transport(ocpp_send_fn send, ocpp_alive_fn alive, ocpp_close_fn close);

/**
 * Nouvelle connexion de la borne cpid (adresse ip). auth : valeur de
 * l'en-tete Authorization, NULL si absent. false : connexion refusee (why).
 */
bool ocpp_ws_open(void *hd, int fd, const char *cpid, const char *ip, const char *auth, char *why, size_t len);
/** Trame texte recue de la connexion fd. */
void ocpp_ws_rx(int fd, const char *text, size_t len);
/** Connexion fermee. */
void ocpp_ws_closed(int fd);

// --- Page / API ---------------------------------------------------------------
/**
 * Delestage : courant max de la borne id pendant le delestage (amps >= 6,
 * 0 = suspendue), par un profil de charge a part (au-dessus de la limite
 * reglee) ; amps < 0 : profil retire, la limite reglee reprend.
 */
esp_err_t ocpp_shed(const char *id, int amps, char *msg, size_t len);

/** Nom (sinon identifiant) et puissance en cours (W, -1 inconnue) d'une borne approuvee. */
bool ocpp_charger_info(const char *id, char *name, size_t len, double *power_w);

/** Passerelle demarree (ocpp_init fait). */
bool ocpp_ready(void);

/** Etat pour GET /api/ocpp. free(). */
char *ocpp_json(void);
/**
 * Action de la page : approve, reject, delete, settings (name, password), start, stop, limit (value),
 * enable (value = courant max), disable, reset.
 */
esp_err_t ocpp_do(const char *action, const char *id, const char *name, const char *password, int value,
                  char *msg, size_t len);

// --- Etat des bornes pour Matter (Energy EVSE, #165) -------------------------
// Copie de l'etat d'une borne approuvee, prise sous le verrou de la passerelle :
// lisible depuis n'importe quelle tache (CHIP comprise). Les trames OCPP
// arrivent dans la tache du serveur web.

/** Etat OCPP du connecteur (StatusNotification), plus deconnectee et inconnu. */
typedef enum {
    OCPP_ST_UNKNOWN = -1,
    OCPP_ST_AVAILABLE = 0, OCPP_ST_PREPARING, OCPP_ST_CHARGING, OCPP_ST_SUSPENDED_EVSE, OCPP_ST_SUSPENDED_EV,
    OCPP_ST_FINISHING, OCPP_ST_RESERVED, OCPP_ST_UNAVAILABLE, OCPP_ST_FAULTED,
    OCPP_ST_DISCONNECTED = 9,
} ocpp_status_t;

typedef struct {
    char     id[33];            // identifiant OCPP
    char     name[33];          // nom donne dans la page (sinon identifiant)
    uint64_t ieee;              // appareil IP "OCPP-Borne" de la borne (0 : aucun)
    bool     connected;
    ocpp_status_t status;       // OCPP_ST_DISCONNECTED si deconnectee
    char     error[24];         // errorCode OCPP du dernier StatusNotification, "" si NoError
    bool     tx;                // session de charge en cours
    int      tx_id;             // identifiant de la session (0 : aucune)
    int64_t  tx_start;          // debut de la session, secondes epoch (0 : inconnu, box redemarree)
    double   session_wh;        // energie de la session (ou de la derniere)
    double   energy_wh;         // index de la borne, -1 inconnu
    double   power_w;           // puissance en cours, -1 inconnue
    double   current_a;         // courant max des phases, -1 inconnu
    double   voltage_v;         // -1 inconnue
    double   offered_a;         // courant propose au vehicule (Current.Offered), -1 inconnu
    int      phases;            // phases en charge (0 : inconnu)
    int      soc;               // % (-1 inconnu)
    int      limit_a;           // limite reglee (page, regles, Matter) : profil 42, niveau 0 ; -1 aucune
    int      shed_a;            // delestage : profil 43, niveau 1, prioritaire ; -1 aucun
    int      circuit_a;         // calibre du disjoncteur de la borne (Matter CircuitCapacity)
    int      min_a, max_a;      // courant min (>= 6) et max (<= calibre) des commandes
    bool     matter_evse;       // publier aussi comme borne Matter (Energy EVSE)
    uint32_t seq;               // augmente a chaque changement signale
} ocpp_evse_t;

/** Bornes approuvees (au plus max). Retourne leur nombre. */
int ocpp_evse_list(ocpp_evse_t *out, int max);
/** Etat d'une borne approuvee. false si inconnue. */
bool ocpp_evse_get(const char *id, ocpp_evse_t *out);

/**
 * Rappel appele apres chaque changement d'une borne (etat, session, mesures,
 * limite, delestage, connexion, nom, approbation ou retrait). Appele hors du
 * verrou, dans la tache qui a vu le changement (serveur web ou tache OCPP) :
 * le rappel doit etre court et ne pas bloquer (cote Matter : ScheduleWork).
 * cb NULL : aucun rappel.
 */
typedef void (*ocpp_evse_cb)(const char *id, void *ctx);
void ocpp_evse_set_listener(ocpp_evse_cb cb, void *ctx);

typedef enum {
    OCPP_EVSE_ENABLE,           // courant max amps (6..80) puis RemoteStart si aucune session
    OCPP_EVSE_DISABLE,          // limite a 0 A : charge suspendue, la session continue
    OCPP_EVSE_LIMIT,            // courant max amps (0..80) sans demarrer
} ocpp_evse_cmd_t;

/**
 * Commande d'une borne (Matter, page). La limite passe par le profil de la
 * limite reglee (niveau 0) : un delestage en cours (niveau 1) reste
 * prioritaire et la nouvelle limite s'applique quand il est leve.
 */
esp_err_t ocpp_evse_command(const char *id, ocpp_evse_cmd_t cmd, int amps, char *msg, size_t len);

/**
 * Reglages d'une borne (page Bornes) : calibre du disjoncteur (6 a 80 A),
 * courant min (6 A au moins) et max (au plus le calibre). Les commandes de
 * courant (page, regles, Matter, assistants) sont ramenees dans [min, max] ;
 * 0 A (suspension) reste permis. matter_evse : 1/0, -1 inchange.
 * Par defaut : 32 A, 6 A, 32 A, borne Matter publiee.
 */
esp_err_t ocpp_set_currents(const char *id, int circuit_a, int min_a, int max_a, int matter_evse,
                            char *msg, size_t len);

/** Le pont Matter sait publier les bornes en Energy EVSE : la page montre l'option. */
void ocpp_set_matter_evse_available(bool on);

#ifdef __cplusplus
}
#endif
