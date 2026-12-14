#include "service_snapshot.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define DATA_SNAPSHOT_TIMEOUT_MS   10U

static SemaphoreHandle_t snapshot_mutex = NULL;
static DataSnapshot_t latest_snapshot = {0};

ProjectError_t Service_Snapshot_Init(void)
{
    if (snapshot_mutex != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    snapshot_mutex = xSemaphoreCreateMutex();
    if (snapshot_mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    latest_snapshot = (DataSnapshot_t){0};
    return PROJECT_OK;
}

void Service_Snapshot_Deinit(void)
{
    if (snapshot_mutex != NULL)
    {
        vSemaphoreDelete(snapshot_mutex);
        snapshot_mutex = NULL;
    }
}

ProjectError_t Service_Snapshot_Update(const DataSampleRecord_t *record)
{
    // 检查输入参数
    if (record == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 检查互斥锁是否初始化
    if (snapshot_mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 获取互斥锁
    if (xSemaphoreTake(snapshot_mutex, portMAX_DELAY)
        != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    /* ---------- 临界区域开始 ---------- */

    latest_snapshot.record = *record;
    latest_snapshot.valid = true;

    /* ---------- 临界区域结束 ---------- */

    // 释放互斥锁
    xSemaphoreGive(snapshot_mutex);

    return PROJECT_OK;
}

ProjectError_t Service_Data_GetSnapshot(DataSnapshot_t *out_snapshot)
{
    // 检查输出参数
    if (out_snapshot == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 检查互斥锁是否初始化
    if (snapshot_mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 将超时时间转换为系统节拍
    TickType_t timeout_ticks =
        pdMS_TO_TICKS(DATA_SNAPSHOT_TIMEOUT_MS);

    // 避免转换后为 0 个 Tick
    if (timeout_ticks == 0U)
    {
        timeout_ticks = 1U;
    }

    // 获取互斥锁
    if (xSemaphoreTake(snapshot_mutex, timeout_ticks)
        != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    /* ---------- 临界区域开始 ---------- */

    // 复制完整快照
    *out_snapshot = latest_snapshot;

    /* ---------- 临界区域结束 ---------- */

    // 释放互斥锁
    xSemaphoreGive(snapshot_mutex);

    // 判断快照是否有效
    if (!out_snapshot->valid)
    {
        return PROJECT_ERR_NO_DATA;
    }

    return PROJECT_OK;
}
