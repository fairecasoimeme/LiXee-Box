// ============================================================================
// Variables virtuelles (voir variables.h)
// ============================================================================

#include "variables.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "VARIABLES";

#define VARS_PATH       "/littlefs/config/variables.json"
#define VARS_TMP        "/littlefs/config/variables.tmp"
#define VARS_LISTENERS  4
// Ecriture groupee : une variable conservee qui change souvent (copie d'une
// mesure par une regle) ne reecrit le fichier qu'une fois par 10 min ; un
// redemarrage prevu force l'ecriture (main.cpp)
#define FLUSH_DELAY_US  (10LL * 60 * 1000000)

// Tableau statique : .bss en PSRAM (main/psram_bss.lf)
static variable_t s_v[VARS_MAX];
static int s_n;
static SemaphoreHandle_t s_mx;
static variables_listener_t s_listeners[VARS_LISTENERS];
static void (*s_defs_cb[VARS_LISTENERS])(void);
static volatile bool s_dirty;
static int64_t s_dirty_us;

static const char *const TYPE_KEY[] = { "switch", "number", "list", "text", "button" };

static void lock(void)   { if (s_mx) xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
static void unlock(void) { if (s_mx) xSemaphoreGiveRecursive(s_mx); }

const char *variables_type_key(var_type_t t)
{
    return (unsigned)t < sizeof(TYPE_KEY) / sizeof(TYPE_KEY[0]) ? TYPE_KEY[t] : "switch";
}

static int type_of(const char *k)
{
    for (int i = 0; k && i < (int)(sizeof(TYPE_KEY) / sizeof(TYPE_KEY[0])); i++)
        if (!strcasecmp(k, TYPE_KEY[i])) return i;
    return -1;
}

static int find_locked(const char *name)
{
    for (int i = 0; name && i < s_n; i++) if (!strcasecmp(s_v[i].name, name)) return i;
    return -1;
}

static uint32_t now_epoch(void)
{
    time_t t = time(NULL);
    return t > 1600000000 ? (uint32_t)t : 0;
}

// ----------------------------------------------------------------------------
// Valeurs : normalisation par type
// ----------------------------------------------------------------------------

/** Decimales d'affichage d'un nombre d'apres son pas (1 -> 0, 0.5 -> 1, 0.01 -> 2). */
static int decimals(double step)
{
    if (step <= 0) return 2;
    for (int d = 0; d <= 3; d++) {
        double m = step * pow(10, d);
        if (fabs(m - llround(m)) < 1e-6) return d;
    }
    return 3;
}

static void fmt_number(const variable_t *v, double x, char *out, size_t len)
{
    snprintf(out, len, "%.*f", decimals(v->step), x);
}

/** Choix d'une liste correspondant a val (insensible a la casse), copie dans out. */
static bool list_match(const variable_t *v, const char *val, char *out, size_t len)
{
    const char *p = v->options;
    size_t vl = strlen(val);
    while (*p) {
        const char *e = strchr(p, '|');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == vl && !strncasecmp(p, val, n)) {
            if (n >= len) n = len - 1;
            memcpy(out, p, n);
            out[n] = '\0';
            return true;
        }
        if (!e) break;
        p = e + 1;
    }
    return false;
}

static void list_first(const variable_t *v, char *out, size_t len)
{
    const char *e = strchr(v->options, '|');
    size_t n = e ? (size_t)(e - v->options) : strlen(v->options);
    if (n >= len) n = len - 1;
    memcpy(out, v->options, n);
    out[n] = '\0';
}

/** Valeur normalisee de val pour v dans out ; faux + msg si refusee. */
static bool normalize(const variable_t *v, const char *val, char *out, size_t len, char *msg, size_t msg_len)
{
    if (!val) val = "";
    switch (v->type) {
    case VAR_SWITCH:
        if (!strcasecmp(val, "1") || !strcasecmp(val, "on") || !strcasecmp(val, "true") ||
            !strcasecmp(val, "activ\xC3\xA9") || !strcasecmp(val, "oui")) { strlcpy(out, "1", len); return true; }
        if (!strcasecmp(val, "0") || !strcasecmp(val, "off") || !strcasecmp(val, "false") ||
            !strcasecmp(val, "d\xC3\xA9sactiv\xC3\xA9") || !strcasecmp(val, "non")) { strlcpy(out, "0", len); return true; }
        snprintf(msg, msg_len, "Interrupteur : on ou off attendu");
        return false;
    case VAR_NUMBER: {
        char tmp[32], *end;
        strlcpy(tmp, val, sizeof(tmp));
        for (char *c = tmp; *c; c++) if (*c == ',') *c = '.';
        double x = strtod(tmp, &end);
        while (*end == ' ') end++;
        if (end == tmp || (*end && strcmp(end, v->unit))) { snprintf(msg, msg_len, "Nombre attendu"); return false; }
        if (!isfinite(x)) { snprintf(msg, msg_len, "Nombre attendu"); return false; }
        if (v->step > 0) x = v->min + llround((x - v->min) / v->step) * v->step;
        if (x < v->min) x = v->min;
        if (x > v->max) x = v->max;
        fmt_number(v, x, out, len);
        return true;
    }
    case VAR_LIST:
        if (list_match(v, val, out, len)) return true;
        snprintf(msg, msg_len, "Choix inconnu '%.40s'", val);
        return false;
    case VAR_TEXT:
        strlcpy(out, val, len);
        for (char *c = out; *c; c++) if ((unsigned char)*c < 0x20) *c = ' ';
        return true;
    case VAR_BUTTON:
        out[0] = '\0';
        return true;
    }
    return false;
}

// ----------------------------------------------------------------------------
// Fichier
// ----------------------------------------------------------------------------

static cJSON *var_to_json(const variable_t *v, bool file)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "uid", v->uid);
    cJSON_AddStringToObject(o, "name", v->name);
    cJSON_AddStringToObject(o, "type", variables_type_key(v->type));
    // Fichier : valeur courante si elle est gardee, sinon valeur de depart
    cJSON_AddStringToObject(o, "value", (file && !v->persist) ? v->init : v->value);
    if (v->type == VAR_NUMBER) {
        cJSON_AddNumberToObject(o, "min", v->min);
        cJSON_AddNumberToObject(o, "max", v->max);
        cJSON_AddNumberToObject(o, "step", v->step);
        cJSON_AddStringToObject(o, "unit", v->unit);
    }
    if (v->type == VAR_LIST) {
        cJSON *a = cJSON_AddArrayToObject(o, "options");
        const char *p = v->options;
        while (*p) {
            const char *e = strchr(p, '|');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            char opt[VAR_VALUE_LEN];
            if (n >= sizeof(opt)) n = sizeof(opt) - 1;
            memcpy(opt, p, n);
            opt[n] = '\0';
            cJSON_AddItemToArray(a, cJSON_CreateString(opt));
            if (!e) break;
            p = e + 1;
        }
    }
    cJSON_AddBoolToObject(o, "persist", v->persist);
    cJSON_AddBoolToObject(o, "show", v->show);
    cJSON_AddBoolToObject(o, "matter", v->matter);
    cJSON_AddBoolToObject(o, "mqtt", v->mqtt);
    if (v->matter_ep) cJSON_AddNumberToObject(o, "matterEp", v->matter_ep);
    if (!file) {
        if (v->type == VAR_BUTTON) cJSON_AddNumberToObject(o, "presses", v->presses);
        if (v->changed) cJSON_AddNumberToObject(o, "changed", v->changed);
    }
    return o;
}

/** Ecrit variables.json (tache a pile interne : serveur web, boucle principale). */
static void write_file_locked(void)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < s_n; i++) cJSON_AddItemToArray(arr, var_to_json(&s_v[i], true));
    char *txt = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!txt) return;
    FILE *f = fopen(VARS_TMP, "w");
    bool ok = f && fputs(txt, f) >= 0;
    if (f) ok = (fclose(f) == 0) && ok;
    cJSON_free(txt);
    if (ok) {
        unlink(VARS_PATH);
        ok = rename(VARS_TMP, VARS_PATH) == 0;
    }
    if (!ok) ESP_LOGE(TAG, "Ecriture de %s impossible", VARS_PATH);
    s_dirty = false;
}

/** Definition depuis un objet JSON ; faux + msg si invalide. La valeur est normalisee. */
static bool var_from_json(variable_t *v, const cJSON *o, char *msg, size_t msg_len)
{
    const char *nm = cJSON_GetStringValue(cJSON_GetObjectItem(o, "name"));
    if (!nm) nm = "";
    while (*nm == ' ') nm++;
    strlcpy(v->name, nm, sizeof(v->name));
    for (size_t k = strlen(v->name); k > 0 && v->name[k - 1] == ' '; k--) v->name[k - 1] = '\0';
    if (!v->name[0]) { snprintf(msg, msg_len, "Nom vide"); return false; }
    if (strpbrk(v->name, "{}|\"\\")) { snprintf(msg, msg_len, "Nom : caract\xC3\xA8res { } | \" \\ interdits"); return false; }
    int t = type_of(cJSON_GetStringValue(cJSON_GetObjectItem(o, "type")));
    if (t < 0) { snprintf(msg, msg_len, "Type : switch, number, list, text ou button"); return false; }
    v->type = (var_type_t)t;
    const cJSON *x;
    v->min = cJSON_IsNumber(x = cJSON_GetObjectItem(o, "min")) ? x->valuedouble : 0;
    v->max = cJSON_IsNumber(x = cJSON_GetObjectItem(o, "max")) ? x->valuedouble : 100;
    v->step = cJSON_IsNumber(x = cJSON_GetObjectItem(o, "step")) ? x->valuedouble : 1;
    if (v->type == VAR_NUMBER) {
        if (!(v->max > v->min)) { snprintf(msg, msg_len, "Nombre : max doit d\xC3\xA9passer min"); return false; }
        if (!(v->step > 0) || v->step > v->max - v->min) v->step = 1;
    }
    strlcpy(v->unit, cJSON_GetStringValue(cJSON_GetObjectItem(o, "unit")) ? cJSON_GetStringValue(cJSON_GetObjectItem(o, "unit")) : "",
            sizeof(v->unit));
    v->options[0] = '\0';
    const cJSON *opts = cJSON_GetObjectItem(o, "options");
    if (cJSON_IsArray(opts)) {
        const cJSON *e;
        size_t used = 0;
        cJSON_ArrayForEach(e, opts) {
            const char *s = cJSON_GetStringValue(e);
            if (!s || !s[0] || strchr(s, '|')) continue;
            size_t n = strlen(s);
            if (used + n + (used ? 1 : 0) >= sizeof(v->options)) break;
            if (used) v->options[used++] = '|';
            memcpy(v->options + used, s, n);
            used += n;
            v->options[used] = '\0';
        }
    } else if (cJSON_IsString(opts)) {
        strlcpy(v->options, opts->valuestring, sizeof(v->options));
    }
    if (v->type == VAR_LIST && !v->options[0]) { snprintf(msg, msg_len, "Liste : au moins un choix"); return false; }
    v->persist = cJSON_IsTrue(cJSON_GetObjectItem(o, "persist"));
    v->show = cJSON_IsTrue(cJSON_GetObjectItem(o, "show"));
    v->mqtt = cJSON_IsTrue(cJSON_GetObjectItem(o, "mqtt"));
    v->matter = cJSON_IsTrue(cJSON_GetObjectItem(o, "matter")) && (v->type == VAR_SWITCH || v->type == VAR_BUTTON);
    v->matter_ep = cJSON_IsNumber(x = cJSON_GetObjectItem(o, "matterEp")) ? (int)x->valuedouble : 0;
    const char *val = cJSON_GetStringValue(cJSON_GetObjectItem(o, "value"));
    char norm[VAR_VALUE_LEN], m2[64];
    if (cJSON_IsNumber(x = cJSON_GetObjectItem(o, "value"))) {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%.6g", x->valuedouble);
        val = tmp;
        if (!normalize(v, val, norm, sizeof(norm), m2, sizeof(m2))) norm[0] = '\0';
    } else if (!val || !normalize(v, val, norm, sizeof(norm), m2, sizeof(m2))) {
        norm[0] = '\0';
    }
    if (!norm[0]) {
        // Valeur par defaut du type
        if (v->type == VAR_SWITCH) strlcpy(norm, "0", sizeof(norm));
        else if (v->type == VAR_NUMBER) fmt_number(v, v->min, norm, sizeof(norm));
        else if (v->type == VAR_LIST) list_first(v, norm, sizeof(norm));
    }
    strlcpy(v->value, norm, sizeof(v->value));
    strlcpy(v->init, norm, sizeof(v->init));
    return true;
}

esp_err_t variables_init(void)
{
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    FILE *f = fopen(VARS_PATH, "r");
    if (!f) return ESP_OK;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *txt = (sz > 0 && sz < 64 * 1024) ? (char *)heap_caps_calloc(1, (size_t)sz + 1, MALLOC_CAP_SPIRAM) : NULL;
    if (txt && fread(txt, 1, (size_t)sz, f) != (size_t)sz) { free(txt); txt = NULL; }
    fclose(f);
    if (!txt) return ESP_OK;
    cJSON *arr = cJSON_Parse(txt);
    free(txt);
    const cJSON *o;
    lock();
    s_n = 0;
    cJSON_ArrayForEach(o, arr) {
        if (s_n >= VARS_MAX) break;
        variable_t v = {};
        char msg[64];
        if (!var_from_json(&v, o, msg, sizeof(msg)) || find_locked(v.name) >= 0) continue;
        const cJSON *u = cJSON_GetObjectItem(o, "uid");
        v.uid = cJSON_IsNumber(u) ? (uint32_t)u->valuedouble : 0;
        if (!v.uid) v.uid = (esp_random() & 0x7FFFFFFF) | 1;
        s_v[s_n++] = v;
    }
    unlock();
    cJSON_Delete(arr);
    ESP_LOGI(TAG, "%d variable(s)", s_n);
    return ESP_OK;
}

void variables_add_listener(variables_listener_t fn)
{
    for (int i = 0; i < VARS_LISTENERS; i++) {
        if (s_listeners[i] == fn) return;
        if (!s_listeners[i]) { s_listeners[i] = fn; return; }
    }
}

void variables_add_defs_listener(void (*fn)(void))
{
    for (int i = 0; i < VARS_LISTENERS; i++) {
        if (s_defs_cb[i] == fn) return;
        if (!s_defs_cb[i]) { s_defs_cb[i] = fn; return; }
    }
}

static void defs_changed(void)
{
    for (int i = 0; i < VARS_LISTENERS; i++) if (s_defs_cb[i]) s_defs_cb[i]();
}

static void notify(const variable_t *v, const char *origin)
{
    for (int i = 0; i < VARS_LISTENERS; i++) if (s_listeners[i]) s_listeners[i](v, origin ? origin : "");
}

int variables_count(void) { return s_n; }

bool variables_get(int i, variable_t *out)
{
    lock();
    bool ok = i >= 0 && i < s_n;
    if (ok && out) *out = s_v[i];
    unlock();
    return ok;
}

bool variables_find(const char *name, variable_t *out)
{
    lock();
    int i = find_locked(name);
    if (i >= 0 && out) *out = s_v[i];
    unlock();
    return i >= 0;
}

bool variables_find_uid(uint32_t uid, variable_t *out)
{
    lock();
    int i = -1;
    for (int k = 0; k < s_n; k++) if (s_v[k].uid == uid) { i = k; break; }
    if (i >= 0 && out) *out = s_v[i];
    unlock();
    return i >= 0;
}

/** Applique une valeur normalisee ; copie dans *after et vrai si a notifier. */
static bool commit_locked(int i, const char *norm, variable_t *after)
{
    variable_t *v = &s_v[i];
    bool changed;
    if (v->type == VAR_BUTTON) {
        v->presses++;
        changed = true;
    } else {
        changed = strcmp(v->value, norm) != 0;
        if (changed) strlcpy(v->value, norm, sizeof(v->value));
    }
    if (changed) {
        v->changed = now_epoch();
        if (v->persist && v->type != VAR_BUTTON) {
            if (!s_dirty) s_dirty_us = esp_timer_get_time();
            s_dirty = true;
        }
        *after = *v;
    }
    return changed;
}

esp_err_t variables_set(const char *name, const char *value, const char *origin, char *msg, size_t msg_len)
{
    char dummy[8];
    if (!msg) { msg = dummy; msg_len = sizeof(dummy); }
    msg[0] = '\0';
    variable_t after;
    lock();
    int i = find_locked(name);
    if (i < 0) { unlock(); snprintf(msg, msg_len, "Variable '%.32s' inconnue", name ? name : ""); return ESP_ERR_NOT_FOUND; }
    char norm[VAR_VALUE_LEN];
    if (!normalize(&s_v[i], value, norm, sizeof(norm), msg, msg_len)) { unlock(); return ESP_ERR_INVALID_ARG; }
    bool ch = commit_locked(i, norm, &after);
    unlock();
    if (ch) {
        ESP_LOGI(TAG, "%s = '%s' (%s)", after.name, after.type == VAR_BUTTON ? "appui" : after.value, origin ? origin : "");
        notify(&after, origin);
    }
    return ESP_OK;
}

esp_err_t variables_apply(const char *name, const char *op, const char *value, const char *origin,
                          char *msg, size_t msg_len)
{
    char dummy[8];
    if (!msg) { msg = dummy; msg_len = sizeof(dummy); }
    variable_t v;
    if (!variables_find(name, &v)) { snprintf(msg, msg_len, "Variable '%.32s' inconnue", name ? name : ""); return ESP_ERR_NOT_FOUND; }
    if (!op || !op[0] || !strcmp(op, "set")) return variables_set(name, value, origin, msg, msg_len);
    if (!strcmp(op, "on") || !strcmp(op, "off")) return variables_set(name, op, origin, msg, msg_len);
    if (!strcmp(op, "press")) return variables_set(name, "", origin, msg, msg_len);
    if (!strcmp(op, "toggle")) {
        if (v.type != VAR_SWITCH) { snprintf(msg, msg_len, "Basculer : interrupteur seulement"); return ESP_ERR_INVALID_ARG; }
        return variables_set(name, strcmp(v.value, "1") ? "1" : "0", origin, msg, msg_len);
    }
    if (!strcmp(op, "inc") || !strcmp(op, "dec")) {
        if (v.type != VAR_NUMBER) { snprintf(msg, msg_len, "+1 / -1 : nombre seulement"); return ESP_ERR_INVALID_ARG; }
        double d = (value && value[0]) ? strtod(value, NULL) : v.step;
        if (!(d > 0)) d = v.step;
        double x = strtod(v.value, NULL) + (op[0] == 'i' ? d : -d);
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%.6f", x);
        return variables_set(name, tmp, origin, msg, msg_len);
    }
    snprintf(msg, msg_len, "Op\xC3\xA9ration inconnue '%.16s'", op);
    return ESP_ERR_INVALID_ARG;
}

bool variables_display(const char *name, char *out, size_t len)
{
    variable_t v;
    if (!variables_find(name, &v)) return false;
    switch (v.type) {
    case VAR_SWITCH: strlcpy(out, strcmp(v.value, "1") ? "D\xC3\xA9sactiv\xC3\xA9" : "Activ\xC3\xA9", len); break;
    case VAR_NUMBER: snprintf(out, len, "%s%s%s", v.value, v.unit[0] ? " " : "", v.unit); break;
    case VAR_BUTTON: snprintf(out, len, "%u", (unsigned)v.presses); break;
    default:         strlcpy(out, v.value, len); break;
    }
    return true;
}

char *variables_list_json(void)
{
    cJSON *doc = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(doc, "variables");
    lock();
    for (int i = 0; i < s_n; i++) cJSON_AddItemToArray(arr, var_to_json(&s_v[i], false));
    unlock();
    cJSON_AddNumberToObject(doc, "max", VARS_MAX);
    char *out = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    return out;
}

esp_err_t variables_save_json(const char *body, size_t len, char *msg, size_t msg_len)
{
    cJSON *o = cJSON_ParseWithLength(body, len);
    if (!cJSON_IsObject(o)) { cJSON_Delete(o); snprintf(msg, msg_len, "JSON invalide"); return ESP_ERR_INVALID_ARG; }
    variable_t v = {};
    if (!var_from_json(&v, o, msg, msg_len)) { cJSON_Delete(o); return ESP_ERR_INVALID_ARG; }
    const cJSON *u = cJSON_GetObjectItem(o, "uid");
    uint32_t uid = cJSON_IsNumber(u) ? (uint32_t)u->valuedouble : 0;
    cJSON_Delete(o);
    esp_err_t e = ESP_OK;
    variable_t after;
    bool notify_value = false;
    lock();
    int idx = -1;
    for (int k = 0; uid && k < s_n; k++) if (s_v[k].uid == uid) idx = k;
    int dup = find_locked(v.name);
    if (uid && idx < 0) {
        snprintf(msg, msg_len, "Variable introuvable");
        e = ESP_ERR_NOT_FOUND;
    } else if (dup >= 0 && dup != idx) {
        snprintf(msg, msg_len, "Une variable '%.32s' existe d\xC3\xA9j\xC3\xA0", v.name);
        e = ESP_ERR_INVALID_ARG;
    } else if (idx < 0 && s_n >= VARS_MAX) {
        snprintf(msg, msg_len, "%d variables au plus", VARS_MAX);
        e = ESP_ERR_INVALID_ARG;
    } else if (idx < 0) {
        v.uid = (esp_random() & 0x7FFFFFFF) | 1;
        v.changed = now_epoch();
        s_v[s_n++] = v;
        snprintf(msg, msg_len, "Variable cr\xC3\xA9\xC3\xA9" "e");
    } else {
        variable_t *cur = &s_v[idx];
        v.uid = cur->uid;
        v.presses = cur->presses;
        if (!v.matter_ep) v.matter_ep = cur->matter_ep;
        notify_value = v.type != VAR_BUTTON && (cur->type != v.type || strcmp(cur->value, v.value));
        v.changed = notify_value ? now_epoch() : cur->changed;
        *cur = v;
        snprintf(msg, msg_len, "Variable enregistr\xC3\xA9" "e");
    }
    if (e == ESP_OK) {
        write_file_locked();
        if (notify_value) after = s_v[idx];
    }
    unlock();
    if (e == ESP_OK) {
        if (notify_value) notify(&after, "page Variables");
        defs_changed();
    }
    return e;
}

esp_err_t variables_delete(const char *name)
{
    lock();
    int i = find_locked(name);
    if (i < 0) { unlock(); return ESP_ERR_NOT_FOUND; }
    memmove(&s_v[i], &s_v[i + 1], sizeof(variable_t) * (size_t)(s_n - i - 1));
    s_n--;
    write_file_locked();
    unlock();
    defs_changed();
    return ESP_OK;
}

void variables_set_matter_ep(uint32_t uid, int ep)
{
    lock();
    for (int i = 0; i < s_n; i++) {
        if (s_v[i].uid == uid && s_v[i].matter_ep != ep) {
            s_v[i].matter_ep = ep;
            write_file_locked();
        }
    }
    unlock();
}

void variables_flush(bool force)
{
    if (!s_dirty) return;
    if (!force && esp_timer_get_time() - s_dirty_us < FLUSH_DELAY_US) return;
    lock();
    if (s_dirty) write_file_locked();
    unlock();
}
