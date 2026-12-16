#include "sample_pipeline.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "main.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include "bsp_can.h"
#include "platform_log.h"

#include "can_protocol.h"
#include "can_id.h"
#include "ring_buffer.h"

#include "sample_service.h"
#include "can_service.h"
#include "config_service.h"
#include "health_service.h"

enum {
    SAMPLE_BUFFER_CAPACITY = 32,

    SAMPLE_STACK_WORDS = 128,
    CAN_TX_STACK_WORDS = 384,
    CAN_RX_STACK_WORDS = 256,

    CAN_HEARTBEAT_PERIOD_MS = 1000,
    CAN_RX_QUEUE_LENGTH = 16,

    CONFIG_APPLY_TIMEOUT_MS = 100,
    CAN_TX_IDLE_TIMEOUT_MS = 100,

    CAN_TX_MAILBOX_COUNT = 3
};

/* ==================== 采样缓冲区 ==================== */

static CanSample_t sample_storage[SAMPLE_BUFFER_CAPACITY];

static RingBuffer sample_buffer;

/* ==================== CAN 接收队列 ==================== */

static StaticQueue_t rx_queue_control;

static uint8_t rx_queue_storage[
    CAN_RX_QUEUE_LENGTH * sizeof(CanFrame_t)
];

static QueueHandle_t rx_queue;

/* ==================== 任务句柄 ==================== */

static TaskHandle_t sample_task_handle;
static TaskHandle_t tx_task_handle;
static TaskHandle_t rx_task_handle;

/* ==================== 采样共享状态 ==================== */

/* 成功生成过首个有效样本后保持为 true */
static bool sample_ready;

/* 当前是否存在等待发送或重试的样本 */
static bool sample_pending;

/* CanTxTask 是否正在执行一次样本发送 */
static bool sample_tx_busy;

/* ==================== 配置交换状态 ==================== */

/*
 * 同一时刻只有 CanRxTask 可以提交一个配置请求。
 * 所属任务在短临界区内完成配置应用及结果更新。
 *
 * owner 为 NULL 表示当前没有待执行的配置。
 */
typedef struct {
    TaskHandle_t owner;
    uint8_t parameter_id;
    uint16_t target_value;
    uint16_t applied_value;
    ProjectError_t result;
} ConfigExchange_t;

static ConfigExchange_t config_exchange;

/* ==================== 重复请求记录 ==================== */

/*
 * 保存最近一次成功完成的设置请求及应答。
 * 仅由 CanRxTask 访问。
 */
static bool last_request_valid;

static CanConfigRequest_t last_request;

static CanConfigResponse_t last_response;

/* ==================== CAN 接收中断 ==================== */

void BSP_CAN_OnRxPendingFromISR(void)
{
    CanFrame_t frame;

    BaseType_t higher_priority_task_woken = pdFALSE;

    /* 0 超时，立即读取当前接收帧 */
    if (BSP_CAN_Receive(&frame, 0U) != PROJECT_OK) {
        health_service_record_rx_error_from_isr();
        return;
    }

    if (xQueueSendFromISR(
            rx_queue,
            &frame,
            &higher_priority_task_woken) != pdPASS) {

        health_service_record_rx_drop_from_isr();
    }

    portYIELD_FROM_ISR(higher_priority_task_woken);
}

/* ==================== 配置应用 ==================== */

/*
 * 由 SampleTask 调用。
 * 调用期间已经进入临界区。
 *
 * 此函数内不允许进行阻塞等待、串口输出或 CAN 发送。
 */
static ProjectError_t apply_sample_config(
    uint8_t parameter_id,
    uint16_t value,
    TickType_t *period,
    TickType_t *last_wake,
    bool *enabled)
{
    ProjectError_t result;

    switch (parameter_id)
    {
    case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

        result = sample_service_set_period(value);

        if (result == PROJECT_OK) {
            *period = pdMS_TO_TICKS(value);
            *last_wake = xTaskGetTickCount();
        }

        return result;

    case CAN_CONFIG_PARAM_SOURCE:
    {
        SampleSource source;

        result = config_service_decode_source(
            value,
            &source);

        if (result != PROJECT_OK) {
            return result;
        }

        return sample_service_set_source(source);
    }

    case CAN_CONFIG_PARAM_ENABLED:

        result = sample_service_set_enabled(value);

        if (result != PROJECT_OK) {
            return result;
        }

        *enabled = (value != 0U);

        if (!*enabled)
        {
            /*
             * 停采时清空尚未上报的样本。
             * 保留累计覆盖次数。
             */
            size_t dropped = sample_buffer.dropped;

            ring_buffer_reset(&sample_buffer);

            sample_buffer.dropped = dropped;

            /* 丢弃之前等待邮箱重试的样本 */
            sample_pending = false;
        }
        else
        {
            /* 恢复后从当前时间重新计算采样节拍 */
            *last_wake = xTaskGetTickCount();
        }

        return PROJECT_OK;

    default:
        return PROJECT_ERR_INVALID_ARG;
    }
}

/*
 * SampleTask 处理属于自己的配置通知。
 */
static void process_sample_config(
    TickType_t *period,
    TickType_t *last_wake,
    bool *enabled)
{
    bool completed = false;

    taskENTER_CRITICAL();

    if (config_exchange.owner == sample_task_handle)
    {
        ProjectError_t result = apply_sample_config(
            config_exchange.parameter_id,
            config_exchange.target_value,
            period,
            last_wake,
            enabled);

        config_exchange.result = result;

        if (result == PROJECT_OK) {
            config_exchange.applied_value =
                config_exchange.target_value;
        }

        config_exchange.owner = NULL;

        completed = true;
    }

    taskEXIT_CRITICAL();

    if (completed) {
        xTaskNotifyGive(rx_task_handle);
    }
}

/*
 * CanTxTask 处理上报周期配置。
 */
static void process_report_config(
    TickType_t *report_period,
    TickType_t *last_report)
{
    bool completed = false;

    taskENTER_CRITICAL();

    if (config_exchange.owner == tx_task_handle)
    {
        uint16_t value = config_exchange.target_value;

        if (config_exchange.parameter_id ==
                CAN_CONFIG_PARAM_REPORT_PERIOD &&
            value >= CONFIG_MIN_REPORT_PERIOD_MS &&
            value <= CONFIG_MAX_REPORT_PERIOD_MS)
        {
            *report_period = pdMS_TO_TICKS(value);
            *last_report = xTaskGetTickCount();

            config_exchange.applied_value = value;
            config_exchange.result = PROJECT_OK;
        }
        else
        {
            config_exchange.result =
                PROJECT_ERR_INVALID_ARG;
        }

        config_exchange.owner = NULL;

        completed = true;
    }

    taskEXIT_CRITICAL();

    if (completed) {
        xTaskNotifyGive(rx_task_handle);
    }
}

/*
 * CanRxTask 向所属任务提交配置并等待确认。
 *
 * 所属任务应用配置和写回结果在同一个短临界区完成。
 * 超时时只撤销仍未执行的配置。
 */
static ProjectError_t request_config_apply(
    TaskHandle_t owner,
    const CanConfigRequest_t *request,
    uint16_t *out_applied_value)
{
    if (owner == NULL ||
        request == NULL ||
        out_applied_value == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 清除上一次可能遗留的唤醒通知 */
    (void)ulTaskNotifyTake(pdTRUE, 0U);

    taskENTER_CRITICAL();

    config_exchange.owner = owner;

    config_exchange.parameter_id =
        request->parameter_id & CAN_CONFIG_PARAM_MASK;

    config_exchange.target_value = request->period_ms;

    config_exchange.applied_value = 0U;
    config_exchange.result = PROJECT_ERR_BUSY;

    taskEXIT_CRITICAL();

    xTaskNotifyGive(owner);

    TickType_t start = xTaskGetTickCount();

    const TickType_t timeout =
        pdMS_TO_TICKS(CONFIG_APPLY_TIMEOUT_MS);

    for (;;)
    {
        TickType_t elapsed =
            xTaskGetTickCount() - start;

        taskENTER_CRITICAL();

        /* 所属任务已经完成配置应用 */
        if (config_exchange.owner == NULL)
        {
            ProjectError_t result =
                config_exchange.result;

            *out_applied_value =
                config_exchange.applied_value;

            taskEXIT_CRITICAL();

            return result;
        }

        /* 配置仍未执行，撤销本次请求 */
        if (elapsed >= timeout)
        {
            config_exchange.owner = NULL;

            taskEXIT_CRITICAL();

            return PROJECT_ERR_TIMEOUT;
        }

        taskEXIT_CRITICAL();

        /*
         * 通知仅用于唤醒。
         * 收到通知后仍需重新检查配置交换状态。
         */
        (void)ulTaskNotifyTake(
            pdTRUE,
            timeout - elapsed);
    }
}

/* ==================== 采样任务 ==================== */

static void SampleTask(void *argument)
{
    (void)argument;

    TickType_t period =
        pdMS_TO_TICKS(SAMPLE_SERVICE_DEFAULT_PERIOD_MS);

    TickType_t last_wake = xTaskGetTickCount();

    bool enabled = true;

    for (;;)
    {
        TickType_t wait_ticks = portMAX_DELAY;

        if (enabled)
        {
            TickType_t now = xTaskGetTickCount();

            TickType_t elapsed = now - last_wake;

            wait_ticks = (elapsed < period)
                       ? period - elapsed
                       : 0U;
        }

        /*
         * 正常采集时等待下一个采样周期。
         * 停采时仅等待新的配置通知。
         */
        if (ulTaskNotifyTake(pdTRUE, wait_ticks) != 0U)
        {
            process_sample_config(
                &period,
                &last_wake,
                &enabled);

            continue;
        }

        if (!enabled) {
            continue;
        }

        TickType_t now = xTaskGetTickCount();

        TickType_t elapsed = now - last_wake;

        if (elapsed < period) {
            continue;
        }

        /* 跳过已经错过的采样周期，避免连续补采 */
        last_wake += elapsed - elapsed % period;

        CanSample_t sample;

        ProjectError_t result =
            sample_service_generate(&sample);

        health_service_record_sample(result);

        if (result != PROJECT_OK) {
            continue;
        }

        taskENTER_CRITICAL();

        ring_buffer_push(
            &sample_buffer,
            &sample);

        sample_ready = sample_service_is_ready();

        taskEXIT_CRITICAL();
    }
}

/* ==================== 采样帧上报 ==================== */

/*
 * 从环形缓冲区取出最新样本。
 *
 * 如果上一帧发送失败且没有更新的样本，
 * 可以继续尝试发送原有待发送样本。
 */
static void report_latest_sample(void)
{
    static CanSample_t pending_sample;

    bool new_sample = false;
    bool should_send = false;

    size_t dropped;

    taskENTER_CRITICAL();

    while (ring_buffer_pop(
               &sample_buffer,
               &pending_sample)) {

        new_sample = true;
    }

    if (new_sample) {
        sample_pending = true;
    }

    dropped = sample_buffer.dropped;

    if (sample_pending) {
        sample_tx_busy = true;
        should_send = true;
    }

    taskEXIT_CRITICAL();

    if (!should_send) {
        return;
    }

    /*
     * 只有选中新的上报样本时才增加计划上报次数。
     * 同一帧重复尝试发送不重复统计。
     */
    if (new_sample) {
        health_service_record_report();
    }

    ProjectError_t result =
        can_service_send_sample(
            &pending_sample,
            dropped);

    taskENTER_CRITICAL();

    /*
     * 发送成功后清除待发送标志。
     * 编码参数错误时也放弃该样本。
     *
     * 邮箱超时等异常保留待发送样本。
     * 若停采已经清除了标志，此处不能重新置位。
     */
    if (result == PROJECT_OK ||
        result == PROJECT_ERR_INVALID_ARG) {

        sample_pending = false;
    }

    sample_tx_busy = false;

    taskEXIT_CRITICAL();
}

/* ==================== CAN 发送任务 ==================== */

static void CanTxTask(void *argument)
{
    (void)argument;

    TickType_t report_period =
        pdMS_TO_TICKS(CONFIG_DEFAULT_REPORT_PERIOD_MS);

    const TickType_t heartbeat_period =
        pdMS_TO_TICKS(CAN_HEARTBEAT_PERIOD_MS);

    TickType_t last_report = xTaskGetTickCount();

    TickType_t last_heartbeat = last_report;

    for (;;)
    {
        TickType_t now = xTaskGetTickCount();

        TickType_t elapsed = now - last_report;

        /* 周期上报最新样本 */
        if (elapsed >= report_period)
        {
            last_report +=
                elapsed - elapsed % report_period;

            report_latest_sample();
        }

        /*
         * 即使采样停止或采样帧发送失败，
         * 也需要继续检查心跳周期。
         */
        now = xTaskGetTickCount();

        elapsed = now - last_heartbeat;

        if (elapsed >= heartbeat_period)
        {
            last_heartbeat +=
                elapsed - elapsed % heartbeat_period;

            bool ready;

            taskENTER_CRITICAL();

            ready = sample_ready;

            taskEXIT_CRITICAL();

            (void)can_service_send_heartbeat(ready);

            health_service_log();
        }

        /* 重新计算距离下一个周期边界的等待时间 */
        now = xTaskGetTickCount();

        TickType_t report_elapsed =
            now - last_report;

        TickType_t heartbeat_elapsed =
            now - last_heartbeat;

        TickType_t wait_ticks = 0U;

        if (report_elapsed < report_period &&
            heartbeat_elapsed < heartbeat_period)
        {
            TickType_t wait_report =
                report_period - report_elapsed;

            TickType_t wait_heartbeat =
                heartbeat_period - heartbeat_elapsed;

            wait_ticks = (wait_report < wait_heartbeat)
                       ? wait_report
                       : wait_heartbeat;
        }

        /* 等待下一次上报、心跳或配置通知 */
        if (ulTaskNotifyTake(pdTRUE, wait_ticks) != 0U)
        {
            process_report_config(
                &report_period,
                &last_report);
        }
    }
}

/* ==================== 重复请求判断 ==================== */

static bool is_duplicate_request(
    const CanConfigRequest_t *request)
{
    if (!last_request_valid) {
        return false;
    }

    return request->request_sequence ==
               last_request.request_sequence &&
           request->parameter_id ==
               last_request.parameter_id &&
           request->period_ms ==
               last_request.period_ms;
}

/*
 * 停采成功后，等待正在执行的采样发送结束。
 * 同时等待已提交的 CAN 邮箱释放。
 *
 * 避免成功停采应答发出后，
 * 之前已提交的采样帧仍滞留在发送邮箱中。
 */
static bool wait_sample_tx_idle(void)
{
    TickType_t start = xTaskGetTickCount();

    const TickType_t timeout =
        pdMS_TO_TICKS(CAN_TX_IDLE_TIMEOUT_MS);

    for (;;)
    {
        bool busy;

        taskENTER_CRITICAL();

        busy = sample_tx_busy;

        taskEXIT_CRITICAL();

        if (!busy &&
            BSP_CAN_GetFreeMailboxCount() ==
                CAN_TX_MAILBOX_COUNT) {

            return true;
        }

        if ((xTaskGetTickCount() - start) >= timeout) {
            return false;
        }

        vTaskDelay(1U);
    }
}

/* ==================== 配置请求处理 ==================== */

static void handle_config_request(
    const CanConfigRequest_t *request)
{
    CanConfigResponse_t response;

    ConfigAction_t action;

    ProjectError_t result;

    bool is_query =
        (request->parameter_id &
         CAN_CONFIG_QUERY_FLAG) != 0U;

    /*
     * 仅复用最近一次成功设置请求的应答。
     * 查询始终读取当前已确认配置。
     */
    if (!is_query && is_duplicate_request(request))
    {
        response = last_response;
    }
    else
    {
        result = config_service_prepare(
            request,
            &action,
            &response);

        if (result != PROJECT_OK) {
            return;
        }

        if (action != CONFIG_ACTION_REPLY)
        {
            TaskHandle_t owner;

            if (action == CONFIG_ACTION_APPLY_SAMPLE) {
                owner = sample_task_handle;
            }
            else if (action == CONFIG_ACTION_APPLY_REPORT) {
                owner = tx_task_handle;
            }
            else {
                return;
            }

            uint16_t applied_value = 0U;

            ProjectError_t apply_result =
                request_config_apply(
                    owner,
                    request,
                    &applied_value);

            if (apply_result == PROJECT_ERR_TIMEOUT)
            {
                Platform_LogInfo(
                    "CanRx",
                    "config apply timeout");

                return;
            }

            result = config_service_complete(
                request,
                apply_result,
                applied_value,
                &response);

            if (result != PROJECT_OK)
            {
                Platform_LogInfo(
                    "CanRx",
                    "config confirmation failed");

                return;
            }
        }

        /*
         * 配置已经确认生效后再记录。
         * 即使第一次应答发送失败，重复请求也无需重新应用。
         */
        if (!is_query &&
            response.result_code ==
                CAN_CONFIG_RESULT_OK)
        {
            last_request = *request;

            last_response = response;

            last_request_valid = true;
        }
    }

    /*
     * 停采请求已经生效后，
     * 对首次请求和重复请求都执行发送收尾检查。
     */
    if (request->parameter_id ==
            CAN_CONFIG_PARAM_ENABLED &&
        request->period_ms == 0U &&
        response.result_code ==
            CAN_CONFIG_RESULT_OK)
    {
        if (!wait_sample_tx_idle())
        {
            Platform_LogInfo(
                "CanRx",
                "stop sampling: CAN busy");

            return;
        }
    }

    /*
     * 编码、提交及错误统计由 CAN 服务负责。
     * 此处不重复累加发送统计。
     */
    (void)can_service_send_config_response(&response);
}

/* ==================== CAN 接收任务 ==================== */

static void CanRxTask(void *argument)
{
    (void)argument;

    if (BSP_CAN_Start() != PROJECT_OK)
    {
        Platform_LogInfo(
            "CanRx",
            "CAN start failed");

        Error_Handler();
    }

    for (;;)
    {
        CanFrame_t frame;

        if (xQueueReceive(
                rx_queue,
                &frame,
                portMAX_DELAY) != pdPASS) {

            continue;
        }

        /*
         * 保留原有回环测试兼容性。
         * 仅处理配置请求，忽略本机其他类型报文。
         */
        if (frame.id != CAN_ID_CONFIG_REQUEST) {
            continue;
        }

        CanConfigRequest_t request;

        ProjectError_t result =
            can_service_decode_config_request(
                &frame,
                &request);

        if (result != PROJECT_OK) {
            continue;
        }

        handle_config_request(&request);
    }
}

/* ==================== 应用启动 ==================== */

bool sample_pipeline_start(void)
{
    /* 初始化共享状态 */
    sample_ready = false;
    sample_pending = false;
    sample_tx_busy = false;

    last_request_valid = false;

    config_exchange = (ConfigExchange_t){0};

    /* 初始化原有采样环形缓冲区 */
    ring_buffer_init(
        &sample_buffer,
        sample_storage,
        sizeof(sample_storage[0]),
        SAMPLE_BUFFER_CAPACITY);

    /* 初始化四个服务 */
    health_service_init();

    sample_service_init();

    can_service_init();

    if (config_service_init() != PROJECT_OK)
    {
        Platform_LogInfo(
            "F103",
            "config service init failed");

        return false;
    }

    /* 创建静态 CAN 接收队列 */
    rx_queue = xQueueCreateStatic(
        CAN_RX_QUEUE_LENGTH,
        sizeof(CanFrame_t),
        rx_queue_storage,
        &rx_queue_control);

    if (rx_queue == NULL) {
        return false;
    }

    /* 创建 CAN 发送任务 */
    if (xTaskCreate(
            CanTxTask,
            "CanTxTask",
            CAN_TX_STACK_WORDS,
            NULL,
            tskIDLE_PRIORITY + 1U,
            &tx_task_handle) != pdPASS) {

        return false;
    }

    /* 创建采样任务 */
    if (xTaskCreate(
            SampleTask,
            "SampleTask",
            SAMPLE_STACK_WORDS,
            NULL,
            tskIDLE_PRIORITY + 2U,
            &sample_task_handle) != pdPASS)
    {
        vTaskDelete(tx_task_handle);

        tx_task_handle = NULL;

        return false;
    }

    /* 创建 CAN 接收任务 */
    if (xTaskCreate(
            CanRxTask,
            "CanRxTask",
            CAN_RX_STACK_WORDS,
            NULL,
            tskIDLE_PRIORITY + 3U,
            &rx_task_handle) != pdPASS)
    {
        vTaskDelete(sample_task_handle);
        vTaskDelete(tx_task_handle);

        sample_task_handle = NULL;
        tx_task_handle = NULL;

        return false;
    }

    return true;
}