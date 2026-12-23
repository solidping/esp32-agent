#include "identity.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_err.h"
#include "mbedtls/base64.h"
#include "monocypher-ed25519.h"
#include "psa/crypto.h"
#include "settings.h"

#define SEED_KEY "ed25519"

// Crockford base32: no I, L, O or U, so a code read on a phone is typed without mistakes.
static const char ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

static char s_code[DEVICE_CODE_LEN + 1];
static char s_public_key[PUBLIC_KEY_B64_LEN + 1];
static uint8_t s_secret_key[64];

static void check(psa_status_t status)
{
    ESP_ERROR_CHECK(status == PSA_SUCCESS ? ESP_OK : ESP_FAIL);
}

static void sha256(const char *text, uint8_t hash[32])
{
    size_t len;
    check(psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)text, strlen(text), hash, 32, &len));
}

static void base64(const uint8_t *data, size_t len, char *out, size_t size)
{
    size_t written;
    ESP_ERROR_CHECK(mbedtls_base64_encode((uint8_t *)out, size, &written, data, len) == 0 ? ESP_OK : ESP_FAIL);
}

static void hex(const uint8_t *data, size_t len, char *out)
{
    for (size_t i = 0; i < len; i++) {
        sprintf(out + 2 * i, "%02x", data[i]);
    }
}

// The first 60 bits of the SHA-256 of the key's base64 text, in groups of 4 characters.
static void derive_code(void)
{
    uint8_t hash[32];
    sha256(s_public_key, hash);

    uint64_t bits = 0;
    for (int i = 0; i < 8; i++) {
        bits = bits << 8 | hash[i];
    }
    char *out = s_code;
    for (int i = 0; i < 12; i++) {
        if (i > 0 && i % 4 == 0) {
            *out++ = '-';
        }
        *out++ = ALPHABET[bits >> (59 - 5 * i) & 31];
    }
    *out = '\0';
}

void identity_init(void)
{
    check(psa_crypto_init());

    uint8_t seed[32];
    if (!settings_get_blob(SEED_KEY, seed, sizeof(seed))) {
        check(psa_generate_random(seed, sizeof(seed)));
        ESP_ERROR_CHECK(settings_set_blob(SEED_KEY, seed, sizeof(seed)));
    }
    uint8_t public_key[32];
    crypto_ed25519_key_pair(s_secret_key, public_key, seed); // wipes the seed
    base64(public_key, sizeof(public_key), s_public_key, sizeof(s_public_key));
    derive_code();
}

const char *identity_device_code(void)
{
    return s_code;
}

const char *identity_public_key(void)
{
    return s_public_key;
}

void identity_sign(const char *method, const char *path, const char *body, signature_t *out)
{
    time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    strftime(out->timestamp, sizeof(out->timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc);

    uint8_t nonce[16];
    check(psa_generate_random(nonce, sizeof(nonce)));
    hex(nonce, sizeof(nonce), out->nonce);

    uint8_t hash[32];
    char body_hash[65];
    sha256(body, hash);
    hex(hash, sizeof(hash), body_hash);

    char message[256];
    int len = snprintf(message, sizeof(message), "v2|%s|%s|%s|%s|%s", method, path, out->timestamp, out->nonce,
                       body_hash);
    ESP_ERROR_CHECK(len < (int)sizeof(message) ? ESP_OK : ESP_ERR_INVALID_SIZE);

    uint8_t signature[64];
    crypto_ed25519_sign(signature, s_secret_key, (const uint8_t *)message, len);
    base64(signature, sizeof(signature), out->signature, sizeof(out->signature));
}
