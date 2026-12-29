/*
 * Sora46: gesture engine and runtime settings for the IQS5xx driver.
 *
 * Runs on the half that owns the trackpad. Recognised gestures are reported as
 * INPUT_EV_KEY events (TPG_CODE_BASE + id, see dt-bindings/sora46/tp_gestures.h),
 * which zmk,input-split forwards to the central like any other input event.
 *
 * Coordinates are normalised to 0..1000 on both axes (after the chip's own
 * axis settings), then rotated by TPS_ORIENT so that "top right corner" etc.
 * match the pad as seen by the user.
 *
 * Copyright (c) 2026 Sora46 / make18sei-beep
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT azoteq_iqs5xx

#include <stdlib.h>
#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "iqs5xx.h"

LOG_MODULE_DECLARE(iqs5xx, CONFIG_INPUT_LOG_LEVEL);

#define NORM 1000
#define DECIDE_DIST 30  /* normalised units before an edge / pinch decision */
#define MOVE_TOL 45     /* corner taps / holds: max finger travel */

/* ---------- settings ---------- */

void sora46_tp_settings_defaults(struct sora46_tp_settings *s, bool one_finger_tap,
                                 bool two_finger_tap, bool press_and_hold, bool scroll,
                                 uint16_t hold_time, bool natural_x, bool natural_y,
                                 uint8_t families) {
    for (int i = 0; i < TPS_COUNT; i++) {
        s->v[i] = 0;
    }
    s->v[TPS_ONE_FINGER_TAP] = one_finger_tap;
    s->v[TPS_TWO_FINGER_TAP] = two_finger_tap;
    s->v[TPS_PRESS_AND_HOLD] = press_and_hold;
    s->v[TPS_SCROLL] = scroll;
    s->v[TPS_HOLD_TIME] = hold_time;
    s->v[TPS_SCROLL_DIV] = 32;
    s->v[TPS_GESTURES] = families;
    s->v[TPS_CORNER_SIZE] = 15;
    s->v[TPS_EDGE_SIZE] = 10;
    s->v[TPS_SWIPE_DIST] = 25;
    s->v[TPS_EDGE_STEP] = 8;
    s->v[TPS_PINCH_STEP] = 8;
    s->v[TPS_CORNER_HOLD_MS] = 600;
    s->v[TPS_ORIENT] = 0;
    s->v[TPS_TAP_MS] = 200;
    s->v[TPS_NATURAL_SCROLL] = (natural_x ? BIT(0) : 0) | (natural_y ? BIT(1) : 0);
}

bool sora46_tp_setting_clamp(uint8_t id, uint32_t value, uint16_t *out) {
    uint32_t lo, hi;
    switch (id) {
    case TPS_ONE_FINGER_TAP:
    case TPS_TWO_FINGER_TAP:
    case TPS_PRESS_AND_HOLD:
    case TPS_SCROLL:
        lo = 0, hi = 1;
        break;
    case TPS_HOLD_TIME:
        lo = 50, hi = 2000;
        break;
    case TPS_SCROLL_DIV:
        lo = 1, hi = 255;
        break;
    case TPS_GESTURES:
        lo = 0, hi = TPG_FAMILY_ALL;
        break;
    case TPS_CORNER_SIZE:
        lo = 5, hi = 40;
        break;
    case TPS_EDGE_SIZE:
        lo = 5, hi = 30;
        break;
    case TPS_SWIPE_DIST:
        lo = 5, hi = 80;
        break;
    case TPS_EDGE_STEP:
    case TPS_PINCH_STEP:
        lo = 2, hi = 50;
        break;
    case TPS_CORNER_HOLD_MS:
        lo = 200, hi = 3000;
        break;
    case TPS_ORIENT:
        lo = 0, hi = 3;
        break;
    case TPS_TAP_MS:
        lo = 50, hi = 1000;
        break;
    case TPS_NATURAL_SCROLL:
        lo = 0, hi = 3;
        break;
    default:
        return false;
    }
    *out = (uint16_t)CLAMP(value, lo, hi);
    return true;
}

const struct device *sora46_tp_local_device(void) {
#if DT_HAS_COMPAT_STATUS_OKAY(azoteq_iqs5xx)
    return DEVICE_DT_GET(DT_COMPAT_GET_ANY_STATUS_OKAY(azoteq_iqs5xx));
#else
    return NULL;
#endif
}

static bool is_chip_setting(uint8_t id) {
    switch (id) {
    case TPS_ONE_FINGER_TAP:
    case TPS_TWO_FINGER_TAP:
    case TPS_PRESS_AND_HOLD:
    case TPS_SCROLL:
    case TPS_HOLD_TIME:
        return true;
    default:
        return false;
    }
}

int sora46_tp_set(const struct device *dev, uint8_t id, uint16_t value) {
    if (!dev) {
        return -ENODEV;
    }
    struct iqs5xx_data *data = dev->data;
    uint16_t v;
    if (!sora46_tp_setting_clamp(id, value, &v)) {
        return -EINVAL;
    }
    if (data->settings.v[id] == v) {
        return 0;
    }
    data->settings.v[id] = v;
    if (is_chip_setting(id)) {
        data->reconfigure = true; /* applied in the next RDY window */
    }
    LOG_INF("Setting %u = %u", id, v);
    return 0;
}

int sora46_tp_get(const struct device *dev, uint8_t id, uint16_t *value) {
    if (!dev || id == 0 || id >= TPS_COUNT) {
        return -EINVAL;
    }
    const struct iqs5xx_data *data = dev->data;
    *value = data->settings.v[id];
    return 0;
}

int sora46_tp_get_all(const struct device *dev, struct sora46_tp_settings *out) {
    if (!dev) {
        return -ENODEV;
    }
    const struct iqs5xx_data *data = dev->data;
    *out = data->settings;
    return 0;
}

/* ---------- reporting ---------- */

void iqs5xx_report_gesture(const struct device *dev, uint8_t id, int value) {
    LOG_DBG("Gesture %u = %d", id, value);
    input_report_key(dev, TPG_CODE_BASE + id, value, true, K_FOREVER);
}

void iqs5xx_report_gesture_tick(const struct device *dev, uint8_t id) {
    iqs5xx_report_gesture(dev, id, 1);
    iqs5xx_report_gesture(dev, id, 0);
}

/* ---------- geometry ---------- */

static struct iqs5xx_point norm(const struct iqs5xx_data *data, struct iqs5xx_point p) {
    int32_t x = CLAMP((int32_t)p.x * NORM / MAX(data->res_x, 1), 0, NORM);
    int32_t y = CLAMP((int32_t)p.y * NORM / MAX(data->res_y, 1), 0, NORM);
    struct iqs5xx_point r;
    switch (data->settings.v[TPS_ORIENT]) {
    case 1: /* 90 deg clockwise */
        r.x = NORM - y;
        r.y = x;
        break;
    case 2:
        r.x = NORM - x;
        r.y = NORM - y;
        break;
    case 3:
        r.x = y;
        r.y = NORM - x;
        break;
    default:
        r.x = x;
        r.y = y;
        break;
    }
    return r;
}

/* Octagonal approximation of the distance (no sqrt needed). */
static int32_t dist(struct iqs5xx_point a, struct iqs5xx_point b) {
    int32_t dx = abs(a.x - b.x), dy = abs(a.y - b.y);
    return MAX(dx, dy) + MIN(dx, dy) / 2;
}

static struct iqs5xx_point centroid(const struct iqs5xx_point *p, int n) {
    int32_t sx = 0, sy = 0;
    for (int i = 0; i < n; i++) {
        sx += p[i].x;
        sy += p[i].y;
    }
    return (struct iqs5xx_point){.x = sx / n, .y = sy / n};
}

static int8_t corner_of(const uint16_t *set, struct iqs5xx_point p) {
    int32_t c = set[TPS_CORNER_SIZE] * NORM / 100;
    bool left = p.x < c, right = p.x > NORM - c, top = p.y < c, bottom = p.y > NORM - c;
    if (top && left) {
        return 0;
    }
    if (top && right) {
        return 1;
    }
    if (bottom && left) {
        return 2;
    }
    if (bottom && right) {
        return 3;
    }
    return -1;
}

static int8_t edge_of(const uint16_t *set, struct iqs5xx_point p) {
    int32_t e = set[TPS_EDGE_SIZE] * NORM / 100;
    if (p.x > NORM - e) {
        return 0; /* right */
    }
    if (p.x < e) {
        return 1; /* left */
    }
    if (p.y > NORM - e) {
        return 2; /* bottom */
    }
    if (p.y < e) {
        return 3; /* top */
    }
    return -1;
}

/* ---------- corner hold timer ---------- */

static void corner_hold_work_handler(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct iqs5xx_data *data = CONTAINER_OF(dwork, struct iqs5xx_data, corner_hold_work);
    struct iqs5xx_gesture_state *g = &data->g;

    if (g->touching && g->corner >= 0 && g->max_fingers == 1 && g->travel <= MOVE_TOL &&
        !g->corner_hold_sent) {
        g->corner_hold_sent = true;
        iqs5xx_report_gesture(data->dev, TPG_CORNER_HOLD_TL + g->corner, 1);
    }
}

void iqs5xx_gestures_init(const struct device *dev) {
    struct iqs5xx_data *data = dev->data;
    data->g = (struct iqs5xx_gesture_state){.corner = -1, .edge = -1};
    k_work_init_delayable(&data->corner_hold_work, corner_hold_work_handler);
}

bool iqs5xx_gestures_block_hold(const struct device *dev) {
    const struct iqs5xx_data *data = dev->data;
    return data->g.touching && data->g.corner >= 0;
}

/* ---------- per frame ---------- */

static void touch_start(const struct device *dev, struct iqs5xx_point p0) {
    struct iqs5xx_data *data = dev->data;
    struct iqs5xx_gesture_state *g = &data->g;
    const uint16_t *set = data->settings.v;
    uint16_t fam = set[TPS_GESTURES];

    *g = (struct iqs5xx_gesture_state){
        .touching = true,
        .mode = GMODE_IDLE,
        .t_start = k_uptime_get(),
        .start = p0,
        .last = p0,
        .corner = (fam & TPG_FAMILY_CORNER) ? corner_of(set, p0) : -1,
        .edge = -1,
        .drop_tap_until = g->drop_tap_until,
    };
    if (g->corner < 0 && (fam & TPG_FAMILY_EDGE)) {
        g->edge = edge_of(set, p0);
    }
    if (g->corner >= 0) {
        k_work_reschedule(&data->corner_hold_work, K_MSEC(set[TPS_CORNER_HOLD_MS]));
    }
    iqs5xx_report_gesture(dev, TPG_TOUCH, 1);
}

static void touch_end(const struct device *dev) {
    struct iqs5xx_data *data = dev->data;
    struct iqs5xx_gesture_state *g = &data->g;
    const uint16_t *set = data->settings.v;
    int64_t now = k_uptime_get();
    int64_t dur = now - g->t_start;

    k_work_cancel_delayable(&data->corner_hold_work);

    if (g->corner_hold_sent) {
        iqs5xx_report_gesture(dev, TPG_CORNER_HOLD_TL + g->corner, 0);
    } else if (g->corner >= 0 && g->max_fingers == 1 && g->travel <= MOVE_TOL &&
               dur <= set[TPS_TAP_MS]) {
        iqs5xx_report_gesture_tick(dev, TPG_CORNER_TAP_TL + g->corner);
        g->drop_tap_until = now + 150;
    }

    if (g->mode == GMODE_THREE) {
        if (!g->three_swiped && dur <= set[TPS_TAP_MS] * 3 / 2) {
            iqs5xx_report_gesture_tick(dev, TPG_TAP3);
        }
        g->drop_tap_until = now + 150;
    } else if (g->mode == GMODE_SWIPE2 || g->one_swiped) {
        g->drop_tap_until = now + 150;
    }

    g->touching = false;
    g->corner = -1;
    g->edge = -1;
    g->mode = GMODE_IDLE;
    iqs5xx_report_gesture(dev, TPG_TOUCH, 0);
}

bool iqs5xx_gestures_frame(const struct device *dev, const struct iqs5xx_frame *fr) {
    struct iqs5xx_data *data = dev->data;
    struct iqs5xx_gesture_state *g = &data->g;
    const uint16_t *set = data->settings.v;
    uint16_t fam = set[TPS_GESTURES];
    uint16_t swipe2 = fam & (TPG_FAMILY_SWIPE2_X | TPG_FAMILY_SWIPE2_Y);
    int n = MIN(fr->num_fingers, 3);

    if (n == 0) {
        if (g->touching) {
            touch_end(dev);
        }
        return false;
    }

    struct iqs5xx_point p[3];
    for (int i = 0; i < n; i++) {
        p[i] = norm(data, fr->f[i]);
    }

    if (!g->touching) {
        touch_start(dev, p[0]);
    }
    g->max_fingers = MAX(g->max_fingers, fr->num_fingers);
    if (n == 1) {
        g->travel = MAX(g->travel, dist(p[0], g->start));
    } else {
        g->travel = MAX(g->travel, MOVE_TOL + 1); /* more fingers: no corner tap */
    }

    /* More than one finger cancels corner / edge candidates. */
    if (fr->num_fingers > 1 && g->corner >= 0 && !g->corner_hold_sent) {
        g->corner = -1;
        k_work_cancel_delayable(&data->corner_hold_work);
    }

    bool suppress = false;

    /* Three or more fingers: swipe once per touch, or tap on release. */
    if (g->one_swiped) {
        /* A one-finger swipe was already sent: stay quiet until all fingers are lifted. */
        suppress = true;
    } else if (n >= 3 && (fam & TPG_FAMILY_THREE)) {
        if (g->mode != GMODE_THREE) {
            g->mode = GMODE_THREE;
            g->three_start = centroid(p, 3);
            g->three_swiped = false;
        }
        struct iqs5xx_point c = centroid(p, 3);
        int32_t dx = c.x - g->three_start.x, dy = c.y - g->three_start.y;
        int32_t need = set[TPS_SWIPE_DIST] * NORM / 100;
        if (!g->three_swiped && MAX(abs(dx), abs(dy)) >= need) {
            uint8_t id;
            if (abs(dx) >= abs(dy)) {
                id = dx < 0 ? TPG_SWIPE3_LEFT : TPG_SWIPE3_RIGHT;
            } else {
                id = dy < 0 ? TPG_SWIPE3_UP : TPG_SWIPE3_DOWN;
            }
            iqs5xx_report_gesture_tick(dev, id);
            g->three_swiped = true;
        }
        suppress = true;
    } else if (g->mode == GMODE_THREE) {
        /* Fingers lifting one by one after a three-finger gesture: stay quiet. */
        suppress = true;
    } else if (g->mode == GMODE_SWIPE2 && n < 2) {
        /* One finger lifted first after a two-finger swipe: do not move the cursor. */
        suppress = true;
    } else if (n == 2 && (fam & (TPG_FAMILY_PINCH | swipe2))) {
        int32_t d = dist(p[0], p[1]);
        struct iqs5xx_point c = centroid(p, 2);
        if (!g->two_init) {
            g->two_init = true;
            g->two_d0 = d;
            g->two_c0 = c;
            if (swipe2 && g->mode == GMODE_CURSOR) {
                /* Fingers rarely land in the same frame: decide again from here. */
                g->mode = GMODE_IDLE;
            }
        }
        if (g->mode == GMODE_IDLE || g->mode == GMODE_CURSOR) {
            int32_t dd = abs(d - g->two_d0);
            int32_t dc = dist(c, g->two_c0);
            if (g->mode == GMODE_IDLE && MAX(dd, dc) >= DECIDE_DIST) {
                bool vertical = abs(c.y - g->two_c0.y) > abs(c.x - g->two_c0.x);
                if ((fam & TPG_FAMILY_PINCH) && dd > dc) {
                    g->mode = GMODE_PINCH;
                    g->pinch_base = g->two_d0;
                } else if (dc >= DECIDE_DIST &&
                           (swipe2 & (vertical ? TPG_FAMILY_SWIPE2_Y : TPG_FAMILY_SWIPE2_X))) {
                    g->mode = GMODE_SWIPE2;
                    g->swipe2_vertical = vertical;
                    g->two_swiped = false;
                } else if (dc >= DECIDE_DIST || (fam & TPG_FAMILY_PINCH)) {
                    g->mode = GMODE_CURSOR; /* scroll */
                }
            }
        }
        if (g->mode == GMODE_PINCH) {
            int32_t step = set[TPS_PINCH_STEP] * NORM / 100;
            while (d - g->pinch_base >= step) {
                iqs5xx_report_gesture_tick(dev, TPG_PINCH_OUT);
                g->pinch_base += step;
            }
            while (g->pinch_base - d >= step) {
                iqs5xx_report_gesture_tick(dev, TPG_PINCH_IN);
                g->pinch_base -= step;
            }
            suppress = true;
        } else if (g->mode == GMODE_SWIPE2) {
            int32_t moved = g->swipe2_vertical ? c.y - g->two_c0.y : c.x - g->two_c0.x;
            if (!g->two_swiped && abs(moved) >= set[TPS_SWIPE_DIST] * NORM / 100) {
                uint8_t id;
                if (g->swipe2_vertical) {
                    id = moved < 0 ? TPG_SWIPE2_UP : TPG_SWIPE2_DOWN;
                } else {
                    id = moved < 0 ? TPG_SWIPE2_LEFT : TPG_SWIPE2_RIGHT;
                }
                iqs5xx_report_gesture_tick(dev, id);
                g->two_swiped = true;
            }
            suppress = true;
        } else if (g->mode == GMODE_IDLE) {
            suppress = true; /* tiny dead zone until decided */
        }
    } else if (n == 1 && (fam & TPG_FAMILY_SWIPE1)) {
        /*
         * One-finger swipe, once per touch, starting anywhere on the pad (so it goes
         * before edge sliding). Replaces the cursor / one-finger scroll of this pad.
         * The mode stays IDLE, so a second finger landing later still starts a
         * two-finger gesture. Not after other fingers were down, nor during a hold.
         */
        int32_t dx = p[0].x - g->start.x, dy = p[0].y - g->start.y;
        if (g->max_fingers == 1 && !g->corner_hold_sent && !data->active_hold &&
            MAX(abs(dx), abs(dy)) >= set[TPS_SWIPE_DIST] * NORM / 100) {
            uint8_t id;
            if (abs(dx) >= abs(dy)) {
                id = dx < 0 ? TPG_SWIPE1_LEFT : TPG_SWIPE1_RIGHT;
            } else {
                id = dy < 0 ? TPG_SWIPE1_UP : TPG_SWIPE1_DOWN;
            }
            iqs5xx_report_gesture_tick(dev, id);
            g->one_swiped = true;
        }
        suppress = true;
    } else if (n == 1 && g->edge >= 0 && fr->num_fingers == 1 &&
               (g->mode == GMODE_IDLE || g->mode == GMODE_EDGE)) {
        bool vertical_edge = g->edge <= 1; /* right / left edges slide up-down */
        if (g->mode == GMODE_IDLE) {
            int32_t along = vertical_edge ? p[0].y - g->start.y : p[0].x - g->start.x;
            int32_t perp = vertical_edge ? p[0].x - g->start.x : p[0].y - g->start.y;
            if (MAX(abs(along), abs(perp)) >= DECIDE_DIST) {
                if (abs(along) > 2 * abs(perp)) {
                    g->mode = GMODE_EDGE;
                    g->edge_acc = along;
                } else {
                    g->mode = GMODE_CURSOR;
                }
            }
            suppress = (g->mode != GMODE_CURSOR);
        } else {
            g->edge_acc += vertical_edge ? p[0].y - g->last.y : p[0].x - g->last.x;
            suppress = true;
        }
        if (g->mode == GMODE_EDGE) {
            int32_t step = set[TPS_EDGE_STEP] * NORM / 100;
            /* ids: [edge][0] = toward smaller coordinate (up / left), [1] = larger */
            static const uint8_t ids[4][2] = {
                {TPG_EDGE_RIGHT_UP, TPG_EDGE_RIGHT_DOWN},
                {TPG_EDGE_LEFT_UP, TPG_EDGE_LEFT_DOWN},
                {TPG_EDGE_BOTTOM_LEFT, TPG_EDGE_BOTTOM_RIGHT},
                {TPG_EDGE_TOP_LEFT, TPG_EDGE_TOP_RIGHT},
            };
            while (g->edge_acc <= -step) {
                iqs5xx_report_gesture_tick(dev, ids[g->edge][0]);
                g->edge_acc += step;
            }
            while (g->edge_acc >= step) {
                iqs5xx_report_gesture_tick(dev, ids[g->edge][1]);
                g->edge_acc -= step;
            }
        }
    } else if (g->mode == GMODE_IDLE && n == 1 && g->corner < 0) {
        g->mode = GMODE_CURSOR;
    }

    if (n < 2) {
        g->two_init = false;
    }
    g->last = p[0];
    g->last_fingers = fr->num_fingers;
    return suppress;
}
