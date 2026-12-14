#ifndef SERVICE_OFFLINE_CACHE_H
#define SERVICE_OFFLINE_CACHE_H

#include "service_data.h"
#include "error_code.h"

#include <stdint.h>
#include <stddef.h>

/* ==================== 离线缓存参数 ==================== */

#define OFFLINE_CACHE_CAPACITY       4096U

/* ==================== 离线缓存记录 ==================== */

typedef struct
{
    uint64_t record_id;          // 网关独立生成的记录编号

    DataSampleRecord_t record;   // 完整采样业务数据

} OfflineRecord_t;

/* ==================== 离线缓存统计 ==================== */

typedef struct
{
    uint64_t write_count;        // 累计写入数量
    uint64_t ack_count;          // 累计确认移除数量
    uint64_t next_record_id;     // 下一条记录编号

    size_t count;                // 当前缓存数量
    size_t peak_count;           // 历史缓存峰值
    size_t dropped;              // 覆盖数量

    size_t read_pos;             // 当前读取位置
    size_t write_pos;            // 当前写入位置

} OfflineCacheStats_t;

/* ==================== 离线缓存接口 ==================== */

// 输出离线缓存内存需求
void Service_OfflineCache_LogMemoryInfo(void);

// 初始化离线缓存
ProjectError_t Service_OfflineCache_Init(void);

// 追加有效采样记录
ProjectError_t Service_OfflineCache_Append(
    const DataSampleRecord_t *record);

// 非破坏性批量读取
ProjectError_t Service_OfflineCache_PeekBatch(
    OfflineRecord_t *out_records,
    size_t max_count,
    size_t *out_count);

// 创建一个待确认上传批次
ProjectError_t Service_OfflineCache_BeginBatch(
    OfflineRecord_t *out_records,
    size_t max_count,
    size_t *out_count);

// 根据记录编号确认移除
ProjectError_t Service_OfflineCache_Ack(
    uint64_t ack_id,
    size_t *out_removed);

// 获取缓存统计副本
ProjectError_t Service_OfflineCache_GetStats(
    OfflineCacheStats_t *out_stats);

// 输出缓存统计日志
void Service_OfflineCache_LogStats(void);

#endif /* SERVICE_OFFLINE_CACHE_H */