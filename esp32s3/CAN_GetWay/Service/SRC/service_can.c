#include "service_can.h"

#include "bsp_can.h"
#include "platform_log.h"
#include "service_can_buffer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <inttypes.h>

/* ==================== CAN 接收任务配置 ==================== */

#define CAN_RX_TASK_STACK_SIZE    4096U
#define CAN_RX_TASK_PRIORITY      12U
#define CAN_RX_TASK_CORE          1

#define CAN_RX_TIMEOUT_MS         100U
#define CAN_RX_ERROR_DELAY_MS     100U

/* ==================== CAN 发送任务配置 ==================== */

#define CAN_TX_TASK_STACK_SIZE    4096U
#define CAN_TX_TASK_PRIORITY      11U
#define CAN_TX_TASK_CORE          1


#define CAN_TX_TIMEOUT_MS         100U
#define CAN_TX_ERROR_DELAY_MS     1U
#define CAN_TX_LOG_BUFFER_SIZE    128U



/* ==================== 任务句柄 ==================== */

static TaskHandle_t can_rx_task_handle = NULL;
static TaskHandle_t can_tx_task_handle = NULL;

static void CanRxTask(void *arg)
{
    CanRxRecord_t record = {0};
    ProjectError_t ret;

    uint64_t last_log_time_ms = 0U;

    

    (void)arg;

    //输出任务启动信息及实际运行核心
    Platform_LogCurrentTaskInfo();

    last_log_time_ms = Platform_GetUptimeMs();

    for(;;)
    {
        // 每隔 1 秒输出一次任务运行信息
        uint64_t now_ms = Platform_GetUptimeMs();

        if (now_ms - last_log_time_ms >= 1000U)
        {
            Platform_LogCurrentTaskInfo();
            last_log_time_ms = now_ms;
        }

        //从 CAN 控制器接收报文
        ret = BSP_CAN_Receive(&record.frame, CAN_RX_TIMEOUT_MS);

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

        // 记录实际接收时间
        record.rx_time_ms = Platform_GetUptimeMs();

        // 将接收记录写入跨核 RX 缓冲区
        ret = Service_CAN_PushRx(&record);

        // RX 缓冲区已满，拒绝计数由缓冲区模块维护
        if (ret == PROJECT_ERR_BUSY)
        {
            continue;
        }

        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("CAN_RX", "RX buffer push failed");
        }
    }
}

static void CanTxTask(void *arg)
{
    CanFrame_t frame = {0};
    ProjectError_t ret;

    uint32_t tx_count = 0U;
    uint64_t last_log_time_ms;

    char log_buffer[CAN_TX_LOG_BUFFER_SIZE];

    (void)arg;

    // 注册当前任务为 TX 缓冲区消费者
    Service_CAN_RegisterTxConsumer();

    // 输出任务启动信息
    Platform_LogCurrentTaskInfo();

    last_log_time_ms = Platform_GetUptimeMs();
    for(;;)
    {
        uint64_t now_ms = Platform_GetUptimeMs();

        if (now_ms - last_log_time_ms >= 1000U)
        {
            Platform_LogCurrentTaskInfo();
            last_log_time_ms = now_ms;
        }

        // 从 TX 缓冲区读取待发送帧
        ret = Service_CAN_PopTx(&frame);

        // 缓冲区为空，阻塞等待生产者通知
        if (ret == PROJECT_ERR_NO_DATA)
        {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        // 处理其他读取异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("CAN_TX", "TX buffer pop failed");

            vTaskDelay(pdMS_TO_TICKS(CAN_TX_ERROR_DELAY_MS));
            continue;
        }

        // 调用 BSP 发送 CAN 帧
        ret = BSP_CAN_Send(&frame, CAN_TX_TIMEOUT_MS);

        switch (ret)
        {
            case PROJECT_OK:
            {
                tx_count++;

                snprintf(log_buffer,
                         sizeof(log_buffer),
                         "Count=%" PRIu32
                         " ID=0x%03" PRIX32
                         " DLC=%u",
                         tx_count,
                         frame.id,
                         (unsigned int)frame.len);

                Platform_LogInfo("CAN_TX", log_buffer);

                break;
            }

            case PROJECT_ERR_BUSY:
                Platform_LogInfo("CAN_TX", "CAN TX busy");
                break;

            case PROJECT_ERR_TIMEOUT:
                Platform_LogInfo("CAN_TX", "CAN TX timeout");
                break;

            case PROJECT_ERR_INVALID_ARG:
                Platform_LogInfo("CAN_TX", "Invalid CAN frame");
                break;

            case PROJECT_ERR_UNAVAILABLE:
                Platform_LogInfo("CAN_TX",
                                 "CAN controller unavailable");
                break;

            default:
                Platform_LogInfo("CAN_TX", "CAN transmit failed");
                break;
        }
    }
}


ProjectError_t Service_CAN_Start(void)
{
    ProjectError_t ret;
    BspCanState_t state;
    BaseType_t task_ret;

    // 初始化跨核收发缓冲区
    Service_CAN_BufferInit();

    Platform_LogInfo("CAN_SERVICE",
                     "CAN RX and TX buffers initialized");
                     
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
        &can_rx_task_handle,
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
        &can_tx_task_handle,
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
