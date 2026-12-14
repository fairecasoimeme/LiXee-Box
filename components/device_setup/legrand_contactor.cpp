// ============================================================================
// Contacteur Legrand 412171 - voir legrand_contactor.h
// ============================================================================

#include "legrand_contactor.h"
#include "zigate_devices.h"
#include "device_data.h"
#include "poll_engine.h"

#include "esp_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "LEGRAND";

#define LG_MFR          0x1021
#define LG_CL_MODE      0xFC01
#define LG_CL_AUTO      0xFC41
#define LG_MODE_SWITCH  3
#define LG_MODE_AUTO    4
#define LG_VERIFY_MS    3000

static const zigate_device_t *contactor(uint16_t sa)
{
    const zigate_device_t *d = zigate_devices_find_by_short(sa);
    if (!d || !strstr(d->model, "Contactor")) return NULL;
    // Le contacteur sec 412173 a aussi FC01, pas la commande FC41
    for (int i = 0; i < d->in_cluster_count && i < ZIGATE_MAX_CLUSTERS; i++)
        if (d->in_clusters[i] == LG_CL_AUTO) return d;
    return NULL;
}

/** Dernier mode connu, -1 s'il n'a jamais ete lu. */
static int known_mode(uint64_t ieee)
{
    char v[DEVDATA_VALUE_LEN];
    if (device_data_get_value(ieee, LG_CL_MODE, 0, v, sizeof(v)) != ESP_OK || !v[0]) return -1;
    return (int)strtol(v, NULL, 16);
}

static void prepare(uint16_t sa, uint8_t ep, uint16_t cluster)
{
    const zigate_device_t *d = contactor(sa);
    if (!d) return;
    const int want = cluster == LG_CL_AUTO ? LG_MODE_AUTO : LG_MODE_SWITCH;
    const uint64_t ieee = d->ieee_addr;         // copie : le tableau peut bouger
    if (known_mode(ieee) != want) {
        const uint8_t val[2] = { 0x00, (uint8_t)want };
        if (zigate_write_attribute_mfr(sa, ep, LG_CL_MODE, 0x0000, 0x09, val, sizeof(val), LG_MFR) != ESP_OK) return;
        ESP_LOGI(TAG, "0x%04X : mode %s", sa, want == LG_MODE_AUTO ? "heures creuses" : "commande");
        // Retenu tout de suite (commande suivante, sens des rapports), puis
        // relu : une ecriture perdue est rattrapee a la commande d'apres
        char v[8];
        snprintf(v, sizeof(v), "%04X", want);
        device_data_set_value_typed(ieee, LG_CL_MODE, 0, v, 0x09);
        poll_engine_read_later(ieee, LG_CL_MODE, 0, LG_VERIFY_MS);
    }
    if (want == LG_MODE_AUTO) {
        poll_engine_read_later(ieee, LG_CL_AUTO, 0, LG_VERIFY_MS);
        poll_engine_read_later(ieee, LG_CL_AUTO, 1, LG_VERIFY_MS);
    } else {
        poll_engine_read_later(ieee, 0x0006, 0, LG_VERIFY_MS);
    }
}

void legrand_contactor_init(void)
{
    zigate_set_command_prepare(prepare);
}

bool legrand_contactor_real_onoff(const zigate_attribute_report_t *report, zigate_attribute_report_t *out)
{
    const bool onoff = report->cluster_id == 0x0006 && report->attr_id == 0x0000;
    const bool output = report->cluster_id == LG_CL_AUTO && report->attr_id == 0x0001;
    if ((!onoff && !output) || report->data_len < 1) return false;
    const zigate_device_t *d = contactor(report->short_addr);
    if (!d || known_mode(d->ieee_addr) != LG_MODE_AUTO) return false;
    uint8_t on;
    if (output) {
        on = report->data[report->data_len - 1] ? 1 : 0;
    } else {
        char v[DEVDATA_VALUE_LEN];
        if (device_data_get_value(d->ieee_addr, LG_CL_AUTO, 1, v, sizeof(v)) != ESP_OK || !v[0]) return false;
        on = strtol(v, NULL, 16) ? 1 : 0;
    }
    const uint16_t sa = report->short_addr;     // 'out' peut etre 'report'
    const uint8_t ep = report->endpoint;
    memset(out, 0, sizeof(*out));
    out->short_addr = sa;
    out->endpoint = ep;
    out->cluster_id = 0x0006;
    out->attr_id = 0x0000;
    out->attr_type = 0x10;
    out->data[0] = on;
    out->data_len = 1;
    return true;
}
