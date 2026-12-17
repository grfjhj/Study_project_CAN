#ifndef PLATFORM_NVS_H
#define PLATFORM_NVS_H

#include <stddef.h>

#include "error_code.h"

//初始化 NVS 存储
ProjectError_t Platform_NVS_Init(void);

//读取指定长度的二进制记录
ProjectError_t Platform_NVS_ReadBlob(
    const char *namespace_name,
    const char *key,
    void *out_data,
    size_t size
);


//写入二进制记录并提交
ProjectError_t Platform_NVS_WriteBlob(
    const char *namespace_name,
    const char *key,
    const void *data,
    size_t size
);

#endif /* PLATFORM_NVS_H */