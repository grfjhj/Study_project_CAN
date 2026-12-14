#include "service_data.h"

#include "platform_log.h"
#include "service_can_buffer.h"
#include "service_snapshot.h"
#include "service_offline_cache.h"

#include "can_id.h"
#include "can_protocol.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdbool.h>

#define DATA_SNAPSHOT_DEBUG        0U

#define DATA_TASK_STACK_SIZE       4096U
#define DATA_TASK_PRIORITY         10U
#define DATA_TASK_CORE             0

#define DATA_TASK_ERROR_DELAY_MS   1U
#define DATA_LOG_BUFFER_SIZE       128U
#define DATA_LOG_PERIOD_MS         1000U

/* ==================== 模块私有变量 ==================== */

static TaskHandle_t data_task_handle = NULL;

// 数据分发统计
static DataStats_t data_stats = {0};


static void Data_DistributeSample(const DataSampleRecord_t *record)
{
    // 1. 更新最新数据快照
    ProjectError_t ret = Service_Snapshot_Update(record);

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo("DATA","Snapshot update failed");
    }
     // 2. 写入离线环形缓存
    ret = Service_OfflineCache_Append(record);

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "DATA",
            "Offline cache append failed"
        );
    }

    // 3. 更新独立有效采样统计
    data_stats.sample_valid_count++;
}

static bool Data_IsDuplicateSample(const CanSample_t *sample)
{
    // 仅由 DataTask 访问
    static bool last_sample_valid = false;
    static CanSample_t last_sample = {0};

    // 已经存在上一条有效样本
    if (last_sample_valid)
    {
        if ((sample->sequence == last_sample.sequence) &&
            (sample->uptime_ms == last_sample.uptime_ms))
        {
            return true;
        }
    }

    // 保存新的有效样本作为下一次判断基准
    last_sample = *sample;
    last_sample_valid = true;

    return false;
}

//采样报文处理
static void Data_HandleSample(const CanRxRecord_t *record)
{
    DataSampleRecord_t sample_record = {0};

    // 1. 调用公共协议层解析采样帧
    ProjectError_t ret = can_protocol_decode_sample(
        &record->frame,
        &sample_record.sample
    );

    // 2. 解析失败
    if (ret != PROJECT_OK)
    {
        data_stats.sample_invalid_count++;
        return;
    }

    // 3. 判断是否为重复采样
    if (Data_IsDuplicateSample(&sample_record.sample))
    {
        data_stats.sample_duplicate_count++;
        return;
    }

    // 4. 保存原始接收时间
    sample_record.rx_time_ms = record->rx_time_ms;

    // 5. 分发有效采样数据
    Data_DistributeSample(&sample_record);
}

//心跳报文处理
static void Data_HandleHeartbeat(const CanRxRecord_t *record)
{
    if (record->frame.len != CAN_HEARTBEAT_DLC)
    {
        data_stats.other_invalid_count++;
        return;
    }

    data_stats.heartbeat_count++;

    // TODO: 后续接入节点状态管理
}

//配置应答报文处理
static void Data_HandleConfigResponse(const CanRxRecord_t *record)
{
    if (record->frame.len != CAN_CONFIG_RESPONSE_DLC)
    {
        data_stats.other_invalid_count++;
        return;
    }

    data_stats.config_response_count++;

    // TODO: 后续接入配置服务
}

//CAN 报文统一分发
static void Data_DispatchFrame(const CanRxRecord_t *record)
{
    // 统计成功从 RX 缓冲区取出的报文
    data_stats.rx_count++;

    switch (record->frame.id)
    {
        case CAN_ID_SAMPLE:
            Data_HandleSample(record);
            break;

        case CAN_ID_HEARTBEAT:
            Data_HandleHeartbeat(record);
            break;

        case CAN_ID_CONFIG_RESPONSE:
            Data_HandleConfigResponse(record);
            break;

        default:
            data_stats.unknown_count++;
            break;
    }
}

/* ==================== 快照调试日志 ==================== */

/* ==================== 快照调试日志 ==================== */

#if DATA_SNAPSHOT_DEBUG

static void Data_LogSnapshot(void)
{
    DataSnapshot_t snapshot = {0};

    char log_buffer[DATA_LOG_BUFFER_SIZE];

    // 通过统一接口获取快照副本
    ProjectError_t ret =
        Service_Data_GetSnapshot(&snapshot);

    // 尚无有效采样
    if (ret == PROJECT_ERR_NO_DATA)
    {
        Platform_LogInfo("SNAPSHOT", "Valid=0");
        return;
    }

    // 快照读取失败
    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "SNAPSHOT",
            "Get snapshot failed"
        );

        return;
    }

    // 使用局部快照副本
    const DataSampleRecord_t *record =
        &snapshot.record;

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Valid=1"
        " Seq=%" PRIu16
        " Value=%" PRIu16
        " Uptime=%" PRIu32 "ms"
        " RxTime=%" PRIu64 "ms",
        record->sample.sequence,
        record->sample.value,
        record->sample.uptime_ms,
        record->rx_time_ms
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("SNAPSHOT", log_buffer);
}

#endif

//数据统计日志
static void Data_LogStats(void)
{
    char log_buffer[DATA_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "RX=%" PRIu32
        " Valid=%" PRIu32
        " Invalid=%" PRIu32
        " Duplicate=%" PRIu32
        " HB=%" PRIu32
        " Config=%" PRIu32
        " OtherInvalid=%" PRIu32
        " Unknown=%" PRIu32,
        data_stats.rx_count,
        data_stats.sample_valid_count,
        data_stats.sample_invalid_count,
        data_stats.sample_duplicate_count,
        data_stats.heartbeat_count,
        data_stats.config_response_count,
        data_stats.other_invalid_count,
        data_stats.unknown_count
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("DATA", log_buffer);
}

static void DataTask(void *arg)
{
    CanRxRecord_t record = {0};
    ProjectError_t ret;

    uint64_t last_log_time_ms;

    (void)arg;

    // 注册当前任务为 RX 缓冲区消费者
    Service_CAN_RegisterRxConsumer();

    // 输出任务启动信息
    Platform_LogCurrentTaskInfo();

    last_log_time_ms = Platform_GetUptimeMs();
    for(;;)
    {
        uint64_t now_ms = Platform_GetUptimeMs();

        // 周期性输出任务状态和统计信息
        if (now_ms - last_log_time_ms >= DATA_LOG_PERIOD_MS)
        {
            Platform_LogCurrentTaskInfo();
            Data_LogStats();

            #if DATA_SNAPSHOT_DEBUG
            Data_LogSnapshot();
            #endif

            last_log_time_ms = now_ms;
        }

        // 从 RX 缓冲区读取接收记录
        ret = Service_CAN_PopRx(&record);

        // 缓冲区为空，阻塞等待生产者通知
        if (ret == PROJECT_ERR_NO_DATA)
        {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        // 处理其他读取异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo("DATA", "RX buffer pop failed");

            vTaskDelay(pdMS_TO_TICKS(DATA_TASK_ERROR_DELAY_MS));
            continue;
        }

        // 按 CAN ID 分类并处理报文
        Data_DispatchFrame(&record);
    }
}

ProjectError_t Service_Data_Start(void)
{
    // 防止重复启动
    if (data_task_handle != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    ProjectError_t ret = Service_Snapshot_Init();
    if (ret != PROJECT_OK)
    {
        Platform_LogInfo("APP", "Snapshot mutex creation failed");
        return ret;
    }

    Platform_LogInfo("APP", "Snapshot mutex created");

    BaseType_t task_ret = xTaskCreatePinnedToCore(
        DataTask,
        "DataTask",
        DATA_TASK_STACK_SIZE,
        NULL,
        DATA_TASK_PRIORITY,
        &data_task_handle,
        DATA_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        // 任务创建失败，释放已创建的互斥锁
        Service_Snapshot_Deinit();
        data_task_handle = NULL;
        Platform_LogInfo("APP", "DataTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("APP", "DataTask created");
    return PROJECT_OK;
}
