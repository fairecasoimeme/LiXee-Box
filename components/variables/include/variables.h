#pragma once
// ============================================================================
// Variables virtuelles (page Config > Variables)
//
// Valeurs gardees par la box, sans appareil derriere : interrupteur, nombre
// (min, max, pas, unite), liste (choix), texte, bouton (impulsion, sans
// valeur). Lues et modifiees par l'interface (page Variables, carte de la
// page Synthese), les regles (declencheur, condition, action, {var:Nom}),
// l'IA (MCP), Matter (interrupteur, bouton) et MQTT (Home Assistant).
//
// Chaque changement appelle les fonctions enregistrees (variables_add_listener)
// dans la tache qui fait le changement : elles doivent rester courtes et ne
// pas ecrire en flash (la tache des regles a une pile en PSRAM).
// Fichier /littlefs/config/variables.json : definitions, et valeurs des
// variables "persist" ; les valeurs sont ecrites par variables_flush()
// (boucle principale), au plus toutes les 10 s.
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VARS_MAX          32
#define VAR_NAME_LEN      32
#define VAR_VALUE_LEN     64
#define VAR_UNIT_LEN      8
#define VAR_OPTIONS_LEN   160      // choix d'une liste, separes par '|'

typedef enum {
    VAR_SWITCH = 0,
    VAR_NUMBER,
    VAR_LIST,
    VAR_TEXT,
    VAR_BUTTON,
} var_type_t;

typedef struct {
    uint32_t   uid;                      // identifiant stable (MQTT, Matter)
    char       name[VAR_NAME_LEN];
    var_type_t type;
    char       value[VAR_VALUE_LEN];     // "1"/"0", nombre, choix, texte ; "" pour un bouton
    char       init[VAR_VALUE_LEN];      // valeur de depart (enregistree a la place de value si !persist)
    double     min, max, step;
    char       unit[VAR_UNIT_LEN];
    char       options[VAR_OPTIONS_LEN];
    bool       persist;                  // valeur gardee au redemarrage
    bool       show;                     // carte de la page Synthese
    bool       matter;                   // publiee dans Matter (interrupteur, bouton)
    bool       mqtt;                     // publiee en MQTT (Home Assistant)
    int        matter_ep;                // endpoint Matter memorise, 0 si aucun
    uint32_t   presses;                  // appuis d'un bouton depuis le demarrage
    uint32_t   changed;                  // epoch du dernier changement (0 : inconnu)
} variable_t;

/** Evenement de changement : copie de la variable apres le changement. */
typedef void (*variables_listener_t)(const variable_t *v, const char *origin);

/** Charge variables.json. */
esp_err_t variables_init(void);

/** Fonction appelee a chaque changement de valeur ou appui (4 au plus). */
void variables_add_listener(variables_listener_t fn);
/** Fonction appelee apres un changement de definitions (ajout, suppression, renommage) ; 4 au plus. */
void variables_add_defs_listener(void (*fn)(void));

int  variables_count(void);
/** Copie de la variable d'index i ; faux si hors limites. */
bool variables_get(int i, variable_t *out);
/** Recherche par nom (insensible a la casse). */
bool variables_find(const char *name, variable_t *out);
bool variables_find_uid(uint32_t uid, variable_t *out);

/**
 * Change la valeur (texte) d'une variable : "1"/"0"/"on"/"off"/"true"/"false"
 * pour un interrupteur, nombre borne et arrondi au pas, choix exact d'une
 * liste (insensible a la casse), texte tronque. Bouton : appui.
 * ESP_ERR_NOT_FOUND / ESP_ERR_INVALID_ARG + msg.
 */
esp_err_t variables_set(const char *name, const char *value, const char *origin, char *msg, size_t msg_len);

/**
 * Operation d'une action de regle : "set" (valeur), "on", "off", "toggle",
 * "inc" / "dec" (d'un pas, ou de value si donne), "press" (bouton).
 */
esp_err_t variables_apply(const char *name, const char *op, const char *value, const char *origin,
                          char *msg, size_t msg_len);

/** Valeur affichable ("Activé" / "Désactivé", "55 °C", choix, texte) ; faux si inconnue. */
bool variables_display(const char *name, char *out, size_t len);

/** {"variables":[...],"max":32} */
char *variables_list_json(void);

/**
 * Creation (pas de "uid") ou remplacement (uid connu) depuis un objet JSON :
 * name, type ("switch", "number", "list", "text", "button"), value, min,
 * max, step, unit, options (tableau ou "a|b|c"), persist, show, matter, mqtt.
 */
esp_err_t variables_save_json(const char *body, size_t len, char *msg, size_t msg_len);
esp_err_t variables_delete(const char *name);

/** Endpoint Matter memorise (0 : aucun). Ecrit le fichier s'il change (tache a pile interne). */
void variables_set_matter_ep(uint32_t uid, int ep);

/** Ecrit les valeurs a garder si elles ont change (boucle principale, chaque seconde). */
void variables_flush(bool force);

const char *variables_type_key(var_type_t t);

#ifdef __cplusplus
}
#endif
