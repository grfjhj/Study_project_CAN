#include "service_monitor.h"

#include "platform_log.h"
#include "service_data.h"
#include "service_offline_cache.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <stdio.h>

/* ==================== 任务参数 ==================== */

#define MONITOR_TASK_STACK_SIZE    4096U
#define MONITOR_TASK_PRIORITY      3U
#define MONITOR_TASK_CORE          tskNO_AFFINITY

#define MONITOR_LOG_PERIOD_MS      1000U
#define MONITOR_LOG_BUFFER_SIZE    192U

/* ==================== 模块私有变量 ==================== */

static TaskHandle_t monitor_task_handle = NULL;

static void Monitor_LogSnapshot(
    const DataSnapshot_t *snapshot,
    uint32_t read_count,
    uint32_t timeout_count)
{
    char log_buffer[MONITOR_LOG_BUFFER_SIZE];

    // 使用局部快照副本
    const DataSampleRecord_t *record =
        &snapshot->record;

    // 获取当前 ESP32 运行时间
    uint64_t now_ms = Platform_GetUptimeMs();

    // 计算数据年龄
    uint64_t age_ms = now_ms - record->rx_time_ms;

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Read=%" PRIu32
        " Timeout=%" PRIu32
        " Seq=%" PRIu16
        " Value=%" PRIu16
        " Uptime=%" PRIu32 "ms"
        " RxTime=%" PRIu64 "ms"
        " Age=%" PRIu64 "ms",
        read_count,
        timeout_count,
        record->sample.sequence,
        record->sample.value,
        record->sample.uptime_ms,
        record->rx_time_ms,
        age_ms
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("MONITOR", log_buffer);
}


static void MonitorTask(void *arg)
{
    (void)arg;

    // MonitorTask 独立快照副本
    DataSnapshot_t snapshot = {0};

    // MonitorTask 独立统计
    uint32_t read_count = 0U;
    uint32_t timeout_count = 0U;

    // 固定周期运行参数
    TickType_t last_wake_time = xTaskGetTickCount();

    const TickType_t monitor_period =
        pdMS_TO_TICKS(MONITOR_LOG_PERIOD_MS);
    for (;;)
    {
        // 1. 输出当前任务运行信息
        Platform_LogCurrentTaskInfo();

        // 2. 获取最新快照副本
        ProjectError_t ret =
            Service_Data_GetSnapshot(&snapshot);

        // 3. 处理快照读取结果
        switch (ret)
        {
            case PROJECT_OK:

                // 成功读取有效快照
                read_count++;

                Monitor_LogSnapshot(
                    &snapshot,
                    read_count,
                    timeout_count
                );

                break;

            case PROJECT_ERR_NO_DATA:

                // 尚未收到有效采样
                Platform_LogInfo(
                    "MONITOR",
                    "Waiting for valid sample"
                );

                break;

            case PROJECT_ERR_TIMEOUT:

                // 获取互斥锁超时
                timeout_count++;

                Platform_LogInfo(
                    "MONITOR",
                    "Snapshot read timeout"
                );

                break;

            default:

                // 其他读取异常
                Platform_LogInfo(
                    "MONITOR",
                    "Get snapshot failed"
                );

                break;
        }
        // 4. 输出离线缓存统计
        Service_OfflineCache_LogStats();

        // 5. 保持固定监控周期
        vTaskDelayUntil(&last_wake_time,monitor_period);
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
