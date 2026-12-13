#include "service_can.h"

#include "bsp_can.h"
#include "platform_log.h"
#include "can_protocol.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <inttypes.h>

/* ==================== CAN 接收任务配置 ==================== */

#define CAN_RX_TASK_STACK_SIZE    4096U
#define CAN_RX_TASK_PRIORITY      10U
#define CAN_RX_TASK_CORE          1

#define CAN_RX_TIMEOUT_MS         100U
#define CAN_RX_ERROR_DELAY_MS     100U
#define CAN_RX_LOG_BUFFER_SIZE    128U

/* ==================== CAN 发送任务配置 ==================== */

#define CAN_TX_TASK_STACK_SIZE    4096U
#define CAN_TX_TASK_PRIORITY      9U
#define CAN_TX_TASK_CORE          1

#define CAN_TX_PERIOD_MS          2000U
#define CAN_TX_TIMEOUT_MS         100U
#define CAN_TX_LOG_BUFFER_SIZE    128U

/* 独立联调使用的配置请求参数 */
#define CAN_TX_TEST_REPORT_PERIOD_MS    20U

static void CanRxTask(void *arg)
{
    CanFrame_t frame = {0};
    ProjectError_t ret;

    uint64_t rx_time_ms;
    uint32_t rx_count = 0U;

    char log_buffer[CAN_RX_LOG_BUFFER_SIZE];
    (void)arg;

    //输出任务启动信息及实际运行核心
    snprintf(log_buffer,
             sizeof(log_buffer),
             "CanRxTask started, Core=%d",
             (int)xPortGetCoreID());

    Platform_LogInfo("CAN_RX", log_buffer);

    for(;;)
    {
        ret = BSP_CAN_Receive(&frame, CAN_RX_TIMEOUT_MS);

        if (ret == PROJECT_ERR_TIMEOUT ||
            ret == PROJECT_ERR_NO_DATA)
        {
            continue;
        }

        //处理不符合要求的报文
        if (ret == PROJECT_ERR_INVALID_ARG)
        {
            Platform_LogInfo("CAN_RX", "Invalid CAN frame");
            continue;
        }

        //处理其他接收异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("CAN_RX", "CAN receive failed");

            vTaskDelay(pdMS_TO_TICKS(CAN_RX_ERROR_DELAY_MS));
            continue;
        }

        //记录接收时间及成功接收次数
        rx_time_ms = Platform_GetUptimeMs();
        rx_count++;

        //格式化报文基本信息
        int offset = snprintf(log_buffer,
                              sizeof(log_buffer),
                              "Count=%" PRIu32
                              " Time=%" PRIu64
                              "ms ID=0x%03" PRIX32
                              " DLC=%u Data=",
                              rx_count,
                              rx_time_ms,
                              frame.id,
                              (unsigned int)frame.len);

        if (offset < 0 ||
            (size_t)offset >= sizeof(log_buffer))
        {
            continue;
        }

        //逐字节追加 CAN 报文数据
        for (uint8_t i = 0U; i < frame.len; i++)
        {
            size_t remaining = sizeof(log_buffer) - (size_t)offset;

            int written = snprintf(log_buffer + offset,
                                   remaining,
                                   " %02X",
                                   (unsigned int)frame.data[i]);

            if (written < 0 || (size_t)written >= remaining)
            {
                break;
            }

            offset += written;
        }
        //输出完整报文日志
        Platform_LogInfo("CAN_RX", log_buffer);
    }
}

static void CanTxTask(void *arg)
{
    CanConfigRequest_t request = {0};
    CanFrame_t frame = {0};

    ProjectError_t ret;

    uint16_t request_sequence = 1U;
    uint32_t tx_count = 0U;

    TickType_t last_wake_time;

    char log_buffer[CAN_TX_LOG_BUFFER_SIZE];

    (void)arg;

    //输出任务启动信息及实际运行核心
    snprintf(log_buffer,
             sizeof(log_buffer),
             "CanTxTask started, Core=%d",
             (int)xPortGetCoreID());

    Platform_LogInfo("CAN_TX", log_buffer);

    //初始化周期调度时间基准 
    last_wake_time = xTaskGetTickCount();
    for(;;)
    {
        //构造配置请求
        request.request_sequence = request_sequence;
        request.parameter_id = CAN_CONFIG_PARAM_REPORT_PERIOD;
        request.period_ms = CAN_TX_TEST_REPORT_PERIOD_MS;

        //调用公共协议层进行报文编码
        ret = can_protocol_encode_config_request(&request,
                                                 &frame);
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("CAN_TX",
                             "Config request encode failed");
        }
        else
        {
            ret = BSP_CAN_Send(&frame, CAN_TX_TIMEOUT_MS);
            switch (ret)
            {
                case PROJECT_OK:
                {
                    /* 成功提交发送请求 */
                    tx_count++;

                    /* 格式化发送报文基本信息 */
                    int offset = snprintf(
                        log_buffer,
                        sizeof(log_buffer),
                        "Count=%" PRIu32
                        " Seq=%u"
                        " ID=0x%03" PRIX32
                        " DLC=%u Data=",
                        tx_count,
                        (unsigned int)request_sequence,
                        frame.id,
                        (unsigned int)frame.len
                    );

                    if (offset >= 0 &&
                        (size_t)offset < sizeof(log_buffer))
                    {
                        /* 逐字节追加 CAN 报文数据 */
                        for (uint8_t i = 0U;
                             i < frame.len;
                             i++)
                        {
                            size_t remaining =
                                sizeof(log_buffer)
                                - (size_t)offset;

                            int written = snprintf(
                                log_buffer + offset,
                                remaining,
                                " %02X",
                                (unsigned int)frame.data[i]
                            );

                            if (written < 0 ||
                                (size_t)written >= remaining)
                            {
                                break;
                            }

                            offset += written;
                        }

                        Platform_LogInfo("CAN_TX", log_buffer);
                    }

                    /* 更新请求序号 */
                    request_sequence++;

                    break;
                }

                case PROJECT_ERR_BUSY:
                    Platform_LogInfo("CAN_TX",
                                     "CAN TX busy");
                    break;

                case PROJECT_ERR_TIMEOUT:
                    Platform_LogInfo("CAN_TX",
                                     "CAN TX timeout");
                    break;

                case PROJECT_ERR_INVALID_ARG:
                    Platform_LogInfo("CAN_TX",
                                     "Invalid CAN frame");
                    break;

                case PROJECT_ERR_UNAVAILABLE:
                    Platform_LogInfo("CAN_TX",
                                     "CAN controller unavailable");
                    break;

                default:
                    Platform_LogInfo("CAN_TX",
                                     "CAN transmit failed");
                    break;
            }                                         
        }
        xTaskDelayUntil(&last_wake_time,
                        pdMS_TO_TICKS(CAN_TX_PERIOD_MS));
    }
}


ProjectError_t Service_CAN_Start(void)
{
    ProjectError_t ret;
    BspCanState_t state;
    BaseType_t task_ret;
    //初始化 CAN 驱动
    ret = BSP_CAN_Init();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo("CAN_SERVICE", "CAN initialization failed");
        return ret;
    }
    Platform_LogInfo("CAN_SERVICE", "CAN initialized");

    //启动 CAN 控制器
    ret = BSP_CAN_Start();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo("CAN_SERVICE", "CAN start failed");
        return ret;
    }
    Platform_LogInfo("CAN_SERVICE", "CAN controller started");

    //查询 CAN 控制器状态
    ret = BSP_CAN_GetState(&state);

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo("CAN_SERVICE", "CAN state query failed");
        return ret;
    }

    //判断控制器是否进入运行状态
    if (state != BSP_CAN_STATE_RUNNING)
    {
        Platform_LogInfo("CAN_SERVICE", "CAN controller not running");
        return PROJECT_ERR_UNAVAILABLE;
    }
    Platform_LogInfo("CAN_SERVICE", "CAN controller running");

    //创建 CAN 接收任务，绑定 Core 1
    task_ret = xTaskCreatePinnedToCore(
        CanRxTask,
        "CanRxTask",
        CAN_RX_TASK_STACK_SIZE,
        NULL,
        CAN_RX_TASK_PRIORITY,
        NULL,
        CAN_RX_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        Platform_LogInfo("CAN_SERVICE", "CanRxTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("CAN_SERVICE", "CanRxTask created");

    //创建 CAN 发送任务，绑定 Core 1
    task_ret = xTaskCreatePinnedToCore(
        CanTxTask,
        "CanTxTask",
        CAN_TX_TASK_STACK_SIZE,
        NULL,
        CAN_TX_TASK_PRIORITY,
        NULL,
        CAN_TX_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        Platform_LogInfo("CAN_SERVICE",
                         "CanTxTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("CAN_SERVICE", "CanTxTask created");
    
    return PROJECT_OK;
}

