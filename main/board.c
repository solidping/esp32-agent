#include "board.h"

#include "driver/gpio.h"
#include "esp_system.h"
#include "sdkconfig.h"
#include "soc/soc.h"
#if __has_include("soc/lp_aon_reg.h")
#include "soc/lp_aon_reg.h"
#define DOWNLOAD_BOOT_REG LP_AON_SYS_CFG_REG
#define DOWNLOAD_BOOT_BIT LP_AON_FORCE_DOWNLOAD_BOOT
#else
#include "soc/rtc_cntl_reg.h"
#define DOWNLOAD_BOOT_REG RTC_CNTL_OPTION1_REG
#define DOWNLOAD_BOOT_BIT RTC_CNTL_FORCE_DOWNLOAD_BOOT
#endif

void board_init(void)
{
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
    gpio_set_level(CONFIG_AGENT_LED_GPIO, on);
#else
    (void)on;
#endif
}

void board_restart_to_flash(void)
{
    // This bit survives a reset: scripts/flash.sh clears it once the new firmware is written.
    REG_SET_BIT(DOWNLOAD_BOOT_REG, DOWNLOAD_BOOT_BIT);
    esp_restart();
}
