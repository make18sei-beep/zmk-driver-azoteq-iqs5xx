/*
 * Sora46 trackpad: gesture bindings and pad settings held by the central
 * (sora46,tp-gestures input processor). Used by the Studio RPC subsystem.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <sora46/tp.h>

#define SORA46_TP_PADS 2            /* 0 = right (central), 1 = left (peripheral) */
#define SORA46_TP_NO_BEHAVIOR 0xFFFF /* behavior_id of an empty gesture */

struct sora46_tp_rpc_binding {
    uint16_t behavior_id; /* behavior local id, or SORA46_TP_NO_BEHAVIOR */
    uint32_t param1;
    uint32_t param2;
};

bool sora46_tp_pad_present(uint8_t pad);
bool sora46_tp_pad_connected(uint8_t pad);
const char *sora46_tp_pad_name(uint8_t pad);

int sora46_tp_get_binding(uint8_t pad, uint8_t gesture, struct sora46_tp_rpc_binding *out);
int sora46_tp_set_binding(uint8_t pad, uint8_t gesture, const struct sora46_tp_rpc_binding *in);
int sora46_tp_get_pad_settings(uint8_t pad, struct sora46_tp_settings *out);
int sora46_tp_set_pad_setting(uint8_t pad, uint8_t id, uint32_t value);

bool sora46_tp_dirty(void);
int sora46_tp_save(void);
int sora46_tp_discard(void);
int sora46_tp_reset(uint8_t pad); /* back to the devicetree defaults (not saved yet) */
