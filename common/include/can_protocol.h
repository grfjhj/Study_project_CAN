#ifndef CAN_PROTOCOL_H
#define CAN_PROTOCOL_H

#include <stdint.h>

#include "can_frame.h"
#include "error_code.h"

#define CAN_SAMPLE_DLC          8U  //采样序号 2 + 采样值 2 + 运行时间 4
#define CAN_HEARTBEAT_DLC       5U  //运行时间 4 + 节点状态 1
#define CAN_CONFIG_REQUEST_DLC  5U  //请求序号 2 + 参数编号 1 + 目标周期 2
#define CAN_CONFIG_RESPONSE_DLC 6U  //请求序号 2 + 参数编号 1 + 结果码 1 + 生效周期

#define CAN_SAMPLE_VALUE_MAX             4095U
#define CAN_HEARTBEAT_STATUS_SAMPLE_READY 0x01U //心跳状态的位 0 掩码。位 0 为 1 表示 F103 已生成首个有效样本

//配置报文的 parameter_id 字段，用于指明要设置哪个参数
#define CAN_CONFIG_PARAM_SAMPLE_PERIOD 0x01U    //采样周期，允许 1～1000 ms
#define CAN_CONFIG_PARAM_REPORT_PERIOD 0x02U    //上报周期，允许 1～10000 ms

#define CAN_CONFIG_QUERY_SAMPLE_PERIOD 0x81U
#define CAN_CONFIG_QUERY_REPORT_PERIOD 0x82U
#define CAN_CONFIG_QUERY_SOURCE        0x83U
#define CAN_CONFIG_QUERY_ENABLED       0x84U
#define CAN_CONFIG_RESULT_UNAVAILABLE  0x03U

//配置应答的 result_code 字段，用于指明配置设置的结果
#define CAN_CONFIG_RESULT_OK              0x00U //设置成功，应答携带新生效周期
#define CAN_CONFIG_RESULT_UNKNOWN_PARAM   0x01U //参数编号未知，应答中的生效周期填 0
#define CAN_CONFIG_RESULT_PERIOD_RANGE    0x02U //目标周期越界，应答携带原生效周期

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
    uint16_t request_sequence; /* [0..1] 网关分配的请求序号 */
    uint8_t parameter_id;      /* [2] 参数编号 */
    uint16_t period_ms;        /* [3..4] 设置值或查询占位值 0 */
} CanConfigRequest_t;

typedef struct {
    uint16_t request_sequence;    /* [0..1] 原样回送请求序号 */
    uint8_t parameter_id;         /* [2] 原样回送参数编号 */
    uint8_t result_code;          /* [3] 配置处理结果 */
    uint16_t effective_period_ms; /* [4..5] 实际生效值，周期单位 ms */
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