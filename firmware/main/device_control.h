#pragma once
#include <stdbool.h>

typedef enum {
    CMD_NONE = -1,
    CMD_LIGHT_ON = 0,
    CMD_LIGHT_OFF = 1,
    CMD_FAN_ON = 2,
    CMD_FAN_OFF = 3,
    CMD_BACKGROUND = 4
} kws_command_t;

typedef struct {
    bool light_on;
    bool fan_on;
    bool state_changed;
    bool already_in_state;
    const char *oled_msg;
} device_action_t;

// Initialize GPIOs safely and deliberately set BOTH LED and Fan ON at startup.
void device_control_init(void);

// Idempotent command execution (never toggles on background or repeated commands).
device_action_t device_control_execute(kws_command_t cmd);

bool device_control_is_light_on(void);
bool device_control_is_fan_on(void);

