// ============================================================================
// Enregistreur de plantage : au moment d'une panique (exception, abort,
// chien de garde), la tache, la raison et la pile d'appels sont gardees en
// RTC (RTC_NOINIT, conservee au redemarrage logiciel, pas a la coupure).
// /api/system/info les rend au demarrage suivant ("lastPanic") ; les adresses
// se decodent avec addr2line sur l'ELF du meme build.
//
// esp_panic_handler() est enveloppe a l'edition de liens
// (-Wl,--wrap=esp_panic_handler, voir CMakeLists.txt) : l'enregistrement se
// fait avant le traitement normal (affichage, redemarrage), sans le changer.
// ============================================================================

#include <string.h>
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_debug_helpers.h"
#include "esp_private/panic_internal.h"
#include "xtensa_context.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panic_record.h"

#define PANIC_REC_MAGIC 0x50414E31u      // "PAN1"

static RTC_NOINIT_ATTR panic_record_t s_rec;
static RTC_NOINIT_ATTR uint32_t s_rec_magic;
static RTC_NOINIT_ATTR uint32_t s_rec_sum;

static uint32_t rec_sum(const panic_record_t *r)
{
    const uint8_t *p = (const uint8_t *)r;
    uint32_t s = 0x9E3779B9u;
    for (size_t i = 0; i < sizeof(*r); i++) s = (s ^ p[i]) * 16777619u;
    return s;
}

// Adresse de retour Xtensa (fenetres) : bits hauts = taille de fenetre,
// -3 pour pointer sur l'instruction d'appel (comme esp_backtrace_print)
static uint32_t stack_pc(uint32_t pc)
{
    if (pc & 0x80000000u) pc = (pc & 0x3FFFFFFFu) | 0x40000000u;
    return pc - 3;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (src) for (; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

void __real_esp_panic_handler(panic_info_t *info);

void __wrap_esp_panic_handler(panic_info_t *info)
{
    panic_record_t *r = &s_rec;
    memset(r, 0, sizeof(*r));
    s_rec_magic = 0;
    if (info) {
        r->core = (int8_t)info->core;
        r->exception = (int8_t)info->exception;
        r->uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
        copy_str(r->reason, sizeof(r->reason), info->reason);
        copy_str(r->description, sizeof(r->description), info->description);
        r->addr = (uint32_t)info->addr;
        TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
        if (t) copy_str(r->task, sizeof(r->task), pcTaskGetName(t));
        const XtExcFrame *f = (const XtExcFrame *)info->frame;
        if (f) {
            r->exccause = (uint32_t)f->exccause;
            r->excvaddr = (uint32_t)f->excvaddr;
            esp_backtrace_frame_t fr = { .pc = (uint32_t)f->pc, .sp = (uint32_t)f->a1,
                                         .next_pc = (uint32_t)f->a0, .exc_frame = f };
            r->pc[0] = fr.pc;
            r->depth = 1;
            while (r->depth < PANIC_REC_DEPTH && fr.next_pc) {
                if (!esp_backtrace_get_next_frame(&fr)) break;
                r->pc[r->depth++] = stack_pc(fr.pc);
            }
        }
    }
    s_rec_sum = rec_sum(r);
    s_rec_magic = PANIC_REC_MAGIC;
    __real_esp_panic_handler(info);
}

bool panic_record_get(panic_record_t *out)
{
    if (s_rec_magic != PANIC_REC_MAGIC || s_rec_sum != rec_sum(&s_rec)) return false;
    if (out) *out = s_rec;
    return true;
}
