#pragma once

#include "esp_err.h"
#include <stdint.h>
#include "matter_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Matter Bridge - Couche pont entre Zigbee (ZiGate) et Matter
// Le device ESP32 se presente comme un "Bridge" Matter (device type 0x000E)
// Chaque device Zigbee appaire est expose comme un endpoint Matter
// ============================================================================

// --- Configuration du Bridge ---
#define MATTER_BRIDGE_VENDOR_ID       0xFFF1  // Test VID (a changer pour production)
#define MATTER_BRIDGE_PRODUCT_ID      0x8001
#define MATTER_BRIDGE_PRODUCT_NAME    "LiXee MatterBridge"
#define MATTER_BRIDGE_VENDOR_NAME     "LiXee"
#define MATTER_BRIDGE_HW_VERSION      1
#define MATTER_BRIDGE_SW_VERSION_STR  "3.6"

// Nombre max d'endpoints dynamiques (devices Zigbee exposes via Matter)
#define MATTER_BRIDGE_MAX_ENDPOINTS   32

// --- Types de devices Matter supportes ---
// Mapping depuis les Device IDs Zigbee vers Matter
typedef enum {
    MATTER_DEV_ON_OFF_LIGHT       = 0x0100,  // ZCL 0x0100
    MATTER_DEV_DIMMABLE_LIGHT     = 0x0101,  // ZCL 0x0101
    MATTER_DEV_COLOR_LIGHT        = 0x0102,  // ZCL 0x0102
    MATTER_DEV_ON_OFF_PLUG        = 0x010A,  // ZCL 0x0009 -> Matter Plug
    MATTER_DEV_CONTACT_SENSOR     = 0x0015,
    MATTER_DEV_OCCUPANCY_SENSOR   = 0x0107,
    MATTER_DEV_TEMPERATURE_SENSOR = 0x0302,
    MATTER_DEV_HUMIDITY_SENSOR    = 0x0307,
    MATTER_DEV_DOOR_LOCK          = 0x000A,
    MATTER_DEV_WINDOW_COVERING    = 0x0202,
    MATTER_DEV_THERMOSTAT         = 0x0301,
    MATTER_DEV_POWER_SOURCE       = 0x0011,
    MATTER_DEV_ENERGY_METER       = 0x0510,  // Electrical Sensor
} matter_device_type_t;

/**
 * Initialise le stack Matter en mode Bridge
 * Configure le root node, DAC, et demarre le commissioning
 */
esp_err_t matter_bridge_init(void);

/**
 * Efface de la NVS les donnees Matter qu'une version precedente gardait et
 * que la pile ne relit plus (abonnements persistes, cache de reprise de
 * session plus grand). A appeler avant matter_bridge_init(), y compris quand
 * le demarrage de Matter est saute (issue #107).
 */
void matter_bridge_nvs_cleanup(void);

/**
 * Demarre le stack Matter (apres init)
 */
esp_err_t matter_bridge_start(void);

/**
 * Ajoute un endpoint dynamique pour un device Zigbee
 * @param zigbee_ieee     Adresse IEEE du device Zigbee
 * @param device_type     Type de device Matter a creer
 * @param label           Nom/alias du device (NodeLabel)
 * @param preferred_ep    Endpoint deja attribue a ce device lors d'un demarrage
 *                        precedent, a reprendre ; -1 pour un nouveau device.
 *                        Garder le meme endpoint conserve l'appareil dans les
 *                        controleurs (Home Assistant) d'un redemarrage a l'autre.
 * @return Endpoint ID assigne, ou -1 en cas d'erreur
 */
int matter_bridge_add_endpoint(uint64_t zigbee_ieee, matter_device_type_t device_type,
                                const char *label, int preferred_ep);

/**
 * true une fois esp_matter::start() reussi (pile et verrou disponibles)
 */
bool matter_bridge_is_started(void);

/**
 * Relance les annonces DNS-SD de Matter (retrait puis publication, dans le
 * mode d'appairage en cours), sur la tache de la pile. A appeler quand le
 * mDNS de la box est pret ; les nouvelles adresses Ethernet la declenchent
 * d'elles-memes. Sans effet si Matter n'est pas demarre.
 */
void matter_bridge_dnssd_refresh(void);

/**
 * Codes d'appairage du pont (connus apres matter_bridge_start()).
 * @param qr_code      Recoit la charge utile du QR code ("MT:..."), "" si inconnue
 * @param manual_code  Recoit le code manuel (11 chiffres), "" si inconnu
 * @return true si au moins un des deux codes est connu
 */
bool matter_bridge_get_onboarding_codes(const char **qr_code, const char **manual_code);

/**
 * Publie un index d'energie Zigbee (cluster Metering 0x0702) comme energie
 * cumulee importee Matter (ElectricalEnergyMeasurement).
 * @param endpoint_id  Endpoint Matter du compteur
 * @param attr_id      0x0000 (index total) ou index tarifaires, adresses paires
 *                     0x0100..0x0112 (Tier1..Tier10)
 * @param wh           Valeur de l'index, en Wh
 */
esp_err_t matter_bridge_report_energy_index(int endpoint_id, uint16_t attr_id, uint64_t wh);

/**
 * Publie le prix courant du kWh (cluster standard CommodityPrice, 0x0095) sur
 * l'EP Linky, d'apres la configuration tarifaire de la page Energie (voir
 * energy_service_get_live()). Sans effet si l'endpoint n'a pas la capacite
 * MCAP_LINKY_PRICE (voir matter_profile.h).
 * @param endpoint_id  Endpoint Matter du ZLinky
 * @param price_eur_per_kwh  Prix EUR/kWh de la periode tarifaire en cours ;
 *                           <= 0 efface le prix courant (valeur Nullable null,
 *                           tarif pas encore configure sur la page Energie)
 * @param tariff_name  Libelle de la periode en cours ("Heures Creuses"...),
 *                      peut etre NULL
 * @return ESP_ERR_INVALID_STATE si Matter n'est pas demarre ou si l'heure
 *         n'est pas encore synchronisee (rien n'est publie : periodStart
 *         serait faux), ESP_ERR_NOT_FOUND si l'EP n'a pas le cluster
 */
esp_err_t matter_bridge_report_tariff_price(int endpoint_id, double price_eur_per_kwh,
                                            const char *tariff_name);

/**
 * Publie l'intensite carbone du reseau (cluster standard Electrical Grid
 * Conditions, 0x00A0) sur un endpoint qui a la capacite MCAP_GRID_CONDITIONS.
 * Periode : le quart d'heure en cours ; niveau bas / moyen / haut deduit de la
 * valeur. Sans heure synchronisee, la valeur est gardee et publiee par
 * matter_bridge_grid_carbon_tick().
 * @return ESP_ERR_NOT_FOUND si l'endpoint n'a pas le cluster,
 *         ESP_ERR_INVALID_STATE si Matter n'est pas demarre ou l'heure inconnue
 */
esp_err_t matter_bridge_report_grid_carbon(int endpoint_id, int32_t gco2_per_kwh);

/**
 * A appeler chaque minute : met a jour LocalGenerationAvailable (Linky
 * producteur ou compteur de production configure, sauf valeur ecrite par un
 * controleur), republie l'intensite locale quand un surplus injecte mesure
 * apparait ou disparait (0 gCO2/kWh pendant le surplus, issue #154) et les
 * intensites en attente d'heure synchronisee.
 */
void matter_bridge_grid_carbon_tick(void);

/** Etat d'un endpoint Electrical Grid Conditions (diagnostic /api/matter/status). */
typedef struct {
    int      endpoint;
    int32_t  gco2;          // derniere valeur recue, -1 aucune
    bool     pending;       // en attente de l'heure
    uint32_t published;     // nombre de publications reussies
    int32_t  last_error;    // derniere erreur CHIP (0 aucune)
    bool     surplus;       // intensite locale publiee a 0 (surplus injecte)
    int8_t   local_generation; // LocalGenerationAvailable : -1 null, 0 false, 1 true
    bool     local_generation_forced; // ecrit par un controleur (NVS)
} matter_grid_info_t;
bool matter_bridge_grid_info(int index, matter_grid_info_t *out);

/** Polluants d'un capteur de qualite de l'air (MCAP_AIR_QUALITY). */
typedef enum {
    MATTER_AIR_PM25 = 0,
    MATTER_AIR_PM10,
    MATTER_AIR_NO2,
    MATTER_AIR_O3,
    MATTER_AIR_COUNT
} matter_air_pollutant_t;

/**
 * Concentration d'un polluant (ug/m3) : met a jour la qualite de l'air
 * (cluster Air Quality 0x005B) de l'endpoint, le pire des sous-indices
 * europeens (EAQI), sauf si une qualite explicite a ete recue.
 */
esp_err_t matter_bridge_report_air_pollutant(int endpoint_id, matter_air_pollutant_t p, float ugm3);

/** Qualite de l'air explicite, enum Matter AirQualityEnum (0 inconnu .. 6). */
esp_err_t matter_bridge_report_air_quality(int endpoint_id, int air_quality);

/**
 * Publie le calendrier tarifaire complet (cluster standard CommodityTariff,
 * 0x0700, issue #140) sur l'EP Linky, pour un abonnement HC/HP uniquement
 * (energy_tariff_is_hchp()). Reconstruit entierement DayEntries/DayPatterns/
 * CalendarPeriods/TariffComponents/TariffPeriods/TariffInfo/TariffUnit/
 * StartDate a chaque appel ; a l'appelant de ne rappeler que si les horaires
 * de bascule ou les prix ont change (voir matter_device_manager.cpp).
 * @param endpoint_id   Endpoint Matter du ZLinky
 * @param transitions   Horaires de bascule HC/HP appris, tries, minutes
 *                       depuis minuit (voir power_stats_transitions())
 * @param count         Nombre d'horaires dans transitions[] ; doit etre pair
 *                       et >= 2, sinon ESP_ERR_INVALID_ARG
 * @param hc_price       Prix EUR/kWh en Heures Creuses
 * @param hp_price       Prix EUR/kWh en Heures Pleines
 * @param hc_now         Vrai si la periode en cours (a l'appel) est HC
 * @return ESP_ERR_NOT_FOUND si l'EP n'a pas le cluster, ESP_ERR_INVALID_ARG
 *         si count est invalide
 */
esp_err_t matter_bridge_report_tariff_calendar(int endpoint_id, const int16_t *transitions,
                                               int count, double hc_price, double hp_price,
                                               bool hc_now);

/**
 * Fait avancer CurrentDay/NextDay/CurrentDayEntry/NextDayEntry de chaque
 * instance CommodityTariff connue (Instance::TariffTimeAttrsSync(), rien
 * d'autre ne le fait). A appeler periodiquement (meme cadence que
 * matter_device_manager_tariff_price_tick(), ~60 s).
 */
void matter_bridge_tariff_time_sync_tick(void);

/**
 * Supprime un endpoint dynamique
 */
esp_err_t matter_bridge_remove_endpoint(int endpoint_id);

/**
 * Met a jour une valeur d'attribut Matter (pousse par le Zigbee)
 * Appele quand on recoit un attribute report de la ZiGate
 */
esp_err_t matter_bridge_update_attribute(int endpoint_id, uint32_t cluster_id,
                                          uint32_t attr_id, const void *value, size_t size);

/**
 * Complete ou met a jour VendorName / ProductName (BridgedDeviceBasicInformation,
 * 0x0039) : cree l'attribut s'il n'existait pas encore (fabricant/modele
 * Zigbee pas encore connus a la creation de l'endpoint), sinon met a jour sa
 * valeur. vendor/model NULL ou vides : aucune action pour ce champ.
 */
esp_err_t matter_bridge_update_bridged_identity(int endpoint_id, const char *vendor,
                                                const char *model);

/**
 * Ajoute un endpoint dont les types d'appareil et clusters viennent du profil
 * du template (voir matter_profile.h). Memes regles que
 * matter_bridge_add_endpoint() pour preferred_ep.
 */
int matter_bridge_add_endpoint_profile(uint64_t ieee, const matter_profile_t *profile,
                                       const char *label, int preferred_ep);

/**
 * Appareil multi-voies compose (issue #189) : un Bridged Node parent (identite,
 * mesures) et, dessous, la voie On/Off principale (tag Common Number 1).
 * @param preferred_ep  Endpoint deja attribue a la voie principale, -1 sinon ;
 *                      celui du parent est garde en NVS
 * @param parent_ep     Recoit l'endpoint du parent
 * @return Endpoint de la voie principale, -1 en cas d'erreur (rien n'est cree)
 */
int matter_bridge_add_composed_profile(uint64_t ieee, const matter_profile_t *profile,
                                       const char *label, int preferred_ep, int *parent_ep);

/** Voie On/Off suivante d'un appareil compose ; number : tag Common Number (0..30). */
int matter_bridge_add_way_endpoint(int parent_ep, bool light, const char *label,
                                   uint8_t number, int preferred_ep);

// ----------------------------------------------------------------------------
// Endpoints virtuels : appareils propres au pont (thermostats virtuels), sans
// appareil Zigbee derriere
// ----------------------------------------------------------------------------

/**
 * Ecriture d'un controleur sur un endpoint virtuel (valeur numerique de
 * l'attribut ; is_null pour un attribut nullable mis a null).
 * @return ESP_ERR_NOT_FOUND si l'endpoint n'est pas virtuel : la commande
 *         suit alors le chemin des appareils Zigbee
 */
typedef esp_err_t (*matter_virtual_write_cb_t)(int endpoint_id, uint32_t cluster_id,
                                               uint32_t attr_id, int32_t value, bool is_null);
/** Ajoute un module d'endpoints virtuels (thermostats, groupes d'actions...) : 6 au plus. */
void matter_bridge_set_virtual_write_cb(matter_virtual_write_cb_t cb);

/**
 * Un preset personnalise de thermostat (issue #80), en plus des deux presets
 * fixes Confort/Hors-gel. handle : 0x03.. (0x01/0x02 reserves aux fixes).
 * heating_setpoint en centiemes de degre. scenario : valeur numerique de
 * chip::app::Clusters::Thermostat::PresetScenarioEnum (pas de dependance aux
 * headers Matter ici, cote C pur).
 */
#define MATTER_PRESET_NAME_LEN     32
#define MATTER_PRESET_MAX_CUSTOM   3
typedef struct {
    uint8_t  handle;
    char     name[MATTER_PRESET_NAME_LEN];
    int32_t  heating_setpoint;
    uint8_t  scenario;
} matter_preset_t;

/**
 * Invoque quand un controleur Matter selectionne un preset (commande
 * SetActivePresetRequest du cluster Thermostat, feature Presets) sur un
 * thermostat virtuel. handle : 0x01 "Confort", 0x02 "Hors-gel", 0x03+ un
 * preset personnalise (issue #80). Ne concerne que les endpoints crees avec
 * matter_profile_t.presets (voir matter_bridge_add_virtual_endpoint).
 */
typedef esp_err_t (*matter_thermostat_preset_cb_t)(int endpoint_id, uint8_t handle);
/** Un seul module gere les presets (les thermostats virtuels). */
void matter_bridge_set_thermostat_preset_cb(matter_thermostat_preset_cb_t cb);

/**
 * Invoque quand un controleur Matter valide l'edition des presets
 * personnalises d'un thermostat virtuel (AtomicRequest CommitWrite sur
 * l'attribut Presets, issue #80). Notification seule : le contenu final est
 * a relire via matter_bridge_get_thermostat_custom_presets().
 */
typedef esp_err_t (*matter_thermostat_preset_commit_cb_t)(int endpoint_id);
/** Un seul module gere les presets (les thermostats virtuels). */
void matter_bridge_set_thermostat_preset_commit_cb(matter_thermostat_preset_commit_cb_t cb);

/**
 * Lit la liste de presets personnalises courante d'un endpoint, telle que
 * retenue par le delegate Matter apres un commit (voir
 * matter_thermostat_preset_commit_cb_t). A appeler depuis la tache des
 * thermostats (prend lixee_chip_lock() en interne : ordre de verrou
 * identique a matter_sync_all()/SyncFromZone, jamais l'inverse).
 * @return false si l'endpoint n'a pas de delegate Presets.
 */
bool matter_bridge_get_thermostat_custom_presets(int endpoint_id, matter_preset_t *out,
                                                 int max_out, int *out_count);

/**
 * Met a jour le contenu des presets Matter "Confort"/"Hors-gel" et des
 * presets personnalises (issue #80) d'une zone de thermostat virtuel, ainsi
 * que le handle actif courant, pour qu'un controleur Matter les lise a jour.
 * Consignes en centiemes de degre (comme matter_bridge_set_number sur
 * 0x0201/0x0012). active_custom_handle : 0 si Confort/Hors-gel est actif
 * (voir frost_active), sinon le handle du preset personnalise actif. Sans
 * effet si l'endpoint n'a pas la feature Presets.
 */
void matter_bridge_set_thermostat_presets(int endpoint_id, int32_t comfort_setpoint,
                                          int32_t frost_setpoint, bool frost_active,
                                          const matter_preset_t *custom, int custom_count,
                                          uint8_t active_custom_handle);

/**
 * Commandes (invocations, pas des ecritures d'attribut) recues sur un
 * endpoint virtuel : Boost / CancelBoost (Water Heater Management) et
 * ChangeToMode (Water Heater Mode / Mode Base). Contrairement aux ecritures
 * d'attribut (matter_virtual_write_cb_t), ces commandes n'ont pas d'attribut
 * cible : le module proprietaire de l'endpoint les identifie par leur type.
 */
typedef enum {
    MATTER_VCMD_WH_CHANGE_MODE = 1,   // value = nouveau CurrentMode (0x4000/0x4001/0x4002)
    MATTER_VCMD_WH_BOOST       = 2,   // boost != NULL
    MATTER_VCMD_WH_CANCEL_BOOST = 3,
    // Energy EVSE (borne OCPP, issue #165) : value en amperes
    MATTER_VCMD_EVSE_ENABLE    = 4,   // EnableCharging : courant max demande
    MATTER_VCMD_EVSE_DISABLE   = 5,   // Disable : suspendue, la session continue
    MATTER_VCMD_EVSE_USER_MAX  = 6,   // ecriture de UserMaximumChargeCurrent
} matter_virtual_cmd_t;

/** Parametres de la commande Boost (Water Heater Management, 0x0094/0x00). */
typedef struct {
    uint32_t duration_s;        // duree avant retour au mode precedent
    bool     one_shot;
    bool     emergency;
    bool     has_temp;
    int16_t  temp_centidegrees; // TemporarySetpoint (x0,01 degC), valide si has_temp
} matter_wh_boost_t;

/**
 * @return ESP_ERR_NOT_FOUND si aucun module n'a reconnu l'endpoint (commande
 *         alors rejetee cote appelant)
 */
typedef esp_err_t (*matter_virtual_command_cb_t)(int endpoint_id, matter_virtual_cmd_t cmd,
                                                 int32_t value, const matter_wh_boost_t *boost);
/** Ajoute un module d'endpoints virtuels repondant a des commandes : 4 au plus. */
void matter_bridge_set_virtual_command_cb(matter_virtual_command_cb_t cb);

/** Appele par les delegates (tache CHIP) pour transmettre une commande recue. */
esp_err_t matter_bridge_dispatch_virtual_command(int endpoint_id, matter_virtual_cmd_t cmd,
                                                 int32_t value, const matter_wh_boost_t *boost);

/**
 * Pousse l'etat d'un endpoint Water Heater vers Matter : HeatDemand et
 * BoostState (cluster 0x0094, via leur delegate) et CurrentMode (cluster
 * 0x009E / Mode Base, via son Instance - UpdateCurrentMode() n'est pas sur le
 * delegate mais sur l'Instance que la pile cree). ESP_ERR_NOT_FOUND si
 * l'endpoint n'est pas un Water Heater virtuel.
 */
esp_err_t matter_bridge_wh_push_state(int endpoint_id, bool heat_demand, bool boost_active,
                                      uint8_t current_mode);

/**
 * Etat d'une borne de recharge publiee en Energy EVSE (issue #165), deja
 * traduit dans les valeurs Matter (enums du cluster Energy EVSE 0x0099,
 * courants en mA, energie en mWh). Mesures : -1 si inconnues.
 */
typedef struct {
    uint8_t  state;              // StateEnum : 0 non branchee .. 3 en charge, 6 defaut
    uint8_t  supply;             // SupplyStateEnum : 0 suspendue, 1 charge permise, 3 erreur
    uint8_t  fault;              // FaultStateEnum : 0 aucun defaut, 0xFF autre
    int64_t  circuit_ma;         // CircuitCapacity
    int64_t  min_ma;             // MinimumChargeCurrent
    int64_t  max_ma;             // MaximumChargeCurrent (limite en cours)
    int64_t  user_max_ma;        // UserMaximumChargeCurrent (courant max de la page Bornes)
    bool     has_session;        // aucune session depuis la creation : attributs de session a null
    uint32_t session_id;
    uint32_t session_duration_s;
    int64_t  session_energy_mwh;
    int64_t  power_mw;           // Electrical Power Measurement
    int64_t  voltage_mv;
    int64_t  current_ma;
    int64_t  apparent_mva;       // puissance apparente estimee, -1 inconnue
    int64_t  energy_wh;          // index de la borne (Electrical Energy Measurement)
} matter_evse_state_t;

/**
 * Cree l'endpoint Energy EVSE (+ Electrical Sensor) d'une borne. Memes regles
 * que matter_bridge_add_virtual_endpoint() pour uid et preferred_ep.
 */
int matter_bridge_add_evse_endpoint(uint64_t uid, const char *label, int preferred_ep);

/** Publie l'etat d'une borne. ESP_ERR_NOT_FOUND si l'endpoint n'est pas une borne. */
esp_err_t matter_bridge_evse_push(int endpoint_id, const matter_evse_state_t *st);

/**
 * ChargingEnabledUntil (EnableCharging avec une echeance) depasse : vrai une
 * fois, l'echeance est alors effacee et l'appelant suspend la charge.
 */
bool matter_bridge_evse_take_expired(int endpoint_id);

/**
 * Cree un endpoint virtuel. uid : identifiant stable (UniqueID), product :
 * nom de produit affiche (fabricant : LiXee). Memes regles que
 * matter_bridge_add_endpoint() pour preferred_ep.
 */
int matter_bridge_add_virtual_endpoint(uint64_t uid, const matter_profile_t *profile,
                                       const char *label, const char *product, int preferred_ep);

/**
 * Ecrit une valeur numerique dans un attribut, convertie au type de
 * l'attribut (entiers, enum, bitmap, nullable). Pas d'echo vers le callback
 * d'ecriture.
 */
esp_err_t matter_bridge_set_number(int endpoint_id, uint32_t cluster_id, uint32_t attr_id,
                                   int32_t value, bool is_null);

/**
 * Version materielle affichee par les controleurs (HardwareVersionString du
 * cluster Basic Information), a la place de la valeur de compilation. A
 * appeler apres matter_bridge_start().
 */
void matter_bridge_set_hardware_version_string(const char *hw);

/** Nombre d'appareils pontes (endpoints dynamiques hors racine et agregateur). */
int matter_bridge_bridged_count(void);

/** Nombre maximal d'appareils pontes (limite d'endpoints de la pile Matter). */
int matter_bridge_bridged_max(void);

/** Endpoint present dans le noeud Matter (diagnostic NVS : attributs orphelins). */
bool matter_bridge_endpoint_exists(int endpoint_id);

/**
 * Evenements d'un bouton poussoir (cluster Switch) : presses = nombre
 * d'appuis (1 simple, 2 double...), 0 = appui long.
 */
esp_err_t matter_bridge_switch_event(int endpoint_id, uint8_t presses);

/**
 * Verifie si le bridge est commissione
 */
bool matter_bridge_is_commissioned(void);

/** Nombre de controleurs (fabrics) associes, -1 si la pile n'est pas demarree. */
int matter_bridge_fabric_count(void);

/** Controleur associe (fabric) : numero, fabricant (Vendor ID) et libelle. */
typedef struct {
    uint8_t  index;
    uint16_t vendor_id;
    char     label[33];
} matter_fabric_info_t;

/** Controleurs associes (max au plus), -1 si la pile n'est pas demarree. */
int matter_bridge_list_fabrics(matter_fabric_info_t *out, int max);

/** Nombre maximal de controleurs (CONFIG_MAX_FABRICS). */
int matter_bridge_max_fabrics(void);

/**
 * Retire un controleur (meme effet que sa commande RemoveFabric : droits
 * d'acces, groupes, sessions et annonce mDNS nettoyes par la pile). Le
 * retrait se fait dans la tache CHIP, juste apres le retour. Sans controleur
 * restant, la fenetre d'appairage se rouvre. ESP_ERR_NOT_FOUND : numero
 * inconnu ; ESP_ERR_INVALID_STATE : Matter non demarre.
 */
esp_err_t matter_bridge_remove_fabric(uint8_t index);

/** Entrees NVS libres a prevoir pour un controleur de plus (~77, mesure #149). */
#define MATTER_FABRIC_NEED_ENTRIES 77

/**
 * Place pour un controleur de plus : nombre maximal non atteint et assez
 * d'entrees NVS libres. Toujours vrai sans controleur associe : le premier
 * appairage n'est jamais bloque.
 */
bool matter_bridge_room_for_fabric(void);

/**
 * Ouvre la fenetre d'appairage (methode de base, code habituel du pont) pour
 * `seconds` secondes : ajout d'un second controleur (Apple Maison, Google...)
 * sans passer par le partage du premier. ESP_ERR_NO_MEM sans place pour un
 * controleur de plus (#149) : l'appairage echouerait a la toute fin.
 */
esp_err_t matter_bridge_open_commissioning_window(uint16_t seconds);

/** Fenetre d'appairage ouverte. */
bool matter_bridge_commissioning_window_open(void);

/**
 * Force le factory reset du bridge Matter
 */
esp_err_t matter_bridge_factory_reset(void);

/**
 * Efface les donnees Matter de la NVS (fabrics, ACL, compteurs, etat des
 * endpoints) sans la pile : pour une pile qui n'a pas pu demarrer (NVS
 * pleine). Le code d'appairage (lx_matter) est garde. Redemarrage a faire.
 */
esp_err_t matter_bridge_erase_storage(void);

/**
 * Structure pour exporter les donnees energy du ZLinky via C linkage
 * Permet a web_api.cpp de lire les valeurs sans inclure les headers Matter SDK
 */
typedef struct {
    bool valid;              // true si un delegate a ete trouve
    int32_t active_power;    // W (0 si non disponible)
    int32_t apparent_power;  // VA (0 si non disponible)
    int32_t rms_voltage;     // V (0 si non disponible)
    int32_t rms_current;     // mA (0 si non disponible)
    bool has_active_power;
    bool has_apparent_power;
    bool has_rms_voltage;
    bool has_rms_current;
} matter_energy_data_t;

/**
 * Recupere les donnees energy du premier ZLinky trouve
 * Cherche un device de type MATTER_DEV_ENERGY_METER et lit son delegate
 */
esp_err_t matter_bridge_get_energy_data(matter_energy_data_t *out);

#ifdef __cplusplus
}

// C++ only: access au delegate ElectricalPowerMeasurement
class ElecPowerDelegate;
ElecPowerDelegate* matter_bridge_get_elec_delegate(int endpoint_id);

// C++ only: acces aux delegates de l'endpoint Water Heater (0x050F)
class WaterHeaterManagementDelegate;
class WaterHeaterModeDelegate;
WaterHeaterManagementDelegate* matter_bridge_get_wh_mgmt_delegate(int endpoint_id);
WaterHeaterModeDelegate* matter_bridge_get_wh_mode_delegate(int endpoint_id);

#endif
