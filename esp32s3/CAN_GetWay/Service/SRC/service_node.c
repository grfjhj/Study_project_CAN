#include "service_node.h"
#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <inttypes.h>

/* ==================== 模块参数 ==================== */

// 周期调试日志开关
#define NODE_DEBUG_LOG_ENABLE          0U

// 周期调试日志输出间隔
#define NODE_DEBUG_LOG_PERIOD_MS       1000U

// 节点快照读取超时时间
#define NODE_SNAPSHOT_TIMEOUT_MS       10U

// 日志缓冲区大小
#define NODE_LOG_BUFFER_SIZE           192U

// 采样周期允许范围
#define NODE_SAMPLE_PERIOD_MIN_MS      1U
#define NODE_SAMPLE_PERIOD_MAX_MS      1000U

// 上报周期允许范围
#define NODE_REPORT_PERIOD_MIN_MS      1U
#define NODE_REPORT_PERIOD_MAX_MS      10000U

// 节点运行状态，仅由 DataTask 修改
static NodeSnapshot_t node_context = {0};

// 供其他任务读取的节点状态快照
static NodeSnapshot_t node_snapshot = {0};

// 节点快照互斥锁
static SemaphoreHandle_t node_mutex = NULL;

// 恢复阶段配置确认时间
static uint64_t recovery_confirm_time_ms = 0U;

#if NODE_DEBUG_LOG_ENABLE
// 最近一次调试日志输出时间
static uint64_t last_debug_time_ms = 0U;
#endif

//状态字符串转换
const char *Service_Node_StateToString(NodeState_t state)
{
    switch (state)
    {
        case NODE_STATE_UNKNOWN:
            return "UNKNOWN";

        case NODE_STATE_ONLINE:
            return "ONLINE";

        case NODE_STATE_STALE:
            return "STALE";

        case NODE_STATE_OFFLINE:
            return "OFFLINE";

        case NODE_STATE_RECOVERING:
            return "RECOVERING";

        default:
            return "INVALID";
    }
}

//时间计算
static uint64_t Node_GetElapsedMs(uint64_t now_ms,uint64_t previous_ms)
{
    if (now_ms < previous_ms)
    {
        return 0U;
    }

    return now_ms - previous_ms;
}

//计算数据过期阈值
static uint32_t Node_CalculateStaleThreshold(
    uint16_t sample_period_ms,
    uint16_t report_period_ms
)
{
    uint32_t max_period_ms;

    if (sample_period_ms > report_period_ms)
    {
        max_period_ms = sample_period_ms;
    }
    else
    {
        max_period_ms = report_period_ms;
    }

    return max_period_ms * NODE_STALE_MULTIPLIER;
}

//将当前运行状态发布到共享快照
static void Node_PublishSnapshot(void)
{
    if (node_mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(node_mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    /* ---------- 临界区域开始 ---------- */

    node_snapshot = node_context;

    /* ---------- 临界区域结束 ---------- */

    xSemaphoreGive(node_mutex);
}

//获取节点状态快照副本
ProjectError_t Service_Node_GetSnapshot(NodeSnapshot_t *out_snapshot)
{
    if (out_snapshot == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (node_mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    TickType_t timeout_ticks =
        pdMS_TO_TICKS(NODE_SNAPSHOT_TIMEOUT_MS);

    if (timeout_ticks == 0U)
    {
        timeout_ticks = 1U;
    }

    if (xSemaphoreTake(node_mutex, timeout_ticks) != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    /* ---------- 临界区域开始 ---------- */

    *out_snapshot = node_snapshot;

    /* ---------- 临界区域结束 ---------- */

    xSemaphoreGive(node_mutex);

    return PROJECT_OK;
}

//状态迁移管理
static void Node_ChangeState(NodeState_t new_state,const char *reason,uint64_t now_ms)
{
    // 状态未发生变化，不重复处理
    if (node_context.state == new_state)
    {
        return;
    }

    NodeState_t old_state = node_context.state;

    // 更新当前节点状态
    node_context.state = new_state;

    // 进入离线状态
    if (new_state == NODE_STATE_OFFLINE)
    {
        // 作废当前阶段采样
        node_context.sample_valid = false;

        // 标记数据过期
        node_context.data_stale = true;

        // 原配置需要重新确认
        node_context.config_confirmed = false;

        // 清除恢复阶段计时基准
        recovery_confirm_time_ms = 0U;
    }

    // 进入恢复状态
    if (new_state == NODE_STATE_RECOVERING)
    {
        // 等待恢复后的有效新样本
        node_context.sample_valid = false;

        node_context.data_stale = true;

        // 等待重新确认节点配置
        node_context.config_confirmed = false;

        recovery_confirm_time_ms = 0U;
    }

    // 发布最新状态
    Node_PublishSnapshot();

    // 状态迁移日志
    char log_buffer[NODE_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "%s -> %s Reason=%s Time=%" PRIu64 "ms",
        Service_Node_StateToString(old_state),
        Service_Node_StateToString(new_state),
        reason,
        now_ms
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("NODE", log_buffer);
}

//判断心跳是否超时
static bool Node_IsHeartbeatTimeout(uint64_t now_ms)
{
    // 尚未收到首次有效心跳
    if (!node_context.heartbeat_valid)
    {
        return false;
    }
    uint64_t elapsed_ms = Node_GetElapsedMs(
        now_ms,
        node_context.last_heartbeat_ms
    );

    return elapsed_ms >= NODE_HEARTBEAT_TIMEOUT_MS;
}

//判断采样数据是否过期
static bool Node_IsDataStale(uint64_t now_ms)
{
    // 当前阶段尚无有效采样
    if (!node_context.sample_valid)
    {
        return true;
    }

    // 节点已经离线
    if (node_context.state == NODE_STATE_OFFLINE)
    {
        return true;
    }

    uint64_t elapsed_ms = Node_GetElapsedMs(
        now_ms,
        node_context.last_sample_ms
    );

    return elapsed_ms >= node_context.stale_threshold_ms;
}

//核心状态机
static void Node_EvaluateState(uint64_t now_ms)
{
    // 1. 更新数据过期标志
    node_context.data_stale = Node_IsDataStale(now_ms);

    // 2. 尚未收到首次有效心跳
    if (!node_context.heartbeat_valid)
    {
        Node_ChangeState(
            NODE_STATE_UNKNOWN,
            "WaitingHeartbeat",
            now_ms
        );
        return;
    }

    // 3. 心跳超时，优先进入离线状态
    if (Node_IsHeartbeatTimeout(now_ms))
    {
        Node_ChangeState(
            NODE_STATE_OFFLINE,
            "HeartbeatTimeout",
            now_ms
        );
        return;
    }

    // 4. 离线状态只能由有效心跳触发恢复
    if (node_context.state == NODE_STATE_OFFLINE)
    {
        return;
    }
    // 5. 节点恢复阶段
    if (node_context.state == NODE_STATE_RECOVERING)
    {
        // 尚未完成配置重新确认
        if (!node_context.config_confirmed)
        {
            return;
        }

        // 已确认主动停采
        if (!node_context.sampling_enabled)
        {
            Node_ChangeState(
                NODE_STATE_ONLINE,
                "RecoverySamplingStopped",
                now_ms
            );

            return;
        }
        // 已收到恢复后的有效新采样
        if (!node_context.data_stale)
        {
            Node_ChangeState(
                NODE_STATE_ONLINE,
                "RecoveryComplete",
                now_ms
            );

            return;
        }
        // 配置确认后，等待有效新采样
        uint64_t wait_ms = Node_GetElapsedMs(
            now_ms,
            recovery_confirm_time_ms
        );
        if (wait_ms >= node_context.stale_threshold_ms)
        {
            Node_ChangeState(
                NODE_STATE_STALE,
                "RecoverySampleTimeout",
                now_ms
            );
        }

        return;
    }
    // 6. 已确认主动停止采集
    if (node_context.config_confirmed &&
        !node_context.sampling_enabled)
    {
        Node_ChangeState(
            NODE_STATE_ONLINE,
            "SamplingStopped",
            now_ms
        );

        return;
    }
    // 7. 心跳正常，但采样数据过期
    if (node_context.data_stale)
    {
        Node_ChangeState(
            NODE_STATE_STALE,
            "SampleTimeout",
            now_ms
        );

        return;
    }
    if (node_context.state == NODE_STATE_UNKNOWN)
    {
        Node_ChangeState(
            NODE_STATE_ONLINE,
            "FirstHeartbeat",
            now_ms
        );
    }
    else
    {
        Node_ChangeState(
            NODE_STATE_ONLINE,
            "SampleRecovered",
            now_ms
        );
    }
}

// 重启使本轮样本与配置失效，离线节点仍需等到有效心跳。
void Service_Node_OnRestart(uint64_t rx_time_ms)
{
    if (!node_context.heartbeat_valid || Node_IsHeartbeatTimeout(rx_time_ms) ||
        node_context.state == NODE_STATE_OFFLINE)
    {
        return;
    }
    if (node_context.state == NODE_STATE_RECOVERING)
    {
        node_context.sample_valid = false;
        node_context.data_stale = true;
        node_context.config_confirmed = false;
        recovery_confirm_time_ms = 0U;
        Node_PublishSnapshot();
        return;
    }
    Node_ChangeState(NODE_STATE_RECOVERING, "NodeRestart", rx_time_ms);
}

//心跳事件处理
void Service_Node_OnHeartbeat(
    const CanHeartbeat_t *heartbeat,
    uint64_t rx_time_ms
)
{
    if (heartbeat == NULL || node_mutex == NULL)
    {
        return;
    }
    // 拒绝比已处理心跳更早的接收记录
    if (node_context.heartbeat_valid &&
        rx_time_ms < node_context.last_heartbeat_ms)
    {
        return;
    }

    // 周期检查可能尚未执行，先用旧心跳时间判断是否已离线
    if (Node_IsHeartbeatTimeout(rx_time_ms))
    {
        Node_ChangeState(
            NODE_STATE_OFFLINE,
            "HeartbeatTimeout",
            rx_time_ms
        );
    }

    // 保存有效心跳接收时间
    node_context.last_heartbeat_ms = rx_time_ms;

    node_context.heartbeat_valid = true;

    // 离线后重新收到有效心跳
    if (node_context.state == NODE_STATE_OFFLINE)
    {
        Node_ChangeState(
            NODE_STATE_RECOVERING,
            "HeartbeatRecovered",
            rx_time_ms
        );
    }
    // 统一重新判断节点状态
    Node_EvaluateState(rx_time_ms);

    // 更新共享快照
    Node_PublishSnapshot();
}

//采样事件处理 
void Service_Node_OnSample(uint64_t rx_time_ms)
{
    if (node_mutex == NULL)
    {
        return;
    }

    // 采样不能替代心跳
    if (Node_IsHeartbeatTimeout(rx_time_ms))
    {
        Node_ChangeState(
            NODE_STATE_OFFLINE,
            "HeartbeatTimeout",
            rx_time_ms
        );

        return;
    }
    // 离线期间不使用采样恢复节点状态
    if (node_context.state == NODE_STATE_OFFLINE)
    {
        return;
    }
    // 避免旧采样覆盖最新采样时间
    if (node_context.sample_valid &&
        rx_time_ms < node_context.last_sample_ms)
    {
        return;
    }
    // 保存有效新采样接收时间
    node_context.last_sample_ms = rx_time_ms;

    node_context.sample_valid = true;

    // 统一重新判断节点状态
    Node_EvaluateState(rx_time_ms);

    // 更新共享快照
    Node_PublishSnapshot();
}

//配置确认处理
ProjectError_t Service_Node_OnConfigConfirmed(
    uint16_t sample_period_ms,
    uint16_t report_period_ms,
    bool sampling_enabled,
    bool complete
)
{
    // 检查模块是否初始化
    if (node_mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 检查采样周期
    if (sample_period_ms < NODE_SAMPLE_PERIOD_MIN_MS ||
        sample_period_ms > NODE_SAMPLE_PERIOD_MAX_MS)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 检查上报周期
    if (report_period_ms < NODE_REPORT_PERIOD_MIN_MS ||
        report_period_ms > NODE_REPORT_PERIOD_MAX_MS)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    uint64_t now_ms = Platform_GetUptimeMs();

    // 先处理心跳超时
    if (Node_IsHeartbeatTimeout(now_ms))
    {
        Node_ChangeState(
            NODE_STATE_OFFLINE,
            "HeartbeatTimeout",
            now_ms
        );
    }

    // 离线期间拒绝更新确认配置
    if (node_context.state == NODE_STATE_OFFLINE)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 部分确认也要及时更新过期阈值，不能提前结束 RECOVERING。
    node_context.sample_period_ms = sample_period_ms;
    node_context.report_period_ms = report_period_ms;
    node_context.stale_threshold_ms =
        Node_CalculateStaleThreshold(sample_period_ms, report_period_ms);

    if (!complete)
    {
        Node_EvaluateState(now_ms);
        Node_PublishSnapshot();
        return PROJECT_OK;
    }

    // 判断是否由主动停采恢复为开启采集
    bool sampling_restarted =
        node_context.config_confirmed &&
        !node_context.sampling_enabled &&
        sampling_enabled;

    // 恢复阶段首次确认配置时建立等待基准
    if (node_context.state == NODE_STATE_RECOVERING &&
        !node_context.config_confirmed)
    {
        recovery_confirm_time_ms = now_ms;
    }

    // 四项均已确认
    node_context.sampling_enabled = sampling_enabled;

    node_context.config_confirmed = true;

    // 重新开启采集后，等待新的有效采样
    if (sampling_restarted)
    {
        node_context.sample_valid = false;
        node_context.data_stale = true;
    }
    // 统一重新判断节点状态
    Node_EvaluateState(now_ms);

    // 更新共享快照
    Node_PublishSnapshot();

    return PROJECT_OK;
}

//周期调试日志 
#if NODE_DEBUG_LOG_ENABLE

static void Node_LogDebug(uint64_t now_ms)
{
    char log_buffer[NODE_LOG_BUFFER_SIZE];

    uint64_t heartbeat_age_ms = 0U;
    uint64_t sample_age_ms = 0U;

    if (node_context.heartbeat_valid)
    {
        heartbeat_age_ms = Node_GetElapsedMs(
            now_ms,
            node_context.last_heartbeat_ms
        );
    }

    if (node_context.sample_valid)
    {
        sample_age_ms = Node_GetElapsedMs(
            now_ms,
            node_context.last_sample_ms
        );
    }

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "State=%s"
        " HBValid=%u"
        " HB_Age=%" PRIu64 "ms"
        " SampleValid=%u"
        " Data_Age=%" PRIu64 "ms"
        " Stale=%u",
        Service_Node_StateToString(node_context.state),
        (unsigned int)node_context.heartbeat_valid,
        heartbeat_age_ms,
        (unsigned int)node_context.sample_valid,
        sample_age_ms,
        (unsigned int)node_context.data_stale
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("NODE_DEBUG", log_buffer);

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Sampling=%u"
        " Confirmed=%u"
        " SamplePeriod=%" PRIu16 "ms"
        " ReportPeriod=%" PRIu16 "ms"
        " Threshold=%" PRIu32 "ms",
        (unsigned int)node_context.sampling_enabled,
        (unsigned int)node_context.config_confirmed,
        node_context.sample_period_ms,
        node_context.report_period_ms,
        node_context.stale_threshold_ms
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("NODE_DEBUG", log_buffer);
}

#endif

//周期状态检查
void Service_Node_Process(uint64_t now_ms)
{
    if (node_mutex == NULL)
    {
        return;
    }
    // 保存检查前的数据过期状态
    bool previous_stale = node_context.data_stale;

    // 保存检查前的节点状态
    NodeState_t previous_state = node_context.state;

    // 执行统一状态判断
    Node_EvaluateState(now_ms);

    // 状态迁移函数已经负责发布状态变化
    // 仅数据过期标志变化时，需要额外发布快照
    if (previous_state == node_context.state &&
        previous_stale != node_context.data_stale)
    {
        Node_PublishSnapshot();
    }
#if NODE_DEBUG_LOG_ENABLE

    // 周期输出调试日志
    if (Node_GetElapsedMs(now_ms, last_debug_time_ms)
        >= NODE_DEBUG_LOG_PERIOD_MS)
    {
        Node_LogDebug(now_ms);

        last_debug_time_ms = now_ms;
    }

#endif
}

//模块初始化
ProjectError_t Service_Node_Init(void)
{
    // 防止重复初始化
    if (node_mutex != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    // 创建节点快照互斥锁
    node_mutex = xSemaphoreCreateMutex();

    if (node_mutex == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 清空运行上下文
    node_context = (NodeSnapshot_t){0};

    // 初始化节点状态
    node_context.state = NODE_STATE_UNKNOWN;

    node_context.heartbeat_valid = false;

    node_context.sample_valid = false;

    node_context.data_stale = true;
    // 默认预期节点正在采集
    node_context.sampling_enabled = true;

    // 启动时尚未确认实际配置
    node_context.config_confirmed = false;

    // 初始化默认采样周期
    node_context.sample_period_ms =
        NODE_DEFAULT_SAMPLE_PERIOD_MS;

    // 初始化默认上报周期
    node_context.report_period_ms =
        NODE_DEFAULT_REPORT_PERIOD_MS;

    // 初始化数据过期阈值
    node_context.stale_threshold_ms =
        Node_CalculateStaleThreshold(
            node_context.sample_period_ms,
            node_context.report_period_ms
        );

    // 初始化恢复计时基准
    recovery_confirm_time_ms = 0U;

#if NODE_DEBUG_LOG_ENABLE

    last_debug_time_ms = Platform_GetUptimeMs();

#endif

    // 发布初始节点状态
    Node_PublishSnapshot();

    Platform_LogInfo(
        "NODE",
        "Node service initialized State=UNKNOWN"
    );

    return PROJECT_OK;
}


//模块资源释放
void Service_Node_Deinit(void)
{
    // 仅允许在 DataTask 及消费者尚未运行时调用
    if (node_mutex != NULL)
    {
        vSemaphoreDelete(node_mutex);

        node_mutex = NULL;
    }

    // 清空节点运行上下文
    node_context = (NodeSnapshot_t){0};

    // 清空共享快照
    node_snapshot = (NodeSnapshot_t){0};

    recovery_confirm_time_ms = 0U;

#if NODE_DEBUG_LOG_ENABLE

    last_debug_time_ms = 0U;

#endif
}
