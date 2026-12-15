#ifndef SERVICE_CAN_BUFFER_H
#define SERVICE_CAN_BUFFER_H

#include <stdint.h>

#include "can_frame.h"
#include "error_code.h"

/* ==================== CAN 接收记录 ==================== */

typedef struct
{
    CanFrame_t frame;       // 完整 CAN 帧副本
    uint64_t rx_time_ms;    // CAN 帧接收时间戳，单位 ms
} CanRxRecord_t;

/* ==================== CAN 缓冲区统计 ==================== */

typedef struct
{
    uint32_t rx_reject_count;    // RX 缓冲区满时拒绝写入次数

    uint32_t tx_reject_count;    // TX 缓冲区满时拒绝写入次数

} CanBufferStats_t;

/* ==================== 缓冲区初始化接口 ==================== */

// 在启动 CAN 收发任务前调用，初始化两个方向的缓冲区
void Service_CAN_BufferInit(void);

/* ==================== 消费者注册接口 ==================== */

void Service_CAN_RegisterRxConsumer(void);

void Service_CAN_RegisterTxConsumer(void);

/* ==================== RX 缓冲区接口 ==================== */

// 向 RX 缓冲区写入一条接收记录
ProjectError_t Service_CAN_PushRx(const CanRxRecord_t *record);

// 从 RX 缓冲区读取一条接收记录
ProjectError_t Service_CAN_PopRx(CanRxRecord_t *record);

/* ==================== TX 缓冲区接口 ==================== */

// 向 TX 缓冲区写入一帧待发送数据
ProjectError_t Service_CAN_PushTx(const CanFrame_t *frame);

// 从 TX 缓冲区读取一帧待发送数据
ProjectError_t Service_CAN_PopTx(CanFrame_t *frame);

// 获取 RX、TX 缓冲区累计拒绝计数
ProjectError_t Service_CAN_GetBufferStats(CanBufferStats_t *out_stats);

#endif /* SERVICE_CAN_BUFFER_H */

