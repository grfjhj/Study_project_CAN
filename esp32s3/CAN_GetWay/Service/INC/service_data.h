#ifndef SERVICE_DATA_H
#define SERVICE_DATA_H

#include "error_code.h"
#include "can_id.h"
#include "can_protocol.h"

#include <stdint.h>
#include <stdbool.h>


/* ==================== 采样数据记录 ==================== */

typedef struct
{
    CanSample_t sample;

    uint64_t rx_time_ms;

} DataSampleRecord_t;


/* ==================== 数据分发统计 ==================== */

typedef struct
{
    /* ---------- 基础接收统计 ---------- */

    uint32_t rx_count;                     // RX 取帧总数

    uint32_t sample_valid_count;           // 有效新采样数量

    uint32_t sample_invalid_count;         // 非法采样数量

    uint32_t sample_duplicate_count;       // 重复采样数量

    uint32_t heartbeat_count;              // 有效心跳数量

    uint32_t config_response_count;        // 配置应答数量

    uint32_t other_invalid_count;          // 其他非法报文数量

    uint32_t unknown_count;                // 未知报文数量


    /* ---------- 序号连续性统计 ---------- */

    uint32_t sample_gap_event_count;       // 序号缺口事件次数

    uint32_t sample_gap_count;             // 累计序号缺口数量

    uint32_t sample_sequence_wrap_count;   // 采样序号回绕次数


    /* ---------- 运行时间统计 ---------- */

    uint32_t sample_uptime_wrap_count;     // 采样运行时间回绕次数

    uint32_t heartbeat_uptime_wrap_count;  // 心跳运行时间回绕次数


    /* ---------- 节点及降采样统计 ---------- */

    uint32_t downsample_gap_count;         // 降采样条件下的缺口数量

    uint32_t node_restart_count;           // 已确认节点重启次数

    uint32_t baseline_reset_count;         // 连续性基准重建次数


    /* ---------- 配置应答统计 ---------- */

    uint32_t config_response_reject_count; // 配置应答队列拒绝次数

} DataStats_t;


/* ==================== 最新采样快照 ==================== */

typedef struct
{
    DataSampleRecord_t record;

    bool valid;

} DataSnapshot_t;


/* ==================== 数据服务启动 ==================== */

ProjectError_t Service_Data_Start(void);


/* ==================== 采样快照查询 ==================== */

ProjectError_t Service_Data_GetSnapshot(
    DataSnapshot_t *out_snapshot
);


/* ==================== 数据统计查询 ==================== */

ProjectError_t Service_Data_GetStats(
    DataStats_t *out_stats
);


#endif /* SERVICE_DATA_H */