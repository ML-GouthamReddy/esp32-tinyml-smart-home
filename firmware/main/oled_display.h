#pragma once
#include <stdbool.h>

bool oled_display_init(void);
void oled_display_status(const char *status_line, const char *bt_line, bool light_on, bool fan_on);

