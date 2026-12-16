#ifndef CAN_SERVICE_H
#define CAN_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_protocol.h"
#include "can_frame.h"
#include "error_code.h"

//初始化 CAN 服务内部状态
void can_service_init(void);

//编码并发送采样帧
ProjectError_t can_service_send_sample(
    const CanSample_t *sample,
    size_t dropped);

//编码并发送心跳帧
ProjectError_t can_service_send_heartbeat(bool sample_ready);

//检查并解码配置请求
ProjectError_t can_service_decode_config_request(
    const CanFrame_t *frame,
    CanConfigRequest_t *out_request);

//编码并发送配置应答
ProjectError_t can_service_send_config_response(
    const CanConfigResponse_t *response);

#endif /* CAN_SERVICE_H */