#include "board.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "esp_system.h"
#include "sdkconfig.h"
#include "soc/soc.h"
#if __has_include("soc/lp_aon_reg.h")
#include "soc/lp_aon_reg.h"
#define DOWNLOAD_BOOT_REG LP_AON_SYS_CFG_REG
#define DOWNLOAD_BOOT_BIT LP_AON_FORCE_DOWNLOAD_BOOT
#elif __has_include("soc/rtc_cntl_reg.h")
#include "soc/rtc_cntl_reg.h"
#define DOWNLOAD_BOOT_REG RTC_CNTL_OPTION1_REG
#define DOWNLOAD_BOOT_BIT RTC_CNTL_FORCE_DOWNLOAD_BOOT
#endif

#if CONFIG_AGENT_LED_ACTIVE_LOW
#define LED_LIT 0
#else
#define LED_LIT 1
#endif

#if CONFIG_AGENT_RGB_GPIO >= 0
static rmt_channel_handle_t s_rgb;
static rmt_encoder_handle_t s_rgb_encoder;

// One WS2812 LED. Its bits are pulses, in ticks of 0.1 us.
static void rgb_init(void)
{
#if CONFIG_AGENT_RGB_POWER_GPIO >= 0
    gpio_config_t power = {
        .pin_bit_mask = 1ULL << CONFIG_AGENT_RGB_POWER_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&power));
    gpio_set_level(CONFIG_AGENT_RGB_POWER_GPIO, 1);
#endif
    rmt_tx_channel_config_t channel = {
        .gpio_num = CONFIG_AGENT_RGB_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL,
        .trans_queue_depth = 1,
    };
    ESP_ERROR_CHECK(rmt_new_tx_channel(&channel, &s_rgb));
    rmt_bytes_encoder_config_t encoder = {
        .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
        .flags.msb_first = 1,
    };
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&encoder, &s_rgb_encoder));
    ESP_ERROR_CHECK(rmt_enable(s_rgb));
}
#endif

void board_init(void)
{
#if CONFIG_AGENT_RGB_GPIO >= 0
    rgb_init();
#endif
#if CONFIG_AGENT_BUTTON_GPIO >= 0
    gpio_config_t button = {
        .pin_bit_mask = 1ULL << CONFIG_AGENT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));
#endif
#if CONFIG_AGENT_LED_GPIO >= 0
    gpio_config_t led = {
        .pin_bit_mask = 1ULL << CONFIG_AGENT_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&led));
#endif
}

bool board_button_pressed(void)
{
#if CONFIG_AGENT_BUTTON_GPIO >= 0
    return gpio_get_level(CONFIG_AGENT_BUTTON_GPIO) == 0;
#else
    return false;
#endif
}

void board_led(bool on)
{
#if CONFIG_AGENT_LED_GPIO >= 0
    gpio_set_level(CONFIG_AGENT_LED_GPIO, on ? LED_LIT : !LED_LIT);
#else
    (void)on;
#endif
}

void board_rgb(uint8_t red, uint8_t green, uint8_t blue)
{
#if CONFIG_AGENT_RGB_GPIO >= 0
    static uint8_t shown[3] = {0xff, 0xff, 0xff}; // in the order of the LED, read during the transmission
    const uint8_t wanted[3] = {green, red, blue};
    if (memcmp(shown, wanted, sizeof(shown)) == 0) {
        return;
    }
    rmt_tx_wait_all_done(s_rgb, -1);
    memcpy(shown, wanted, sizeof(shown));
    const rmt_transmit_config_t once = {0};
    ESP_ERROR_CHECK(rmt_transmit(s_rgb, s_rgb_encoder, shown, sizeof(shown), &once));
#else
    (void)red, (void)green, (void)blue;
#endif
}

void board_restart_to_flash(void)
{
#ifdef DOWNLOAD_BOOT_REG
    // This bit survives a reset: scripts/flash.sh clears it once the new firmware is written.
    REG_SET_BIT(DOWNLOAD_BOOT_REG, DOWNLOAD_BOOT_BIT);
#endif
    esp_restart();
}
