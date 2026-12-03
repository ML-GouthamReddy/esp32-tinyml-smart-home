#include "device_control.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "DEVICE_CTRL";

#define LED_GPIO        GPIO_NUM_4
#define RELAY_GPIO      GPIO_NUM_18
// Set to 1 if your relay module triggers on LOW, 0 if active HIGH.
#define RELAY_ACTIVE_LOW 1

static bool s_light_on = false;
static bool s_fan_on = false;

static void write_led(bool on) {
    gpio_set_level(LED_GPIO, on ? 1 : 0);
}

static void write_relay(bool on) {
#if RELAY_ACTIVE_LOW
    gpio_set_level(RELAY_GPIO, on ? 0 : 1);
#else
    gpio_set_level(RELAY_GPIO, on ? 1 : 0);
#endif
}

void device_control_init(void) {
    // Configure outputs safely to inactive first, then deliberately turn BOTH ON
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);
    write_led(false);

    gpio_reset_pin(RELAY_GPIO);
    gpio_set_direction(RELAY_GPIO, GPIO_MODE_OUTPUT);
    write_relay(false);

    // Mandatory startup state: light_state = ON, fan_state = ON
    s_light_on = true;
    s_fan_on = true;
    write_led(true);
    write_relay(true);

    ESP_LOGI(TAG, "Devices initialized -> LIGHT: ON (GPIO %d), FAN: ON (GPIO %d, active_%s)",
             LED_GPIO, RELAY_GPIO, RELAY_ACTIVE_LOW ? "LOW" : "HIGH");
}

device_action_t device_control_execute(kws_command_t cmd) {
    device_action_t res = {
        .light_on = s_light_on,
        .fan_on = s_fan_on,
        .state_changed = false,
        .already_in_state = false,
        .oled_msg = "WAITING FOR COMMAND"
    };

    switch (cmd) {
        case CMD_LIGHT_ON:
            if (s_light_on) {
                res.already_in_state = true;
                res.oled_msg = "LIGHT ALREADY ON";
            } else {
                s_light_on = true;
                write_led(true);
                res.state_changed = true;
                res.oled_msg = "LIGHT ON";
            }
            break;

        case CMD_LIGHT_OFF:
            if (!s_light_on) {
                res.already_in_state = true;
                res.oled_msg = "LIGHT ALREADY OFF";
            } else {
                s_light_on = false;
                write_led(false);
                res.state_changed = true;
                res.oled_msg = "LIGHT OFF";
            }
            break;

        case CMD_FAN_ON:
            if (s_fan_on) {
                res.already_in_state = true;
                res.oled_msg = "FAN ALREADY ON";
            } else {
                s_fan_on = true;
                write_relay(true);
                res.state_changed = true;
                res.oled_msg = "FAN ON";
            }
            break;

        case CMD_FAN_OFF:
            if (!s_fan_on) {
                res.already_in_state = true;
                res.oled_msg = "FAN ALREADY OFF";
            } else {
                s_fan_on = false;
                write_relay(false);
                res.state_changed = true;
                res.oled_msg = "FAN OFF";
            }
            break;

        case CMD_BACKGROUND:
            res.oled_msg = "WAITING FOR COMMAND";
            break;

        default:
            res.oled_msg = "COMMAND NOT CLEAR";
            break;
    }

    res.light_on = s_light_on;
    res.fan_on = s_fan_on;
    return res;
}

bool device_control_is_light_on(void) { return s_light_on; }
bool device_control_is_fan_on(void) { return s_fan_on; }

