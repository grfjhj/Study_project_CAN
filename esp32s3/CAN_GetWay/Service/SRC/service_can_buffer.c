#include "service_can_buffer.h"
#include "ring_buffer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ==================== 跨核缓冲区配置 ==================== */

#define CAN_RX_BUFFER_CAPACITY    32U
#define CAN_TX_BUFFER_CAPACITY    16U

/* ==================== RX 跨核接收缓冲区 ==================== */

// RX 缓冲区实际存储空间
static CanRxRecord_t can_rx_storage[CAN_RX_BUFFER_CAPACITY];

// RX 环形缓冲区管理对象
static RingBuffer can_rx_buffer;

// RX 缓冲区满时拒绝写入次数
static uint32_t can_rx_reject_count = 0U;

// RX 缓冲区自旋锁
static portMUX_TYPE can_rx_lock = portMUX_INITIALIZER_UNLOCKED;

// RX 缓冲区消费者任务句柄
static TaskHandle_t can_rx_consumer_handle = NULL;


/* ==================== TX 跨核发送缓冲区 ==================== */

// TX 缓冲区实际存储空间
static CanFrame_t can_tx_storage[CAN_TX_BUFFER_CAPACITY];

// TX 环形缓冲区管理对象
static RingBuffer can_tx_buffer;

// TX 缓冲区满时拒绝写入次数
static uint32_t can_tx_reject_count = 0U;

// TX 缓冲区自旋锁
static portMUX_TYPE can_tx_lock = portMUX_INITIALIZER_UNLOCKED;

// TX 缓冲区消费者任务句柄
static TaskHandle_t can_tx_consumer_handle = NULL;

void Service_CAN_BufferInit(void)
{
    // 初始化 RX 环形缓冲区
    ring_buffer_init(&can_rx_buffer,
                     can_rx_storage,
                     sizeof(CanRxRecord_t),
                     CAN_RX_BUFFER_CAPACITY);

    // 初始化 TX 环形缓冲区
    ring_buffer_init(&can_tx_buffer,
                     can_tx_storage,
                     sizeof(CanFrame_t),
                     CAN_TX_BUFFER_CAPACITY);

    // 清零拒绝写入计数器
    can_rx_reject_count = 0U;
    can_tx_reject_count = 0U;
}

void Service_CAN_RegisterRxConsumer(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    // 进入 RX 临界区
    portENTER_CRITICAL(&can_rx_lock);

    // 保存 RX 消费者任务句柄
    can_rx_consumer_handle = current_task;

    // 退出 RX 临界区
    portEXIT_CRITICAL(&can_rx_lock);
}

void Service_CAN_RegisterTxConsumer(void)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();

    // 进入 TX 临界区
    portENTER_CRITICAL(&can_tx_lock);

    // 保存 TX 消费者任务句柄
    can_tx_consumer_handle = current_task;

    // 退出 TX 临界区
    portEXIT_CRITICAL(&can_tx_lock);
}



ProjectError_t Service_CAN_PushRx(const CanRxRecord_t *record)
{
    bool success;
    TaskHandle_t consumer_handle = NULL;

    if (record == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 进入 RX 临界区
    portENTER_CRITICAL(&can_rx_lock);

    // 尝试写入 RX 环形缓冲区
    success = ring_buffer_try_push(&can_rx_buffer, record);

    if (success)
    {
        // 保存 RX 消费者任务句柄
        consumer_handle = can_rx_consumer_handle;
    }
    else
    {
        // 缓冲区已满，记录拒绝写入次数
        can_rx_reject_count++;
    }

    // 退出 RX 临界区
    portEXIT_CRITICAL(&can_rx_lock);

    if (!success)
    {
        return PROJECT_ERR_BUSY;
    }

    if (consumer_handle != NULL)
    {
        xTaskNotifyGive(consumer_handle);
    }

    return PROJECT_OK;
}

ProjectError_t Service_CAN_PopRx(CanRxRecord_t *record)
{
    bool success;
    if (record == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

     portENTER_CRITICAL(&can_rx_lock);

    // 尝试读取 RX 环形缓冲区
    success = ring_buffer_pop(&can_rx_buffer, record);

    // 退出 RX 临界区
    portEXIT_CRITICAL(&can_rx_lock);

    if (!success)
    {
        return PROJECT_ERR_NO_DATA;
    }
    return PROJECT_OK;
}

ProjectError_t Service_CAN_PushTx(const CanFrame_t *frame)
{
    bool success;
    TaskHandle_t consumer_handle = NULL;

    if (frame == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&can_tx_lock);

    // 尝试写入 TX 环形缓冲区
    success = ring_buffer_try_push(&can_tx_buffer, frame);

    if (success)
    {
        // 保存 TX 消费者任务句柄
        consumer_handle = can_tx_consumer_handle;
    }
    else
    {
        // 缓冲区已满，记录拒绝写入次数
        can_tx_reject_count++;
    }

    // 退出 TX 临界区
    portEXIT_CRITICAL(&can_tx_lock);

    if (!success)
    {
        return PROJECT_ERR_BUSY;
    }

    // 通知 CanTxTask 发送数据
    if (consumer_handle != NULL)
    {
        xTaskNotifyGive(consumer_handle);
    }
    
    return PROJECT_OK;
}
 
ProjectError_t Service_CAN_PopTx(CanFrame_t *frame)
{
    bool success;
    if (frame == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&can_tx_lock);

    // 尝试读取 TX 环形缓冲区
    success = ring_buffer_pop(&can_tx_buffer, frame);

    // 退出 TX 临界区
    portEXIT_CRITICAL(&can_tx_lock);

    if (!success)
    {
        return PROJECT_ERR_NO_DATA;
    }

    return PROJECT_OK;
}


//CAN 缓冲区统计查询
ProjectError_t Service_CAN_GetBufferStats(CanBufferStats_t *out_stats)
{
    // 1. 检查输出参数
    if (out_stats == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    // 2. 获取 RX 缓冲区拒绝计数
    portENTER_CRITICAL(&can_rx_lock);

    out_stats->rx_reject_count =
        can_rx_reject_count;

    portEXIT_CRITICAL(&can_rx_lock);

    // 3. 获取 TX 缓冲区拒绝计数
    portENTER_CRITICAL(&can_tx_lock);

    out_stats->tx_reject_count =
        can_tx_reject_count;

    portEXIT_CRITICAL(&can_tx_lock);

    return PROJECT_OK;
}