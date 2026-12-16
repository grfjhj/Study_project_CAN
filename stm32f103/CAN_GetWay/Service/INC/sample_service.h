#ifndef SAMPLE_SERVICE_H
#define SAMPLE_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "sample.h"
#include "can_protocol.h"
#include "error_code.h"

/* 采样周期参数，单位 ms */
enum {
    SAMPLE_SERVICE_DEFAULT_PERIOD_MS = 10U,
    SAMPLE_SERVICE_MIN_PERIOD_MS     = 1U,
    SAMPLE_SERVICE_MAX_PERIOD_MS     = 1000U
};

/* 当前实际生效的采样配置 */
typedef struct {
    uint16_t period_ms;      // 采样周期
    SampleSource source;     // 当前数据源
    bool enabled;            // 是否允许采集
} SampleServiceConfig_t;

//初始化采样服务
void sample_service_init(void);
//生成一个完整的采样数据
ProjectError_t sample_service_generate(CanSample_t *out_sample);
//设置采样周期
ProjectError_t sample_service_set_period(uint16_t period_ms);
//设置采样数据源
ProjectError_t sample_service_set_source(SampleSource source);
//设置采集启停状态
ProjectError_t sample_service_set_enabled(uint16_t enabled);
//获取当前实际生效的采样配置副本
ProjectError_t sample_service_get_config(
    SampleServiceConfig_t *out_config);
//判断系统启动后是否已经生成过有效样本
bool sample_service_is_ready(void);

#endif /* SAMPLE_SERVICE_H */