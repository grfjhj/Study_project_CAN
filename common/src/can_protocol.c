#include <stddef.h>

#include "can_id.h"
#include "can_protocol.h"

//大小端读写
static void write_u16_le(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
}

static void write_u32_le(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
    data[2] = (uint8_t)(value >> 16);
    data[3] = (uint8_t)(value >> 24);
}

static uint16_t read_u16_le(const uint8_t *data)
{
    return (uint16_t)((uint32_t)data[0] |
                      ((uint32_t)data[1] << 8));
}

static uint32_t read_u32_le(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

//采样报文
ProjectError_t can_protocol_encode_sample(
    const CanSample_t *sample,
    CanFrame_t *out_frame)
{
    if (sample == NULL || out_frame == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (sample->value > CAN_SAMPLE_VALUE_MAX) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanFrame_t frame={
        .id=CAN_ID_SAMPLE,
        .len=CAN_SAMPLE_DLC
    };
    write_u16_le(&frame.data[0],sample->sequence);
    write_u16_le(&frame.data[2], sample->value);
    write_u32_le(&frame.data[4], sample->uptime_ms);

    *out_frame = frame;
    return PROJECT_OK;
}

ProjectError_t can_protocol_decode_sample(
    const CanFrame_t *frame,
    CanSample_t *out_sample)
{
     if (frame == NULL || out_sample == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (frame->id != CAN_ID_SAMPLE || frame->len != CAN_SAMPLE_DLC) {
        return PROJECT_ERR_INVALID_ARG;
    }

    const uint16_t value = read_u16_le(&frame->data[2]);
    if (value > CAN_SAMPLE_VALUE_MAX) {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_sample = (CanSample_t){
        .sequence = read_u16_le(&frame->data[0]),
        .value = value,
        .uptime_ms = read_u32_le(&frame->data[4])
    };

    return PROJECT_OK;
}


//心跳报文  偏移 0～3 是运行时间，偏移 4 是状态
ProjectError_t can_protocol_encode_heartbeat(
    const CanHeartbeat_t *heartbeat,
    CanFrame_t *out_frame)
{
    if (heartbeat == NULL || out_frame == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanFrame_t frame={
        .id=CAN_ID_HEARTBEAT,
        .len=CAN_HEARTBEAT_DLC
    };

    write_u32_le(&frame.data[0], heartbeat->uptime_ms);
    frame.data[4]=(uint8_t)(heartbeat->status&CAN_HEARTBEAT_STATUS_SAMPLE_READY);

    *out_frame = frame;
    return PROJECT_OK;
}

ProjectError_t can_protocol_decode_heartbeat(
    const CanFrame_t *frame,
    CanHeartbeat_t *out_heartbeat)
{
    if (frame == NULL || out_heartbeat == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (frame->id != CAN_ID_HEARTBEAT || frame->len != CAN_HEARTBEAT_DLC) {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_heartbeat = (CanHeartbeat_t){
        .uptime_ms = read_u32_le(&frame->data[0]),
        .status = (uint8_t)(frame->data[4] & CAN_HEARTBEAT_STATUS_SAMPLE_READY)
    };

    return PROJECT_OK;
}


//配置请求      请求序号占偏移 0～1，参数编号在 2，目标周期占 3～4
ProjectError_t can_protocol_encode_config_request(
    const CanConfigRequest_t *request,
    CanFrame_t *out_frame)
{
    if (request == NULL || out_frame == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanFrame_t frame = {
        .id = CAN_ID_CONFIG_REQUEST,
        .len = CAN_CONFIG_REQUEST_DLC
    };

    write_u16_le(&frame.data[0], request->request_sequence);
    frame.data[2] = request->parameter_id;
    write_u16_le(&frame.data[3], request->period_ms);

    *out_frame = frame;
    return PROJECT_OK;
}

ProjectError_t can_protocol_decode_config_request(
    const CanFrame_t *frame,
    CanConfigRequest_t *out_request)
{
    if (frame == NULL || out_request == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (frame->id != CAN_ID_CONFIG_REQUEST ||
        frame->len != CAN_CONFIG_REQUEST_DLC) {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_request = (CanConfigRequest_t){
        .request_sequence = read_u16_le(&frame->data[0]),
        .parameter_id = frame->data[2],
        .period_ms = read_u16_le(&frame->data[3])
    };

    return PROJECT_OK;
}


//配置应答      应答在偏移 3 放结果码，在 4～5 放实际生效周期
ProjectError_t can_protocol_encode_config_response(
    const CanConfigResponse_t *response,
    CanFrame_t *out_frame)
{
    if (response == NULL || out_frame == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanFrame_t frame = {
        .id = CAN_ID_CONFIG_RESPONSE,
        .len = CAN_CONFIG_RESPONSE_DLC
    };

    write_u16_le(&frame.data[0], response->request_sequence);
    frame.data[2] = response->parameter_id;
    frame.data[3] = response->result_code;
    write_u16_le(&frame.data[4], response->effective_period_ms);

    *out_frame = frame;
    return PROJECT_OK;
}

ProjectError_t can_protocol_decode_config_response(
    const CanFrame_t *frame,
    CanConfigResponse_t *out_response)
{
    if (frame == NULL || out_response == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (frame->id != CAN_ID_CONFIG_RESPONSE ||
        frame->len != CAN_CONFIG_RESPONSE_DLC) {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_response = (CanConfigResponse_t){
        .request_sequence = read_u16_le(&frame->data[0]),
        .parameter_id = frame->data[2],
        .result_code = frame->data[3],
        .effective_period_ms = read_u16_le(&frame->data[4])
    };

    return PROJECT_OK;
}