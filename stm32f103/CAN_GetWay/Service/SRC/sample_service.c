#include "sample_service.h"

#include <stddef.h>

#include "platform_log.h"
/* 当前实际生效的采样配置 */
static SampleServiceConfig_t sample_config;

/* 下一次成功生成样本时使用的序号 */
static uint16_t sample_sequence;

/* 系统启动后是否生成过有效样本 */
static bool sample_ready;


void sample_service_init(void)
{
    sample_config.period_ms = SAMPLE_SERVICE_DEFAULT_PERIOD_MS;
    sample_config.source = SAMPLE_SOURCE_CONSTANT;
    sample_config.enabled = true;

    sample_sequence = 0U;
    sample_ready = false;
    sample_init(sample_config.source);
}

ProjectError_t sample_service_generate(CanSample_t *out_sample)
{
    if (out_sample == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 停采期间不读取数据源，也不消耗采样序号 */
    if (!sample_config.enabled) {
        return PROJECT_ERR_NO_DATA;
    }

    uint16_t value;

    if (!sample_read(&value)) {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* 采样值必须符合 CAN 协议规定的 12 位范围 */
    if (value > CAN_SAMPLE_VALUE_MAX) {
        return PROJECT_ERR_UNAVAILABLE;
    }

    CanSample_t sample = {
        .sequence = sample_sequence,
        .value = value,
        .uptime_ms = (uint32_t)Platform_GetUptimeMs()
    };

    *out_sample = sample;

    /* 成功生成样本后递增，按 uint16_t 自然回绕 */
    ++sample_sequence;

    sample_ready = true;

    return PROJECT_OK;
}

ProjectError_t sample_service_set_period(uint16_t period_ms)
{
    if (period_ms < SAMPLE_SERVICE_MIN_PERIOD_MS ||
        period_ms > SAMPLE_SERVICE_MAX_PERIOD_MS) {
        return PROJECT_ERR_INVALID_ARG;
    }

    sample_config.period_ms = period_ms;

    return PROJECT_OK;
}

ProjectError_t sample_service_set_source(SampleSource source)
{
    switch (source)
    {
    case SAMPLE_SOURCE_TRIANGLE:
    case SAMPLE_SOURCE_CONSTANT:
    case SAMPLE_SOURCE_STEP:
    case SAMPLE_SOURCE_NOISE:
        break;

    case SAMPLE_SOURCE_ADC:
        return PROJECT_ERR_UNAVAILABLE;

    default:
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 重复设置相同数据源，不重置采样状态 */
    if (source == sample_config.source) {
        return PROJECT_OK;
    }

    sample_init(source);

    sample_config.source = source;

    return PROJECT_OK;
}

ProjectError_t sample_service_set_enabled(uint16_t enabled)
{
    if (enabled > 1U) {
        return PROJECT_ERR_INVALID_ARG;
    }

    sample_config.enabled = (enabled != 0U);

    return PROJECT_OK;
}

ProjectError_t sample_service_get_config(
    SampleServiceConfig_t *out_config)
{
    if (out_config == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_config = sample_config;

    return PROJECT_OK;
}

bool sample_service_is_ready(void)
{
    return sample_ready;
}