#pragma once
// ============================================================================
// Pilote Freebox (Freebox OS) du module Appareils IP - interne au composant.
// Voir fbx.cpp (en-tete) et IP_DEVICES.md §16.
//
// Appels reseau (HTTPS) : depuis la tache "ipdev" uniquement (pile interne,
// connexion TLS gardee entre deux requetes). Etat et configuration : lisibles
// de partout (verrou interne).
// ============================================================================

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "cJSON.h"

/** Configuration (/littlefs/config/freebox.json) lue au demarrage. */
void fbx_init(void);

/** Module Freebox (Système > Modules) : inactif, aucun appel a la Freebox. */
bool fbx_enabled(void);
void fbx_set_enabled(bool on);

/**
 * Releve synthetique d'un appareil pilote par la Freebox, en JSON dans buf :
 *  what "freebox" : {"connection":{...},"wifi":{"enabled"},"system":{...},"home":{"any"}}
 *  what "host"    : {"present","active","reachable","last_activity","ip","name"} (ref = id de l'hote)
 */
esp_err_t fbx_fetch(const char *host, const char *what, const char *ref, char *buf, size_t cap,
                    char *err, size_t err_len);

/** Commande : "wifi_on", "wifi_off", "reboot". */
esp_err_t fbx_action(const char *host, const char *cmd, char *err, size_t err_len);

/** Travail de fond (tache ipdev, chaque seconde) : suivi de l'autorisation, fermeture de la connexion inactive. */
void fbx_tick(void);

/** Operations demandees par la page (executees par la tache ipdev). */
typedef enum { FBX_OP_AUTHORIZE = 1, FBX_OP_HOSTS = 2 } fbx_op_t;
void fbx_run_op(int op);

/** Etat pour la page : {"host","auth","settings","apiVersion","deviceName","lastError","awayMin",...}. */
void fbx_status_json(cJSON *out);
/** Liste des hotes du reseau (derniere actualisation), NULL si aucune. A liberer par free(). */
char *fbx_hosts_json(void);

/** Reglages de la page. */
esp_err_t fbx_set_host(const char *host);
void fbx_set_away_min(int minutes);
void fbx_forget(void);
const char *fbx_host(void);
