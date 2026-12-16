#include "config_service.h"

#include <stddef.h>

#include "sample_service.h"
/* 已经确认生效的配置，仅由 CanRxTask 更新 */
static ConfigServiceState_t config_state;

//将采样驱动内部枚举转换为协议编号
static ProjectError_t encode_source(
    SampleSource source,
    uint16_t *out_value)
{
    if (out_value == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    switch (source)
    {
    case SAMPLE_SOURCE_TRIANGLE:
        *out_value = CAN_CONFIG_SOURCE_TRIANGLE;
        break;

    case SAMPLE_SOURCE_CONSTANT:
        *out_value = CAN_CONFIG_SOURCE_CONSTANT;
        break;

    case SAMPLE_SOURCE_STEP:
        *out_value = CAN_CONFIG_SOURCE_STEP;
        break;

    case SAMPLE_SOURCE_NOISE:
        *out_value = CAN_CONFIG_SOURCE_NOISE;
        break;

    case SAMPLE_SOURCE_ADC:
        *out_value = CAN_CONFIG_SOURCE_ADC;
        break;

    default:
        return PROJECT_ERR_INVALID_ARG;
    }

    return PROJECT_OK;
}

//根据基础参数编号读取已经确认的生效值
static bool get_effective_value(
    uint8_t parameter_id,
    uint16_t *out_value)
{
    switch (parameter_id)
    {
    case CAN_CONFIG_PARAM_SAMPLE_PERIOD:
        *out_value = config_state.sample_period_ms;
        return true;

    case CAN_CONFIG_PARAM_REPORT_PERIOD:
        *out_value = config_state.report_period_ms;
        return true;

    case CAN_CONFIG_PARAM_SOURCE:
        *out_value = config_state.source;
        return true;

    case CAN_CONFIG_PARAM_ENABLED:
        *out_value = config_state.enabled ? 1U : 0U;
        return true;

    default:
        return false;
    }
}

//校验设置参数 返回 CAN 配置协议结果码
static uint8_t validate_setting(
    uint8_t parameter_id,
    uint16_t value)
{
    switch (parameter_id)
    {
    case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

        if (value < SAMPLE_SERVICE_MIN_PERIOD_MS ||
            value > SAMPLE_SERVICE_MAX_PERIOD_MS) {
            return CAN_CONFIG_RESULT_VALUE_RANGE;
        }

        return CAN_CONFIG_RESULT_OK;

    case CAN_CONFIG_PARAM_REPORT_PERIOD:

        if (value < CONFIG_MIN_REPORT_PERIOD_MS ||
            value > CONFIG_MAX_REPORT_PERIOD_MS) {
            return CAN_CONFIG_RESULT_VALUE_RANGE;
        }

        return CAN_CONFIG_RESULT_OK;

    case CAN_CONFIG_PARAM_SOURCE:

        if (value > CAN_CONFIG_SOURCE_ADC) {
            return CAN_CONFIG_RESULT_VALUE_RANGE;
        }

        /* ADC 编号合法，但当前硬件采样尚未接入 */
        if (value == CAN_CONFIG_SOURCE_ADC) {
            return CAN_CONFIG_RESULT_UNAVAILABLE;
        }

        return CAN_CONFIG_RESULT_OK;

    case CAN_CONFIG_PARAM_ENABLED:

        if (value > 1U) {
            return CAN_CONFIG_RESULT_VALUE_RANGE;
        }

        return CAN_CONFIG_RESULT_OK;

    default:
        return CAN_CONFIG_RESULT_UNKNOWN_PARAM;
    }
}

//更新已经确认生效的配置副本 仅在所属任务成功应用配置后调用
static void update_effective_value(
    uint8_t parameter_id,
    uint16_t value)
{
    switch (parameter_id)
    {
    case CAN_CONFIG_PARAM_SAMPLE_PERIOD:
        config_state.sample_period_ms = value;
        break;

    case CAN_CONFIG_PARAM_REPORT_PERIOD:
        config_state.report_period_ms = value;
        break;

    case CAN_CONFIG_PARAM_SOURCE:
        config_state.source = value;
        break;

    case CAN_CONFIG_PARAM_ENABLED:
        config_state.enabled = (value != 0U);
        break;

    default:
        break;
    }
}

ProjectError_t config_service_init(void)
{
    SampleServiceConfig_t sample_config;

    ProjectError_t result =
        sample_service_get_config(&sample_config);

    if (result != PROJECT_OK) {
        return result;
    }

    uint16_t source_value;

    result = encode_source(
        sample_config.source,
        &source_value);

    if (result != PROJECT_OK) {
        return result;
    }
    config_state = (ConfigServiceState_t){
        .sample_period_ms = sample_config.period_ms,
        .report_period_ms = CONFIG_DEFAULT_REPORT_PERIOD_MS,
        .source = source_value,
        .enabled = sample_config.enabled
    };

    return PROJECT_OK;
}

ProjectError_t config_service_decode_source(
    uint16_t value,
    SampleSource *out_source)
{
    if (out_source == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    switch (value)
    {
    case CAN_CONFIG_SOURCE_TRIANGLE:
        *out_source = SAMPLE_SOURCE_TRIANGLE;
        break;

    case CAN_CONFIG_SOURCE_CONSTANT:
        *out_source = SAMPLE_SOURCE_CONSTANT;
        break;

    case CAN_CONFIG_SOURCE_STEP:
        *out_source = SAMPLE_SOURCE_STEP;
        break;

    case CAN_CONFIG_SOURCE_NOISE:
        *out_source = SAMPLE_SOURCE_NOISE;
        break;

    case CAN_CONFIG_SOURCE_ADC:
        *out_source = SAMPLE_SOURCE_ADC;
        break;

    default:
        return PROJECT_ERR_INVALID_ARG;
    }

    return PROJECT_OK;
}

ProjectError_t config_service_prepare(
    const CanConfigRequest_t *request,
    ConfigAction_t *out_action,
    CanConfigResponse_t *out_response)
{
    if (request == NULL ||
        out_action == NULL ||
        out_response == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 提取操作类型和基础参数编号 */
    uint8_t parameter_id =
        request->parameter_id & CAN_CONFIG_PARAM_MASK;

    bool is_query =
        (request->parameter_id & CAN_CONFIG_QUERY_FLAG) != 0U;

    uint16_t value = request->period_ms;

    /* 默认直接应答，原样保留请求序号和完整操作字节 */
    *out_action = CONFIG_ACTION_REPLY;

    *out_response = (CanConfigResponse_t){
        .request_sequence = request->request_sequence,
        .parameter_id = request->parameter_id,
        .result_code = CAN_CONFIG_RESULT_UNKNOWN_PARAM,
        .effective_period_ms = 0U
    };

    uint16_t effective_value;

    /* 优先检查参数编号 */
    if (!get_effective_value(parameter_id, &effective_value)) {
        return PROJECT_OK;
    }

    /* 已知参数发生错误时，默认返回原生效值 */
    out_response->effective_period_ms = effective_value;

    /* 查询操作不改变任何配置 */
    if (is_query)
    {
        if (value != 0U) {
            out_response->result_code =
                CAN_CONFIG_RESULT_VALUE_RANGE;
        }
        else {
            out_response->result_code =
                CAN_CONFIG_RESULT_OK;
        }

        return PROJECT_OK;
    }

    /* 校验设置参数 */
    uint8_t result_code =
        validate_setting(parameter_id, value);

    if (result_code != CAN_CONFIG_RESULT_OK) {
        out_response->result_code = result_code;
        return PROJECT_OK;
    }

    /*
     * 设置值与当前生效值相同。
     * 直接返回成功，避免重新初始化采样源或重置周期。
     */
    if (value == effective_value) {
        out_response->result_code = CAN_CONFIG_RESULT_OK;
        return PROJECT_OK;
    }

    /*
     * 新配置需要交给所属任务应用。
     * 此时不能发送应答，也不能更新生效配置副本。
     */
    if (parameter_id == CAN_CONFIG_PARAM_REPORT_PERIOD) {
        *out_action = CONFIG_ACTION_APPLY_REPORT;
    }
    else {
        *out_action = CONFIG_ACTION_APPLY_SAMPLE;
    }

    return PROJECT_OK;
}

ProjectError_t config_service_complete(
    const CanConfigRequest_t *request,
    ProjectError_t apply_result,
    uint16_t applied_value,
    CanConfigResponse_t *out_response)
{
    if (request == NULL || out_response == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 查询操作不需要进入配置应用完成阶段 */
    if ((request->parameter_id & CAN_CONFIG_QUERY_FLAG) != 0U) {
        return PROJECT_ERR_INVALID_ARG;
    }

    uint8_t parameter_id =
        request->parameter_id & CAN_CONFIG_PARAM_MASK;

    uint16_t effective_value;

    if (!get_effective_value(parameter_id, &effective_value)) {
        return PROJECT_ERR_INVALID_ARG;
    }

    //complete 只接受已经通过 prepare 校验的设置请求  防止错误调用导致非法参数写入配置副本
    if (validate_setting(parameter_id, request->period_ms)
        != CAN_CONFIG_RESULT_OK) {
        return PROJECT_ERR_INVALID_ARG;
    }

    CanConfigResponse_t response = {
        .request_sequence = request->request_sequence,
        .parameter_id = request->parameter_id,
        .result_code = CAN_CONFIG_RESULT_OK,
        .effective_period_ms = effective_value
    };
    switch (apply_result)
    {
    case PROJECT_OK:

        /*
         * 当前协议要求设置成功时，
         * 实际生效值必须与请求目标值完全一致。
         */
        if (applied_value != request->period_ms) {
            return PROJECT_ERR_UNAVAILABLE;
        }

        update_effective_value(
            parameter_id,
            applied_value);

        response.result_code = CAN_CONFIG_RESULT_OK;
        response.effective_period_ms = applied_value;

        break;

    case PROJECT_ERR_INVALID_ARG:

        response.result_code =
            CAN_CONFIG_RESULT_VALUE_RANGE;

        break;

    case PROJECT_ERR_UNAVAILABLE:

        response.result_code =
            CAN_CONFIG_RESULT_UNAVAILABLE;

        break;

    default:

        /*
         * 超时、忙碌等内部异常没有对应的协议结果码。
         * 将错误返回调用方，不生成虚假的成功应答。
         */
        return apply_result;
    }

    *out_response = response;

    return PROJECT_OK;
}