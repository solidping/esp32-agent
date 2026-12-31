#pragma once

#define DEVICE_CODE_LEN 14    // "K7QF-92XM-4TBA"
#define PUBLIC_KEY_B64_LEN 44 // 32 bytes in base64

// Proves to the server that a request comes from the holder of the board's key.
typedef struct {
    char timestamp[21]; // "2026-12-23T16:00:00Z"
    char nonce[33];
    char signature[89];
} signature_t;

// Loads the board's key, or creates it at first boot.
// Call it after wifi_init: the hardware random generator takes its entropy from the radio, or from what replaces it.
void identity_init(void);

// Short code derived from the public key: what the user types in SolidPing to approve the board.
// The server computes the same (DeviceCode in server/internal/agents/device.go).
const char *identity_device_code(void);

// Public key, in base64.
const char *identity_public_key(void);

// Signs a request with the current time: the board's clock must be right (see http.h).
void identity_sign(const char *method, const char *path, const char *body, signature_t *out);
