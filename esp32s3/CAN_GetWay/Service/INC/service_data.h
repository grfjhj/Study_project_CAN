#ifndef SERVICE_DATA_H
#define SERVICE_DATA_H

#include "error_code.h"
#include "can_id.h"
#include "can_protocol.h"

#include <stdbool.h>

/* ==================== 采样数据记录 ==================== */

typedef struct
{
    CanSample_t sample;      // 解析后的采样数据
    uint64_t rx_time_ms;     // ESP32-S3 本地接收时间
} DataSampleRecord_t;

/* ==================== 数据分发统计 ==================== */

typedef struct
{
    uint32_t rx_count;                 // RX 取帧总数

    uint32_t sample_valid_count;       // 有效采样帧数
    uint32_t sample_invalid_count;     // 无效采样帧数
    uint32_t sample_duplicate_count;   // 重复采样帧数

    uint32_t heartbeat_count;          // 心跳帧数
    uint32_t config_response_count;    // 配置应答帧数
    uint32_t other_invalid_count;      // 其他已知报文长度错误数
    uint32_t unknown_count;            // 未知报文数

} DataStats_t;

/* ==================== 最新采样快照 ==================== */

typedef struct
{
    DataSampleRecord_t record;     // 最新有效采样记录
    bool valid;                    // 是否已经收到有效样本
} DataSnapshot_t;

ProjectError_t Service_Data_Start(void);

// 获取最新有效采样快照副本
ProjectError_t Service_Data_GetSnapshot(DataSnapshot_t *out_snapshot);

#endif /* SERVICE_DATA_H */
