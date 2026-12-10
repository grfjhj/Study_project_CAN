#include "platform_log.h"

#include <inttypes.h>

#include "esp_log.h"
#include "esp_timer.h"

uint64_t Platform_GetUptimeMs(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

void Platform_LogInfo(const char *tag, const char *message)
{
    ESP_LOGI(tag, "[%" PRIu64 " ms] %s",
             Platform_GetUptimeMs(), message);
}