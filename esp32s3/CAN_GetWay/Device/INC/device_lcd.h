#ifndef DEVICE_LCD_H
#define DEVICE_LCD_H

#include "error_code.h"

#include <stdbool.h>
#include <stdint.h>
/* ==================== RGB565 基础颜色 ==================== */

#define LCD_COLOR_BLACK        0x0000U
#define LCD_COLOR_WHITE        0xFFFFU
#define LCD_COLOR_RED          0xF800U
#define LCD_COLOR_GREEN        0x07E0U
#define LCD_COLOR_BLUE         0x001FU

/* ==================== LCD 设备接口 ==================== */

// 初始化 LCD 控制器、背光 GPIO 和 DMA 传输资源
ProjectError_t Device_LCD_Init(void);

// 控制 LCD 背光
ProjectError_t Device_LCD_BacklightSet(bool on);

// 获取 LCD 横屏逻辑分辨率
ProjectError_t Device_LCD_GetSize(
    uint16_t *width,
    uint16_t *height
);

// 全屏填充 RGB565 颜色
ProjectError_t Device_LCD_FillColor(uint16_t color);

// 填充指定矩形窗口
// x、y 为左上角坐标，width、height 为实际像素数量
// 所有绘图接口由同一个任务串行调用
ProjectError_t Device_LCD_FillRect(
    int x,
    int y,
    int width,
    int height,
    uint16_t color
);

#endif /* DEVICE_LCD_H */
