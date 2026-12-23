#pragma once

#define DEVICE_CODE_LEN 9       // "K7QF-92XM"
#define HOTSPOT_PASSWORD_LEN 10

// Loads the board's key and hotspot password, or creates them at first boot.
// Call it once the radio runs: the hardware random generator needs it for its entropy.
void identity_init(void);

// Short code derived from the public key: what the user types in SolidPing to approve the board.
const char *identity_device_code(void);

const char *identity_hotspot_password(void);
