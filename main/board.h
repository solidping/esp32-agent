#pragma once

#include <stdbool.h>
#include <stdint.h>

void board_init(void);
bool board_button_pressed(void);
void board_led(bool on);
