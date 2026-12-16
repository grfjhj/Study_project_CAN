#include "can_service.h"

#include <stdio.h>

#include "bsp_can.h"
#include "can_id.h"
#include "health_service.h"
#include "platform_log.h"

enum {
    CAN_SERVICE_MAILBOX_TIMEOUT_MS = 2U,
    CAN_SERVICE_SAMPLE_LOG_LIMIT = 10U
};

/* 仅由 CanTxTask 更新 */
static unsigned sample_logged;

//保留原有前十帧采样调试日志
static void log_sample_frame(
    const CanSample_t *sample,
    const CanFrame_t *frame,
    size_t dropped)
{
    char message[104];

    int length = snprintf(
        message,
        sizeof(message),
        "seq=%u t=%lums val=%u id=0x%03X dlc=%u "
        "data=%02X %02X %02X %02X %02X %02X %02X %02X drop=%lu",
        (unsigned)sample->sequence,
        (unsigned long)sample->uptime_ms,
        (unsigned)sample->value,
        (unsigned)frame->id,
        (unsigned)frame->len,
        (unsigned)frame->data[0],
        (unsigned)frame->data[1],
        (unsigned)frame->data[2],
        (unsigned)frame->data[3],
        (unsigned)frame->data[4],
        (unsigned)frame->data[5],
        (unsigned)frame->data[6],
        (unsigned)frame->data[7],
        (unsigned long)dropped);

    if (length > 0 && (size_t)length < sizeof(message)) {
        Platform_LogInfo("CanTx", message);
    }
}

void can_service_init(void)
{
    sample_logged = 0U;
}

ProjectError_t can_service_send_sample(
    const CanSample_t *sample,
    size_t dropped)
{
    if (sample == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanFrame_t frame;

    ProjectError_t result =
        can_protocol_encode_sample(sample, &frame);
    
    if (result == PROJECT_OK) {
        result = BSP_CAN_Send(
            &frame,
            CAN_SERVICE_MAILBOX_TIMEOUT_MS);
    }

    health_service_record_sample_tx(result);

    if (result == PROJECT_OK &&
        sample_logged < CAN_SERVICE_SAMPLE_LOG_LIMIT) {

        log_sample_frame(sample, &frame, dropped);

        ++sample_logged;
    }

    return result;
}

ProjectError_t can_service_send_heartbeat(bool sample_ready)
{
    CanHeartbeat_t heartbeat = {
        .uptime_ms = (uint32_t)Platform_GetUptimeMs(),
        .status = sample_ready
                ? CAN_HEARTBEAT_STATUS_SAMPLE_READY
                : 0U
    };

    CanFrame_t frame;

    ProjectError_t result =
        can_protocol_encode_heartbeat(&heartbeat, &frame);

    if (result == PROJECT_OK) {
        result = BSP_CAN_Send(
            &frame,
            CAN_SERVICE_MAILBOX_TIMEOUT_MS);
    }

    health_service_record_heartbeat_tx(result);

    return result;
}

ProjectError_t can_service_decode_config_request(
    const CanFrame_t *frame,
    CanConfigRequest_t *out_request)
{
    if (frame == NULL || out_request == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (frame->id != CAN_ID_CONFIG_REQUEST) {
        return PROJECT_ERR_INVALID_ARG;
    }

    return can_protocol_decode_config_request(
        frame,
        out_request);
}

ProjectError_t can_service_send_config_response(
    const CanConfigResponse_t *response)
{
    if (response == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanFrame_t frame;

    ProjectError_t result =
        can_protocol_encode_config_response(
            response,
            &frame);

    if (result == PROJECT_OK) {
        result = BSP_CAN_Send(
            &frame,
            CAN_SERVICE_MAILBOX_TIMEOUT_MS);
    }

    health_service_record_response_tx(result);

    return result;
}