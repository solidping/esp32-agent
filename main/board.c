#include "board.h"

#include "driver/gpio.h"
#include "sdkconfig.h"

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
