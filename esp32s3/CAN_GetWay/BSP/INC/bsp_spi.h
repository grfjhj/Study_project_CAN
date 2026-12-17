#ifndef BSP_SPI_H
#define BSP_SPI_H

#include "error_code.h"
#include "esp_lcd_types.h"

// LCD 横屏逻辑分辨率
#define BSP_LCD_WIDTH              320U
#define BSP_LCD_HEIGHT             240U

// 单次 DMA 最大传输行数
#define BSP_LCD_BATCH_LINES        20U

// RGB565 每个像素占用 2 字节
#define BSP_LCD_BYTES_PER_PIXEL    2U

// 单次 SPI 最大传输字节数
#define BSP_LCD_MAX_TRANSFER_SIZE  \
    (BSP_LCD_WIDTH * BSP_LCD_BATCH_LINES * BSP_LCD_BYTES_PER_PIXEL)


/* ==================== LCD SPI 接口 ==================== */

// 初始化 LCD 使用的 SPI2 总线及通信设备
ProjectError_t BSP_SPI_LCD_Init(void);

// 获取已初始化的 LCD SPI IO 句柄，调用方不负责释放
ProjectError_t BSP_SPI_LCD_GetIO(
    esp_lcd_panel_io_handle_t *out_io
);

// 上层停止传输并释放 LCD 控制器后，释放 IO 及 SPI2 总线
ProjectError_t BSP_SPI_LCD_Deinit(void);

#endif /* BSP_SPI_H */