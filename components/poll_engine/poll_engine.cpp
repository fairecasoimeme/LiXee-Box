// ============================================================================
// Poll Engine - Interrogation periodique des attributs Zigbee
//
// Port de ScanDeviceToPoll() + scanCallback() Arduino vers ESP-IDF.
// Tache FreeRTOS periodique qui parcourt les poll lists de chaque device
// et envoie des zigate_read_attribute quand l'intervalle est ecoule.
// ============================================================================

#include "poll_engine.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "device_data.h"
#include "zigate_driver.h"
#include "zigate_devices.h"

static const char *TAG = "POLL_ENG";

// ============================================================================
// Etat interne
// ============================================================================

static TaskHandle_t s_poll_task = NULL;
static bool s_running = false;
static bool s_trigger_now = false;
static uint32_t s_interval_ms = POLL_ENGINE_DEFAULT_INTERVAL_MS;
static bool s_initialized = false;

// ============================================================================
// Helpers
// ============================================================================

/**
 * Retourne le timestamp courant en millisecondes (monotonic).
 * Utilise esp_timer_get_time() (microsecondes) / 1000.
 */
static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

// ============================================================================
// Lectures ponctuelles (poll_engine_read_later)
// ============================================================================

#define POLL_ONESHOT_MAX 4

typedef struct {
    bool     used;
    uint64_t ieee;
    uint16_t cluster;
    uint16_t attr;
    uint32_t due_ms;
} oneshot_t;

static oneshot_t s_oneshot[POLL_ONESHOT_MAX];
static portMUX_TYPE s_oneshot_mux = portMUX_INITIALIZER_UNLOCKED;

/** Code fabricant de l'attribut : poll list, sinon etat du template. */
static uint16_t mfr_code_for(const device_data_t *dd, uint16_t cluster, uint16_t attr)
{
    for (int i = 0; i < dd->poll_count; i++)
        if (dd->poll_list[i].cluster_id == cluster && dd->poll_list[i].attr_id == attr)
            return dd->poll_list[i].manufacturer_code;
    if (dd->tmpl && dd->tmpl->loaded) {
        for (int i = 0; i < dd->tmpl->state_count; i++)
            if (dd->tmpl->states[i].cluster == cluster && dd->tmpl->states[i].attribute == attr)
                return dd->tmpl->states[i].manufacturer_code;
    }
    return 0;
}

esp_err_t poll_engine_read_later(uint64_t ieee_addr, uint16_t cluster, uint16_t attribute,
                                 uint32_t delay_ms)
{
    if (!s_running) return ESP_ERR_INVALID_STATE;
    uint32_t due = now_ms() + delay_ms;
    esp_err_t ret = ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&s_oneshot_mux);
    int slot = -1;
    for (int i = 0; i < POLL_ONESHOT_MAX; i++) {
        oneshot_t *o = &s_oneshot[i];
        if (o->used && o->ieee == ieee_addr && o->cluster == cluster && o->attr == attribute) { slot = i; break; }
        if (!o->used && slot < 0) slot = i;
    }
    if (slot >= 0) {
        s_oneshot[slot] = (oneshot_t){ true, ieee_addr, cluster, attribute, due };
        ret = ESP_OK;
    }
    portEXIT_CRITICAL(&s_oneshot_mux);
    return ret;
}

/** Envoie les lectures ponctuelles echues (tache du poll engine). */
static void run_oneshots(void)
{
    uint32_t now = now_ms();
    for (int i = 0; i < POLL_ONESHOT_MAX; i++) {
        oneshot_t o;
        portENTER_CRITICAL(&s_oneshot_mux);
        o = s_oneshot[i];
        bool due = o.used && (int32_t)(now - o.due_ms) >= 0;
        if (due) s_oneshot[i].used = false;
        portEXIT_CRITICAL(&s_oneshot_mux);
        if (!due) continue;

        zigate_device_t *zdev = zigate_devices_find_by_ieee(o.ieee);
        device_data_t *dd = device_data_find(o.ieee);
        if (!zdev || !zdev->active || !dd) continue;
        uint8_t kep = 0;
        uint16_t attr = device_data_resolve_key(o.ieee, o.cluster, o.attr, &kep);
        uint8_t ep = kep ? kep : zigate_device_cluster_ep(zdev, o.cluster);
        uint16_t mfr = mfr_code_for(dd, o.cluster, o.attr);
        esp_err_t ret = mfr ? zigate_read_attribute_mfr(zdev->short_addr, ep, o.cluster, attr, mfr)
                            : zigate_read_attribute(zdev->short_addr, ep, o.cluster, attr);
        ESP_LOGI(TAG, "Lecture ponctuelle 0x%016llX %04X/%04X : %s", (unsigned long long)o.ieee,
                 o.cluster, o.attr, esp_err_to_name(ret));
    }
}

/**
 * Scan un device: parcourt sa poll list et envoie les read_attribute
 * dont l'intervalle est depasse.
 * @return Nombre de requetes envoyees pour ce device
 */
static int scan_device(device_data_t *dd)
{
    if (!dd || dd->poll_count == 0) return 0;

    // Trouver le device zigbee correspondant (pour short_addr + endpoint)
    zigate_device_t *zdev = zigate_devices_find_by_ieee(dd->ieee_addr);
    if (!zdev || !zdev->active) {
        return 0;
    }

    uint32_t current_time = now_ms();
    int sent = 0;

    for (int i = 0; i < dd->poll_count; i++) {
        devdata_poll_item_t *pi = &dd->poll_list[i];

        // Verifier si l'intervalle est ecoule
        // Cas special: last_poll == 0 → premier poll, envoyer immediatement
        if (pi->last_poll != 0) {
            uint32_t elapsed = current_time - pi->last_poll;
            if (elapsed < pi->interval_ms) {
                continue;
            }
        }

        // Envoyer la requete de lecture
        ESP_LOGD(TAG, "Poll 0x%016llX: cluster=0x%04X attr=0x%04X mfr=0x%04X",
                 (unsigned long long)dd->ieee_addr,
                 pi->cluster_id, pi->attr_id, pi->manufacturer_code);

        // Ligne propre a un endpoint : attribut reel lu sur cet endpoint
        uint8_t kep = 0;
        uint16_t attr = device_data_resolve_key(dd->ieee_addr, pi->cluster_id, pi->attr_id, &kep);
        uint8_t ep = kep ? kep : zigate_device_cluster_ep(zdev, pi->cluster_id);
        esp_err_t ret;
        if (pi->manufacturer_code != 0) {
            ret = zigate_read_attribute_mfr(zdev->short_addr, ep,
                                             pi->cluster_id, attr,
                                             pi->manufacturer_code);
        } else {
            ret = zigate_read_attribute(zdev->short_addr, ep,
                                         pi->cluster_id, attr);
        }

        if (ret == ESP_OK) {
            // Mettre a jour le timestamp de dernier poll
            pi->last_poll = current_time;
            sent++;

            // Delai entre les requetes pour ne pas saturer le bus Zigbee
            if (POLL_ENGINE_INTER_REQUEST_DELAY_MS > 0) {
                vTaskDelay(pdMS_TO_TICKS(POLL_ENGINE_INTER_REQUEST_DELAY_MS));
            }
        } else {
            ESP_LOGW(TAG, "Failed to send read_attribute: %s", esp_err_to_name(ret));
        }
    }

    return sent;
}

/**
 * Parcourt tous les devices et execute leur scan.
 * Equivalent de ScanDeviceToPoll() Arduino.
 */
static void scan_all_devices(void)
{
    int total_sent = 0;
    int device_count = device_data_count();

    for (int i = 0; i < device_count; i++) {
        device_data_t *dd = device_data_get_by_index(i);
        if (!dd) continue;

        int sent = scan_device(dd);
        total_sent += sent;
    }

    if (total_sent > 0) {
        ESP_LOGI(TAG, "Poll cycle: sent %d read requests across %d devices",
                 total_sent, device_count);
    }
}

/**
 * Charge la poll list d'un device depuis son template.
 * Les items "poll" du template sont convertis en poll_items dans device_data.
 *
 * Format Arduino du template poll:
 *   "poll": [
 *     { "cluster": "0x0702", "attribut": 0, "poll": 60000, "manufacturerCode": 0 },
 *     ...
 *   ]
 *
 * Le "poll" est deja en ms dans la version ESP-IDF (converti depuis cycles*60000 Arduino).
 * Mais dans les templates originaux, "poll" peut etre en nombre de cycles (1 = 60s).
 * On detecte: si poll < 1000, c'est en cycles (on multiplie par 60000).
 */
/** Cluster ecrit en decimal puis relu en hexadecimal, tronque a 16 bits ("1794" -> 0x1794, "65382" -> 0x5382). */
static uint16_t decimal_read_as_hex(uint16_t cluster)
{
    char s[8];
    snprintf(s, sizeof(s), "%u", (unsigned)cluster);
    return (uint16_t)strtoul(s, NULL, 16);
}

/**
 * Repare une poll list abimee par un ancien firmware : le cluster d'un
 * fichier Arduino ("1794" pour 0x0702) avait ete relu en hexadecimal puis
 * reenregistre ("0x1794"). La lecture des fichiers est corrigee, mais ces
 * entrees, gardees telles quelles, lisaient chaque cycle des clusters
 * inexistants (ZLinky : 0x5382, 0x2820, 0x1794, 0x2817) et les vrais
 * attributs (0B01, 0702/0020, FF66...) n'etaient plus relus.
 * Seule une entree dont le cluster est absent du template et qui correspond
 * exactement a un cluster du template ainsi deforme est reparee, ou retiree
 * si la bonne lecture existe deja. Renvoie le nombre d'entrees touchees.
 */
static int repair_decimal_clusters(device_data_t *dd)
{
    const devdata_template_t *tmpl = dd->tmpl;
    int fixed = 0;
    for (int k = 0; k < dd->poll_count; ) {
        devdata_poll_item_t *pi = &dd->poll_list[k];
        bool in_tmpl = false;
        uint16_t good = 0;
        for (int i = 0; i < tmpl->state_count && !in_tmpl; i++) {
            uint16_t c = tmpl->states[i].cluster;
            if (c == pi->cluster_id) in_tmpl = true;
            else if (!good && c != decimal_read_as_hex(c) && decimal_read_as_hex(c) == pi->cluster_id) good = c;
        }
        if (in_tmpl || !good) { k++; continue; }
        bool dup = false;
        for (int j = 0; j < dd->poll_count && !dup; j++)
            dup = j != k && dd->poll_list[j].cluster_id == good && dd->poll_list[j].attr_id == pi->attr_id;
        ESP_LOGW(TAG, "Device 0x%016llX : lecture 0x%04X/0x%04X -> cluster 0x%04X%s",
                 (unsigned long long)dd->ieee_addr, pi->cluster_id, pi->attr_id, good, dup ? " (doublon retire)" : "");
        fixed++;
        if (dup) {
            memmove(pi, pi + 1, (size_t)(dd->poll_count - k - 1) * sizeof(*pi));
            dd->poll_count--;
        } else {
            pi->cluster_id = good;
            k++;
        }
    }
    return fixed;
}

/**
 * Retire les lectures de CCAIN / CCAIN-1 a leur ancien numero (FF66/0x020A et
 * 0x020B) : les templates d'avant la 3.5 se trompaient, le ZLinky n'a jamais
 * eu ces attributs (0x0210 et 0x0211) et les refusait a chaque cycle.
 */
static int drop_old_ccain(device_data_t *dd)
{
    const devdata_template_t *tmpl = dd->tmpl;
    int dropped = 0;
    for (int k = 0; k < dd->poll_count; ) {
        devdata_poll_item_t *pi = &dd->poll_list[k];
        bool old = pi->cluster_id == 0xFF66 && (pi->attr_id == 0x020A || pi->attr_id == 0x020B);
        for (int i = 0; i < tmpl->state_count && old; i++)
            if (tmpl->states[i].cluster == 0xFF66 && tmpl->states[i].attribute == pi->attr_id) old = false;
        if (!old) { k++; continue; }
        memmove(pi, pi + 1, (size_t)(dd->poll_count - k - 1) * sizeof(*pi));
        dd->poll_count--;
        dropped++;
    }
    return dropped;
}

static esp_err_t load_poll_list_from_template(device_data_t *dd)
{
    if (!dd || !dd->tmpl || !dd->tmpl->loaded) {
        return ESP_ERR_NOT_FOUND;
    }

    // Liste deja chargee (depuis le JSON, ou reprise d'une LiXee-Box
    // Arduino) : gardee telle quelle, mais completee des lectures du template
    // qui y manquent. Une liste reprise de la Box n'avait pas toujours celles
    // du template v3 : la puissance souscrite (0B01) n'etait alors jamais
    // relue apres un changement de contrat (issue #65).
    const bool merge = dd->poll_count > 0;
    const int repaired = merge ? repair_decimal_clusters(dd) + drop_old_ccain(dd) : 0;

    // Seuls les etats marques "poll" dans le template sont scrutes, a la
    // periode indiquee (en minutes, comme le cycle de 60 s de la passerelle
    // Arduino). L'ancienne version scrutait les 16 premiers etats quels qu'ils
    // soient : pour le ZLinky (59 etats), des attributs absents du mode du
    // compteur, et jamais ceux qui comptent.
    // Les mesures (index, puissance, tension, courant) ne sont PAS scrutees :
    // elles arrivent par le reporting configure depuis la section "report".
    const devdata_template_t *tmpl = dd->tmpl;
    int added = 0, skipped = 0;
    for (int i = 0; i < tmpl->state_count; i++) {
        const devdata_template_state_t *s = &tmpl->states[i];
        if (s->poll == 0) continue;
        if (merge) {
            bool present = false;
            for (int k = 0; k < dd->poll_count && !present; k++)
                present = dd->poll_list[k].cluster_id == s->cluster &&
                          dd->poll_list[k].attr_id == s->attribute;
            if (present) continue;   // intervalle existant conserve
        }

        uint32_t interval = (uint32_t)s->poll * 60000u;
        esp_err_t err = device_data_add_poll_item(dd->ieee_addr, s->cluster, s->attribute,
                                                  interval, s->manufacturer_code);
        if (err == ESP_OK) {
            added++;
        } else {
            skipped++;
        }
    }

    if (skipped > 0) {
        ESP_LOGW(TAG, "Device 0x%016llX : %d element(s) de poll non ajoutes (liste pleine ?)",
                 (unsigned long long)dd->ieee_addr, skipped);
    }
    if (!merge || added > 0) {
        ESP_LOGI(TAG, "Added %d poll items from template for device 0x%016llX",
                 added, (unsigned long long)dd->ieee_addr);
    }
    if (merge && (added > 0 || repaired > 0)) device_data_save(dd->ieee_addr);
    return ESP_OK;
}

// ============================================================================
// Tache FreeRTOS
// ============================================================================

static void poll_engine_task(void *arg)
{
    ESP_LOGI(TAG, "Poll engine task started (interval=%lu ms)", (unsigned long)s_interval_ms);

    // Delai initial pour laisser le reseau Zigbee se stabiliser
    vTaskDelay(pdMS_TO_TICKS(10000));

    // Charger les poll lists depuis les templates au premier demarrage
    poll_engine_reload_poll_lists();

    while (s_running) {
        // Attendre l'intervalle ou un trigger manuel
        // On decoupe l'attente en blocs de 1 seconde pour etre reactif
        uint32_t waited = 0;
        while (waited < s_interval_ms && s_running && !s_trigger_now) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            waited += 1000;
            run_oneshots();
        }

        if (!s_running) break;

        // Reset le trigger
        s_trigger_now = false;

        // Cycle de poll
        ESP_LOGD(TAG, "--- Poll cycle start ---");
        scan_all_devices();
        ESP_LOGD(TAG, "--- Poll cycle end ---");
    }

    ESP_LOGI(TAG, "Poll engine task stopped");
    s_poll_task = NULL;
    vTaskDelete(NULL);
}

// ============================================================================
// API publique
// ============================================================================

esp_err_t poll_engine_init(void)
{
    if (s_initialized) return ESP_OK;

    s_running = false;
    s_trigger_now = false;
    s_poll_task = NULL;
    s_interval_ms = POLL_ENGINE_DEFAULT_INTERVAL_MS;

    s_initialized = true;
    ESP_LOGI(TAG, "Poll engine initialized");
    return ESP_OK;
}

esp_err_t poll_engine_start(uint32_t interval_ms)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "Poll engine not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    if (s_running) {
        ESP_LOGW(TAG, "Poll engine already running");
        return ESP_OK;
    }

    s_interval_ms = (interval_ms > 0) ? interval_ms : POLL_ENGINE_DEFAULT_INTERVAL_MS;
    s_running = true;

    BaseType_t ret = xTaskCreate(
        poll_engine_task,
        "poll_engine",
        POLL_ENGINE_TASK_STACK_SIZE,
        NULL,
        POLL_ENGINE_TASK_PRIORITY,
        &s_poll_task
    );

    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create poll engine task");
        s_running = false;
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Poll engine started (interval=%lu ms)", (unsigned long)s_interval_ms);
    return ESP_OK;
}

esp_err_t poll_engine_stop(void)
{
    if (!s_running) {
        return ESP_OK;
    }

    s_running = false;
    // La tache se terminera a la prochaine iteration (max 1s de delai)
    ESP_LOGI(TAG, "Poll engine stop requested");
    return ESP_OK;
}

bool poll_engine_is_running(void)
{
    return s_running;
}

esp_err_t poll_engine_trigger_now(void)
{
    if (!s_running) {
        ESP_LOGW(TAG, "Poll engine not running, cannot trigger");
        return ESP_ERR_INVALID_STATE;
    }

    s_trigger_now = true;
    ESP_LOGI(TAG, "Manual poll trigger requested");
    return ESP_OK;
}

esp_err_t poll_engine_reload_poll_lists(void)
{
    int count = device_data_count();
    int loaded = 0;

    for (int i = 0; i < count; i++) {
        device_data_t *dd = device_data_get_by_index(i);
        if (!dd) continue;

        if (load_poll_list_from_template(dd) == ESP_OK) {
            loaded++;
        }
    }

    ESP_LOGI(TAG, "Reloaded poll lists: %d/%d devices processed", loaded, count);
    return ESP_OK;
}

esp_err_t poll_engine_load_device_poll_list(uint64_t ieee_addr)
{
    device_data_t *dd = device_data_find(ieee_addr);
    if (!dd) {
        ESP_LOGW(TAG, "Device 0x%016llX not found for poll list load",
                 (unsigned long long)ieee_addr);
        return ESP_ERR_NOT_FOUND;
    }

    return load_poll_list_from_template(dd);
}
