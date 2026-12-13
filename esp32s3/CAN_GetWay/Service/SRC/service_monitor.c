#include "service_monitor.h"

#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MONITOR_TASK_STACK_SIZE    4096U
#define MONITOR_TASK_PRIORITY      3U
#define MONITOR_TASK_CORE          tskNO_AFFINITY
#define MONITOR_LOG_PERIOD_MS      1000U

static TaskHandle_t monitor_task_handle = NULL;

static void MonitorTask(void *arg)
{
    (void)arg;

    for (;;)
    {
        Platform_LogCurrentTaskInfo();

        vTaskDelay(pdMS_TO_TICKS(MONITOR_LOG_PERIOD_MS));
    }
}

ProjectError_t Service_Monitor_Start(void)
{
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        MonitorTask,
        "MonitorTask",
        MONITOR_TASK_STACK_SIZE,
        NULL,
        MONITOR_TASK_PRIORITY,
        &monitor_task_handle,
        MONITOR_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        Platform_LogInfo("APP", "MonitorTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("APP", "MonitorTask created");
    return PROJECT_OK;
}
