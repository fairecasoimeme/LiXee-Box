#pragma once
// ============================================================================
// Minuterie et protections des prises (fiche d'une prise, section
// "Minuterie et protections")
//
// Gere par la box, pour toute prise a marche / arret (Zigbee, Tuya Zigbee,
// appareils IP) : meme commande et meme etat (0006/0000) que le delestage.
//   - arret automatique : eteint la prise offMin minutes apres l'allumage
//     (relance a chaque allumage, quelle qu'en soit l'origine) ;
//   - rallumage automatique : rallume la prise onMin minutes apres
//     l'extinction (sauf apres une coupure par la protection de puissance) ;
//   - protection de puissance : coupe la prise si la puissance active
//     (0B04/050B) depasse maxW pendant maxS secondes ; notification en option.
//     La prise reste coupee (pas de rallumage automatique) jusqu'a ce qu'elle
//     soit rallumee.
// "Au retour du courant" (StartUpOnOff, 0006/4003) est un reglage de la prise
// elle-meme (Zigbee seulement) : lu et ecrit a la demande.
// Les comptes a rebours repartent au demarrage de la box (etat lu a nouveau).
// Fichier : /littlefs/config/plugguard.json.
// ============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PLUG_GUARD_MAX 16

/** Lit plugguard.json et demarre la tache (1 s). */
esp_err_t plug_guard_init(void);

/**
 * Reglages et etat d'une prise :
 * {"cfg":{offOn,offMin,onOn,onMin,pwrOn,maxW,maxS,notify}, "state":0|1|-1,
 *  "power":W|-1, "offIn":s|-1, "onIn":s|-1, "tripped":bool,
 *  "zigbee":bool, "startup":0|1|2|255|-1}
 */
char *plug_guard_device_json(uint64_t ieee);

/** Prises suivies et comptes a rebours : {"plugs":[{"ieee","offIn","onIn","tripped"}]} */
char *plug_guard_status_json(void);

/**
 * Enregistre les reglages d'une prise (objet "cfg" ci-dessus). Tout desactive :
 * la prise n'est plus suivie. ESP_ERR_INVALID_ARG + msg si refuse.
 */
esp_err_t plug_guard_save(uint64_t ieee, const cJSON *cfg, char *msg, size_t msg_len);

/** Appareil supprime : retire ses reglages. */
void plug_guard_forget(uint64_t ieee);

/** StartUpOnOff (Zigbee) : demande de lecture ; ecriture (0, 1, 2 ou 255) puis relecture. */
/**
 * Ecrit plugguard.json si une prise a ete coupee par la protection (ou
 * rallumee depuis) : etat garde au redemarrage. Tache principale (pile en RAM
 * interne), la tache de la minuterie n'ecrit pas en flash.
 */
void plug_guard_flush(void);

esp_err_t plug_guard_startup_read(uint64_t ieee);
esp_err_t plug_guard_startup_write(uint64_t ieee, int value);

#ifdef __cplusplus
}
#endif
