#pragma once

#include <stdbool.h>
#include <stdint.h>

void board_init(void);
bool board_button_pressed(void);
void board_led(bool on);
void board_rgb(uint8_t red, uint8_t green, uint8_t blue); // 0: off

// Restarts in the chip's download mode, ready for esptool, without the button.
// A chip without a register for that only restarts: esptool then does it through the USB port of the board.
[[noreturn]] void board_restart_to_flash(void);
