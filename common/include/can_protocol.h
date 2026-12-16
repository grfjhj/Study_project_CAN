#ifndef CAN_PROTOCOL_H
#define CAN_PROTOCOL_H

#include <stdint.h>

#include "can_frame.h"
#include "error_code.h"

#define CAN_SAMPLE_DLC          8U  //采样序号 2 + 采样值 2 + 运行时间 4
#define CAN_HEARTBEAT_DLC       5U  //运行时间 4 + 节点状态 1
#define CAN_CONFIG_REQUEST_DLC  5U  //请求序号 2 + 操作及参数编号 1 + 目标参数值 2
#define CAN_CONFIG_RESPONSE_DLC 6U  //请求序号 2 + 操作及参数编号 1 + 结果码 1 + 实际生效值 2

#define CAN_SAMPLE_VALUE_MAX             4095U
#define CAN_HEARTBEAT_STATUS_SAMPLE_READY 0x01U //心跳状态的位 0 掩码。位 0 为 1 表示 F103 已生成首个有效样本

/* 配置请求操作类型 */
#define CAN_CONFIG_QUERY_FLAG          0x80U
#define CAN_CONFIG_PARAM_MASK          0x7FU

/* 配置参数编号，同时作为设置操作编号 */
#define CAN_CONFIG_PARAM_SAMPLE_PERIOD 0x01U    // 采样周期，1～1000 ms
#define CAN_CONFIG_PARAM_REPORT_PERIOD 0x02U    // 上报周期，1～10000 ms
#define CAN_CONFIG_PARAM_SOURCE        0x03U    // 数据源，0～4
#define CAN_CONFIG_PARAM_ENABLED       0x04U    // 采集使能，0 或 1

/* 配置查询操作编号 */
#define CAN_CONFIG_QUERY_SAMPLE_PERIOD 0x81U
#define CAN_CONFIG_QUERY_REPORT_PERIOD 0x82U
#define CAN_CONFIG_QUERY_SOURCE        0x83U
#define CAN_CONFIG_QUERY_ENABLED       0x84U

/* 数据源协议编码 */
#define CAN_CONFIG_SOURCE_TRIANGLE     0x0000U
#define CAN_CONFIG_SOURCE_CONSTANT     0x0001U
#define CAN_CONFIG_SOURCE_STEP         0x0002U
#define CAN_CONFIG_SOURCE_NOISE        0x0003U
#define CAN_CONFIG_SOURCE_ADC          0x0004U

/* 配置应答结果码 */
#define CAN_CONFIG_RESULT_OK            0x00U  // 成功，返回实际生效值
#define CAN_CONFIG_RESULT_UNKNOWN_PARAM 0x01U  // 未知参数，返回0
#define CAN_CONFIG_RESULT_PERIOD_RANGE  0x02U  // 参数越界，返回原生效值
#define CAN_CONFIG_RESULT_UNAVAILABLE   0x03U  // 功能暂不可用，返回原生效值

/* 参数越界的通用名称，兼容已有周期配置代码 */
#define CAN_CONFIG_RESULT_VALUE_RANGE   CAN_CONFIG_RESULT_PERIOD_RANGE

typedef struct{
    uint16_t sequence;   /* [0..1] 采样序号，按 16 位回绕 */
    uint16_t value;      /* [2..3] 12 位 ADC 原始计数，范围 0～4095 */
    uint32_t uptime_ms;  /* [4..7] 生成该样本时的节点运行时间 */
}CanSample_t;

typedef struct {
    uint32_t uptime_ms;  /* [0..3] 节点运行时间 */
    uint8_t status;      /* [4] 位 0 为样本就绪，位 1～7 保留 */
} CanHeartbeat_t;

typedef struct {
    uint16_t request_sequence; /* [0..1] 请求序号 */
    uint8_t parameter_id;      /* [2] 位7为操作标志，位6～0为参数编号 */
    uint16_t period_ms;        /* [3..4] 设置目标值，查询时固定为0 */
} CanConfigRequest_t;

typedef struct {
    uint16_t request_sequence;    /* [0..1] 原样回送请求序号 */
    uint8_t parameter_id;         /* [2] 原样回送操作及参数编号 */
    uint8_t result_code;          /* [3] 配置处理结果 */
    uint16_t effective_period_ms; /* [4..5] 当前实际生效值 */
} CanConfigResponse_t;


ProjectError_t can_protocol_encode_sample(
    const CanSample_t *sample,
    CanFrame_t *out_frame);

ProjectError_t can_protocol_decode_sample(
    const CanFrame_t *frame,
    CanSample_t *out_sample);


ProjectError_t can_protocol_encode_heartbeat(
    const CanHeartbeat_t *heartbeat,
    CanFrame_t *out_frame);

ProjectError_t can_protocol_decode_heartbeat(
    const CanFrame_t *frame,
    CanHeartbeat_t *out_heartbeat);


ProjectError_t can_protocol_encode_config_request(
    const CanConfigRequest_t *request,
    CanFrame_t *out_frame);

ProjectError_t can_protocol_decode_config_request(
    const CanFrame_t *frame,
    CanConfigRequest_t *out_request);


ProjectError_t can_protocol_encode_config_response(
    const CanConfigResponse_t *response,
    CanFrame_t *out_frame);

ProjectError_t can_protocol_decode_config_response(
    const CanFrame_t *frame,
    CanConfigResponse_t *out_response);

#endif /* CAN_PROTOCOL_H */