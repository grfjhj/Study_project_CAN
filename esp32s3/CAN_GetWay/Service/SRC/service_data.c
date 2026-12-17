#include "service_data.h"

#include "platform_log.h"
#include "service_can_buffer.h"
#include "service_snapshot.h"
#include "service_offline_cache.h"
#include "service_node.h"
#include "service_config.h"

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


/* ==================== 运行时间连续性记录 ==================== */

typedef struct
{
    // 是否已经建立运行时间基准
    bool valid;

    // 上一次节点运行时间
    uint32_t last_uptime_ms;

    // 上一次本地接收时间
    uint64_t last_rx_time_ms;

    // 是否处于疑似重启状态
    bool restart_pending;

    // 疑似重启时的节点运行时间
    uint32_t pending_uptime_ms;

    // 疑似重启时的本地接收时间
    uint64_t pending_rx_time_ms;

} DataUptimeTracker_t;


/* ==================== 连续性判断结果 ==================== */

typedef enum
{
    DATA_CONTINUITY_FIRST = 0,     // 首次建立基准

    DATA_CONTINUITY_NORMAL,        // 正常连续

    DATA_CONTINUITY_WRAP,          // 正常运行时间回绕

    DATA_CONTINUITY_PENDING,       // 疑似节点重启

    DATA_CONTINUITY_RESTART,       // 已确认节点重启

    DATA_CONTINUITY_RESET          // 观测不足，重建基准

} DataContinuity_t;

/* ==================== 模块私有变量 ==================== */

static TaskHandle_t data_task_handle = NULL;

// 数据分发统计
static DataStats_t data_stats = {0};

// 上一次有效采样
static CanSample_t last_sample = {0};

// 是否已经建立采样去重基准
static bool last_sample_valid = false;

// 是否已经收到有效心跳
static bool last_heartbeat_valid = false;

// 上一次有效心跳接收时间
static uint64_t last_heartbeat_ms = 0U;

// 本次离线期间是否已经重置采样基准
static bool offline_baseline_reset = false;

// 最近一次已处理的配置版本号
static uint32_t last_config_version = 0U;

// 节点运行时间允许误差
#define DATA_UPTIME_TOLERANCE_MS       100U

// 通信连续性调试日志
#define DATA_CONTINUITY_DEBUG          0U


// 采样运行时间跟踪
static DataUptimeTracker_t sample_tracker = {0};

// 心跳运行时间跟踪
static DataUptimeTracker_t heartbeat_tracker = {0};

// 最近确认的配置副本
static ConfigConfirmed_t data_config = {0};

// 对外发布的统计副本
static DataStats_t published_data_stats = {0};

// 统计副本保护锁
static portMUX_TYPE data_stats_lock =
    portMUX_INITIALIZER_UNLOCKED;

//数据统计发布
static void Data_PublishStats(void)
{
    portENTER_CRITICAL(&data_stats_lock);

    published_data_stats = data_stats;

    portEXIT_CRITICAL(&data_stats_lock);
}

//数据统计查询
ProjectError_t Service_Data_GetStats(
    DataStats_t *out_stats
)
{
    if (out_stats == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&data_stats_lock);

    *out_stats = published_data_stats;

    portEXIT_CRITICAL(&data_stats_lock);

    return PROJECT_OK;
}



// 重置采样去重基准
static void Data_ResetSampleBaseline(void)
{
    last_sample = (CanSample_t){0};

    last_sample_valid = false;
}

// 建立运行时间基准
static void Data_SetUptimeBaseline(
    DataUptimeTracker_t *tracker,
    uint32_t uptime_ms,
    uint64_t rx_time_ms
)
{
    tracker->valid = true;

    tracker->last_uptime_ms = uptime_ms;

    tracker->last_rx_time_ms = rx_time_ms;

    tracker->restart_pending = false;
}

// 计算两个时间增量之间的绝对误差
static uint64_t Data_GetTimeDifference(
    uint64_t first_ms,
    uint64_t second_ms
)
{
    if (first_ms >= second_ms)
    {
        return first_ms - second_ms;
    }

    return second_ms - first_ms;
}

// 判断节点运行时间连续性
static DataContinuity_t Data_CheckUptime(
    DataUptimeTracker_t *tracker,
    uint32_t uptime_ms,
    uint64_t rx_time_ms,
    uint32_t tolerance_ms,
    uint64_t max_interval_ms
)
{
    // 1. 首次建立基准
    if (!tracker->valid)
    {
        Data_SetUptimeBaseline(
            tracker,
            uptime_ms,
            rx_time_ms
        );

        return DATA_CONTINUITY_FIRST;
    }

    // 2. 本地接收时间异常
    if (rx_time_ms < tracker->last_rx_time_ms)
    {
        Data_SetUptimeBaseline(
            tracker,
            uptime_ms,
            rx_time_ms
        );

        return DATA_CONTINUITY_RESET;
    }

    // 3. 计算本地接收时间差
    uint64_t local_delta_ms =
        rx_time_ms - tracker->last_rx_time_ms;

    // 4. 接收中断，重新建立基准
    if (local_delta_ms >= max_interval_ms)
    {
        Data_SetUptimeBaseline(
            tracker,
            uptime_ms,
            rx_time_ms
        );

        return DATA_CONTINUITY_RESET;
    }

    // 5. 计算节点运行时间增量
    // uint32_t 减法自动处理正常回绕
    uint32_t node_delta_ms =
        uptime_ms - tracker->last_uptime_ms;

    uint64_t difference_ms =
        Data_GetTimeDifference(
            node_delta_ms,
            local_delta_ms
        );

    bool uptime_decreased =
        uptime_ms < tracker->last_uptime_ms;

    // 6. 节点运行时间增量正常
    if (difference_ms <= tolerance_ms)
    {
        Data_SetUptimeBaseline(
            tracker,
            uptime_ms,
            rx_time_ms
        );

        if (uptime_decreased)
        {
            return DATA_CONTINUITY_WRAP;
        }

        return DATA_CONTINUITY_NORMAL;
    }

    // 7. 检查上一次疑似重启记录
    if (tracker->restart_pending &&
        uptime_decreased &&
        uptime_ms > tracker->pending_uptime_ms &&
        rx_time_ms >= tracker->pending_rx_time_ms)
    {
        uint32_t pending_node_delta =
            uptime_ms - tracker->pending_uptime_ms;

        uint64_t pending_local_delta =
            rx_time_ms - tracker->pending_rx_time_ms;

        uint64_t pending_difference =
            Data_GetTimeDifference(
                pending_node_delta,
                pending_local_delta
            );

        // 后续运行时间从较小值继续正常增长
        if (pending_difference <= tolerance_ms)
        {
            Data_SetUptimeBaseline(
                tracker,
                uptime_ms,
                rx_time_ms
            );

            return DATA_CONTINUITY_RESTART;
        }
    }

    // 8. 运行时间异常回退，记录疑似重启
    if (uptime_decreased)
    {
        tracker->restart_pending = true;

        tracker->pending_uptime_ms = uptime_ms;

        tracker->pending_rx_time_ms = rx_time_ms;

        return DATA_CONTINUITY_PENDING;
    }

    // 9. 其他无法可靠判断的情况
    Data_SetUptimeBaseline(
        tracker,
        uptime_ms,
        rx_time_ms
    );

    return DATA_CONTINUITY_RESET;
}

// 节点重启处理
static void Data_HandleNodeRestart(
    bool detected_by_sample, uint64_t rx_time_ms
)
{
    // 更新重启统计
    data_stats.node_restart_count++;

    // 重置采样序号基准
    Data_ResetSampleBaseline();

    // 避免同一次重启被两类报文重复统计
    if (detected_by_sample)
    {
        heartbeat_tracker =
            (DataUptimeTracker_t){0};
    }
    else
    {
        sample_tracker =
            (DataUptimeTracker_t){0};
    }

    // 清除原有配置确认标志
    data_config.sample_period_confirmed = false;

    data_config.report_period_confirmed = false;

    data_config.data_source_confirmed = false;
    data_config.sampling_enabled_confirmed = false;

    Service_Node_OnRestart(rx_time_ms);

    // 通知配置服务使旧配置失效
    Service_Config_OnNodeOffline();

    // 更新基准重建统计
    data_stats.baseline_reset_count++;

    Platform_LogInfo(
        "DATA",
        "Node restart confirmed"
    );
}

// 更新采样序号连续性统计
static void Data_UpdateSampleSequence(
    const CanSample_t *sample
)
{
    if (last_sample_valid)
    {
        // 1. 计算 16 位模运算序号差
        uint16_t sequence_delta =
            (uint16_t)(
                sample->sequence -
                last_sample.sequence
            );

        // 2. 统计序号回绕
        if (sample->sequence <
            last_sample.sequence)
        {
            data_stats.sample_sequence_wrap_count++;

#if DATA_CONTINUITY_DEBUG

            Platform_LogInfo(
                "DATA",
                "Sample sequence wrap"
            );

#endif
        }

        // 3. 判断序号缺口
        if (sequence_delta > 1U)
        {
            uint32_t gap =
                (uint32_t)sequence_delta - 1U;

            // 缺口事件次数
            data_stats.sample_gap_event_count++;

            // 累计缺口数量
            data_stats.sample_gap_count += gap;

            // 4. 判断是否存在主动降采样条件
            if (data_config.sample_period_confirmed &&
                data_config.report_period_confirmed &&
                data_config.report_period_ms >
                    data_config.sample_period_ms)
            {
                data_stats.downsample_gap_count += gap;
            }
        }
    }

    // 5. 保存下一次判断基准
    last_sample = *sample;

    last_sample_valid = true;
}


// 检查离线后是否需要重置采样基准
static void Data_CheckSampleBaseline(uint64_t now_ms)
{
    // 尚未收到首次有效心跳
    if (!last_heartbeat_valid)
    {
        return;
    }

    // 本次离线期间已经处理过
    if (offline_baseline_reset)
    {
        return;
    }

    // 避免时间差下溢
    if (now_ms < last_heartbeat_ms)
    {
        return;
    }

    // 心跳超时
    if (now_ms - last_heartbeat_ms >=
        NODE_HEARTBEAT_TIMEOUT_MS)
    {
        // 1. 重置采样去重基准
        Data_ResetSampleBaseline();

        // 重置采样运行时间基准
        sample_tracker =
            (DataUptimeTracker_t){0};

        // 重置心跳运行时间基准
        heartbeat_tracker =
            (DataUptimeTracker_t){0};

        // 清除本地配置确认状态
        data_config.sample_period_confirmed = false;

        data_config.report_period_confirmed = false;

        data_config.data_source_confirmed = false;
        data_config.sampling_enabled_confirmed = false;

        // 更新基准重建统计
        data_stats.baseline_reset_count++;

        // 2. 通知配置服务使旧配置确认状态失效
        Service_Config_OnNodeOffline();

        // 3. 标记本次离线事件已经处理
        offline_baseline_reset = true;
    }
}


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
    // 序号差计算完成后，由 Data_UpdateSampleSequence 更新基准
    return last_sample_valid &&
           sample->sequence == last_sample.sequence &&
           sample->uptime_ms == last_sample.uptime_ms;
}

//采样报文处理
static void Data_HandleSample(const CanRxRecord_t *record)
{
    DataSampleRecord_t sample_record = {0};

    ProjectError_t ret = can_protocol_decode_sample(
        &record->frame,
        &sample_record.sample
    );

    if (ret != PROJECT_OK)
    {
        data_stats.sample_invalid_count++;
        return;
    }

    // 离线后的首个有效样本重新建立去重基准
    Data_CheckSampleBaseline(record->rx_time_ms);

    if (Data_IsDuplicateSample(&sample_record.sample))
    {
        data_stats.sample_duplicate_count++;
        return;
    }

    sample_record.rx_time_ms = record->rx_time_ms;

    uint32_t sample_ms = data_config.sample_period_confirmed
        ? data_config.sample_period_ms : NODE_DEFAULT_SAMPLE_PERIOD_MS;
    uint32_t report_ms = data_config.report_period_confirmed
        ? data_config.report_period_ms : NODE_DEFAULT_REPORT_PERIOD_MS;
    uint32_t max_period_ms = sample_ms > report_ms ? sample_ms : report_ms;

    // 允许正常的低频上报，长时间中断后不跨段计算序号缺口
    uint64_t max_interval_ms = (uint64_t)max_period_ms * NODE_STALE_MULTIPLIER;
    if (max_interval_ms < NODE_HEARTBEAT_TIMEOUT_MS)
    {
        max_interval_ms = NODE_HEARTBEAT_TIMEOUT_MS;
    }

    DataContinuity_t continuity = Data_CheckUptime(
        &sample_tracker,
        sample_record.sample.uptime_ms,
        sample_record.rx_time_ms,
        DATA_UPTIME_TOLERANCE_MS + report_ms,
        max_interval_ms
    );

    switch (continuity)
    {
        case DATA_CONTINUITY_FIRST:
        case DATA_CONTINUITY_PENDING:
            Data_ResetSampleBaseline();
            break;

        case DATA_CONTINUITY_NORMAL:
            break;

        case DATA_CONTINUITY_WRAP:
            data_stats.sample_uptime_wrap_count++;
            break;

        case DATA_CONTINUITY_RESTART:
            Data_HandleNodeRestart(true, sample_record.rx_time_ms);
            break;

        case DATA_CONTINUITY_RESET:
            Data_ResetSampleBaseline();
            data_stats.baseline_reset_count++;
            break;
    }

    Data_UpdateSampleSequence(&sample_record.sample);
    Service_Node_OnSample(sample_record.rx_time_ms);
    Data_DistributeSample(&sample_record);
}

//配置应答报文处理
static void Data_HandleConfigResponse(const CanRxRecord_t *record)
{
    ConfigResponseRecord_t response_record = {0};

    // 1. 调用公共协议层解析配置应答
    ProjectError_t ret =
        can_protocol_decode_config_response(
            &record->frame,
            &response_record.response
        );

    // 2. 应答解析失败
    if (ret != PROJECT_OK)
    {
        data_stats.other_invalid_count++;

        return;
    }
    // 3. 从 CAN ID 中提取节点号
    response_record.node_id =
        (uint8_t)(
            record->frame.id &
            ((1U << CAN_ID_FUNCTION_SHIFT) - 1U)
        );

    // 4. 保存原始接收时间
    response_record.rx_time_ms =
        record->rx_time_ms;

    // 5. 更新有效配置应答接收统计
    data_stats.config_response_count++;

    // 6. 将解析后的应答副本转交配置服务
    ret = Service_Config_OnResponse(
        &response_record
    );

    // 7. 配置服务尚未初始化
    if (ret == PROJECT_ERR_UNAVAILABLE)
    {
        return;
    }
    // 8. 配置应答队列已满
    if (ret == PROJECT_ERR_BUSY)
    {
        data_stats.config_response_reject_count++;

        return;
    }

    // 9. 其他转交异常
    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "DATA",
            "Config response delivery failed"
        );
    }
}

//心跳报文处理
static void Data_HandleHeartbeat(const CanRxRecord_t *record)
{
    CanHeartbeat_t heartbeat = {0};

    // 1. 调用公共协议层解析心跳帧
    ProjectError_t ret = can_protocol_decode_heartbeat(
        &record->frame,
        &heartbeat
    );

    // 2. 心跳解析失败
    if (ret != PROJECT_OK)
    {
        data_stats.other_invalid_count++;
        return;
    }

    // 3. 拒绝时间早于上一条有效心跳的记录
    if (last_heartbeat_valid &&
        record->rx_time_ms < last_heartbeat_ms)
    {
        data_stats.other_invalid_count++;
        return;
    }

    // 4. 刷新心跳时间前检查是否已经发生离线
    Data_CheckSampleBaseline(record->rx_time_ms);

    // 5. 心跳与采样分别跟踪运行时间
    DataContinuity_t continuity = Data_CheckUptime(
        &heartbeat_tracker,
        heartbeat.uptime_ms,
        record->rx_time_ms,
        DATA_UPTIME_TOLERANCE_MS,
        NODE_HEARTBEAT_TIMEOUT_MS
    );

    if (continuity == DATA_CONTINUITY_WRAP)
    {
        data_stats.heartbeat_uptime_wrap_count++;
    }
    else if (continuity == DATA_CONTINUITY_RESTART)
    {
        Data_HandleNodeRestart(false, record->rx_time_ms);
    }
    else if (continuity == DATA_CONTINUITY_RESET)
    {
        data_stats.baseline_reset_count++;
    }

    data_stats.heartbeat_count++;

    // 6. 保存心跳接收时间
    last_heartbeat_ms = record->rx_time_ms;

    last_heartbeat_valid = true;

    // 7. 允许下一次离线时重新建立采样基准
    offline_baseline_reset = false;

    // 8. 通知节点管理模块
    Service_Node_OnHeartbeat(
        &heartbeat,
        record->rx_time_ms
    );
}

//已确认配置应用
static void Data_ApplyConfirmedConfig(void)
{
    ConfigConfirmed_t confirmed = {0};

    NodeSnapshot_t node_snapshot = {0};

    // 1. 获取配置服务已确认配置副本
    ProjectError_t ret =
        Service_Config_GetConfirmed(&confirmed);

    // 配置服务尚未初始化或读取失败
    if (ret != PROJECT_OK)
    {
        return;
    }

    // 2. 当前配置版本已经处理
    if (confirmed.version == last_config_version)
    {
        return;
    }

    // 保存各项最近确认的配置
    // 用于运行时间容差及主动降采样判断
    data_config = confirmed;

    // 3. 未确认的周期单独采用协议默认值，不等待其他参数。
    bool complete = confirmed.sample_period_confirmed &&
                    confirmed.report_period_confirmed &&
                    confirmed.data_source_confirmed &&
                    confirmed.sampling_enabled_confirmed;
    // 4. 获取节点状态快照
    ret = Service_Node_GetSnapshot(
        &node_snapshot
    );

    if (ret != PROJECT_OK)
    {
        return;
    }

    // 5. 离线期间不应用配置
    if (node_snapshot.state == NODE_STATE_OFFLINE)
    {
        return;
    }

    // 6. 更新过期阈值，四项齐全后再确认完整配置
    ret = Service_Node_OnConfigConfirmed(
        confirmed.sample_period_confirmed
            ? confirmed.sample_period_ms : NODE_DEFAULT_SAMPLE_PERIOD_MS,
        confirmed.report_period_confirmed
            ? confirmed.report_period_ms : NODE_DEFAULT_REPORT_PERIOD_MS,
        confirmed.sampling_enabled,
        complete
    );

    // 7. 配置应用成功
    if (ret == PROJECT_OK)
    {
        // 保存已经应用的配置版本号
        last_config_version = confirmed.version;

        if (!complete)
        {
            return;
        }

        char log_buffer[DATA_LOG_BUFFER_SIZE];

        int written = snprintf(
            log_buffer,
            sizeof(log_buffer),
            "Config applied Version=%" PRIu32
            " Sample=%" PRIu16 "ms"
            " Report=%" PRIu16 "ms"
            " Source=%u Sampling=%u",
            confirmed.version,
            confirmed.sample_period_ms,
            confirmed.report_period_ms,
            (unsigned int)confirmed.data_source,
            (unsigned int)confirmed.sampling_enabled
        );

        if (written < 0 ||
            (size_t)written >= sizeof(log_buffer))
        {
            return;
        }

        Platform_LogInfo("DATA", log_buffer);
    }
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

static void DataTask(void *arg)
{
    CanRxRecord_t record = {0};
    ProjectError_t ret;

    uint64_t last_log_time_ms;
    uint64_t last_config_check_ms;
    (void)arg;

     // 将节点检查周期转换为 FreeRTOS Tick
    TickType_t wait_ticks =
        pdMS_TO_TICKS(NODE_CHECK_PERIOD_MS);

    // 防止等待时间被转换为 0 Tick
    if (wait_ticks == 0U)
    {
        wait_ticks = 1U;
    }

    // 注册当前任务为 RX 缓冲区消费者
    Service_CAN_RegisterRxConsumer();

    // 输出任务启动信息
    Platform_LogCurrentTaskInfo();

    // 初始化时间基准
    last_log_time_ms = Platform_GetUptimeMs();

    last_config_check_ms = last_log_time_ms;

    // 初始化已处理配置版本
    last_config_version = 0U;

    for(;;)
    {
        // 1. 从 RX 缓冲区读取接收记录
        ret = Service_CAN_PopRx(&record);

        // 2. 成功读取报文
        if (ret == PROJECT_OK)
        {
            // 按 CAN ID 分类处理报文
            Data_DispatchFrame(&record);

            // 按报文实际接收时间推进状态检查
            Service_Node_Process(record.rx_time_ms);

            // 检查是否需要重置采样基准
            Data_CheckSampleBaseline(record.rx_time_ms);
        }
        else
        {
            // 当前没有待处理报文，使用本地时间
            uint64_t now_ms = Platform_GetUptimeMs();

            // 周期检查节点状态
            Service_Node_Process(now_ms);

            // 检查离线及采样基准
            Data_CheckSampleBaseline(now_ms);
        }
        // 3. 获取当前本地时间
        uint64_t now_ms = Platform_GetUptimeMs();

        // 4. 周期检查已确认配置
        if (now_ms - last_config_check_ms >=
            CONFIG_CHECK_PERIOD_MS)
        {
            Data_ApplyConfirmedConfig();
            Data_PublishStats();

            last_config_check_ms = now_ms;
        }

        // 5. 周期性输出任务信息和可选快照
        if (now_ms - last_log_time_ms >=
            DATA_LOG_PERIOD_MS)
        {
            Platform_LogCurrentTaskInfo();

#if DATA_SNAPSHOT_DEBUG

            Data_LogSnapshot();

#endif

            last_log_time_ms = now_ms;
        }

        // 6. RX 缓冲区为空
        if (ret == PROJECT_ERR_NO_DATA)
        {
            // 有限时间等待生产者通知
            ulTaskNotifyTake(
                pdTRUE,
                wait_ticks
            );

            continue;
        }

        // 7. 处理其他读取异常
        if (ret != PROJECT_OK)
        {
            Platform_LogInfo(
                "DATA",
                "RX buffer pop failed"
            );

            vTaskDelay(
                pdMS_TO_TICKS(DATA_TASK_ERROR_DELAY_MS)
            );

            continue;
        }
    }
}

ProjectError_t Service_Data_Start(void)
{
    // 1. 防止重复启动
    if (data_task_handle != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    // 2. 初始化采样快照模块
    ProjectError_t ret = Service_Snapshot_Init();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "APP",
            "Snapshot mutex creation failed"
        );

        return ret;
    }

    Platform_LogInfo(
        "APP",
        "Snapshot mutex created"
    );
    // 3. 初始化节点管理模块
    ret = Service_Node_Init();

    if (ret != PROJECT_OK)
    {
        // 释放已经初始化的采样快照资源
        Service_Snapshot_Deinit();

        Platform_LogInfo(
            "APP",
            "Node service initialization failed"
        );

        return ret;
    }

    // 4. 初始化采样去重基准
    Data_ResetSampleBaseline();

    // 5. 初始化心跳时间记录
    last_heartbeat_valid = false;

    last_heartbeat_ms = 0U;

    offline_baseline_reset = false;

    // 6. 清空数据分发统计
    data_stats = (DataStats_t){0};
    sample_tracker = (DataUptimeTracker_t){0};
    heartbeat_tracker = (DataUptimeTracker_t){0};
    data_config = (ConfigConfirmed_t){
        .sample_period_ms = NODE_DEFAULT_SAMPLE_PERIOD_MS,
        .report_period_ms = NODE_DEFAULT_REPORT_PERIOD_MS,
        .sampling_enabled = true
    };
    Data_PublishStats();

    // 7. 创建数据处理任务
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        DataTask,
        "DataTask",
        DATA_TASK_STACK_SIZE,
        NULL,
        DATA_TASK_PRIORITY,
        &data_task_handle,
        DATA_TASK_CORE
    );

    // 8. 任务创建失败
    if (task_ret != pdPASS)
    {
        // 按初始化的相反顺序释放资源
        Service_Node_Deinit();

        Service_Snapshot_Deinit();

        data_task_handle = NULL;

        Platform_LogInfo(
            "APP",
            "DataTask creation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    // 9. 启动成功
    Platform_LogInfo(
        "APP",
        "DataTask created"
    );

    return PROJECT_OK;
}
