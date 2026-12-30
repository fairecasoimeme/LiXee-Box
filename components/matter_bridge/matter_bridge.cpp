// ============================================================================
// Matter Bridge - Stack Matter en mode Bridge (device type 0x000E)
// Utilise le SDK esp-matter d'Espressif
//
// Les sub-devices (endpoints Zigbee) sont crees comme des "bridged_node"
// (device type 0x0013) avec les clusters du type de device reel.
//
// Les endpoints des devices sont crees APRES esp_matter::start() : c'est le
// seul moment ou esp-matter connait les numeros deja attribues (compteur
// persistant relu au demarrage), ce qui permet de reprendre le meme endpoint
// (resume) d'un redemarrage a l'autre. Ils sont ensuite actives via
// endpoint::enable().
//
// Toute manipulation du modele de donnees apres start() se fait sous le verrou
// de la pile CHIP, qui tourne dans sa propre tache.
// ============================================================================

#include "matter_bridge.h"
#include "matter_device_manager.h"
#include "elec_power_delegate.h"
#include "thermostat_presets_delegate.h"
#include "linky_price_delegate.h"
#include "linky_tariff_delegate.h"
#include "tariff_ids.h"
#include "water_heater_delegate.h"
#include "evse_delegate.h"
#include "zigate_devices.h"
#include "device_data.h"
#include "energy_service.h"
#include "config_manager.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_mac.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <algorithm>

// esp-matter SDK
#include <esp_matter.h>
#include <esp_matter_core.h>
#include <esp_matter_endpoint.h>
#include <esp_matter_feature.h>
#include <esp_matter_event.h>
#include <app/clusters/electrical-energy-measurement-server/ElectricalEnergyMeasurementCluster.h>
#include <app/clusters/electrical-energy-measurement-server/electrical-energy-measurement-server.h>
#include <app/clusters/meter-identification-server/meter-identification-server.h>
#include <app/clusters/commodity-metering-server/commodity-metering-server.h>
#include <app/clusters/commodity-price-server/commodity-price-server.h>
#include <app/clusters/commodity-tariff-server/commodity-tariff-server.h>
#include <app/clusters/electrical-grid-conditions-server/electrical-grid-conditions-server.h>
#include <app/clusters/air-quality-server/air-quality-server.h>
#include <app/clusters/boolean-state-server/boolean-state-cluster.h>
#include <data_model_provider/esp_matter_data_model_provider.h>
#include <lib/support/BitMask.h>
#include <lib/support/TimeUtils.h>
#include <app/reporting/reporting.h>
#include <app/server/Server.h>
#include <app/InteractionModelEngine.h>
#include <app/server/Dnssd.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <setup_payload/OnboardingCodesUtil.h>
#include <platform/DeviceInstanceInfoProvider.h>
#include <platform/ConnectivityManager.h>
#include <platform/CommissionableDataProvider.h>
#include <crypto/CHIPCryptoPAL.h>
#include <setup_payload/SetupPayload.h>
#include <esp_matter_providers.h>
#include <lib/core/TLV.h>
#include <lib/support/Base64.h>
#include <lib/support/DefaultStorageKeyAllocator.h>
#include <platform/KeyValueStoreManager.h>
#include <platform/KvsPersistentStorageDelegate.h>
#include <protocols/secure_channel/SimpleSessionResumptionStorage.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_random.h"
#include "sdkconfig.h"

using namespace esp_matter;
using namespace chip::app::Clusters;

static const char *TAG = "MATTER_BRIDGE";

static node_t *s_matter_node = NULL;
static endpoint_t *s_aggregator_endpoint = NULL;
static uint16_t s_aggregator_ep_id = 0;
static bool s_matter_started = false;

// Codes d'appairage, calcules une fois apres start() (vides avant)
static char s_qr_code[64];       // "MT:..." (charge utile du QR code)
static char s_manual_code[32];   // 11 chiffres

// Vrai pendant qu'une valeur venue de Zigbee est ecrite dans Matter. Ecrit et
// lu sous le verrou de la pile, donc jamais vu a vrai par une ecriture venue
// d'un controleur (traitee par la tache CHIP, qui attend ce verrou).
static bool s_zigbee_update_in_progress = false;

// Delegates pour les endpoints energy meter (un par endpoint max)
static ElecPowerDelegate *s_elec_delegates[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_elec_delegate_ep_ids[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_elec_delegate_count = 0;

// Delegates pour la feature Presets des thermostats virtuels (un par endpoint max)
static ThermostatPresetsDelegate *s_thermo_preset_delegates[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_thermo_preset_delegate_ep_ids[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_thermo_preset_delegate_count = 0;
static matter_thermostat_preset_cb_t s_thermo_preset_cb = nullptr;
static matter_thermostat_preset_commit_cb_t s_thermo_preset_commit_cb = nullptr;

// Label du tag semantique Descriptor (voir set_descriptor_tag) :
// SemanticTag.label ne fait que referencer une chaine (esp-matter copie le
// tag mais pas la chaine), il lui faut donc un stockage qui vit autant que
// l'endpoint. Une place par endpoint ponte, liberee a sa suppression
// (matter_bridge_remove_endpoint) : rien ne s'epuise au fil des retraits /
// remises d'appareils.
typedef struct {
    uint16_t ep;            // 0 : place libre (0 et 1 ne sont jamais pontes)
    char label[33];
} tag_label_slot_t;
static tag_label_slot_t s_tag_labels[MATTER_BRIDGE_MAX_ENDPOINTS];

void matter_bridge_set_thermostat_preset_cb(matter_thermostat_preset_cb_t cb)
{
    s_thermo_preset_cb = cb;
}

void matter_bridge_set_thermostat_preset_commit_cb(matter_thermostat_preset_commit_cb_t cb)
{
    s_thermo_preset_commit_cb = cb;
}

static ThermostatPresetsDelegate *get_thermo_preset_delegate(int endpoint_id)
{
    for (int i = 0; i < s_thermo_preset_delegate_count; i++) {
        if (s_thermo_preset_delegate_ep_ids[i] == endpoint_id) return s_thermo_preset_delegates[i];
    }
    return nullptr;
}

void matter_bridge_set_thermostat_presets(int endpoint_id, int32_t comfort_setpoint,
                                          int32_t frost_setpoint, bool frost_active,
                                          const matter_preset_t *custom, int custom_count,
                                          uint8_t active_custom_handle)
{
    ThermostatPresetsDelegate *d = get_thermo_preset_delegate(endpoint_id);
    if (d) d->SyncFromZone(comfort_setpoint, frost_setpoint, frost_active, custom, custom_count, active_custom_handle);
}

bool matter_bridge_get_thermostat_custom_presets(int endpoint_id, matter_preset_t *out,
                                                 int max_out, int *out_count)
{
    ThermostatPresetsDelegate *d = get_thermo_preset_delegate(endpoint_id);
    if (!d) return false;
    d->GetCustomPresetsSnapshot(out, max_out, out_count);
    return true;
}

// Appelee par le serveur CHIP quand un controleur invoque SetActivePresetRequest :
// repercute le choix sur la zone via le callback enregistre par thermostat.cpp
// (definie ici, et non dans thermostat_presets_delegate.h, pour acceder a
// s_thermo_preset_cb). Le handle est deja verifie present dans Presets par
// ThermostatAttrAccess::SetActivePreset() (voir thermostat-server-presets.cpp)
// avant d'arriver ici : built-in (0x01/0x02) ou personnalise (0x03+, issue #80),
// pas besoin de le revalider.
CHIP_ERROR ThermostatPresetsDelegate::SetActivePresetHandle(
    const chip::app::DataModel::Nullable<chip::ByteSpan> &newActivePresetHandle)
{
    if (newActivePresetHandle.IsNull()) {
        return CHIP_NO_ERROR;   // aucun preset actif demande : rien a repercuter sur la zone
    }
    const chip::ByteSpan &v = newActivePresetHandle.Value();
    if (v.size() != 1) {
        return CHIP_ERROR_INVALID_ARGUMENT;
    }
    if (s_thermo_preset_cb) {
        esp_err_t err = s_thermo_preset_cb(EndpointId(), v.data()[0]);
        if (err == ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "Preset Matter sur l'endpoint %d : zone introuvable", EndpointId());
        }
    }
    return CHIP_NO_ERROR;
}

// Instances CommodityPrice pour l'EP Linky (une par endpoint max), creees par
// price_endpoint_init() et retrouvees par endpoint pour publier le prix.
static LinkyPriceDelegate *s_price_delegates[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static CommodityPrice::Instance *s_price_instances[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_price_ep_ids[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_price_count = 0;

// Instances ElectricalGridConditions (intensite carbone, issue #134), creees
// par grid_endpoint_init() comme celles du prix. Derniere valeur gardee pour
// la republier une fois l'heure connue (periodStart obligatoire).
class GridConditionsDelegate : public ElectricalGridConditions::Delegate {};

// LocalGenerationAvailable est inscriptible (RW VO) mais l'Instance du SDK ne
// gere pas l'ecriture : sans Write, la valeur ecrite partirait dans le
// stockage esp_matter et la lecture (Instance) l'ignorerait. Ecriture gardee
// en NVS, prioritaire sur la detection automatique ; null rend la main a la
// detection (issue #154).
class GridConditionsInstance : public ElectricalGridConditions::Instance {
public:
    using ElectricalGridConditions::Instance::Instance;
    CHIP_ERROR Write(const chip::app::ConcreteDataAttributePath &path,
                     chip::app::AttributeValueDecoder &decoder) override;
};

#define GRID_MAX_EPS 4
// LocalGenerationAvailable force par un controleur (NVS) : aucune, false, true
enum { GRID_LGA_AUTO = -1, GRID_LGA_FALSE = 0, GRID_LGA_TRUE = 1 };
typedef struct {
    int ep;
    GridConditionsInstance *inst;
    GridConditionsDelegate *delegate;
    int32_t gco2;          // derniere valeur publiee ou en attente, -1 aucune
    uint32_t slot;         // quart d'heure publie (epoch / 900)
    bool pending;
    uint32_t published;    // publications reussies (diagnostic)
    int32_t last_error;    // derniere erreur CHIP (diagnostic)
    int8_t lga_override;   // GRID_LGA_* ecrit par un controleur
    bool surplus;          // surplus injecte au moment de la derniere publication
    int8_t lga_auto;       // valeur detectee (GRID_LGA_AUTO : null)
} grid_ep_t;
static grid_ep_t s_grid[GRID_MAX_EPS];
static int s_grid_count = 0;

// Endpoint enfant Electrical Energy Tariff (issue #167). Core spec S9.2.1 : un
// seul device type Application (classe "simple") par endpoint, plus ses
// sous-ensembles et des types "utility". Electrical Utility Meter (0x0511) et
// Electrical Energy Tariff (0x0513) sont tous deux "simple", sans relation de
// superset : sur l'EP ZLinky, le tarif (CommodityPrice, CommodityTariff,
// ElectricalGridConditions) passe donc sur un endpoint enfant du compteur
// (PartsList du parent). Les fonctions matter_bridge_report_* recoivent
// toujours le numero du parent et le traduisent avec tariff_ep().
#define TARIFF_CHILD_MAX 4
typedef struct {
    uint16_t parent;
    uint16_t child;
} tariff_child_t;
static tariff_child_t s_tariff_children[TARIFF_CHILD_MAX];
static int s_tariff_child_count = 0;

/** Endpoint qui porte le tarif de ep : son enfant s'il en a un, sinon lui-meme. */
static int tariff_ep(int ep)
{
    for (int i = 0; i < s_tariff_child_count; i++) {
        if (s_tariff_children[i].parent == ep) return s_tariff_children[i].child;
    }
    return ep;
}

/** Inverse de tariff_ep() : le parent d'un endpoint enfant, sinon ep. */
static int tariff_owner(int ep)
{
    for (int i = 0; i < s_tariff_child_count; i++) {
        if (s_tariff_children[i].child == ep) return s_tariff_children[i].parent;
    }
    return ep;
}

// Instances AirQuality (capteurs de qualite de l'air), creees par
// aq_endpoint_init() une fois l'endpoint actif : l'attribut AirQuality est
// gere par l'Instance (interface d'acces), pas par esp_matter.
#define AQ_MAX_EPS 8
typedef struct {
    int ep;
    AirQuality::Instance *inst;
    int8_t band[MATTER_AIR_COUNT];   // sous-indice EAQI par polluant (1..6), 0 inconnu
    int8_t explicit_q;               // qualite recue telle quelle (005B), -1 aucune
} aq_ep_t;
static aq_ep_t s_aq[AQ_MAX_EPS];
static int s_aq_count = 0;

// Commit de l'edition des presets personnalises (issue #80) : le contenu valide
// a deja ete range dans m_custom (CommitPendingPresets, tache CHIP) ; notifie
// seulement thermostat.cpp (file d'attente, jamais d'appel bloquant depuis la
// tache CHIP, voir commentaire en tete de thermostat_presets_delegate.h) pour
// qu'il relise ce contenu via matter_bridge_get_thermostat_custom_presets() et
// le persiste.
CHIP_ERROR ThermostatPresetsDelegate::CommitPendingPresets()
{
    // Copie de l'ancienne liste, pour pouvoir la restaurer si la notification
    // ci-dessous echoue (voir plus bas) : seul GetCustomPresetsSnapshot() leve
    // m_commit_pending, donc sans notification recue par la tache des
    // thermostats, m_commit_pending resterait leve ad vitam et SyncFromZone()
    // ne recopierait plus jamais les presets perso de la zone (revue PR #83).
    matter_preset_t prev[MATTER_PRESET_MAX_CUSTOM];
    uint8_t prev_count = m_custom_count;
    memcpy(prev, m_custom, sizeof(matter_preset_t) * prev_count);

    matter_preset_t next[MATTER_PRESET_MAX_CUSTOM];
    uint8_t next_count = 0;
    uint8_t next_free = 0x03;
    for (uint8_t i = 0; i < m_custom_count; i++) {
        if ((uint16_t)m_custom[i].handle + 1 > next_free) next_free = (uint8_t)(m_custom[i].handle + 1);
    }
    for (uint8_t i = 0; i < m_pending_count && next_count < MATTER_PRESET_MAX_CUSTOM; i++) {
        const matter_preset_t &p = m_pending[i];
        if (p.handle == kHandleComfort || p.handle == kHandleFrost) continue;
        next[next_count] = p;
        if (next[next_count].handle == 0) next[next_count].handle = next_free++;
        next_count++;
    }
    memcpy(m_custom, next, sizeof(matter_preset_t) * next_count);
    m_custom_count = next_count;
    m_pending_count = 0;
    m_commit_pending = true;   // voir SyncFromZone()/GetCustomPresetsSnapshot()

    esp_err_t err = s_thermo_preset_commit_cb ? s_thermo_preset_commit_cb(EndpointId()) : ESP_OK;
    if (err != ESP_OK) {
        // Notification non recue par la tache des thermostats (file pleine ou
        // zone introuvable) : rien n'a ete persiste, donc on restaure l'ancienne
        // liste de presets perso plutot que de garder celle qu'on vient de
        // construire, on relache m_commit_pending nous-memes (GetCustomPresetsSnapshot()
        // ne sera jamais appele pour ca), et on signale l'echec au controleur
        // au lieu de CHIP_NO_ERROR.
        memcpy(m_custom, prev, sizeof(matter_preset_t) * prev_count);
        m_custom_count = prev_count;
        m_commit_pending = false;
        if (err == ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "Commit presets Matter sur l'endpoint %d : zone introuvable", EndpointId());
        }
        return CHIP_ERROR_INTERNAL;
    }
    return CHIP_NO_ERROR;
}

// Instances CommodityTariff pour l'EP Linky (issue #140), meme principe que
// s_price_* ci-dessus, creees par tariff_endpoint_init().
static LinkyTariffDelegate *s_tariff_delegates[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static CommodityTariff::Instance *s_tariff_instances[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_tariff_ep_ids[MATTER_BRIDGE_MAX_ENDPOINTS] = {};
static int s_tariff_count = 0;

// Delegates pour les endpoints Water Heater (un par endpoint max). Borne par
// WATERHEATER_MAX_ZONES (components/water_heater/include/water_heater.h),
// pas par MATTER_BRIDGE_MAX_ENDPOINTS (32) : il ne peut jamais y avoir plus de
// 4 chauffe-eau virtuels, inutile de reserver 32 entrees en RAM interne pour
// ces 4 tableaux (revue PR #57).
// Delegates des chauffe-eau, par numero d'endpoint. esp_matter ne libere
// jamais les objets WaterHeaterManagement / ModeBase (pas de rappel de
// destruction) : pour un numero deja vu, le premier delegate reste celui de
// l'objet enregistre dans le SDK et doit etre garde (le constructeur ModeBase
// lie le delegate a sa nouvelle instance, d'ou un delegate neuf a chaque
// creation). Une place dont l'endpoint n'existe plus est reprise.
#define MATTER_WH_DELEGATE_MAX 16
static WaterHeaterManagementDelegate *s_wh_mgmt_delegates[MATTER_WH_DELEGATE_MAX] = {};
static int s_wh_mgmt_delegate_ep_ids[MATTER_WH_DELEGATE_MAX] = {};
static int s_wh_mgmt_delegate_count = 0;
static WaterHeaterModeDelegate *s_wh_mode_delegates[MATTER_WH_DELEGATE_MAX] = {};
static int s_wh_mode_delegate_ep_ids[MATTER_WH_DELEGATE_MAX] = {};
static int s_wh_mode_delegate_count = 0;

static node_t *s_matter_node_fwd(void) { return s_matter_node; }

// Bornes de recharge (Energy EVSE, issue #165). Les Instance EVSE et EVSE
// Mode sont creees ici, par endpoint, et detruites avec lui : le rappel
// d'esp_matter garde l'Instance dans une variable statique ecrasee a chaque
// endpoint et ne la detruit jamais (un endpoint recree sur le meme numero
// echouerait a s'enregistrer). Clusters crees sans delegate, donc sans ce
// rappel.
#define MATTER_EVSE_MAX 8          // OCPP_MAX_CP (4), avec de la marge
typedef struct {
    int ep;
    EvseDelegate *delegate;
    EnergyEvse::Instance *inst;
    EvseModeDelegate *mode_delegate;
    ModeBase::Instance *mode_inst;
} evse_ep_t;
static evse_ep_t s_evse[MATTER_EVSE_MAX];
static int s_evse_count = 0;

/** Retient le delegate d'un endpoint chauffe-eau (voir MATTER_WH_DELEGATE_MAX). */
template <typename T>
static void wh_track(T **dels, int *ids, int &count, int ep_id, T *d)
{
    for (int i = 0; i < count; i++) {
        if (ids[i] == ep_id) return;            // objet SDK deja enregistre : on garde le sien
    }
    int slot = -1;
    if (count < MATTER_WH_DELEGATE_MAX) {
        slot = count++;
    } else {
        for (int i = 0; i < count; i++) {
            if (!endpoint::get(s_matter_node_fwd(), (uint16_t)ids[i])) { slot = i; break; }
        }
    }
    if (slot < 0) {
        ESP_LOGE(TAG, "Chauffe-eau : trop d'endpoints, ep %d sans etat Matter", ep_id);
        return;
    }
    dels[slot] = d;
    ids[slot] = ep_id;
}

// Energie cumulee : un acces partage pour tous les endpoints compteur, et
// l'etat des index Zigbee par endpoint.
static ElectricalEnergyMeasurement::ElectricalEnergyMeasurementAttrAccess *s_eem_access = nullptr;

#define ENERGY_TIER_COUNT 10   // Tier1..Tier10 = attributs PAIRS 0x0100..0x0112

typedef struct {
    int      endpoint_id;
    bool     has_total;                 // 0x0000 (CurrentSummationDelivered) recu
    uint64_t total_wh;
    uint64_t tier_wh[ENERGY_TIER_COUNT];
    uint16_t tier_mask;
    int64_t  published_mwh;             // derniere valeur publiee, -1 si aucune
} energy_state_t;

static energy_state_t s_energy[MATTER_BRIDGE_MAX_ENDPOINTS];

// esp-matter 1.5.1 reference ce callback (cluster door_lock) sans plus le
// fournir ; la 1.4.2 en avait une version faible vide. Meme comportement.
void emberAfDoorLockClusterInitCallback(chip::EndpointId endpoint) {}
static int s_energy_count = 0;

// ============================================================================
// Verrou de la pile CHIP
// ============================================================================

// 'held' indique s'il faut relacher le verrou (faux si la tache courante le
// tenait deja). esp-matter 1.5 ne publie plus chip_stack_lock() : meme logique
// que lock::ScopedChipStackLock, avec PlatformMgr.
static bool stack_lock(bool *held)
{
    *held = lixee_chip_lock();
    return true;
}

static void stack_unlock(bool held)
{
    lixee_chip_unlock(held);
}

// ============================================================================
// Callback Matter: commande recue d'un controleur Matter
// ============================================================================

// Modules d'endpoints virtuels : chacun repond ESP_ERR_NOT_FOUND pour un
// endpoint qui n'est pas le sien
#define VIRTUAL_CB_MAX 6          // thermostat, chauffe-eau, groupes, bornes + marge
static matter_virtual_write_cb_t s_virtual_cb[VIRTUAL_CB_MAX];

void matter_bridge_set_virtual_write_cb(matter_virtual_write_cb_t cb)
{
    for (int i = 0; i < VIRTUAL_CB_MAX; i++) {
        if (s_virtual_cb[i] == cb) return;
        if (!s_virtual_cb[i]) { s_virtual_cb[i] = cb; return; }
    }
    ESP_LOGE(TAG, "Trop de modules d'endpoints virtuels");
}

// Memes modules, pour les commandes invoquees (Boost/CancelBoost/ChangeToMode) :
// contrairement aux ecritures d'attribut, elles n'ont pas de (cluster, attr)
// cible, donc un type de commande dedie (voir matter_bridge.h).
static matter_virtual_command_cb_t s_virtual_cmd_cb[VIRTUAL_CB_MAX];

void matter_bridge_set_virtual_command_cb(matter_virtual_command_cb_t cb)
{
    for (int i = 0; i < VIRTUAL_CB_MAX; i++) {
        if (s_virtual_cmd_cb[i] == cb) return;
        if (!s_virtual_cmd_cb[i]) { s_virtual_cmd_cb[i] = cb; return; }
    }
    ESP_LOGE(TAG, "Trop de modules d'endpoints virtuels (commandes)");
}

esp_err_t matter_bridge_dispatch_virtual_command(int endpoint_id, matter_virtual_cmd_t cmd,
                                                 int32_t value, const matter_wh_boost_t *boost)
{
    for (int i = 0; i < VIRTUAL_CB_MAX && s_virtual_cmd_cb[i]; i++) {
        esp_err_t r = s_virtual_cmd_cb[i](endpoint_id, cmd, value, boost);
        if (r != ESP_ERR_NOT_FOUND) return r;
    }
    return ESP_ERR_NOT_FOUND;
}

/** Valeur numerique d'un attribut Matter (entiers, enum, bitmap, nullable). */
static int32_t attr_number(const esp_matter_attr_val_t *v, bool *is_null)
{
    *is_null = false;
    switch (v->type) {
    case ESP_MATTER_VAL_TYPE_BOOLEAN:          return v->val.b ? 1 : 0;
    case ESP_MATTER_VAL_TYPE_INT8:             return v->val.i8;
    case ESP_MATTER_VAL_TYPE_INT16:            return v->val.i16;
    case ESP_MATTER_VAL_TYPE_NULLABLE_INT16:
        *is_null = chip::app::NumericAttributeTraits<int16_t>::IsNullValue(v->val.i16);
        return v->val.i16;
    case ESP_MATTER_VAL_TYPE_UINT8:
    case ESP_MATTER_VAL_TYPE_ENUM8:
    case ESP_MATTER_VAL_TYPE_BITMAP8:
    case ESP_MATTER_VAL_TYPE_NULLABLE_UINT8:
    case ESP_MATTER_VAL_TYPE_NULLABLE_ENUM8:   return v->val.u8;
    case ESP_MATTER_VAL_TYPE_UINT16:
    case ESP_MATTER_VAL_TYPE_BITMAP16:
    case ESP_MATTER_VAL_TYPE_ENUM16:           return v->val.u16;
    case ESP_MATTER_VAL_TYPE_INT32:            return v->val.i32;
    case ESP_MATTER_VAL_TYPE_UINT32:           return (int32_t)v->val.u32;
    default:                                   return 0;
    }
}

static esp_err_t matter_attribute_update_cb(attribute::callback_type_t type,
                                              uint16_t endpoint_id,
                                              uint32_t cluster_id,
                                              uint32_t attribute_id,
                                              esp_matter_attr_val_t *val,
                                              void *priv_data)
{
    // Ignorer les endpoints systeme (0 = root node, 1 = aggregator bridge)
    // Seuls les endpoints dynamiques (>=2) correspondent a des devices Zigbee
    if (endpoint_id <= 1) {
        return ESP_OK;
    }

    // Ecriture provoquee par un rapport Zigbee (matter_bridge_update_attribute) :
    // attribute::update() passe par ce callback, et la renvoyer vers Zigbee
    // creerait un echo, voire une boucle (l'appareil re-signale son etat, qui
    // est re-ecrit, qui est re-envoye...).
    if (s_zigbee_update_in_progress) {
        return ESP_OK;
    }

    if (type == attribute::PRE_UPDATE) {
        ESP_LOGD(TAG, "Matter PRE_UPDATE: ep=%d cluster=0x%04lX attr=0x%04lX",
                 endpoint_id, cluster_id, attribute_id);

        // Endpoint virtuel (thermostat du pont) : traite par son module
        if (val) {
            bool is_null;
            int32_t num = attr_number(val, &is_null);
            for (int i = 0; i < VIRTUAL_CB_MAX && s_virtual_cb[i]; i++) {
                esp_err_t r = s_virtual_cb[i](endpoint_id, cluster_id, attribute_id, num, is_null);
                if (r != ESP_ERR_NOT_FOUND) return r;
            }
        }

        // Propager la commande vers le device Zigbee. Endpoint tarif enfant
        // (issue #167) : inconnu de matter_device_manager, qui refuserait
        // l'ecriture (LocalGenerationAvailable) ; son compteur parent l'accepte.
        return matter_device_manager_handle_matter_command(
            tariff_owner(endpoint_id), cluster_id, attribute_id, val, sizeof(*val));
    }
    return ESP_OK;
}

static esp_err_t matter_identification_cb(identification::callback_type_t type,
                                            uint16_t endpoint_id,
                                            uint8_t effect_id,
                                            uint8_t effect_variant,
                                            void *priv_data)
{
    ESP_LOGI(TAG, "Identify: ep=%d effect=%d", endpoint_id, effect_id);
    return ESP_OK;
}

// ============================================================================
// Helper: configurer le parent endpoint pour un bridged node
// ============================================================================

static esp_err_t set_parent_endpoint(endpoint_t *child_ep, endpoint_t *parent_ep)
{
    if (!child_ep || !parent_ep) return ESP_ERR_INVALID_ARG;
    return endpoint::set_parent_endpoint(child_ep, parent_ep);
}

// ============================================================================
// Helper: identite de l'appareil ponte (Bridged Device Basic Information)
//
// Sans ces attributs, Home Assistant affichait des appareils generiques sans
// nom, et le parametre label etait recu puis ignore.
// ============================================================================

static void set_bridged_identity(endpoint_t *ep, uint64_t ieee, const char *label, const char *product,
                                 uint8_t way)
{
    cluster_t *bdbi = cluster::get(ep, BridgedDeviceBasicInformation::Id);
    if (!bdbi) return;

    // UniqueID : identifiant stable de l'appareil ponte (son IEEE Zigbee).
    // esp-matter le cree vide. Ecrit sans callback (issue #71) : le callback
    // PRE_UPDATE renverrait la valeur vers matter_device_manager, qui ne
    // connait pas encore cet endpoint (mapping enregistre apres) et repond
    // ESP_ERR_NOT_FOUND ; esp-matter abandonnait alors l'ecriture et
    // l'UniqueID restait vide.
    // Voie d'un appareil multi-voies (endpoint Zigbee 'way') : IEEE-endpoint
    char uid[24];
    if (way) snprintf(uid, sizeof(uid), "%016llX-%u", (unsigned long long)ieee, (unsigned)way);
    else snprintf(uid, sizeof(uid), "%016llX", (unsigned long long)ieee);
    attribute_t *uid_attr = attribute::get(bdbi, BridgedDeviceBasicInformation::Attributes::UniqueID::Id);
    if (uid_attr) {
        esp_matter_attr_val_t v = esp_matter_char_str(uid, (uint16_t)strlen(uid));
        esp_err_t err = attribute::set_val(uid_attr, &v, false);
        if (err != ESP_OK) ESP_LOGW(TAG, "UniqueID %s : %s", uid, esp_err_to_name(err));
    }

    // NodeLabel : nom affiche par le controleur. Attribut persistant : un nom
    // donne depuis le controleur, deja en NVS, prend le pas sur celui-ci.
    char name[33];
    if (label && label[0]) {
        strlcpy(name, label, sizeof(name));
    } else {
        snprintf(name, sizeof(name), "Zigbee %016llX", (unsigned long long)ieee);
    }
    cluster::bridged_device_basic_information::attribute::create_node_label(
        bdbi, name, (uint16_t)strlen(name));

    // Fabricant et modele, connus de la decouverte Zigbee
    zigate_device_t *dev = product ? NULL : zigate_devices_find_by_ieee(ieee);
    if (product) {
        // Endpoint virtuel (appareil propre au pont)
        cluster::bridged_device_basic_information::attribute::create_vendor_name(
            bdbi, MATTER_BRIDGE_VENDOR_NAME, (uint16_t)strlen(MATTER_BRIDGE_VENDOR_NAME));
        char buf[33];
        strlcpy(buf, product, sizeof(buf));
        cluster::bridged_device_basic_information::attribute::create_product_name(
            bdbi, buf, (uint16_t)strlen(buf));
    } else if (dev) {
        char buf[33];
        // Fabricant/modele Zigbee : connus de l'interview s'ils sont arrives
        // avant la creation de cet endpoint, sinon rattrapes plus tard par
        // matter_bridge_update_bridged_identity() quand le rapport du cluster
        // Basic (0x0000, attributs 0x0004/0x0005) arrive - voir son appel dans
        // matter_device_manager.cpp. Mettre une valeur de remplacement ici
        // (ex. MATTER_BRIDGE_VENDOR_NAME) serait trompeur : l'attribut
        // afficherait un fabricant incorrect au lieu d'etre simplement absent
        // jusqu'a ce qu'il soit connu.
        if (dev->manufacturer[0]) {
            strlcpy(buf, dev->manufacturer, sizeof(buf));
            cluster::bridged_device_basic_information::attribute::create_vendor_name(
                bdbi, buf, (uint16_t)strlen(buf));
        }
        if (dev->model[0]) {
            strlcpy(buf, dev->model, sizeof(buf));
            cluster::bridged_device_basic_information::attribute::create_product_name(
                bdbi, buf, (uint16_t)strlen(buf));
        }
    }
}

// ============================================================================
// Helper: completer/mettre a jour VendorName et ProductName (BridgedDeviceBasic
// Information, 0x0039) apres coup, quand le fabricant/modele Zigbee arrive
// apres la creation de l'endpoint (set_bridged_identity() ne s'execute qu'une
// fois). Cree l'attribut s'il n'existait pas encore, sinon met a jour sa
// valeur. vendor/model peuvent etre NULL ou vides (aucune action pour ce
// champ dans ce cas).
// ============================================================================

esp_err_t matter_bridge_update_bridged_identity(int endpoint_id, const char *vendor, const char *model)
{
    if (!s_matter_node || !s_matter_started) return ESP_ERR_INVALID_STATE;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    esp_err_t ret = ESP_ERR_NOT_FOUND;
    endpoint_t *ep = endpoint::get(s_matter_node, endpoint_id);
    cluster_t *bdbi = ep ? cluster::get(ep, BridgedDeviceBasicInformation::Id) : NULL;
    if (bdbi) {
        ret = ESP_OK;
        char buf[33];
        if (vendor && vendor[0]) {
            strlcpy(buf, vendor, sizeof(buf));
            attribute_t *attr = attribute::get(bdbi, BridgedDeviceBasicInformation::Attributes::VendorName::Id);
            if (attr) {
                esp_matter_attr_val_t v = esp_matter_char_str(buf, (uint16_t)strlen(buf));
                s_zigbee_update_in_progress = true;
                attribute::update(endpoint_id, BridgedDeviceBasicInformation::Id,
                                  BridgedDeviceBasicInformation::Attributes::VendorName::Id, &v);
                s_zigbee_update_in_progress = false;
            } else {
                cluster::bridged_device_basic_information::attribute::create_vendor_name(
                    bdbi, buf, (uint16_t)strlen(buf));
            }
        }
        if (model && model[0]) {
            strlcpy(buf, model, sizeof(buf));
            attribute_t *attr = attribute::get(bdbi, BridgedDeviceBasicInformation::Attributes::ProductName::Id);
            if (attr) {
                esp_matter_attr_val_t v = esp_matter_char_str(buf, (uint16_t)strlen(buf));
                s_zigbee_update_in_progress = true;
                attribute::update(endpoint_id, BridgedDeviceBasicInformation::Id,
                                  BridgedDeviceBasicInformation::Attributes::ProductName::Id, &v);
                s_zigbee_update_in_progress = false;
            } else {
                cluster::bridged_device_basic_information::attribute::create_product_name(
                    bdbi, buf, (uint16_t)strlen(buf));
            }
        }
    }

    stack_unlock(held);
    return ret;
}

// ============================================================================
// Helper: ajouter les clusters specifiques au type de device
// sur un endpoint bridged_node deja cree
// ============================================================================

// Matter 1.5 : compteur du distributeur (device type Electrical Utility Meter)
// avec Meter Identification (n de serie, puissance souscrite) et Commodity
// Metering (index par tarif). Valeurs : linky_apply().
static void add_linky_clusters(endpoint_t *ep)
{
    endpoint::electrical_utility_meter::config_t um_cfg;
    endpoint::electrical_utility_meter::add(ep, &um_cfg);
    cluster_t *mi = cluster::get(ep, MeterIdentification::Id);
    if (mi) {
        cluster::meter_identification::feature::power_threshold::add(mi);
        // Attribut facultatif (TIC historique / standard), absent sans cela
        cluster::meter_identification::attribute::create_protocol_version(mi, NULL, 0);
    }
    cluster::commodity_metering::config_t cm_cfg;
    cluster::commodity_metering::create(ep, &cm_cfg, CLUSTER_FLAG_SERVER);
}

// Remplit le config_t Occupancy Sensing d'apres la techno reelle du capteur,
// pour les deux chemins de creation de l'endpoint (sans template et par
// profil, voir add_device_type_clusters/add_profile_clusters). Au moins une
// feature de detection est obligatoire (conformance O.a+), sinon esp_matter
// echoue sur une assertion et la box redemarre en boucle (issue #74).
//
// occupancy_sensor_type_bitmap/occupancy_sensor_type (legacy, conserves pour
// compatibilite controleur) n'ont pas de valeur "Ultrasonic+PIR"/"Radar" :
// mis au plus proche de la vraie techno plutot que de mentir en annoncant
// PIR par defaut (issue #96). Verifie sur materiel reel (chip-tool) que seule
// cette valeur initiale du config_t compte pour ces endpoints dynamiques : le
// callback d'init connectedhomeip qui la derive habituellement du HAL ne
// s'execute pas pour eux.
static void fill_occupancy_sensor_config(endpoint::occupancy_sensor::config_t &cfg,
                                          matter_occupancy_tech_t tech)
{
    switch (tech) {
    case MATTER_OCC_TECH_RADAR:
        cfg.occupancy_sensing.occupancy_sensor_type = 0;           // Pir (pas de valeur "Radar" dans cet enum legacy)
        cfg.occupancy_sensing.occupancy_sensor_type_bitmap = 0x00; // aucune feature legacy plutot que de mentir
        cfg.occupancy_sensing.feature_flags = cluster::occupancy_sensing::feature::radar::get_id();
        break;
    case MATTER_OCC_TECH_ULTRASONIC:
        cfg.occupancy_sensing.occupancy_sensor_type = 1;           // Ultrasonic
        cfg.occupancy_sensing.occupancy_sensor_type_bitmap = 0x02;
        cfg.occupancy_sensing.feature_flags = cluster::occupancy_sensing::feature::ultrasonic::get_id();
        break;
    case MATTER_OCC_TECH_PIR:
    default:
        cfg.occupancy_sensing.occupancy_sensor_type = 0;           // Pir
        cfg.occupancy_sensing.occupancy_sensor_type_bitmap = 0x01;
        cfg.occupancy_sensing.feature_flags = cluster::occupancy_sensing::feature::passive_infrared::get_id();
        break;
    }
}

static esp_err_t add_device_type_clusters(endpoint_t *ep, matter_device_type_t device_type)
{
    switch (device_type) {
    case MATTER_DEV_ON_OFF_LIGHT: {
        // Ajouter device type on_off_light + clusters
        endpoint::on_off_light::config_t cfg;
        endpoint::on_off_light::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_DIMMABLE_LIGHT: {
        endpoint::dimmable_light::config_t cfg;
        endpoint::dimmable_light::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_ON_OFF_PLUG: {
        endpoint::on_off_plug_in_unit::config_t cfg;
        endpoint::on_off_plug_in_unit::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_TEMPERATURE_SENSOR: {
        endpoint::temperature_sensor::config_t cfg;
        endpoint::temperature_sensor::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_HUMIDITY_SENSOR: {
        endpoint::humidity_sensor::config_t cfg;
        endpoint::humidity_sensor::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_CONTACT_SENSOR: {
        endpoint::contact_sensor::config_t cfg;
        endpoint::contact_sensor::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_OCCUPANCY_SENSOR: {
        // Appareil sans template (DeviceId Zigbee 0x0107 generique) : couvre
        // tout capteur de presence inconnu, PIR dans la grande majorite des
        // cas (ex: capteur de mouvement Hue) -- PIR par defaut, pas la techno
        // d'un modele particulier (issue #97). Un appareil avec template
        // (ex: SONOFF SNZB-06P24, radar) passe par add_profile_clusters
        // ci-dessous, qui lit la vraie techno du template.
        endpoint::occupancy_sensor::config_t cfg;
        fill_occupancy_sensor_config(cfg, MATTER_OCC_TECH_PIR);
        endpoint::occupancy_sensor::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_DOOR_LOCK: {
        endpoint::door_lock::config_t cfg;
        endpoint::door_lock::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_WINDOW_COVERING: {
        endpoint::window_covering::config_t cfg;
        endpoint::window_covering::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_THERMOSTAT: {
        endpoint::thermostat::config_t cfg;
        endpoint::thermostat::add(ep, &cfg);
        break;
    }
    case MATTER_DEV_ENERGY_METER: {
        // Creer un delegate pour stocker les valeurs de mesure. Pas de
        // profil ici (ZLinky LoRa sans template) : jamais de liaison
        // PowerFactor possible, donc ni l'attribut ni son entree Accuracy
        // ne doivent etre annonces (sinon Home Assistant cree une entite
        // "Facteur de puissance" permanemment inconnue).
        ElecPowerDelegate *delegate = new ElecPowerDelegate(false);
        endpoint::electrical_sensor::config_t cfg;
        cfg.electrical_power_measurement.feature_flags =
            cluster::electrical_power_measurement::feature::alternating_current::get_id();
        cfg.electrical_power_measurement.delegate = delegate;
        endpoint::electrical_sensor::add(ep, &cfg);

        // Attributs optionnels de puissance : le serveur n'expose que ceux qui
        // existent sur l'endpoint. Sans eux, seule la puissance active etait
        // visible ; tension, courant et puissance apparente recus du ZLinky
        // restaient invisibles pour les controleurs.
        cluster_t *epm = cluster::get(ep, ElectricalPowerMeasurement::Id);
        if (epm) {
            cluster::electrical_power_measurement::attribute::create_voltage(epm, nullable<int64_t>());
            cluster::electrical_power_measurement::attribute::create_active_current(epm, nullable<int64_t>());
            cluster::electrical_power_measurement::attribute::create_apparent_power(epm, nullable<int64_t>());
        }

        // Energie cumulee importee (index du compteur, en mWh). Absente du
        // device type electrical_sensor en esp-matter 1.4.2, alors que c'est la
        // donnee principale d'un Linky et celle du tableau Energie de Home
        // Assistant.
        cluster::electrical_energy_measurement::config_t eem_cfg;
        eem_cfg.feature_flags =
            cluster::electrical_energy_measurement::feature::imported_energy::get_id() |
            cluster::electrical_energy_measurement::feature::cumulative_energy::get_id();
        cluster::electrical_energy_measurement::create(ep, &eem_cfg, CLUSTER_FLAG_SERVER);

        add_linky_clusters(ep);

        // Stocker le delegate pour pouvoir le mettre a jour plus tard
        if (s_elec_delegate_count < MATTER_BRIDGE_MAX_ENDPOINTS) {
            s_elec_delegates[s_elec_delegate_count] = delegate;
            s_elec_delegate_ep_ids[s_elec_delegate_count] = endpoint::get_id(ep);
            s_elec_delegate_count++;
        }
        break;
    }
    default:
        ESP_LOGW(TAG, "Unsupported device type 0x%04X, creating as on_off_plugin_unit",
                 device_type);
        endpoint::on_off_plug_in_unit::config_t cfg;
        endpoint::on_off_plug_in_unit::add(ep, &cfg);
        break;
    }
    return ESP_OK;
}

// ============================================================================
// Helper: clusters d'un endpoint construit depuis le profil du template
//
// Plusieurs types d'appareil sur le meme endpoint ponte (capteur temperature
// + humidite, prise + compteur, thermostat + humidite...) : esp-matter ne
// recree pas un cluster deja present (Identify, Descriptor...).
// ============================================================================

static void add_electrical_clusters(endpoint_t *ep, bool with_power, bool with_energy,
                                      const matter_profile_t *p)
{
    if (with_power) {
        // PowerFactor n'est cree que si le profil a effectivement une
        // liaison vers lui (ex. ZCL 0B04/0510, Tuya EF00 power_factor) :
        // sinon Home Assistant cree une entite "Facteur de puissance"
        // permanemment inconnue pour tout compteur qui n'en fournit pas
        // (ZLinky, Shelly Pro 3EM...).
        bool has_power_factor = matter_profile_has_target(p, ML_EL_POWER_FACTOR);

        // Delegate : stocke les valeurs de mesure (attributs geres par le serveur)
        ElecPowerDelegate *delegate = new ElecPowerDelegate(has_power_factor);
        endpoint::electrical_sensor::config_t cfg;
        cfg.electrical_power_measurement.feature_flags =
            cluster::electrical_power_measurement::feature::alternating_current::get_id();
        cfg.electrical_power_measurement.delegate = delegate;
        endpoint::electrical_sensor::add(ep, &cfg);

        // Attributs optionnels : le serveur n'expose que ceux qui existent
        cluster_t *epm = cluster::get(ep, ElectricalPowerMeasurement::Id);
        if (epm) {
            cluster::electrical_power_measurement::attribute::create_voltage(epm, nullable<int64_t>());
            cluster::electrical_power_measurement::attribute::create_active_current(epm, nullable<int64_t>());
            cluster::electrical_power_measurement::attribute::create_apparent_power(epm, nullable<int64_t>());
            if (has_power_factor) {
                cluster::electrical_power_measurement::attribute::create_power_factor(epm, nullable<int64_t>());
            }
        }
        if (s_elec_delegate_count < MATTER_BRIDGE_MAX_ENDPOINTS) {
            s_elec_delegates[s_elec_delegate_count] = delegate;
            s_elec_delegate_ep_ids[s_elec_delegate_count] = endpoint::get_id(ep);
            s_elec_delegate_count++;
        }
    } else if (with_energy) {
        endpoint::add_device_type(ep, endpoint::electrical_sensor::get_device_type_id(),
                                  endpoint::electrical_sensor::get_device_type_version());
    }
    if (with_energy) {
        cluster::electrical_energy_measurement::config_t eem_cfg;
        eem_cfg.feature_flags =
            cluster::electrical_energy_measurement::feature::imported_energy::get_id() |
            cluster::electrical_energy_measurement::feature::cumulative_energy::get_id();
        cluster::electrical_energy_measurement::create(ep, &eem_cfg, CLUSTER_FLAG_SERVER);
    }
}

// Electrical Energy Tariff (0x0513) et ses clusters : sur l'endpoint ponte
// lui-meme (paquet Intensite carbone seul), ou sur l'endpoint enfant d'un
// compteur qui porte deja un autre device type Application (issue #167).
static void add_tariff_clusters(endpoint_t *ep, uint32_t caps)
{
    endpoint::electrical_energy_tariff::config_t tariff_cfg;
    endpoint::electrical_energy_tariff::add(ep, &tariff_cfg);

    // Cluster standard CommodityPrice (0x0095), toujours present : le device
    // type exige CommodityPrice ou CommodityTariff (choice "a", min 1), y
    // compris pour le paquet Intensite carbone seul, sans ZLinky (issue #171).
    // Sans ZLinky, la periode tarifaire en cours est inconnue : CurrentPrice
    // reste a null (publish_tariff_price() ne publie que si MCAP_LINKY_PRICE).
    // config.delegate laisse a nullptr : avec un delegate, esp_matter
    // cree lui-meme l'Instance (CommodityPriceDelegateInitCB) sans la
    // rendre accessible, alors qu'il faut l'appeler pour publier le prix
    // (SetCurrentPrice). L'Instance est donc creee par
    // price_endpoint_init() une fois l'endpoint actif.
    cluster::commodity_price::config_t price_cfg;
    cluster::commodity_price::create(ep, &price_cfg, CLUSTER_FLAG_SERVER);

    if (caps & MCAP_LINKY_PRICE) {
        // Cluster standard CommodityTariff (0x0700, issue #140) : calendrier
        // tarifaire complet (abonnement HC/HP uniquement pour l'instant), en
        // complement du prix ponctuel ci-dessus. Meme regle de delegate que
        // CommodityPrice : l'Instance reelle est creee par tariff_endpoint_init()
        // une fois l'endpoint actif, pour pouvoir la retrouver et la nourrir
        // depuis matter_bridge_report_tariff_calendar().
        cluster::commodity_tariff::config_t ctariff_cfg;
        ctariff_cfg.feature_flags = cluster::commodity_tariff::feature::pricing::get_id();
        cluster::commodity_tariff::create(ep, &ctariff_cfg, CLUSTER_FLAG_SERVER);
    }
    if (caps & MCAP_GRID_CONDITIONS) {
        // Electrical Grid Conditions (0x00A0), optionnel sur Electrical Energy
        // Tariff : meme regle de delegate que CommodityPrice ; l'evenement
        // CurrentConditionsChanged, emis a chaque mise a jour par l'Instance,
        // n'est pas cree par esp_matter.
        cluster::electrical_grid_conditions::config_t grid_cfg;
        cluster_t *gc = cluster::electrical_grid_conditions::create(ep, &grid_cfg, CLUSTER_FLAG_SERVER);
        if (gc) cluster::electrical_grid_conditions::event::create_current_conditions_changed(gc);
    }
}

// Vrai si ep porte deja un device type Application (classe "simple") : tout
// sauf les types "utility" poses sur un endpoint ponte (Core spec S9.2.1).
static bool has_simple_app_device_type(endpoint_t *ep)
{
    const uint32_t utility[] = {
        endpoint::bridged_node::get_device_type_id(),           // 0x0013
        endpoint::power_source::get_device_type_id(),           // 0x0011
        endpoint::electrical_sensor::get_device_type_id(),      // 0x0510
    };
    size_t n = endpoint::get_device_type_count(ep);
    for (size_t i = 0; i < n; i++) {
        uint32_t id; uint8_t ver;
        if (endpoint::get_device_type_at_index(ep, i, id, ver) != ESP_OK) continue;
        bool is_utility = false;
        for (uint32_t u : utility) if (id == u) is_utility = true;
        if (!is_utility) return true;
    }
    return false;
}

static esp_err_t add_profile_clusters(endpoint_t *ep, const matter_profile_t *p, bool *tariff_child)
{
    const uint32_t caps = p->caps;

    if (caps & MCAP_ONOFF) {
        if (p->light) {
            endpoint::on_off_light::config_t cfg;
            endpoint::on_off_light::add(ep, &cfg);
        } else {
            endpoint::on_off_plug_in_unit::config_t cfg;
            endpoint::on_off_plug_in_unit::add(ep, &cfg);
        }
    }
    if (caps & MCAP_TEMPERATURE) {
        endpoint::temperature_sensor::config_t cfg;
        endpoint::temperature_sensor::add(ep, &cfg);
    }
    if (caps & MCAP_HUMIDITY) {
        endpoint::humidity_sensor::config_t cfg;
        endpoint::humidity_sensor::add(ep, &cfg);
    }
    if (caps & MCAP_PRESSURE) {
        endpoint::pressure_sensor::config_t cfg;
        endpoint::pressure_sensor::add(ep, &cfg);
    }
    if (caps & MCAP_ILLUMINANCE) {
        endpoint::light_sensor::config_t cfg;
        endpoint::light_sensor::add(ep, &cfg);
    }
    if (caps & MCAP_OCCUPANCY) {
        // Techno reelle lue dans le template ("occupancy_tech", issue #97) ;
        // PIR par defaut si le template ne la precise pas.
        endpoint::occupancy_sensor::config_t cfg;
        fill_occupancy_sensor_config(cfg, p->occupancy_tech);
        endpoint::occupancy_sensor::add(ep, &cfg);
    }
    if (caps & MCAP_LEAK) {
        endpoint::water_leak_detector::config_t cfg;
        endpoint::water_leak_detector::add(ep, &cfg);
    } else if (caps & MCAP_CONTACT) {
        endpoint::contact_sensor::config_t cfg;
        endpoint::contact_sensor::add(ep, &cfg);
    }
    if (caps & MCAP_AIR_QUALITY) {
        // Air Quality Sensor (0x002C) : cluster Air Quality obligatoire, un
        // cluster de concentration (mesure numerique en ug/m3, dans l'air)
        // par polluant lie
        endpoint::air_quality_sensor::config_t aq_cfg;
        endpoint::air_quality_sensor::add(ep, &aq_cfg);
        static const struct { uint8_t target; cluster_t *(*create)(endpoint_t *, cluster::concentration_measurement::config_t *, uint8_t); } CM[] = {
            { ML_PM25, cluster::pm25_concentration_measurement::create },
            { ML_PM10, cluster::pm10_concentration_measurement::create },
            { ML_NO2,  cluster::nitrogen_dioxide_concentration_measurement::create },
            { ML_O3,   cluster::ozone_concentration_measurement::create },
        };
        for (size_t i = 0; i < sizeof(CM) / sizeof(CM[0]); i++) {
            if (!matter_profile_has_target(p, CM[i].target)) continue;
            cluster::concentration_measurement::config_t cm;
            cm.measurement_medium = 0;                                // Air
            cm.feature_flags = cluster::concentration_measurement::feature::numeric_measurement::get_id();
            cm.features.numeric_measurement.measurement_unit = 4;     // UGM3
            CM[i].create(ep, &cm, CLUSTER_FLAG_SERVER);
        }
    }
    if (caps & MCAP_COVER) {
        endpoint::window_covering::config_t cfg(0);
        cfg.window_covering.feature_flags =
            cluster::window_covering::feature::lift::get_id() |
            cluster::window_covering::feature::position_aware_lift::get_id();
        endpoint::window_covering::add(ep, &cfg);
    }
    if (caps & MCAP_THERMOSTAT) {
        endpoint::thermostat::config_t cfg;
        uint32_t f = 0;
        if (p->heat) f |= cluster::thermostat::feature::heating::get_id();
        if (p->cool) f |= cluster::thermostat::feature::cooling::get_id();
        if (p->presets) f |= cluster::thermostat::feature::presets::get_id();
        // LTNE (issue #109) : zone virtuelle sans capteur de temperature assigne ->
        // LocalTemperature (mandatoryConform, nullable) ne sera jamais renseigne,
        // on le signale au controleur plutot que de laisser un null permanent
        // indiscernable d'un capteur simplement pas encore lu.
        if (p->ltne) f |= cluster::thermostat::feature::local_temperature_not_exposed::get_id();
        if (p->occ)     f |= cluster::thermostat::feature::occupancy::get_id();
        cfg.thermostat.feature_flags = f;
        cfg.thermostat.features.occupancy.occupancy = 1;  // occupe par defaut, republie par la zone juste apres
        // ControlSequenceOfOperation : 2 chauffage seul, 0 froid seul, 4 les deux
        cfg.thermostat.control_sequence_of_operation = (p->heat && p->cool) ? 4 : (p->heat ? 2 : 0);
        cfg.thermostat.system_mode = p->heat ? 4 : 3;     // Heat / Cool
        // Feature Presets (Confort/Hors-gel, issue #51) : le Delegate doit etre
        // fourni via cfg.thermostat.delegate *avant* endpoint::thermostat::add().
        // esp-matter l'enregistre alors lui-meme au bon moment (une fois l'endpoint
        // reellement actif) via set_delegate_and_init_callback()/ThermostatDelegateInitCB.
        // Un chip::app::Clusters::Thermostat::SetDefaultDelegate() appele a la main
        // juste apres add() est trop tot : l'endpoint n'est pas encore "enabled"
        // (voir matter_bridge_add_endpoint_impl, etape 5), emberAfGetClusterServerEndpointIndex()
        // echoue alors silencieusement et GetDelegate() renverra nullptr pour toujours.
        ThermostatPresetsDelegate *presets_delegate = nullptr;
        if (p->presets) {
            presets_delegate = new ThermostatPresetsDelegate(endpoint::get_id(ep));
            cfg.thermostat.delegate = presets_delegate;
        }
        endpoint::thermostat::add(ep, &cfg);
        cluster_t *th = cluster::get(ep, Thermostat::Id);
        bool running = false;
        for (int i = 0; i < p->link_count; i++)
            if (p->links[i].target == ML_TH_RUNNING) running = true;
        if (th && running) cluster::thermostat::attribute::create_thermostat_running_state(th, 0);
        // RemoteSensing (0x001A, optionalConform) : non cree par defaut par esp-matter
        // (create_remote_sensing() existe mais n'a aucun appelant generique). Uniquement sur
        // les zones virtuelles (p->virtual_zone, positionne par matter_sync_zone()) : un vrai
        // thermostat Zigbee (TRVZB, tetes Tuya, AC201A...) mesure sa propre temperature et ne
        // doit pas l'annoncer comme distante. LocalTemperature d'un thermostat virtuel vient
        // toujours d'un capteur Zigbee distant (jamais d'un capteur integre a l'endpoint) ->
        // bit kLocalTemperature (0x01) systematique sur ce chemin, sauf si LTNE
        // (issue #109) : pas de capteur du tout, donc rien a annoncer comme distant.
        if (th && p->virtual_zone && !p->ltne) cluster::thermostat::attribute::create_remote_sensing(th, 0x01);
        if (presets_delegate) {
            if (s_thermo_preset_delegate_count < MATTER_BRIDGE_MAX_ENDPOINTS) {
                s_thermo_preset_delegates[s_thermo_preset_delegate_count] = presets_delegate;
                s_thermo_preset_delegate_ep_ids[s_thermo_preset_delegate_count] = endpoint::get_id(ep);
                s_thermo_preset_delegate_count++;
            } else {
                ESP_LOGE(TAG, "Trop de thermostats avec presets Matter");
            }
        }
    }
    if (caps & MCAP_WATER_HEATER) {
        // Water Heater (0x050F) : Thermostat (HEAT seul) + WaterHeaterManagement
        // + WaterHeaterMode en un seul appel (voir esp_matter_endpoint.h,
        // namespace water_heater). Les deux delegates sont obligatoires (la
        // specification ne prevoit pas d'attributs passifs pour ces clusters).
        WaterHeaterManagementDelegate *mgmt_delegate = new WaterHeaterManagementDelegate();
        WaterHeaterModeDelegate *mode_delegate = new WaterHeaterModeDelegate();

        endpoint::water_heater::config_t cfg;
        cfg.thermostat.feature_flags = cluster::thermostat::feature::heating::get_id();
        // LTNE : chauffe-eau sans sonde (voir water_heater.cpp, matter_sync_zone)
        if (p->ltne) cfg.thermostat.feature_flags |= cluster::thermostat::feature::local_temperature_not_exposed::get_id();
        cfg.thermostat.control_sequence_of_operation = 2;     // chauffage seul
        cfg.thermostat.system_mode = 4;                       // Heat
        cfg.water_heater_management.delegate = mgmt_delegate;
        cfg.water_heater_mode.delegate = mode_delegate;
        cfg.water_heater_mode.current_mode = WH_MODE_MANUAL;  // reecrase tout de suite par le module appelant

        endpoint::water_heater::add(ep, &cfg);

        // esp_matter borne OccupiedHeatingSetpoint via MinHeatSetpointLimit/
        // MaxHeatSetpointLimit (0x0015/0x0016, voir
        // esp_matter_attribute_bounds.cpp, case OccupiedHeatingSetpoint), PAS
        // via les limites absolues (0x0012/0x0013) : ces deux premiers
        // attributs n'existant pas par defaut sur le cluster, les bornes
        // retombent sur 700-3000 (7-30 degC, pensee pour une piece) et toute
        // consigne > 30 degC publiee par la box est rejetee silencieusement
        // (retour ignore). Un ballon d'eau chaude monte plus haut (jusqu'a 70
        // degC ici, voir water_heater.cpp) : il faut creer les 4 attributs
        // (Abs* bornent Min/MaxHeatSetpointLimit eux-memes si un controleur
        // les ecrit ; Min/MaxHeatSetpointLimit bornent la consigne) avant
        // endpoint::enable() (revue PR #57, point bloquant).
        cluster_t *wh_th = cluster::get(ep, Thermostat::Id);
        if (wh_th) {
            cluster::thermostat::attribute::create_abs_min_heat_setpoint_limit(wh_th, 0);
            cluster::thermostat::attribute::create_abs_max_heat_setpoint_limit(wh_th, 7000);
            cluster::thermostat::attribute::create_min_heat_setpoint_limit(wh_th, 0);
            cluster::thermostat::attribute::create_max_heat_setpoint_limit(wh_th, 7000);
            // Publie par water_heater.cpp (attribut 0x0029) mais pas cree par
            // endpoint::water_heater::add() : sans ca, la valeur part dans le
            // vide (l'attribut n'existe pas sur ce cluster).
            cluster::thermostat::attribute::create_thermostat_running_state(wh_th, 0);
        }

        wh_track(s_wh_mgmt_delegates, s_wh_mgmt_delegate_ep_ids, s_wh_mgmt_delegate_count,
                 endpoint::get_id(ep), mgmt_delegate);
        wh_track(s_wh_mode_delegates, s_wh_mode_delegate_ep_ids, s_wh_mode_delegate_count,
                 endpoint::get_id(ep), mode_delegate);
    }
    if (caps & MCAP_EVSE) {
        // Energy EVSE (0x050C) : Energy EVSE + Energy EVSE Mode, l'Electrical
        // Sensor compose vient de MCAP_ELECTRICAL | MCAP_ENERGY plus bas.
        // Pas endpoint::energy_evse::add() : il ajoute Device Energy
        // Management, que le device type n'exige pas (EVSE.xml 1.5.1). Cluster
        // cree a la main avec la seule feature Charging Preferences, obligatoire
        // depuis la revision 3 du cluster (EnergyEVSE.xml) : creneaux gardes,
        // NextCharge* a null tant que la box ne les applique pas. Instance
        // creees apres enable() (evse_endpoint_init).
        endpoint::add_device_type(ep, endpoint::energy_evse::get_device_type_id(),
                                  endpoint::energy_evse::get_device_type_version());
        cluster_t *c = cluster::create(ep, EnergyEvse::Id, CLUSTER_FLAG_SERVER);
        if (!c) return ESP_FAIL;
        namespace ev = cluster::energy_evse;
        cluster::global::attribute::create_feature_map(c, 0);
        cluster::global::attribute::create_cluster_revision(c, 4);
        ev::attribute::create_state(c, nullable<uint8_t>(0));
        ev::attribute::create_supply_state(c, 0);
        ev::attribute::create_fault_state(c, 0);
        ev::attribute::create_charging_enabled_until(c, nullable<uint32_t>());
        // Valeurs de depart en mA (defauts de la borne : 32 A, 6 A min) ; les
        // lectures passent par l'Instance, qui repond d'apres le delegate
        ev::attribute::create_circuit_capacity(c, 32000);
        ev::attribute::create_minimum_charge_current(c, 6000);
        ev::attribute::create_maximum_charge_current(c, 32000);
        ev::attribute::create_user_maximum_charge_current(c, 32000);
        ev::attribute::create_session_id(c, nullable<uint32_t>());
        ev::attribute::create_session_duration(c, nullable<uint32_t>());
        ev::attribute::create_session_energy_charged(c, nullable<int64_t>());
        ev::command::create_disable(c);
        ev::command::create_enable_charging(c);
        ev::event::create_ev_connected(c);
        ev::event::create_ev_not_detected(c);
        ev::event::create_energy_transfer_started(c);
        ev::event::create_energy_transfer_stopped(c);
        ev::event::create_fault(c);
        cluster::energy_evse::feature::charging_preferences::add(c);   // NextCharge*, Set/Get/ClearTargets

        cluster::energy_evse_mode::config_t mode_cfg;      // delegate nul : Instance a nous
        mode_cfg.current_mode = EvseModeDelegate::kManual;
        cluster::energy_evse_mode::create(ep, &mode_cfg, CLUSTER_FLAG_SERVER);
    }
    if (caps & MCAP_FAN) {
        endpoint::fan::config_t cfg;
        endpoint::fan::add(ep, &cfg);
    }
    if (caps & MCAP_SWITCH) {
        endpoint::generic_switch::config_t cfg;
        cfg.switch_cluster.feature_flags =
            cluster::switch_cluster::feature::momentary_switch::get_id() |
            cluster::switch_cluster::feature::momentary_switch_release::get_id() |
            cluster::switch_cluster::feature::momentary_switch_long_press::get_id() |
            cluster::switch_cluster::feature::momentary_switch_multi_press::get_id();
        cfg.switch_cluster.features.momentary_switch_multi_press.multi_press_max = 4;
        endpoint::generic_switch::add(ep, &cfg);
    }
    if (caps & (MCAP_ELECTRICAL | MCAP_ENERGY)) {
        add_electrical_clusters(ep, (caps & MCAP_ELECTRICAL) != 0, (caps & MCAP_ENERGY) != 0, p);
        if (p->zlinky && (caps & MCAP_ENERGY)) add_linky_clusters(ep);
    }
    if (caps & MCAP_BATTERY) {
        // Power Source sur l'endpoint ponte : etat de la batterie de l'appareil
        cluster::power_source::config_t ps;
        ps.status = 1;                                  // Active
        strlcpy(ps.description, "Batterie", sizeof(ps.description));
        ps.feature_flags = cluster::power_source::feature::battery::get_id();
        cluster_t *psc = cluster::power_source::create(ep, &ps, CLUSTER_FLAG_SERVER);
        if (psc) {
            bool pct = false, volt = false;
            for (int i = 0; i < p->link_count; i++) {
                if (p->links[i].target == ML_BAT_PERCENT) pct = true;
                if (p->links[i].target == ML_BAT_VOLTAGE) volt = true;
            }
            if (pct) cluster::power_source::attribute::create_bat_percent_remaining(
                         psc, nullable<uint8_t>(), nullable<uint8_t>(0), nullable<uint8_t>(200));
            if (volt) cluster::power_source::attribute::create_bat_voltage(
                          psc, nullable<uint32_t>(), nullable<uint32_t>(0), nullable<uint32_t>(UINT32_MAX - 1));
        }
    }
    // En dernier : il faut connaitre les autres device types de l'endpoint
    // (ZLinky : Electrical Utility Meter, voir add_linky_clusters)
    if (caps & (MCAP_LINKY_PRICE | MCAP_GRID_CONDITIONS)) {
        if (has_simple_app_device_type(ep)) *tariff_child = true;
        else add_tariff_clusters(ep, caps);
    }
    return ESP_OK;
}

// ============================================================================
// Helper: tag semantique Descriptor (TagList) sur chaque endpoint ponte
//
// Base Device Type spec, S1.1.6.1 "Duplicate Condition" + S1.1.8 "Element
// Requirements" : des que deux endpoints freres (meme parent, ici
// l'Aggregator du pont) partagent un device type applicatif, la feature
// TagList du Descriptor devient mandatory pour les distinguer (issue #111).
// Hors doublon elle est O : on la pose donc sur tous les endpoints pontes,
// avant enable(), ce qui reste conforme et evite de retaguer a chaud un
// frere deja actif quand son jumeau arrive (a chaque demarrage).
//
// Contenu du tag : namespace standard "Common Number" (0x07, valeurs 0 a 30,
// un namespace fabricant demanderait un Vendor ID CSA), numero d'ordre par
// device type (1, 2, 3... : le plus petit non pris par un frere de meme type
// applicatif), et le nom de l'appareil en Label.
// ============================================================================
static constexpr uint8_t MATTER_COMMON_NUMBER_NAMESPACE = 0x07;
static constexpr uint8_t MATTER_COMMON_NUMBER_MAX = 30;

static bool is_app_device_type(uint32_t id)
{
    return id != endpoint::bridged_node::get_device_type_id();
}

// Vrai si a et b partagent au moins un device type applicatif
static bool share_app_device_type(endpoint_t *a, endpoint_t *b)
{
    size_t na = endpoint::get_device_type_count(a);
    size_t nb = endpoint::get_device_type_count(b);
    for (size_t i = 0; i < na; i++) {
        uint32_t ida; uint8_t va;
        if (endpoint::get_device_type_at_index(a, i, ida, va) != ESP_OK || !is_app_device_type(ida)) continue;
        for (size_t j = 0; j < nb; j++) {
            uint32_t idb; uint8_t vb;
            if (endpoint::get_device_type_at_index(b, j, idb, vb) == ESP_OK && idb == ida) return true;
        }
    }
    return false;
}

// Plus petit numero (1..30, puis 0) que n'utilise aucun frere ponte partageant
// un device type applicatif avec ep. -1 si tous sont pris.
static int pick_tag_number(endpoint_t *ep)
{
    uint32_t used = 0;      // bit n : numero n pris (0..30)
    for (endpoint_t *other = endpoint::get_first(s_matter_node); other; other = endpoint::get_next(other)) {
        if (other == ep || endpoint::get_id(other) <= 1) continue;  // root (0) / aggregator (1)
        if (!share_app_device_type(ep, other)) continue;
        int n = endpoint::get_semantic_tag_count(other);
        for (int k = 0; k < n; k++) {
            chip::app::DataModel::Provider::SemanticTag t;
            if (endpoint::get_semantic_tag_at_index(other, k, t) == ESP_OK &&
                t.namespaceID == MATTER_COMMON_NUMBER_NAMESPACE && t.tag <= MATTER_COMMON_NUMBER_MAX) {
                used |= 1u << t.tag;
            }
        }
    }
    for (int n = 1; n <= MATTER_COMMON_NUMBER_MAX; n++) if (!(used & (1u << n))) return n;
    return (used & 1u) ? -1 : 0;
}

// Place du Label de l'endpoint ep_id : la sienne s'il en a deja une (endpoint
// recompose sur le meme numero), sinon une libre. NULL si plein.
static char *tag_label_slot(uint16_t ep_id)
{
    tag_label_slot_t *free_slot = NULL;
    for (auto &s : s_tag_labels) {
        if (s.ep == ep_id) return s.label;
        if (!s.ep && !free_slot) free_slot = &s;
    }
    if (!free_slot) return NULL;
    free_slot->ep = ep_id;
    return free_slot->label;
}

static void tag_label_release(uint16_t ep_id)
{
    for (auto &s : s_tag_labels) {
        if (s.ep == ep_id) { s.ep = 0; s.label[0] = '\0'; }
    }
}

// Appele a la creation de chaque endpoint ponte, avant enable()
static void set_descriptor_tag(endpoint_t *ep, const char *label)
{
    cluster_t *descriptor_cluster = cluster::get(ep, Descriptor::Id);
    if (!descriptor_cluster) return;

    int number = pick_tag_number(ep);
    if (number < 0) {
        ESP_LOGW(TAG, "Endpoint %u : plus de numero Common Number libre pour ce type, pas de TagList",
                 endpoint::get_id(ep));
        return;
    }
    cluster::descriptor::feature::tag_list::add(descriptor_cluster);

    using chip::app::DataModel::Nullable;
    chip::app::DataModel::Provider::SemanticTag tag;
    tag.namespaceID = MATTER_COMMON_NUMBER_NAMESPACE;
    tag.tag = (uint8_t)number;

    char *buf = (label && label[0]) ? tag_label_slot(endpoint::get_id(ep)) : NULL;
    if (buf) {
        strlcpy(buf, label, sizeof(s_tag_labels[0].label));
        tag.label = chip::MakeOptional(Nullable<chip::CharSpan>(chip::CharSpan::fromCharString(buf)));
    }

    endpoint::set_semantic_tags(ep, &tag, 1);
}

// ============================================================================
// Prix courant (CommodityPrice)
// ============================================================================

// Appele verrou de la pile tenu, une fois l'endpoint active : Instance::Init()
// enregistre l'Instance aupres de AttributeAccessInterfaceRegistry/
// CommandHandlerInterfaceRegistry, qui echoue silencieusement si l'endpoint
// n'est pas encore actif dans le modele de donnees (meme regle que
// energy_endpoint_init ci-dessous).
static void price_endpoint_init(uint16_t ep_id)
{
    for (int i = 0; i < s_price_count; i++) {
        if (s_price_ep_ids[i] == ep_id) return;   // deja initialise (resume)
    }
    cluster_t *price_cluster = cluster::get(ep_id, CommodityPrice::Id);
    if (!price_cluster) return;

    LinkyPriceDelegate *delegate = new LinkyPriceDelegate();
    chip::BitMask<CommodityPrice::Feature, uint32_t> no_features(0u);
    CommodityPrice::Instance *inst = new CommodityPrice::Instance(
        (chip::EndpointId)ep_id, *delegate, no_features);
    if (inst->Init() != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "CommodityPrice: echec d'initialisation (ep=%d)", ep_id);
        delete inst;
        delete delegate;
        return;
    }

    Globals::Structs::CurrencyStruct::Type eur;
    eur.currency = 978;          // EUR (ISO 4217)
    eur.decimalPoints = 4;       // price_for_attr() arrondi au 1/10000e d'euro
    inst->SetCurrency(eur);
    inst->SetTariffUnit(Globals::TariffUnitEnum::kKWh);

    if (s_price_count < MATTER_BRIDGE_MAX_ENDPOINTS) {
        s_price_delegates[s_price_count] = delegate;
        s_price_instances[s_price_count] = inst;
        s_price_ep_ids[s_price_count] = ep_id;
        s_price_count++;
    }
}

/** Libere l'Instance CommodityPrice d'un endpoint (verrou de la pile tenu,
 *  avant destroy). Le destructeur la desinscrit (AttributeAccess + commandes) ;
 *  le dernier emplacement prend la place rendue (issue #173). */
static void price_release(int ep)
{
    for (int i = 0; i < s_price_count; i++) {
        if (s_price_ep_ids[i] != ep) continue;
        delete s_price_instances[i];
        delete s_price_delegates[i];
        int last = --s_price_count;
        s_price_instances[i] = s_price_instances[last];
        s_price_delegates[i] = s_price_delegates[last];
        s_price_ep_ids[i]    = s_price_ep_ids[last];
        s_price_instances[last] = nullptr;
        s_price_delegates[last] = nullptr;
        return;
    }
}

// LocalGenerationAvailable force par un controleur, par endpoint (issue #154)
// Cle au numero du compteur parent : une valeur forcee avant l'endpoint enfant
// (issue #167) reste valable.
static void grid_lga_key(int ep, char *key, size_t n) { snprintf(key, n, "lga_%d", tariff_owner(ep)); }

static int8_t grid_lga_load(int ep)
{
    nvs_handle_t h;
    if (nvs_open("lx_matter", NVS_READONLY, &h) != ESP_OK) return GRID_LGA_AUTO;
    char key[16];
    grid_lga_key(ep, key, sizeof(key));
    int8_t v = GRID_LGA_AUTO;
    if (nvs_get_i8(h, key, &v) != ESP_OK || (v != GRID_LGA_FALSE && v != GRID_LGA_TRUE)) v = GRID_LGA_AUTO;
    nvs_close(h);
    return v;
}

static void grid_lga_save(int ep, int8_t v)
{
    nvs_handle_t h;
    if (nvs_open("lx_matter", NVS_READWRITE, &h) != ESP_OK) return;
    char key[16];
    grid_lga_key(ep, key, sizeof(key));
    esp_err_t e = v == GRID_LGA_AUTO ? nvs_erase_key(h, key) : nvs_set_i8(h, key, v);
    if (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) nvs_commit(h);
    else ESP_LOGW(TAG, "LocalGenerationAvailable ep=%d : NVS %s", ep, esp_err_to_name(e));
    nvs_close(h);
}

// Tache Matter, verrou de la pile tenu
CHIP_ERROR GridConditionsInstance::Write(const chip::app::ConcreteDataAttributePath &path,
                                         chip::app::AttributeValueDecoder &decoder)
{
    if (path.mAttributeId != ElectricalGridConditions::Attributes::LocalGenerationAvailable::Id) {
        return CHIP_NO_ERROR;
    }
    chip::app::DataModel::Nullable<bool> v;
    ReturnErrorOnFailure(decoder.Decode(v));
    const int8_t lga = v.IsNull() ? GRID_LGA_AUTO : (v.Value() ? GRID_LGA_TRUE : GRID_LGA_FALSE);
    grid_ep_t *g = nullptr;
    for (int i = 0; i < s_grid_count; i++) {
        if (s_grid[i].ep == (int)path.mEndpointId) g = &s_grid[i];
    }
    // null rend la main a la detection : publier tout de suite la valeur
    // detectee, pour que le controleur relise la valeur effective sans
    // attendre le prochain matter_bridge_grid_carbon_tick()
    chip::app::DataModel::Nullable<bool> eff = v;
    if (v.IsNull() && g && g->lga_auto != GRID_LGA_AUTO) eff.SetNonNull(g->lga_auto == GRID_LGA_TRUE);
    ReturnErrorOnFailure(SetLocalGenerationAvailable(eff));
    if (g) g->lga_override = lga;
    grid_lga_save(path.mEndpointId, lga);
    ESP_LOGI(TAG, "LocalGenerationAvailable ep=%d ecrit par un controleur : %s", path.mEndpointId,
             v.IsNull() ? "null (detection automatique)" : (v.Value() ? "true" : "false"));
    return CHIP_NO_ERROR;
}

// Meme regle que price_endpoint_init : verrou tenu, endpoint deja actif.
static void grid_endpoint_init(uint16_t ep_id)
{
    for (int i = 0; i < s_grid_count; i++) {
        if (s_grid[i].ep == ep_id) return;        // deja initialise (resume)
    }
    if (s_grid_count >= GRID_MAX_EPS) return;
    if (!cluster::get(ep_id, ElectricalGridConditions::Id)) return;

    GridConditionsDelegate *delegate = new GridConditionsDelegate();
    chip::BitMask<ElectricalGridConditions::Feature> no_features(0u);
    auto *inst = new GridConditionsInstance((chip::EndpointId)ep_id, *delegate, no_features);
    if (inst->Init() != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "ElectricalGridConditions: echec d'initialisation (ep=%d)", ep_id);
        delete inst;
        delete delegate;
        return;
    }
    // Valeur forcee par un controleur, sinon inconnue jusqu'au prochain
    // matter_bridge_grid_carbon_tick() (detection hors verrou de la pile)
    const int8_t lga = grid_lga_load(ep_id);
    chip::app::DataModel::Nullable<bool> v;
    if (lga != GRID_LGA_AUTO) v.SetNonNull(lga == GRID_LGA_TRUE);
    inst->SetLocalGenerationAvailable(v);
    s_grid[s_grid_count++] = { (int)ep_id, inst, delegate, -1, 0, false, 0, 0, lga, false, GRID_LGA_AUTO };
}

// Meme regle que grid_endpoint_init. Tous les niveaux de l'enum (Fair,
// Moderate, VeryPoor, ExtremelyPoor) : ceux de l'indice europeen.
static void aq_endpoint_init(uint16_t ep_id)
{
    for (int i = 0; i < s_aq_count; i++) {
        if (s_aq[i].ep == ep_id) return;
    }
    if (s_aq_count >= AQ_MAX_EPS) return;
    if (!cluster::get(ep_id, AirQuality::Id)) return;
    chip::BitMask<AirQuality::Feature> f(AirQuality::Feature::kFair, AirQuality::Feature::kModerate,
                                         AirQuality::Feature::kVeryPoor, AirQuality::Feature::kExtremelyPoor);
    auto *inst = new AirQuality::Instance((chip::EndpointId)ep_id, f);
    if (inst->Init() != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "AirQuality: echec d'initialisation (ep=%d)", ep_id);
        delete inst;
        return;
    }
    aq_ep_t *a = &s_aq[s_aq_count++];
    memset(a, 0, sizeof(*a));
    a->ep = ep_id;
    a->inst = inst;
    a->explicit_q = -1;
}

// ============================================================================
// Bornes de recharge (Energy EVSE, issue #165)
// ============================================================================

static int add_endpoint_impl(uint64_t zigbee_ieee, matter_device_type_t device_type,
                             const matter_profile_t *profile, const char *label, int preferred_ep,
                             const char *product);

static evse_ep_t *evse_find(int ep)
{
    for (int i = 0; i < s_evse_count; i++) if (s_evse[i].ep == ep) return &s_evse[i];
    return nullptr;
}

/** Libere les Instance d'une borne (verrou de la pile tenu, avant destroy). */
static void evse_release(int ep)
{
    for (int i = 0; i < s_evse_count; i++) {
        if (s_evse[i].ep != ep) continue;
        delete s_evse[i].inst;          // se desinscrit (AttributeAccess + commandes)
        delete s_evse[i].delegate;
        delete s_evse[i].mode_inst;
        delete s_evse[i].mode_delegate;
        s_evse[i] = s_evse[--s_evse_count];
        return;
    }
}

// Appele verrou de la pile tenu, une fois l'endpoint active.
static void evse_endpoint_init(uint16_t ep_id)
{
    evse_release(ep_id);
    if (s_evse_count >= MATTER_EVSE_MAX) {
        ESP_LOGE(TAG, "EVSE : trop de bornes, ep %u sans etat Matter", ep_id);
        return;
    }
    evse_ep_t e = {};
    e.ep = ep_id;
    e.delegate = new EvseDelegate();
    e.inst = new EnergyEvse::Instance(ep_id, *e.delegate, EnergyEvse::Feature::kChargingPreferences,
                                      EnergyEvse::OptionalAttributes::kSupportsUserMaximumChargingCurrent,
                                      static_cast<EnergyEvse::OptionalCommands>(0));
    e.mode_delegate = new EvseModeDelegate();
    e.mode_inst = new ModeBase::Instance(e.mode_delegate, ep_id, EnergyEvseMode::Id, 0);
    CHIP_ERROR err = e.inst->Init();
    if (err == CHIP_NO_ERROR) err = e.mode_inst->Init();
    if (err != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "EVSE ep %u : echec d'initialisation (%" CHIP_ERROR_FORMAT ")", ep_id, err.Format());
        delete e.inst;
        delete e.delegate;
        delete e.mode_inst;
        delete e.mode_delegate;
        return;
    }
    s_evse[s_evse_count++] = e;
}

int matter_bridge_add_evse_endpoint(uint64_t uid, const char *label, int preferred_ep)
{
    matter_profile_t *p = (matter_profile_t *)calloc(1, sizeof(matter_profile_t));
    if (!p) return -1;
    p->caps = MCAP_EVSE | MCAP_ELECTRICAL | MCAP_ENERGY;
    int ep = add_endpoint_impl(uid, (matter_device_type_t)0, p, label, preferred_ep, "Borne de recharge");
    free(p);
    return ep;
}

esp_err_t matter_bridge_evse_push(int endpoint_id, const matter_evse_state_t *st)
{
    if (!s_matter_started || !st) return ESP_ERR_INVALID_STATE;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;
    evse_ep_t *e = evse_find(endpoint_id);
    if (e) {
        e->delegate->Apply(*st);
        // Electrical Sensor compose : memes setters que les autres appareils,
        // verrou tenu (valeurs lues par la tache CHIP, rapports d'attribut)
        ElecPowerDelegate *elec = matter_bridge_get_elec_delegate(endpoint_id);
        if (elec) {
            if (st->power_mw >= 0) elec->SetActivePower(st->power_mw);
            if (st->voltage_mv >= 0) elec->SetRMSVoltage(st->voltage_mv);
            if (st->current_ma >= 0) elec->SetRMSCurrent(st->current_ma);
            if (st->apparent_mva >= 0) elec->SetApparentPower(st->apparent_mva);
        }
    }
    stack_unlock(held);
    if (!e) return ESP_ERR_NOT_FOUND;
    if (st->energy_wh > 0) matter_bridge_report_energy_index(endpoint_id, 0x0000, (uint64_t)st->energy_wh);
    return ESP_OK;
}

bool matter_bridge_evse_take_expired(int endpoint_id)
{
    if (!s_matter_started) return false;
    time_t now = time(NULL);
    if (now < 1700000000) return false;                           // heure pas encore synchronisee
    uint32_t matter_now = (uint32_t)(now - chip::kChipEpochSecondsSinceUnixEpoch);
    bool held;
    if (!stack_lock(&held)) return false;
    evse_ep_t *e = evse_find(endpoint_id);
    bool expired = e && e->delegate->TakeExpired(matter_now);
    stack_unlock(held);
    return expired;
}

// ============================================================================
// Calendrier tarifaire (CommodityTariff, issue #140)
// ============================================================================

// Meme regle que price_endpoint_init ci-dessus (verrou tenu, endpoint deja
// actif). Seule la feature Pricing est activee (prix HC/HP saisis par
// l'utilisateur, comme pour CommodityPrice) ; le FeatureMap de l'Instance
// doit correspondre a celui donne a cluster::commodity_tariff::create()
// (ctariff_cfg.feature_flags, voir add_profile_clusters).
static void tariff_endpoint_init(uint16_t ep_id)
{
    for (int i = 0; i < s_tariff_count; i++) {
        if (s_tariff_ep_ids[i] == ep_id) return;   // deja initialise (resume)
    }
    cluster_t *tariff_cluster = cluster::get(ep_id, CommodityTariff::Id);
    if (!tariff_cluster) return;

    LinkyTariffDelegate *delegate = new LinkyTariffDelegate();
    chip::BitMask<CommodityTariff::Feature, uint32_t> features(
        static_cast<uint32_t>(CommodityTariff::Feature::kPricing));
    CommodityTariff::Instance *inst = new CommodityTariff::Instance(
        (chip::EndpointId)ep_id, *delegate, features);
    if (inst->Init() != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "CommodityTariff: echec d'initialisation (ep=%d)", ep_id);
        delete inst;
        delete delegate;
        return;
    }

    if (s_tariff_count < MATTER_BRIDGE_MAX_ENDPOINTS) {
        s_tariff_delegates[s_tariff_count] = delegate;
        s_tariff_instances[s_tariff_count] = inst;
        s_tariff_ep_ids[s_tariff_count] = ep_id;
        s_tariff_count++;
    }
}

/** Meme principe que price_release(), pour CommodityTariff (issue #173).
 *  L'Instance est detruite avant le Delegate : son contexte d'attributs
 *  pointe sur les donnees du Delegate. */
static void tariff_release(int ep)
{
    for (int i = 0; i < s_tariff_count; i++) {
        if (s_tariff_ep_ids[i] != ep) continue;
        delete s_tariff_instances[i];
        delete s_tariff_delegates[i];
        int last = --s_tariff_count;
        s_tariff_instances[i] = s_tariff_instances[last];
        s_tariff_delegates[i] = s_tariff_delegates[last];
        s_tariff_ep_ids[i]    = s_tariff_ep_ids[last];
        s_tariff_instances[last] = nullptr;
        s_tariff_delegates[last] = nullptr;
        return;
    }
}

// ============================================================================
// Energie cumulee (ElectricalEnergyMeasurement)
// ============================================================================

// Appele verrou de la pile tenu, une fois l'endpoint active.
static void energy_endpoint_init(uint16_t ep_id)
{
    if (!s_eem_access) {
        chip::BitMask<ElectricalEnergyMeasurement::Feature> features;
        features.Set(ElectricalEnergyMeasurement::Feature::kImportedEnergy);
        features.Set(ElectricalEnergyMeasurement::Feature::kCumulativeEnergy);
        chip::BitMask<ElectricalEnergyMeasurement::OptionalAttributes> optional_attrs;

        s_eem_access = new ElectricalEnergyMeasurement::ElectricalEnergyMeasurementAttrAccess(
            features, optional_attrs);
        if (s_eem_access->Init() != CHIP_NO_ERROR) {
            ESP_LOGE(TAG, "ElectricalEnergyMeasurement: echec d'initialisation");
            delete s_eem_access;
            s_eem_access = nullptr;
            return;
        }
    }

    // Accuracy est obligatoire dans ce cluster, avec au moins une plage
    // (FixedMax : index au Wh pres). Le serveur garde un pointeur sur la plage.
    static ElectricalEnergyMeasurement::Structs::MeasurementAccuracyRangeStruct::Type s_energy_range;
    s_energy_range.rangeMin = 0;
    s_energy_range.rangeMax = INT64_MAX / 2;
    s_energy_range.fixedMax.SetValue(1000);

    ElectricalEnergyMeasurement::Structs::MeasurementAccuracyStruct::Type accuracy;
    accuracy.measurementType  = ElectricalEnergyMeasurement::MeasurementTypeEnum::kElectricalEnergy;
    accuracy.measured         = true;
    accuracy.minMeasuredValue = 0;
    accuracy.maxMeasuredValue = INT64_MAX / 2;
    accuracy.accuracyRanges   = chip::app::DataModel::List<
        const ElectricalEnergyMeasurement::Structs::MeasurementAccuracyRangeStruct::Type>(&s_energy_range, 1);
    ElectricalEnergyMeasurement::SetMeasurementAccuracy(ep_id, accuracy);

    if (s_energy_count < MATTER_BRIDGE_MAX_ENDPOINTS) {
        energy_state_t *st = &s_energy[s_energy_count++];
        memset(st, 0, sizeof(*st));
        st->endpoint_id   = ep_id;
        st->published_mwh = -1;
    }
}

static energy_state_t *energy_state_for(int endpoint_id)
{
    for (int i = 0; i < s_energy_count; i++) {
        if (s_energy[i].endpoint_id == endpoint_id) return &s_energy[i];
    }
    return NULL;
}

// ============================================================================
// Matter 1.5 : identification du compteur et index par tarif (ZLinky)
//
// Clusters provisoires de Matter 1.5 (Meter Identification 0x0B06, Commodity
// Metering 0x0B07) sur l'endpoint compteur d'un ZLinky. Les instances sont
// liberees avec l'endpoint (linky_release, issue #173) et recreees s'il revient.
// ============================================================================

typedef struct {
    int      endpoint_id;
    uint64_t ieee;
    MeterIdentification::Instance *mi;
    CommodityMetering::Instance   *cm;
    uint16_t cm_mask;                       // index publies (bit = tarif)
    int64_t  cm_kwh[ENERGY_TIER_COUNT];
    uint32_t tier_ids[ENERGY_TIER_COUNT];   // composante tarifaire de chaque index
} linky_state_t;

static linky_state_t s_linky[MATTER_BRIDGE_MAX_ENDPOINTS];
static int s_linky_count = 0;

// Identifiants de composante tarifaire des index EASF01..EASF10 tant qu'aucun
// calendrier Commodity Tariff ne les decrit (hors HC/HP). En HC/HP, les deux
// premiers sont remplaces par ceux du calendrier (linky_set_tariff_ids()).
static const uint32_t k_tier_component_ids[ENERGY_TIER_COUNT] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };

// Commodity Metering : Quantity est exprimee dans l'unite de TariffUnit (kWh)
#define LINKY_WH_PER_QUANTITY 1000

// Secondes entre l'epoch Unix et l'epoch Matter (01/01/2000 UTC)
#define MATTER_EPOCH_OFFSET_S 946684800

typedef struct {
    bool    histo;
    bool    has_serial;
    char    serial[24];
    bool    has_power;
    int64_t power_va;
} linky_info_t;

// Entrees ajoutees et retirees sous le verrou de la pile. Une lecture hors
// verrou (matter_bridge_report_energy_index) ne garde que l'ieee, reverifie
// une fois le verrou pris.
static linky_state_t *linky_state_for(int endpoint_id)
{
    for (int i = 0; i < s_linky_count; i++) {
        if (s_linky[i].endpoint_id == endpoint_id) return &s_linky[i];
    }
    return NULL;
}

// Appele verrou de la pile tenu, une fois l'endpoint active.
static void linky_endpoint_init(uint16_t ep_id, uint64_t ieee)
{
    linky_state_t *ls = linky_state_for(ep_id);
    if (!ls) {
        if (s_linky_count >= MATTER_BRIDGE_MAX_ENDPOINTS) return;
        ls = &s_linky[s_linky_count];
        memset(ls, 0, sizeof(*ls));
        ls->endpoint_id = ep_id;
        memcpy(ls->tier_ids, k_tier_component_ids, sizeof(ls->tier_ids));

        ls->mi = new MeterIdentification::Instance(ep_id,
            chip::BitMask<MeterIdentification::Feature>(MeterIdentification::Feature::kPowerThreshold));
        if (ls->mi->Init() != CHIP_NO_ERROR) {
            ESP_LOGE(TAG, "MeterIdentification ep=%u : echec d'initialisation", ep_id);
            delete ls->mi;
            ls->mi = nullptr;
        } else {
            ls->mi->SetMeterType(chip::app::DataModel::MakeNullable(MeterIdentification::MeterTypeEnum::kUtility));
        }

        ls->cm = new CommodityMetering::Instance(ep_id);
        if (ls->cm->Init() != CHIP_NO_ERROR) {
            ESP_LOGE(TAG, "CommodityMetering ep=%u : echec d'initialisation", ep_id);
            delete ls->cm;
            ls->cm = nullptr;
        } else {
            ls->cm->SetMaximumMeteredQuantities(chip::app::DataModel::MakeNullable<uint16_t>(ENERGY_TIER_COUNT));
            ls->cm->SetTariffUnit(chip::app::DataModel::MakeNullable(Globals::TariffUnitEnum::kKWh));
        }
        s_linky_count++;
    }
    ls->ieee    = ieee;
    ls->cm_mask = 0;   // republier les index au prochain rapport
}

/** Libere MeterIdentification et CommodityMetering d'un endpoint (verrou de
 *  la pile tenu, avant destroy). Les destructeurs les desinscrivent ; le
 *  dernier emplacement prend la place rendue (issue #173). */
static void linky_release(int ep)
{
    for (int i = 0; i < s_linky_count; i++) {
        if (s_linky[i].endpoint_id != ep) continue;
        delete s_linky[i].mi;
        delete s_linky[i].cm;
        s_linky[i] = s_linky[--s_linky_count];
        memset(&s_linky[s_linky_count], 0, sizeof(s_linky[0]));
        return;
    }
}

static bool dd_hex_num(uint64_t ieee, uint16_t cl, uint16_t at, int64_t *out)
{
    char buf[DEVDATA_VALUE_LEN];
    if (device_data_get_value(ieee, cl, at, buf, sizeof(buf)) != ESP_OK || !buf[0]) return false;
    *out = (int64_t)strtoull(buf, NULL, 16);
    return true;
}

// Lu hors du verrou de la pile : device_data a son propre verrou.
static void linky_read_info(uint64_t ieee, linky_info_t *li)
{
    memset(li, 0, sizeof(*li));

    // ADSC (0702/0x0308) : octets BCD stockes en hexa ("022076206405"),
    // texte encode en hexa, ou texte en clair (fiche 2.x)
    char buf[DEVDATA_VALUE_LEN];
    if (device_data_get_value(ieee, 0x0702, 0x0308, buf, sizeof(buf)) == ESP_OK && buf[0]) {
        char txt[sizeof(li->serial)];
        size_t n = 0;
        bool text = device_data_value_is_hex(buf);
        for (size_t i = 0; text && buf[i] && buf[i + 1]; i += 2) {
            char hx[3] = { buf[i], buf[i + 1], 0 };
            long c = strtol(hx, NULL, 16);
            if (c < 0x20 || c > 0x7E || n + 1 >= sizeof(txt)) text = false;
            else txt[n++] = (char)c;
        }
        txt[n] = '\0';
        strlcpy(li->serial, (text && n) ? txt : buf, sizeof(li->serial));
        li->has_serial = li->serial[0] != '\0';
    }

    // Puissance souscrite, comme energy_service : ISOUSC x 200 VA par phase
    // (historique), PREF en kVA (standard, a defaut 0B01/13)
    int64_t mode = -1, v = 0;
    dd_hex_num(ieee, 0xFF66, 0x0300, &mode);
    li->histo = (mode == 0 || mode == 2);
    bool tri  = (mode == 2 || mode == 3 || mode == 7);
    if (li->histo) {
        if (dd_hex_num(ieee, 0x0B01, 13, &v) && v > 0) {
            li->has_power = true;
            li->power_va  = v * 200 * (tri ? 3 : 1);
        }
    } else if ((dd_hex_num(ieee, 0x0B01, 14, &v) && v > 0) || (dd_hex_num(ieee, 0x0B01, 13, &v) && v > 0)) {
        li->has_power = true;
        li->power_va  = v * 1000;
    }
}

// MeteredQuantity : index connus, sous les identifiants de ls->tier_ids.
// Verrou de la pile tenu.
static bool linky_set_metered_quantity(linky_state_t *ls, uint16_t mask, const int64_t *kwh)
{
    CommodityMetering::Structs::MeteredQuantityStruct::Type q[ENERGY_TIER_COUNT];
    size_t n = 0;
    for (int t = 0; t < ENERGY_TIER_COUNT; t++) {
        if (!(mask & (1u << t))) continue;
        q[n].tariffComponentIDs = chip::app::DataModel::List<const uint32_t>(&ls->tier_ids[t], 1);
        q[n].quantity           = kwh[t];
        n++;
    }
    return ls->cm->SetMeteredQuantity(chip::app::DataModel::MakeNullable(
               chip::app::DataModel::List<CommodityMetering::Structs::MeteredQuantityStruct::Type>(q, n))) ==
           CHIP_NO_ERROR;
}

// Rattache les index HC (EASF01) et HP (EASF02) aux composantes du calendrier
// tarifaire (issue #180). Les index deja publies le sont a nouveau sous les
// nouveaux identifiants ; l'horodatage reste celui de leur releve.
// Verrou de la pile tenu.
static void linky_set_tariff_ids(int endpoint_id, uint32_t hc_id, uint32_t hp_id)
{
    linky_state_t *ls = linky_state_for(endpoint_id);
    if (!ls || (ls->tier_ids[0] == hc_id && ls->tier_ids[1] == hp_id)) return;
    ls->tier_ids[0] = hc_id;
    ls->tier_ids[1] = hp_id;
    if (!ls->cm || !ls->cm_mask) return;     // au prochain rapport d'index
    if (!linky_set_metered_quantity(ls, ls->cm_mask, ls->cm_kwh)) ls->cm_mask = 0;
}

// Appele verrou de la pile tenu. Les Set* du serveur ne signalent un
// changement aux abonnes que si la valeur change.
static void linky_apply(linky_state_t *ls, const linky_info_t *li, const energy_state_t *st)
{
    using chip::app::DataModel::MakeNullable;
    using chip::app::DataModel::Nullable;

    if (ls->mi) {
        ls->mi->SetProtocolVersion(MakeNullable(
            chip::CharSpan::fromCharString(li->histo ? "TIC historique" : "TIC standard")));

        Nullable<chip::CharSpan> serial;
        if (li->has_serial) serial.SetNonNull(chip::CharSpan::fromCharString(li->serial));
        ls->mi->SetMeterSerialNumber(serial);

        Nullable<Globals::Structs::PowerThresholdStruct::Type> threshold;
        if (li->has_power) {
            Globals::Structs::PowerThresholdStruct::Type t;
            t.apparentPowerThreshold.SetValue(li->power_va * 1000);   // VA -> mVA
            t.powerThresholdSource.SetNonNull(Globals::PowerThresholdSourceEnum::kContract);
            threshold.SetNonNull(t);
        }
        ls->mi->SetPowerThreshold(threshold);
    }

    if (!ls->cm || !st || !st->tier_mask) return;

    int64_t kwh[ENERGY_TIER_COUNT] = {};
    bool same = (st->tier_mask == ls->cm_mask);
    for (int t = 0; t < ENERGY_TIER_COUNT; t++) {
        if (!(st->tier_mask & (1u << t))) continue;
        kwh[t] = (int64_t)(st->tier_wh[t] / LINKY_WH_PER_QUANTITY);
        if (kwh[t] != ls->cm_kwh[t]) same = false;
    }
    if (same) return;

    if (!linky_set_metered_quantity(ls, st->tier_mask, kwh)) return;
    time_t now = time(NULL);
    if (now > 1600000000) {
        ls->cm->SetMeteredQuantityTimestamp(MakeNullable((uint32_t)(now - MATTER_EPOCH_OFFSET_S)));
    }
    ls->cm_mask = st->tier_mask;
    memcpy(ls->cm_kwh, kwh, sizeof(kwh));
}

esp_err_t matter_bridge_report_energy_index(int endpoint_id, uint16_t attr_id, uint64_t wh)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;

    // Donnees du compteur lues avant de prendre le verrou de la pile
    linky_info_t li;
    const linky_state_t *ls0 = linky_state_for(endpoint_id);
    uint64_t linky_ieee = ls0 ? ls0->ieee : 0;
    if (linky_ieee) linky_read_info(linky_ieee, &li);

    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    esp_err_t ret = ESP_OK;
    energy_state_t *st = energy_state_for(endpoint_id);
    if (!st || !s_eem_access) {
        ret = ESP_ERR_NOT_FOUND;
        goto out;
    }

    if (attr_id == 0x0000) {
        st->has_total = true;
        st->total_wh  = wh;
    } else if (attr_id >= 0x0100 && attr_id <= 0x0112 && !(attr_id & 1)) {
        int t = (attr_id - 0x0100) / 2;
        st->tier_wh[t] = wh;
        st->tier_mask |= (uint16_t)(1u << t);
    } else {
        ret = ESP_ERR_INVALID_ARG;
        goto out;
    }

    if (linky_ieee) {
        // ls0 a ete lu hors verrou : l'entree a pu etre retiree ou remplacee
        linky_state_t *ls = linky_state_for(endpoint_id);
        if (ls && ls->ieee == linky_ieee) linky_apply(ls, &li, st);
    }

    {
        // Index total en priorite ; a defaut, somme des index tarifaires recus
        // (HC/HP, Tempo...).
        uint64_t total = 0;
        bool from_total = st->has_total && st->total_wh > 0;
        if (from_total) {
            total = st->total_wh;
        } else {
            for (int t = 0; t < ENERGY_TIER_COUNT; t++) {
                if (st->tier_mask & (1u << t)) total += st->tier_wh[t];
            }
        }
        if (total == 0) goto out;

        int64_t mwh = (int64_t)total * 1000;   // Wh -> mWh
        if (mwh == st->published_mwh) goto out;

        // Une somme d'index tarifaires peut etre transitoirement incomplete
        // (index recus un par un) : ne pas publier un cumul en recul dans ce
        // cas. Un index total en recul (compteur remplace) est publie tel quel.
        if (!from_total && st->published_mwh > 0 && mwh < st->published_mwh) goto out;

        ElectricalEnergyMeasurement::Structs::EnergyMeasurementStruct::Type energy;
        energy.energy = mwh;
        ElectricalEnergyMeasurement::NotifyCumulativeEnergyMeasured(
            (chip::EndpointId)endpoint_id, chip::MakeOptional(energy), chip::NullOptional);

        // NotifyCumulativeEnergyMeasured met la valeur a jour et emet
        // l'evenement, mais ne signale pas le changement d'attribut aux abonnes.
        MatterReportingAttributeChangeCallback((chip::EndpointId)endpoint_id,
            ElectricalEnergyMeasurement::Id,
            ElectricalEnergyMeasurement::Attributes::CumulativeEnergyImported::Id);

        st->published_mwh = mwh;
        ESP_LOGD(TAG, "Energie cumulee ep=%d : %llu Wh (%s)", endpoint_id,
                 (unsigned long long)total, from_total ? "index total" : "somme des index");
    }

out:
    stack_unlock(held);
    return ret;
}

static CommodityPrice::Instance *price_instance_for(int endpoint_id)
{
    endpoint_id = tariff_ep(endpoint_id);
    for (int i = 0; i < s_price_count; i++) {
        if (s_price_ep_ids[i] == endpoint_id) return s_price_instances[i];
    }
    return nullptr;
}

esp_err_t matter_bridge_report_tariff_price(int endpoint_id, double price_eur_per_kwh,
                                            const char *tariff_name)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;

    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    esp_err_t ret = ESP_OK;
    CommodityPrice::Instance *inst = price_instance_for(endpoint_id);
    if (!inst) {
        ret = ESP_ERR_NOT_FOUND;
        goto out;
    }

    {
        chip::app::DataModel::Nullable<CommodityPrice::Structs::CommodityPriceStruct::Type> value;
        if (price_eur_per_kwh > 0) {
            // periodStart obligatoire : rien n'est publie tant que l'heure
            // n'est pas synchronisee (juste apres le demarrage), l'appelant
            // republie plus tard (voir matter_device_manager_tariff_price_tick)
            uint32_t chip_epoch = 0;
            time_t now = time(NULL);
            if (now < 1577836800 /* 2020-01-01 */ ||
                !chip::UnixEpochToChipEpochTime((uint32_t)now, chip_epoch)) {
                ret = ESP_ERR_INVALID_STATE;
                goto out;
            }
            CommodityPrice::Structs::CommodityPriceStruct::Type price;
            price.periodStart = chip_epoch;
            // periodEnd inconnu (pas de calendrier tarifaire complet cote
            // TIC) : la prochaine periode re-ecrit la valeur a son propre
            // changement.
            price.price.SetValue((int64_t)llround(price_eur_per_kwh * 10000.0));  // decimalPoints = 4
            static char s_desc[32];
            if (tariff_name && tariff_name[0]) {
                strlcpy(s_desc, tariff_name, sizeof(s_desc));
                price.description.SetValue(chip::CharSpan::fromCharString(s_desc));
            }
            value.SetNonNull(price);
        }
        CHIP_ERROR err = inst->SetCurrentPrice(value);
        if (err != CHIP_NO_ERROR) {
            ESP_LOGW(TAG, "CommodityPrice ep=%d : %" CHIP_ERROR_FORMAT, endpoint_id, err.Format());
            ret = ESP_FAIL;
        }
    }

out:
    stack_unlock(held);
    return ret;
}

// ----------------------------------------------------------------------------
// Intensite carbone (ElectricalGridConditions, issue #134)
// ----------------------------------------------------------------------------

// Seuils bas / moyen / haut en gCO2/kWh pour le reseau francais : sur
// sept.-dec. 2026 (eCO2mix), mediane 29, 90 % des quarts d'heure sous 55.
#define GRID_LEVEL_LOW_BELOW   25
#define GRID_LEVEL_HIGH_FROM   50

static ElectricalGridConditions::ThreeLevelEnum grid_level(int32_t g)
{
    if (g < GRID_LEVEL_LOW_BELOW) return ElectricalGridConditions::ThreeLevelEnum::kLow;
    if (g < GRID_LEVEL_HIGH_FROM) return ElectricalGridConditions::ThreeLevelEnum::kMedium;
    return ElectricalGridConditions::ThreeLevelEnum::kHigh;
}

// Surplus injecte sur le reseau, mesure (SINSTI, standard producteur) : le
// logement consomme alors sa propre production. Mis a jour chaque minute par
// matter_bridge_grid_carbon_tick(). L'injection estimee (U x I) n'est pas
// prise en compte, trop fragile en triphase (#138).
static volatile bool s_grid_surplus = false;

// Verrou de la pile tenu. Periode : le quart d'heure en cours (pas de
// publication RTE plus fine). Intensite "locale" (issue #154) : 0 et niveau
// bas sur surplus injecte mesure, sinon celle du reseau (pas de mesure de la
// production autoconsommee).
static esp_err_t grid_publish_locked(grid_ep_t *g)
{
    time_t now = time(NULL);
    uint32_t start = 0, end = 0;
    if (now < 1577836800 /* 2020-01-01 */) { g->pending = true; return ESP_ERR_INVALID_STATE; }
    const uint32_t slot = (uint32_t)now / 900;
    if (!chip::UnixEpochToChipEpochTime(slot * 900, start) ||
        !chip::UnixEpochToChipEpochTime(slot * 900 + 900, end)) {
        g->pending = true;
        return ESP_ERR_INVALID_STATE;
    }
    const int16_t v = (int16_t)(g->gco2 > 32767 ? 32767 : g->gco2);
    ElectricalGridConditions::Structs::ElectricalGridConditionsStruct::Type c;
    c.periodStart = start;
    c.periodEnd.SetNonNull(end);
    c.gridCarbonIntensity = v;
    c.gridCarbonLevel = grid_level(v);
    const bool surplus = s_grid_surplus;
    c.localCarbonIntensity = surplus ? 0 : v;
    c.localCarbonLevel = surplus ? ElectricalGridConditions::ThreeLevelEnum::kLow : c.gridCarbonLevel;
    chip::app::DataModel::Nullable<ElectricalGridConditions::Structs::ElectricalGridConditionsStruct::Type> val;
    val.SetNonNull(c);
    CHIP_ERROR err = g->inst->SetCurrentConditions(val);
    g->pending = false;
    g->slot = slot;
    g->surplus = surplus;
    if (err != CHIP_NO_ERROR) {
        g->last_error = (int32_t)err.AsInteger();
        ESP_LOGW(TAG, "ElectricalGridConditions ep=%d : %" CHIP_ERROR_FORMAT, g->ep, err.Format());
        return ESP_FAIL;
    }
    g->last_error = 0;
    g->published++;
    return ESP_OK;
}

bool matter_bridge_grid_info(int index, matter_grid_info_t *out)
{
    if (index < 0 || index >= s_grid_count || !out) return false;
    const grid_ep_t *g = &s_grid[index];
    out->endpoint = g->ep;
    out->gco2 = g->gco2;
    out->pending = g->pending;
    out->published = g->published;
    out->last_error = g->last_error;
    out->surplus = g->surplus;
    out->local_generation_forced = g->lga_override != GRID_LGA_AUTO;
    out->local_generation = g->lga_override != GRID_LGA_AUTO ? g->lga_override : g->lga_auto;
    return true;
}

esp_err_t matter_bridge_report_grid_carbon(int endpoint_id, int32_t gco2_per_kwh)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    if (gco2_per_kwh < 0) return ESP_ERR_INVALID_ARG;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    endpoint_id = tariff_ep(endpoint_id);
    for (int i = 0; i < s_grid_count; i++) {
        grid_ep_t *g = &s_grid[i];
        if (g->ep != endpoint_id) continue;
        // Valeur inchangee dans le meme quart d'heure : pas de nouvel evenement
        if (!g->pending && g->gco2 == gco2_per_kwh && g->slot == (uint32_t)time(NULL) / 900) {
            ret = ESP_OK;
            break;
        }
        g->gco2 = gco2_per_kwh;
        ret = grid_publish_locked(g);
        break;
    }
    stack_unlock(held);
    return ret;
}

// ----------------------------------------------------------------------------
// Calendrier tarifaire (CommodityTariff, issue #140)
// ----------------------------------------------------------------------------

static LinkyTariffDelegate *tariff_delegate_for(int endpoint_id)
{
    endpoint_id = tariff_ep(endpoint_id);
    for (int i = 0; i < s_tariff_count; i++) {
        if (s_tariff_ep_ids[i] == endpoint_id) return s_tariff_delegates[i];
    }
    return nullptr;
}

// Ecrit une nouvelle valeur dans une classe de donnees du Delegate
// (GetMgmtObj) : SetNewValueFromVoid() + UpdateBegin(nullptr) (validation
// structurelle du SDK sautee, voir plan #140) + UpdateFinish(), meme sequence
// que l'usage interne du cluster (commodity-tariff-server.cpp).
// Retourne la premiere erreur rencontree (SetNewValue ou UpdateBegin), pour
// que l'appelant puisse refuser de memoriser la signature quand le SDK a
// rejete le calendrier (revue PR #142) : auparavant seule une trace de log
// signalait l'echec, et matter_bridge_report_tariff_calendar() renvoyait
// ESP_OK malgre tout.
template <typename ValueType>
static CHIP_ERROR commit_tariff_attr(CommodityTariff::Delegate &delegate,
                               CommodityTariff::Delegate::CommodityTariffAttrTypeEnum type,
                               const ValueType &value)
{
    auto &mgmt = delegate.GetMgmtObj(type);
    CHIP_ERROR err = mgmt.SetNewValueFromVoid(&value);
    if (err != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "CommodityTariff: SetNewValue attr=%d : %" CHIP_ERROR_FORMAT, (int)type, err.Format());
    }
    CHIP_ERROR first_err = err;
    CHIP_ERROR begin_err = mgmt.UpdateBegin(nullptr);
    if (begin_err != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "CommodityTariff: UpdateBegin attr=%d : %" CHIP_ERROR_FORMAT, (int)type, begin_err.Format());
        if (first_err == CHIP_NO_ERROR) first_err = begin_err;
    }
    mgmt.UpdateFinish(begin_err == CHIP_NO_ERROR);
    return first_err;
}

// TariffComponentID calcule sur le contenu de la composante et les DayEntryIDs
// de sa periode (issue #180). Tout champ optionnel ajoute a la composante
// (FriendlyCredit, PeakPeriod) devra entrer dans le hachage.
static uint32_t tariff_component_content_id(const CommodityTariff::Structs::TariffComponentStruct::Type &c,
                                            const uint32_t *entry_ids, size_t count, bool is_hp)
{
    auto add64 = [](uint32_t h, int64_t v) {
        h = tariff_hash_u32(h, (uint32_t)((uint64_t)v & 0xFFFFFFFFu));
        return tariff_hash_u32(h, (uint32_t)((uint64_t)v >> 32));
    };
    uint32_t h = TARIFF_HASH_INIT;
    if (c.price.HasValue() && !c.price.Value().IsNull()) {
        const auto &p = c.price.Value().Value();
        h = tariff_hash_u32(h, 1);
        h = tariff_hash_u32(h, (uint32_t)p.priceType);
        h = add64(h, p.price.ValueOr(0));
    } else {
        h = tariff_hash_u32(h, 0);           // prix non saisi
    }
    if (!c.threshold.IsNull()) {
        h = tariff_hash_u32(h, 2);
        h = add64(h, c.threshold.Value());
    }
    if (c.auxiliaryLoad.HasValue()) {
        h = tariff_hash_u32(h, 3);
        h = tariff_hash_u32(h, c.auxiliaryLoad.Value().number);
        h = tariff_hash_u32(h, (uint32_t)c.auxiliaryLoad.Value().requiredState);
    }
    return tariff_component_id(tariff_hash_ids(h, entry_ids, count), is_hp);
}

esp_err_t matter_bridge_report_tariff_calendar(int endpoint_id, const int16_t *transitions,
                                               int count, double hc_price, double hp_price,
                                               bool hc_now)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    if (count < 2 || (count & 1) || count > 8) {       // tableaux locaux fixes a 9 (= PS_MAX_TRANSITIONS + 1)
        return ESP_ERR_INVALID_ARG;
    }

    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    esp_err_t ret = ESP_OK;
    LinkyTariffDelegate *delegate = tariff_delegate_for(endpoint_id);
    if (!delegate) {
        ret = ESP_ERR_NOT_FOUND;
        goto out;
    }

    {
        using namespace CommodityTariff::Structs;
        // Les bascules apprises par power_stats (transitions[]) sont en heure
        // locale, mais le SDK calcule CurrentDayEntry en UTC (GetClock_MatterEpochS()
        // % kSecondsPerDay, cf. commodity-tariff-server.cpp) : il faut donc
        // reexprimer les morceaux de journee en minutes UTC avant de les
        // publier, sinon ecart d'1h/2h en France selon heure ete/hiver (revue
        // PR #140). Convertir peut faire "tourner" l'ordre des bascules
        // autour de minuit UTC (ex. 00:30 local -> 23:30 UTC la veille) : on
        // retrie apres conversion, ce qui revient juste a decaler le point de
        // coupure de 0h locale a 0h UTC sans changer l'alternance HC/HP.
        time_t now = time(NULL);
        struct tm lt, utc_tm;
        localtime_r(&now, &lt);
        gmtime_r(&now, &utc_tm);
        int minute_now = utc_tm.tm_hour * 60 + utc_tm.tm_min;

        // Decalage local - UTC (minutes) : pas de timegm() sur ce libc, donc
        // deduit des deux heures de la journee, corrige du jour si l'une des
        // deux est deja passee a J+1/J-1 par rapport a l'autre (aucun fuseau
        // reel ne s'ecarte de plus de 24h de l'UTC).
        long utc_offset_min = (lt.tm_hour * 60 + lt.tm_min) - minute_now;
        if (lt.tm_year != utc_tm.tm_year || lt.tm_yday != utc_tm.tm_yday) {
            bool local_ahead_by_day = (lt.tm_year > utc_tm.tm_year) ||
                                      (lt.tm_year == utc_tm.tm_year && lt.tm_yday > utc_tm.tm_yday);
            utc_offset_min += local_ahead_by_day ? 1440 : -1440;
        }

        int16_t utc_transitions[8];
        for (int i = 0; i < count; i++) {
            long t = ((long)transitions[i] - utc_offset_min) % 1440;
            if (t < 0) t += 1440;
            utc_transitions[i] = (int16_t)t;
        }
        std::sort(utc_transitions, utc_transitions + count);

        // Horaire courant (minutes UTC depuis minuit) : trouve dans quel
        // morceau de la journee ([0,t0), [t0,t1) ... [t_{n-1},1440)) il
        // tombe, pour en deduire l'etat HC/HP du morceau 0 par alternance.
        int k = 0;
        for (int i = count; i >= 0; i--) {
            int threshold = (i == 0) ? 0 : utc_transitions[i - 1];
            if (minute_now >= threshold) { k = i; break; }
        }
        bool piece0_is_hc = hc_now ^ ((k % 2) == 1);

        // n+1 DayEntries (n = count bascules), alternant HC/HP a partir du
        // morceau 0. IDs tires du contenu (tariff_ids.h), croissants avec
        // l'heure ; ceux des morceaux HC et HP collectes a part pour les 2
        // TariffPeriods.
        const int n = count + 1;
        DayEntryStruct::Type entries[9];
        uint32_t allEntryIDs[9];
        uint32_t hcEntryIDs[9], hpEntryIDs[9];
        int hcCount = 0, hpCount = 0;
        int outCount = 0;
        for (int i = 0; i < n; i++) {
            uint16_t start = (i == 0) ? 0 : (uint16_t)utc_transitions[i - 1];
            uint16_t end = (i < count) ? (uint16_t)utc_transitions[i] : 1440;
            // Morceau de duree nulle (bascule tombant exactement sur minuit
            // UTC, ex. HC a 1h locale l'hiver) : le SDK l'ignore deja pour
            // CurrentDayEntry, mais le publier donnerait une plage [t, t)
            // vide a un controleur qui affiche le calendrier (revue PR #142).
            // On le saute sans toucher a la parite i/2, qui reste basee sur
            // la position dans la journee et garde donc l'alternance HC/HP
            // correcte pour les morceaux suivants.
            if (end == start) continue;
            entries[outCount].dayEntryID = tariff_day_entry_id(start, end - start,
                                                               CommodityTariffConsts::kFullWeekMask);
            entries[outCount].startTime = start;
            entries[outCount].duration = chip::MakeOptional<uint16_t>(end - start);
            allEntryIDs[outCount] = entries[outCount].dayEntryID;
            bool is_hc = piece0_is_hc ^ ((i % 2) == 1);
            if (is_hc) hcEntryIDs[hcCount++] = entries[outCount].dayEntryID;
            else hpEntryIDs[hpCount++] = entries[outCount].dayEntryID;
            outCount++;
        }

        // 2 TariffComponents (prix HC/HP, feature Pricing uniquement).
        Globals::Structs::CurrencyStruct::Type eur;
        eur.currency = 978;      // EUR (ISO 4217), meme regle que CommodityPrice
        eur.decimalPoints = 4;
        TariffPriceStruct::Type hcPriceStruct, hpPriceStruct;
        hcPriceStruct.priceType = Globals::TariffPriceTypeEnum::kStandard;
        hcPriceStruct.price = chip::MakeOptional<int64_t>((int64_t)llround(hc_price * 10000.0));
        hpPriceStruct.priceType = Globals::TariffPriceTypeEnum::kStandard;
        hpPriceStruct.price = chip::MakeOptional<int64_t>((int64_t)llround(hp_price * 10000.0));

        // Prix non saisi (<= 0) : composant publie avec un prix null plutot
        // qu'avec un prix explicite de 0 EUR, qu'un controleur lirait comme
        // de l'electricite gratuite. Null est bien le cas documente par la
        // spec pour TariffComponentStruct.Price quand le serveur ne peut pas
        // fournir de prix (Predicted = false ici, cf. revue PR #140).
        chip::app::DataModel::Nullable<TariffPriceStruct::Type> hcPriceVal, hpPriceVal;
        if (hc_price > 0) hcPriceVal.SetNonNull(hcPriceStruct); else hcPriceVal.SetNull();
        if (hp_price > 0) hpPriceVal.SetNonNull(hpPriceStruct); else hpPriceVal.SetNull();

        TariffComponentStruct::Type components[2];
        components[0].price = chip::MakeOptional(hcPriceVal);
        components[0].threshold.SetNull();
        components[0].label = chip::MakeOptional(chip::app::DataModel::MakeNullable(
            chip::CharSpan::fromCharString("Heures Creuses")));
        components[1].price = chip::MakeOptional(hpPriceVal);
        components[1].threshold.SetNull();
        components[1].label = chip::MakeOptional(chip::app::DataModel::MakeNullable(
            chip::CharSpan::fromCharString("Heures Pleines")));

        // 2 TariffPeriods (lien DayEntries <-> TariffComponent).
        // Identifiants calcules une fois les composantes remplies.
        uint32_t hcComponentId = tariff_component_content_id(components[0], hcEntryIDs, (size_t)hcCount, false);
        uint32_t hpComponentId = tariff_component_content_id(components[1], hpEntryIDs, (size_t)hpCount, true);
        components[0].tariffComponentID = hcComponentId;
        components[1].tariffComponentID = hpComponentId;
        TariffPeriodStruct::Type periods[2];
        periods[0].label.SetNonNull(chip::CharSpan::fromCharString("Heures Creuses"));
        periods[0].dayEntryIDs = chip::app::DataModel::List<const uint32_t>(hcEntryIDs, (size_t)hcCount);
        periods[0].tariffComponentIDs = chip::app::DataModel::List<const uint32_t>(&hcComponentId, 1);
        periods[1].label.SetNonNull(chip::CharSpan::fromCharString("Heures Pleines"));
        periods[1].dayEntryIDs = chip::app::DataModel::List<const uint32_t>(hpEntryIDs, (size_t)hpCount);
        periods[1].tariffComponentIDs = chip::app::DataModel::List<const uint32_t>(&hpComponentId, 1);

        // 1 DayPattern (tous les jours), 1 CalendarPeriod (sans date de debut).
        uint32_t patternId = tariff_day_pattern_id(CommodityTariffConsts::kFullWeekMask,
                                                   allEntryIDs, (size_t)outCount);
        DayPatternStruct::Type pattern;
        pattern.dayPatternID = patternId;
        pattern.daysOfWeek = chip::BitMask<CommodityTariff::DayPatternDayOfWeekBitmap>(CommodityTariffConsts::kFullWeekMask);
        pattern.dayEntryIDs = chip::app::DataModel::List<const uint32_t>(allEntryIDs, (size_t)outCount);

        if (now < 1577836800 /* 2020-01-01 */) {     // heure pas encore synchronisee
            ret = ESP_ERR_INVALID_STATE;
            goto out;
        }
        CalendarPeriodStruct::Type period;
        // StartDate = 0 et startDate null : le calendrier vaut tous les jours.
        // Avec une date, FindDay() du SDK ne retient la periode que le jour
        // UTC de cette date : CurrentDay et CurrentDayEntry restaient figes
        // des le lendemain et NextDay toujours null (issue #176,
        // connectedhomeip#75753).
        period.startDate.SetNull();
        period.dayPatternIDs = chip::app::DataModel::List<const uint32_t>(&patternId, 1);

        TariffInformationStruct::Type info;
        info.tariffLabel.SetNonNull(chip::CharSpan::fromCharString("Heures Creuses / Heures Pleines"));
        info.providerName.SetNull();
        info.currency = chip::MakeOptional(chip::app::DataModel::MakeNullable(eur));
        info.blockMode.SetNonNull(CommodityTariff::BlockModeEnum::kNoBlock);

        using Delegate = CommodityTariff::Delegate;

        // Premiere erreur SDK rencontree sur les 8 attributs, pour la
        // remonter dans ret : sinon le calendrier peut etre partiellement
        // refuse (ex. UpdateBegin()) alors que la fonction renvoie ESP_OK et
        // que l'appelant memorise la signature comme publiee avec succes
        // (revue PR #142).
        CHIP_ERROR tariff_err = CHIP_NO_ERROR;
        auto note_err = [&tariff_err](CHIP_ERROR err) {
            if (tariff_err == CHIP_NO_ERROR) tariff_err = err;
        };

        chip::app::DataModel::Nullable<TariffInformationStruct::Type> infoVal;
        infoVal.SetNonNull(info);
        note_err(commit_tariff_attr(*delegate, Delegate::kTariffInfo, infoVal));

        chip::app::DataModel::Nullable<Globals::TariffUnitEnum> unitVal;
        unitVal.SetNonNull(Globals::TariffUnitEnum::kKWh);
        note_err(commit_tariff_attr(*delegate, Delegate::kTariffUnit, unitVal));

        chip::app::DataModel::Nullable<uint32_t> startDateVal;
        startDateVal.SetNonNull(0);
        note_err(commit_tariff_attr(*delegate, Delegate::kStartDate, startDateVal));

        chip::app::DataModel::Nullable<chip::app::DataModel::List<DayEntryStruct::Type>> entriesVal;
        entriesVal.SetNonNull(chip::app::DataModel::List<DayEntryStruct::Type>(entries, (size_t)outCount));
        note_err(commit_tariff_attr(*delegate, Delegate::kDayEntries, entriesVal));

        chip::app::DataModel::Nullable<chip::app::DataModel::List<DayPatternStruct::Type>> patternsVal;
        patternsVal.SetNonNull(chip::app::DataModel::List<DayPatternStruct::Type>(&pattern, 1));
        note_err(commit_tariff_attr(*delegate, Delegate::kDayPatterns, patternsVal));

        chip::app::DataModel::Nullable<chip::app::DataModel::List<CalendarPeriodStruct::Type>> periodsCalVal;
        periodsCalVal.SetNonNull(chip::app::DataModel::List<CalendarPeriodStruct::Type>(&period, 1));
        note_err(commit_tariff_attr(*delegate, Delegate::kCalendarPeriods, periodsCalVal));

        chip::app::DataModel::Nullable<chip::app::DataModel::List<TariffComponentStruct::Type>> componentsVal;
        componentsVal.SetNonNull(chip::app::DataModel::List<TariffComponentStruct::Type>(components, 2));
        note_err(commit_tariff_attr(*delegate, Delegate::kTariffComponents, componentsVal));

        chip::app::DataModel::Nullable<chip::app::DataModel::List<TariffPeriodStruct::Type>> tariffPeriodsVal;
        tariffPeriodsVal.SetNonNull(chip::app::DataModel::List<TariffPeriodStruct::Type>(periods, 2));
        note_err(commit_tariff_attr(*delegate, Delegate::kTariffPeriods, tariffPeriodsVal));

        if (tariff_err != CHIP_NO_ERROR) ret = ESP_FAIL;

        chip::AttributeId ids[] = {
            CommodityTariff::Attributes::TariffInfo::Id,
            CommodityTariff::Attributes::TariffUnit::Id,
            CommodityTariff::Attributes::StartDate::Id,
            CommodityTariff::Attributes::DayEntries::Id,
            CommodityTariff::Attributes::DayPatterns::Id,
            CommodityTariff::Attributes::CalendarPeriods::Id,
            CommodityTariff::Attributes::TariffComponents::Id,
            CommodityTariff::Attributes::TariffPeriods::Id,
        };
        delegate->CommitUpdate(ids, sizeof(ids) / sizeof(ids[0]));
        // Commodity Metering designe les memes composantes
        if (ret == ESP_OK) linky_set_tariff_ids(endpoint_id, hcComponentId, hpComponentId);
    }

out:
    stack_unlock(held);
    return ret;
}

// ----------------------------------------------------------------------------
// Qualite de l'air (AirQuality)
// ----------------------------------------------------------------------------

// Bornes hautes des niveaux bon, correct, moyen, mauvais, tres mauvais de
// l'indice europeen (EAQI, ug/m3) ; au-dela : extremement mauvais.
static const float AQ_BANDS[MATTER_AIR_COUNT][5] = {
    { 10, 20, 25, 50, 75 },          // PM2.5
    { 20, 40, 50, 100, 150 },        // PM10
    { 40, 90, 120, 230, 340 },       // NO2
    { 50, 100, 130, 240, 380 },      // O3
};

static aq_ep_t *aq_find(int ep)
{
    for (int i = 0; i < s_aq_count; i++)
        if (s_aq[i].ep == ep) return &s_aq[i];
    return NULL;
}

// Verrou de la pile tenu
static void aq_publish_locked(aq_ep_t *a)
{
    int q = a->explicit_q;
    if (q < 0) {
        q = 0;
        for (int i = 0; i < MATTER_AIR_COUNT; i++) if (a->band[i] > q) q = a->band[i];
    }
    auto st = a->inst->UpdateAirQuality(static_cast<AirQuality::AirQualityEnum>(q));
    if (st != chip::Protocols::InteractionModel::Status::Success)
        ESP_LOGW(TAG, "AirQuality ep=%d : niveau %d refuse", a->ep, q);
}

esp_err_t matter_bridge_report_air_pollutant(int endpoint_id, matter_air_pollutant_t p, float ugm3)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    if ((int)p < 0 || p >= MATTER_AIR_COUNT || !(ugm3 >= 0)) return ESP_ERR_INVALID_ARG;
    int8_t band = 1;
    while (band <= 5 && ugm3 >= AQ_BANDS[p][band - 1]) band++;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    aq_ep_t *a = aq_find(endpoint_id);
    if (a) {
        if (a->band[p] != band) {
            a->band[p] = band;
            if (a->explicit_q < 0) aq_publish_locked(a);
        }
        ret = ESP_OK;
    }
    stack_unlock(held);
    return ret;
}

esp_err_t matter_bridge_report_air_quality(int endpoint_id, int air_quality)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    if (air_quality < 0 || air_quality > 6) return ESP_ERR_INVALID_ARG;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    aq_ep_t *a = aq_find(endpoint_id);
    if (a) {
        if (a->explicit_q != air_quality) {
            a->explicit_q = (int8_t)air_quality;
            aq_publish_locked(a);
        }
        ret = ESP_OK;
    }
    stack_unlock(held);
    return ret;
}

// Chaque minute (tache principale) : production locale et surplus lus hors
// verrou de la pile, puis LocalGenerationAvailable mis a jour (sauf valeur
// forcee par un controleur) et CurrentConditions republie quand le surplus
// apparait ou disparait : au plus un CurrentConditionsChanged par minute.
void matter_bridge_grid_carbon_tick(void)
{
    if (!s_matter_started || s_grid_count == 0) return;

    // Production locale connue : Linky en standard producteur ou compteur de
    // production configure (page Energie). Sinon inconnue (null) : l'absence
    // de compteur ne prouve pas l'absence de production.
    energy_live_t live;
    const bool producer = (energy_service_get_live(&live) && live.producer) ||
                          cfg_get_general()->production[0] != '\0';
    energy_grid_t grid;
    s_grid_surplus = energy_service_get_grid(&grid) && grid.valid && grid.connected &&
                     grid.exact && grid.net_va < 0;

    bool held;
    if (!stack_lock(&held)) return;
    for (int i = 0; i < s_grid_count; i++) {
        grid_ep_t *g = &s_grid[i];
        g->lga_auto = producer ? GRID_LGA_TRUE : GRID_LGA_AUTO;
        if (g->lga_override == GRID_LGA_AUTO) {
            chip::app::DataModel::Nullable<bool> v;
            if (producer) v.SetNonNull(true);
            g->inst->SetLocalGenerationAvailable(v);   // signale seulement un changement
        }
        if (g->gco2 >= 0 && (g->pending || g->surplus != s_grid_surplus)) grid_publish_locked(g);
    }
    stack_unlock(held);
}

void matter_bridge_tariff_time_sync_tick(void)
{
    if (!s_matter_started) return;
    bool held;
    if (!stack_lock(&held)) return;
    for (int i = 0; i < s_tariff_count; i++) {
        if (s_tariff_instances[i]) s_tariff_instances[i]->TariffTimeAttrsSync();
    }
    stack_unlock(held);
}

// ============================================================================
// API publique
// ============================================================================

esp_err_t matter_bridge_init(void)
{
    ESP_LOGI(TAG, "Initializing Matter Bridge...");

    // Creer le node Matter
    node::config_t node_config;
    s_matter_node = node::create(&node_config, matter_attribute_update_cb,
                                  matter_identification_cb);
    if (!s_matter_node) {
        ESP_LOGE(TAG, "Failed to create Matter node");
        return ESP_FAIL;
    }

    // Le root endpoint (endpoint 0) est cree automatiquement par esp-matter.
    // SerialNumber est facultatif dans Basic Information et esp-matter ne le
    // cree pas : sans lui, le numero de serie (MAC, cf. HwNameInstanceInfo)
    // n'etait jamais lu (issue #92). Valeur geree par le fournisseur d'identite.
    {
        endpoint_t *root = endpoint::get(s_matter_node, 0);
        cluster_t *bi = root ? cluster::get(root, chip::app::Clusters::BasicInformation::Id) : NULL;
        if (bi && !attribute::get(bi, chip::app::Clusters::BasicInformation::Attributes::SerialNumber::Id)) {
            cluster::basic_information::attribute::create_serial_number(bi, NULL, 0);
        }
    }

    // On cree le endpoint "aggregator" (bridge, device type 0x000E)
    endpoint::aggregator::config_t agg_config;
    s_aggregator_endpoint = endpoint::aggregator::create(s_matter_node, &agg_config,
                                                          ENDPOINT_FLAG_NONE, NULL);
    if (!s_aggregator_endpoint) {
        ESP_LOGE(TAG, "Failed to create bridge aggregator endpoint");
        return ESP_FAIL;
    }

    s_aggregator_ep_id = endpoint::get_id(s_aggregator_endpoint);
    ESP_LOGI(TAG, "Matter Bridge node created (aggregator endpoint=%d)", s_aggregator_ep_id);

    return ESP_OK;
}

// ============================================================================
// Fenetre d'appairage toujours ouverte tant que le pont n'est associe a
// aucun controleur. Sans cela, elle se fermait 15 min apres le demarrage, ou
// apres qu'un controleur avait retire le pont (RemoveFabric), et il fallait
// redemarrer le pont pour pouvoir l'ajouter de nouveau.
// ============================================================================

static void reopen_window_if_unpaired(chip::System::Layer *, void *)
{
    chip::Server &srv = chip::Server::GetInstance();
    if (srv.GetFabricTable().FabricCount() != 0) return;
    chip::CommissioningWindowManager &cwm = srv.GetCommissioningWindowManager();
    if (cwm.IsCommissioningWindowOpen()) return;
    CHIP_ERROR err = cwm.OpenBasicCommissioningWindow();
    ESP_LOGI(TAG, "Aucun controleur associe : fenetre d'appairage rouverte (%" CHIP_ERROR_FORMAT ")",
             err.Format());
}

// Verrou de la pile tenu. Sans place, l'appairage passerait PASE, les
// certificats et CASE puis echouerait sur CommissioningComplete (FAILURE
// generique, numero de fabric consomme) : refus des l'ouverture (#149).
static bool room_for_fabric_locked(void)
{
    int n = (int)chip::Server::GetInstance().GetFabricTable().FabricCount();
    if (n == 0) return true;
    if (n >= CHIP_CONFIG_MAX_FABRICS) return false;
    nvs_stats_t st = {};
    if (nvs_get_stats("nvs", &st) != ESP_OK) return true;   // inconnu : ne pas bloquer
    return st.available_entries >= MATTER_FABRIC_NEED_ENTRIES;
}

bool matter_bridge_room_for_fabric(void)
{
    if (!s_matter_started) return false;
    bool held;
    if (!stack_lock(&held)) return false;
    bool room = room_for_fabric_locked();
    stack_unlock(held);
    return room;
}

// Fenetre ouverte par un controleur deja associe (partage depuis Apple
// Maison, Home Assistant...) : refermee sans place pour un controleur de plus.
static void close_window_if_no_room(chip::System::Layer *, void *)
{
    chip::CommissioningWindowManager &cwm = chip::Server::GetInstance().GetCommissioningWindowManager();
    if (!cwm.IsCommissioningWindowOpen() || room_for_fabric_locked()) return;
    cwm.CloseCommissioningWindow();
    ESP_LOGW(TAG, "Fenetre d'appairage refermee : plus de place pour un controleur "
                  "(retirer un controleur dans Passerelle > Matter)");
}

// Appele dans la tache CHIP, verrou de la pile tenu
static void matter_app_event_cb(const ChipDeviceEvent *event, intptr_t)
{
    switch (event->Type) {
    case chip::DeviceLayer::DeviceEventType::kCommissioningWindowOpened:
        chip::DeviceLayer::SystemLayer().StartTimer(chip::System::Clock::Milliseconds32(100),
                                                    close_window_if_no_room, nullptr);
        break;
    case chip::DeviceLayer::DeviceEventType::kCommissioningWindowClosed:
    case chip::DeviceLayer::DeviceEventType::kFabricRemoved:
        // Differe : laisser la pile terminer la fermeture ou la suppression
        chip::DeviceLayer::SystemLayer().StartTimer(chip::System::Clock::Seconds32(2),
                                                    reopen_window_if_unpaired, nullptr);
        break;
    default:
        break;
    }
}

// ----------------------------------------------------------------------------
// Code d'appairage propre a chaque passerelle
//
// Le code de test du SDK (20202021, discriminateur 3840 : 3497-011-2332)
// etait le meme sur toutes les Box ; la fenetre d'appairage s'ouvrant seule
// tant qu'aucun controleur n'est associe, n'importe qui sur le reseau local
// pouvait s'approprier la passerelle. Code, discriminateur et sel tires au
// hasard au premier demarrage, gardes en NVS (espace "lx_matter") ; le
// verificateur SPAKE2+ en est recalcule a chaque demarrage. Les controleurs
// deja associes ne sont pas concernes (identifiants operationnels).
// ----------------------------------------------------------------------------

class LxCommissionableData : public chip::DeviceLayer::CommissionableDataProvider
{
public:
    esp_err_t init()
    {
        nvs_handle_t h;
        esp_err_t e = nvs_open("lx_matter", NVS_READWRITE, &h);
        if (e != ESP_OK) return e;
        size_t sl = sizeof(m_salt);
        bool have = nvs_get_u32(h, "pin", &m_pin) == ESP_OK && nvs_get_u16(h, "disc", &m_disc) == ESP_OK &&
                    nvs_get_blob(h, "salt", m_salt, &sl) == ESP_OK && sl == sizeof(m_salt) &&
                    chip::SetupPayload::IsValidSetupPIN(m_pin) && m_disc <= 0xFFF;
        if (!have) {
            do {
                m_pin = 1 + esp_random() % 99999998u;          // 00000001 .. 99999998
            } while (!chip::SetupPayload::IsValidSetupPIN(m_pin));
            m_disc = (uint16_t)(esp_random() & 0xFFF);
            esp_fill_random(m_salt, sizeof(m_salt));
            e = nvs_set_u32(h, "pin", m_pin);
            if (e == ESP_OK) e = nvs_set_u16(h, "disc", m_disc);
            if (e == ESP_OK) e = nvs_set_blob(h, "salt", m_salt, sizeof(m_salt));
            if (e == ESP_OK) e = nvs_commit(h);
            ESP_LOGI(TAG, "Code d'appairage Matter propre a la passerelle cree (%s)", esp_err_to_name(e));
        }
        nvs_close(h);
        if (e != ESP_OK) return e;

        chip::Crypto::Spake2pVerifier v;
        if (v.Generate(kIterations, chip::ByteSpan(m_salt), m_pin) != CHIP_NO_ERROR) return ESP_FAIL;
        chip::MutableByteSpan out(m_verifier);
        if (v.Serialize(out) != CHIP_NO_ERROR) return ESP_FAIL;
        m_verifier_len = out.size();
        return ESP_OK;
    }

    CHIP_ERROR GetSetupDiscriminator(uint16_t &d) override { d = m_disc; return CHIP_NO_ERROR; }
    CHIP_ERROR SetSetupDiscriminator(uint16_t) override { return CHIP_ERROR_NOT_IMPLEMENTED; }
    CHIP_ERROR GetSpake2pIterationCount(uint32_t &c) override { c = kIterations; return CHIP_NO_ERROR; }
    CHIP_ERROR GetSpake2pSalt(chip::MutableByteSpan &salt) override { return chip::CopySpanToMutableSpan(chip::ByteSpan(m_salt), salt); }
    CHIP_ERROR GetSpake2pVerifier(chip::MutableByteSpan &buf, size_t &len) override
    {
        len = m_verifier_len;
        return chip::CopySpanToMutableSpan(chip::ByteSpan(m_verifier, m_verifier_len), buf);
    }
    CHIP_ERROR GetSetupPasscode(uint32_t &p) override { p = m_pin; return CHIP_NO_ERROR; }
    CHIP_ERROR SetSetupPasscode(uint32_t) override { return CHIP_ERROR_NOT_IMPLEMENTED; }

private:
    static constexpr uint32_t kIterations = 1000;   // minimum Matter : calcul rapide au demarrage
    uint32_t m_pin = 0;
    uint16_t m_disc = 0;
    uint8_t  m_salt[32] = {};
    uint8_t  m_verifier[chip::Crypto::kSpake2p_VerifierSerialized_Length] = {};
    size_t   m_verifier_len = 0;
};

static LxCommissionableData s_commissionable;

// ----------------------------------------------------------------------------
// NVS de la pile Matter (issue #107) : la partition de 20 Ko se remplissait.
// Les abonnements ne sont plus persistes et le cache de reprise de session
// est reduit (main/CHIPProjectConfig.h). Les donnees ecrites par une version
// precedente sont effacees ici, avant le demarrage de la pile, meme quand
// celui-ci est saute (plantages en boucle dus a une NVS pleine) :
//   - abonnements persistes (g/su/<n>, g/sum), plus jamais relus ;
//   - reprises de session si l'index (g/sri) compte plus d'entrees que le
//     nouveau cache : la pile ne saurait plus le relire et laisserait ses
//     cles en place. Les controleurs refont une ouverture de session complete.
// ----------------------------------------------------------------------------

static void purge_subscription_keys(void)
{
#if !CONFIG_ENABLE_PERSIST_SUBSCRIPTIONS
    char keys[24][NVS_KEY_NAME_MAX_SIZE];
    int n = 0;
    nvs_iterator_t it = NULL;
    esp_err_t res = nvs_entry_find("nvs", "CHIP_KVS", NVS_TYPE_ANY, &it);
    while (res == ESP_OK && n < 24) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (strncmp(info.key, "g/su/", 5) == 0 || strcmp(info.key, "g/sum") == 0)
            strlcpy(keys[n++], info.key, sizeof(keys[0]));
        res = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    if (!n) return;
    nvs_handle_t h;
    if (nvs_open_from_partition("nvs", "CHIP_KVS", NVS_READWRITE, &h) != ESP_OK) return;
    for (int i = 0; i < n; i++) nvs_erase_key(h, keys[i]);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGW(TAG, "NVS : %d cle(s) d'abonnements persistes effacee(s)", n);
#endif
}

static void purge_session_resumption(void)
{
    using namespace chip;
    auto &kvs = DeviceLayer::PersistedStorage::KeyValueStoreMgr();
    const StorageKeyName index_name = DefaultStorageKeyAllocator::SessionResumptionIndex();
    const char *index_key = index_name.KeyName();
    uint8_t buf[512];
    size_t len = 0;
    if (kvs.Get(index_key, buf, sizeof(buf), &len) != CHIP_NO_ERROR) return;

    struct { FabricIndex fabric; NodeId node; } nodes[32];
    size_t count = 0;
    TLV::ContiguousBufferTLVReader r;
    r.Init(buf, len);
    TLV::TLVType arr, st;
    if (r.Next(TLV::kTLVType_Array, TLV::AnonymousTag()) == CHIP_NO_ERROR && r.EnterContainer(arr) == CHIP_NO_ERROR) {
        while (count < 32 && r.Next(TLV::kTLVType_Structure, TLV::AnonymousTag()) == CHIP_NO_ERROR) {
            if (r.EnterContainer(st) != CHIP_NO_ERROR) break;
            if (r.Next(TLV::ContextTag(1)) == CHIP_NO_ERROR && r.Get(nodes[count].fabric) == CHIP_NO_ERROR &&
                r.Next(TLV::ContextTag(2)) == CHIP_NO_ERROR && r.Get(nodes[count].node) == CHIP_NO_ERROR)
                count++;
            if (r.ExitContainer(st) != CHIP_NO_ERROR) break;
        }
    }
    if (count <= CHIP_CONFIG_CASE_SESSION_RESUME_CACHE_SIZE) return;   // relisible par la pile

    for (size_t i = 0; i < count; i++) {
        StorageKeyName state_key = DefaultStorageKeyAllocator::FabricSession(nodes[i].fabric, nodes[i].node);
        uint8_t sb[160];
        size_t sl = 0;
        // Etat : { 3 : identifiant de reprise, 4 : secret, 5 : CAT } -> lien g/s/<base64(id)>
        if (kvs.Get(state_key.KeyName(), sb, sizeof(sb), &sl) == CHIP_NO_ERROR) {
            TLV::ContiguousBufferTLVReader sr;
            sr.Init(sb, sl);
            TLV::TLVType o;
            ByteSpan rid;
            if (sr.Next(TLV::kTLVType_Structure, TLV::AnonymousTag()) == CHIP_NO_ERROR &&
                sr.EnterContainer(o) == CHIP_NO_ERROR &&
                sr.Next(TLV::ContextTag(3)) == CHIP_NO_ERROR && sr.Get(rid) == CHIP_NO_ERROR &&
                rid.size() > 0 && rid.size() <= 16) {
                char b64[BASE64_ENCODED_LEN(16) + 1];
                uint16_t bl = Base64Encode(rid.data(), static_cast<uint16_t>(rid.size()), b64);
                b64[bl] = '\0';
                kvs.Delete(DefaultStorageKeyAllocator::SessionResumption(b64).KeyName());
            }
        }
        kvs.Delete(state_key.KeyName());
    }
    kvs.Delete(index_key);
    ESP_LOGW(TAG, "NVS : %u reprise(s) de session effacee(s) (cache reduit a %d)",
             (unsigned)count, (int)CHIP_CONFIG_CASE_SESSION_RESUME_CACHE_SIZE);
}

void matter_bridge_nvs_cleanup(void)
{
    purge_subscription_keys();
    purge_session_resumption();
}

static void dnssd_events_register(void);   // plus bas (annonces DNS-SD)

esp_err_t matter_bridge_start(void)
{
    ESP_LOGI(TAG, "Starting Matter stack...");
    // Avant esp_matter::start() : la pile lit le code des son initialisation
    if (s_commissionable.init() == ESP_OK) {
        esp_matter::set_custom_commissionable_data_provider(&s_commissionable);
    } else {
        ESP_LOGE(TAG, "Code d'appairage propre indisponible : code de test du SDK");
    }
    esp_err_t ret = esp_matter::start(matter_app_event_cb);
    if (ret == ESP_OK) {
        // esp_matter::start() ignore le resultat de Server::Init() : un echec
        // (NVS pleine : compteur de messages ou table des fabrics non
        // ecrits) laisse le modele de donnees sans contexte, et la premiere
        // mise a jour d'attribut plantait (Temporary_ReportAttributeChanged,
        // pointeur nul) a chaque demarrage. Pile non utilisable : Matter
        // reste arrete, la passerelle continue sans lui.
        bool held;
        stack_lock(&held);
        bool dm_ok = chip::app::InteractionModelEngine::GetInstance()->GetDataModelProvider() != nullptr;
        stack_unlock(held);
        if (!dm_ok) {
            ESP_LOGE(TAG, "Server::Init() a echoue (modele de donnees absent) : Matter non demarre");
            ret = ESP_ERR_INVALID_STATE;
        }
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_matter::start() failed: %s", esp_err_to_name(ret));
    } else {
        s_matter_started = true;
        dnssd_events_register();

        // QR code et code d'appairage manuel : dans le journal, et gardes pour
        // la page web. Ils ne changent pas tant que le firmware et ses
        // identifiants de commissioning sont les memes : calcul unique.
        bool held;
        if (stack_lock(&held)) {
#if CONFIG_ENABLE_WIFI_STATION
            // WiFi gere par le pont seul (wifi_manager : Ethernet prioritaire,
            // WiFi en secours). Sinon CHIP, voyant une station configuree, s'y
            // connectait de lui-meme et la reconnectait sans fin : WiFi actif en
            // parallele de l'Ethernet
            chip::DeviceLayer::ConnectivityMgr().SetWiFiStationMode(
                chip::DeviceLayer::ConnectivityManager::kWiFiStationMode_ApplicationControlled);
#endif
            chip::RendezvousInformationFlags rendezvous;
#if CONFIG_ENABLE_CHIPOBLE
            // Annonce le Bluetooth seulement s'il est compile : sinon le QR
            // code ferait chercher le pont en BLE par le telephone.
            rendezvous.Set(chip::RendezvousInformationFlag::kBLE);
#endif
            rendezvous.Set(chip::RendezvousInformationFlag::kOnNetwork);
            PrintOnboardingCodes(rendezvous);

            chip::MutableCharSpan qr(s_qr_code, sizeof(s_qr_code) - 1);
            if (GetQRCode(qr, rendezvous) == CHIP_NO_ERROR) {
                s_qr_code[qr.size()] = '\0';
            } else {
                s_qr_code[0] = '\0';
            }
            chip::MutableCharSpan manual(s_manual_code, sizeof(s_manual_code) - 1);
            if (GetManualPairingCode(manual, rendezvous) == CHIP_NO_ERROR) {
                s_manual_code[manual.size()] = '\0';
            } else {
                s_manual_code[0] = '\0';
            }
            stack_unlock(held);
        }
    }
    return ret;
}

bool matter_bridge_is_started(void)
{
    return s_matter_started;
}

// ----------------------------------------------------------------------------
// Annonces DNS-SD (_matter._tcp, _matterc._udp)
// ----------------------------------------------------------------------------
// La pile est compilee sans le support Ethernet de CHIP
// (CHIP_DEVICE_CONFIG_ENABLE_ETHERNET = 0) : elle ne relance ses annonces que
// sur une adresse WiFi (esp_matter_core, kInterfaceIpAddressChanged). En
// Ethernet, l'annonce faite au demarrage de la pile n'aboutissait pas et rien
// ne la refaisait : apres un redemarrage, la box ne repondait plus aux
// requetes _matter._tcp tant qu'une fenetre d'appairage n'etait pas ouverte
// (mesure le 17/12 : plus de 6 min sans reponse, chip-tool ne la retrouvait
// pas). StartServer() retire puis republie les annonces, dans le mode
// d'appairage en cours.

static void dnssd_restart_work(intptr_t)
{
    chip::app::DnssdServer::Instance().StartServer();
}

void matter_bridge_dnssd_refresh(void)
{
    if (!s_matter_started) return;
    if (chip::DeviceLayer::PlatformMgr().ScheduleWork(dnssd_restart_work, 0) != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "DNS-SD : relance des annonces impossible");
    }
}

/** Nouvelle adresse Ethernet (IPv4, ou IPv6 d'une autre interface que le WiFi). */
static void dnssd_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base != IP_EVENT) return;
    if (id == IP_EVENT_GOT_IP6) {
        // Le WiFi est deja suivi par la pile elle-meme
        const ip_event_got_ip6_t *e = (const ip_event_got_ip6_t *)data;
        const char *key = (e && e->esp_netif) ? esp_netif_get_ifkey(e->esp_netif) : NULL;
        if (key && strncmp(key, "WIFI_STA", 8) == 0) return;
    } else if (id != IP_EVENT_ETH_GOT_IP) {
        return;
    }
    matter_bridge_dnssd_refresh();
}

static void dnssd_events_register(void)
{
    static bool done;
    if (done) return;
    done = true;
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &dnssd_ip_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, &dnssd_ip_event, NULL);
}

bool matter_bridge_get_onboarding_codes(const char **qr_code, const char **manual_code)
{
    if (qr_code) *qr_code = s_qr_code;
    if (manual_code) *manual_code = s_manual_code;
    return s_qr_code[0] != '\0' || s_manual_code[0] != '\0';
}

// ----------------------------------------------------------------------------
// Endpoint enfant Electrical Energy Tariff (issue #167, voir s_tariff_children)
// ----------------------------------------------------------------------------

// Numero de l'enfant d'un demarrage precedent, garde en NVS au numero du
// parent : un controleur identifie l'endpoint par son numero (meme regle que
// zigate_devices_set_matter_endpoint pour le parent).
static void tariff_child_key(uint16_t parent, char *key, size_t n) { snprintf(key, n, "tch_%u", parent); }

static int tariff_child_load(uint16_t parent)
{
    nvs_handle_t h;
    if (nvs_open("lx_matter", NVS_READONLY, &h) != ESP_OK) return -1;
    char key[16];
    tariff_child_key(parent, key, sizeof(key));
    uint16_t v = 0;
    esp_err_t e = nvs_get_u16(h, key, &v);
    nvs_close(h);
    return e == ESP_OK ? (int)v : -1;
}

static void tariff_child_save(uint16_t parent, uint16_t child)
{
    nvs_handle_t h;
    if (nvs_open("lx_matter", NVS_READWRITE, &h) != ESP_OK) return;
    char key[16];
    tariff_child_key(parent, key, sizeof(key));
    esp_err_t e = nvs_set_u16(h, key, child);
    if (e == ESP_OK) nvs_commit(h);
    else ESP_LOGW(TAG, "Endpoint tarif %u (parent %u) : NVS %s", child, parent, esp_err_to_name(e));
    nvs_close(h);
}

// Cree l'endpoint enfant du compteur parent, verrou de la pile tenu. Active
// tout de suite si la pile est demarree (le parent l'est deja).
static endpoint_t *add_tariff_child(endpoint_t *parent, uint32_t caps, const char *label)
{
    const uint16_t pid = endpoint::get_id(parent);
    const int pref = tariff_child_load(pid);
    const uint8_t flags = ENDPOINT_FLAG_DESTROYABLE | ENDPOINT_FLAG_BRIDGE;
    endpoint_t *c = NULL;
    if (pref > 1 && s_matter_started) {
        c = endpoint::resume(s_matter_node, flags, (uint16_t)pref, NULL);
        if (!c) ESP_LOGW(TAG, "Endpoint tarif %d non repris, creation d'un nouvel endpoint", pref);
    }
    if (!c) c = endpoint::create(s_matter_node, flags, NULL);
    if (!c) {
        ESP_LOGE(TAG, "Endpoint tarif du compteur %u : creation impossible", pid);
        return NULL;
    }
    cluster::descriptor::config_t dcfg;
    if (!cluster::descriptor::create(c, &dcfg, CLUSTER_FLAG_SERVER)) {
        endpoint::destroy(s_matter_node, c);
        return NULL;
    }
    add_tariff_clusters(c, caps);
    set_descriptor_tag(c, label);
    set_parent_endpoint(c, parent);

    const uint16_t cid = endpoint::get_id(c);
    if (s_matter_started && endpoint::enable(c) != ESP_OK) {
        ESP_LOGE(TAG, "Endpoint tarif %u : endpoint::enable() en echec", cid);
        endpoint::destroy(s_matter_node, c);
        tag_label_release(cid);
        return NULL;
    }
    if (pref != (int)cid) tariff_child_save(pid, cid);

    int slot = -1;
    for (int i = 0; i < s_tariff_child_count; i++) {
        if (s_tariff_children[i].parent == pid) slot = i;
    }
    if (slot < 0 && s_tariff_child_count < TARIFF_CHILD_MAX) slot = s_tariff_child_count++;
    if (slot >= 0) s_tariff_children[slot] = { pid, cid };
    else ESP_LOGW(TAG, "Endpoint tarif %u : plus de %d compteurs avec tarif", cid, TARIFF_CHILD_MAX);

    if (s_matter_started) {
        price_endpoint_init(cid);                     // toujours pose (#171)
        if (caps & MCAP_LINKY_PRICE) tariff_endpoint_init(cid);
        if (caps & MCAP_GRID_CONDITIONS) grid_endpoint_init(cid);
    }
    ESP_LOGI(TAG, "Endpoint tarif %u (Electrical Energy Tariff) sous le compteur %u", cid, pid);
    return c;
}

static int add_endpoint_impl(uint64_t zigbee_ieee, matter_device_type_t device_type,
                             const matter_profile_t *profile, const char *label, int preferred_ep,
                             const char *product = NULL);

int matter_bridge_add_endpoint(uint64_t zigbee_ieee, matter_device_type_t device_type,
                                const char *label, int preferred_ep)
{
    return add_endpoint_impl(zigbee_ieee, device_type, NULL, label, preferred_ep);
}

int matter_bridge_add_endpoint_profile(uint64_t ieee, const matter_profile_t *profile,
                                       const char *label, int preferred_ep)
{
    if (!profile) return -1;
    return add_endpoint_impl(ieee, (matter_device_type_t)0, profile, label, preferred_ep);
}

int matter_bridge_add_virtual_endpoint(uint64_t uid, const matter_profile_t *profile,
                                       const char *label, const char *product, int preferred_ep)
{
    if (!profile) return -1;
    return add_endpoint_impl(uid, (matter_device_type_t)0, profile, label, preferred_ep,
                             product ? product : "");
}

static int add_endpoint_impl(uint64_t zigbee_ieee, matter_device_type_t device_type,
                             const matter_profile_t *profile, const char *label, int preferred_ep,
                             const char *product)
{
    if (!s_matter_node || !s_aggregator_endpoint) return -1;

    ESP_LOGI(TAG, "Creating bridged endpoint for 0x%016llX type=0x%04X caps=0x%04lX label=%s (ep connu=%d)",
             zigbee_ieee, device_type, profile ? (unsigned long)profile->caps : 0UL,
             label ? label : "(none)", preferred_ep);

    // Apres start(), le modele de donnees est parcouru par la tache CHIP :
    // creation, activation et initialisation se font sous le verrou.
    bool held = false;
    if (s_matter_started && !stack_lock(&held)) {
        ESP_LOGE(TAG, "Verrou de la pile Matter indisponible");
        return -1;
    }

    int ret_ep = -1;
    esp_err_t err;
    endpoint::bridged_node::config_t bridged_config;
    const uint8_t flags = ENDPOINT_FLAG_DESTROYABLE | ENDPOINT_FLAG_BRIDGE;
    endpoint_t *ep = NULL;
    bool tariff_child = false;

    // 1. Reprendre l'endpoint deja connu de ce device, sinon en creer un.
    //    Un controleur identifie l'appareil ponte par son endpoint : en changer
    //    le fait disparaitre puis reapparaitre comme un nouvel appareil.
    //    resume() n'accepte qu'un numero deja attribue, ce qu'esp-matter ne
    //    sait qu'apres start().
    if (preferred_ep > 1 && s_matter_started) {
        ep = endpoint::bridged_node::resume(s_matter_node, &bridged_config, flags,
                                            (uint16_t)preferred_ep, NULL);
        if (!ep) {
            ESP_LOGW(TAG, "Endpoint %d non repris, creation d'un nouvel endpoint", preferred_ep);
        }
    }
    if (!ep) {
        ep = endpoint::bridged_node::create(s_matter_node, &bridged_config, flags, NULL);
    }
    if (!ep) {
        ESP_LOGE(TAG, "Failed to create bridged_node endpoint");
        goto out;
    }

    // 2. Identite de l'appareil ponte (UniqueID, nom, fabricant, modele)
    set_bridged_identity(ep, zigbee_ieee, label, product, profile ? profile->way : 0);

    // 3. Ajouter les clusters : profil du template, a defaut type deduit du
    //    DeviceId Zigbee
    err = profile ? add_profile_clusters(ep, profile, &tariff_child) : add_device_type_clusters(ep, device_type);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add device type clusters");
        endpoint::destroy(s_matter_node, ep);
        goto out;
    }

    // 3bis. TagList (Descriptor) sur chaque endpoint ponte : distingue les
    //       freres de meme device type (issue #111). Avant enable() :
    //       TagList est un attribut fixe cote SDK.
    set_descriptor_tag(ep, label);

    // 4. Definir le parent endpoint (l'aggregator)
    err = set_parent_endpoint(ep, s_aggregator_endpoint);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "set_parent_endpoint returned 0x%X (may be OK)", err);
        // Ne pas echouer sur ca, certains SDKs n'ont pas cette API
    }

    // 5. Si le stack Matter est deja demarre, il faut activer l'endpoint manuellement
    //    (les endpoints crees avant start() sont actives via enable_all())
    if (s_matter_started) {
        err = endpoint::enable(ep);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "endpoint::enable() failed: %s", esp_err_to_name(err));
            uint16_t failed_ep = endpoint::get_id(ep);
            endpoint::destroy(s_matter_node, ep);
            tag_label_release(failed_ep);
            goto out;
        }

        // 6. Delegate ElectricalPowerMeasurement : deja initialise par
        //    endpoint::enable(), qui appelle les init callbacks des clusters
        //    quand le stack est demarre (esp-matter 1.5). Un second appel
        //    creait une deuxieme instance dont Init() echouait (interface
        //    d'acces deja enregistree pour cet endpoint) : instance perdue.
        //    Reste a initialiser l'energie cumulee et les attributs Linky.
        uint16_t new_ep_id = endpoint::get_id(ep);
        if (profile ? (profile->caps & MCAP_ENERGY) != 0 : device_type == MATTER_DEV_ENERGY_METER) {
            energy_endpoint_init(new_ep_id);
        }
        if (profile ? (profile->zlinky && (profile->caps & MCAP_ENERGY)) : device_type == MATTER_DEV_ENERGY_METER) {
            linky_endpoint_init(new_ep_id, zigbee_ieee);
        }
        // CommodityPrice accompagne toujours Electrical Energy Tariff (#171)
        if (!tariff_child && profile && (profile->caps & (MCAP_LINKY_PRICE | MCAP_GRID_CONDITIONS))) {
            price_endpoint_init(new_ep_id);
        }
        if (!tariff_child && profile && (profile->caps & MCAP_LINKY_PRICE)) {
            tariff_endpoint_init(new_ep_id);
        }
        if (!tariff_child && profile && (profile->caps & MCAP_GRID_CONDITIONS)) {
            grid_endpoint_init(new_ep_id);
        }
        if (profile && (profile->caps & MCAP_AIR_QUALITY)) {
            aq_endpoint_init(new_ep_id);
        }
        if (profile && (profile->caps & MCAP_EVSE)) {
            evse_endpoint_init(new_ep_id);
        }
        // Delegates WaterHeaterManagement/WaterHeaterMode : deja initialises par
        // endpoint::enable() ci-dessus (esp-matter 1.5, voir commit 10180ed pour
        // ElectricalPowerMeasurement) ; un second appel manuel creerait une
        // deuxieme instance dont Init() echouerait (interface deja enregistree).
    }

    // 7. Tarif du compteur sur un endpoint enfant (issue #167), apres le
    //    parent : PartsList et activation suivent l'ordre parent -> enfant.
    //    Un echec laisse le compteur expose, sans tarif.
    if (tariff_child) add_tariff_child(ep, profile->caps, label);

    ret_ep = endpoint::get_id(ep);
    ESP_LOGI(TAG, "Created Matter bridged endpoint %d for Zigbee 0x%016llX (type=0x%04X)",
             ret_ep, zigbee_ieee, device_type);

out:
    stack_unlock(held);
    return ret_ep;
}

// Verrou de la pile tenu
static esp_err_t remove_endpoint_locked(int endpoint_id)
{
    endpoint_t *ep = endpoint::get(s_matter_node, endpoint_id);
    if (!ep) return ESP_ERR_NOT_FOUND;
    // Intensite carbone : l'Instance se desinscrit avant que l'endpoint
    // disparaisse (paquet desinstalle), sa place sert au suivant
    for (int i = 0; i < s_grid_count; i++) {
        if (s_grid[i].ep != endpoint_id) continue;
        delete s_grid[i].inst;
        delete s_grid[i].delegate;
        s_grid[i] = s_grid[--s_grid_count];
        break;
    }
    for (int i = 0; i < s_aq_count; i++) {
        if (s_aq[i].ep != endpoint_id) continue;
        delete s_aq[i].inst;
        s_aq[i] = s_aq[--s_aq_count];
        break;
    }
    evse_release(endpoint_id);       // Instances EVSE desinscrites avant destroy
    price_release(endpoint_id);      // idem prix, tarif et compteur (issue #173)
    tariff_release(endpoint_id);
    linky_release(endpoint_id);
    esp_err_t ret = endpoint::destroy(s_matter_node, ep);
    if (ret == ESP_OK) {
        tag_label_release((uint16_t)endpoint_id);   // apres destroy : plus de lecteur du Label
        ESP_LOGI(TAG, "Removed Matter endpoint %d", endpoint_id);
    }
    return ret;
}

esp_err_t matter_bridge_remove_endpoint(int endpoint_id)
{
    if (!s_matter_node) return ESP_ERR_INVALID_STATE;

    bool held = false;
    if (s_matter_started && !stack_lock(&held)) return ESP_FAIL;

    // Endpoint tarif enfant (issue #167) : retire avant son parent. Son numero
    // reste en NVS pour un endpoint recompose sur le meme numero.
    for (int i = 0; i < s_tariff_child_count; i++) {
        if (s_tariff_children[i].parent != endpoint_id) continue;
        remove_endpoint_locked(s_tariff_children[i].child);
        s_tariff_children[i] = s_tariff_children[--s_tariff_child_count];
        break;
    }
    esp_err_t ret = remove_endpoint_locked(endpoint_id);

    stack_unlock(held);
    return ret;
}

esp_err_t matter_bridge_update_attribute(int endpoint_id, uint32_t cluster_id,
                                          uint32_t attr_id, const void *value, size_t size)
{
    if (!s_matter_node) return ESP_ERR_INVALID_STATE;

    // Avant start(), le verrou de la pile n'existe pas et attribute::update()
    // le prendrait. Les endpoints des devices n'existent d'ailleurs pas encore.
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;

    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    esp_err_t ret = ESP_ERR_NOT_FOUND;
    endpoint_t *ep = endpoint::get(s_matter_node, endpoint_id);
    cluster_t *cluster = ep ? cluster::get(ep, cluster_id) : NULL;
    attribute_t *attr = cluster ? attribute::get(cluster, attr_id) : NULL;
    if (attr && cluster_id == chip::app::Clusters::BooleanState::Id &&
        attr_id == chip::app::Clusters::BooleanState::Attributes::StateValue::Id) {
        // StateValue (contact, fuite) appartient au cluster code-driven de la
        // pile depuis esp-matter 1.5 (ATTRIBUTE_FLAG_MANAGED_INTERNALLY) :
        // attribute::update() le refuse (ESP_ERR_NOT_SUPPORTED, err 262) et
        // l'etat ne bougeait plus. SetStateValue() publie l'attribut et
        // l'evenement StateChange.
        chip::app::ServerClusterInterface *sc =
            esp_matter::data_model::provider::get_instance().registry().Get(
                chip::app::ConcreteClusterPath((chip::EndpointId)endpoint_id, chip::app::Clusters::BooleanState::Id));
        if (sc) {
            static_cast<chip::app::Clusters::BooleanStateCluster *>(sc)->SetStateValue(
                ((const esp_matter_attr_val_t *)value)->val.b);
            ret = ESP_OK;
        }
    } else if (attr) {
        s_zigbee_update_in_progress = true;
        ret = attribute::update(endpoint_id, cluster_id, attr_id,
                                (esp_matter_attr_val_t *)value);
        s_zigbee_update_in_progress = false;
    }

    stack_unlock(held);
    return ret;
}

esp_err_t matter_bridge_set_number(int endpoint_id, uint32_t cluster_id, uint32_t attr_id,
                                   int32_t value, bool is_null)
{
    if (!s_matter_node || !s_matter_started) return ESP_ERR_INVALID_STATE;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    esp_err_t ret = ESP_ERR_NOT_FOUND;
    endpoint_t *ep = endpoint::get(s_matter_node, endpoint_id);
    cluster_t *cluster = ep ? cluster::get(ep, cluster_id) : NULL;
    attribute_t *attr = cluster ? attribute::get(cluster, attr_id) : NULL;
    esp_matter_attr_val_t cur = {};
    if (attr && attribute::get_val(attr, &cur) == ESP_OK) {
        esp_matter_attr_val_t v = cur;
        ret = ESP_OK;
        switch (cur.type) {
        case ESP_MATTER_VAL_TYPE_BOOLEAN:  v.val.b = value != 0; break;
        case ESP_MATTER_VAL_TYPE_INT8:     v.val.i8 = (int8_t)value; break;
        case ESP_MATTER_VAL_TYPE_INT16:    v.val.i16 = (int16_t)value; break;
        case ESP_MATTER_VAL_TYPE_NULLABLE_INT16:
            if (is_null) chip::app::NumericAttributeTraits<int16_t>::SetNull(v.val.i16);
            else v.val.i16 = (int16_t)value;
            break;
        case ESP_MATTER_VAL_TYPE_UINT8:
        case ESP_MATTER_VAL_TYPE_ENUM8:
        case ESP_MATTER_VAL_TYPE_BITMAP8:  v.val.u8 = (uint8_t)value; break;
        case ESP_MATTER_VAL_TYPE_UINT16:
        case ESP_MATTER_VAL_TYPE_BITMAP16:
        case ESP_MATTER_VAL_TYPE_ENUM16:   v.val.u16 = (uint16_t)value; break;
        case ESP_MATTER_VAL_TYPE_INT32:    v.val.i32 = value; break;
        case ESP_MATTER_VAL_TYPE_UINT32:   v.val.u32 = (uint32_t)value; break;
        default:                           ret = ESP_ERR_NOT_SUPPORTED; break;
        }
        if (ret == ESP_OK) {
            s_zigbee_update_in_progress = true;     // pas d'echo vers le callback
            ret = attribute::update(endpoint_id, cluster_id, attr_id, &v);
            s_zigbee_update_in_progress = false;
        }
    }
    stack_unlock(held);
    return ret;
}

// Fournisseur d'identite du pont : celui de la pile, sauf la version
// materielle (nom de la box, comme son nom mDNS) et le numero de serie (MAC)
class HwNameInstanceInfo : public chip::DeviceLayer::DeviceInstanceInfoProvider {
public:
    chip::DeviceLayer::DeviceInstanceInfoProvider *base = nullptr;
    char hw[33] = "";
    CHIP_ERROR GetVendorName(char *b, size_t n) override { return base->GetVendorName(b, n); }
    CHIP_ERROR GetVendorId(uint16_t &v) override { return base->GetVendorId(v); }
    CHIP_ERROR GetProductName(char *b, size_t n) override { return base->GetProductName(b, n); }
    CHIP_ERROR GetProductId(uint16_t &v) override { return base->GetProductId(v); }
    CHIP_ERROR GetPartNumber(char *b, size_t n) override { return base->GetPartNumber(b, n); }
    CHIP_ERROR GetProductURL(char *b, size_t n) override { return base->GetProductURL(b, n); }
    CHIP_ERROR GetProductLabel(char *b, size_t n) override { return base->GetProductLabel(b, n); }
    // Numero de serie : adresse MAC de la box, la meme que sur la page
    // Systeme (au lieu de TEST_SN, commun a toutes les box ; issue #92)
    CHIP_ERROR GetSerialNumber(char *b, size_t n) override
    {
        uint8_t mac[6];
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return base->GetSerialNumber(b, n);
        if (n < 13) return CHIP_ERROR_BUFFER_TOO_SMALL;
        snprintf(b, n, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR GetManufacturingDate(uint16_t &y, uint8_t &m, uint8_t &d) override { return base->GetManufacturingDate(y, m, d); }
    CHIP_ERROR GetHardwareVersion(uint16_t &v) override { return base->GetHardwareVersion(v); }
    CHIP_ERROR GetHardwareVersionString(char *b, size_t n) override
    {
        if (!hw[0]) return base->GetHardwareVersionString(b, n);
        if (strlen(hw) + 1 > n) return CHIP_ERROR_BUFFER_TOO_SMALL;
        strcpy(b, hw);
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR GetRotatingDeviceIdUniqueId(chip::MutableByteSpan &s) override { return base->GetRotatingDeviceIdUniqueId(s); }
    CHIP_ERROR GetProductFinish(chip::app::Clusters::BasicInformation::ProductFinishEnum *f) override { return base->GetProductFinish(f); }
    CHIP_ERROR GetProductPrimaryColor(chip::app::Clusters::BasicInformation::ColorEnum *c) override { return base->GetProductPrimaryColor(c); }
    CHIP_ERROR GetJointFabricMode(uint8_t &m) override { return base->GetJointFabricMode(m); }
};
static HwNameInstanceInfo s_hw_info;

void matter_bridge_set_hardware_version_string(const char *hw)
{
    if (!s_matter_started || !hw) return;
    bool held;
    if (!stack_lock(&held)) return;
    strlcpy(s_hw_info.hw, hw, sizeof(s_hw_info.hw));
    if (!s_hw_info.base) {
        s_hw_info.base = chip::DeviceLayer::GetDeviceInstanceInfoProvider();
        if (s_hw_info.base) chip::DeviceLayer::SetDeviceInstanceInfoProvider(&s_hw_info);
    }
    stack_unlock(held);
    ESP_LOGI(TAG, "Version materielle Matter : %s", hw);
}

int matter_bridge_bridged_count(void)
{
    if (!s_matter_node || !s_matter_started) return 0;
    bool held;
    if (!stack_lock(&held)) return 0;
    int n = 0;
    for (endpoint_t *ep = endpoint::get_first(s_matter_node); ep; ep = endpoint::get_next(ep)) {
        if (endpoint::get_id(ep) > 1) n++;          // hors racine (0) et agregateur (1)
    }
    stack_unlock(held);
    return n;
}

bool matter_bridge_endpoint_exists(int endpoint_id)
{
    if (!s_matter_node || endpoint_id < 0 || endpoint_id > 0xFFFE) return false;
    bool held;
    if (!stack_lock(&held)) return false;
    bool found = endpoint::get(s_matter_node, (uint16_t)endpoint_id) != NULL;
    stack_unlock(held);
    return found;
}

int matter_bridge_bridged_max(void)
{
    // La limite de la pile compte aussi la racine et l'agregateur
    return CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT - 2;
}

esp_err_t matter_bridge_switch_event(int endpoint_id, uint8_t presses)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    bool held;
    if (!stack_lock(&held)) return ESP_FAIL;

    // Sequence d'un bouton poussoir (position 1 = appuye) : appui, puis
    // relachement court suivi du nombre d'appuis, ou appui long
    chip::EndpointId ep = (chip::EndpointId)endpoint_id;
    cluster::switch_cluster::event::send_initial_press(ep, 1);
    if (presses == 0) {
        cluster::switch_cluster::event::send_long_press(ep, 1);
        cluster::switch_cluster::event::send_long_release(ep, 1);
    } else {
        cluster::switch_cluster::event::send_short_release(ep, 1);
        cluster::switch_cluster::event::send_multi_press_complete(ep, 1, presses);
    }
    ESP_LOGI(TAG, "Bouton ep=%d : %s", endpoint_id, presses ? "appui(s)" : "appui long");

    stack_unlock(held);
    return ESP_OK;
}

bool matter_bridge_is_commissioned(void)
{
    if (!s_matter_started) return false;

    bool held;
    if (!stack_lock(&held)) return false;
    bool commissioned = chip::Server::GetInstance().GetFabricTable().FabricCount() > 0;
    stack_unlock(held);
    return commissioned;
}

int matter_bridge_fabric_count(void)
{
    if (!s_matter_started) return -1;
    bool held;
    if (!stack_lock(&held)) return -1;
    int n = (int)chip::Server::GetInstance().GetFabricTable().FabricCount();
    stack_unlock(held);
    return n;
}

int matter_bridge_list_fabrics(matter_fabric_info_t *out, int max)
{
    if (!s_matter_started) return -1;
    bool held;
    if (!stack_lock(&held)) return -1;
    int n = 0;
    for (const chip::FabricInfo &fb : chip::Server::GetInstance().GetFabricTable()) {
        if (n >= max) break;
        matter_fabric_info_t *f = &out[n++];
        f->index = fb.GetFabricIndex();
        f->vendor_id = (uint16_t)fb.GetVendorId();
        chip::CharSpan l = fb.GetFabricLabel();
        size_t len = l.size() < sizeof(f->label) - 1 ? l.size() : sizeof(f->label) - 1;
        memcpy(f->label, l.data(), len);
        f->label[len] = '\0';
    }
    stack_unlock(held);
    return n;
}

int matter_bridge_max_fabrics(void)
{
    return CHIP_CONFIG_MAX_FABRICS;
}

// Dans la tache CHIP (verrou tenu) : comme la commande RemoveFabric d'un
// controleur. FabricTable::Delete previent ses delegues (droits d'acces,
// groupes, reprises de session, annonce mDNS, evenement kFabricRemoved qui
// rouvre la fenetre d'appairage s'il n'en reste aucun) ; les sessions
// ouvertes sont expirees a part, comme le fait la commande.
static void remove_fabric_work(intptr_t arg)
{
    chip::FabricIndex idx = (chip::FabricIndex)arg;
    chip::Server &srv = chip::Server::GetInstance();
    CHIP_ERROR err = srv.GetFabricTable().Delete(idx);
    if (err == CHIP_NO_ERROR) srv.GetSecureSessionManager().ExpireAllSessionsForFabric(idx);
    ESP_LOGI(TAG, "Controleur %u retire depuis la box (%" CHIP_ERROR_FORMAT ")", (unsigned)idx, err.Format());
}

esp_err_t matter_bridge_remove_fabric(uint8_t index)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    bool held;
    if (!stack_lock(&held)) return ESP_ERR_TIMEOUT;
    bool found = chip::IsValidFabricIndex(index) &&
                 chip::Server::GetInstance().GetFabricTable().FindFabricWithIndex(index) != nullptr;
    stack_unlock(held);
    if (!found) return ESP_ERR_NOT_FOUND;
    // Tache CHIP : la suppression ecrit en NVS (pile interne) et ses delegues
    // attendent d'y etre appeles
    CHIP_ERROR err = chip::DeviceLayer::PlatformMgr().ScheduleWork(remove_fabric_work, (intptr_t)index);
    return err == CHIP_NO_ERROR ? ESP_OK : ESP_FAIL;
}

// ----------------------------------------------------------------------------
// Retrait d'un controleur Matter arrete : directement dans CHIP_KVS
// ----------------------------------------------------------------------------
// NVS pleine : la pile ne demarre plus, et sans elle un controleur ne peut
// plus etre retire pour faire de la place. On efface alors ce que
// FabricTable::Delete et ses delegues auraient efface : les cles "f/<n>/..."
// (certificats, cle d'operateur, metadonnees, droits d'acces, groupes et
// jeux de cles), le numero dans la liste des fabrics (g/fidx) et le maillon
// de la liste chainee des groupes (g/gfl, puis f/<x>/g de chaque fabric).
// Les reprises de session (f/<n>/s/<noeud>, g/s/<id>) sont rangees sous un
// hash (cle de plus de 15 caracteres) : la classe du SDK les retrouve par g/sri.

#define KVS_NS          "CHIP_KVS"
#define KVS_TLV_MAX     128
#define KVS_FABRIC_KEYS 64

static const chip::TLV::Tag kGflFirst = chip::TLV::ContextTag(1);   // g/gfl : premier fabric
static const chip::TLV::Tag kGflCount = chip::TLV::ContextTag(2);   // g/gfl : nombre de fabrics
static const chip::TLV::Tag kFgNext   = chip::TLV::ContextTag(7);   // f/<n>/g : fabric suivant
static const chip::TLV::Tag kFidxList = chip::TLV::ContextTag(1);   // g/fidx : numeros des fabrics

/** Entier non signe d'etiquette tag dans la structure TLV de la cle key. */
static bool kvs_get_uint(nvs_handle_t h, const char *key, chip::TLV::Tag tag, uint16_t *out)
{
    uint8_t buf[KVS_TLV_MAX];
    size_t len = sizeof(buf);
    if (nvs_get_blob(h, key, buf, &len) != ESP_OK) return false;
    chip::TLV::TLVReader r;
    r.Init(buf, len);
    chip::TLV::TLVType outer;
    if (r.Next(chip::TLV::kTLVType_Structure, chip::TLV::AnonymousTag()) != CHIP_NO_ERROR ||
        r.EnterContainer(outer) != CHIP_NO_ERROR) return false;
    while (r.Next() == CHIP_NO_ERROR) {
        if (r.GetTag() == tag) return r.Get(*out) == CHIP_NO_ERROR;
    }
    return false;
}

/**
 * Recopie la structure TLV de la cle key en changeant des entiers (tags[i]
 * -> vals[i]) et en retirant drop du tableau d'etiquette array_tag.
 */
static esp_err_t kvs_patch(nvs_handle_t h, const char *key, const chip::TLV::Tag *tags, const uint16_t *vals,
                           int n, const chip::TLV::Tag *array_tag, uint8_t drop)
{
    uint8_t in[KVS_TLV_MAX], out[KVS_TLV_MAX];
    size_t il = sizeof(in);
    if (nvs_get_blob(h, key, in, &il) != ESP_OK) return ESP_ERR_NOT_FOUND;
    chip::TLV::TLVReader r;
    chip::TLV::TLVWriter w;
    r.Init(in, il);
    w.Init(out, sizeof(out));
    chip::TLV::TLVType ro, wo;
    if (r.Next(chip::TLV::kTLVType_Structure, chip::TLV::AnonymousTag()) != CHIP_NO_ERROR ||
        r.EnterContainer(ro) != CHIP_NO_ERROR ||
        w.StartContainer(chip::TLV::AnonymousTag(), chip::TLV::kTLVType_Structure, wo) != CHIP_NO_ERROR)
        return ESP_FAIL;
    CHIP_ERROR err;
    while ((err = r.Next()) == CHIP_NO_ERROR) {
        const chip::TLV::Tag tag = r.GetTag();
        int k = 0;
        while (k < n && tags[k] != tag) k++;
        if (k < n) {
            err = w.Put(tag, vals[k]);
        } else if (array_tag && tag == *array_tag && r.GetType() == chip::TLV::kTLVType_Array) {
            chip::TLV::TLVType ra, wa;
            if (r.EnterContainer(ra) != CHIP_NO_ERROR || w.StartContainer(tag, chip::TLV::kTLVType_Array, wa) != CHIP_NO_ERROR)
                return ESP_FAIL;
            while ((err = r.Next()) == CHIP_NO_ERROR) {
                uint8_t v;
                if (r.Get(v) == CHIP_NO_ERROR && v == drop) continue;
                if (w.CopyElement(r) != CHIP_NO_ERROR) return ESP_FAIL;
            }
            if (err != CHIP_END_OF_TLV || r.ExitContainer(ra) != CHIP_NO_ERROR || w.EndContainer(wa) != CHIP_NO_ERROR)
                return ESP_FAIL;
            err = CHIP_NO_ERROR;
        } else {
            err = w.CopyElement(r);
        }
        if (err != CHIP_NO_ERROR) return ESP_FAIL;
    }
    if (err != CHIP_END_OF_TLV || r.ExitContainer(ro) != CHIP_NO_ERROR ||
        w.EndContainer(wo) != CHIP_NO_ERROR || w.Finalize() != CHIP_NO_ERROR)
        return ESP_FAIL;
    return nvs_set_blob(h, key, out, w.GetLengthWritten());
}

/** Retire index de la liste chainee des groupes (GroupDataProviderImpl). */
static esp_err_t kvs_unlink_group_fabric(nvs_handle_t h, uint8_t index, uint16_t next_of_index)
{
    uint16_t first = 0, count = 0;
    if (!kvs_get_uint(h, "g/gfl", kGflFirst, &first) || !kvs_get_uint(h, "g/gfl", kGflCount, &count))
        return ESP_ERR_NOT_FOUND;
    if (count == 0) return ESP_ERR_NOT_FOUND;
    uint16_t new_count = (uint16_t)(count - 1);
    if (first == index) {
        const chip::TLV::Tag t[2] = { kGflFirst, kGflCount };
        const uint16_t v[2] = { next_of_index, new_count };
        return kvs_patch(h, "g/gfl", t, v, 2, NULL, 0);
    }
    uint16_t cur = first;
    for (uint16_t i = 0; i < count; i++) {
        char key[16];
        snprintf(key, sizeof(key), "f/%x/g", (unsigned)cur);
        uint16_t nx = 0;
        if (!kvs_get_uint(h, key, kFgNext, &nx)) return ESP_ERR_NOT_FOUND;
        if (nx == index) {
            esp_err_t e = kvs_patch(h, key, &kFgNext, &next_of_index, 1, NULL, 0);
            if (e != ESP_OK) return e;
            return kvs_patch(h, "g/gfl", &kGflCount, &new_count, 1, NULL, 0);
        }
        cur = nx;
    }
    return ESP_ERR_NOT_FOUND;
}

/** Nombre de cles dans CHIP_KVS. */
static int kvs_key_count(void)
{
    int n = 0;
    nvs_iterator_t it = NULL;
    esp_err_t res = nvs_entry_find(NVS_DEFAULT_PART_NAME, KVS_NS, NVS_TYPE_ANY, &it);
    while (res == ESP_OK) {
        n++;
        res = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    return n;
}

/** Efface les reprises de session de index et les retire de g/sri ; rend le nombre de cles effacees. */
static int kvs_erase_sessions(uint8_t index)
{
    // N'utilise que la NVS : la pile Matter n'a pas besoin d'etre demarree
    chip::KvsPersistentStorageDelegate kvs;
    chip::SimpleSessionResumptionStorage sessions;
    if (kvs.Init(&chip::DeviceLayer::PersistedStorage::KeyValueStoreMgr()) != CHIP_NO_ERROR ||
        sessions.Init(&kvs) != CHIP_NO_ERROR) return 0;
    int before = kvs_key_count();
    CHIP_ERROR err = sessions.DeleteAll(index);
    if (err != CHIP_NO_ERROR)
        ESP_LOGW(TAG, "Reprises de session du controleur %u : effacement incomplet (%" CHIP_ERROR_FORMAT ")",
                 (unsigned)index, err.Format());
    int n = before - kvs_key_count();
    return n > 0 ? n : 0;
}

esp_err_t matter_bridge_remove_fabric_offline(uint8_t index, int *erased)
{
    if (erased) *erased = 0;
    if (s_matter_started) return ESP_ERR_INVALID_STATE;     // pile active : matter_bridge_remove_fabric()
    if (!chip::IsValidFabricIndex(index)) return ESP_ERR_NOT_FOUND;

    char prefix[8];
    int plen = snprintf(prefix, sizeof(prefix), "f/%x/", (unsigned)index);
    char (*keys)[NVS_KEY_NAME_MAX_SIZE] = (char (*)[NVS_KEY_NAME_MAX_SIZE])calloc(KVS_FABRIC_KEYS, NVS_KEY_NAME_MAX_SIZE);
    if (!keys) return ESP_ERR_NO_MEM;
    int nk = 0;
    nvs_iterator_t it = NULL;
    esp_err_t res = nvs_entry_find(NVS_DEFAULT_PART_NAME, KVS_NS, NVS_TYPE_ANY, &it);
    while (res == ESP_OK && nk < KVS_FABRIC_KEYS) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (!strncmp(info.key, prefix, plen)) strlcpy(keys[nk++], info.key, NVS_KEY_NAME_MAX_SIZE);
        res = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);

    nvs_handle_t h;
    if (nvs_open(KVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        free(keys);
        return ESP_FAIL;
    }
    // Le maillon suivant des groupes est lu avant d'effacer f/<n>/g
    char gkey[16];
    snprintf(gkey, sizeof(gkey), "f/%x/g", (unsigned)index);
    uint16_t next_of_index = 0;
    bool in_groups = kvs_get_uint(h, gkey, kFgNext, &next_of_index);

    // Effacement d'abord : la NVS pleine retrouve de la place pour reecrire
    // les listes. Un numero reste dans g/fidx sans ses cles est ignore par
    // FabricTable au demarrage.
    for (int i = 0; i < nk; i++) {
        if (nvs_erase_key(h, keys[i]) == ESP_OK && erased) (*erased)++;
    }
    free(keys);

    esp_err_t e = kvs_patch(h, "g/fidx", NULL, NULL, 0, &kFidxList, index);
    if (e != ESP_OK) ESP_LOGW(TAG, "g/fidx non mis a jour (%s)", esp_err_to_name(e));
    if (in_groups) {
        esp_err_t g = kvs_unlink_group_fabric(h, index, next_of_index);
        if (g != ESP_OK) ESP_LOGW(TAG, "g/gfl non mis a jour (%s)", esp_err_to_name(g));
    }
    nvs_commit(h);
    nvs_close(h);
    int ns = kvs_erase_sessions(index);
    if (erased) *erased += ns;
    ESP_LOGW(TAG, "Controleur %u retire de la NVS, Matter arrete (%d cles)", (unsigned)index, erased ? *erased : -1);
    if (nk == 0) return ESP_ERR_NOT_FOUND;
    return e == ESP_OK || e == ESP_ERR_NOT_FOUND ? ESP_OK : e;
}

esp_err_t matter_bridge_open_commissioning_window(uint16_t seconds)
{
    if (!s_matter_started) return ESP_ERR_INVALID_STATE;
    if (seconds < 180) seconds = 180;               // bornes de la specification Matter
    if (seconds > 900) seconds = 900;
    bool held;
    if (!stack_lock(&held)) return ESP_ERR_TIMEOUT;
    chip::CommissioningWindowManager &cwm = chip::Server::GetInstance().GetCommissioningWindowManager();
    CHIP_ERROR err = CHIP_NO_ERROR;
    bool no_room = false;
    if (!cwm.IsCommissioningWindowOpen()) {
        no_room = !room_for_fabric_locked();
        if (!no_room) err = cwm.OpenBasicCommissioningWindow(chip::System::Clock::Seconds16(seconds));
    }
    stack_unlock(held);
    if (no_room) {
        ESP_LOGW(TAG, "Fenetre d'appairage refusee : plus de place pour un controleur");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Fenetre d'appairage ouverte %u s (%" CHIP_ERROR_FORMAT ")", seconds, err.Format());
    return err == CHIP_NO_ERROR ? ESP_OK : ESP_FAIL;
}

bool matter_bridge_commissioning_window_open(void)
{
    if (!s_matter_started) return false;
    bool held;
    if (!stack_lock(&held)) return false;
    bool open = chip::Server::GetInstance().GetCommissioningWindowManager().IsCommissioningWindowOpen();
    stack_unlock(held);
    return open;
}

esp_err_t matter_bridge_erase_storage(void)
{
    // Espaces de la pile CHIP (ESP32Config, KeyValueStoreManagerImpl) et
    // d'esp-matter ; chip-factory (donnees d'usine) et lx_matter (code
    // d'appairage de la passerelle) sont gardes.
    static const char *const ns[] = { "chip-config", "chip-counters", "CHIP_KVS", "esp_matter_kvs" };
    esp_err_t ret = ESP_OK;
    for (size_t i = 0; i < sizeof(ns) / sizeof(ns[0]); i++) {
        nvs_handle_t h;
        esp_err_t e = nvs_open(ns[i], NVS_READWRITE, &h);
        if (e == ESP_ERR_NVS_NOT_FOUND) continue;          // espace jamais cree
        if (e == ESP_OK) {
            e = nvs_erase_all(h);
            if (e == ESP_OK) e = nvs_commit(h);
            nvs_close(h);
        }
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "Effacement NVS %s : %s", ns[i], esp_err_to_name(e));
            ret = e;
        }
    }
    ESP_LOGW(TAG, "Donnees Matter effacees de la NVS");
    return ret;
}

esp_err_t matter_bridge_factory_reset(void)
{
    ESP_LOGW(TAG, "Factory reset requested");
    esp_matter::factory_reset();
    return ESP_OK;
}

ElecPowerDelegate* matter_bridge_get_elec_delegate(int endpoint_id)
{
    for (int i = 0; i < s_elec_delegate_count; i++) {
        if (s_elec_delegate_ep_ids[i] == endpoint_id) {
            return s_elec_delegates[i];
        }
    }
    return nullptr;
}

WaterHeaterManagementDelegate* matter_bridge_get_wh_mgmt_delegate(int endpoint_id)
{
    for (int i = 0; i < s_wh_mgmt_delegate_count; i++) {
        if (s_wh_mgmt_delegate_ep_ids[i] == endpoint_id) return s_wh_mgmt_delegates[i];
    }
    return nullptr;
}

WaterHeaterModeDelegate* matter_bridge_get_wh_mode_delegate(int endpoint_id)
{
    for (int i = 0; i < s_wh_mode_delegate_count; i++) {
        if (s_wh_mode_delegate_ep_ids[i] == endpoint_id) return s_wh_mode_delegates[i];
    }
    return nullptr;
}

esp_err_t matter_bridge_wh_push_state(int endpoint_id, bool heat_demand, bool boost_active,
                                      uint8_t current_mode)
{
    WaterHeaterManagementDelegate *mgmt = matter_bridge_get_wh_mgmt_delegate(endpoint_id);
    if (!mgmt) return ESP_ERR_NOT_FOUND;

    bool held = false;
    if (s_matter_started && !stack_lock(&held)) return ESP_FAIL;

    mgmt->SetHeatDemand(heat_demand);
    mgmt->SetBoostActive(boost_active);

    // UpdateCurrentMode() est sur l'Instance (creee par
    // WaterHeaterModeDelegateInitCB), pas sur le delegate : seul le registre
    // global des instances Mode Base (tous clusters derives confondus) permet
    // de la retrouver a partir de l'endpoint.
    for (auto &inst : ModeBase::GetModeBaseInstanceList()) {
        if (inst.GetEndpointId() == (chip::EndpointId)endpoint_id) {
            inst.UpdateCurrentMode(current_mode);
            break;
        }
    }

    stack_unlock(held);
    return ESP_OK;
}

// ============================================================================
// Recupere les donnees energy du premier ZLinky/energy meter trouve
// Expose via C linkage pour que web_api.cpp puisse l'appeler sans inclure
// les headers Matter SDK
// ============================================================================

esp_err_t matter_bridge_get_energy_data(matter_energy_data_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));

    // Chercher le premier device de type ENERGY_METER
    int count = zigate_devices_count();
    for (int i = 0; i < count; i++) {
        zigate_device_t *dev = zigate_devices_get(i);
        if (!dev) continue;
        const bridge_device_mapping_t *map = matter_device_manager_get_mapping_by_ieee(dev->ieee_addr);
        if (!map || map->device_type != MATTER_DEV_ENERGY_METER) continue;

        ElecPowerDelegate *elec = matter_bridge_get_elec_delegate(map->matter_endpoint);
        if (!elec) continue;

        // Les valeurs sont ecrites par la tache ZiGate sous le verrou de la
        // pile : les lire sous ce meme verrou (appel depuis la tache HTTP).
        bool held = false;
        if (s_matter_started && !stack_lock(&held)) return ESP_FAIL;

        out->valid = true;

        auto active = elec->GetActivePower();
        if (!active.IsNull()) {
            out->has_active_power = true;
            out->active_power = (int32_t)(active.Value() / 1000);  // mW -> W
        }

        auto apparent = elec->GetApparentPower();
        if (!apparent.IsNull()) {
            out->has_apparent_power = true;
            out->apparent_power = (int32_t)(apparent.Value() / 1000);  // mVA -> VA
        }

        auto voltage = elec->GetRMSVoltage();
        if (!voltage.IsNull()) {
            out->has_rms_voltage = true;
            out->rms_voltage = (int32_t)(voltage.Value() / 1000);  // mV -> V
        }

        auto current = elec->GetRMSCurrent();
        if (!current.IsNull()) {
            out->has_rms_current = true;
            out->rms_current = (int32_t)(current.Value());  // already in mA
        }

        stack_unlock(held);
        return ESP_OK;
    }

    return ESP_ERR_NOT_FOUND;
}
