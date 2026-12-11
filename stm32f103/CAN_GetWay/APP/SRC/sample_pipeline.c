#include "sample_pipeline.h"

#include <stdint.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "can_protocol.h"
#include "platform_log.h"
#include "ring_buffer.h"
#include "sample.h"

enum {
    SAMPLE_PERIOD_MS = 10,
    SAMPLE_BUFFER_CAPACITY = 32,
    SAMPLE_LOG_LIMIT = 10,
    SAMPLE_STACK_WORDS = 128,
    CAN_TX_STACK_WORDS = 384,
    CAN_TX_EVENT_SAMPLE_READY = 1U << 0,
    CAN_TX_EVENT_MAILBOX_COMPLETE = 1U << 1
};

static CanSample_t sample_storage[SAMPLE_BUFFER_CAPACITY];  //存放样本的数组
static RingBuffer sample_buffer;                            //管理这个数组的结构体


static void SampleTask(void *argument)
{
    TaskHandle_t can_tx_task = (TaskHandle_t)argument;

    const TickType_t period = pdMS_TO_TICKS(SAMPLE_PERIOD_MS);
    TickType_t last_wake = xTaskGetTickCount();
    uint16_t sequence = 0;

    for (;;)
    {
        TickType_t now = xTaskGetTickCount();

        if ((TickType_t)(now - last_wake) >= period) {
            /* 落后一整周期时，从当前时刻重新起算，避免连续补采。 */
            last_wake = now;
        }
        vTaskDelayUntil(&last_wake, period);

        CanSample_t sample;
        if (!sample_read(&sample.value)) {
            continue;
        }

        sample.uptime_ms = (uint32_t)Platform_GetUptimeMs();
        sample.sequence = sequence++;

        taskENTER_CRITICAL();
        ring_buffer_push(&sample_buffer, &sample);
        taskEXIT_CRITICAL();

        xTaskNotify(can_tx_task, CAN_TX_EVENT_SAMPLE_READY, eSetBits);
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

    unsigned logged = 0;

    for (;;) 
    {
        uint32_t events = 0;

        if (xTaskNotifyWait(0U, CAN_TX_EVENT_SAMPLE_READY,
                            &events, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if ((events & CAN_TX_EVENT_SAMPLE_READY) == 0U) {
            continue;
        }

        for(;;){
            CanSample_t sample;

            taskENTER_CRITICAL();
            bool has_sample = ring_buffer_pop(&sample_buffer, &sample);
            size_t dropped = sample_buffer.dropped;
            taskEXIT_CRITICAL();
        
            if (!has_sample) {
                vTaskDelay(1);
                continue;
            }

            CanFrame_t frame;
            if (can_protocol_encode_sample(&sample, &frame) != PROJECT_OK) {
                Platform_LogInfo("CanTx", "Sample encode failed");
                continue;
            }

            if (logged < SAMPLE_LOG_LIMIT) {
                log_sample_frame(&sample, &frame, dropped);
                ++logged;
            }
        }
    }
}

bool sample_pipeline_start(void)
{
    sample_init(SAMPLE_SOURCE_CONSTANT);
    ring_buffer_init(&sample_buffer, sample_storage,
                     sizeof(sample_storage[0]), SAMPLE_BUFFER_CAPACITY);

    TaskHandle_t can_tx_task = NULL;
    if (xTaskCreate(CanTxTask, "CanTxTask",
                    CAN_TX_STACK_WORDS, NULL,
                    tskIDLE_PRIORITY + 1U, &can_tx_task) != pdPASS) {
        return false;
    }

    if (xTaskCreate(SampleTask, "SampleTask",
                    SAMPLE_STACK_WORDS, can_tx_task,
                    tskIDLE_PRIORITY + 2U, NULL) != pdPASS) {
        vTaskDelete(can_tx_task);
        return false;
    }

    return true;
    
}
