#include "sample_pipeline.h"

#include <stdint.h>
#include <stdio.h>
#include <sys/_types.h>
#include "main.h"  

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include "bsp_can.h"

#include "can_protocol.h"
#include "can_id.h"
#include "platform_log.h"
#include "ring_buffer.h"
#include "sample.h"

enum {
    SAMPLE_PERIOD_MS = 10,
    SAMPLE_BUFFER_CAPACITY = 32,
    SAMPLE_LOG_LIMIT = 10,
    SAMPLE_STACK_WORDS = 128,
    CAN_TX_STACK_WORDS = 384,
    CAN_REPORT_PERIOD_MS = 10,
    CAN_HEARTBEAT_PERIOD_MS = 1000,
    CAN_MAILBOX_TIMEOUT_MS = 2,
    CAN_RX_QUEUE_LENGTH = 16,
    CAN_RX_STACK_WORDS = 256
};

static CanSample_t sample_storage[SAMPLE_BUFFER_CAPACITY];  //存放样本的数组
static RingBuffer sample_buffer;                            //管理这个数组的结构体

static StaticQueue_t rx_queue_control;
static uint8_t rx_queue_storage[CAN_RX_QUEUE_LENGTH * sizeof(CanFrame_t)];  //实际存放 CAN 帧的内存
static QueueHandle_t rx_queue;      

static TaskHandle_t sample_task_handle;
static TaskHandle_t tx_task_handle;
static TaskHandle_t rx_task_handle;

static uint16_t effective_sample_ms = SAMPLE_PERIOD_MS;     //多久采一次样
static uint16_t effective_report_ms = CAN_REPORT_PERIOD_MS; //多久尝试上报一次采样帧

static volatile uint32_t rx_queue_drops;        //帧已读出，但放不进软件接收队列
static volatile uint32_t rx_read_errors;        //从 CAN 外设读帧失败
static volatile uint32_t response_send_errors;  //命令处理完，但提交应答帧失败

void BSP_CAN_OnRxPendingFromISR(void)
{
    CanFrame_t frame;
    BaseType_t higher_priority_task_woken = pdFALSE;

    //当前 BSP 的 0 超时路径立即取帧，成功后会重新开启 FIFO0 通知
    if (BSP_CAN_Receive(&frame, 0U) != PROJECT_OK) {
        ++rx_read_errors;
        return;
    }
    if (xQueueSendFromISR(rx_queue, &frame,
                          &higher_priority_task_woken) != pdPASS) {
        ++rx_queue_drops;
    }

    portYIELD_FROM_ISR(higher_priority_task_woken);
}


static void SampleTask(void *argument)
{
    (void)argument;

    TickType_t period = pdMS_TO_TICKS(SAMPLE_PERIOD_MS);
    TickType_t last_wake = xTaskGetTickCount();
    uint16_t sequence = 0;

    for (;;)
    {
        TickType_t now = xTaskGetTickCount();
        TickType_t elapsed = now - last_wake;
        TickType_t wait_ticks = 0U;

        if (elapsed < period) {
            wait_ticks = period - elapsed;  //距离下一次采样还有多久
        }

        uint32_t requested_ms = 0U;

        if (xTaskNotifyWait(0U, UINT32_MAX,
                            &requested_ms, wait_ticks) == pdTRUE) {
            period = pdMS_TO_TICKS(requested_ms);
            last_wake = xTaskGetTickCount();

            /* 已切换采样节拍，通知 CanRxTask 可以应答。 */
            xTaskNotify(rx_task_handle, requested_ms, eSetValueWithOverwrite);
            continue;
        }

        now = xTaskGetTickCount();
        elapsed = now - last_wake;
        if (elapsed < period) {
            continue;
        }

        last_wake += elapsed - elapsed % period;

        CanSample_t sample;
        if (!sample_read(&sample.value)) {
            continue;
        }

        sample.uptime_ms = (uint32_t)Platform_GetUptimeMs();
        sample.sequence = sequence++;

        taskENTER_CRITICAL();
        ring_buffer_push(&sample_buffer, &sample);
        taskEXIT_CRITICAL();

        
    }
}

static void log_sample_frame(const CanSample_t *sample,
                             const CanFrame_t *frame,
                             size_t dropped)
{
    char message[96];
    int length = snprintf(
        message, sizeof(message),
        "seq=%u t=%lums val=%u id=0x%03X dlc=%u "
        "data=%02X %02X %02X %02X %02X %02X %02X %02X drop=%lu",
        (unsigned)sample->sequence,
        (unsigned long)sample->uptime_ms,
        (unsigned)sample->value,
        (unsigned)frame->id,
        (unsigned)frame->len,
        (unsigned)frame->data[0], (unsigned)frame->data[1],
        (unsigned)frame->data[2], (unsigned)frame->data[3],
        (unsigned)frame->data[4], (unsigned)frame->data[5],
        (unsigned)frame->data[6], (unsigned)frame->data[7],
        (unsigned long)dropped);

    if (length > 0 && (size_t)length < sizeof(message)) {
        Platform_LogInfo("CanTx", message);
    }
}

static void CanTxTask(void *argument)
{
    (void)argument;

    TickType_t report_period = pdMS_TO_TICKS(CAN_REPORT_PERIOD_MS);
    const TickType_t heartbeat_period = pdMS_TO_TICKS(CAN_HEARTBEAT_PERIOD_MS);

    TickType_t last_report = xTaskGetTickCount();
    TickType_t last_heartbeat = last_report;

    CanSample_t pending_sample = {0};
    bool sample_pending = false;
    bool sample_ready = false;
    size_t dropped = 0U;

    unsigned logged = 0U;
    uint32_t sample_submitted = 0U;
    uint32_t heartbeat_submitted = 0U;
    uint32_t mailbox_timeouts = 0U;
    uint32_t errors = 0U;
    for(;;)
    {
        TickType_t now = xTaskGetTickCount();
        TickType_t elapsed = now - last_report;

        if (elapsed >= report_period)
        {
            //跳到最近的上报周期边界，任务晚醒时避免连续补发
            last_report += elapsed - elapsed % report_period;
            taskENTER_CRITICAL();
            while (ring_buffer_pop(&sample_buffer, &pending_sample)) {
                sample_pending = true;
                sample_ready = true;
            }
            dropped = sample_buffer.dropped;
            taskEXIT_CRITICAL();

            if (sample_pending)
            {
                CanFrame_t frame;
                ProjectError_t result =
                    can_protocol_encode_sample(&pending_sample, &frame);
                
                if (result != PROJECT_OK) 
                {
                    ++errors;
                    sample_pending = false;
                }
                else 
                {
                    result = BSP_CAN_Send(&frame, CAN_MAILBOX_TIMEOUT_MS);
                    if (result == PROJECT_OK)
                    {
                        ++sample_submitted;
                        sample_pending = false;

                        if (logged < SAMPLE_LOG_LIMIT)
                        {
                            log_sample_frame(&pending_sample, &frame, dropped);
                            ++logged;
                        }
                    }
                    else if(result == PROJECT_ERR_TIMEOUT)
                    {
                        ++mailbox_timeouts;
                    }
                    else 
                    {
                        ++errors;
                    }
                }
            }
        }
        //即使采样失败或邮箱超时，也要检查心跳是否到期
        now = xTaskGetTickCount();
        elapsed = now - last_heartbeat;

        if (elapsed >= heartbeat_period)
        {
            last_heartbeat += elapsed - elapsed % heartbeat_period;

            taskENTER_CRITICAL();
            if (!ring_buffer_is_empty(&sample_buffer)) {
                sample_ready = true;
            }
            taskEXIT_CRITICAL();

            CanHeartbeat_t heartbeat = {
                .uptime_ms = (uint32_t)Platform_GetUptimeMs(),
                .status = sample_ready ? CAN_HEARTBEAT_STATUS_SAMPLE_READY : 0U
            };

            CanFrame_t frame;
            ProjectError_t result =
                can_protocol_encode_heartbeat(&heartbeat, &frame);

            if (result == PROJECT_OK) {
                result = BSP_CAN_Send(&frame, CAN_MAILBOX_TIMEOUT_MS);
            }

            if (result == PROJECT_OK) {
                ++heartbeat_submitted;
            } else if (result == PROJECT_ERR_TIMEOUT) {
                ++mailbox_timeouts;
            } else {
                ++errors;
            }

            char message[128];
            int length = snprintf(
                message, sizeof(message),
                "sample_submit=%lu hb_submit=%lu complete=%lu "
                "mb_timeout=%lu err=%lu",
                (unsigned long)sample_submitted,
                (unsigned long)heartbeat_submitted,
                (unsigned long)BSP_CAN_GetTxCompleteCount(),
                (unsigned long)mailbox_timeouts,
                (unsigned long)errors);

            if (length > 0 && (size_t)length < sizeof(message)) {
                Platform_LogInfo("CanTx", message);
            }
        }
        //发送和日志都会耗时，重新取 tick，再等最近的周期边界
        now = xTaskGetTickCount();
        TickType_t report_elapsed = now - last_report;
        TickType_t heartbeat_elapsed = now - last_heartbeat;

        TickType_t wait_ticks = 0U;

        if (report_elapsed < report_period &&
            heartbeat_elapsed < heartbeat_period)
        {
            TickType_t wait_report = report_period - report_elapsed;
            TickType_t wait_heartbeat = heartbeat_period - heartbeat_elapsed;

            wait_ticks = (wait_report < wait_heartbeat)
                       ? wait_report : wait_heartbeat;
        }
        uint32_t requested_ms = 0U;

        if (xTaskNotifyWait(0U, UINT32_MAX,
                            &requested_ms, wait_ticks) == pdTRUE) {
            report_period = pdMS_TO_TICKS(requested_ms);
            last_report = xTaskGetTickCount();
            xTaskNotify(rx_task_handle, requested_ms, eSetValueWithOverwrite);
        }
    }

}

static void handle_config_request(const CanConfigRequest_t *request)
{
    CanConfigResponse_t response = {
        .request_sequence = request->request_sequence,
        .parameter_id = request->parameter_id,
        .result_code = CAN_CONFIG_RESULT_UNKNOWN_PARAM,
        .effective_period_ms = 0U
    };

    TaskHandle_t owner = NULL;
    uint16_t *effective_ms = NULL;
    uint16_t max_ms = 0U;

    switch (request->parameter_id) {
    case CAN_CONFIG_PARAM_SAMPLE_PERIOD:
        owner = sample_task_handle;
        effective_ms = &effective_sample_ms;
        max_ms = 1000U;
        break;

    case CAN_CONFIG_PARAM_REPORT_PERIOD:
        owner = tx_task_handle;
        effective_ms = &effective_report_ms;
        max_ms = 10000U;
        break;

    default:
        /* 未知参数按协议回送 UNKNOWN_PARAM，生效周期为 0。 */
        break;
    }

    if (owner != NULL)
    {
         if (request->period_ms == 0U || request->period_ms > max_ms)
        {
            response.result_code = CAN_CONFIG_RESULT_PERIOD_RANGE;
            response.effective_period_ms = *effective_ms;
        }
        else
        {
            uint32_t applied_ms = 0U;

            /* 一次处理一个请求，等待对应任务确认已经采用新周期。 */
            xTaskNotify(owner, request->period_ms, eSetValueWithOverwrite);

            if (xTaskNotifyWait(0U, UINT32_MAX,
                                &applied_ms, portMAX_DELAY) != pdTRUE) {
                return;
            }

            *effective_ms = (uint16_t)applied_ms;
            response.result_code = CAN_CONFIG_RESULT_OK;
            response.effective_period_ms = *effective_ms;
        }
    }

    CanFrame_t response_frame;
    if (can_protocol_encode_config_response(&response, &response_frame)
            != PROJECT_OK) {
        ++response_send_errors;
        return;
    }

    if (BSP_CAN_Send(&response_frame, CAN_MAILBOX_TIMEOUT_MS) != PROJECT_OK) {
        ++response_send_errors;
    }
}

static void CanRxTask(void *argument)
{
    (void)argument;

    if (BSP_CAN_Start() != PROJECT_OK) {
        Platform_LogInfo("CanRx", "CAN start failed");
        Error_Handler();
    }

    for(;;)
    {
        CanFrame_t frame;

        if (xQueueReceive(rx_queue, &frame, portMAX_DELAY) != pdPASS) {
            continue;
        }

        /* 回环还会收到本机采样、心跳和应答。只处理配置请求。 */
        if (frame.id != CAN_ID_CONFIG_REQUEST) {
            continue;
        }

        CanConfigRequest_t request;

        if (can_protocol_decode_config_request(&frame, &request) == PROJECT_OK) {
            handle_config_request(&request);
        }
    }
}



bool sample_pipeline_start(void)
{
    sample_init(SAMPLE_SOURCE_CONSTANT);
    ring_buffer_init(&sample_buffer, sample_storage,
                     sizeof(sample_storage[0]), SAMPLE_BUFFER_CAPACITY);

    rx_queue = xQueueCreateStatic(CAN_RX_QUEUE_LENGTH,
                                  sizeof(CanFrame_t),
                                  rx_queue_storage,
                                  &rx_queue_control);
    if (rx_queue == NULL) {
        return false;
    }

    if (rx_queue == NULL) {
        return false;
    }

    if (xTaskCreate(CanTxTask, "CanTxTask",
                    CAN_TX_STACK_WORDS, NULL,
                    tskIDLE_PRIORITY + 1U, &tx_task_handle) != pdPASS) {
        return false;
    }

    if (xTaskCreate(SampleTask, "SampleTask",
                    SAMPLE_STACK_WORDS, NULL,
                    tskIDLE_PRIORITY + 2U, &sample_task_handle) != pdPASS) {
        vTaskDelete(tx_task_handle);
        tx_task_handle = NULL;
        return false;
    }

    if (xTaskCreate(CanRxTask, "CanRxTask",
                    CAN_RX_STACK_WORDS, NULL,
                    tskIDLE_PRIORITY + 3U, &rx_task_handle) != pdPASS) {
        vTaskDelete(sample_task_handle);
        vTaskDelete(tx_task_handle);
        sample_task_handle = NULL;
        tx_task_handle = NULL;
        return false;
    }

    return true;
}
