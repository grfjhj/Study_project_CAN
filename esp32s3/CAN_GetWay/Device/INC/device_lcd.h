#ifndef DEVICE_LCD_H
#define DEVICE_LCD_H

#include "error_code.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
/* ==================== RGB565 基础颜色 ==================== */

#define LCD_COLOR_BLACK        0x0000U
#define LCD_COLOR_WHITE        0xFFFFU
#define LCD_COLOR_RED          0xF800U
#define LCD_COLOR_GREEN        0x07E0U
#define LCD_COLOR_BLUE         0x001FU

/* ==================== LCD DMA 运行统计 ==================== */

typedef struct
{
    uint32_t submit_count;          // 成功提交次数
    uint32_t submit_fail_count;     // 像素提交失败次数
    uint32_t done_count;            // 确认 DMA 完成次数

    uint32_t timeout_count;         // 正常等待超时次数
    uint32_t recovery_count;        // 超时恢复成功次数
    uint32_t recovery_fail_count;   // 首次限时恢复失败次数

    uint64_t last_wait_us;          // 最近一次等待耗时
    uint64_t max_wait_us;           // 最长等待耗时

} DeviceLcdDmaStats_t;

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

//获取 LCD 内部 DMA 绘图缓冲区及其字节容量缓冲区由 Device 层管理，调用方不得释放
// 注册给 LVGL 后，仅允许 LvglTask 串行使用
ProjectError_t Device_LCD_GetDmaBuffer(
    uint16_t **out_buffer,
    size_t *out_size_bytes
);

//将已绘制完成的 RGB565 像素发送到指定 LCD 窗口 pixels 必须指向 Device 层持有的 DMA 缓冲区
ProjectError_t Device_LCD_FlushRect(
    int x,
    int y,
    int width,
    int height,
    const uint16_t *pixels
);

// 检查 DMA 缓冲区是否可以安全归还
ProjectError_t Device_LCD_EnsureBufferIdle(void);

// 获取 LCD DMA 运行统计，仅由显示任务调用
ProjectError_t Device_LCD_GetDmaStats(
    DeviceLcdDmaStats_t *out_stats
);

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
