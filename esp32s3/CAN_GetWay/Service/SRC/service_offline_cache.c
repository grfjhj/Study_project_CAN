#include "service_offline_cache.h"

#include "platform_log.h"
#include "ring_buffer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"

#include <inttypes.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdbool.h>

/* ==================== 日志参数 ==================== */
#define OFFLINE_CACHE_LOG_SIZE       192U
/* ==================== 缓存互斥参数 ==================== */
#define OFFLINE_CACHE_LOCK_TIMEOUT_MS    10U
/* ==================== 离线缓存管理结构 ==================== */

typedef struct
{
    // 公共环形缓冲区
    RingBuffer buffer;

    // PSRAM 存储区
    OfflineRecord_t *storage;

    // 缓存互斥锁
    SemaphoreHandle_t mutex;

    // 下一条记录编号
    uint64_t next_record_id;

    // 累计写入数量
    uint64_t write_count;

    // 累计 ACK 确认移除数量
    uint64_t ack_count;

    // 缓存历史峰值
    size_t peak_count;

    // 当前在途批次的第一条记录编号
    uint64_t pending_first_id;

    // 当前在途批次的最后一条记录编号
    uint64_t pending_last_id;

    // 是否存在等待 ACK 的批次
    bool batch_pending;

} OfflineCache_t;

/* ==================== 模块私有变量 ==================== */
// 离线缓存管理实例
static OfflineCache_t offline_cache = {0};

static ProjectError_t OfflineCache_Lock(
    TickType_t timeout_ticks)
{
    // 检查缓存是否完成初始化
    if (offline_cache.storage == NULL ||
        offline_cache.mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 获取缓存互斥锁
    if (xSemaphoreTake(
            offline_cache.mutex,
            timeout_ticks) != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    return PROJECT_OK;
}

static void OfflineCache_Unlock(void)
{
    xSemaphoreGive(offline_cache.mutex);
}

static TickType_t OfflineCache_GetTimeoutTicks(void)
{
    TickType_t ticks =
        pdMS_TO_TICKS(OFFLINE_CACHE_LOCK_TIMEOUT_MS);

    if (ticks == 0U)
    {
        ticks = 1U;
    }

    return ticks;
}



void Service_OfflineCache_LogMemoryInfo(void)
{
    char log_buffer[OFFLINE_CACHE_LOG_SIZE];

    int written;

     // 单条离线缓存记录大小
    const size_t record_size =
        sizeof(OfflineRecord_t);

    // 公共环形缓冲区管理结构大小
    const size_t ring_size =
        sizeof(RingBuffer);

    // 离线缓存管理结构大小
    const size_t manager_size =
        sizeof(OfflineCache_t);

    // 4096 条完整记录所需的存储空间
    const size_t storage_size =
        record_size * OFFLINE_CACHE_CAPACITY;

    // 记录数组及管理结构的合计大小
    const size_t total_size =
        storage_size + manager_size;

    /* ---------- 1. 输出结构体大小 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "OfflineRecord=%zu B "
        "RingBuffer=%zu B "
        "OfflineCache=%zu B",
        record_size,
        ring_size,
        manager_size
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("OFFLINE_MEM", log_buffer);
    }

    /* ---------- 2. 输出记录数组空间需求 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Capacity=%u "
        "Storage=%zu B (%zu KiB)",
        (unsigned int)OFFLINE_CACHE_CAPACITY,
        storage_size,
        storage_size / 1024U
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("OFFLINE_MEM", log_buffer);
    }

    /* ---------- 3. 输出合计空间需求 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Manager=%zu B "
        "Storage=%zu B "
        "Total=%zu B",
        manager_size,
        storage_size,
        total_size
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("OFFLINE_MEM", log_buffer);
    }
}

ProjectError_t Service_OfflineCache_Init(void)
{
    char log_buffer[OFFLINE_CACHE_LOG_SIZE];

    // 1. 防止重复初始化
    if (offline_cache.storage != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    // 2. 计算实际需要申请的内存大小
    const size_t storage_size =
        sizeof(OfflineRecord_t) * OFFLINE_CACHE_CAPACITY;

    // 3. 从 PSRAM 中申请记录存储区
    OfflineRecord_t *storage = heap_caps_malloc(
        storage_size,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );

    if (storage == NULL)
    {
        Platform_LogInfo(
            "OFFLINE",
            "PSRAM allocation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    // 4. 创建离线缓存互斥锁
    SemaphoreHandle_t mutex = xSemaphoreCreateMutex();

    if (mutex == NULL)
    {
        // 互斥锁创建失败，释放已申请的 PSRAM
        heap_caps_free(storage);

        Platform_LogInfo(
            "OFFLINE",
            "Cache mutex creation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }
    // 5. 保存资源
    offline_cache.storage = storage;
    offline_cache.mutex = mutex;

    // 6. 初始化公共环形缓冲区
    ring_buffer_init(
        &offline_cache.buffer,
        offline_cache.storage,
        sizeof(OfflineRecord_t),
        OFFLINE_CACHE_CAPACITY
    );

    // 7. 初始化业务统计
    offline_cache.next_record_id = 1U;
    offline_cache.write_count = 0U;
    offline_cache.ack_count = 0U;
    offline_cache.peak_count = 0U;

    // 初始化在途批次状态
    offline_cache.pending_first_id = 0U;
    offline_cache.pending_last_id = 0U;
    offline_cache.batch_pending = false;

    // 8. 输出互斥锁创建信息
    Platform_LogInfo(
        "OFFLINE",
        "Cache mutex created"
    );

    // 9. 输出缓存初始化信息
    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Init OK Capacity=%zu "
        "Element=%zu B "
        "Storage=%zu B "
        "Count=%zu "
        "Dropped=%zu",
        offline_cache.buffer.capacity,
        offline_cache.buffer.element_size,
        storage_size,
        offline_cache.buffer.count,
        offline_cache.buffer.dropped
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("OFFLINE", log_buffer);
    }

    return PROJECT_OK;

}

//离线缓存写入
ProjectError_t Service_OfflineCache_Append(
    const DataSampleRecord_t *record)
{
    // 1. 检查输入参数
    if (record == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 2. 提前复制业务数据
    OfflineRecord_t offline_record = {0};

    offline_record.record = *record;

    // 3. 获取缓存互斥锁
    ProjectError_t ret =
        OfflineCache_Lock(portMAX_DELAY);

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 持锁区域开始 ---------- */

    // 4. 分配记录编号
    offline_record.record_id =
        offline_cache.next_record_id;

    // 5. 写入环形缓存
    ring_buffer_push(
        &offline_cache.buffer,
        &offline_record
    );

    // 6. 更新记录编号及累计写入数量
    offline_cache.next_record_id++;
    offline_cache.write_count++;

    // 7. 更新缓存峰值
    if (offline_cache.buffer.count >
        offline_cache.peak_count)
    {
        offline_cache.peak_count =
            offline_cache.buffer.count;
    }

    /* ---------- 持锁区域结束 ---------- */

    // 8. 释放缓存互斥锁
    OfflineCache_Unlock();

    return PROJECT_OK;
}



//离线缓存统计日志
void Service_OfflineCache_LogStats(void)
{
    OfflineCacheStats_t stats = {0};

    char log_buffer[OFFLINE_CACHE_LOG_SIZE];

    // 获取缓存统计副本
    ProjectError_t ret =
        Service_OfflineCache_GetStats(&stats);

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "OFFLINE",
            "Get cache stats failed"
        );

        return;
    }

    // 核对累计写入数量
    uint64_t accounted =
        stats.ack_count +
        (uint64_t)stats.dropped +
        (uint64_t)stats.count;

    const char *check =
        (stats.write_count == accounted)
        ? "OK"
        : "ERROR";

    // 在锁外进行日志格式化
    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Write=%" PRIu64
        " ACK=%" PRIu64
        " Count=%zu"
        " Peak=%zu"
        " Dropped=%zu"
        " NextID=%" PRIu64
        " R=%zu"
        " W=%zu"
        " Check=%s",
        stats.write_count,
        stats.ack_count,
        stats.count,
        stats.peak_count,
        stats.dropped,
        stats.next_record_id,
        stats.read_pos,
        stats.write_pos,
        check
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("OFFLINE", log_buffer);
    }
}

ProjectError_t Service_OfflineCache_PeekBatch(
    OfflineRecord_t *out_records,
    size_t max_count,
    size_t *out_count)
{
    // 1. 检查实际数量输出指针
    if (out_count == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 2. 默认实际读取数量为 0
    *out_count = 0U;

    // 3. 检查输出数组及容量
    if (out_records == NULL ||
        max_count == 0U ||
        max_count > OFFLINE_CACHE_CAPACITY)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 4. 获取缓存互斥锁
    ProjectError_t ret = OfflineCache_Lock(
        OfflineCache_GetTimeoutTicks()
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 持锁区域开始 ---------- */

    // 5. 批量复制最旧的一批记录
    size_t copied = ring_buffer_peek_batch(
        &offline_cache.buffer,
        out_records,
        max_count
    );

    /* ---------- 持锁区域结束 ---------- */

    // 6. 立即释放缓存互斥锁
    OfflineCache_Unlock();

    // 7. 判断是否存在有效缓存数据
    if (copied == 0U)
    {
        return PROJECT_ERR_NO_DATA;
    }

    // 8. 返回实际复制数量
    *out_count = copied;

    return PROJECT_OK;
}


ProjectError_t Service_OfflineCache_BeginBatch(
    OfflineRecord_t *out_records,
    size_t max_count,
    size_t *out_count)
{
    // 1. 检查数量输出指针
    if (out_count == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_count = 0U;

    // 2. 检查输入参数
    if (out_records == NULL ||
        max_count == 0U ||
        max_count > OFFLINE_CACHE_CAPACITY)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 3. 获取缓存互斥锁
    ProjectError_t ret = OfflineCache_Lock(
        OfflineCache_GetTimeoutTicks()
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

     /* ---------- 持锁区域开始 ---------- */

    // 4. 检查是否存在尚未确认的批次
    if (offline_cache.batch_pending)
    {
        OfflineCache_Unlock();

        return PROJECT_ERR_BUSY;
    }

    // 5. 复制待上传记录
    size_t copied = ring_buffer_peek_batch(
        &offline_cache.buffer,
        out_records,
        max_count
    );

    // 6. 当前缓存为空
    if (copied == 0U)
    {
        OfflineCache_Unlock();

        return PROJECT_ERR_NO_DATA;
    }

    // 7. 登记当前在途批次范围
    offline_cache.pending_first_id =
        out_records[0].record_id;

    offline_cache.pending_last_id =
        out_records[copied - 1U].record_id;

    offline_cache.batch_pending = true;

    /* ---------- 持锁区域结束 ---------- */

    OfflineCache_Unlock();

    // 8. 返回实际复制数量
    *out_count = copied;

    return PROJECT_OK;
}

ProjectError_t Service_OfflineCache_Ack(
    uint64_t ack_id,
    size_t *out_removed)
{
     // 1. 检查输出参数
    if (out_removed == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_removed = 0U;

    if (ack_id == 0U)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 2. 获取缓存互斥锁
    ProjectError_t ret = OfflineCache_Lock(
        OfflineCache_GetTimeoutTicks()
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

     /* ---------- 持锁区域开始 ---------- */

    // 3. 当前没有等待确认的批次
    if (!offline_cache.batch_pending)
    {
        OfflineCache_Unlock();

        return PROJECT_ERR_NO_DATA;
    }

    // 4. 检查 ACK 是否属于当前在途批次
    if (ack_id < offline_cache.pending_first_id ||
        ack_id > offline_cache.pending_last_id)
    {
        OfflineCache_Unlock();

        return PROJECT_ERR_INVALID_ARG;
    }

    size_t removed = 0U;

    OfflineRecord_t oldest_record;

    // 5. 移除当前缓存中仍然存在的已确认前缀
    while (!ring_buffer_is_empty(
               &offline_cache.buffer))
    {
        // 查看当前最旧记录，不移除
        size_t copied = ring_buffer_peek_batch(
            &offline_cache.buffer,
            &oldest_record,
            1U
        );

        if (copied == 0U)
        {
            break;
        }

        // 已经到达未确认记录
        if (oldest_record.record_id > ack_id)
        {
            break;
        }

        // 移除已确认记录
        if (!ring_buffer_pop(
                &offline_cache.buffer,
                &oldest_record))
        {
            break;
        }

        removed++;
    }

    // 6. 累计实际确认移除的记录数量
    offline_cache.ack_count += removed;

    // 7. 更新在途批次状态
    if (ack_id == offline_cache.pending_last_id)
    {
        // 整个批次确认完成
        offline_cache.batch_pending = false;

        offline_cache.pending_first_id = 0U;
        offline_cache.pending_last_id = 0U;
    }
    else
    {
        // 部分确认，保留未确认的批次范围
        offline_cache.pending_first_id =
            ack_id + 1U;
    }

    /* ---------- 持锁区域结束 ---------- */

    OfflineCache_Unlock();

    // 8. 返回本次实际移除数量
    *out_removed = removed;

    return PROJECT_OK;
}

//获取缓存统计副本
ProjectError_t Service_OfflineCache_GetStats(
    OfflineCacheStats_t *out_stats)
{
    if (out_stats == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    ProjectError_t ret = OfflineCache_Lock(
        OfflineCache_GetTimeoutTicks()
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 持锁区域开始 ---------- */

    out_stats->write_count =
        offline_cache.write_count;

    out_stats->ack_count =
        offline_cache.ack_count;

    out_stats->next_record_id =
        offline_cache.next_record_id;

    out_stats->count =
        offline_cache.buffer.count;

    out_stats->peak_count =
        offline_cache.peak_count;

    out_stats->dropped =
        offline_cache.buffer.dropped;

    out_stats->read_pos =
        offline_cache.buffer.read_pos;

    out_stats->write_pos =
        offline_cache.buffer.write_pos;

    /* ---------- 持锁区域结束 ---------- */

    OfflineCache_Unlock();

    return PROJECT_OK;
}