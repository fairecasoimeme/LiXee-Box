#pragma once

// Dernier plantage enregistre (voir panic_record.c) : garde en RTC jusqu'au
// plantage suivant ou a une coupure de courant.

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PANIC_REC_DEPTH 16

typedef struct {
    char     task[16];          // tache en cours sur le coeur fautif
    char     reason[48];        // ex. "LoadProhibited", "abort() was called..."
    char     description[24];
    int8_t   core;
    int8_t   exception;         // panic_exception_t
    uint8_t  depth;             // adresses valides dans pc[]
    uint8_t  _pad;
    uint32_t uptime_ms;         // depuis le demarrage, au plantage
    uint32_t addr;
    uint32_t exccause;
    uint32_t excvaddr;          // adresse fautive (LoadProhibited...)
    uint32_t pc[PANIC_REC_DEPTH];   // pc[0] = instruction fautive, puis appelants
} panic_record_t;

/** Vrai et copie le dernier plantage enregistre s'il y en a un valide. */
bool panic_record_get(panic_record_t *out);

#ifdef __cplusplus
}
#endif
