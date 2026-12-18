/*
 * Sora46: gesture mapper (input processor on the central) and the runtime store
 * for gesture bindings and pad settings.
 *
 * - Gesture codes (TPG_CODE_BASE + id) from both pads arrive here, the left pad's
 *   through zmk,input-split. Each id is turned into a behavior binding.
 * - Two-hand gestures (both pads tapped / held together) are recognised here.
 * - Bindings and settings can be changed at runtime (Studio custom RPC) and are
 *   saved with Zephyr settings under "s46tp/".
 * - The left pad's settings live here and are sent to the peripheral through the
 *   "tpcfg" behavior each time the split connection comes up.
 *
 * Copyright (c) 2026 Sora46 / make18sei-beep
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT sora46_tp_gestures

#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>

#include <drivers/input_processor.h>
#include <zmk/behavior.h>
#include <zmk/keymap.h>
#include <zmk/virtual_key_position.h>

#if IS_ENABLED(CONFIG_ZMK_SPLIT) && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/split/central.h>
#define TP_CENTRAL 1
#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
#include <zephyr/bluetooth/conn.h>
#endif
#else
#define TP_CENTRAL 0
#endif

#include <dt-bindings/sora46/tp_gestures.h>
#include <sora46/tp.h>
#include <sora46/tp_store.h>

LOG_MODULE_REGISTER(sora46_tp, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define BOTH_WINDOW_MS 150
#define TPCFG_NAME "tpcfg"
/* Virtual key positions well past the keymap, combos and sensors. */
#define TP_POSITION(pad, id) (ZMK_KEYMAP_LEN + 1000 + (pad) * 64 + (id))

struct stored_binding {
    uint16_t behavior_id;
    uint32_t param1;
    uint32_t param2;
} __packed;

struct pad {
    bool present;
    bool remote;
    const char *name;
    struct zmk_behavior_binding def[TPG_COUNT];
    struct zmk_behavior_binding cur[TPG_COUNT];
    struct zmk_behavior_binding saved[TPG_COUNT];
    struct sora46_tp_settings def_set, set, saved_set;
    /* binding used for a press, so the release matches even if it was changed */
    struct zmk_behavior_binding held[TPG_COUNT];
    bool is_held[TPG_COUNT];
    /* raw values read from flash, converted in the settings commit */
    struct stored_binding loaded[TPG_COUNT];
    bool loaded_bindings, loaded_settings;
    struct sora46_tp_settings loaded_set;
};

static struct pad pads[SORA46_TP_PADS];
static K_MUTEX_DEFINE(tp_lock);
static bool store_ready;

/* ---------- binding helpers ---------- */

static bool binding_empty(const struct zmk_behavior_binding *b) { return b->behavior_dev == NULL; }

static bool binding_eq(const struct zmk_behavior_binding *a, const struct zmk_behavior_binding *b) {
    if (binding_empty(a) || binding_empty(b)) {
        return binding_empty(a) == binding_empty(b);
    }
    return strcmp(a->behavior_dev, b->behavior_dev) == 0 && a->param1 == b->param1 &&
           a->param2 == b->param2;
}

static void invoke(uint8_t p, uint8_t id, const struct zmk_behavior_binding *b, bool pressed) {
    struct zmk_behavior_binding_event ev = {
        .layer = zmk_keymap_highest_layer_active(),
        .position = TP_POSITION(p, id),
        .timestamp = k_uptime_get(),
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };
    int ret = zmk_behavior_invoke_binding(b, ev, pressed);
    if (ret < 0) {
        LOG_WRN("Gesture %u/%u: %s failed (%d)", p, id, b->behavior_dev, ret);
    }
}

static void fire(uint8_t p, uint8_t id, bool pressed) {
    struct pad *pd = &pads[p];
    if (pressed) {
        if (pd->is_held[id]) {
            invoke(p, id, &pd->held[id], false);
            pd->is_held[id] = false;
        }
        if (binding_empty(&pd->cur[id])) {
            return;
        }
        pd->held[id] = pd->cur[id];
        pd->is_held[id] = true;
        invoke(p, id, &pd->held[id], true);
    } else if (pd->is_held[id]) {
        pd->is_held[id] = false;
        invoke(p, id, &pd->held[id], false);
    }
}

static void tick(uint8_t p, uint8_t id) {
    fire(p, id, true);
    fire(p, id, false);
}

/* ---------- two-hand gestures ---------- */

static bool tap_pending[SORA46_TP_PADS], hold_pending[SORA46_TP_PADS];
static bool hold_in_both[SORA46_TP_PADS], both_hold_active;
static struct k_work_delayable tap_wait[SORA46_TP_PADS], hold_wait[SORA46_TP_PADS];

static bool both_assigned(uint8_t id) {
    return pads[0].present && pads[1].present && !binding_empty(&pads[0].cur[id]);
}

static void tap_wait_handler(struct k_work *work) {
    uint8_t p = (struct k_work_delayable *)work == &tap_wait[0] ? 0 : 1;
    k_mutex_lock(&tp_lock, K_FOREVER);
    if (tap_pending[p]) {
        tap_pending[p] = false;
        tick(p, TPG_TAP1);
    }
    k_mutex_unlock(&tp_lock);
}

static void hold_wait_handler(struct k_work *work) {
    uint8_t p = (struct k_work_delayable *)work == &hold_wait[0] ? 0 : 1;
    k_mutex_lock(&tp_lock, K_FOREVER);
    if (hold_pending[p]) {
        hold_pending[p] = false;
        fire(p, TPG_HOLD1, true);
    }
    k_mutex_unlock(&tp_lock);
}

static void tap1_with_both(uint8_t p) {
    uint8_t o = 1 - p;
    if (tap_pending[o]) {
        tap_pending[o] = false;
        k_work_cancel_delayable(&tap_wait[o]);
        tick(0, TPG_BOTH_TAP);
    } else {
        tap_pending[p] = true;
        k_work_reschedule(&tap_wait[p], K_MSEC(BOTH_WINDOW_MS));
    }
}

static void hold1_with_both(uint8_t p, bool pressed) {
    uint8_t o = 1 - p;
    if (pressed) {
        if (hold_pending[o]) {
            hold_pending[o] = false;
            k_work_cancel_delayable(&hold_wait[o]);
            hold_in_both[p] = hold_in_both[o] = true;
            both_hold_active = true;
            fire(0, TPG_BOTH_HOLD, true);
        } else {
            hold_pending[p] = true;
            k_work_reschedule(&hold_wait[p], K_MSEC(BOTH_WINDOW_MS));
        }
        return;
    }
    if (hold_in_both[p]) {
        hold_in_both[p] = false;
        if (both_hold_active) {
            both_hold_active = false;
            fire(0, TPG_BOTH_HOLD, false);
        }
        return;
    }
    if (hold_pending[p]) {
        hold_pending[p] = false;
        k_work_cancel_delayable(&hold_wait[p]);
        tick(p, TPG_HOLD1);
        return;
    }
    fire(p, TPG_HOLD1, false);
}

static void on_gesture(uint8_t p, uint8_t id, bool value) {
    k_mutex_lock(&tp_lock, K_FOREVER);
    if (id == TPG_TAP1 && both_assigned(TPG_BOTH_TAP)) {
        if (value) {
            tap1_with_both(p);
        }
    } else if (id == TPG_HOLD1 && (both_assigned(TPG_BOTH_HOLD) || hold_in_both[p])) {
        hold1_with_both(p, value);
    } else {
        fire(p, id, value);
    }
    k_mutex_unlock(&tp_lock);
}

/*
 * Gestures arrive on the input thread, but behaviors must run on the system work queue
 * like every other key of ZMK: the input thread's stack is small (a key press goes all
 * the way down to the USB/BLE report and overflowed it, which froze the keyboard), and
 * the HID report state is not protected against two threads.
 */
struct gesture_event {
    uint8_t pad;
    uint8_t id;
    bool pressed;
};

K_MSGQ_DEFINE(gesture_events, sizeof(struct gesture_event), 64, 1);
static atomic_t gesture_overflow;

static void gesture_work_handler(struct k_work *work) {
    struct gesture_event e;
    while (k_msgq_get(&gesture_events, &e, K_NO_WAIT) == 0) {
        on_gesture(e.pad, e.id, e.pressed);
    }
    if (atomic_clear(&gesture_overflow)) {
        /* A release may have been lost: let go of everything rather than leave a key down. */
        LOG_WRN("Gesture queue overflowed");
        k_mutex_lock(&tp_lock, K_FOREVER);
        for (uint8_t p = 0; p < SORA46_TP_PADS; p++) {
            for (uint8_t id = 0; id < TPG_COUNT; id++) {
                fire(p, id, false);
            }
        }
        k_mutex_unlock(&tp_lock);
    }
}
static K_WORK_DEFINE(gesture_work, gesture_work_handler);

/* Never waits: the work queue may itself be waiting for room in the input queue. */
static void queue_gesture(uint8_t pad, uint8_t id, bool pressed) {
    if (id == TPG_TOUCH) {
        return; /* not bindable; kept for future use */
    }
    struct gesture_event e = {.pad = pad, .id = id, .pressed = pressed};
    if (k_msgq_put(&gesture_events, &e, K_NO_WAIT) != 0) {
        atomic_set(&gesture_overflow, 1);
    }
    k_work_submit(&gesture_work);
}

/* ---------- input processor ---------- */

struct tpg_config {
    uint8_t pad;
};

static int tpg_handle_event(const struct device *dev, struct input_event *event, uint32_t param1,
                            uint32_t param2, struct zmk_input_processor_state *state) {
    if (event->type != INPUT_EV_KEY || event->code < TPG_CODE_BASE ||
        event->code >= TPG_CODE_BASE + TPG_COUNT) {
        return ZMK_INPUT_PROC_CONTINUE;
    }
    const struct tpg_config *cfg = dev->config;
    queue_gesture(cfg->pad, event->code - TPG_CODE_BASE, event->value != 0);
    return ZMK_INPUT_PROC_STOP;
}

static const struct zmk_input_processor_driver_api tpg_api = {
    .handle_event = tpg_handle_event,
};

/* ---------- applying settings ---------- */

static bool remote_connected;

#if TP_CENTRAL
static uint8_t push_next;
static uint8_t push_retries;
static struct k_work_delayable push_work;

static int remote_send(uint8_t id, uint16_t value) {
    struct zmk_behavior_binding b = {
        .behavior_dev = TPCFG_NAME,
        .param1 = id,
        .param2 = value,
    };
    struct zmk_behavior_binding_event ev = {
        .layer = 0,
        .position = TP_POSITION(1, 63),
        .timestamp = k_uptime_get(),
        .source = 0,
    };
    return zmk_split_central_invoke_behavior(0, &b, ev, true);
}

/* Sends the left pad's settings one by one, so the split command queue never overflows. */
static void push_work_handler(struct k_work *work) {
    if (!remote_connected || !pads[1].present) {
        return;
    }
    k_mutex_lock(&tp_lock, K_FOREVER);
    uint16_t v = pads[1].set.v[push_next];
    k_mutex_unlock(&tp_lock);

    int ret = remote_send(push_next, v);
    if (ret < 0) {
        if (++push_retries > 30) {
            LOG_WRN("Giving up sending left pad settings (%d)", ret);
            return;
        }
        k_work_reschedule(&push_work, K_MSEC(1000));
        return;
    }
    push_retries = 0;
    if (++push_next < TPS_COUNT) {
        k_work_reschedule(&push_work, K_MSEC(40));
    } else {
        LOG_INF("Left pad settings sent");
    }
}

static void push_all_remote(k_timeout_t delay) {
    push_next = 1;
    push_retries = 0;
    k_work_reschedule(&push_work, delay);
}
#endif

static void apply_setting(uint8_t p, uint8_t id) {
    struct pad *pd = &pads[p];
    if (!pd->remote) {
        sora46_tp_set(sora46_tp_local_device(), id, pd->set.v[id]);
        return;
    }
#if TP_CENTRAL
    if (remote_connected && !k_work_delayable_is_pending(&push_work)) {
        if (remote_send(id, pd->set.v[id]) < 0) {
            push_all_remote(K_MSEC(500));
        }
    }
#endif
}

static void apply_all_settings(uint8_t p) {
    if (!pads[p].present) {
        return;
    }
    if (pads[p].remote) {
#if TP_CENTRAL
        if (remote_connected) {
            push_all_remote(K_NO_WAIT);
        }
#endif
        return;
    }
    for (uint8_t id = 1; id < TPS_COUNT; id++) {
        apply_setting(p, id);
    }
}

#if TP_CENTRAL && IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
/* On the central, the connection where we are the BLE central is the split link. */
static void tp_connected(struct bt_conn *conn, uint8_t err) {
    struct bt_conn_info info;
    if (err || bt_conn_get_info(conn, &info) || info.role != BT_CONN_ROLE_CENTRAL) {
        return;
    }
    remote_connected = true;
    if (store_ready) {
        push_all_remote(K_MSEC(2500)); /* give the split service time to be discovered */
    }
}

static void tp_disconnected(struct bt_conn *conn, uint8_t reason) {
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) || info.role != BT_CONN_ROLE_CENTRAL) {
        return;
    }
    remote_connected = false;
}

BT_CONN_CB_DEFINE(sora46_tp_conn_cb) = {
    .connected = tp_connected,
    .disconnected = tp_disconnected,
};
#endif

/* ---------- store API (used by the RPC subsystem) ---------- */

bool sora46_tp_pad_present(uint8_t pad) { return pad < SORA46_TP_PADS && pads[pad].present; }

bool sora46_tp_pad_connected(uint8_t pad) {
    if (!sora46_tp_pad_present(pad)) {
        return false;
    }
    return pads[pad].remote ? remote_connected : true;
}

const char *sora46_tp_pad_name(uint8_t pad) {
    return sora46_tp_pad_present(pad) && pads[pad].name ? pads[pad].name : "";
}

int sora46_tp_get_binding(uint8_t pad, uint8_t gesture, struct sora46_tp_rpc_binding *out) {
    if (!sora46_tp_pad_present(pad) || gesture >= TPG_COUNT) {
        return -EINVAL;
    }
    k_mutex_lock(&tp_lock, K_FOREVER);
    const struct zmk_behavior_binding *b = &pads[pad].cur[gesture];
    if (binding_empty(b)) {
        *out = (struct sora46_tp_rpc_binding){.behavior_id = SORA46_TP_NO_BEHAVIOR};
    } else {
        *out = (struct sora46_tp_rpc_binding){
            .behavior_id = zmk_behavior_get_local_id(b->behavior_dev),
            .param1 = b->param1,
            .param2 = b->param2,
        };
    }
    k_mutex_unlock(&tp_lock);
    return 0;
}

int sora46_tp_set_binding(uint8_t pad, uint8_t gesture, const struct sora46_tp_rpc_binding *in) {
    if (!sora46_tp_pad_present(pad) || gesture >= TPG_COUNT || gesture == TPG_TOUCH) {
        return -EINVAL;
    }
    struct zmk_behavior_binding b = {0};
    if (in->behavior_id != SORA46_TP_NO_BEHAVIOR) {
        const char *name = zmk_behavior_find_behavior_name_from_local_id(in->behavior_id);
        if (!name) {
            return -ENODEV;
        }
        b.behavior_dev = name;
        b.param1 = in->param1;
        b.param2 = in->param2;
    }
    k_mutex_lock(&tp_lock, K_FOREVER);
    pads[pad].cur[gesture] = b;
    k_mutex_unlock(&tp_lock);
    return 0;
}

int sora46_tp_get_pad_settings(uint8_t pad, struct sora46_tp_settings *out) {
    if (!sora46_tp_pad_present(pad)) {
        return -EINVAL;
    }
    k_mutex_lock(&tp_lock, K_FOREVER);
    *out = pads[pad].set;
    k_mutex_unlock(&tp_lock);
    return 0;
}

int sora46_tp_set_pad_setting(uint8_t pad, uint8_t id, uint32_t value) {
    uint16_t v;
    if (!sora46_tp_pad_present(pad) || !sora46_tp_setting_clamp(id, value, &v)) {
        return -EINVAL;
    }
    k_mutex_lock(&tp_lock, K_FOREVER);
    pads[pad].set.v[id] = v;
    k_mutex_unlock(&tp_lock);
    apply_setting(pad, id);
    return 0;
}

bool sora46_tp_dirty(void) {
    bool dirty = false;
    k_mutex_lock(&tp_lock, K_FOREVER);
    for (int p = 0; p < SORA46_TP_PADS && !dirty; p++) {
        struct pad *pd = &pads[p];
        if (!pd->present) {
            continue;
        }
        if (memcmp(&pd->set, &pd->saved_set, sizeof(pd->set)) != 0) {
            dirty = true;
        }
        for (int i = 0; i < TPG_COUNT && !dirty; i++) {
            dirty = !binding_eq(&pd->cur[i], &pd->saved[i]);
        }
    }
    k_mutex_unlock(&tp_lock);
    return dirty;
}

int sora46_tp_save(void) {
    int ret = 0;
    char key[16];
    for (uint8_t p = 0; p < SORA46_TP_PADS; p++) {
        struct pad *pd = &pads[p];
        if (!pd->present) {
            continue;
        }
        struct stored_binding sb[TPG_COUNT];
        struct sora46_tp_settings set;
        k_mutex_lock(&tp_lock, K_FOREVER);
        for (int i = 0; i < TPG_COUNT; i++) {
            const struct zmk_behavior_binding *b = &pd->cur[i];
            sb[i] = (struct stored_binding){
                .behavior_id = binding_empty(b) ? SORA46_TP_NO_BEHAVIOR
                                                : zmk_behavior_get_local_id(b->behavior_dev),
                .param1 = b->param1,
                .param2 = b->param2,
            };
        }
        set = pd->set;
        k_mutex_unlock(&tp_lock);

        snprintf(key, sizeof(key), "s46tp/b%u", p);
        int err = settings_save_one(key, sb, sizeof(sb));
        snprintf(key, sizeof(key), "s46tp/s%u", p);
        if (!err) {
            err = settings_save_one(key, &set, sizeof(set));
        }
        if (err) {
            LOG_ERR("Saving pad %u failed (%d)", p, err);
            ret = err;
            continue;
        }
        k_mutex_lock(&tp_lock, K_FOREVER);
        memcpy(pd->saved, pd->cur, sizeof(pd->saved));
        pd->saved_set = set;
        k_mutex_unlock(&tp_lock);
    }
    return ret;
}

int sora46_tp_discard(void) {
    for (uint8_t p = 0; p < SORA46_TP_PADS; p++) {
        struct pad *pd = &pads[p];
        if (!pd->present) {
            continue;
        }
        k_mutex_lock(&tp_lock, K_FOREVER);
        memcpy(pd->cur, pd->saved, sizeof(pd->cur));
        pd->set = pd->saved_set;
        k_mutex_unlock(&tp_lock);
        apply_all_settings(p);
    }
    return 0;
}

int sora46_tp_reset(uint8_t pad) {
    if (!sora46_tp_pad_present(pad)) {
        return -EINVAL;
    }
    struct pad *pd = &pads[pad];
    k_mutex_lock(&tp_lock, K_FOREVER);
    memcpy(pd->cur, pd->def, sizeof(pd->cur));
    pd->set = pd->def_set;
    k_mutex_unlock(&tp_lock);
    apply_all_settings(pad);
    return 0;
}

/* ---------- settings storage ---------- */

static int tp_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (!name || strlen(name) != 2 || (name[0] != 'b' && name[0] != 's') || name[1] < '0' ||
        name[1] >= '0' + SORA46_TP_PADS) {
        return -ENOENT;
    }
    struct pad *pd = &pads[name[1] - '0'];
    if (name[0] == 'b') {
        if (len != sizeof(pd->loaded)) {
            return -EINVAL;
        }
        if (read_cb(cb_arg, pd->loaded, len) <= 0) {
            return -EIO;
        }
        pd->loaded_bindings = true;
    } else {
        if (len != sizeof(pd->loaded_set)) {
            return -EINVAL; /* layout changed in a newer firmware: keep the defaults */
        }
        if (read_cb(cb_arg, &pd->loaded_set, len) <= 0) {
            return -EIO;
        }
        pd->loaded_settings = true;
    }
    return 0;
}

static int tp_settings_commit(void) {
    for (uint8_t p = 0; p < SORA46_TP_PADS; p++) {
        struct pad *pd = &pads[p];
        if (!pd->present) {
            continue;
        }
        k_mutex_lock(&tp_lock, K_FOREVER);
        if (pd->loaded_bindings) {
            pd->loaded_bindings = false;
            for (int i = 0; i < TPG_COUNT; i++) {
                const struct stored_binding *sb = &pd->loaded[i];
                struct zmk_behavior_binding b = {0};
                if (sb->behavior_id != SORA46_TP_NO_BEHAVIOR) {
                    b.behavior_dev = zmk_behavior_find_behavior_name_from_local_id(sb->behavior_id);
                    if (!b.behavior_dev) {
                        LOG_WRN("Pad %u gesture %d: behavior %u is gone", p, i, sb->behavior_id);
                        b = pd->def[i];
                    } else {
                        b.param1 = sb->param1;
                        b.param2 = sb->param2;
                    }
                }
                pd->cur[i] = pd->saved[i] = b;
            }
        }
        if (pd->loaded_settings) {
            pd->loaded_settings = false;
            for (uint8_t id = 1; id < TPS_COUNT; id++) {
                uint16_t v;
                if (sora46_tp_setting_clamp(id, pd->loaded_set.v[id], &v)) {
                    pd->set.v[id] = v;
                }
            }
            pd->saved_set = pd->set;
        }
        k_mutex_unlock(&tp_lock);
        apply_all_settings(p);
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(sora46_tp, "s46tp", NULL, tp_settings_set, tp_settings_commit,
                               NULL);

/* ---------- devicetree instances ---------- */

struct tpg_defaults {
    uint8_t pad;
    const char *label;
    size_t count;
    const uint16_t *codes;
    const struct zmk_behavior_binding *bindings;
    struct sora46_tp_settings set;
};

static struct tpg_defaults tpg_defaults_list[DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT)];
static uint8_t tpg_defaults_count;

static int tpg_init(const struct device *dev) {
    ARG_UNUSED(dev);
    return 0;
}

#define TPG_INST(n)                                                                                \
    BUILD_ASSERT(DT_INST_PROP(n, pad) < SORA46_TP_PADS, "pad must be 0 or 1");                     \
    static const uint16_t tpg_codes_##n[] = DT_INST_PROP_OR(n, codes, {});                         \
    static const struct zmk_behavior_binding tpg_bindings_##n[] = {COND_CODE_1(                    \
        DT_INST_NODE_HAS_PROP(n, bindings),                                                        \
        (LISTIFY(DT_INST_PROP_LEN(n, bindings), ZMK_KEYMAP_EXTRACT_BINDING, (, ), DT_DRV_INST(n))), \
        ())};                                                                                      \
    static const struct tpg_config tpg_config_##n = {.pad = DT_INST_PROP(n, pad)};                 \
    static int tpg_register_##n(void) {                                                            \
        struct tpg_defaults *d = &tpg_defaults_list[tpg_defaults_count++];                         \
        d->pad = DT_INST_PROP(n, pad);                                                             \
        d->label = DT_INST_PROP_OR(n, label, NULL);                                                \
        d->count = MIN(ARRAY_SIZE(tpg_codes_##n), ARRAY_SIZE(tpg_bindings_##n));                   \
        d->codes = tpg_codes_##n;                                                                  \
        d->bindings = tpg_bindings_##n;                                                            \
        sora46_tp_settings_defaults(&d->set, DT_INST_PROP(n, one_finger_tap),                      \
                                    DT_INST_PROP(n, two_finger_tap),                               \
                                    DT_INST_PROP(n, press_and_hold), DT_INST_PROP(n, scroll),      \
                                    DT_INST_PROP(n, press_and_hold_time),                          \
                                    DT_INST_PROP(n, natural_scroll_x),                             \
                                    DT_INST_PROP(n, natural_scroll_y),                             \
                                    DT_INST_PROP(n, gesture_families));                            \
        return 0;                                                                                  \
    }                                                                                              \
    SYS_INIT(tpg_register_##n, POST_KERNEL, 0);                                                    \
    DEVICE_DT_INST_DEFINE(n, tpg_init, NULL, NULL, &tpg_config_##n, POST_KERNEL,                   \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &tpg_api);

DT_INST_FOREACH_STATUS_OKAY(TPG_INST)

/* Runs after all drivers (so the local pad's defaults can be read) and before
 * main() loads the saved settings. */
static int tp_store_init(void) {
    for (int p = 0; p < SORA46_TP_PADS; p++) {
        k_work_init_delayable(&tap_wait[p], tap_wait_handler);
        k_work_init_delayable(&hold_wait[p], hold_wait_handler);
    }
#if TP_CENTRAL
    k_work_init_delayable(&push_work, push_work_handler);
#endif

    for (int i = 0; i < tpg_defaults_count; i++) {
        const struct tpg_defaults *d = &tpg_defaults_list[i];
        struct pad *pd = &pads[d->pad];
        pd->present = true;
        pd->name = d->label;
        for (size_t k = 0; k < d->count; k++) {
            if (d->codes[k] < TPG_COUNT) {
                pd->def[d->codes[k]] = d->bindings[k];
            }
        }
        const struct device *local = d->pad == 0 ? sora46_tp_local_device() : NULL;
        if (local && device_is_ready(local)) {
            pd->remote = false;
            sora46_tp_get_all(local, &pd->def_set);
        } else {
            pd->remote = d->pad != 0;
            pd->def_set = d->set;
        }
        memcpy(pd->cur, pd->def, sizeof(pd->cur));
        memcpy(pd->saved, pd->def, sizeof(pd->saved));
        pd->set = pd->saved_set = pd->def_set;
    }
    store_ready = true;
#if TP_CENTRAL
    if (remote_connected && pads[1].present) {
        push_all_remote(K_MSEC(2500));
    }
#endif
    return 0;
}

SYS_INIT(tp_store_init, APPLICATION, 99);

#else /* no sora46,tp-gestures instance */

bool sora46_tp_pad_present(uint8_t pad) { return false; }
bool sora46_tp_pad_connected(uint8_t pad) { return false; }
const char *sora46_tp_pad_name(uint8_t pad) { return ""; }
int sora46_tp_get_binding(uint8_t pad, uint8_t gesture, struct sora46_tp_rpc_binding *out) {
    return -ENODEV;
}
int sora46_tp_set_binding(uint8_t pad, uint8_t gesture, const struct sora46_tp_rpc_binding *in) {
    return -ENODEV;
}
int sora46_tp_get_pad_settings(uint8_t pad, struct sora46_tp_settings *out) { return -ENODEV; }
int sora46_tp_set_pad_setting(uint8_t pad, uint8_t id, uint32_t value) { return -ENODEV; }
bool sora46_tp_dirty(void) { return false; }
int sora46_tp_save(void) { return 0; }
int sora46_tp_discard(void) { return 0; }
int sora46_tp_reset(uint8_t pad) { return -ENODEV; }

#endif
