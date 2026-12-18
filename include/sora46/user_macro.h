/*
 * Sora46 user macros: key sequences made in keymap-web and stored in the keyboard.
 * Bound as "&umac <slot>" (behavior "User Macro"). Used by the Studio RPC subsystem.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/toolchain.h>

#define SORA46_UMAC_SLOTS 10
#define SORA46_UMAC_STEPS 20
#define SORA46_UMAC_NAME_LEN 32     /* bytes, including the terminating 0 */
#define SORA46_UMAC_WAIT_ID 0xFFFE  /* step that only waits param1 ms */
#define SORA46_UMAC_MAX_WAIT_MS 5000
#define SORA46_UMAC_MAX_TAP_MS 1000

struct sora46_umac_step {
    uint16_t behavior_id; /* behavior local id, or SORA46_UMAC_WAIT_ID */
    uint32_t param1;
    uint32_t param2;
} __packed;

/* Also the layout saved in flash: change it only together with the settings key. */
struct sora46_umac {
    char name[SORA46_UMAC_NAME_LEN];
    uint8_t count;
    uint8_t reserved;
    uint16_t wait_ms; /* after each step */
    uint16_t tap_ms;  /* how long each key is held */
    struct sora46_umac_step steps[SORA46_UMAC_STEPS];
} __packed;

int sora46_umac_get(uint8_t slot, struct sora46_umac *out);
/* count can only keep or shorten the steps; use set_step to add them. */
int sora46_umac_set(uint8_t slot, const char *name, uint32_t wait_ms, uint32_t tap_ms,
                    uint32_t count);
/* index == current count appends a step */
int sora46_umac_set_step(uint8_t slot, uint32_t index, const struct sora46_umac_step *step);

bool sora46_umac_dirty(void);
int sora46_umac_save(void);
void sora46_umac_discard(void);
