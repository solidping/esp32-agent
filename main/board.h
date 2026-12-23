#pragma once

#include <stdbool.h>
#include <stdint.h>

void board_init(void);
bool board_button_pressed(void);
void board_led(bool on);

// Restarts in the chip's download mode, ready for esptool, without the button.
[[noreturn]] void board_restart_to_flash(void);
