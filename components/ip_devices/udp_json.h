#pragma once
// ============================================================================
// Transport UDP JSON des appareils IP (WiZ, Marstek Venus...) : voir
// IP_DEVICES.md, section "Transport UDP".
//
// Une requete = un datagramme JSON, une reponse = un datagramme JSON venu de
// la meme adresse. Pas de connexion : une socket le temps d'un echange, puis
// plus rien (aucune RAM interne gardee entre deux releves).
// ============================================================================
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Verrou des echanges (une fois, avant toute tache qui s'en sert). */
void udpj_init(void);

/**
 * Echange avec un appareil : envoie req a ip:port, attend la reponse de cette
 * adresse dans buf (texte termine par 0). Renvoie le datagramme tant qu'il
 * n'arrive rien, jusqu'a tries envois de timeout_ms chacun.
 *  - same_src : port source = port de l'appareil (Marstek ne repond qu'a lui) ;
 *  - requete JSON-RPC '{"id":N,...' : N remplace par un compteur et la reponse
 *    doit porter le meme id (une reponse en retard d'un echange precedent,
 *    possible avec un port source fixe, est ignoree).
 * Un seul echange a la fois pour toute la box (verrou) : la recherche et les
 * releves ne se disputent pas un port source fixe.
 * ESP_ERR_TIMEOUT : pas de reponse ; ESP_ERR_INVALID_SIZE : reponse tronquee.
 */
esp_err_t udpj_request(const char *ip, uint16_t port, bool same_src, const char *req,
                       char *buf, size_t cap, int timeout_ms, int tries);

/** Appareil qui a repondu a une diffusion (adresse IPv4, ordre reseau). */
typedef void (*udpj_found_cb_t)(uint32_t ip_be, const char *resp, void *ctx);

/**
 * Diffusion de req sur le port (255.255.255.255), puis reponses recueillies
 * pendant wait_ms (une par appareil, doublons ignores par l'appelant). buf :
 * tampon de reception (PSRAM) fourni par l'appelant. Renvoie le nombre de
 * reponses, -1 si la diffusion est impossible.
 */
int udpj_broadcast(uint16_t port, bool same_src, const char *req, int wait_ms,
                   char *buf, size_t cap, udpj_found_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
