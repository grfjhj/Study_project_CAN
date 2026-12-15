#include "service_can.h"

#include "bsp_can.h"

#include "service_can_buffer.h"
#include "service_config.h"

#include "can_id.h"
#include "can_protocol.h"
#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"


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



/* ==================== 任务句柄 ==================== */

static TaskHandle_t can_rx_task_handle = NULL;
static TaskHandle_t can_tx_task_handle = NULL;

/* ==================== CAN 通信统计 ==================== */

// CAN 收发累计统计
static CanStats_t can_stats = {0};

// CAN 统计数据保护锁
static portMUX_TYPE can_stats_lock =
    portMUX_INITIALIZER_UNLOCKED;


//CAN 接收结果统计
static void Can_RecordRxResult(ProjectError_t result)
{
    // 正常接收等待超时，不计入异常
    if (result == PROJECT_ERR_TIMEOUT ||
        result == PROJECT_ERR_NO_DATA)
    {
        return;
    }

    portENTER_CRITICAL(&can_stats_lock);

    switch (result)
    {
        case PROJECT_OK:

            can_stats.rx_success_count++;
            break;

        case PROJECT_ERR_INVALID_ARG:

            can_stats.rx_invalid_count++;
            break;

        default:

            can_stats.rx_error_count++;
            break;
    }

    // 退出统计临界区
    portEXIT_CRITICAL(&can_stats_lock);
}

//CAN 发送结果统计
static void Can_RecordTxResult(ProjectError_t result)
{
    // 进入统计临界区
    portENTER_CRITICAL(&can_stats_lock);

    switch (result)
    {
        case PROJECT_OK:

            can_stats.tx_submit_count++;
            break;

        case PROJECT_ERR_BUSY:

            can_stats.tx_busy_count++;
            break;

        case PROJECT_ERR_TIMEOUT:

            can_stats.tx_timeout_count++;
            break;

        case PROJECT_ERR_INVALID_ARG:

            can_stats.tx_invalid_count++;
            break;

        case PROJECT_ERR_UNAVAILABLE:

            can_stats.tx_unavailable_count++;
            break;

        default:

            can_stats.tx_other_error_count++;
            break;
    }

    // 退出统计临界区
    portEXIT_CRITICAL(&can_stats_lock);
}

//CAN 收发统计查询
ProjectError_t Service_CAN_GetStats(
    CanStats_t *out_stats
)
{
    // 检查输出参数
    if (out_stats == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 进入统计临界区
    portENTER_CRITICAL(&can_stats_lock);

    // 复制完整收发统计
    *out_stats = can_stats;

    // 退出统计临界区
    portEXIT_CRITICAL(&can_stats_lock);

    return PROJECT_OK;
}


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
        // 1. 获取当前系统时间
        uint64_t now_ms = Platform_GetUptimeMs();

        // 2. 每隔 1 秒输出任务运行信息
        if (now_ms - last_log_time_ms >= 1000U)
        {
            Platform_LogCurrentTaskInfo();

            last_log_time_ms = now_ms;
        }

        // 3. 从 CAN 控制器接收报文
        ret = BSP_CAN_Receive(
            &record.frame,
            CAN_RX_TIMEOUT_MS
        );

        // 4. 成功接收后立即保存接收时间
        if (ret == PROJECT_OK)
        {
            record.rx_time_ms =
                Platform_GetUptimeMs();
        }

        // 5. 统计 BSP 接收结果
        Can_RecordRxResult(ret);

        // 6. 正常等待超时或无数据
        if (ret == PROJECT_ERR_TIMEOUT ||
            ret == PROJECT_ERR_NO_DATA)
        {
            continue;
        }

        // 7. 非法报文
        if (ret == PROJECT_ERR_INVALID_ARG)
        {
            continue;
        }

        // 8. 其他接收异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo(
                "CAN_RX",
                "CAN receive failed"
            );

            vTaskDelay(
                pdMS_TO_TICKS(CAN_RX_ERROR_DELAY_MS)
            );

            continue;
        }
        // 9. 将接收记录写入跨核 RX 缓冲区
        ret = Service_CAN_PushRx(&record);

        // 10. RX 缓冲区已满
        // 拒绝计数由缓冲区模块独立维护
        if (ret == PROJECT_ERR_BUSY)
        {
            continue;
        }

        // 11. 其他缓冲区写入异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo(
                "CAN_RX",
                "RX buffer push failed"
            );
        }
    }
}

//配置发送结果反馈
static void Can_ReportConfigTxResult(
    const CanFrame_t *frame,
    ProjectError_t tx_result,
    uint64_t tx_time_ms
)
{
    CanConfigRequest_t request = {0};

    ConfigTxResult_t result = {0};

    // 1. 检查输入参数
    if (frame == NULL)
    {
        return;
    }

    // 2. 仅处理配置请求报文
    if (frame->id != CAN_ID_CONFIG_REQUEST)
    {
        return;
    }
    // 3. 调用公共协议层解析配置请求
    ProjectError_t ret =
        can_protocol_decode_config_request(
            frame,
            &request
        );

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "CAN_TX",
            "Config request decode failed"
        );

        return;
    }
    // 4. 提取目标节点号
    result.node_id =
        (uint8_t)(
            frame->id &
            ((1U << CAN_ID_FUNCTION_SHIFT) - 1U)
        );

    // 5. 保存请求序号
    result.request_sequence =
        request.request_sequence;

    // 6. 保存配置参数编号
    result.parameter_id =
        request.parameter_id;

    // 7. 保存发送接口返回结果
    result.result = tx_result;

    // 8. 保存发送接口处理完成时间
    result.tx_time_ms = tx_time_ms;

    // 9. 将发送结果反馈给配置服务
    ret = Service_Config_OnTxResult(&result);

    // 10. 配置服务尚未初始化
    if (ret == PROJECT_ERR_UNAVAILABLE)
    {
        return;
    }

    // 11. 配置发送结果队列已满
    if (ret == PROJECT_ERR_BUSY)
    {
        portENTER_CRITICAL(&can_stats_lock);

        can_stats.config_tx_result_reject_count++;

        portEXIT_CRITICAL(&can_stats_lock);

        Platform_LogInfo(
            "CAN_TX",
            "Config TX result queue full"
        );

        return;
    }

    // 12. 其他反馈异常
    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "CAN_TX",
            "Config TX result delivery failed"
        );
    }
}


static void CanTxTask(void *arg)
{
    CanFrame_t frame = {0};
    ProjectError_t ret;

    uint64_t last_log_time_ms;

    (void)arg;

    // 注册当前任务为 TX 缓冲区消费者
    Service_CAN_RegisterTxConsumer();

    // 输出任务启动信息
    Platform_LogCurrentTaskInfo();

    last_log_time_ms = Platform_GetUptimeMs();
    for(;;)
    {
         // 1. 获取当前系统时间
        uint64_t now_ms = Platform_GetUptimeMs();

        // 2. 周期输出任务运行信息
        if (now_ms - last_log_time_ms >= 1000U)
        {
            Platform_LogCurrentTaskInfo();

            last_log_time_ms = now_ms;
        }

        // 3. 从 TX 环形缓冲区读取待发送帧
        ret = Service_CAN_PopTx(&frame);

        // 4. 缓冲区为空，阻塞等待生产者通知
        if (ret == PROJECT_ERR_NO_DATA)
        {
            ulTaskNotifyTake(
                pdTRUE,
                portMAX_DELAY
            );

            continue;
        }

        // 5. 处理其他读取异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo(
                "CAN_TX",
                "TX buffer pop failed"
            );

            vTaskDelay(
                pdMS_TO_TICKS(CAN_TX_ERROR_DELAY_MS)
            );

            continue;
        }

        // 6. 调用 BSP 发送 CAN 帧
        ret = BSP_CAN_Send(
            &frame,
            CAN_TX_TIMEOUT_MS
        );

        // 7. 立即记录发送接口处理完成时间
        uint64_t tx_time_ms =
            Platform_GetUptimeMs();
        // 8. 配置请求发送结果反馈
        Can_ReportConfigTxResult(
            &frame,
            ret,
            tx_time_ms
        );

        // 9. 统计发送接口处理结果
        Can_RecordTxResult(ret);
        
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
