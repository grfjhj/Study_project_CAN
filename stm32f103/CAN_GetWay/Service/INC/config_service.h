#ifndef CONFIG_SERVICE_H
#define CONFIG_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "can_protocol.h"
#include "error_code.h"
#include "sample.h"

/* 上报周期参数，单位 ms */
enum {
    CONFIG_DEFAULT_REPORT_PERIOD_MS = 10U,
    CONFIG_MIN_REPORT_PERIOD_MS     = 1U,
    CONFIG_MAX_REPORT_PERIOD_MS     = 10000U
};

/* 已经确认生效的配置副本，仅由 CanRxTask 管理 */
typedef struct {
    uint16_t sample_period_ms;    // 采样周期
    uint16_t report_period_ms;    // 上报周期
    uint16_t source;              // 数据源协议编号
    bool enabled;                 // 采集使能
} ConfigServiceState_t;

/* 当前配置请求的后续处理方式 */
typedef enum {
    CONFIG_ACTION_REPLY,          // 已生成应答，直接发送
    CONFIG_ACTION_APPLY_SAMPLE,   // 交给 SampleTask 应用
    CONFIG_ACTION_APPLY_REPORT    // 交给 CanTxTask 应用
} ConfigAction_t;

//初始化配置服务
ProjectError_t config_service_init(void);

//解析并校验配置请求，确定后续处理方式
ProjectError_t config_service_prepare(
    const CanConfigRequest_t *request,
    ConfigAction_t *out_action,
    CanConfigResponse_t *out_response);

//所属任务确认配置执行结果后调用
ProjectError_t config_service_complete(
    const CanConfigRequest_t *request,
    ProjectError_t apply_result,
    uint16_t applied_value,
    CanConfigResponse_t *out_response);

//将数据源协议编号转换为采样驱动内部枚举
ProjectError_t config_service_decode_source(
    uint16_t value,
    SampleSource *out_source);

#endif /* CONFIG_SERVICE_H */