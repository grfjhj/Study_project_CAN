#include "platform_log.h"

#include <inttypes.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

void Platform_LogCurrentTaskInfo(void)
{
    char log_buffer[128];

    snprintf(log_buffer,
             sizeof(log_buffer),
             "Task=%s Core=%d Priority=%u",
             pcTaskGetName(NULL),
             (int)xPortGetCoreID(),
             (unsigned int)uxTaskPriorityGet(NULL));

    Platform_LogInfo("TASK", log_buffer);
}
