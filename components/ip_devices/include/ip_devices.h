#pragma once
// ============================================================================
// Appareils IP (Shelly, Tasmota...) : voir IP_DEVICES.md
//
// Appareils WiFi/Ethernet qui ont une API HTTP locale, pilotes par des
// templates (tp/ip.json : format des templates Zigbee, plus des champs
// "http"). Comme un emetteur LoRa, un appareil IP a une cle de type IEEE
// (EUI-64 tire de sa MAC) et ses valeurs suivent le chemin Zigbee
// (process_attribute de main.cpp) : fiche, regles, historique, MQTT.
//
// Une tache "ipdev" interroge les appareils l'un apres l'autre et execute
// les commandes, mises en file : aucun appel bloquant pour l'appelant.
// ============================================================================
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IPDEV_MAX            32
#define IPDEV_TEMPLATE_FILE  "ip.json"

typedef struct {
    uint64_t ieee;
    char     ip[40];
    uint16_t port;
    char     model[32];          // cle du template
    char     user[32];
    bool     has_pass;
    uint16_t interval_s;
    bool     online;             // dernier releve reussi
    int32_t  age_s;              // depuis le dernier releve reussi, -1 jamais
    uint32_t polls, errors;
    char     last_error[48];
    uint16_t matter_ep;
} ipdev_info_t;

/** Valeur relevee, au format d'un rapport d'attribut ZCL (donnees big-endian). */
typedef struct {
    uint64_t ieee;
    uint16_t cluster;
    uint16_t attr;
    uint8_t  type;               // 0x10 booleen, 0x2B entier signe 32 bits
    uint8_t  len;
    uint8_t  data[4];
} ipdev_report_t;

typedef void (*ipdev_report_cb_t)(const ipdev_report_t *r);

/** Charge la liste et les templates ; demarre la tache si le module est actif. */
esp_err_t ip_devices_init(void);

/** Chemin Zigbee des valeurs (main.cpp). Appele depuis la tache "ipdev". */
void ip_devices_register_report_cb(ipdev_report_cb_t cb);

bool ip_devices_enabled(void);
esp_err_t ip_devices_set_enabled(bool on);

/** true si la cle device_data est celle d'un appareil IP. */
bool ip_devices_is_ip(uint64_t ieee);

int  ip_devices_count(void);
bool ip_devices_get(int index, ipdev_info_t *out);
bool ip_devices_find(uint64_t ieee, ipdev_info_t *out);

/**
 * Commande de template (numero de commande Zigbee, 146 = On/Off) : l'action
 * du template qui a cette commande et cette valeur est appelee par HTTP, puis
 * l'appareil est relu. Mise en file : ESP_OK si acceptee.
 */
esp_err_t ip_devices_send_action(uint64_t ieee, int command, uint8_t endpoint, int32_t value);

/** Releve immediat (file de la tache). */
void ip_devices_poll_now(uint64_t ieee);

/** GET /api/ip/devices. A liberer par free(). */
char *ip_devices_list_json(void);

/** Modeles connus (cle, libelle) pour le choix manuel. A liberer par free(). */
char *ip_devices_models_json(void);

/**
 * Hote d'une base de service Internet "https://hote[:port]" (rien d'autre :
 * ni chemin, ni identifiants "@"). false si la base n'a pas cette forme.
 */
bool ip_devices_base_host(const char *base, char *host, size_t len);

/**
 * Detection (POST /api/ip/probe) : modele propose, MAC, nom. Bloquant
 * (quelques requetes HTTP de 3 s au plus). A liberer par free().
 */
char *ip_devices_probe_json(const char *ip, uint16_t port, const char *user, const char *pass);

/**
 * Recherche sur le reseau local (/24 de la box) : port 80 ouvert puis detection.
 * ESP_ERR_INVALID_STATE si une recherche tourne deja.
 * JSON : {running, phase (ports|detection|fini|erreur), net, done, total,
 *         results:[{ip, ok, known, model, label, name, mac | error}]}
 */
esp_err_t ip_devices_scan_start(void);
char *ip_devices_scan_json(void);

/**
 * Ajout. model vide : detection. pass NULL ou vide : sans mot de passe.
 * err : message pour l'utilisateur.
 */
esp_err_t ip_devices_add(const char *ip, uint16_t port, const char *model, const char *user,
                         const char *pass, int interval_s, const char *alias,
                         uint64_t *ieee_out, char *err, size_t err_len);

/** Modification ; pass NULL : inchange ; "" : efface. */
esp_err_t ip_devices_update(uint64_t ieee, const char *ip, uint16_t port, const char *model,
                            const char *user, const char *pass, int interval_s,
                            char *err, size_t err_len);

esp_err_t ip_devices_remove(uint64_t ieee, bool remove_data);

/** Endpoint Matter memorise (repris au demarrage suivant). */
esp_err_t ip_devices_set_matter_endpoint(uint64_t ieee, uint16_t ep);

/** Appareil supprime (endpoint Matter a retirer). */
typedef void (*ipdev_removed_cb_t)(uint64_t ieee);
void ip_devices_register_removed_cb(ipdev_removed_cb_t cb);

/**
 * true si l'appareil IP a des valeurs de ce cluster (template ou releve) :
 * 0006 relais (delestage, thermostats), 0402 temperature, 0702 index.
 */
bool ip_devices_has_cluster(uint64_t ieee, uint16_t cluster);

/** Marche / arret (commande 146 du template), comme zigate_send_onoff(). */
esp_err_t ip_devices_send_onoff(uint64_t ieee, bool on);

/** Action nommee du template (sans la casse), ex. "Chauffage" d'un thermostat. */
esp_err_t ip_devices_send_named_action(uint64_t ieee, const char *name);

/**
 * Modeles personnels (tpu/ip.json : page "Creer un modele", assistant IA) :
 *  - ip_devices_model_json : JSON d'un modele (personnel, sinon livre), NULL si inconnu ;
 *  - ip_devices_save_model : verifie puis enregistre un modele dans tpu/ip.json
 *    (json : l'objet {"http","status","action"}), recharge les modeles et la
 *    fiche des appareils qui l'utilisent. summary : bilan lisible (ou erreur) ;
 *  - ip_devices_fetch : GET d'une adresse du reseau local (exploration de
 *    l'API d'un appareil), corps de 8 Ko au plus, NULL et err en cas d'echec.
 *    auth : "none", "basic", "digest", "tasmota" ; NULL : basic si user est donne.
 * A liberer par free().
 */
char *ip_devices_model_json(const char *key);

/**
 * Appareil ajoute sans detection (pilote : telephone suivi par la Freebox) :
 * ref = reference du pilote (id de l'hote Freebox), mac = sa MAC (cle).
 */
esp_err_t ip_devices_add_ref(const char *ip, const char *model, const char *ref, const char *mac,
                             const char *alias, int interval_s, uint64_t *ieee_out, char *err, size_t err_len);

/**
 * Pilote externe "ocpp" (bornes de recharge, composant ocpp) : un modele avec
 * "driver":"ocpp" est releve par fetch(ref, chemin de "poll") qui rend un JSON
 * synthetique, ses actions "ocpp:<commande>" passent par action(ref, commande).
 */
typedef esp_err_t (*ipdev_drv_fetch_t)(const char *ref, const char *what, char *buf, size_t cap,
                                       char *err, size_t err_len);
typedef esp_err_t (*ipdev_drv_action_t)(const char *ref, const char *cmd, char *err, size_t err_len);
void ip_devices_set_ocpp_driver(ipdev_drv_fetch_t fetch, ipdev_drv_action_t action);

/**
 * Ecriture d'une mesure modifiable ("set" du modele : URL avec {value}) :
 * raw = valeur brute rangee (celle que la fiche envoie, apres division par le
 * coefficient) ; la valeur de l'appareil est raw / scale - offset. Mise en file : ESP_OK
 * si acceptee, l'appareil est relu apres l'envoi.
 */
esp_err_t ip_devices_write(uint64_t ieee, uint16_t cluster, uint16_t attr, const char *raw, char *err, size_t err_len);

/** Cle d'appareil d'une MAC (EUI-64), 0 si invalide. */
uint64_t ip_devices_mac_key(const char *mac);

/** Operation du pilote Freebox (fbx_op_t) confiee a la tache ipdev. */
esp_err_t ip_devices_fbx_op(int op);

/** Module Freebox (Système > Modules). L'activer necessite Appareils IP (ESP_ERR_INVALID_STATE). */
bool ip_devices_fbx_enabled(void);
esp_err_t ip_devices_fbx_set_enabled(bool on);

/**
 * Paquets (components/packages) :
 *  - modeles lus aussi dans /littlefs/pkg/<id>.models.json (meme format que
 *    tp/ip.json) ; un modele avec "http.base" est un service Internet (HTTPS
 *    vers cette adresse, certificats du bundle) ;
 *  - variables {nom} des URL : {date}, {date+1}, sinon reglages du paquet
 *    (callback, valeur encodee pour l'URL) ;
 *  - appareil de service : cree sans detection, cle derivee de uid.
 */
typedef bool (*ipdev_var_cb_t)(const char *pkg, const char *name, char *out, size_t len);
void ip_devices_set_var_cb(ipdev_var_cb_t cb);
/** Icone du paquet qui fournit un modele ("icon" de son manifeste). */
typedef bool (*ipdev_icon_cb_t)(const char *pkg, char *out, size_t len);
void ip_devices_set_icon_cb(ipdev_icon_cb_t cb);
/** Icone du paquet d'un modele ; false pour un modele hors paquet. */
bool ip_devices_model_icon(const char *model, char *out, size_t len);
void ip_devices_reload_models(void);
esp_err_t ip_devices_add_service(const char *model, const char *uid, const char *alias,
                                 uint64_t *ieee_out, char *err, size_t err_len);
/** Supprime les appareils de ce modele (fiches comprises), renvoie leur nombre. */
int ip_devices_remove_model(const char *model);
/** Appareils de ce modele (0 si aucun). */
int ip_devices_count_model(const char *model);
/** Releve immediat des appareils de ce modele. */
void ip_devices_poll_model(const char *model);
/** Modele connu (charge). */
bool ip_devices_has_model(const char *key);
esp_err_t ip_devices_save_model(const char *key, const char *json, char *summary, size_t len);
char *ip_devices_fetch(const char *ip, uint16_t port, const char *path, const char *auth,
                       const char *user, const char *pass, char *err, size_t err_len);

#ifdef __cplusplus
}
#endif
