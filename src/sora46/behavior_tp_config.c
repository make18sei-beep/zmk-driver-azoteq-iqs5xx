/*
 * Sora46: &tpcfg <setting id> <value> changes one runtime setting of this
 * half's trackpad. The central invokes it on the peripheral to send the left
 * pad's settings (see tp_gestures.c). Not saved on the peripheral: the central
 * sends everything again each time the halves connect.
 *
 * Copyright (c) 2026 Sora46 / make18sei-beep
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT sora46_behavior_tp_config

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>
#include <sora46/tp.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int tpcfg_pressed(struct zmk_behavior_binding *binding,
                         struct zmk_behavior_binding_event event) {
    int ret = sora46_tp_set(sora46_tp_local_device(), binding->param1, binding->param2);
    if (ret < 0) {
        LOG_WRN("tpcfg %u = %u failed (%d)", binding->param1, binding->param2, ret);
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

static int tpcfg_released(struct zmk_behavior_binding *binding,
                          struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api tpcfg_api = {
    .binding_pressed = tpcfg_pressed,
    .binding_released = tpcfg_released,
    .locality = BEHAVIOR_LOCALITY_CENTRAL, /* runs where it is invoked */
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
                        CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &tpcfg_api);

#endif
