/*
 * Copyright (c) 2025 Mariano Uvalle
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT azoteq_iqs5xx

#include <stdlib.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "iqs5xx.h"

LOG_MODULE_REGISTER(iqs5xx, CONFIG_INPUT_LOG_LEVEL);

static int iqs5xx_read_reg16(const struct device *dev, uint16_t reg, uint16_t *val) {
    const struct iqs5xx_config *config = dev->config;
    uint8_t buf[2];
    uint8_t reg_buf[2] = {reg >> 8, reg & 0xFF};
    int ret;

    ret = i2c_write_read_dt(&config->i2c, reg_buf, sizeof(reg_buf), buf, sizeof(buf));
    if (ret < 0) {
        return ret;
    }

    *val = (buf[0] << 8) | buf[1];
    return 0;
}

static int iqs5xx_write_reg16(const struct device *dev, uint16_t reg, uint16_t val) {
    const struct iqs5xx_config *config = dev->config;
    uint8_t buf[4] = {reg >> 8, reg & 0xFF, val >> 8, val & 0xFF};

    return i2c_write_dt(&config->i2c, buf, sizeof(buf));
}

static int iqs5xx_read_reg8(const struct device *dev, uint16_t reg, uint8_t *val) {
    const struct iqs5xx_config *config = dev->config;
    uint8_t reg_buf[2] = {reg >> 8, reg & 0xFF};

    return i2c_write_read_dt(&config->i2c, reg_buf, sizeof(reg_buf), val, 1);
}

static int iqs5xx_write_reg8(const struct device *dev, uint16_t reg, uint8_t val) {
    const struct iqs5xx_config *config = dev->config;
    uint8_t buf[3] = {reg >> 8, reg & 0xFF, val};

    return i2c_write_dt(&config->i2c, buf, sizeof(buf));
}

static int iqs5xx_end_comm_window(const struct device *dev) {
    const struct iqs5xx_config *config = dev->config;
    uint8_t buf[3] = {IQS5XX_END_COMM_WINDOW >> 8, IQS5XX_END_COMM_WINDOW & 0xFF, 0x00};

    return i2c_write_dt(&config->i2c, buf, sizeof(buf));
}

static void iqs5xx_button_release_work_handler(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct iqs5xx_data *data = CONTAINER_OF(dwork, struct iqs5xx_data, button_release_work);

    // TODO: This loop should only deactivate one button.
    // Log a warning when that is not the case.
    for (int i = 0; i < 3; i++) {
        LOG_INF("Releasing synthetic button");
        if (data->buttons_pressed & BIT(i)) {
            input_report_key(data->dev, INPUT_BTN_0 + i, 0, true, K_FOREVER);
            // Turn off the bit.
            // NOTE: This is a potential race.
            data->buttons_pressed &= ~BIT(i);
        }
    }
}

static int iqs5xx_setup_device(const struct device *dev);

static int iqs5xx_read_block(const struct device *dev, uint16_t reg, uint8_t *buf, size_t len) {
    const struct iqs5xx_config *config = dev->config;
    uint8_t reg_buf[2] = {reg >> 8, reg & 0xFF};

    return i2c_write_read_dt(&config->i2c, reg_buf, sizeof(reg_buf), buf, len);
}

#define BE16(p) ((int16_t)(((uint16_t)(p)[0] << 8) | (p)[1]))

static void iqs5xx_press_button(const struct device *dev, uint16_t button_code) {
    struct iqs5xx_data *data = dev->data;

    // Cancel any pending release.
    k_work_cancel_delayable(&data->button_release_work);
    // Press the button immediately, release after 100ms.
    input_report_key(dev, button_code, 1, true, K_FOREVER);
    data->buttons_pressed |= BIT(button_code - INPUT_BTN_0);
    k_work_schedule(&data->button_release_work, K_MSEC(100));
}

static void iqs5xx_work_handler(struct k_work *work) {
    struct iqs5xx_data *data = CONTAINER_OF(work, struct iqs5xx_data, work);
    const struct device *dev = data->dev;
    const struct iqs5xx_config *config = dev->config;
    const uint16_t *set = data->settings.v;
    uint8_t buf[IQS5XX_FRAME_LEN];
    int ret;

    // The device only answers I2C inside its communication window (RDY high).
    // When there is no reset GPIO, the setup done at boot can be rejected
    // (NACK), so (re)do it here, where we know the window is open.
    // Also redo it when chip settings were changed at runtime.
    if (!data->initialized || data->reconfigure) {
        ret = iqs5xx_setup_device(dev); // ends the communication window itself
        if (ret < 0) {
            LOG_WRN("Setup in RDY window failed, retrying on next RDY: %d", ret);
            iqs5xx_end_comm_window(dev);
            return;
        }
        data->initialized = true;
        data->reconfigure = false;
        LOG_INF("IQS5xx trackpad (re)configured (in RDY window)");
        return;
    }

    // One burst read: gesture events, system info, finger count, relative XY, fingers 1-3.
    ret = iqs5xx_read_block(dev, IQS5XX_FRAME_START, buf, sizeof(buf));
    if (ret < 0) {
        LOG_ERR("Failed to read frame: %d", ret);
        goto end_comm;
    }
#define AT(reg) (&buf[(reg) - IQS5XX_FRAME_START])
    struct iqs5xx_frame fr = {
        .gesture_events_0 = *AT(IQS5XX_GESTURE_EVENTS_0),
        .gesture_events_1 = *AT(IQS5XX_GESTURE_EVENTS_1),
        .sys_info_1 = *AT(IQS5XX_SYSTEM_INFO_1),
        .num_fingers = *AT(IQS5XX_NUM_FINGERS),
        .rel_x = BE16(AT(IQS5XX_REL_X)),
        .rel_y = BE16(AT(IQS5XX_REL_Y)),
    };
    for (int i = 0; i < 3; i++) {
        const uint8_t *f = AT(IQS5XX_ABS_X + i * IQS5XX_FINGER_BLOCK);
        fr.f[i].x = BE16(f);
        fr.f[i].y = BE16(f + 2);
    }
    uint8_t sys_info_0 = *AT(IQS5XX_SYSTEM_INFO_0);
#undef AT

    // Handle reset indication.
    if (sys_info_0 & IQS5XX_SHOW_RESET) {
        LOG_INF("Device reset detected");
        // Acknowledge reset.
        iqs5xx_write_reg8(dev, IQS5XX_SYSTEM_CONTROL_0, IQS5XX_ACK_RESET);
        // A device reset drops our configuration: set it up again on the next RDY.
        data->initialized = false;
        goto end_comm;
    }

    // Our own gestures (three fingers, corners, edges, pinch). May suppress cursor/scroll.
    bool suppress = config->gesture_events ? iqs5xx_gestures_frame(dev, &fr) : false;

    bool tp_movement = (fr.sys_info_1 & IQS5XX_TP_MOVEMENT) != 0;
    bool scroll = (fr.gesture_events_1 & IQS5XX_SCROLL) != 0;
    if (!scroll) {
        // Clear accumulators if we're not actively scrolling.
        data->scroll_x_acc = 0;
        data->scroll_y_acc = 0;
    }

    bool tap1 = (fr.gesture_events_0 & IQS5XX_SINGLE_TAP) != 0;
    bool tap2 = (fr.gesture_events_1 & IQS5XX_TWO_FINGER_TAP) != 0;
    bool hold_became_active = (fr.gesture_events_0 & IQS5XX_PRESS_AND_HOLD) && !data->active_hold;
    bool hold_released = !(fr.gesture_events_0 & IQS5XX_PRESS_AND_HOLD) && data->active_hold;

    if (config->gesture_events) {
        // Chip one-finger swipes (only when that family is on).
        if (set[TPS_GESTURES] & TPG_FAMILY_SWIPE1) {
            if (fr.gesture_events_0 & IQS5XX_SWIPE_LEFT) {
                iqs5xx_report_gesture_tick(dev, TPG_SWIPE1_LEFT);
            } else if (fr.gesture_events_0 & IQS5XX_SWIPE_RIGHT) {
                iqs5xx_report_gesture_tick(dev, TPG_SWIPE1_RIGHT);
            } else if (fr.gesture_events_0 & IQS5XX_SWIPE_UP) {
                iqs5xx_report_gesture_tick(dev, TPG_SWIPE1_UP);
            } else if (fr.gesture_events_0 & IQS5XX_SWIPE_DOWN) {
                iqs5xx_report_gesture_tick(dev, TPG_SWIPE1_DOWN);
            }
        }
        if ((tap1 || tap2) && k_uptime_get() < data->g.drop_tap_until) {
            tap1 = tap2 = false; // already reported as a corner / three-finger tap
        }
        if (hold_became_active && iqs5xx_gestures_block_hold(dev)) {
            hold_became_active = false; // corner hold has priority
        }
    }

    // Handle movement and gestures.
    //
    // Each one of these branches needs to send the last report it makes as
    // sync to ensure that the input subsystem processes things in order.
    if (hold_became_active) {
        LOG_INF("Hold became active");
        if (config->gesture_events) {
            iqs5xx_report_gesture(dev, TPG_HOLD1, 1);
        } else {
            input_report_key(dev, LEFT_BUTTON_CODE, 1, true, K_FOREVER);
        }
        data->active_hold = true;
    } else if (hold_released) {
        LOG_INF("Hold became inactive");
        if (config->gesture_events) {
            iqs5xx_report_gesture(dev, TPG_HOLD1, 0);
        } else {
            input_report_key(dev, LEFT_BUTTON_CODE, 0, true, K_FOREVER);
        }
        data->active_hold = false;
    } else if (tap1 || tap2) {
        if (config->gesture_events) {
            iqs5xx_report_gesture_tick(dev, tap1 ? TPG_TAP1 : TPG_TAP2);
        } else {
            iqs5xx_press_button(dev, tap1 ? INPUT_BTN_0 : INPUT_BTN_1);
        }
    } else if (scroll && !suppress) {
        int16_t scroll_div = MAX(set[TPS_SCROLL_DIV], 1);
        int16_t rel_x = fr.rel_x, rel_y = fr.rel_y;

        // An axis used for two-finger swipes does not scroll.
        bool turned = set[TPS_ORIENT] & 1; // swipes use the rotated axes, the chip does not
        if (config->gesture_events) {
            if (set[TPS_GESTURES] & (turned ? TPG_FAMILY_SWIPE2_Y : TPG_FAMILY_SWIPE2_X)) {
                rel_x = 0;
            }
            if (set[TPS_GESTURES] & (turned ? TPG_FAMILY_SWIPE2_X : TPG_FAMILY_SWIPE2_Y)) {
                rel_y = 0;
            }
        }

        // Only one scrolling direction is valid at a time.
        if (rel_x != 0) {
            // By default the x axis is already "natural".
            if (!(set[TPS_NATURAL_SCROLL] & BIT(0))) {
                rel_x *= -1;
            }
            data->scroll_x_acc += rel_x;
            if (abs(data->scroll_x_acc) >= scroll_div) {
                input_report_rel(dev, INPUT_REL_HWHEEL, data->scroll_x_acc / scroll_div, true,
                                 K_FOREVER);
                data->scroll_x_acc %= scroll_div;
            }
        } else if (rel_y != 0) {
            if (set[TPS_NATURAL_SCROLL] & BIT(1)) {
                rel_y *= -1;
            }
            data->scroll_y_acc += rel_y;
            if (abs(data->scroll_y_acc) >= scroll_div) {
                input_report_rel(dev, INPUT_REL_WHEEL, data->scroll_y_acc / scroll_div, true,
                                 K_FOREVER);
                data->scroll_y_acc %= scroll_div;
            }
        }
    } else if (tp_movement && !scroll && !suppress) {
        if (fr.rel_x != 0 || fr.rel_y != 0) {
            input_report_rel(dev, INPUT_REL_X, fr.rel_x, false, K_FOREVER);
            input_report_rel(dev, INPUT_REL_Y, fr.rel_y, true, K_FOREVER);
        }
    }

end_comm:
    // End communication window.
    iqs5xx_end_comm_window(dev);
}

static void iqs5xx_rdy_handler(const struct device *port, struct gpio_callback *cb,
                               gpio_port_pins_t pins) {
    struct iqs5xx_data *data = CONTAINER_OF(cb, struct iqs5xx_data, rdy_cb);

    k_work_submit(&data->work);
}

static int iqs5xx_setup_device(const struct device *dev) {
    const struct iqs5xx_config *config = dev->config;
    int ret;

    // Enable event mode and trackpad events.
    ret = iqs5xx_write_reg8(dev, IQS5XX_SYSTEM_CONFIG_1,
                            IQS5XX_EVENT_MODE | IQS5XX_TP_EVENT | IQS5XX_GESTURE_EVENT);
    if (ret < 0) {
        LOG_ERR("Failed to configure event mode: %d", ret);
        return ret;
    }

    ret = iqs5xx_write_reg8(dev, IQS5XX_BOTTOM_BETA, config->bottom_beta);
    if (ret < 0) {
        LOG_ERR("Failed to set bottom beta: %d", ret);
        return ret;
    }

    ret = iqs5xx_write_reg8(dev, IQS5XX_STATIONARY_THRESH, config->stationary_threshold);
    if (ret < 0) {
        LOG_ERR("Failed to set bottom stationary threshold: %d", ret);
        return ret;
    }

    // TODO: Expose these through dts bindings.
    // Set filter settings with:
    // - IIR filter enabled
    // - MAV filter enabled
    // - IIR select disabled (dynamic IIR)
    // - ALP count filter enabled
    ret = iqs5xx_write_reg8(dev, IQS5XX_FILTER_SETTINGS,
                            IQS5XX_IIR_FILTER | IQS5XX_MAV_FILTER | IQS5XX_ALP_COUNT_FILTER);
    if (ret < 0) {
        LOG_ERR("Failed to configure filter settings: %d", ret);
        return ret;
    }

    struct iqs5xx_data *data = dev->data;
    const uint16_t *set = data->settings.v;

    uint8_t single_finger_gestures = 0;
    single_finger_gestures |= set[TPS_ONE_FINGER_TAP] ? IQS5XX_SINGLE_TAP : 0;
    single_finger_gestures |= set[TPS_PRESS_AND_HOLD] ? IQS5XX_PRESS_AND_HOLD : 0;
    if (config->gesture_events && (set[TPS_GESTURES] & TPG_FAMILY_SWIPE1)) {
        single_finger_gestures |=
            IQS5XX_SWIPE_LEFT | IQS5XX_SWIPE_RIGHT | IQS5XX_SWIPE_UP | IQS5XX_SWIPE_DOWN;
    }
    // Configure single finger gestures.
    ret = iqs5xx_write_reg8(dev, IQS5XX_SINGLE_FINGER_GESTURES_CONF, single_finger_gestures);
    if (ret < 0) {
        LOG_ERR("Failed to configure single finger gestures: %d", ret);
        return ret;
    }

    // Configure the hold time for the press and hold gesture.
    ret = iqs5xx_write_reg16(dev, IQS5XX_HOLD_TIME, set[TPS_HOLD_TIME]);
    if (ret < 0) {
        LOG_ERR("Failed to configure the hold time: %d", ret);
        return ret;
    }

    uint8_t two_finger_gestures = 0;
    two_finger_gestures |= set[TPS_TWO_FINGER_TAP] ? IQS5XX_TWO_FINGER_TAP : 0;
    two_finger_gestures |= set[TPS_SCROLL] ? IQS5XX_SCROLL : 0;
    // Configure multi finger gestures.
    ret = iqs5xx_write_reg8(dev, IQS5XX_MULTI_FINGER_GESTURES_CONF, two_finger_gestures);
    if (ret < 0) {
        LOG_ERR("Failed to configure multi finger gestures: %d", ret);
        return ret;
    }

    // Configure axes.
    uint8_t xy_config = 0;
    xy_config |= config->flip_x ? IQS5XX_FLIP_X : 0;
    xy_config |= config->flip_y ? IQS5XX_FLIP_Y : 0;
    xy_config |= config->switch_xy ? IQS5XX_SWITCH_XY_AXIS : 0;
    ret = iqs5xx_write_reg8(dev, IQS5XX_XY_CONFIG_0, xy_config);
    if (ret < 0) {
        LOG_ERR("Failed to configure axes: %d", ret);
        return ret;
    }

    // Resolution (for the gesture engine's corners and edges). Not fatal.
    uint16_t rx = 0, ry = 0;
    if (iqs5xx_read_reg16(dev, IQS5XX_X_RESOLUTION, &rx) == 0 &&
        iqs5xx_read_reg16(dev, IQS5XX_Y_RESOLUTION, &ry) == 0 && rx > 0 && ry > 0) {
        // Assumption: the resolution registers describe the sensor before
        // switch-xy, so swap them to match the reported coordinates.
        data->res_x = config->switch_xy ? ry : rx;
        data->res_y = config->switch_xy ? rx : ry;
        LOG_INF("Resolution %u x %u", rx, ry);
    }

    // Configure system settings.
    ret = iqs5xx_write_reg8(dev, IQS5XX_SYSTEM_CONFIG_0, IQS5XX_SETUP_COMPLETE | IQS5XX_WDT);
    if (ret < 0) {
        LOG_ERR("Failed to configure system: %d", ret);
        return ret;
    }

    // End communication window.
    ret = iqs5xx_end_comm_window(dev);
    if (ret < 0) {
        LOG_ERR("Failed to end comm window during initialization: %d", ret);
        return ret;
    }

    return 0;
}

static int iqs5xx_init(const struct device *dev) {
    const struct iqs5xx_config *config = dev->config;
    struct iqs5xx_data *data = dev->data;
    int ret;

    if (!i2c_is_ready_dt(&config->i2c)) {
        LOG_ERR("I2C device not ready");
        return -ENODEV;
    }

    data->dev = dev;
    // TPS43 defaults; replaced by the chip's own values in the setup.
    data->res_x = 2048;
    data->res_y = 1792;
    sora46_tp_settings_defaults(&data->settings, config->one_finger_tap, config->two_finger_tap,
                                config->press_and_hold, config->scroll,
                                config->press_and_hold_time, config->natural_scroll_x,
                                config->natural_scroll_y, config->gesture_families);
    iqs5xx_gestures_init(dev);
    k_work_init(&data->work, iqs5xx_work_handler);
    k_work_init_delayable(&data->button_release_work, iqs5xx_button_release_work_handler);

    // Configure reset GPIO if available.
    if (config->reset_gpio.port) {
        if (!gpio_is_ready_dt(&config->reset_gpio)) {
            LOG_ERR("Reset GPIO not ready");
            return -ENODEV;
        }

        ret = gpio_pin_configure_dt(&config->reset_gpio, GPIO_OUTPUT_ACTIVE);
        if (ret < 0) {
            LOG_ERR("Failed to configure reset GPIO: %d", ret);
            return ret;
        }

        // Reset the device.
        gpio_pin_set_dt(&config->reset_gpio, 1);
        k_msleep(1);
        gpio_pin_set_dt(&config->reset_gpio, 0);
        k_msleep(10);
    }

    // Configure RDY GPIO.
    if (!gpio_is_ready_dt(&config->rdy_gpio)) {
        LOG_ERR("RDY GPIO not ready");
        return -ENODEV;
    }

    ret = gpio_pin_configure_dt(&config->rdy_gpio, GPIO_INPUT);
    if (ret < 0) {
        LOG_ERR("Failed to configure RDY GPIO: %d", ret);
        return ret;
    }

    gpio_init_callback(&data->rdy_cb, iqs5xx_rdy_handler, BIT(config->rdy_gpio.pin));
    ret = gpio_add_callback(config->rdy_gpio.port, &data->rdy_cb);
    if (ret < 0) {
        LOG_ERR("Failed to add RDY callback: %d", ret);
        return ret;
    }

    ret = gpio_pin_interrupt_configure_dt(&config->rdy_gpio, GPIO_INT_EDGE_RISING);
    if (ret < 0) {
        LOG_ERR("Failed to configure RDY interrupt: %d", ret);
        return ret;
    }

    // Wait for device to be ready.
    k_msleep(100);

    // Setup device configuration.
    ret = iqs5xx_setup_device(dev);
    if (ret < 0) {
        // Not fatal: without a reset GPIO the device may be outside its
        // communication window here. The work handler retries on the next RDY.
        LOG_WRN("Setup at boot failed, will retry on RDY: %d", ret);
        return 0;
    }

    data->initialized = true;
    LOG_INF("IQS5xx trackpad initialized");

    return 0;
}

// Replace CONFIG_INPUT_INIT_PRIORITY with the azoteq specific value.
#define IQS5XX_INIT(n)                                                                             \
    static struct iqs5xx_data iqs5xx_data_##n;                                                     \
    static const struct iqs5xx_config iqs5xx_config_##n = {                                        \
        .i2c = I2C_DT_SPEC_INST_GET(n),                                                            \
        .rdy_gpio = GPIO_DT_SPEC_INST_GET(n, rdy_gpios),                                           \
        .reset_gpio = GPIO_DT_SPEC_INST_GET_OR(n, reset_gpios, {0}),                               \
        .one_finger_tap = DT_INST_PROP(n, one_finger_tap),                                         \
        .press_and_hold = DT_INST_PROP(n, press_and_hold),                                         \
        .two_finger_tap = DT_INST_PROP(n, two_finger_tap),                                         \
        .scroll = DT_INST_PROP(n, scroll),                                                         \
        .natural_scroll_x = DT_INST_PROP(n, natural_scroll_x),                                     \
        .natural_scroll_y = DT_INST_PROP(n, natural_scroll_y),                                     \
        .press_and_hold_time = DT_INST_PROP_OR(n, press_and_hold_time, 250),                       \
        .switch_xy = DT_INST_PROP(n, switch_xy),                                                   \
        .flip_x = DT_INST_PROP(n, flip_x),                                                         \
        .flip_y = DT_INST_PROP(n, flip_y),                                                         \
        .bottom_beta = DT_INST_PROP_OR(n, bottom_beta, 5),                                         \
        .stationary_threshold = DT_INST_PROP_OR(n, stationary_threshold, 5),                       \
        .gesture_events = DT_INST_PROP(n, gesture_events),                                         \
        .gesture_families = DT_INST_PROP_OR(n, gesture_families, 0x0f),                            \
    };                                                                                             \
    DEVICE_DT_INST_DEFINE(n, iqs5xx_init, NULL, &iqs5xx_data_##n, &iqs5xx_config_##n, POST_KERNEL, \
                          CONFIG_INPUT_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(IQS5XX_INIT)
