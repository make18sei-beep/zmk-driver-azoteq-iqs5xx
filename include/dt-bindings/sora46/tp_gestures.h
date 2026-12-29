/*
 * Sora46 trackpad gestures: shared IDs (driver, central mapper, devicetree, web page).
 * Keep in sync with keymap-web/src/gestures.ts.
 *
 * The driver reports a gesture as an INPUT_EV_KEY event with
 * code = TPG_CODE_BASE + gesture id. Value 1 = start/press, 0 = end/release.
 * "Tick" gestures (swipes, taps, edge slides, pinch steps) send 1 then 0.
 * These codes are forwarded from the left half to the right half by
 * zmk,input-split like any other input event, and turned into key bindings
 * by the sora46,tp-gestures input processor on the right half.
 */

#pragma once

#define TPG_CODE_BASE 0x2c0 /* Linux BTN_TRIGGER_HAPPY1 range, unused by ZMK */
#define TPG_COUNT 40        /* number of gesture ids (per pad) */

/* Basic (replace the plain mouse buttons when gesture events are on) */
#define TPG_TAP1 0          /* one-finger tap (chip) -> default left click */
#define TPG_TAP2 1          /* two-finger tap (chip) -> default right click */
#define TPG_HOLD1 2         /* press and hold (chip), held while the finger stays -> default left button (drag) */
#define TPG_TAP3 3          /* three-finger tap */

/* Three-finger swipes */
#define TPG_SWIPE3_LEFT 4
#define TPG_SWIPE3_RIGHT 5
#define TPG_SWIPE3_UP 6
#define TPG_SWIPE3_DOWN 7

/* Corner taps / holds (TL = top left ...) */
#define TPG_CORNER_TAP_TL 8
#define TPG_CORNER_TAP_TR 9
#define TPG_CORNER_TAP_BL 10
#define TPG_CORNER_TAP_BR 11
#define TPG_CORNER_HOLD_TL 12
#define TPG_CORNER_HOLD_TR 13
#define TPG_CORNER_HOLD_BL 14
#define TPG_CORNER_HOLD_BR 15

/* Edge slides: one step = one tick */
#define TPG_EDGE_RIGHT_UP 16
#define TPG_EDGE_RIGHT_DOWN 17
#define TPG_EDGE_LEFT_UP 18
#define TPG_EDGE_LEFT_DOWN 19
#define TPG_EDGE_BOTTOM_LEFT 20
#define TPG_EDGE_BOTTOM_RIGHT 21
#define TPG_EDGE_TOP_LEFT 22
#define TPG_EDGE_TOP_RIGHT 23

/* Two-finger pinch: one step = one tick */
#define TPG_PINCH_IN 24
#define TPG_PINCH_OUT 25

/* One-finger swipe, once per touch. Off by default: while on, one finger on that pad
 * no longer moves the cursor / scrolls. */
#define TPG_SWIPE1_LEFT 26
#define TPG_SWIPE1_RIGHT 27
#define TPG_SWIPE1_UP 28
#define TPG_SWIPE1_DOWN 29

/* Touch state (any finger on the pad). Used by the central for two-hand gestures. */
#define TPG_TOUCH 30

/* Two-hand gestures, recognised on the central (stored under the right pad) */
#define TPG_BOTH_TAP 32     /* both pads tapped at about the same time */
#define TPG_BOTH_HOLD 33    /* both pads press-and-hold at about the same time */

/* Two-finger swipe, once per touch (34.. because 32 / 33 were already stored in flash) */
#define TPG_SWIPE2_LEFT 34
#define TPG_SWIPE2_RIGHT 35
#define TPG_SWIPE2_UP 36
#define TPG_SWIPE2_DOWN 37

/* Gesture family bits for TPS_GESTURES */
#define TPG_FAMILY_THREE (1 << 0)
#define TPG_FAMILY_CORNER (1 << 1)
#define TPG_FAMILY_EDGE (1 << 2)
#define TPG_FAMILY_PINCH (1 << 3)
#define TPG_FAMILY_SWIPE1 (1 << 4)
#define TPG_FAMILY_SWIPE2_X (1 << 5) /* two fingers left / right: swipe instead of scroll */
#define TPG_FAMILY_SWIPE2_Y (1 << 6) /* two fingers up / down: swipe instead of scroll */
#define TPG_FAMILY_ALL 0x7f

/* Runtime settings (per pad). IDs are stable: stored in flash and used by the web page. */
#define TPS_ONE_FINGER_TAP 1   /* bool */
#define TPS_TWO_FINGER_TAP 2   /* bool */
#define TPS_PRESS_AND_HOLD 3   /* bool */
#define TPS_SCROLL 4           /* bool, two-finger scroll in the chip */
#define TPS_HOLD_TIME 5        /* ms */
#define TPS_SCROLL_DIV 6       /* chip relative units per wheel step (bigger = slower) */
#define TPS_GESTURES 7         /* TPG_FAMILY_* bits */
#define TPS_CORNER_SIZE 8      /* % of the pad side */
#define TPS_EDGE_SIZE 9        /* % of the pad side */
#define TPS_SWIPE_DIST 10      /* % of the pad side for a two / three-finger swipe */
#define TPS_EDGE_STEP 11       /* % of the pad side per edge-slide tick */
#define TPS_PINCH_STEP 12      /* % of the pad side per pinch tick */
#define TPS_CORNER_HOLD_MS 13  /* ms */
#define TPS_ORIENT 14          /* 0..3: rotate gesture coordinates by 90 deg steps */
#define TPS_TAP_MS 15          /* max ms for corner / three-finger taps */
#define TPS_NATURAL_SCROLL 16  /* bit0 = x, bit1 = y */
#define TPS_COUNT 17           /* ids are 1..TPS_COUNT-1 */
