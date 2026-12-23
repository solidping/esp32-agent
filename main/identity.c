#include "identity.h"

#include <stdint.h>
#include <string.h>

#include "esp_random.h"
#include "mbedtls/platform_util.h"
#include "psa/crypto.h"
#include "settings.h"

#define PRIVATE_KEY_SIZE 32
#define PUBLIC_KEY_SIZE 65

// Crockford base32: no I, L, O or U, so a code read on a phone is typed without mistakes.
static const char ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

static char s_code[DEVICE_CODE_LEN + 1];
static char s_hotspot_password[HOTSPOT_PASSWORD_LEN + 1];

static void check(psa_status_t status)
{
    ESP_ERROR_CHECK(status == PSA_SUCCESS ? ESP_OK : ESP_FAIL);
}

static void derive_code(const uint8_t *public_key, size_t len)
{
    uint8_t hash[32];
    size_t hash_len;
    check(psa_hash_compute(PSA_ALG_SHA_256, public_key, len, hash, sizeof(hash), &hash_len));

    uint64_t bits = 0;
    for (int i = 0; i < 5; i++) {
        bits = bits << 8 | hash[i];
    }
    char *out = s_code;
    for (int i = 0; i < 8; i++) {
        if (i == 4) {
            *out++ = '-';
        }
        *out++ = ALPHABET[bits >> (35 - 5 * i) & 31];
    }
    *out = '\0';
}

static void load_key(void)
{
    check(psa_crypto_init());

    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attributes, 256);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));

    uint8_t private_key[PRIVATE_KEY_SIZE];
    size_t len;
    psa_key_id_t key;
    if (settings_get_blob("key", private_key, sizeof(private_key))) {
        check(psa_import_key(&attributes, private_key, sizeof(private_key), &key));
    } else {
        check(psa_generate_key(&attributes, &key));
        check(psa_export_key(key, private_key, sizeof(private_key), &len));
        ESP_ERROR_CHECK(settings_set_blob("key", private_key, sizeof(private_key)));
    }
    mbedtls_platform_zeroize(private_key, sizeof(private_key));

    uint8_t public_key[PUBLIC_KEY_SIZE];
    check(psa_export_public_key(key, public_key, sizeof(public_key), &len));
    derive_code(public_key, len);
    // Nothing signs yet: the connection to the server will keep the key loaded.
    check(psa_destroy_key(key));
}

void identity_init(void)
{
    load_key();

    if (!settings_get_blob("ap_password", s_hotspot_password, sizeof(s_hotspot_password))) {
        uint8_t random[HOTSPOT_PASSWORD_LEN];
        esp_fill_random(random, sizeof(random));
        for (int i = 0; i < HOTSPOT_PASSWORD_LEN; i++) {
            // Digits and lowercase letters: a phone keyboard starts in lowercase.
            char c = ALPHABET[random[i] & 31];
            s_hotspot_password[i] = c >= 'A' ? c + ('a' - 'A') : c;
        }
        s_hotspot_password[HOTSPOT_PASSWORD_LEN] = '\0';
        ESP_ERROR_CHECK(settings_set_blob("ap_password", s_hotspot_password, sizeof(s_hotspot_password)));
    }
}

const char *identity_device_code(void)
{
    return s_code;
}

const char *identity_hotspot_password(void)
{
    return s_hotspot_password;
}
