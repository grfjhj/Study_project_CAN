#include "service_mock_ui.h"

#include "service_data.h"
#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <stdio.h>

/* ==================== 任务参数 ==================== */

#define MOCK_UI_TASK_STACK_SIZE      4096U
#define MOCK_UI_TASK_PRIORITY        4U
#define MOCK_UI_TASK_CORE            0

#define MOCK_UI_READ_PERIOD_MS       100U
#define MOCK_UI_LOG_PERIOD_MS        1000U

#define MOCK_UI_LOG_BUFFER_SIZE      160U

/* ==================== 模块私有变量 ==================== */

static TaskHandle_t mock_ui_task_handle = NULL;

//模拟界面日志输出
static void MockUi_LogSnapshot(const DataSnapshot_t *snapshot,uint32_t read_count,uint32_t timeout_count)
{
    char log_buffer[MOCK_UI_LOG_BUFFER_SIZE];

    const DataSampleRecord_t *record =
        &snapshot->record;

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Read=%" PRIu32
        " Timeout=%" PRIu32
        " Seq=%" PRIu16
        " Value=%" PRIu16
        " Uptime=%" PRIu32 "ms"
        " RxTime=%" PRIu64 "ms",
        read_count,
        timeout_count,
        record->sample.sequence,
        record->sample.value,
        record->sample.uptime_ms,
        record->rx_time_ms
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("MOCK_UI", log_buffer);
}

//模拟界面任务
static void MockUiTask(void *arg)
{
    (void)arg;

    DataSnapshot_t snapshot = {0};

    uint32_t read_count = 0U;
    uint32_t timeout_count = 0U;

    uint64_t last_log_time_ms = Platform_GetUptimeMs();

    TickType_t last_wake_time = xTaskGetTickCount();

    const TickType_t read_period =
        pdMS_TO_TICKS(MOCK_UI_READ_PERIOD_MS);

    // 输出任务启动信息
    Platform_LogCurrentTaskInfo();

    for(;;)
    {
        // 1. 获取最新采样快照副本
        ProjectError_t ret =
            Service_Data_GetSnapshot(&snapshot);

        // 2. 统计读取结果
        if (ret == PROJECT_OK)
        {
            read_count++;
        }
        else if (ret == PROJECT_ERR_TIMEOUT)
        {
            timeout_count++;
        }

        // 3. 获取当前运行时间
        uint64_t now_ms = Platform_GetUptimeMs();

        // 4. 每秒输出一次模拟界面信息
        if (now_ms - last_log_time_ms >=
            MOCK_UI_LOG_PERIOD_MS)
        {
            switch (ret)
            {
                case PROJECT_OK:

                    MockUi_LogSnapshot(
                        &snapshot,
                        read_count,
                        timeout_count
                    );

                    break;

                case PROJECT_ERR_NO_DATA:

                    Platform_LogInfo(
                        "MOCK_UI",
                        "Waiting for valid sample"
                    );

                    break;

                case PROJECT_ERR_TIMEOUT:

                    Platform_LogInfo(
                        "MOCK_UI",
                        "Snapshot read timeout"
                    );

                    break;

                default:

                    Platform_LogInfo(
                        "MOCK_UI",
                        "Get snapshot failed"
                    );

                    break;
            }

            last_log_time_ms = now_ms;
        }

        // 5. 保持固定读取周期
        vTaskDelayUntil(&last_wake_time,read_period);
    }
}

/* ==================== 启动模拟界面服务 ==================== */

ProjectError_t Service_MockUi_Start(void)
{
    // 防止重复创建任务
    if (mock_ui_task_handle != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    BaseType_t task_ret = xTaskCreatePinnedToCore(
        MockUiTask,
        "MockUiTask",
        MOCK_UI_TASK_STACK_SIZE,
        NULL,
        MOCK_UI_TASK_PRIORITY,
        &mock_ui_task_handle,
        MOCK_UI_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        mock_ui_task_handle = NULL;

        Platform_LogInfo("APP","MockUiTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("APP","MockUiTask created");

    return PROJECT_OK;
}