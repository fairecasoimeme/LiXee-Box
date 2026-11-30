#pragma once
// ============================================================================
// Paquets (niveau 2 des modules) : fichiers JSON sans code, installes depuis
// le catalogue LiXee (index signe), livres avec le firmware (/littlefs/pkgs)
// ou depuis un fichier (non verifies). Voir PACKAGES.md.
//
// Un paquet apporte des modeles d'appareils IP (meme format que tp/ip.json),
// des services Internet (modele avec "http.base" : appareil virtuel cree a
// l'installation), des reglages ({cle} dans les URL) et peut allumer un
// pilote integre ("requires.driver" : "freebox").
// ============================================================================
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Charge les paquets installes et l'index en cache. Apres ip_devices_init(). */
esp_err_t packages_init(void);

/** Etat complet pour la page Système > Modules (a liberer par free()). */
char *packages_list_json(void);

/**
 * Installation (ou mise a jour) :
 *  - packages_install : depuis le catalogue (telechargement, empreinte) ou les
 *    paquets livres, selon la version la plus recente ; reseau dans une tache
 *    de fond (ESP_ERR_INVALID_STATE si une operation est en cours), resultat
 *    dans packages_list_json ("busy", "message", "ok") ;
 *  - packages_install_text : paquet fourni (fichier), non verifie, immediat.
 * settings : reglages {cle: valeur} (peut etre NULL).
 */
esp_err_t packages_install(const char *id, const cJSON *settings, char *msg, size_t len);
esp_err_t packages_install_text(const char *text, size_t text_len, const cJSON *settings, char *msg, size_t len);

/** Paquet installe. */
bool packages_is_installed(const char *id);

esp_err_t packages_uninstall(const char *id, char *msg, size_t len);
esp_err_t packages_set_settings(const char *id, const cJSON *settings, char *msg, size_t len);

/** Relit l'index du catalogue (tache de fond). url : autre catalogue (essais), NULL : celui enregistre. */
esp_err_t packages_refresh(const char *url, char *msg, size_t len);

#ifdef __cplusplus
}
#endif
