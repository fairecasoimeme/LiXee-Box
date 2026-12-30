// ============================================================================
// Groupes d'actions et variables virtuelles publies dans Matter
//
// Un groupe marque "matter" devient un interrupteur Matter (prise On/Off
// virtuelle) :
//  - impulsion (pas de groupe d'extinction) : allumer lance le groupe, puis
//    l'interrupteur revient seul sur "eteint" apres 0,3 s (bouton poussoir) ;
//  - marche/arret : allumer lance le groupe, eteindre lance le groupe
//    d'extinction ; l'etat reste celui demande.
// Une variable marquee "matter" :
//  - interrupteur : prise On/Off dont l'etat suit la variable dans les deux
//    sens (controleur -> variable ; regle, page, IA, MQTT -> controleur) ;
//  - bouton : impulsion comme un groupe sans extinction (appui de la variable).
// Comme les thermostats virtuels : UniqueID stable, endpoint memorise,
// retirable / remettable depuis la page Matter (liste d'exclusion).
// Creation des endpoints, lancement des groupes et changements de variables
// dans une tache dediee (pile en RAM interne : ecriture des fichiers), creee
// au premier groupe ou a la premiere variable a publier (#203), puis gardee.
// ============================================================================

#include "group_matter.h"
#include "action_groups.h"
#include "variables.h"
#include "matter_bridge.h"
#include "matter_device_manager.h"
#include "matter_profile.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "GROUP_MATTER";

#define GM_UID_BASE   0x4C58414700000000ULL      // UniqueID Matter : "LXAG" + uid du groupe
#define VM_UID_BASE   0x4C58565200000000ULL      // UniqueID Matter : "LXVR" + uid de la variable
#define GM_PULSE_MS   300       // assez pour que le controleur voie l'etat, sans paraitre allume
#define VM_ORIGIN     "Matter"

typedef struct {
    uint32_t uid;
    int      ep;
    bool     stateful;
    char     name[RULES_NAME_LEN];
} gm_entry_t;

typedef struct {
    uint32_t uid;
    int      ep;
    bool     button;
    char     name[VAR_NAME_LEN];
} vm_entry_t;

typedef struct {
    uint8_t  kind;         // 0 : synchronisation, 1 : ecriture, 2 : etat d'une variable vers Matter
    int      ep;
    int32_t  value;
    uint32_t uid;
} gm_msg_t;

static gm_entry_t     s_e[ACTION_GROUPS_MAX];   // endpoints des groupes
static int            s_n;
static vm_entry_t     s_ve[VARS_MAX];           // endpoints des variables
static int            s_vn;
#define EPS_MAX (ACTION_GROUPS_MAX + VARS_MAX)
static volatile int   s_eps[EPS_MAX];           // copie lue par la tache CHIP
static QueueHandle_t  s_q;
static SemaphoreHandle_t s_start_mx;            // creation de la tache (plusieurs taches appelantes)
static TaskHandle_t volatile s_task;            // NULL : rien a publier jusqu'ici

static void eps_rebuild(void)
{
    int k = 0;
    for (int i = 0; i < s_n && k < EPS_MAX; i++) s_eps[k++] = s_e[i].ep;
    for (int i = 0; i < s_vn && k < EPS_MAX; i++) s_eps[k++] = s_ve[i].ep;
    while (k < EPS_MAX) s_eps[k++] = 0;
}

/** Ecriture d'un controleur (tache CHIP) : OnOff de l'un de nos endpoints. */
static esp_err_t write_cb(int ep, uint32_t cluster, uint32_t attr, int32_t value, bool is_null)
{
    bool ours = false;
    for (int i = 0; i < EPS_MAX && !ours; i++) ours = (s_eps[i] == ep && ep > 1);
    if (!ours) return ESP_ERR_NOT_FOUND;
    if (cluster == 0x0006 && attr == 0x0000 && !is_null && s_q) {
        gm_msg_t m = { 1, ep, value, 0 };
        xQueueSend(s_q, &m, 0);
    }
    return ESP_OK;
}

static matter_profile_t *onoff_profile(void)
{
    matter_profile_t *p = (matter_profile_t *)calloc(1, sizeof(matter_profile_t));
    if (!p) return NULL;
    p->caps = MCAP_ONOFF;
    p->light = false;                              // prise On/Off : un interrupteur partout
    return p;
}

static void sync_groups(void)
{
    action_group_matter_t *want = (action_group_matter_t *)calloc(ACTION_GROUPS_MAX, sizeof(*want));
    if (!want) return;
    int nw = action_groups_matter_list(want, ACTION_GROUPS_MAX);

    // 1. Endpoints dont le groupe a disparu, n'est plus publie, a ete retire
    //    de Matter ou renomme (libelle fixe a la creation : recree, meme endpoint)
    for (int i = 0; i < s_n;) {
        const action_group_matter_t *w = NULL;
        for (int k = 0; k < nw; k++) if (want[k].uid == s_e[i].uid) w = &want[k];
        bool keep = w && !matter_device_manager_is_excluded(GM_UID_BASE | s_e[i].uid) &&
                    !strcmp(w->name, s_e[i].name);
        if (keep) {
            s_e[i].stateful = w->stateful;
            i++;
            continue;
        }
        ESP_LOGI(TAG, "groupe \"%s\" : endpoint %d retire", s_e[i].name, s_e[i].ep);
        matter_bridge_remove_endpoint(s_e[i].ep);
        memmove(&s_e[i], &s_e[i + 1], sizeof(gm_entry_t) * (s_n - i - 1));
        s_n--;
    }

    // 2. Groupes a publier qui n'ont pas encore d'endpoint
    for (int k = 0; k < nw && s_n < ACTION_GROUPS_MAX; k++) {
        bool have = false;
        for (int i = 0; i < s_n; i++) if (s_e[i].uid == want[k].uid) have = true;
        if (have || matter_device_manager_is_excluded(GM_UID_BASE | want[k].uid)) continue;
        matter_profile_t *p = onoff_profile();
        if (!p) break;
        int ep = matter_bridge_add_virtual_endpoint(GM_UID_BASE | want[k].uid, p, want[k].name,
                                                    "Groupe d'actions", want[k].ep);
        free(p);
        if (ep <= 1) {
            ESP_LOGW(TAG, "groupe \"%s\" : endpoint Matter non cree", want[k].name);
            continue;
        }
        gm_entry_t *e = &s_e[s_n++];
        e->uid = want[k].uid;
        e->ep = ep;
        e->stateful = want[k].stateful;
        strlcpy(e->name, want[k].name, sizeof(e->name));
        matter_bridge_set_number(ep, 0x0006, 0x0000, 0, false);
        if (ep != want[k].ep) action_groups_set_matter_ep(want[k].uid, ep);
        ESP_LOGI(TAG, "groupe \"%s\" : interrupteur Matter sur l'endpoint %d (%s)", e->name, ep,
                 e->stateful ? "marche/arret" : "impulsion");
    }
    free(want);
}

/** Variables publiees : interrupteurs et boutons marques "matter". */
static void sync_vars(void)
{
    // 1. Retrait : variable disparue, plus publiee, retiree de Matter, renommee ou changee de type
    for (int i = 0; i < s_vn;) {
        variable_t v;
        bool keep = variables_find_uid(s_ve[i].uid, &v) && v.matter &&
                    (v.type == VAR_SWITCH || v.type == VAR_BUTTON) &&
                    (v.type == VAR_BUTTON) == s_ve[i].button && !strcmp(v.name, s_ve[i].name) &&
                    !matter_device_manager_is_excluded(VM_UID_BASE | s_ve[i].uid);
        if (keep) { i++; continue; }
        ESP_LOGI(TAG, "variable \"%s\" : endpoint %d retire", s_ve[i].name, s_ve[i].ep);
        matter_bridge_remove_endpoint(s_ve[i].ep);
        memmove(&s_ve[i], &s_ve[i + 1], sizeof(vm_entry_t) * (s_vn - i - 1));
        s_vn--;
    }
    // 2. Creation
    int n = variables_count();
    for (int k = 0; k < n && s_vn < VARS_MAX; k++) {
        variable_t v;
        if (!variables_get(k, &v) || !v.matter || (v.type != VAR_SWITCH && v.type != VAR_BUTTON)) continue;
        bool have = false;
        for (int i = 0; i < s_vn; i++) if (s_ve[i].uid == v.uid) have = true;
        if (have || matter_device_manager_is_excluded(VM_UID_BASE | v.uid)) continue;
        matter_profile_t *p = onoff_profile();
        if (!p) break;
        int ep = matter_bridge_add_virtual_endpoint(VM_UID_BASE | v.uid, p, v.name, "Variable", v.matter_ep);
        free(p);
        if (ep <= 1) {
            ESP_LOGW(TAG, "variable \"%s\" : endpoint Matter non cree", v.name);
            continue;
        }
        vm_entry_t *e = &s_ve[s_vn++];
        e->uid = v.uid;
        e->ep = ep;
        e->button = v.type == VAR_BUTTON;
        strlcpy(e->name, v.name, sizeof(e->name));
        matter_bridge_set_number(ep, 0x0006, 0x0000, (!e->button && !strcmp(v.value, "1")) ? 1 : 0, false);
        if (ep != v.matter_ep) variables_set_matter_ep(v.uid, ep);
        ESP_LOGI(TAG, "variable \"%s\" : %s Matter sur l'endpoint %d", e->name,
                 e->button ? "bouton" : "interrupteur", ep);
    }
}

static void sync(void)
{
    if (!matter_bridge_is_started()) return;
    sync_groups();
    sync_vars();
    eps_rebuild();
}

static void apply_write(int ep, int32_t value)
{
    for (int i = 0; i < s_vn; i++) {
        if (s_ve[i].ep != ep) continue;
        vm_entry_t c = s_ve[i];
        char msg[64];
        if (c.button) {
            if (!value) return;
            variables_apply(c.name, "press", NULL, VM_ORIGIN, msg, sizeof(msg));
            vTaskDelay(pdMS_TO_TICKS(GM_PULSE_MS));
            matter_bridge_set_number(c.ep, 0x0006, 0x0000, 0, false);   // retour a "eteint"
        } else {
            variables_set(c.name, value ? "1" : "0", VM_ORIGIN, msg, sizeof(msg));
        }
        return;
    }
    const gm_entry_t *e = NULL;
    for (int i = 0; i < s_n; i++) if (s_e[i].ep == ep) e = &s_e[i];
    if (!e) return;
    gm_entry_t c = *e;                             // copie : sync() peut deplacer le tableau
    if (value) {
        int n = action_groups_run_matter(c.uid, true);
        ESP_LOGI(TAG, "groupe \"%s\" lance par Matter (%d action(s))", c.name, n);
        if (!c.stateful) {
            vTaskDelay(pdMS_TO_TICKS(GM_PULSE_MS));
            matter_bridge_set_number(c.ep, 0x0006, 0x0000, 0, false);   // retour a "eteint"
        }
    } else if (c.stateful) {
        int n = action_groups_run_matter(c.uid, false);
        ESP_LOGI(TAG, "groupe \"%s\" : extinction par Matter (%d action(s))", c.name, n);
    }
}

static void push_var(uint32_t uid, int32_t on)
{
    for (int i = 0; i < s_vn; i++) {
        if (s_ve[i].uid == uid && !s_ve[i].button) {
            matter_bridge_set_number(s_ve[i].ep, 0x0006, 0x0000, on ? 1 : 0, false);
            return;
        }
    }
}

static void task(void *arg)
{
    (void)arg;
    gm_msg_t m;
    for (;;) {
        if (xQueueReceive(s_q, &m, portMAX_DELAY) != pdTRUE) continue;
        if (m.kind == 0) sync();
        else if (m.kind == 1) apply_write(m.ep, m.value);
        else push_var(m.uid, m.value);
    }
}

/** Au moins un groupe, un interrupteur ou un bouton a publier. */
static bool needed(void)
{
    action_group_matter_t g;
    if (action_groups_matter_list(&g, 1) > 0) return true;
    variable_t v;
    for (int k = 0; variables_get(k, &v); k++)
        if (v.matter && (v.type == VAR_SWITCH || v.type == VAR_BUTTON)) return true;
    return false;
}

/**
 * Cree la tache au premier element a publier (6,5 Ko de RAM interne). Echec : nouvel essai au prochain changement.
 * Pile de 6 Ko : 4,1 Ko utilises par un groupe qui change une variable (mesure du 30/12/2026).
 */
static bool task_ready(void)
{
    if (s_task) return true;
    if (!needed()) return false;
    xSemaphoreTake(s_start_mx, portMAX_DELAY);
    if (!s_task) {
        TaskHandle_t t = NULL;
        if (xTaskCreate(task, "group_matter", 6144, NULL, 4, &t) == pdPASS) s_task = t;
        else ESP_LOGE(TAG, "Tache non creee (RAM interne insuffisante)");
    }
    xSemaphoreGive(s_start_mx);
    return s_task != NULL;
}

void group_matter_refresh(void)
{
    if (!s_q || !task_ready()) return;
    gm_msg_t m = { 0, 0, 0, 0 };
    xQueueSend(s_q, &m, 0);
}

/** Changement d'une variable (toute tache) : etat d'un interrupteur publie vers Matter. */
static void on_variable(const variable_t *v, const char *origin)
{
    if (!s_task || !v->matter || v->type != VAR_SWITCH || !strcmp(origin, VM_ORIGIN)) return;
    gm_msg_t m = { 2, 0, !strcmp(v->value, "1") ? 1 : 0, v->uid };
    xQueueSend(s_q, &m, 0);
}

void group_matter_start(void)
{
    if (s_q) return;
    if (!s_start_mx) s_start_mx = xSemaphoreCreateMutex();
    if (s_start_mx) s_q = xQueueCreate(12, sizeof(gm_msg_t));
    if (!s_q) {
        ESP_LOGE(TAG, "File non creee (RAM interne insuffisante)");
        return;
    }
    matter_bridge_set_virtual_write_cb(write_cb);
    action_groups_set_change_cb(group_matter_refresh);
    variables_add_defs_listener(group_matter_refresh);
    variables_add_listener(on_variable);
    group_matter_refresh();
}
