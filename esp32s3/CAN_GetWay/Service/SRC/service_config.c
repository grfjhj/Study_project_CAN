#include "service_config.h"

#include "platform_log.h"
#include "service_can_buffer.h"
#include "service_node.h"
#include "can_protocol.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"


#include <stdarg.h>
#include <inttypes.h>
#include <stdio.h>

/* ==================== 配置任务参数 ==================== */
#define CONFIG_TASK_STACK_SIZE     4096U
#define CONFIG_TASK_PRIORITY       6U
#define CONFIG_TASK_CORE           0

// 配置应答队列长度
#define CONFIG_RESPONSE_QUEUE_SIZE      16U
// 配置发送结果队列长度
#define CONFIG_TX_RESULT_QUEUE_SIZE     4U
// 配置快照读取超时
#define CONFIG_SNAPSHOT_TIMEOUT_MS      10U
// 等待发送任务反馈的保护超时
#define CONFIG_TX_WAIT_TIMEOUT_MS       1000U
// 日志缓冲区大小
#define CONFIG_LOG_BUFFER_SIZE          192U
// 调试日志开关
#define CONFIG_DEBUG_LOG_ENABLE         DAY09_CONFIG_TEST

#if DAY09_CONFIG_TEST
#define CONFIG_TEST_START_DELAY_MS      3000U
#define CONFIG_TEST_INTERVAL_MS         6000U
#endif

/* ==================== 模块私有变量 ==================== */
// 配置任务句柄
static TaskHandle_t config_task_handle = NULL;
// 配置请求队列，仅允许一个待处理请求
static QueueHandle_t request_queue = NULL;
// 配置应答队列
static QueueHandle_t response_queue = NULL;
// CAN 发送结果队列
static QueueHandle_t tx_result_queue = NULL;
// 配置服务共享数据互斥锁
static SemaphoreHandle_t config_mutex = NULL;
// 配置服务运行上下文，仅由 ConfigTask 修改
static ConfigSnapshot_t config_context = {0};
// 对外发布的配置状态快照
static ConfigSnapshot_t config_snapshot = {0};
// 已确认的节点配置
static ConfigConfirmed_t confirmed_config = {0};
// 仅由 ConfigTask 推进，0 表示无待执行的恢复查询。
static uint8_t recovery_query = 0U;
// 下一个请求序号
static uint16_t next_request_sequence =
    CONFIG_INITIAL_SEQUENCE;
// 当前请求编码后的 CAN 帧
static CanFrame_t current_request_frame = {0};
// 当前发送等待开始时间
static uint64_t tx_wait_start_ms = 0U;
// 模块初始化完成标志
static bool config_ready = false;
// 请求入口占用标志，由互斥锁保护
static bool request_reserved = false;
// 离线配置失效事件
static bool invalidate_pending = false;
// 保护初始化状态及离线事件
static portMUX_TYPE config_event_lock =
    portMUX_INITIALIZER_UNLOCKED;

//日志输出
static void Config_Log(const char *format, ...)
{
    char log_buffer[CONFIG_LOG_BUFFER_SIZE];

    va_list args;

    va_start(args, format);

    int written = vsnprintf(
        log_buffer,
        sizeof(log_buffer),
        format,
        args
    );

    va_end(args);

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("CONFIG", log_buffer);
}

#if CONFIG_DEBUG_LOG_ENABLE

#define CONFIG_DEBUG_LOG(...) \
    Config_Log(__VA_ARGS__)

#else

#define CONFIG_DEBUG_LOG(...) \
    ((void)0)

#endif

//初始化状态检查
static bool Config_IsReady(void)
{
    bool ready;

    portENTER_CRITICAL(&config_event_lock);

    ready = config_ready;

    portEXIT_CRITICAL(&config_event_lock);

    return ready;
}

//状态字符串转换
const char *Service_Config_StateToString(ConfigState_t state)
{
    switch (state)
    {
        case CONFIG_STATE_IDLE:
            return "IDLE";

        case CONFIG_STATE_WAIT_TX:
            return "WAIT_TX";

        case CONFIG_STATE_WAIT_RESPONSE:
            return "WAIT_RESPONSE";

        case CONFIG_STATE_SUCCESS:
            return "SUCCESS";

        case CONFIG_STATE_FAILED:
            return "FAILED";

        case CONFIG_STATE_TIMEOUT:
            return "TIMEOUT";

        default:
            return "INVALID";
    }
}

//参数合法性检查
static bool Config_IsValidRequest(const ConfigRequest_t *request)
{
    if (request == NULL)
    {
        return false;
    }

    // 当前仅支持 F103 节点
    if (request->node_id != CAN_ID_F103_NODE)
    {
        return false;
    }
    switch (request->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
        case CAN_CONFIG_QUERY_REPORT_PERIOD:
        case CAN_CONFIG_QUERY_SOURCE:
        case CAN_CONFIG_QUERY_ENABLED:
            return request->value == 0U;

        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

            return request->value >= 1U &&
                   request->value <= 1000U;

        case CAN_CONFIG_PARAM_REPORT_PERIOD:

            return request->value >= 1U &&
                   request->value <= 10000U;

        default:
            return false;
    }
}

/* ==================== 快照管理 ==================== */
//发布当前配置状态
static void Config_PublishSnapshot(void)
{
    if (xSemaphoreTake(config_mutex, portMAX_DELAY)!= pdTRUE)
    {
        return;
    }

    config_snapshot = config_context;

    xSemaphoreGive(config_mutex);
}

//获取配置服务运行快照
ProjectError_t Service_Config_GetSnapshot(ConfigSnapshot_t *out_snapshot)
{
    if (out_snapshot == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    TickType_t timeout_ticks =
        pdMS_TO_TICKS(CONFIG_SNAPSHOT_TIMEOUT_MS);

    if (timeout_ticks == 0U)
    {
        timeout_ticks = 1U;
    }

    if (xSemaphoreTake(config_mutex, timeout_ticks)
        != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    *out_snapshot = config_snapshot;

    // 包括已提交但尚未被 ConfigTask 取出的请求
    out_snapshot->busy = request_reserved;

    xSemaphoreGive(config_mutex);

    return PROJECT_OK;
}

//获取已确认配置副本
ProjectError_t Service_Config_GetConfirmed(ConfigConfirmed_t *out_confirmed)
{
    if (out_confirmed == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    TickType_t timeout_ticks =
        pdMS_TO_TICKS(CONFIG_SNAPSHOT_TIMEOUT_MS);

    if (timeout_ticks == 0U)
    {
        timeout_ticks = 1U;
    }

    if (xSemaphoreTake(config_mutex, timeout_ticks)
        != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    // 失效事件尚未处理时，禁止 DataTask 把旧版本应用到新一轮恢复。
    portENTER_CRITICAL(&config_event_lock);
    bool pending = invalidate_pending;
    portEXIT_CRITICAL(&config_event_lock);
    if (pending)
    {
        xSemaphoreGive(config_mutex);
        return PROJECT_ERR_BUSY;
    }
    *out_confirmed = confirmed_config;

    xSemaphoreGive(config_mutex);

    return PROJECT_OK;
}


//配置请求提交
ProjectError_t Service_Config_Submit(const ConfigRequest_t *request)
{
    // 1. 检查请求参数
    if (!Config_IsValidRequest(request))
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 2. 检查配置服务是否初始化
    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 3. 获取请求入口保护锁
    if (xSemaphoreTake(config_mutex, 0U) != pdTRUE)
    {
        return PROJECT_ERR_BUSY;
    }

    // 4. 检查是否存在在途请求
    if (request_reserved)
    {
        xSemaphoreGive(config_mutex);

        return PROJECT_ERR_BUSY;
    }
    // 5. 提前占用请求入口
    request_reserved = true;

    // 6. 提交请求副本
    if (xQueueSend(request_queue, request, 0U)
        != pdPASS)
    {
        request_reserved = false;

        xSemaphoreGive(config_mutex);

        return PROJECT_ERR_BUSY;
    }

    xSemaphoreGive(config_mutex);

    // 7. 唤醒配置任务
    xTaskNotifyGive(config_task_handle);

    return PROJECT_OK;
}

//配置应答转交
ProjectError_t Service_Config_OnResponse(const ConfigResponseRecord_t *record)
{
    if (record == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 非阻塞方式转交应答副本
    if (xQueueSend(response_queue, record, 0U)
        != pdPASS)
    {
        return PROJECT_ERR_BUSY;
    }

    // 唤醒配置任务
    xTaskNotifyGive(config_task_handle);

    return PROJECT_OK;
}

//CAN 发送结果转交
ProjectError_t Service_Config_OnTxResult(const ConfigTxResult_t *result)
{
    if (result == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 非阻塞方式转交发送结果
    if (xQueueSend(tx_result_queue, result, 0U)
        != pdPASS)
    {
        return PROJECT_ERR_BUSY;
    }

    // 唤醒配置任务
    xTaskNotifyGive(config_task_handle);

    return PROJECT_OK;
}

//节点配置失效通知
// 由 DataTask 在节点进入离线状态时调用
void Service_Config_OnNodeOffline(void)
{
    if (!Config_IsReady())
    {
        return;
    }

    portENTER_CRITICAL(&config_event_lock);

    invalidate_pending = true;

    portEXIT_CRITICAL(&config_event_lock);

    xTaskNotifyGive(config_task_handle);
}

//处理配置失效事件
static bool Config_HasInvalidateEvent(void)
{
    bool pending;

    portENTER_CRITICAL(&config_event_lock);

    pending = invalidate_pending;

    portEXIT_CRITICAL(&config_event_lock);

    return pending;
}

//清除旧配置确认标志
static void Config_InvalidateConfirmed(void)
{
    if (xSemaphoreTake(config_mutex, portMAX_DELAY)
        != pdTRUE)
    {
        return;
    }

    confirmed_config.sample_period_confirmed = false;

    confirmed_config.report_period_confirmed = false;

    confirmed_config.data_source_confirmed = false;
    confirmed_config.sampling_enabled_confirmed = false;

    confirmed_config.version++;

    portENTER_CRITICAL(&config_event_lock);
    invalidate_pending = false;
    portEXIT_CRITICAL(&config_event_lock);
    xSemaphoreGive(config_mutex);

    Config_Log("Node offline or restarted, configuration invalidated");
}

//已确认配置更新
static void Config_UpdateConfirmed(const CanConfigResponse_t *response)
{
    bool changed = false;

    if (xSemaphoreTake(config_mutex, portMAX_DELAY)
        != pdTRUE)
    {
        return;
    }

    switch (response->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

            if (!confirmed_config.sample_period_confirmed ||
                confirmed_config.sample_period_ms !=
                    response->effective_period_ms)
            {
                changed = true;
            }

            confirmed_config.sample_period_ms =
                response->effective_period_ms;

            confirmed_config.sample_period_confirmed = true;

            break;

        case CAN_CONFIG_QUERY_REPORT_PERIOD:
        case CAN_CONFIG_PARAM_REPORT_PERIOD:

            if (!confirmed_config.report_period_confirmed ||
                confirmed_config.report_period_ms !=
                    response->effective_period_ms)
            {
                changed = true;
            }

            confirmed_config.report_period_ms =
                response->effective_period_ms;

            confirmed_config.report_period_confirmed = true;

            break;

        case CAN_CONFIG_QUERY_SOURCE:
            changed = !confirmed_config.data_source_confirmed ||
                      confirmed_config.data_source != response->effective_period_ms;
            confirmed_config.data_source = (uint8_t)response->effective_period_ms;
            confirmed_config.data_source_confirmed = true;
            break;

        case CAN_CONFIG_QUERY_ENABLED:
            changed = !confirmed_config.sampling_enabled_confirmed ||
                      confirmed_config.sampling_enabled != (response->effective_period_ms != 0U);
            confirmed_config.sampling_enabled = response->effective_period_ms != 0U;
            confirmed_config.sampling_enabled_confirmed = true;
            break;

        default:
            break;
    }

    // 仅在配置内容或确认状态变化时更新版本号
    if (changed)
    {
        confirmed_config.version++;
    }

    xSemaphoreGive(config_mutex);
}

//请求结束处理
static void Config_FinishRequest(
    ConfigState_t final_state,
    ProjectError_t error_code,
    const ConfigResponseRecord_t *record
)
{
    ConfigResult_t result = {0};

    // 保存请求基本信息
    result.valid = true;

    result.node_id =
        config_context.request.node_id;

    result.request_sequence =
        config_context.request_sequence;

    result.parameter_id =
        config_context.request.parameter_id;

    result.requested_value =
        config_context.request.value;

    result.retry_count =
        config_context.retry_count;

    result.state = final_state;

    result.error_code = error_code;

    result.complete_time_ms = Platform_GetUptimeMs();

    // 如果存在有效匹配应答，保存节点返回结果
    if (record != NULL)
    {
        result.response_valid = true;

        result.result_code =
            record->response.result_code;

        result.effective_value =
            record->response.effective_period_ms;
    }

    // 更新运行上下文
    config_context.state = final_state;

    config_context.busy = false;

    config_context.last_result = result;

    // 失败即结束本轮，不能用新序号绕过重试上限。
    if (recovery_query != 0U && result.parameter_id == recovery_query)
    {
        if (final_state != CONFIG_STATE_SUCCESS ||
            recovery_query == CAN_CONFIG_QUERY_ENABLED)
        {
            recovery_query = 0U;
        }
        else
        {
            recovery_query++;
        }
    }

    // 同时发布结果并释放请求入口
    if (xSemaphoreTake(config_mutex, portMAX_DELAY)
        == pdTRUE)
    {
        config_snapshot = config_context;

        request_reserved = false;

        xSemaphoreGive(config_mutex);
    }

    // 在互斥锁外输出日志
    if (result.response_valid)
    {
        Config_Log(
            "%s Node=%u Seq=%u Param=0x%02X"
            " Result=0x%02X Effective=%u Retry=%u",
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.request_sequence,
            (unsigned int)result.parameter_id,
            (unsigned int)result.result_code,
            (unsigned int)result.effective_value,
            (unsigned int)result.retry_count
        );
    }
    else
    {
        Config_Log(
            "%s Node=%u Seq=%u Param=0x%02X"
            " Error=%d Retry=%u",
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.request_sequence,
            (unsigned int)result.parameter_id,
            (int)result.error_code,
            (unsigned int)result.retry_count
        );
    }
}

//配置请求发送
static void Config_SendCurrentRequest(void)
{
    // 保存本次提交时间
    tx_wait_start_ms = Platform_GetUptimeMs();

    // 进入等待发送结果状态
    config_context.state = CONFIG_STATE_WAIT_TX;

    Config_PublishSnapshot();

    // 提交已经编码完成的请求帧
    ProjectError_t ret = Service_CAN_PushTx(
        &current_request_frame
    );

    // TX 环形缓冲区提交失败
    if (ret != PROJECT_OK)
    {
        Config_Log(
            "TX enqueue failed Seq=%u Error=%d",
            (unsigned int)config_context.request_sequence,
            (int)ret
        );

        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            ret,
            NULL
        );

        return;
    }

    Config_Log(
        "Submit Node=%u Seq=%u Param=0x%02X"
        " Value=%u Retry=%u",
        (unsigned int)config_context.request.node_id,
        (unsigned int)config_context.request_sequence,
        (unsigned int)config_context.request.parameter_id,
        (unsigned int)config_context.request.value,
        (unsigned int)config_context.retry_count
    );
}


//新请求处理
static void Config_StartRequest(const ConfigRequest_t *request)
{
    CanConfigRequest_t protocol_request = {0};

    // 1. 保存当前请求内容
    config_context.request = *request;

    config_context.busy = true;

    config_context.state = CONFIG_STATE_WAIT_TX;

    // 2. 分配 16 位请求序号
    config_context.request_sequence =
        next_request_sequence;

    // uint16_t 自然回绕
    next_request_sequence++;

    // 3. 清除本次请求的重试记录
    config_context.retry_count = 0U;

    // 4. 保存首次提交时间
    config_context.submit_time_ms =
        Platform_GetUptimeMs();

    config_context.last_tx_time_ms = 0U;

    // 5. 构造公共协议请求结构
    protocol_request.request_sequence =
        config_context.request_sequence;

    protocol_request.parameter_id =
        request->parameter_id;

    protocol_request.period_ms =
        request->value;

    // 6. 编码配置请求
    ProjectError_t ret =
        can_protocol_encode_config_request(
            &protocol_request,
            &current_request_frame
        );

    if (ret != PROJECT_OK)
    {
        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            ret,
            NULL
        );

        return;
    }

    // 7. 发送首次请求
    Config_SendCurrentRequest();

}

//发送结果处理
static void Config_HandleTxResult(const ConfigTxResult_t *result)
{
    // 当前没有等待发送结果的请求
    if (config_context.state != CONFIG_STATE_WAIT_TX)
    {
        CONFIG_DEBUG_LOG(
            "Unexpected TX result Seq=%u",
            (unsigned int)result->request_sequence
        );

        return;
    }
    // 校验节点号、请求序号及参数编号
    if (result->node_id !=
            config_context.request.node_id ||
        result->request_sequence !=
            config_context.request_sequence ||
        result->parameter_id !=
            config_context.request.parameter_id)
    {
        CONFIG_DEBUG_LOG(
            "TX result mismatch Seq=%u",
            (unsigned int)result->request_sequence
        );

        return;
    }

    // 拒绝早于本轮提交时间的旧发送反馈
    if (result->tx_time_ms < tx_wait_start_ms)
    {
        return;
    }
    // 发送接口提交失败
    if (result->result != PROJECT_OK)
    {
        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            result->result,
            NULL
        );

        return;
    }

    // 保存发送接口提交成功时间
    config_context.last_tx_time_ms =
        result->tx_time_ms;

    // 进入等待应答状态
    config_context.state =
        CONFIG_STATE_WAIT_RESPONSE;

    Config_PublishSnapshot();

    Config_Log(
        "TX accepted Seq=%u Retry=%u",
        (unsigned int)config_context.request_sequence,
        (unsigned int)config_context.retry_count
    );
}

//历史应答判断
static bool Config_IsLastResultResponse(const ConfigResponseRecord_t *record)
{
    const ConfigResult_t *last =
        &config_context.last_result;

    if (!last->valid)
    {
        return false;
    }

    return record->node_id == last->node_id &&
           record->response.request_sequence ==
               last->request_sequence &&
           record->response.parameter_id ==
               last->parameter_id;
}

//处理重复或迟到应答
static void Config_LogIgnoredResponse(const ConfigResponseRecord_t *record)
{
    if (Config_IsLastResultResponse(record))
    {
        if (config_context.last_result.response_valid)
        {
            CONFIG_DEBUG_LOG(
                "Duplicate response Seq=%u",
                (unsigned int)
                    record->response.request_sequence
            );
        }
        else
        {
            CONFIG_DEBUG_LOG(
                "Late response Seq=%u",
                (unsigned int)
                    record->response.request_sequence
            );
        }
    }
    else
    {
        CONFIG_DEBUG_LOG(
            "Unmatched response Seq=%u",
            (unsigned int)
                record->response.request_sequence
        );
    }
}


// 查询的请求值固定为零，应答按参数范围校验。
static bool Config_IsValidEffectiveValue(const CanConfigResponse_t *response)
{
    uint16_t value = response->effective_period_ms;
    switch (response->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
            return value >= 1U && value <= 1000U;
        case CAN_CONFIG_QUERY_REPORT_PERIOD:
            return value >= 1U && value <= 10000U;
        case CAN_CONFIG_QUERY_SOURCE:
            return value <= 4U;
        case CAN_CONFIG_QUERY_ENABLED:
            return value <= 1U;
        default:
            return value == config_context.request.value;
    }
}

//配置应答处理
static void Config_HandleResponse(const ConfigResponseRecord_t *record)
{
     const CanConfigResponse_t *response =
        &record->response;

    // 1. 当前没有等待应答的请求
    if (config_context.state !=
        CONFIG_STATE_WAIT_RESPONSE)
    {
        Config_LogIgnoredResponse(record);

        return;
    }

    // 2. 匹配节点号
    if (record->node_id !=
        config_context.request.node_id)
    {
        CONFIG_DEBUG_LOG(
            "Node mismatch Expected=%u Received=%u",
            (unsigned int)config_context.request.node_id,
            (unsigned int)record->node_id
        );

        return;
    }

    // 3. 匹配请求序号
    if (response->request_sequence !=
        config_context.request_sequence)
    {
        Config_LogIgnoredResponse(record);

        return;
    }

    // 4. 匹配参数编号
    if (response->parameter_id !=
        config_context.request.parameter_id)
    {
        CONFIG_DEBUG_LOG(
            "Parameter mismatch Expected=0x%02X"
            " Received=0x%02X",
            (unsigned int)
                config_context.request.parameter_id,
            (unsigned int)
                response->parameter_id
        );

        return;
    }

    // 5. 拒绝早于本轮发送时间的应答
    if (record->rx_time_ms <
        config_context.last_tx_time_ms)
    {
        CONFIG_DEBUG_LOG(
            "Old response Seq=%u",
            (unsigned int)response->request_sequence
        );

        return;
    }

    // 6. 判断应答是否超出有效等待窗口
    uint64_t elapsed_ms =
        record->rx_time_ms -
        config_context.last_tx_time_ms;

    if (elapsed_ms >= CONFIG_RESPONSE_TIMEOUT_MS)
    {
        CONFIG_DEBUG_LOG(
            "Late response Seq=%u Age=%" PRIu64 "ms",
            (unsigned int)response->request_sequence,
            elapsed_ms
        );

        return;
    }

    // 7. 检查节点返回的协议结果码
    switch (response->result_code)
    {
        case CAN_CONFIG_RESULT_OK:

            if (!Config_IsValidEffectiveValue(response))
            {
                Config_Log(
                    "Invalid effective value"
                    " Seq=%u Param=0x%02X Received=%u",
                    (unsigned int)
                        response->request_sequence,
                    (unsigned int)
                        config_context.request.parameter_id,
                    (unsigned int)
                        response->effective_period_ms
                );

                return;
            }

            // 更新已确认配置
            Config_UpdateConfirmed(response);

            // 结束本次请求
            Config_FinishRequest(
                CONFIG_STATE_SUCCESS,
                PROJECT_OK,
                record
            );

            break;

        case CAN_CONFIG_RESULT_UNKNOWN_PARAM:

            // 未知参数应答的生效值应为 0
            if (response->effective_period_ms != 0U)
            {
                CONFIG_DEBUG_LOG(
                    "Invalid unknown-param response"
                );

                return;
            }

            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_OK,
                record
            );

            break;

        case CAN_CONFIG_RESULT_UNAVAILABLE:
        case CAN_CONFIG_RESULT_PERIOD_RANGE:

            // 明确拒绝配置，不进行超时重试
            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_OK,
                record
            );

            break;

        default:

            // 未定义结果码不能完成当前请求
            Config_Log(
                "Invalid result code Seq=%u Code=0x%02X",
                (unsigned int)
                    response->request_sequence,
                (unsigned int)
                    response->result_code
            );

            break;
    }
}

//超时与重试处理
static void Config_CheckTimeout(uint64_t now_ms)
{
    // 当前没有在途请求
    if (!config_context.busy)
    {
        return;
    }
    // 1. 等待 CAN 发送结果超时
    if (config_context.state == CONFIG_STATE_WAIT_TX)
    {
        if (now_ms >= tx_wait_start_ms &&
            now_ms - tx_wait_start_ms >=
                CONFIG_TX_WAIT_TIMEOUT_MS)
        {
            Config_Log(
                "TX feedback timeout Seq=%u",
                (unsigned int)
                    config_context.request_sequence
            );

            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_ERR_TIMEOUT,
                NULL
            );
        }

        return;
    }

    // 2. 当前未处于等待应答状态
    if (config_context.state !=
        CONFIG_STATE_WAIT_RESPONSE)
    {
        return;
    }

    // 3. 防止时间差下溢
    if (now_ms < config_context.last_tx_time_ms)
    {
        return;
    }

    uint64_t elapsed_ms =
        now_ms - config_context.last_tx_time_ms;

    // 4. 尚未达到应答超时时间
    if (elapsed_ms < CONFIG_RESPONSE_TIMEOUT_MS)
    {
        return;
    }

    // 5. 尚未耗尽重试次数
    if (config_context.retry_count <
        CONFIG_MAX_RETRY_COUNT)
    {
        config_context.retry_count++;

        Config_Log(
            "Response timeout Seq=%u Retry=%u/%u",
            (unsigned int)
                config_context.request_sequence,
            (unsigned int)
                config_context.retry_count,
            (unsigned int)
                CONFIG_MAX_RETRY_COUNT
        );

        // 复用原始请求帧，保持请求序号不变
        Config_SendCurrentRequest();

        return;
    }

    // 6. 重试次数已经耗尽
    Config_FinishRequest(
        CONFIG_STATE_TIMEOUT,
        PROJECT_ERR_TIMEOUT,
        NULL
    );
}

//配置服务任务
static void ConfigTask(void *arg)
{
    ConfigRequest_t request = {0};

    ConfigTxResult_t tx_result = {0};

    ConfigResponseRecord_t response_record = {0};

    (void)arg;

    TickType_t wait_ticks =
        pdMS_TO_TICKS(CONFIG_CHECK_PERIOD_MS);

    if (wait_ticks == 0U)
    {
        wait_ticks = 1U;
    }

    Platform_LogCurrentTaskInfo();

#if DAY09_CONFIG_TEST
    const ConfigRequest_t test_request = {
        .node_id = CAN_ID_F103_NODE,
        .parameter_id = CAN_CONFIG_PARAM_REPORT_PERIOD,
        .value = 10U
    };
    uint64_t next_test_ms = Platform_GetUptimeMs() + CONFIG_TEST_START_DELAY_MS;
    Config_Log("DAY09_CONFIG_TEST enabled: report=10ms interval=6000ms");
#endif

    for(;;)
    {
        // 1. 处理节点离线事件
        if (Config_HasInvalidateEvent())
        {
            Config_InvalidateConfirmed();

            // 离线时原有在途配置失去确认基础
            if (config_context.busy)
            {
                Config_FinishRequest(
                    CONFIG_STATE_FAILED,
                    PROJECT_ERR_UNAVAILABLE,
                    NULL
                );
            }
            recovery_query = CAN_CONFIG_QUERY_SAMPLE_PERIOD;
        }
        // 2. 处理 CAN 发送结果
        while (xQueueReceive(
                   tx_result_queue,
                   &tx_result,
                   0U
               ) == pdPASS)
        {
            Config_HandleTxResult(&tx_result);
        }
        // 3. 优先处理已收到的配置应答
        // WAIT_TX 期间暂时保留应答，等待发送反馈
        if (config_context.state != CONFIG_STATE_WAIT_TX)
        {
            for (uint32_t i = 0U;
                 i < CONFIG_RESPONSE_QUEUE_SIZE;
                 i++)
            {
                if (xQueueReceive(
                        response_queue,
                        &response_record,
                        0U
                    ) != pdPASS)
                {
                    break;
                }

                Config_HandleResponse(&response_record);
            }
        }
        // 4. 检查发送超时及应答超时
        uint64_t now_ms = Platform_GetUptimeMs();

        Config_CheckTimeout(now_ms);

        // 心跳恢复后逐项确认，沿用正式请求的互斥、匹配与超时机制。
        NodeSnapshot_t node = {0};
        bool need_snapshot = recovery_query != 0U && !config_context.busy;
#if DAY09_CONFIG_TEST
        need_snapshot = need_snapshot || now_ms >= next_test_ms;
#endif
        if (need_snapshot && Service_Node_GetSnapshot(&node) == PROJECT_OK &&
            node.state == NODE_STATE_RECOVERING && recovery_query != 0U &&
            !config_context.busy)
        {
            const ConfigRequest_t query = {
                .node_id = CAN_ID_F103_NODE,
                .parameter_id = recovery_query,
                .value = 0U
            };
            (void)Service_Config_Submit(&query);
        }

#if DAY09_CONFIG_TEST
        // 无有效心跳或正在恢复时，不发送周期测试请求。
        if (now_ms >= next_test_ms &&
            (node.state == NODE_STATE_ONLINE || node.state == NODE_STATE_STALE))
        {
            next_test_ms = now_ms + CONFIG_TEST_INTERVAL_MS;
            ProjectError_t ret = Service_Config_Submit(&test_request);
            if (ret != PROJECT_OK)
            {
                Config_Log("Day09 request skipped Error=%d", (int)ret);
            }
        }
#endif

        // 5. 当前没有正在处理的请求
        if (!config_context.busy)
        {
            if (xQueueReceive(
                    request_queue,
                    &request,
                    0U
                ) == pdPASS)
            {
                Config_StartRequest(&request);
            }
        }

        // 6. 等待事件通知或周期检查
        ulTaskNotifyTake(
            pdTRUE,
            wait_ticks
        );
    }
}

//初始化失败资源释放
static void Config_ReleaseResources(void)
{
    if (request_queue != NULL)
    {
        vQueueDelete(request_queue);

        request_queue = NULL;
    }

    if (response_queue != NULL)
    {
        vQueueDelete(response_queue);

        response_queue = NULL;
    }

    if (tx_result_queue != NULL)
    {
        vQueueDelete(tx_result_queue);

        tx_result_queue = NULL;
    }

    if (config_mutex != NULL)
    {
        vSemaphoreDelete(config_mutex);

        config_mutex = NULL;
    }

    config_task_handle = NULL;
}

//配置服务启动
ProjectError_t Service_Config_Start(void)
{
    // 1. 防止重复启动
    if (config_task_handle != NULL ||
        Config_IsReady())
    {
        return PROJECT_ERR_BUSY;
    }

    // 2. 初始化运行上下文
    config_context = (ConfigSnapshot_t){0};

    config_context.state = CONFIG_STATE_IDLE;

    config_context.busy = false;

    config_snapshot = config_context;

    // 3. 初始化配置参考值
    confirmed_config = (ConfigConfirmed_t){0};

    confirmed_config.sample_period_ms =
        NODE_DEFAULT_SAMPLE_PERIOD_MS;

    confirmed_config.report_period_ms =
        NODE_DEFAULT_REPORT_PERIOD_MS;

    confirmed_config.sampling_enabled = true;

    // 默认参考值尚未得到节点确认
    confirmed_config.sample_period_confirmed = false;

    confirmed_config.report_period_confirmed = false;

    confirmed_config.data_source_confirmed = false;
    confirmed_config.sampling_enabled_confirmed = false;

    confirmed_config.version = 0U;

    // 4. 初始化请求管理变量
    next_request_sequence =
        CONFIG_INITIAL_SEQUENCE;

    current_request_frame = (CanFrame_t){0};

    tx_wait_start_ms = 0U;

    request_reserved = false;

    recovery_query = 0U;
    invalidate_pending = false;

    // 5. 创建配置服务互斥锁
    config_mutex = xSemaphoreCreateMutex();

    if (config_mutex == NULL)
    {
        goto init_failed;
    }

    // 6. 创建请求队列
    request_queue = xQueueCreate(
        1U,
        sizeof(ConfigRequest_t)
    );

    if (request_queue == NULL)
    {
        goto init_failed;
    }

    // 7. 创建配置应答队列
    response_queue = xQueueCreate(
        CONFIG_RESPONSE_QUEUE_SIZE,
        sizeof(ConfigResponseRecord_t)
    );

    if (response_queue == NULL)
    {
        goto init_failed;
    }

    // 8. 创建发送结果队列
    tx_result_queue = xQueueCreate(
        CONFIG_TX_RESULT_QUEUE_SIZE,
        sizeof(ConfigTxResult_t)
    );

    if (tx_result_queue == NULL)
    {
        goto init_failed;
    }

    // 9. 创建配置服务任务
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        ConfigTask,
        "ConfigTask",
        CONFIG_TASK_STACK_SIZE,
        NULL,
        CONFIG_TASK_PRIORITY,
        &config_task_handle,
        CONFIG_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        goto init_failed;
    }

    // 10. 发布初始化完成状态
    portENTER_CRITICAL(&config_event_lock);

    config_ready = true;

    portEXIT_CRITICAL(&config_event_lock);

    Platform_LogInfo(
        "APP",
        "ConfigTask created"
    );

    return PROJECT_OK;

init_failed:

    Config_ReleaseResources();

    Platform_LogInfo(
        "APP",
        "Config service initialization failed"
    );

    return PROJECT_ERR_UNAVAILABLE;
}
