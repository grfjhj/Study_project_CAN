#include "service_mock_upload.h"

#include "service_offline_cache.h"
#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdint.h>
#include <stdbool.h>
#include <inttypes.h>
#include <stdio.h>


/* ==================== 任务参数 ==================== */

#define MOCK_UPLOAD_TASK_STACK_SIZE      4096U
#define MOCK_UPLOAD_TASK_PRIORITY        5U
#define MOCK_UPLOAD_TASK_CORE            0

/* ==================== 模拟上传参数 ==================== */

// 每次最大上传记录数量
#define MOCK_UPLOAD_BATCH_SIZE           16U

// 上传任务执行周期
#define MOCK_UPLOAD_PERIOD_MS            100U

// 模拟 ACK 等待时间
#define MOCK_UPLOAD_ACK_DELAY_MS         20U

// 周期统计日志
#define MOCK_UPLOAD_LOG_PERIOD_MS        1000U

#define MOCK_UPLOAD_LOG_SIZE             192U

// 单批次详细日志，基础验收时开启
#define MOCK_UPLOAD_DETAIL_DEBUG         0U

/* ==================== 模块私有变量 ==================== */

static TaskHandle_t mock_upload_task_handle = NULL;

typedef struct
{
    uint64_t batch_count;        // 成功确认的批次数
    uint64_t record_count;       // 模拟发送的记录数
    uint64_t removed_count;      // 实际确认移除的记录数

    uint32_t timeout_count;      // 获取缓存锁超时次数
    uint32_t error_count;        // 其他异常次数

} MockUploadStats_t;

static void MockUpload_LogStats(
    const MockUploadStats_t *stats)
{
    char log_buffer[MOCK_UPLOAD_LOG_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Batch=%" PRIu64
        " Sent=%" PRIu64
        " Removed=%" PRIu64
        " Timeout=%" PRIu32
        " Error=%" PRIu32,
        stats->batch_count,
        stats->record_count,
        stats->removed_count,
        stats->timeout_count,
        stats->error_count
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("UPLOAD", log_buffer);
    }
}

/* ==================== 上传批次调试日志 ==================== */

#if MOCK_UPLOAD_DETAIL_DEBUG

static void MockUpload_LogBatch(
    uint64_t first_id,
    uint64_t last_id,
    size_t sent,
    size_t removed)
{
    char log_buffer[MOCK_UPLOAD_LOG_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "FirstID=%" PRIu64
        " LastID=%" PRIu64
        " Sent=%zu"
        " ACK_ID=%" PRIu64
        " Removed=%zu",
        first_id,
        last_id,
        sent,
        last_id,
        removed
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("UPLOAD_ACK", log_buffer);
    }
}

#endif

static void MockUploadTask(void *arg)
{
    (void)arg;

    // 上传任务独立批次副本
    OfflineRecord_t batch[MOCK_UPLOAD_BATCH_SIZE];

    // 上传任务独立统计
    MockUploadStats_t stats = {0};

    size_t batch_count = 0U;

    // 是否存在已经发送、等待本地确认处理的批次
    bool ack_pending = false;

    uint64_t pending_ack_id = 0U;

    uint64_t last_log_time_ms =
        Platform_GetUptimeMs();

    TickType_t last_wake_time =
        xTaskGetTickCount();

    const TickType_t upload_period =
        pdMS_TO_TICKS(MOCK_UPLOAD_PERIOD_MS);

    const TickType_t ack_delay =
        pdMS_TO_TICKS(MOCK_UPLOAD_ACK_DELAY_MS);

    Platform_LogCurrentTaskInfo();
    for(;;)
    {
        ProjectError_t ret;
        /* ---------- 1. 获取待上传批次 ---------- */

        if (!ack_pending)
        {
            ret = Service_OfflineCache_BeginBatch(
                batch,
                MOCK_UPLOAD_BATCH_SIZE,
                &batch_count
            );

            if (ret == PROJECT_OK)
            {
                // 保存本批次最后一条记录编号
                pending_ack_id =
                    batch[batch_count - 1U].record_id;

                stats.record_count += batch_count;

                /* ---------- 2. 模拟上传等待 ---------- */

                // 此处已经释放缓存互斥锁
                vTaskDelay(ack_delay);

                // 模拟收到上传成功 ACK
                ack_pending = true;
            }
            else if (ret == PROJECT_ERR_TIMEOUT)
            {
                stats.timeout_count++;
            }
            else if (ret != PROJECT_ERR_NO_DATA)
            {
                stats.error_count++;
            }
        }
         /* ---------- 3. 处理模拟 ACK ---------- */

        if (ack_pending)
        {
            size_t removed = 0U;

            ret = Service_OfflineCache_Ack(
                pending_ack_id,
                &removed
            );

            if (ret == PROJECT_OK)
            {
                stats.batch_count++;

                stats.removed_count += removed;

#if MOCK_UPLOAD_DETAIL_DEBUG

                MockUpload_LogBatch(
                    batch[0].record_id,
                    pending_ack_id,
                    batch_count,
                    removed
                );

#endif

                // 本批次完成
                ack_pending = false;

                pending_ack_id = 0U;
                batch_count = 0U;
            }
            else if (ret == PROJECT_ERR_TIMEOUT)
            {
                // 保留原批次，下一个周期继续确认
                stats.timeout_count++;
            }
            else
            {
                // 非预期错误，保留批次供排障
                stats.error_count++;

                Platform_LogInfo(
                    "UPLOAD",
                    "ACK processing failed"
                );
            }
        }
        /* ---------- 4. 周期性输出上传统计 ---------- */

        uint64_t now_ms = Platform_GetUptimeMs();

        if (now_ms - last_log_time_ms >=
            MOCK_UPLOAD_LOG_PERIOD_MS)
        {
            MockUpload_LogStats(&stats);

            last_log_time_ms = now_ms;
        }

        /* ---------- 5. 保持固定上传周期 ---------- */

        vTaskDelayUntil(&last_wake_time,upload_period);
    }
}

//启动模拟上传服务
ProjectError_t Service_MockUpload_Start(void)
{
    // 防止重复创建
    if (mock_upload_task_handle != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    BaseType_t task_ret = xTaskCreatePinnedToCore(
        MockUploadTask,
        "MockUploadTask",
        MOCK_UPLOAD_TASK_STACK_SIZE,
        NULL,
        MOCK_UPLOAD_TASK_PRIORITY,
        &mock_upload_task_handle,
        MOCK_UPLOAD_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        mock_upload_task_handle = NULL;

        Platform_LogInfo(
            "APP",
            "MockUploadTask creation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo(
        "APP",
        "MockUploadTask created"
    );

    return PROJECT_OK;
}
