#include "update.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http.h"
#include "mbedtls/base64.h"
#include "monocypher-ed25519.h"
#include "psa/crypto.h"
#include "settings.h"
#include "setup.h"
#include "wifi.h"

#define HOUR_S (60 * 60)
#define RETRY_S HOUR_S
#define CONFIRM_RETRY_MS 5000

static const char *TAG = "update";

// {CONFIG_AGENT_UPDATE_URL}/{board}.json, written by scripts/publish.mjs. The signature covers the three
// other values: neither the site nor who answers in its place can choose what the board runs.
typedef struct {
    char version[32];
    char sha256[65];
} release_t;

static uint8_t s_key[32];
static esp_timer_handle_t s_deadline;
static volatile bool s_requested;
static volatile bool s_installing;

static bool parse_version(const char *text, unsigned out[3])
{
    char rest;
    return sscanf(text, "%u.%u.%u%c", &out[0], &out[1], &out[2], &rest) == 3;
}

static bool is_newer(const char *version, const char *than)
{
    unsigned a[3], b[3];
    if (!parse_version(version, a) || !parse_version(than, b)) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) {
            return a[i] > b[i];
        }
    }
    return false;
}

static bool decode(const char *text, uint8_t *out, size_t size)
{
    size_t written;
    return mbedtls_base64_decode(out, size, &written, (const uint8_t *)text, strlen(text)) == 0 && written == size;
}

// Reads what the site offers to this kind of board. False without a valid answer.
static bool look(release_t *release)
{
    static http_answer_t answer;
    if (!http_get(CONFIG_AGENT_UPDATE_URL "/" CONFIG_AGENT_BOARD_ID ".json", &answer)) {
        return false;
    }
    char encoded[96];
    uint8_t signature[64];
    if (answer.status != 200 || !json_text(answer.body, "version", release->version, sizeof(release->version)) ||
        !json_text(answer.body, "sha256", release->sha256, sizeof(release->sha256)) ||
        !json_text(answer.body, "signature", encoded, sizeof(encoded))) {
        ESP_LOGW(TAG, "no usable answer, HTTP status %d", answer.status);
        return false;
    }
    char message[192];
    int len = snprintf(message, sizeof(message), "solidping-esp32-agent|" CONFIG_AGENT_BOARD_ID "|%s|%s",
                       release->version, release->sha256);
    if (!decode(encoded, signature, sizeof(signature)) ||
        crypto_ed25519_check(signature, s_key, (const uint8_t *)message, len) != 0) {
        ESP_LOGE(TAG, "version %s refused: wrong signature", release->version);
        return false;
    }
    return true;
}

static bool is_wanted(const release_t *release)
{
    const char *running = esp_app_get_description()->version;
    if (!is_newer(release->version, running)) {
        ESP_LOGI(TAG, "version %s is up to date", running);
        return false;
    }
    esp_app_desc_t failed;
    const esp_partition_t *partition = esp_ota_get_last_invalid_partition();
    if (partition != NULL && esp_ota_get_partition_description(partition, &failed) == ESP_OK &&
        strncmp(failed.version, release->version, sizeof(failed.version)) == 0) {
        ESP_LOGW(TAG, "version %s did not work on this board, waiting for the next one", release->version);
        return false;
    }
    return true;
}

// Copies the answer into the partition and hashes it on the way.
static bool receive(esp_http_client_handle_t client, esp_ota_handle_t ota, uint8_t hash[32])
{
    static char buffer[4096];
    psa_hash_operation_t sha256 = PSA_HASH_OPERATION_INIT;
    bool ok = psa_hash_setup(&sha256, PSA_ALG_SHA_256) == PSA_SUCCESS;
    int len = 0;
    while (ok && (len = esp_http_client_read(client, buffer, sizeof(buffer))) > 0) {
        ok = psa_hash_update(&sha256, (const uint8_t *)buffer, len) == PSA_SUCCESS &&
             esp_ota_write(ota, buffer, len) == ESP_OK;
    }
    size_t written;
    ok = ok && len == 0 && esp_http_client_is_complete_data_received(client) &&
         psa_hash_finish(&sha256, hash, 32, &written) == PSA_SUCCESS;
    psa_hash_abort(&sha256);
    return ok;
}

static bool download(const char *url, const esp_partition_t *partition, uint8_t hash[32])
{
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 10000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return false;
    }
    bool ok = false;
    esp_ota_handle_t ota;
    if (esp_http_client_open(client, 0) == ESP_OK && esp_http_client_fetch_headers(client) >= 0 &&
        esp_http_client_get_status_code(client) == 200 &&
        esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &ota) == ESP_OK) {
        ok = receive(client, ota, hash);
        if (ok) {
            ok = esp_ota_end(ota) == ESP_OK; // also checks that this is a firmware for this chip
        } else {
            esp_ota_abort(ota);
        }
    }
    esp_http_client_cleanup(client);
    return ok;
}

// Restarts on the new firmware. Returns only when it failed.
static void install(const release_t *release)
{
    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);
    char url[256];
    snprintf(url, sizeof(url), CONFIG_AGENT_UPDATE_URL "/" CONFIG_AGENT_BOARD_ID "-%s.bin", release->version);
    ESP_LOGI(TAG, "downloading version %s", release->version);

    uint8_t hash[32];
    if (!download(url, partition, hash)) {
        ESP_LOGW(TAG, "the download failed");
        return;
    }
    char text[65];
    for (int i = 0; i < 32; i++) {
        sprintf(text + 2 * i, "%02x", hash[i]);
    }
    // The version inside the file must be the announced one, otherwise the board would install it again and again.
    esp_app_desc_t description;
    if (strcmp(text, release->sha256) != 0 || esp_ota_get_partition_description(partition, &description) != ESP_OK ||
        strncmp(description.version, release->version, sizeof(description.version)) != 0) {
        ESP_LOGE(TAG, "version %s refused: not the signed file", release->version);
        return;
    }
    while (setup_is_open()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (esp_ota_set_boot_partition(partition) == ESP_OK) {
        ESP_LOGI(TAG, "restarting on version %s", release->version);
        esp_restart();
    }
}

static void give_up(void *arg)
{
    ESP_LOGE(TAG, "this version cannot look for updates, going back to the previous one");
    esp_ota_mark_app_invalid_rollback_and_reboot();
}

// The first start of a new firmware: it is kept once it proved that it can be replaced.
static void confirm(void)
{
    static release_t release;
    while (!wifi_is_online() || !look(&release)) {
        vTaskDelay(pdMS_TO_TICKS(CONFIRM_RETRY_MS));
    }
    esp_timer_stop(s_deadline);
    ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
    ESP_LOGI(TAG, "version %s works, it is kept", esp_app_get_description()->version);
}

// Up to a quarter longer: many boards start at the same instant after a power cut.
// 0: the frequency chosen on the setup page, read all along so that a new choice counts at once.
static void wait(int seconds)
{
    int64_t start = esp_timer_get_time();
    int extra = esp_random() % 1000;
    while (!s_requested) {
        int64_t least_s = seconds > 0 ? seconds : settings_load_update_hours() * HOUR_S;
        if (esp_timer_get_time() - start >= least_s * 1000000 + least_s * 250 * extra) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static bool may_look(void)
{
    static settings_t settings;
    settings_load(&settings);
    return (s_requested || !settings.manual_updates) && wifi_is_online() && !setup_is_open();
}

static void run(void *arg)
{
    static release_t release;
    if (s_deadline != NULL) {
        confirm();
    }
    wait(CONFIG_AGENT_UPDATE_DELAY_S);
    while (true) {
        while (!may_look()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        s_requested = false;
        bool answered = look(&release);
        if (answered && is_wanted(&release)) {
            s_installing = true;
            install(&release);
            s_installing = false;
            answered = false;
        }
        wait(answered ? 0 : RETRY_S);
    }
}

void update_init(void)
{
    esp_ota_img_states_t state;
    bool is_new = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
                  state == ESP_OTA_IMG_PENDING_VERIFY;
    if (!decode(CONFIG_AGENT_UPDATE_KEY, s_key, sizeof(s_key))) {
        ESP_LOGW(TAG, "built without an update key: no updates");
        esp_ota_mark_app_valid_cancel_rollback();
        return;
    }
    if (is_new) {
        // A timer, so that a new firmware whose tasks hang is given up too.
        const esp_timer_create_args_t args = {.callback = give_up, .name = "update"};
        ESP_ERROR_CHECK(esp_timer_create(&args, &s_deadline));
        ESP_ERROR_CHECK(esp_timer_start_once(s_deadline, CONFIG_AGENT_UPDATE_CONFIRM_S * 1000000LL));
    }
    // TLS runs on this task.
    xTaskCreate(run, "update", 8192, NULL, 3, NULL);
}

void update_request(void)
{
    s_requested = true;
}

bool update_is_installing(void)
{
    return s_installing;
}
