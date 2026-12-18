#pragma once
// ============================================================================
// Serveur MCP (Model Context Protocol) : les assistants IA (Claude, ChatGPT...)
// lisent la box par des "outils". Contrat : voir web_mcp.cpp (en-tete).
//
// web_mcp.cpp       : transport HTTP (POST /mcp), JSON-RPC, jetons, routes de
//                     la page de configuration (/api/mcp)
// web_mcp_tools.cpp : table des outils et leur execution
// ============================================================================

#include "esp_http_server.h"
#include "cJSON.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Enregistre /mcp et /api/mcp (avant le handler des fichiers statiques). */
void web_mcp_register(httpd_handle_t server);

/** Serveur MCP actif (Système > Modules, page Assistants IA). */
bool web_mcp_enabled(void);
esp_err_t web_mcp_set_enabled(bool on);

/**
 * Execution d'un outil. args : objet "arguments" de tools/call (jamais NULL,
 * objet vide a defaut). Renvoie le texte du resultat (JSON le plus souvent),
 * alloue par malloc, ou NULL avec le message d'erreur dans err (resultat
 * "isError" : argument invalide, donnee absente...).
 */
typedef char *(*mcp_tool_fn)(const cJSON *args, char *err, size_t err_len);

// Droit requis par un outil
#define MCP_RIGHT_READ     0   // lecture : tous les acces
#define MCP_RIGHT_CONTROL  1   // commandes (appareils, scenes, chauffage)
#define MCP_RIGHT_ADMIN    2   // avance : requetes Zigbee brutes, edition des regles et des groupes d'actions

typedef struct {
    const char *name;          // nom stable (anglais, snake_case)
    const char *title;         // titre affiche par le client
    const char *description;   // pour le modele : quand et comment l'utiliser
    const char *input_schema;  // JSON Schema des arguments
    uint8_t     right;         // MCP_RIGHT_*
    mcp_tool_fn run;
} mcp_tool_t;

/** Table des outils (statique). */
const mcp_tool_t *mcp_tools(int *count);

/** Nom du jeton de l'appel en cours (journal des commandes), "" hors appel. */
const char *mcp_caller_name(void);

/** Appel en cours fait avec le droit avance (false hors appel). */
bool mcp_caller_is_admin(void);

// ----------------------------------------------------------------------------
// Interface interne entre web_mcp.cpp (magasin des acces) et web_mcp_oauth.cpp
// (serveur d'autorisation OAuth 2.1 : claude.ai, ChatGPT, appli mobile)
// ----------------------------------------------------------------------------

#define MCP_ACCESS_TTL_S   3600                 // jeton d'acces OAuth : 1 h
#define MCP_REFRESH_TTL_S  (90u * 24 * 3600)    // jeton de renouvellement : 90 jours
#define MCP_TOKEN_STR_LEN  64

/**
 * Controles communs aux routes MCP et OAuth : serveur actif, tunnel autorise
 * et protege, origine (check_origin : pas pour une navigation venant d'un
 * autre site, comme la page d'autorisation ouverte depuis claude.ai).
 * false : la reponse a ete envoyee.
 */
bool mcp_gate_check(httpd_req_t *req, bool check_origin);

/** Emetteur OAuth : https://<sous-domaine> via le tunnel, http://<Host> en local. */
bool mcp_issuer(httpd_req_t *req, char *out, size_t len);

/** Chaine aleatoire de 256 bits en base64url, precedee de prefix. */
void mcp_random_token(const char *prefix, char *out, size_t len);

/** Empreinte SHA-256. */
void mcp_sha256(const char *s, size_t n, uint8_t out[32]);

/** mcp_grant_issue / mcp_grant_refresh : heure de la box inconnue (pas encore de NTP). */
#define MCP_GRANT_NO_TIME (-2)

/** Le client OAuth a un acces accorde (non expire). */
bool mcp_client_has_grant(const char *client_id);

/** Freins des essais de mot de passe, partages avec /login (web_server.cpp). */
uint32_t web_login_wait_s(httpd_req_t *req);
void web_login_failed(httpd_req_t *req);
void web_login_succeeded(httpd_req_t *req);

/**
 * Acces OAuth accorde a un client : un seul par client (le precedent est
 * remplace). access / refresh : jetons en clair a rendre au client.
 * @return 0, ou -1 si la liste des acces est pleine
 */
int mcp_grant_issue(const char *client_id, const char *name, bool control, bool admin,
                    char *access, char *refresh, size_t len);

/**
 * Renouvellement (rotation) : refresh devient invalide, nouveaux jetons.
 * @return 0, ou -1 (jeton inconnu, expire ou d'un autre client)
 */
int mcp_grant_refresh(const char *client_id, const char *refresh,
                      char *access, char *refresh_out, size_t len, bool *control, bool *admin);

/**
 * Journal des requetes MCP et OAuth (page Assistants IA) : pour voir jusqu'ou
 * va un client qui n'arrive pas a se connecter. Tache HTTP seule.
 *  begin  : nouvelle entree (heure, tunnel ou local, methode, chemin, User-Agent)
 *  detail : precision (methode JSON-RPC, outil, client OAuth, motif d'un refus)
 *  status : code HTTP de la reponse
 */
void mcp_journal_begin(httpd_req_t *req);
void mcp_journal_detail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void mcp_journal_status(int status);

/** Routes OAuth (web_mcp_oauth.cpp) et chargement des clients enregistres. */
void web_mcp_oauth_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
