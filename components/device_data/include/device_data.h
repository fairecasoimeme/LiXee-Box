#pragma once

// ============================================================================
// Device Data - Stockage des valeurs cluster/attribut par device Zigbee
//
// Equivalent de DeviceData Arduino (device.h/cpp) porte en C pour ESP-IDF.
//
// Architecture:
//   - Table de pointeurs en RAM (leger: 64 x 8 bytes = 512 bytes)
//   - Chaque device_data_t alloue en PSRAM a la demande
//   - Valeurs stockees comme strings hex (cluster -> attribut -> valeur)
//   - Persistence JSON dans /littlefs/db/<IEEE>.json
//   - Templates depuis /littlefs/tp/<device_id>.json
// ============================================================================

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Constantes
// ============================================================================

#define DEVDATA_MAX_DEVICES      64
#define DEVDATA_MAX_CLUSTERS     16   // Clusters par device (plupart < 10)
#define DEVDATA_INLINE_ATTRS     24   // Attributs par cluster dans la structure
#define DEVDATA_MAX_ATTRS        64   // Au-dela de 24 : bloc PSRAM (cluster 0xFF66 du ZLinky : 27 et plus)
#define DEVDATA_VALUE_LEN        72   // Valeurs hex : 35 octets (libelles TIC de 32 caracteres, noms Tuya)
#define DEVDATA_NAME_LEN         50
#define DEVDATA_UNIT_LEN         20
#define DEVDATA_MODE_LEN         20
#define DEVDATA_ALIAS_LEN        33
#define DEVDATA_MAX_POLL_ITEMS   64   // template ZLinky : 21, plus une liste reprise de la 2.x (PSRAM)

#define DEVDATA_DB_DIR           "/littlefs/db"
#define DEVDATA_TP_DIR           "/littlefs/tp"    // templates livres (remplaces a chaque mise a jour)
#define DEVDATA_TPU_DIR          "/littlefs/tpu"   // templates de l'utilisateur (jamais livres)

// ============================================================================
// Structures - Attribut/Cluster/Device
// ============================================================================

/** Valeur d'un attribut Zigbee (stockee en hex string) */
typedef struct {
    uint16_t attr_id;
    char     value[DEVDATA_VALUE_LEN];
    uint32_t last_update;      // secondes depuis le demarrage (esp_log_timestamp / 1000)
    uint8_t  type;             // type ZCL du dernier rapport, 0 = inconnu
} devdata_attr_t;

/**
 * Cluster avec ses attributs. Les DEVDATA_INLINE_ATTRS premiers sont dans la
 * structure ; les suivants dans attrs_more, alloue au premier depassement et
 * jamais libere ni deplace (des lecteurs parcourent les valeurs sans verrou),
 * garde par le cluster a la remise a vide. Acces : devdata_attr_at().
 */
typedef struct {
    uint16_t        cluster_id;
    devdata_attr_t  attrs_inline[DEVDATA_INLINE_ATTRS];
    devdata_attr_t *attrs_more;     // DEVDATA_MAX_ATTRS - DEVDATA_INLINE_ATTRS elements
    uint8_t         attr_count;
} devdata_cluster_t;

/** Attribut i (0 <= i < attr_count) d'un cluster. */
static inline devdata_attr_t *devdata_attr_at(const devdata_cluster_t *cl, int i)
{
    return i < DEVDATA_INLINE_ATTRS ? (devdata_attr_t *)&cl->attrs_inline[i]
                                    : &cl->attrs_more[i - DEVDATA_INLINE_ATTRS];
}

/** Element de poll list */
typedef struct {
    uint16_t cluster_id;
    uint16_t attr_id;
    uint32_t interval_ms;
    uint32_t last_poll;
    uint16_t manufacturer_code;
} devdata_poll_item_t;

/** Etat d'un template (metadonnees d'un attribut) */
typedef struct {
    char     name[DEVDATA_NAME_LEN];
    uint16_t cluster;
    uint16_t attribute;
    uint16_t manufacturer_code;
    char     mode[DEVDATA_MODE_LEN];
    char     type[DEVDATA_MODE_LEN];
    float    coefficient;
    char     unit[DEVDATA_UNIT_LEN];
    bool     visible;
    bool     writable;
    int      type_writable;
    char     mqtt_device_class[DEVDATA_MODE_LEN];
    char     mqtt_state_class[DEVDATA_MODE_LEN];
    char     mqtt_icon[DEVDATA_MODE_LEN];
    char     type_jauge[DEVDATA_MODE_LEN];
    int      jauge_min;
    int      jauge_max;
    uint16_t poll;              // Periode de scrutation en MINUTES (0 = pas de poll)
    uint8_t  endpoint;          // Ligne propre a un endpoint (2..15), 0 = tout endpoint
    bool     no_matter;         // "matter": 0 : jamais liee au pont Matter (prevision...)
    bool     matter_negate;     // "matter": -1 : signe inverse pour Matter (puissance produite)
} devdata_template_state_t;

/**
 * Ligne de template propre a un endpoint ("endpoint": N, epAttrKey de la
 * LiXee-Box) : la valeur est rangee sous une cle composee (N << 12) | attribut,
 * distincte de celle de l'endpoint 1 (interrupteurs multi-voies). Attributs
 * < 0x1000 et endpoints 2 a 15 ; sinon la cle reste l'attribut.
 */
static inline uint16_t devdata_ep_key(uint16_t attr, uint8_t ep)
{
    return (ep >= 2 && ep <= 15 && attr < 0x1000) ? (uint16_t)((ep << 12) | attr) : attr;
}

/** Action d'un template */
typedef struct {
    char     name[DEVDATA_NAME_LEN];
    uint16_t command;
    uint8_t  endpoint;
    int32_t  value;             // valeur de l'action (DP Tuya, commande de cluster : au-dela de 16 bits)
    uint16_t cluster;
    uint16_t manufacturer_code;
    bool     visible;
    int16_t  rmin, rmax;        // plage du curseur ("min"/"max"), rmin == rmax : 0..100
} devdata_template_action_t;

#define DEVDATA_MAX_TEMPLATE_STATES   64
#define DEVDATA_MAX_TEMPLATE_ACTIONS  48   // actions du fichier + actions dynamiques (codes IR)
#define DEVDATA_MAX_DYN_ACTIONS       32   // actions ajoutees hors fichier, par appareil
#define DEVDATA_MAX_TEMPLATE_BINDS     8
#define DEVDATA_MAX_TEMPLATE_REPORTS  48

/**
 * Entree "report" d'un template : configuration du reporting d'un attribut.
 * Les mesures du ZLinky (index, puissance, tension, courant) n'arrivent QUE
 * par ce mecanisme : le module n'envoie rien tant qu'on ne le lui demande pas.
 */
typedef struct {
    uint16_t cluster;
    uint16_t attribute;
    uint8_t  type;              // Type ZCL de l'attribut (ex: 0x25 uint48)
    uint16_t min_interval;      // s
    uint16_t max_interval;      // s
    uint16_t timeout;
    uint32_t change;            // Variation minimale declenchant un rapport
    uint16_t manufacturer_code;
    uint8_t  mode_mask;         // Bit n = mode Linky n concerne ; 0 = tous modes
    uint8_t  endpoint;          // "endpoint" du template ; 0 = endpoint(s) qui portent le cluster
} devdata_template_report_t;

/** Template complet (alloue en heap/PSRAM a la demande) */
typedef struct {
    devdata_template_state_t  states[DEVDATA_MAX_TEMPLATE_STATES];
    int                       state_count;
    devdata_template_action_t actions[DEVDATA_MAX_TEMPLATE_ACTIONS];
    int                       action_count;
    uint16_t                  bind_clusters[DEVDATA_MAX_TEMPLATE_BINDS];
    int                       bind_count;
    devdata_template_report_t reports[DEVDATA_MAX_TEMPLATE_REPORTS];
    int                       report_count;
    bool                      loaded;
    // Actions du fichier : actions[0..base_action_count[ ; au-dela, actions
    // dynamiques (device_data_set_dynamic_actions). dyn_only : pas de fichier
    // de template, seulement des actions dynamiques (loaded vaut alors true
    // pour que fiche, regles, groupes et MQTT les proposent).
    int                       base_action_count;
    bool                      dyn_only;
    // "occupancy_tech" : techno du capteur Occupancy Sensing (cluster 0406),
    // "pir" (defaut si absent/inconnu), "ultrasonic" ou "radar" (issue #97).
    char                      occupancy_tech[16];
} devdata_template_t;

/** Info device supplementaires */
typedef struct {
    char     linky_mode[8];
    char     power_socket[8];
    char     alias[DEVDATA_ALIAS_LEN];
    char     room[DEVDATA_ALIAS_LEN];   // piece choisie par l'utilisateur, "" si aucune
    char     status[16];
} devdata_info_t;

/**
 * Donnees completes d'un device Zigbee.
 * Alloue en PSRAM via device_data_get_or_create().
 * Taille ~16 KB par device (raisonnable pour PSRAM).
 */
typedef struct {
    uint64_t            ieee_addr;
    devdata_info_t      info;
    devdata_cluster_t   clusters[DEVDATA_MAX_CLUSTERS];
    uint8_t             cluster_count;
    devdata_poll_item_t poll_list[DEVDATA_MAX_POLL_ITEMS];
    uint8_t             poll_count;
    devdata_template_t  *tmpl;       // Alloue separement en heap
    bool                dirty;
} device_data_t;

// ============================================================================
// API publique - Gestion globale
// ============================================================================

esp_err_t device_data_init(void);
esp_err_t device_data_load_all(void);
/** Relit le fichier d'un appareil (edition / import par l'editeur de fichiers). */
esp_err_t device_data_reload(uint64_t ieee_addr);
esp_err_t device_data_save_all(void);
esp_err_t device_data_save(uint64_t ieee_addr);

// ============================================================================
// API publique - Acces aux devices
// ============================================================================

device_data_t* device_data_get_or_create(uint64_t ieee_addr);
device_data_t* device_data_find(uint64_t ieee_addr);

/**
 * Piece du prochain appareil appaire, choisie avant l'ouverture du jumelage
 * (issue #82) : il la porte avant d'etre publie en Matter, un controleur ne
 * lisant la piece qu'a la creation de l'appareil. "" ou NULL : aucune.
 * Oubliee au bout de valid_s secondes, ou des qu'un appareil l'a prise.
 */
void device_data_set_next_room(const char *room, uint32_t valid_s);
/** Donne cette piece a un nouvel appareil qui n'en a pas. true si donnee. */
bool device_data_take_next_room(uint64_t ieee_addr);

/**
 * Supprime l'appareil et son fichier /littlefs/db/<IEEE>.json. L'entree n'est
 * jamais liberee : le slot est marque libre (ieee_addr = 0, valeurs effacees,
 * template marque non charge) et reutilise par le prochain appareil. Un
 * pointeur device_data_t garde par une autre tache reste donc valide en
 * memoire (il peut designer un slot vide ou un autre appareil).
 */
esp_err_t device_data_remove(uint64_t ieee_addr);
int device_data_count(void);
device_data_t* device_data_get_by_index(int index);

// ============================================================================
// API publique - Valeurs cluster/attribut
// ============================================================================

esp_err_t device_data_set_value(uint64_t ieee_addr, uint16_t cluster_id,
                                 uint16_t attr_id, const char *value);
esp_err_t device_data_get_value(uint64_t ieee_addr, uint16_t cluster_id,
                                 uint16_t attr_id, char *out_value, size_t out_len);
const char* device_data_get_value_ptr(uint64_t ieee_addr, uint16_t cluster_id,
                                       uint16_t attr_id);

/**
 * Comme device_data_set_value(), en memorisant aussi le type ZCL du rapport
 * (persiste dans le fichier de l'appareil, cle "_T"). Le type permet un
 * affichage exact : signe des entiers (temperature negative), chaines
 * decodees, flottants. Sans lui, le formatage se rabat sur des heuristiques.
 */
esp_err_t device_data_set_value_typed(uint64_t ieee_addr, uint16_t cluster_id,
                                       uint16_t attr_id, const char *value, uint8_t zcl_type);

/** Attribut stocke (valeur, type, date), ou NULL. */
const devdata_attr_t* device_data_get_attr(uint64_t ieee_addr, uint16_t cluster_id,
                                            uint16_t attr_id);

// ============================================================================
// API publique - Formatage des valeurs (portage de GetValueStatus)
// ============================================================================

/**
 * Registre de statuts STGE (FF66/0x0217 du ZLinky, mode Standard). Le ZLinky
 * l'envoie en texte de 8 chiffres hexadecimaux ("000A0401"), range comme toute
 * chaine en hexa de ses caracteres ("3030304130343031") ; une valeur deja
 * numerique (au plus 8 chiffres) est acceptee telle quelle.
 * @return false si la valeur est vide ou illisible
 */
bool device_data_stge_value(const char *hex, uint32_t *out);

/**
 * Vrai si la valeur stockee est en hexa (longueur paire, chiffres hexa) : la
 * v3 range un texte comme ses octets en hexa. Une fiche reprise d'une
 * LiXee-Box 2.x garde ses chaines en clair ("HC..") : a lire telles quelles.
 */
bool device_data_value_is_hex(const char *value);

/**
 * Convertit une valeur hexa stockee en entier, signe selon le type ZCL (ou,
 * type inconnu, selon une table des attributs signes usuels).
 * @return false si la valeur est vide ou non numerique
 */
bool device_data_hex_to_int64(const char *hex, uint8_t zcl_type,
                              uint16_t cluster_id, uint16_t attr_id, int64_t *out);

/**
 * Formate une valeur brute pour l'affichage, comme GetValueStatus() de la
 * LiXee-Box : type de template "numeric" -> entier, "float" ou coefficient
 * different de 1 -> nombre a 2 decimales ; autre type -> texte decode pour
 * une chaine ZCL, sinon la valeur hexa telle quelle. Chaine vide si aucune
 * valeur n'a ete recue.
 * @return longueur ecrite
 */
size_t device_data_format_value(uint16_t cluster_id, uint16_t attr_id, const char *hex,
                                uint8_t zcl_type, const char *tmpl_type, float coefficient,
                                char *out, size_t out_len);

/** Formate la valeur courante d'un etat de template d'un appareil. */
size_t device_data_format_state(uint64_t ieee_addr, const devdata_template_state_t *state,
                                char *out, size_t out_len);

/**
 * Filtre par mode TIC du ZLinky : un etat dont le champ "mode" liste des
 * modes ("1;3;5;7") n'est affiche que dans ces modes.
 * @param linky_mode  mode courant, ou -1 pour ne pas filtrer (autre appareil,
 *                    mode inconnu)
 */
bool device_data_state_in_mode(const devdata_template_state_t *state, int linky_mode);

/** Mode TIC memorise pour l'appareil (INFO.linkyMode), -1 si inconnu. */
int device_data_linky_mode(uint64_t ieee_addr);

// ============================================================================
// API publique - Poll list
// ============================================================================

esp_err_t device_data_add_poll_item(uint64_t ieee_addr, uint16_t cluster_id,
                                     uint16_t attr_id, uint32_t interval_ms,
                                     uint16_t manufacturer_code);
const devdata_poll_item_t* device_data_get_poll_list(uint64_t ieee_addr, int *out_count);
esp_err_t device_data_update_poll_timestamp(uint64_t ieee_addr, uint16_t cluster_id,
                                             uint16_t attr_id, uint32_t timestamp);

// ============================================================================
// API publique - Templates
// ============================================================================

/**
 * Charge le template <device_id_file> (ex. "263.json") de l'appareil.
 * Deux dossiers (issue #84) : tpu/ (templates de l'utilisateur, jamais
 * touches par une mise a jour) l'emporte sur tp/ (templates livres), modele
 * par modele : 1) modele exact dans tpu/, 2) modele exact dans tp/,
 * 3) "default" de tpu/, 4) "default" de tp/.
 */
esp_err_t device_data_load_template(uint64_t ieee_addr,
                                     const char *device_id_file,
                                     const char *model_name);
const devdata_template_t* device_data_get_template(uint64_t ieee_addr);

/**
 * Template GENERIQUE ("default" d'un DeviceId) : retire les lignes, rapports
 * et binds dont le cluster n'est pas dans la liste des clusters serveur de
 * l'appareil (issue #56 : humidite et pile affichees pour une simple sonde
 * de temperature). Renvoie le nombre de lignes retirees.
 */
int device_data_template_keep_clusters(uint64_t ieee_addr, const uint16_t *clusters, int n);

/**
 * true si la valeur est la "non-valeur" ZCL d'une mesure : 0x8000 en int16
 * (temperature, pression...), 0xFFFF pour l'humidite. Elle n'est alors ni
 * affichee, ni publiee, ni convertie en nombre.
 */
bool device_data_value_invalid(const char *hex, uint8_t zcl_type,
                               uint16_t cluster_id, uint16_t attr_id);

/** true si <file> existe dans tpu/ ou tp/. */
bool device_data_template_exists(const char *file);

/** true si <file> (tpu/ ou tp/) declare le modele (cle exacte). */
bool device_data_template_has_model(const char *file, const char *model);

/**
 * Cherche le fichier de template qui declare le modele, hors <skip>
 * (tpu/ d'abord, puis tp/). Nom du fichier dans out.
 */
bool device_data_template_find_model(const char *model, const char *skip, char *out, size_t len);

/**
 * Actions propres a un appareil, ajoutees apres celles de son template (codes
 * IR appris : une action par code). Gardees par IEEE : reappliquees a chaque
 * chargement du template et a un nouvel appairage. Sans fichier de template,
 * un template ne portant que ces actions est cree (dyn_only). n = 0 les retire.
 */
esp_err_t device_data_set_dynamic_actions(uint64_t ieee_addr, const devdata_template_action_t *actions, int n);
float device_data_get_coefficient(uint64_t ieee_addr, uint16_t cluster_id, uint16_t attr_id);

/**
 * Cle de rangement d'un attribut recu de l'endpoint ep : la cle composee si
 * le template de l'appareil declare cette ligne sur cet endpoint, l'attribut
 * sinon (beaucoup d'appareils n'emettent pas depuis l'endpoint 1).
 */
uint16_t device_data_storage_attr(uint64_t ieee_addr, uint16_t cluster, uint16_t attr, uint8_t ep);

/**
 * Attribut ZCL reel d'une cle de rangement, pour lire ou ecrire. *ep recoit
 * l'endpoint de la ligne de template (0 pour une cle ordinaire).
 */
uint16_t device_data_resolve_key(uint64_t ieee_addr, uint16_t cluster, uint16_t key, uint8_t *ep);

// ============================================================================
// API publique - Serialisation JSON (pour web API)
// ============================================================================

char* device_data_to_json(uint64_t ieee_addr);
char* device_data_all_to_json(void);
char* device_data_cluster_to_json(uint64_t ieee_addr, uint16_t cluster_id);

#ifdef __cplusplus
}
#endif
