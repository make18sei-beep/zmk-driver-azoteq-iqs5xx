/*
 * Sora46: &umac <slot> plays a key sequence that was made in keymap-web.
 *
 * - The sequences live in RAM and are saved with Zephyr settings under "s46mac/<slot>".
 * - Steps are played one by one from the system work queue (press, tap_ms, release,
 *   wait_ms), so a press is always followed by its release. Triggers that arrive
 *   while a macro plays wait in a short queue.
 *
 * Copyright (c) 2026 Sora46 / make18sei-beep
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT sora46_behavior_user_macro

#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>
#include <zmk/keymap.h>
#include <zmk/matrix.h>
#include <sora46/user_macro.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

/* Virtual key position, past the ones used by the gestures (tp_gestures.c). */
#define UMAC_POSITION (ZMK_KEYMAP_LEN + 1200)
#define UMAC_DEFAULT_MS 30

BUILD_ASSERT(SORA46_UMAC_SLOTS <= 10, "the settings key has one digit");

static struct sora46_umac cur[SORA46_UMAC_SLOTS], saved[SORA46_UMAC_SLOTS];
static K_MUTEX_DEFINE(umac_lock);

/* ---------- playing ---------- */

K_MSGQ_DEFINE(umac_triggers, sizeof(uint8_t), 4, 1);

/* Only touched by the work handler. */
static struct {
    struct sora46_umac macro;
    uint8_t index;
    bool active;
    bool down;
    struct zmk_behavior_binding binding;
} play;

static void play_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(play_work, play_work_handler);

static void play_invoke(bool pressed) {
    struct zmk_behavior_binding_event ev = {
        .layer = zmk_keymap_highest_layer_active(),
        .position = UMAC_POSITION,
        .timestamp = k_uptime_get(),
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };
    int ret = zmk_behavior_invoke_binding(&play.binding, ev, pressed);
    if (ret < 0) {
        LOG_WRN("User macro step %u: %s failed (%d)", play.index, play.binding.behavior_dev, ret);
    }
}

static void play_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    if (play.down) {
        play.down = false;
        play_invoke(false);
        play.index++;
        k_work_reschedule(&play_work, K_MSEC(play.macro.wait_ms));
        return;
    }

    for (;;) {
        if (!play.active) {
            uint8_t slot;
            if (k_msgq_get(&umac_triggers, &slot, K_NO_WAIT) != 0) {
                return;
            }
            k_mutex_lock(&umac_lock, K_FOREVER);
            play.macro = cur[slot];
            k_mutex_unlock(&umac_lock);
            play.index = 0;
            play.active = true;
        }
        if (play.index >= play.macro.count) {
            play.active = false;
            continue;
        }

        const struct sora46_umac_step *s = &play.macro.steps[play.index];
        if (s->behavior_id == SORA46_UMAC_WAIT_ID) {
            play.index++;
            k_work_reschedule(&play_work, K_MSEC(MIN(s->param1, SORA46_UMAC_MAX_WAIT_MS)));
            return;
        }
        const char *name = zmk_behavior_find_behavior_name_from_local_id(s->behavior_id);
        if (!name) {
            LOG_WRN("User macro step %u: behavior %u is gone", play.index, s->behavior_id);
            play.index++;
            continue;
        }
        play.binding = (struct zmk_behavior_binding){
            .behavior_dev = name, .param1 = s->param1, .param2 = s->param2};
        play.down = true;
        play_invoke(true);
        k_work_reschedule(&play_work, K_MSEC(play.macro.tap_ms));
        return;
    }
}

static int umac_pressed(struct zmk_behavior_binding *binding,
                        struct zmk_behavior_binding_event event) {
    if (binding->param1 >= SORA46_UMAC_SLOTS) {
        return -EINVAL;
    }
    uint8_t slot = binding->param1;
    if (k_msgq_put(&umac_triggers, &slot, K_NO_WAIT) != 0) {
        LOG_WRN("User macro %u dropped: too many waiting", slot);
        return ZMK_BEHAVIOR_OPAQUE;
    }
    /* No effect while a step is being timed: the handler takes the next trigger itself. */
    k_work_schedule(&play_work, K_NO_WAIT);
    return ZMK_BEHAVIOR_OPAQUE;
}

static int umac_released(struct zmk_behavior_binding *binding,
                         struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

/* ---------- store (used by the RPC subsystem) ---------- */

static void macro_clear(struct sora46_umac *m) {
    memset(m, 0, sizeof(*m));
    m->wait_ms = m->tap_ms = UMAC_DEFAULT_MS;
}

int sora46_umac_get(uint8_t slot, struct sora46_umac *out) {
    if (slot >= SORA46_UMAC_SLOTS) {
        return -EINVAL;
    }
    k_mutex_lock(&umac_lock, K_FOREVER);
    *out = cur[slot];
    k_mutex_unlock(&umac_lock);
    return 0;
}

int sora46_umac_set(uint8_t slot, const char *name, uint32_t wait_ms, uint32_t tap_ms,
                    uint32_t count) {
    if (slot >= SORA46_UMAC_SLOTS || strlen(name) >= SORA46_UMAC_NAME_LEN) {
        return -EINVAL;
    }
    int ret = 0;
    k_mutex_lock(&umac_lock, K_FOREVER);
    struct sora46_umac *m = &cur[slot];
    if (count > m->count) {
        ret = -EINVAL;
    } else {
        memset(m->name, 0, sizeof(m->name));
        strcpy(m->name, name);
        m->wait_ms = MIN(wait_ms, SORA46_UMAC_MAX_WAIT_MS);
        m->tap_ms = MIN(tap_ms, SORA46_UMAC_MAX_TAP_MS);
        /* Unused steps stay zero, so comparing whole macros works. */
        memset(&m->steps[count], 0, (SORA46_UMAC_STEPS - count) * sizeof(m->steps[0]));
        m->count = count;
    }
    k_mutex_unlock(&umac_lock);
    return ret;
}

int sora46_umac_set_step(uint8_t slot, uint32_t index, const struct sora46_umac_step *step) {
    if (slot >= SORA46_UMAC_SLOTS || index >= SORA46_UMAC_STEPS) {
        return -EINVAL;
    }
    if (step->behavior_id != SORA46_UMAC_WAIT_ID) {
        const char *name = zmk_behavior_find_behavior_name_from_local_id(step->behavior_id);
        if (!name) {
            return -ENODEV;
        }
        if (strcmp(name, DEVICE_DT_NAME(DT_DRV_INST(0))) == 0) {
            return -ELOOP; /* a macro must not start macros */
        }
    }
    int ret = 0;
    k_mutex_lock(&umac_lock, K_FOREVER);
    struct sora46_umac *m = &cur[slot];
    if (index > m->count) {
        ret = -EINVAL;
    } else {
        m->steps[index] = *step;
        if (index == m->count) {
            m->count++;
        }
    }
    k_mutex_unlock(&umac_lock);
    return ret;
}

bool sora46_umac_dirty(void) {
    k_mutex_lock(&umac_lock, K_FOREVER);
    bool dirty = memcmp(cur, saved, sizeof(cur)) != 0;
    k_mutex_unlock(&umac_lock);
    return dirty;
}

int sora46_umac_save(void) {
    int ret = 0;
    char key[12];
    for (uint8_t i = 0; i < SORA46_UMAC_SLOTS; i++) {
        struct sora46_umac m;
        k_mutex_lock(&umac_lock, K_FOREVER);
        bool changed = memcmp(&cur[i], &saved[i], sizeof(m)) != 0;
        m = cur[i];
        k_mutex_unlock(&umac_lock);
        if (!changed) {
            continue;
        }
        snprintf(key, sizeof(key), "s46mac/%u", i);
        int err = m.count == 0 && m.name[0] == '\0' ? settings_delete(key)
                                                    : settings_save_one(key, &m, sizeof(m));
        if (err) {
            LOG_ERR("Saving user macro %u failed (%d)", i, err);
            ret = err;
            continue;
        }
        k_mutex_lock(&umac_lock, K_FOREVER);
        saved[i] = m;
        k_mutex_unlock(&umac_lock);
    }
    return ret;
}

void sora46_umac_discard(void) {
    k_mutex_lock(&umac_lock, K_FOREVER);
    memcpy(cur, saved, sizeof(cur));
    k_mutex_unlock(&umac_lock);
}

static int umac_settings_set(const char *name, size_t len, settings_read_cb read_cb,
                             void *cb_arg) {
    if (!name || strlen(name) != 1 || name[0] < '0' || name[0] >= '0' + SORA46_UMAC_SLOTS) {
        return -ENOENT;
    }
    struct sora46_umac m;
    if (len != sizeof(m)) {
        return -EINVAL; /* layout changed in a newer firmware: leave the slot empty */
    }
    if (read_cb(cb_arg, &m, len) != (ssize_t)len) {
        return -EIO;
    }
    if (m.count > SORA46_UMAC_STEPS || m.name[SORA46_UMAC_NAME_LEN - 1] != '\0') {
        return -EINVAL;
    }
    uint8_t slot = name[0] - '0';
    k_mutex_lock(&umac_lock, K_FOREVER);
    cur[slot] = saved[slot] = m;
    k_mutex_unlock(&umac_lock);
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(sora46_umac, "s46mac", NULL, umac_settings_set, NULL, NULL);

/* ---------- behavior ---------- */

static int umac_init(const struct device *dev) {
    ARG_UNUSED(dev);
    for (int i = 0; i < SORA46_UMAC_SLOTS; i++) {
        macro_clear(&cur[i]);
        macro_clear(&saved[i]);
    }
    return 0;
}

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
static const struct behavior_parameter_value_metadata umac_param1[] = {{
    .display_name = "Macro",
    .type = BEHAVIOR_PARAMETER_VALUE_TYPE_RANGE,
    .range = {.min = 0, .max = SORA46_UMAC_SLOTS - 1},
}};
static const struct behavior_parameter_metadata_set umac_sets[] = {{
    .param1_values = umac_param1,
    .param1_values_len = ARRAY_SIZE(umac_param1),
}};
static const struct behavior_parameter_metadata umac_metadata = {
    .sets = umac_sets,
    .sets_len = ARRAY_SIZE(umac_sets),
};
#endif

static const struct behavior_driver_api umac_api = {
    .binding_pressed = umac_pressed,
    .binding_released = umac_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .parameter_metadata = &umac_metadata,
#endif
};

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1, "only one user macro node");

BEHAVIOR_DT_INST_DEFINE(0, umac_init, NULL, NULL, NULL, POST_KERNEL,
                        CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &umac_api);
