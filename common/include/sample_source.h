#ifndef SAMPLE_SOURCE_H
#define SAMPLE_SOURCE_H

#include <stdint.h>

#include "error_code.h"

typedef uint16_t SampleValue_t;

//采样源先保存样本，再调用此回调通知上层
typedef void (*SampleReadyCallback_t)(void *callback_ctx);

typedef struct{
    void *ctx;   //具体采样源的状态，由实现方提供

    ProjectError_t (*init)(void *ctx,
                          SampleReadyCallback_t on_ready,
                          void *callback_ctx);

    ProjectError_t (*start)(void *ctx);
    ProjectError_t (*stop)(void *ctx);

    ProjectError_t (*read)(void *ctx, SampleValue_t *out_sample);    
}SampleSource_t;


#endif /* SAMPLE_SOURCE_H */