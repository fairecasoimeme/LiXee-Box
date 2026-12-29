// Contact sec du Linky, voir linky_contact.h
#include "linky_contact.h"
#include "linky_contact_parse.h"
#include "poll_engine.h"
#include "ntp_sync.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#include <stdio.h>
#include <time.h>

static const char *TAG = "linky_contact";

#define LC_FILE    "/littlefs/hst/contact.bin"
#define LC_TMP     "/littlefs/hst/tmpContact.bin"
#define LC_MAGIC   0x3143434Cu       // "LCC1"

typedef struct {
    uint32_t            date;        // AAAAMMJJ local, 0 : vide
    linky_contact_day_t day;
} lc_slot_t;

typedef struct {
    uint32_t  magic;
    uint64_t  ieee;
    lc_slot_t slot[2];               // aujourd'hui et demain
} lc_store_t;

static lc_store_t   s_lc;
static bool         s_dirty;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t local_date(int add_days, int *minute)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (minute) *minute = t.tm_hour * 60 + t.tm_min;
    if (add_days) {
        t.tm_mday += add_days;
        t.tm_hour = 12;              // loin des changements d'heure
        t.tm_isdst = -1;
        mktime(&t);
    }
    return (uint32_t)((t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday);
}

// Le compteur change de profil a la premiere trame apres 00:00 : autour de
// minuit, on ne sait pas quel jour decrit la valeur recue.
static bool near_midnight(int minute) { return minute < 10 || minute >= 1430; }

void linky_contact_init(void)
{
    FILE *f = fopen(LC_FILE, "rb");
    if (!f) return;
    lc_store_t st;
    bool ok = fread(&st, 1, sizeof(st), f) == sizeof(st) && st.magic == LC_MAGIC;
    fclose(f);
    for (int i = 0; ok && i < 2; i++) {
        int n = st.slot[i].day.count;
        if (st.slot[i].date && (n < 1 || n > LINKY_CONTACT_MAX)) ok = false;
    }
    if (!ok) { ESP_LOGW(TAG, "%s illisible", LC_FILE); return; }
    portENTER_CRITICAL(&s_mux);
    s_lc = st;
    portEXIT_CRITICAL(&s_mux);
}

void linky_contact_on_profile(uint64_t ieee, const uint8_t *data, size_t len)
{
    if (!ieee || !data || !ntp_sync_is_synced()) return;
    int minute;
    uint32_t today = local_date(0, &minute);
    if (near_midnight(minute)) return;
    uint32_t tomorrow = local_date(1, NULL);
    linky_contact_day_t day;
    if (!linky_contact_parse(data, len, &day)) {
        ESP_LOGW(TAG, "PJOURF+1 incomplet ou sans pilotage du contact : '%.*s'", (int)len, (const char *)data);
        return;
    }
    bool changed = false;
    portENTER_CRITICAL(&s_mux);
    if (s_lc.magic != LC_MAGIC || s_lc.ieee != ieee) {
        memset(&s_lc, 0, sizeof(s_lc));
        s_lc.magic = LC_MAGIC;
        s_lc.ieee = ieee;
    }
    lc_slot_t *s = s_lc.slot[0].date == today ? &s_lc.slot[1] : &s_lc.slot[0];
    if (s->date != tomorrow || memcmp(&s->day, &day, sizeof(day)) != 0) {
        s->date = tomorrow;
        s->day = day;
        s_dirty = changed = true;
    }
    portEXIT_CRITICAL(&s_mux);
    if (changed) ESP_LOGI(TAG, "Profil du %u recu, %d manoeuvre(s)", (unsigned)tomorrow, (int)day.count);
}

bool linky_contact_today(uint64_t zlinky, linky_contact_day_t *out)
{
    if (!zlinky || !out || !ntp_sync_is_synced()) return false;
    uint32_t today = local_date(0, NULL);
    bool found = false;
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < 2 && s_lc.ieee == zlinky; i++) {
        if (s_lc.slot[i].date != today) continue;
        *out = s_lc.slot[i].day;
        found = true;
    }
    portEXIT_CRITICAL(&s_mux);
    return found;
}

static void save_if_dirty(void)
{
    lc_store_t st;
    portENTER_CRITICAL(&s_mux);
    bool dirty = s_dirty;
    s_dirty = false;
    st = s_lc;
    portEXIT_CRITICAL(&s_mux);
    if (!dirty) return;
    FILE *f = fopen(LC_TMP, "wb");
    bool ok = f && fwrite(&st, 1, sizeof(st), f) == sizeof(st);
    if (f && fclose(f) != 0) ok = false;
    if (ok) {
        remove(LC_FILE);
        ok = rename(LC_TMP, LC_FILE) == 0;
    }
    if (!ok) {
        ESP_LOGE(TAG, "Ecriture de %s impossible", LC_FILE);
        portENTER_CRITICAL(&s_mux);
        s_dirty = true;                       // nouvel essai a la minute suivante
        portEXIT_CRITICAL(&s_mux);
    }
}

void linky_contact_minute_tick(uint64_t zlinky)
{
    static int      wait_min;                 // minutes avant la prochaine lecture
    static int      tries;
    static uint32_t asked_for;
    save_if_dirty();
    if (!zlinky || !ntp_sync_is_synced()) return;
    int minute;
    local_date(0, &minute);
    if (near_midnight(minute)) return;
    uint32_t tomorrow = local_date(1, NULL);
    if (tomorrow != asked_for) { asked_for = tomorrow; tries = 0; wait_min = 0; }
    if (wait_min > 0) { wait_min--; return; }

    portENTER_CRITICAL(&s_mux);
    bool have = s_lc.ieee == zlinky &&
                (s_lc.slot[0].date == tomorrow || s_lc.slot[1].date == tomorrow);
    portEXIT_CRITICAL(&s_mux);
    // Profil connu : relu de temps en temps, le fournisseur peut le changer
    if (have) wait_min = 180;
    else if (tries < 5) { wait_min = 5; tries++; }
    else wait_min = 60;
    poll_engine_read_later(zlinky, 0xFF66, 0x0227, 1000);
}
