#ifndef SERVICE_CONFIG_H
#define SERVICE_CONFIG_H

#include "error_code.h"
#include "can_id.h"
#include "can_protocol.h"

#include <stdint.h>
#include <stdbool.h>

/* ==================== 配置服务参数 ==================== */

// 单次配置应答超时时间
#define CONFIG_RESPONSE_TIMEOUT_MS      1000U

// 最大重试次数，不包含首次发送
#define CONFIG_MAX_RETRY_COUNT          3U

// 初始请求序号
#define CONFIG_INITIAL_SEQUENCE         1U

// 配置任务检查周期
#define CONFIG_CHECK_PERIOD_MS          10U

typedef enum
{
    CONFIG_STATE_IDLE = 0,          // 空闲，等待新请求

    CONFIG_STATE_WAIT_TX,           // 等待发送处理结果

    CONFIG_STATE_WAIT_RESPONSE,     // 等待配置应答

    CONFIG_STATE_SUCCESS,           // 配置成功

    CONFIG_STATE_FAILED,            // 配置失败

    CONFIG_STATE_TIMEOUT            // 重试耗尽，最终超时

} ConfigState_t;

typedef enum
{
    CONFIG_SOURCE_LEGACY = 0,    // 现有调用入口，包括历史测试
    CONFIG_SOURCE_TOUCH,
    CONFIG_SOURCE_HOST,         // 后续上位机共用
    CONFIG_SOURCE_NODE_RECOVERY,
    CONFIG_SOURCE_NVS_RESTORE
} ConfigSource_t;

typedef struct
{
    uint8_t node_id;                // 目标节点号

    uint8_t parameter_id;           // 配置参数编号

    uint16_t value;                 // 目标参数值

     // 由配置服务填写，调用方只需填写节点、参数和目标值。
    ConfigSource_t source;
    uint32_t request_id;

} ConfigRequest_t;

typedef struct
{
    uint8_t node_id;                // 应答节点号

    CanConfigResponse_t response;   // 公共协议层解析后的应答

    uint64_t rx_time_ms;            // S3 本地接收时间

} ConfigResponseRecord_t;


typedef struct
{
    uint8_t node_id;                // 目标节点号

    uint16_t request_sequence;      // 请求序号

    uint8_t parameter_id;           // 配置参数编号

    ProjectError_t result;          // BSP_CAN_Send 返回结果

    uint64_t tx_time_ms;            // 发送接口处理完成时间

} ConfigTxResult_t;


typedef struct
{
    bool valid;                     // 是否存在已完成请求

    ConfigSource_t source;
    uint32_t request_id;        // S3 本地请求 ID

    uint8_t node_id;                // 目标节点号

    bool request_sequence_assigned; // 发送前拒绝时为 false
    uint16_t request_sequence;      // 请求序号

    uint8_t parameter_id;           // 配置参数编号

    uint16_t requested_value;       // 请求设置的目标值

    uint16_t effective_value;       // 节点返回的实际生效值

    bool response_valid;            // 是否收到有效匹配应答

    uint8_t result_code;            // 节点返回的协议结果码

    ProjectError_t error_code;      // 本地处理结果

    ConfigState_t state;            // 最终状态

    uint8_t retry_count;            // 本次请求实际重试次数

    uint64_t complete_time_ms;      // 请求结束时间

} ConfigResult_t;

//已确认节点配置
typedef struct
{
    // 当前生效采样周期
    uint16_t sample_period_ms;

    // 当前生效上报周期
    uint16_t report_period_ms;

    uint8_t data_source;           // 当前数据源，协议编码 0～4
    bool data_source_confirmed;

    // 当前采集使能状态
    bool sampling_enabled;

    // 采样周期是否已经确认
    bool sample_period_confirmed;

    // 上报周期是否已经确认
    bool report_period_confirmed;

    // 采集使能状态是否已经确认
    bool sampling_enabled_confirmed;

    // 配置更新版本号
    uint32_t version;

} ConfigConfirmed_t;

//配置服务运行快照
typedef struct
{
    // 当前配置服务状态
    ConfigState_t state;

    // 是否存在正在处理的请求
    bool busy;

    // 当前请求内容
    ConfigRequest_t request;

    // 当前请求序号
    bool request_sequence_assigned;
    uint16_t request_sequence;

    // 当前请求重试次数
    uint8_t retry_count;

    // 当前请求首次提交时间
    uint64_t submit_time_ms;

    // 最近一次发送接口提交成功时间
    uint64_t last_tx_time_ms;

    // 最近一次已完成请求的结果
    ConfigResult_t last_result;

    // 各调用方保留自己的最近一次结果，内部恢复请求不会覆盖这些字段。
    ConfigResult_t last_touch_result;
    ConfigResult_t last_host_result;

} ConfigSnapshot_t;


ProjectError_t Service_Config_Start(void);

//配置请求提交
ProjectError_t Service_Config_Submit(const ConfigRequest_t *request);

// 每个调用方同一时间跟踪一笔请求。提交成功时返回非零请求 ID。
ProjectError_t Service_Config_SubmitTracked(
    const ConfigRequest_t *request,
    ConfigSource_t source,
    uint32_t *out_request_id
);

//配置应答处理
ProjectError_t Service_Config_OnResponse(const ConfigResponseRecord_t *record);

//CAN 发送结果处理
ProjectError_t Service_Config_OnTxResult(const ConfigTxResult_t *result);

// 获取配置服务运行快照副本
ProjectError_t Service_Config_GetSnapshot(ConfigSnapshot_t *out_snapshot);

// 获取已经确认的节点配置副本
ProjectError_t Service_Config_GetConfirmed(ConfigConfirmed_t *out_confirmed);

// 将配置服务状态转换为可读字符串
const char *Service_Config_StateToString(ConfigState_t state);

// 节点离线时使原有配置确认状态失效
void Service_Config_OnNodeOffline(void);
#endif /* SERVICE_CONFIG_H */
