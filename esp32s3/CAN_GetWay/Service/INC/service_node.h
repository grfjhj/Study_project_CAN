#ifndef SERVICE_NODE_H
#define SERVICE_NODE_H

#include "error_code.h"
#include "can_protocol.h"

#include <stdint.h>
#include <stdbool.h>

/* ==================== 节点管理参数 ==================== */

// 心跳超时时间
#define NODE_HEARTBEAT_TIMEOUT_MS       3000U

// 默认采样周期
#define NODE_DEFAULT_SAMPLE_PERIOD_MS   10U

// 默认上报周期
#define NODE_DEFAULT_REPORT_PERIOD_MS   10U

// 数据过期倍率
#define NODE_STALE_MULTIPLIER           3U

// 节点状态检查周期
#define NODE_CHECK_PERIOD_MS            1U


typedef enum
{
    NODE_STATE_UNKNOWN = 0,    // 状态未知，等待首次有效心跳

    NODE_STATE_ONLINE,         // 节点在线，数据正常或主动停采

    NODE_STATE_STALE,          // 心跳正常，采样数据过期

    NODE_STATE_OFFLINE,        // 心跳超时，节点离线

    NODE_STATE_RECOVERING      // 通信恢复，等待配置及数据确认

} NodeState_t;


typedef struct
{

    NodeState_t state;  // 当前节点状态
    
    bool heartbeat_valid;   // 是否收到过有效心跳
    
    bool sample_valid;  // 当前阶段是否收到有效新样本
    
    bool data_stale;    // 采样数据是否过期
    
    bool sampling_enabled;  // 当前采集使能状态
    
    bool config_confirmed;  // 当前配置是否已经确认
    
    uint64_t last_heartbeat_ms; // 最近一次有效心跳接收时间
    
    uint64_t last_sample_ms;    // 最近一次有效新样本接收时间
    
    uint16_t sample_period_ms;  // 当前生效采样周期
    
    uint16_t report_period_ms;  // 当前生效上报周期
    
    uint32_t stale_threshold_ms;    // 当前数据过期阈值
} NodeSnapshot_t;

// 初始化节点管理模块
ProjectError_t Service_Node_Init(void);

// 释放节点管理模块资源
// 仅在 DataTask 创建失败且没有消费者时调用
void Service_Node_Deinit(void);

// 已确认节点重启，等待重新核对配置及样本
void Service_Node_OnRestart(uint64_t rx_time_ms);

// 处理有效心跳报文
void Service_Node_OnHeartbeat(const CanHeartbeat_t *heartbeat,uint64_t rx_time_ms);

// 处理有效且非重复的新采样
void Service_Node_OnSample(uint64_t rx_time_ms);

// 逐项应用已确认周期，只有完整配置才能确认采集状态并结束恢复。
ProjectError_t Service_Node_OnConfigConfirmed(
    uint16_t sample_period_ms,
    uint16_t report_period_ms,
    bool sampling_enabled,
    bool complete
);

// 周期执行节点状态检查
void Service_Node_Process(uint64_t now_ms);

// 获取节点状态快照副本
ProjectError_t Service_Node_GetSnapshot(NodeSnapshot_t *out_snapshot);

// 将节点状态转换为可读字符串
const char *Service_Node_StateToString(NodeState_t state);

#endif /* SERVICE_NODE_H */
