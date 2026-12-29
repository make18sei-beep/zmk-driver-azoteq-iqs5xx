#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <dt-bindings/sora46/tp_gestures.h>
#include <sora46/tp.h>

#define IQS5XX_NUM_FINGERS 0x0011
#define IQS5XX_REL_X 0x0012          // 2 bytes.
#define IQS5XX_REL_Y 0x0014          // 2 bytes.
#define IQS5XX_ABS_X 0x0016          // 2 bytes.
#define IQS5XX_ABS_Y 0x0018          // 2 bytes.
#define IQS5XX_TOUCH_STRENGTH 0x001A // 2 bytes.
#define IQS5XX_TOUCH_AREA 0x001C

// Per-finger blocks: 7 bytes each (abs X 2, abs Y 2, strength 2, area 1), finger 1 at 0x0016.
#define IQS5XX_FINGER_BLOCK 7
// Burst read for one frame: gesture events 0 (0x000D) .. finger 3 area (0x002A).
#define IQS5XX_FRAME_START IQS5XX_GESTURE_EVENTS_0
#define IQS5XX_FRAME_LEN (0x002A - 0x000D + 1)

#define IQS5XX_X_RESOLUTION 0x066E // 2 bytes
#define IQS5XX_Y_RESOLUTION 0x0670 // 2 bytes

#define IQS5XX_BOTTOM_BETA 0x0637
#define IQS5XX_STATIONARY_THRESH 0x0672

#define IQS5XX_END_COMM_WINDOW 0xEEEE

#define IQS5XX_SYSTEM_CONTROL_0 0x0431
// System Control 0 bits.
#define IQS5XX_ACK_RESET BIT(7)
#define IQS5XX_AUTO_ATI BIT(5)
#define IQS5XX_ALP_RESEED BIT(4)
#define IQS5XX_RESEED BIT(3)

#define IQS5XX_SYSTEM_CONFIG_0 0x058E
// System Config 0 bits.
#define IQS5XX_MANUAL_CONTROL BIT(7)
#define IQS5XX_SETUP_COMPLETE BIT(6)
#define IQS5XX_WDT BIT(5)
#define IQS5XX_SW_INPUT_EVENT BIT(4)
#define IQS5XX_ALP_REATI BIT(3)
#define IQS5XX_REATI BIT(2)
#define IQS5XX_SW_INPUT_SELECT BIT(1)
#define IQS5XX_SW_INPUT BIT(0)

#define IQS5XX_SYSTEM_CONFIG_1 0x058F
// System Config 1 bits.
#define IQS5XX_EVENT_MODE BIT(0)
#define IQS5XX_GESTURE_EVENT BIT(1)
#define IQS5XX_TP_EVENT BIT(2)
#define IQS5XX_REATI_EVENT BIT(3)
#define IQS5XX_ALP_PROX_EVENT BIT(4)
#define IQS5XX_SNAP_EVENT BIT(5)
#define IQS5XX_TOUCH_EVENT BIT(6)
#define IQS5XX_PROX_EVENT BIT(7)

// Filter settings register.
#define IQS5XX_FILTER_SETTINGS 0x0632
// Filter settings bits.
#define IQS5XX_IIR_FILTER BIT(0)
#define IQS5XX_MAV_FILTER BIT(1)
#define IQS5XX_IIR_SELECT BIT(2)
#define IQS5XX_ALP_COUNT_FILTER BIT(3)

#define IQS5XX_SYSTEM_INFO_0 0x000F
// System Info 0 bits.
#define IQS5XX_SHOW_RESET BIT(7)
#define IQS5XX_ALP_REATI_OCCURRED BIT(6)
#define IQS5XX_ALP_ATI_ERROR BIT(5)
#define IQS5XX_REATI_OCCURRED BIT(4)
#define IQS5XX_ATI_ERROR BIT(3)

#define IQS5XX_SYSTEM_INFO_1 0x0010
// System Info 1 bits.
#define IQS5XX_SWITCH_STATE BIT(5)
#define IQS5XX_SNAP_TOGGLE BIT(4)
#define IQS5XX_RR_MISSED BIT(3)
#define IQS5XX_TOO_MANY_FINGERS BIT(2)
#define IQS5XX_PALM_DETECT BIT(1)
#define IQS5XX_TP_MOVEMENT BIT(0)

// These 2 registers have the same bit map.
// The first one configures the gestures,
// the second one reports gesture events at runtime.
#define IQS5XX_SINGLE_FINGER_GESTURES_CONF 0x06B7
#define IQS5XX_GESTURE_EVENTS_0 0x000D
// Single finger gesture identifiers.
#define IQS5XX_SINGLE_TAP BIT(0)
#define IQS5XX_PRESS_AND_HOLD BIT(1)
#define IQS5XX_SWIPE_LEFT BIT(2)
#define IQS5XX_SWIPE_RIGHT BIT(3)
#define IQS5XX_SWIPE_UP BIT(4)
#define IQS5XX_SWIPE_DOWN BIT(5)

// Time in ms, 2 registers wide.
// Hold time + tap time is used as
// a threshold for the press and
// hold gesture.
#define IQS5XX_HOLD_TIME 0x06BD
// TODO: Make hold time configurable with KConfig.

// Mouse button helpers.
#define LEFT_BUTTON_BIT BIT(0)
#define RIGHT_BUTTON_BIT BIT(1)
#define MIDDLE_BUTTON_BIT BIT(2)
#define LEFT_BUTTON_CODE INPUT_BTN_0
#define RIGHT_BUTTON_CODE INPUT_BTN_0 + 1
#define MIDDLE_BUTTON_CODE INPUT_BTN_0 + 2

// These 2 registers have the same bit map.
// The first one configures the gestures,
// the second one reports gesture events at runtime.
#define IQS5XX_MULTI_FINGER_GESTURES_CONF 0x06B8
#define IQS5XX_GESTURE_EVENTS_1 0x000E
// Multi finger gesture identifiers.
#define IQS5XX_TWO_FINGER_TAP BIT(0)
#define IQS5XX_SCROLL BIT(1)
#define IQS5XX_ZOOM BIT(2)

// Axes configuration.
#define IQS5XX_XY_CONFIG_0 0x0669
#define IQS5XX_FLIP_X BIT(0)
#define IQS5XX_FLIP_Y BIT(1)
#define IQS5XX_SWITCH_XY_AXIS BIT(2)

struct iqs5xx_config {
    struct i2c_dt_spec i2c;
    struct gpio_dt_spec rdy_gpio;
    struct gpio_dt_spec reset_gpio;

    // Gesture configuration.
    bool one_finger_tap;
    bool press_and_hold;
    bool two_finger_tap;
    uint16_t press_and_hold_time;

    // Scrolling configuration.
    bool scroll;
    bool natural_scroll_x;
    bool natural_scroll_y;

    // Axes configuration.
    bool switch_xy;
    bool flip_x;
    bool flip_y;

    // Sensitivity. configuration.
    uint8_t bottom_beta;
    uint8_t stationary_threshold;

    // Sora46: report taps / holds / gestures as TPG_* key codes (see tp_gestures.h)
    // instead of plain mouse buttons. Needs the sora46,tp-gestures processor on the central.
    bool gesture_events;
    // Starting values of the runtime settings (devicetree).
    uint8_t gesture_families;
};

// Gesture engine (iqs5xx_gestures.c).
struct iqs5xx_point {
    int16_t x, y;
};

enum iqs5xx_gmode {
    GMODE_IDLE,     // nothing decided yet
    GMODE_CURSOR,   // plain cursor / scroll, no gesture this touch
    GMODE_EDGE,     // one finger sliding along an edge
    GMODE_THREE,    // three (or more) fingers
    GMODE_PINCH,    // two fingers pinching
    GMODE_SWIPE2,   // two fingers swiping (instead of scrolling)
};

struct iqs5xx_gesture_state {
    bool touching;
    uint8_t max_fingers;
    uint8_t last_fingers;
    enum iqs5xx_gmode mode;
    int64_t t_start;
    struct iqs5xx_point start;      // first finger at touch start
    struct iqs5xx_point last;       // first finger, previous frame
    int32_t travel;                 // max distance of finger 1 from start
    int8_t corner;                  // 0..3 corner of the start point, -1 = none
    int8_t edge;                    // 0 right, 1 left, 2 bottom, 3 top, -1 = none
    bool corner_hold_sent;
    int32_t edge_acc;               // along-edge movement not yet turned into ticks
    struct iqs5xx_point three_start;// centroid when three fingers appeared
    bool three_swiped;
    bool one_swiped;                // one-finger swipe already reported in this touch
    bool swipe2_vertical;           // axis of the two-finger swipe
    bool two_swiped;                // already reported in this touch
    bool two_init;                  // two-finger start captured
    int32_t two_d0;                 // finger distance when the second finger landed
    struct iqs5xx_point two_c0;     // centroid when the second finger landed
    int32_t pinch_base;             // finger distance at the last pinch tick
    int64_t drop_tap_until;         // ignore the chip tap shortly after our own corner tap
};

struct iqs5xx_data {
    const struct device *dev;
    struct gpio_callback rdy_cb;
    struct k_work work;
    struct k_work_delayable button_release_work;
    // TODO: Pack flags into a bitfield to save space.
    bool initialized;
    // Flag to indicate if the button was pressed in a previous cycle.
    uint8_t buttons_pressed;
    bool active_hold;
    // Scroll accumulators.
    int16_t scroll_x_acc;
    int16_t scroll_y_acc;

    // Sora46 runtime settings (TPS_* ids). Changed from the web page / central.
    struct sora46_tp_settings settings;
    bool reconfigure; // chip settings changed: redo the setup in the next RDY window
    uint16_t res_x, res_y;
    struct iqs5xx_gesture_state g;
    struct k_work_delayable corner_hold_work;
};

// Gesture engine entry points (iqs5xx_gestures.c).
struct iqs5xx_frame {
    uint8_t gesture_events_0, gesture_events_1, sys_info_1, num_fingers;
    int16_t rel_x, rel_y;
    struct iqs5xx_point f[3];
};
/* Returns true when the plain cursor/scroll output of this frame must be suppressed. */
bool iqs5xx_gestures_frame(const struct device *dev, const struct iqs5xx_frame *fr);
void iqs5xx_gestures_init(const struct device *dev);
/* True while the chip's press-and-hold must be ignored (touch started in a corner). */
bool iqs5xx_gestures_block_hold(const struct device *dev);
void iqs5xx_report_gesture(const struct device *dev, uint8_t id, int value);
void iqs5xx_report_gesture_tick(const struct device *dev, uint8_t id);
