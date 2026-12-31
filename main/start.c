#include "start.h"

#include <string.h>

#include "esp_ota_ops.h"
#include "esp_system.h"

static const char *s_reason = "unknown";

static const char *read_reason(void)
{
    esp_ota_img_states_t state;
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
        return "power-on";
    case ESP_RST_SW:
        // An update ends with an ordinary restart. Its first start is the one that is not confirmed yet.
        return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
                       state == ESP_OTA_IMG_PENDING_VERIFY
                   ? "update"
                   : "restart";
    case ESP_RST_EXT:
    case ESP_RST_USB:
    case ESP_RST_JTAG:
        return "restart";
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP:
        return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return "watchdog";
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
        return "brownout";
    default:
        return "unknown";
    }
}

void start_init(void)
{
    s_reason = read_reason();
}

const char *start_reason(void)
{
    return s_reason;
}

bool start_was_crash(void)
{
    return strcmp(s_reason, "crash") == 0 || strcmp(s_reason, "watchdog") == 0;
}
