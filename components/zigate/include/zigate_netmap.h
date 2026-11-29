#pragma once

// ============================================================================
// Carte du reseau Zigbee : tables de voisinage (Mgmt_Lqi_req, commande ZiGate
// 0x004E, reponse 0x804E) du coordinateur puis de chaque routeur trouve.
//
// Analyse a la demande seulement : une requete a la fois, espacees, jamais
// vers un appareil sur pile (une rafale sature la file de la ZiGate). Les
// voisins montrent qui entend qui et avec quelle qualite de lien, pas le
// chemin reellement emprunte par les trames (table de routage).
// ============================================================================

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NETMAP_MAX_NODES  96
#define NETMAP_MAX_LINKS  320

/** Type d'un noeud (champ du bitmap de la table de voisinage) */
enum { NETMAP_COORD = 0, NETMAP_ROUTER = 1, NETMAP_END_DEVICE = 2, NETMAP_UNKNOWN = 3 };

/** Etat de l'interrogation d'un noeud */
enum {
    NETMAP_NODE_PENDING = 0,    // a interroger
    NETMAP_NODE_OK,             // table lue
    NETMAP_NODE_NO_ANSWER,      // pas de reponse (injoignable)
    NETMAP_NODE_SKIPPED,        // non interroge (terminal, appareil sur pile)
};

typedef struct {
    uint16_t short_addr;
    uint64_t ieee;          // 0 si inconnu
    uint8_t  type;          // NETMAP_COORD...
    uint8_t  status;        // NETMAP_NODE_...
    uint8_t  entries;       // taille de sa table de voisinage
    bool     known;         // dans la base Zigbee de la box (ou coordinateur)
} netmap_node_t;

typedef struct {
    uint16_t from;          // appareil dont la table a ete lue
    uint16_t to;            // voisin
    uint8_t  lqi;           // qualite du lien vue par 'from'
    uint8_t  rel;           // 0 parent, 1 enfant, 2 frere, 3 aucun / ancien enfant
    uint8_t  depth;
    uint8_t  type;          // type du voisin
    bool     rx_idle;       // voisin a l'ecoute en permanence
    bool     permit_join;
} netmap_link_t;

typedef enum { NETMAP_IDLE = 0, NETMAP_RUNNING, NETMAP_DONE } netmap_state_t;

typedef struct {
    netmap_state_t state;
    uint32_t started_s;     // secondes depuis le demarrage
    uint32_t ended_s;
    int64_t  started_epoch; // 0 si l'heure n'est pas connue
    int      node_count;
    int      link_count;
    int      queried;       // noeuds interroges
    int      to_query;      // noeuds a interroger (connus a cet instant)
} netmap_info_t;

/** Lance une analyse (ESP_ERR_INVALID_STATE si une analyse est en cours) */
esp_err_t zigate_netmap_start(void);

/** Reponse 0x804E de la ZiGate (tache de reception) */
void zigate_netmap_on_response(const uint8_t *payload, uint16_t len);

/** Statut 0x8000 d'une commande (numero de sequence repris par la reponse 0x804E). */
void zigate_netmap_on_status(uint8_t status, uint8_t seq, uint16_t cmd);

/**
 * Copie du dernier resultat. nodes / links peuvent etre NULL (etat seul).
 * Les compteurs de 'info' donnent le nombre d'elements copies.
 */
void zigate_netmap_copy(netmap_info_t *info, netmap_node_t *nodes, int max_nodes,
                        netmap_link_t *links, int max_links);

#ifdef __cplusplus
}
#endif
