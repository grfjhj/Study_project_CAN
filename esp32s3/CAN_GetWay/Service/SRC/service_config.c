#include "service_config.h"

#include "platform_log.h"
#include "service_can_buffer.h"
#include "can_protocol.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <stdio.h>

#define CONFIG_TASK_STACK_SIZE     4096U
#define CONFIG_TASK_PRIORITY       6U
#define CONFIG_TASK_CORE           0

#define CONFIG_REQUEST_PERIOD_MS   2000U
#define CONFIG_REPORT_PERIOD_MS    20U
#define CONFIG_LOG_BUFFER_SIZE     128U

static TaskHandle_t config_task_handle = NULL;

static void ConfigTask(void *arg)
{
    CanConfigRequest_t request = {0};
    CanFrame_t frame = {0};

    ProjectError_t ret;

    uint16_t request_sequence = 1U;
    uint32_t submit_count = 0U;

    TickType_t last_wake_time;

    char log_buffer[CONFIG_LOG_BUFFER_SIZE];

    (void)arg;

    last_wake_time = xTaskGetTickCount();

    for (;;)
    {
        Platform_LogCurrentTaskInfo();

        request.request_sequence = request_sequence;
        request.parameter_id = CAN_CONFIG_PARAM_REPORT_PERIOD;
        request.period_ms = CONFIG_REPORT_PERIOD_MS;

        // 调用公共协议层完成编码
        ret = can_protocol_encode_config_request(
            &request,
            &frame
        );

        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("CONFIG",
                             "Config request encode failed");
        }
        else
        {
            // 将编码后的 CAN 帧提交到 TX 缓冲区
            ret = Service_CAN_PushTx(&frame);

            if (ret == PROJECT_OK)
            {
                submit_count++;

                snprintf(log_buffer,
                         sizeof(log_buffer),
                         "Submit=%" PRIu32
                         " Seq=%u"
                         " ID=0x%03" PRIX32
                         " Period=%ums",
                         submit_count,
                         (unsigned int)request_sequence,
                         frame.id,
                         (unsigned int)request.period_ms);

                Platform_LogInfo("CONFIG", log_buffer);

                // 成功入队后更新请求序号
                request_sequence++;
            }
            else if (ret == PROJECT_ERR_BUSY)
            {
                Platform_LogInfo("CONFIG",
                                 "TX buffer full");
            }
            else
            {
                Platform_LogInfo("CONFIG",
                                 "TX buffer push failed");
            }
        }
        // 每隔 2000 ms 提交一次配置请求
        xTaskDelayUntil(
            &last_wake_time,
            pdMS_TO_TICKS(CONFIG_REQUEST_PERIOD_MS)
        );
    }
}

ProjectError_t Service_Config_Start(void)
{
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        ConfigTask,
        "ConfigTask",
        CONFIG_TASK_STACK_SIZE,
        NULL,
        CONFIG_TASK_PRIORITY,
        &config_task_handle,
        CONFIG_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        Platform_LogInfo("APP", "ConfigTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("APP", "ConfigTask created");
    return PROJECT_OK;
}
