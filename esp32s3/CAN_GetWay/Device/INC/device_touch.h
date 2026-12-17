#ifndef DEVICE_TOUCH_H
#define DEVICE_TOUCH_H

#include <stdint.h>
#include <stdbool.h>

#include "error_code.h"

/* ==================== 原始触摸数据 ==================== */

typedef struct
{
    bool pressed;       // 当前是否按下

    uint16_t raw_x;     // 滤波后的原始 X 坐标
    uint16_t raw_y;     // 滤波后的原始 Y 坐标

} DeviceTouchRaw_t;

/* ==================== 屏幕触摸坐标 ==================== */

typedef struct
{
    bool pressed;       // 当前是否按下

    uint16_t x;         // 横屏 X 坐标，范围 0~319
    uint16_t y;         // 横屏 Y 坐标，范围 0~239

} DeviceTouchPoint_t;

//初始化 XPT2046 触摸设备
ProjectError_t Device_Touch_Init(void);

//读取滤波后的原始触摸数据
ProjectError_t Device_Touch_ReadRaw(
    DeviceTouchRaw_t *out_raw
);

//读取经过固定校准的横屏触摸坐标
ProjectError_t Device_Touch_ReadPoint(
    DeviceTouchPoint_t *out_point
);

//判断固定触摸校准参数是否已配置
bool Device_Touch_IsCalibrated(void);

#endif /* DEVICE_TOUCH_H */
