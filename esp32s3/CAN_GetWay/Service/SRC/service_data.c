#include "service_data.h"

#include "platform_log.h"
#include "service_can_buffer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <stdio.h>

#define DATA_TASK_STACK_SIZE       4096U
#define DATA_TASK_PRIORITY         10U
#define DATA_TASK_CORE             0

#define DATA_TASK_ERROR_DELAY_MS   1U
#define DATA_LOG_BUFFER_SIZE       128U
#define DATA_LOG_PERIOD_MS         1000U

static TaskHandle_t data_task_handle = NULL;

static void DataTask(void *arg)
{
    CanRxRecord_t record = {0};
    ProjectError_t ret;

    uint32_t rx_count = 0U;
    uint64_t last_log_time_ms;

    char log_buffer[DATA_LOG_BUFFER_SIZE];

    (void)arg;

    // 注册当前任务为 RX 缓冲区消费者
    Service_CAN_RegisterRxConsumer();

    // 输出任务启动信息
    Platform_LogCurrentTaskInfo();

    last_log_time_ms = Platform_GetUptimeMs();
    for(;;)
    {
        uint64_t now_ms = Platform_GetUptimeMs();

        if (now_ms - last_log_time_ms >= DATA_LOG_PERIOD_MS)
        {
            Platform_LogCurrentTaskInfo();
            last_log_time_ms = now_ms;
        }

        // 从 RX 缓冲区读取接收记录
        ret = Service_CAN_PopRx(&record);

        // 缓冲区为空，阻塞等待生产者通知
        if (ret == PROJECT_ERR_NO_DATA)
        {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        // 处理其他读取异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("DATA", "RX buffer pop failed");

            vTaskDelay(pdMS_TO_TICKS(DATA_TASK_ERROR_DELAY_MS));
            continue;
        }

        // 检查 CAN 帧数据长度
        if (record.frame.len > CAN_FRAME_MAX_DATA_LEN)
        {
            Platform_LogInfo("DATA", "Invalid CAN frame length");
            continue;
        }

        rx_count++;

        int offset = snprintf(
            log_buffer,
            sizeof(log_buffer),
            "Count=%" PRIu32
            " Time=%" PRIu64
            "ms ID=0x%03" PRIX32
            " DLC=%u Data=",
            rx_count,
            record.rx_time_ms,
            record.frame.id,
            (unsigned int)record.frame.len
        );

        if (offset < 0 ||
            (size_t)offset >= sizeof(log_buffer))
        {
            continue;
        }

        // 逐字节追加 CAN 报文数据
        for (uint8_t i = 0U; i < record.frame.len; i++)
        {
            size_t remaining =
                sizeof(log_buffer) - (size_t)offset;

            int written = snprintf(
                log_buffer + offset,
                remaining,
                " %02X",
                (unsigned int)record.frame.data[i]
            );

            if (written < 0 ||
                (size_t)written >= remaining)
            {
                break;
            }

            offset += written;
        }
        // 输出完整接收报文
        Platform_LogInfo("DATA", log_buffer);
    }
}

ProjectError_t Service_Data_Start(void)
{
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        DataTask,
        "DataTask",
        DATA_TASK_STACK_SIZE,
        NULL,
        DATA_TASK_PRIORITY,
        &data_task_handle,
        DATA_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        Platform_LogInfo("APP", "DataTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("APP", "DataTask created");
    return PROJECT_OK;
}
