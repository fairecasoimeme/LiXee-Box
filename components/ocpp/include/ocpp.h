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
/** Action de la page : approve, reject, delete, settings (name, password), start, stop, limit (value), reset. */
esp_err_t ocpp_do(const char *action, const char *id, const char *name, const char *password, int value,
                  char *msg, size_t len);

#ifdef __cplusplus
}
#endif
