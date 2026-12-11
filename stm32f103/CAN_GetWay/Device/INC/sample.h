#ifndef SAMPLE_H
#define SAMPLE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SAMPLE_SOURCE_TRIANGLE,     //三角波
    SAMPLE_SOURCE_CONSTANT,     //固定值。每次都返回 2048
    SAMPLE_SOURCE_STEP,         //阶跃。前 10 次返回 500，从第 11 次起返回 3500
    SAMPLE_SOURCE_NOISE,        //伪随机噪声。每次读取推进一次随机状态，使用相同种子能重现整个序列。
    SAMPLE_SOURCE_ADC           //真实 ADC 的预留选项。目前读取返回 false，以后在这个分支接入 ADC
} SampleSource;

void sample_init(SampleSource source);
bool sample_read(uint16_t *value);

#endif