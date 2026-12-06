/*
 * Sora46 trackpad: runtime settings API shared by the IQS5xx driver,
 * the tp-config behavior (left half) and the central gesture mapper.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>
#include <dt-bindings/sora46/tp_gestures.h>

struct sora46_tp_settings {
    uint16_t v[TPS_COUNT]; /* indexed by TPS_* id; v[0] unused */
};

/* Fill with the defaults used before anything was changed from the web page. */
void sora46_tp_settings_defaults(struct sora46_tp_settings *s, bool one_finger_tap,
                                 bool two_finger_tap, bool press_and_hold, bool scroll,
                                 uint16_t hold_time, bool natural_x, bool natural_y,
                                 uint8_t families);

/* Clamp a value to the valid range of a setting. Returns false for an unknown id. */
bool sora46_tp_setting_clamp(uint8_t id, uint32_t value, uint16_t *out);

/* The trackpad on this half (NULL if there is none). */
const struct device *sora46_tp_local_device(void);

/* Read / change one runtime setting of a trackpad. Chip settings are applied
 * in the next RDY window. Returns 0 or a negative errno. */
int sora46_tp_set(const struct device *dev, uint8_t id, uint16_t value);
int sora46_tp_get(const struct device *dev, uint8_t id, uint16_t *value);
int sora46_tp_get_all(const struct device *dev, struct sora46_tp_settings *out);
