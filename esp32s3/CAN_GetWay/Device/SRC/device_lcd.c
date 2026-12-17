#include "device_lcd.h"

#include "bsp_spi.h"
#include "platform_log.h"

#include "driver/gpio.h"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_timer.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_ili9341.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* ==================== 日志参数 ==================== */

#define LCD_LOG_TAG                "DEVICE_LCD"
#define LCD_LOG_BUFFER_SIZE        128U

/* ==================== LCD 硬件参数 ==================== */

// LCD 硬件复位引脚
#define LCD_RST_GPIO               GPIO_NUM_21

// LCD 背光引脚，高电平有效
#define LCD_BL_GPIO                GPIO_NUM_1
#define LCD_BL_ON_LEVEL            1

/* ==================== LCD 控制器参数 ==================== */

// ILI9341 读取 ID4 命令
#define LCD_CMD_READ_ID4           0xD3U

// RGB565 像素位宽
#define LCD_BITS_PER_PIXEL         16U

// 横屏方向初始配置
#define LCD_SWAP_XY                false
#define LCD_MIRROR_X               false
#define LCD_MIRROR_Y               true

/* ==================== LCD DMA 参数 ==================== */

// 正常 DMA 完成等待超时
#define LCD_DMA_TIMEOUT_MS             50U

// DMA 超时后的恢复等待时间
#define LCD_DMA_RECOVERY_TIMEOUT_MS    100U

// 持续故障时的日志输出周期
#define LCD_DMA_FAULT_LOG_PERIOD_MS    1000U

// 单缓冲最大像素数量
#define LCD_DMA_PIXELS             \
    (BSP_LCD_WIDTH * BSP_LCD_BATCH_LINES)

// 单缓冲实际占用字节数
#define LCD_DMA_BYTES              \
    (LCD_DMA_PIXELS * sizeof(uint16_t))

// 编译阶段检查 BSP 传输容量与 DMA 缓冲区大小
_Static_assert(
    LCD_DMA_BYTES == BSP_LCD_MAX_TRANSFER_SIZE,
    "LCD DMA buffer size mismatch"
);

/* ==================== LCD DMA 传输状态 ==================== */

typedef enum
{
    LCD_DMA_IDLE = 0,     // 当前无未完成的传输
    LCD_DMA_BUSY,         // 已提交，等待 DMA 完成
    LCD_DMA_TIMEOUT,      // 正常等待超时
    LCD_DMA_FAULT         // 恢复等待超时，禁止复用缓冲区

} LcdDmaState_t;


/* ==================== 模块私有变量 ==================== */

// BSP 层创建并拥有的 LCD SPI IO 句柄
static esp_lcd_panel_io_handle_t lcd_io_handle = NULL;

// ILI9341 控制器实例
static esp_lcd_panel_handle_t lcd_panel_handle = NULL;

// LCD 单块 DMA 像素缓冲区
static uint16_t *lcd_dma_buffer = NULL;

// DMA 传输完成二值信号量
static SemaphoreHandle_t lcd_flush_done = NULL;

// LCD 完整初始化状态
static bool lcd_ready = false;

// 当前 DMA 传输状态
static LcdDmaState_t lcd_dma_state = LCD_DMA_IDLE;

// DMA 运行统计
static DeviceLcdDmaStats_t lcd_dma_stats = {0};

// DMA 等待开始时间
static int64_t lcd_dma_wait_start_us = 0;

// 持续故障日志时间
static uint64_t lcd_dma_fault_log_ms = 0U;

#if DAY13_DMA_SUBMIT_FAIL_TEST || DAY13_DMA_TIMEOUT_TEST

// 每次启动只注入一次故障
static bool lcd_dma_test_injected = false;

#endif

// 背光 GPIO 初始化状态
static bool lcd_bl_initialized = false;

// 本模块是否已经取得 BSP 通信资源
static bool lcd_spi_acquired = false;

// LCD 错误处理
static ProjectError_t LCD_HandleError(
    const char *operation,
    esp_err_t error)
{
    if (error == ESP_OK)
    {
        return PROJECT_OK;
    }

    char log_buffer[LCD_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "%s failed: %s",
        operation,
        esp_err_to_name(error)
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            log_buffer
        );
    }
    else
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "LCD error formatting failed"
        );
    }

    switch (error)
    {
        case ESP_ERR_INVALID_ARG:
            return PROJECT_ERR_INVALID_ARG;

        case ESP_ERR_INVALID_STATE:
            return PROJECT_ERR_BUSY;

        case ESP_ERR_TIMEOUT:
            return PROJECT_ERR_TIMEOUT;

        case ESP_ERR_NO_MEM:
        default:
            return PROJECT_ERR_UNAVAILABLE;
    }
}

//LCD 背光 GPIO 初始化
static ProjectError_t LCD_BacklightInit(void)
{
    if (lcd_bl_initialized)
    {
        return PROJECT_OK;
    }

    esp_err_t ret;

    /* ---------- 1. 配置背光 GPIO ---------- */

    const gpio_config_t gpio_cfg =
    {
        .pin_bit_mask = 1ULL << LCD_BL_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ret = gpio_config(&gpio_cfg);

    if (ret != ESP_OK)
    {
        return LCD_HandleError(
            "Backlight GPIO initialization",
            ret
        );
    }

    /* ---------- 2. 默认关闭背光 ---------- */

    ret = gpio_set_level(
        LCD_BL_GPIO,
        !LCD_BL_ON_LEVEL
    );

    if (ret != ESP_OK)
    {
        (void)gpio_reset_pin(LCD_BL_GPIO);

        return LCD_HandleError(
            "Backlight initial level",
            ret
        );
    }

    lcd_bl_initialized = true;

    Platform_LogInfo(
        LCD_LOG_TAG,
        "Backlight GPIO initialized, default OFF"
    );

    return PROJECT_OK;
}

static void LCD_LogControllerID(void)
{
    uint8_t id[4] = {0};

    esp_err_t ret = esp_lcd_panel_io_rx_param(
        lcd_io_handle,
        LCD_CMD_READ_ID4,
        id,
        sizeof(id)
    );

    if (ret != ESP_OK)
    {
        (void)LCD_HandleError(
            "LCD controller ID read",
            ret
        );

        Platform_LogInfo(
            LCD_LOG_TAG,
            "Controller ID unavailable, continue compatibility test"
        );

        return;
    }

    /* ---------- 1. 输出原始 ID ---------- */

    char log_buffer[LCD_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "ID4=%02X %02X %02X %02X",
        (unsigned int)id[0],
        (unsigned int)id[1],
        (unsigned int)id[2],
        (unsigned int)id[3]
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            log_buffer
        );
    }

    /* ---------- 2. 判断 ILI9341 兼容标识 ---------- */

    if (id[1] == 0x00U &&
        id[2] == 0x93U &&
        id[3] == 0x41U)
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "Controller ID matches ILI9341"
        );
    }
    else
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "Controller ID unconfirmed, check display compatibility"
        );
    }
}

//LCD DMA 完成回调
static bool IRAM_ATTR LCD_ColorDoneCallback(
    esp_lcd_panel_io_handle_t io,
    esp_lcd_panel_io_event_data_t *event_data,
    void *user_ctx)
{
     (void)io;
    (void)event_data;

    BaseType_t task_woken = pdFALSE;

    SemaphoreHandle_t done_sem =
        (SemaphoreHandle_t)user_ctx;

    if (done_sem != NULL)
    {
        xSemaphoreGiveFromISR(
            done_sem,
            &task_woken
        );
    }

    return task_woken == pdTRUE;
}

//更新 DMA 等待时间统计
static void LCD_UpdateDmaWaitStats(void)
{
    int64_t now_us = esp_timer_get_time();

    if (now_us < lcd_dma_wait_start_us)
    {
        return;
    }

    uint64_t wait_us =
        (uint64_t)(now_us - lcd_dma_wait_start_us);

    lcd_dma_stats.last_wait_us = wait_us;

    if (wait_us > lcd_dma_stats.max_wait_us)
    {
        lcd_dma_stats.max_wait_us = wait_us;
    }
}


//LCD 窗口及像素传输
static ProjectError_t LCD_SendWindow(
    int x,
    int y,
    int width,
    int height)
{
    /* ---------- 1. 检查设备状态 ---------- */

    if (!lcd_ready ||
        lcd_dma_state != LCD_DMA_IDLE ||
        lcd_io_handle == NULL ||
        lcd_dma_buffer == NULL ||
        lcd_flush_done == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 检查窗口边界 ---------- */

    if (x < 0 ||
        y < 0 ||
        width <= 0 ||
        height <= 0 ||
        x >= (int)BSP_LCD_WIDTH ||
        y >= (int)BSP_LCD_HEIGHT ||
        width > (int)BSP_LCD_WIDTH - x ||
        height > (int)BSP_LCD_HEIGHT - y)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    size_t pixel_count =
        (size_t)width * (size_t)height;

    if (pixel_count > LCD_DMA_PIXELS)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 3. 计算实际窗口终点 ---------- */

    uint16_t x_start = (uint16_t)x;
    uint16_t y_start = (uint16_t)y;

    uint16_t x_end =
        (uint16_t)(x + width - 1);

    uint16_t y_end =
        (uint16_t)(y + height - 1);

     /* ---------- 4. 准备列地址参数 ---------- */

    const uint8_t column_data[4] =
    {
        (uint8_t)(x_start >> 8),
        (uint8_t)(x_start & 0xFFU),
        (uint8_t)(x_end >> 8),
        (uint8_t)(x_end & 0xFFU),
    };

    /* ---------- 5. 准备行地址参数 ---------- */

    const uint8_t row_data[4] =
    {
        (uint8_t)(y_start >> 8),
        (uint8_t)(y_start & 0xFFU),
        (uint8_t)(y_end >> 8),
        (uint8_t)(y_end & 0xFFU),
    };

    esp_err_t ret;

    /* ---------- 6. 设置列地址窗口 ---------- */

    ret = esp_lcd_panel_io_tx_param(
        lcd_io_handle,
        LCD_CMD_CASET,
        column_data,
        sizeof(column_data)
    );

    if (ret != ESP_OK)
    {
        return LCD_HandleError(
            "LCD column address",
            ret
        );
    }

    /* ---------- 7. 设置行地址窗口 ---------- */

    ret = esp_lcd_panel_io_tx_param(
        lcd_io_handle,
        LCD_CMD_RASET,
        row_data,
        sizeof(row_data)
    );

    if (ret != ESP_OK)
    {
        return LCD_HandleError(
            "LCD row address",
            ret
        );
    }

    /* ---------- 8. 检查残留完成通知 ---------- */

    // 仅在确认上一笔传输已经结束时清理
    if (xSemaphoreTake(
            lcd_flush_done,
            0
        ) == pdTRUE)
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "Unexpected DMA completion cleared"
        );
    }

    /* ---------- 9. 模拟一次提交失败 ---------- */

#if DAY13_DMA_SUBMIT_FAIL_TEST

    if (!lcd_dma_test_injected)
    {
        lcd_dma_test_injected = true;

        lcd_dma_stats.submit_fail_count++;

        Platform_LogInfo(
            LCD_LOG_TAG,
            "TEST: DMA submission failure injected"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

#endif

    /* ---------- 10. 提交 RGB565 像素数据 ---------- */

    ret = esp_lcd_panel_io_tx_color(
        lcd_io_handle,
        LCD_CMD_RAMWR,
        lcd_dma_buffer,
        pixel_count * sizeof(uint16_t)
    );

    if (ret != ESP_OK)
    {
        lcd_dma_stats.submit_fail_count++;

        // 当前 IDF 版本及 SPI 配置下，
        // 单次刷新只需一笔像素事务。
        // 提交失败时没有成功入队的像素事务。

        return LCD_HandleError(
            "LCD pixel submission",
            ret
        );
    }

    /* ---------- 11. 记录 DMA 提交状态 ---------- */

    lcd_dma_stats.submit_count++;

    lcd_dma_state = LCD_DMA_BUSY;

    lcd_dma_wait_start_us = esp_timer_get_time();

    /* ---------- 12. 等待 DMA 传输完成 ---------- */

    BaseType_t dma_done;

#if DAY13_DMA_TIMEOUT_TEST

    if (!lcd_dma_test_injected)
    {
        lcd_dma_test_injected = true;

        Platform_LogInfo(
            LCD_LOG_TAG,
            "TEST: DMA timeout injected"
        );

        // 模拟正常等待阶段超时
        // 保留真实完成信号量供恢复阶段读取
        dma_done = pdFALSE;
    }
    else

#endif

    {
        dma_done = xSemaphoreTake(
            lcd_flush_done,
            pdMS_TO_TICKS(LCD_DMA_TIMEOUT_MS)
        );
    }

    /* ---------- 13. 更新等待耗时 ---------- */

    LCD_UpdateDmaWaitStats();

    /* ---------- 14. 处理等待超时 ---------- */

    if (dma_done != pdTRUE)
    {
        lcd_dma_state = LCD_DMA_TIMEOUT;

        lcd_dma_stats.timeout_count++;

        Platform_LogInfo(
            LCD_LOG_TAG,
            "DMA timeout, recovery required"
        );

        return PROJECT_ERR_TIMEOUT;
    }

    /* ---------- 15. 确认正常完成 ---------- */

    lcd_dma_state = LCD_DMA_IDLE;

    lcd_dma_stats.done_count++;

    return PROJECT_OK;
}

//LCD 初始化失败资源清理 先删除可能触发回调的 IO 对象，再删除信号量，避免回调访问已经释放的资源
static ProjectError_t LCD_ReleaseResources(void)
{
    /* ---------- 1. 关闭背光 ---------- */

    if (lcd_bl_initialized)
    {
        esp_err_t ret = gpio_set_level(
            LCD_BL_GPIO,
            !LCD_BL_ON_LEVEL
        );

        if (ret != ESP_OK)
        {
            (void)LCD_HandleError(
                "Backlight disable",
                ret
            );
        }
    }

    /* ---------- 2. 检查 DMA 安全状态 ---------- */

    if (lcd_dma_state != LCD_DMA_IDLE)
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "DMA state uncertain, resource release blocked"
        );

        return PROJECT_ERR_BUSY;
    }

    /* ---------- 3. 删除 LCD 控制器 ---------- */

    if (lcd_panel_handle != NULL)
    {
        esp_err_t ret =
            esp_lcd_panel_del(lcd_panel_handle);

        if (ret != ESP_OK)
        {
            return LCD_HandleError(
                "LCD panel deletion",
                ret
            );
        }

        lcd_panel_handle = NULL;
    }

    /* ---------- 4. 释放 SPI IO 及总线 ---------- */

    if (lcd_spi_acquired)
    {
        ProjectError_t ret =
            BSP_SPI_LCD_Deinit();

        if (ret != PROJECT_OK)
        {
            return ret;
        }

        lcd_io_handle = NULL;
        lcd_spi_acquired = false;
    }

    /* ---------- 5. 释放 DMA 缓冲区 ---------- */

    if (lcd_dma_buffer != NULL)
    {
        heap_caps_free(lcd_dma_buffer);

        lcd_dma_buffer = NULL;
    }

    /* ---------- 6. 删除 DMA 完成信号量 ---------- */

    if (lcd_flush_done != NULL)
    {
        vSemaphoreDelete(lcd_flush_done);

        lcd_flush_done = NULL;
    }

    /* ---------- 7. 释放背光 GPIO ---------- */

    if (lcd_bl_initialized)
    {
        esp_err_t ret =
            gpio_reset_pin(LCD_BL_GPIO);

        if (ret != ESP_OK)
        {
            return LCD_HandleError(
                "Backlight GPIO release",
                ret
            );
        }

        lcd_bl_initialized = false;
    }

    Platform_LogInfo(
        LCD_LOG_TAG,
        "LCD initialization resources released"
    );

    return PROJECT_OK;
}

//LCD 设备初始化
ProjectError_t Device_LCD_Init(void)
{
     ProjectError_t result;
    esp_err_t ret;

    /* ---------- 1. 检查设备状态 ---------- */

    if (lcd_dma_state != LCD_DMA_IDLE)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    if (lcd_ready)
    {
        return PROJECT_OK;
    }

    // 上次初始化失败且存在未回收的资源
    if (lcd_panel_handle != NULL ||
        lcd_io_handle != NULL ||
        lcd_dma_buffer != NULL ||
        lcd_flush_done != NULL ||
        lcd_spi_acquired ||
        lcd_bl_initialized)
    {
        result = LCD_ReleaseResources();

        if (result != PROJECT_OK)
        {
            return result;
        }
    }

    Platform_LogInfo(
        LCD_LOG_TAG,
        "LCD initialization started"
    );
     /* ---------- 2. 初始化背光 GPIO ---------- */

    result = LCD_BacklightInit();

    if (result != PROJECT_OK)
    {
        goto init_failed;
    }

    /* ---------- 3. 初始化 LCD SPI 通信资源 ---------- */

    result = BSP_SPI_LCD_Init();

    if (result != PROJECT_OK)
    {
        goto init_failed;
    }

    lcd_spi_acquired = true;

    /* ---------- 4. 获取 LCD SPI IO 句柄 ---------- */

    result = BSP_SPI_LCD_GetIO(
        &lcd_io_handle
    );

    if (result != PROJECT_OK)
    {
        goto init_failed;
    }

    /* ---------- 5. 配置 ILI9341 控制器 ---------- */

    const esp_lcd_panel_dev_config_t panel_config =
    {
        .reset_gpio_num = LCD_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BITS_PER_PIXEL,
    };

    ret = esp_lcd_new_panel_ili9341(
        lcd_io_handle,
        &panel_config,
        &lcd_panel_handle
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "ILI9341 panel creation",
            ret
        );

        goto init_failed;
    }

    /* ---------- 6. LCD 硬件复位 ---------- */

    ret = esp_lcd_panel_reset(
        lcd_panel_handle
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "LCD hardware reset",
            ret
        );

        goto init_failed;
    }

    Platform_LogInfo(
        LCD_LOG_TAG,
        "LCD hardware reset completed"
    );

    /* ---------- 7. 读取 LCD 控制器 ID ---------- */

    LCD_LogControllerID();

    /* ---------- 8. 初始化 ILI9341 内部寄存器 ---------- */

    ret = esp_lcd_panel_init(
        lcd_panel_handle
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "ILI9341 initialization",
            ret
        );

        goto init_failed;
    }

    /* ---------- 9. 设置横屏 XY 轴交换 ---------- */

    ret = esp_lcd_panel_swap_xy(
        lcd_panel_handle,
        LCD_SWAP_XY
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "LCD XY swap",
            ret
        );

        goto init_failed;
    }

    /* ---------- 10. 设置镜像方向 ---------- */

    ret = esp_lcd_panel_mirror(
        lcd_panel_handle,
        LCD_MIRROR_X,
        LCD_MIRROR_Y
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "LCD mirror configuration",
            ret
        );

        goto init_failed;
    }
     /* ---------- 11. 创建 DMA 完成信号量 ---------- */

    lcd_flush_done = xSemaphoreCreateBinary();

    if (lcd_flush_done == NULL)
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "DMA completion semaphore creation failed"
        );

        result = PROJECT_ERR_UNAVAILABLE;

        goto init_failed;
    }

    /* ---------- 12. 申请单块内部 DMA 缓冲区 ---------- */

    lcd_dma_buffer = heap_caps_malloc(
        LCD_DMA_BYTES,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA
    );

    if (lcd_dma_buffer == NULL)
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "LCD DMA buffer allocation failed"
        );

        result = PROJECT_ERR_UNAVAILABLE;

        goto init_failed;
    }

    /* ---------- 13. 注册 DMA 传输完成回调 ---------- */

    const esp_lcd_panel_io_callbacks_t callbacks =
    {
        .on_color_trans_done = LCD_ColorDoneCallback,
    };

    ret = esp_lcd_panel_io_register_event_callbacks(
        lcd_io_handle,
        &callbacks,
        lcd_flush_done
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "LCD DMA callback registration",
            ret
        );

        goto init_failed;
    }

    /* ---------- 14. 开启 LCD 控制器显示输出 ---------- */

    ret = esp_lcd_panel_disp_on_off(
        lcd_panel_handle,
        true
    );

    if (ret != ESP_OK)
    {
        result = LCD_HandleError(
            "LCD display enable",
            ret
        );

        goto init_failed;
    }

    /* ---------- 15. 标记初始化完成 ---------- */

    lcd_ready = true;

    /* ---------- 16. 输出 LCD 初始化参数 ---------- */

    char log_buffer[LCD_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "LCD initialized Size=%ux%u RGB565 "
        "DMA=%zu B Lines=%u SwapXY=%d MirrorX=%d MirrorY=%d",
        (unsigned int)BSP_LCD_WIDTH,
        (unsigned int)BSP_LCD_HEIGHT,
        (size_t)LCD_DMA_BYTES,
        (unsigned int)BSP_LCD_BATCH_LINES,
        (int)LCD_SWAP_XY,
        (int)LCD_MIRROR_X,
        (int)LCD_MIRROR_Y
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            log_buffer
        );
    }
    else
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "LCD initialized, log formatting failed"
        );
    }

    return PROJECT_OK;

    /* ---------- 17. 初始化失败统一处理 ---------- */

init_failed:

    Platform_LogInfo(
        LCD_LOG_TAG,
        "LCD initialization failed"
    );

    if (LCD_ReleaseResources() != PROJECT_OK)
    {
        Platform_LogInfo(
            LCD_LOG_TAG,
            "LCD resource cleanup failed"
        );
    }

    return result;
}

//LCD 背光控制
ProjectError_t Device_LCD_BacklightSet(bool on)
{
    if (!lcd_ready ||
        !lcd_bl_initialized)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 传输故障时允许关闭背光，禁止重新开启
    if (on && lcd_dma_state != LCD_DMA_IDLE)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    int level = on ?
        LCD_BL_ON_LEVEL :
        !LCD_BL_ON_LEVEL;

    esp_err_t ret = gpio_set_level(
        LCD_BL_GPIO,
        level
    );

    if (ret != ESP_OK)
    {
        return LCD_HandleError(
            "LCD backlight control",
            ret
        );
    }

    Platform_LogInfo(
        LCD_LOG_TAG,
        on ? "Backlight ON" : "Backlight OFF"
    );

    return PROJECT_OK;
}

//获取 LCD 逻辑尺寸 
ProjectError_t Device_LCD_GetSize(
    uint16_t *width,
    uint16_t *height)
{
    if (width == NULL ||
        height == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    *width = 0U;
    *height = 0U;

    if (!lcd_ready)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    *width = (uint16_t)BSP_LCD_WIDTH;
    *height = (uint16_t)BSP_LCD_HEIGHT;

    return PROJECT_OK;
}

//获取 LCD 内部 DMA 绘图缓冲区
ProjectError_t Device_LCD_GetDmaBuffer(
    uint16_t **out_buffer,
    size_t *out_size_bytes)
{
    /* ---------- 1. 初始化输出参数 ---------- */

    if (out_buffer != NULL)
    {
        *out_buffer = NULL;
    }

    if (out_size_bytes != NULL)
    {
        *out_size_bytes = 0U;
    }

    /* ---------- 2. 检查输出参数 ---------- */

    if (out_buffer == NULL ||
        out_size_bytes == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    /* ---------- 3. 检查 LCD 及 DMA 状态 ---------- */

    if (!lcd_ready ||
        lcd_dma_state != LCD_DMA_IDLE ||
        lcd_dma_buffer == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 4. 返回已有 DMA 缓冲区 ---------- */

    *out_buffer = lcd_dma_buffer;
    *out_size_bytes = LCD_DMA_BYTES;

    return PROJECT_OK;
}

//刷新指定矩形区域，直接使用已有 DMA 缓冲区
ProjectError_t Device_LCD_FlushRect(
    int x,
    int y,
    int width,
    int height,
    const uint16_t *pixels)
{
    /* ---------- 1. 检查像素指针 ---------- */

    if (pixels == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 2. 检查 LCD 及 DMA 状态 ---------- */

    if (!lcd_ready ||
        lcd_dma_state != LCD_DMA_IDLE ||
        lcd_dma_buffer == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 3. 检查缓冲区地址 ---------- */

    if (pixels != lcd_dma_buffer)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 4. 设置窗口并发送像素 ---------- */

    return LCD_SendWindow(
        x,
        y,
        width,
        height
    );
}

//确认 DMA 已停止访问当前绘图缓冲区
ProjectError_t Device_LCD_EnsureBufferIdle(void)
{
    /* ---------- 1. 检查设备资源 ---------- */

    if (!lcd_ready ||
        lcd_dma_buffer == NULL ||
        lcd_flush_done == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 当前无未完成传输 ---------- */

    if (lcd_dma_state == LCD_DMA_IDLE)
    {
        return PROJECT_OK;
    }

    /* ---------- 3. 检查可恢复状态 ---------- */

    if (lcd_dma_state != LCD_DMA_BUSY &&
        lcd_dma_state != LCD_DMA_TIMEOUT &&
        lcd_dma_state != LCD_DMA_FAULT)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 4. 等待迟到的 DMA 完成通知 ---------- */

    BaseType_t dma_done = xSemaphoreTake(
        lcd_flush_done,
        pdMS_TO_TICKS(LCD_DMA_RECOVERY_TIMEOUT_MS)
    );

    /* ---------- 5. 收到真实完成通知 ---------- */

    if (dma_done == pdTRUE)
    {
        LCD_UpdateDmaWaitStats();

        lcd_dma_stats.done_count++;

        if (lcd_dma_state == LCD_DMA_TIMEOUT ||
            lcd_dma_state == LCD_DMA_FAULT)
        {
            lcd_dma_stats.recovery_count++;

            Platform_LogInfo(
                LCD_LOG_TAG,
                "DMA recovery succeeded"
            );
        }

        lcd_dma_state = LCD_DMA_IDLE;

        return PROJECT_OK;
    }

    /* ---------- 6. 记录恢复等待耗时 ---------- */

    LCD_UpdateDmaWaitStats();

    /* ---------- 7. 首次恢复等待失败 ---------- */

    if (lcd_dma_state != LCD_DMA_FAULT)
    {
        lcd_dma_state = LCD_DMA_FAULT;

        lcd_dma_stats.recovery_fail_count++;

        lcd_dma_fault_log_ms = Platform_GetUptimeMs();

        Platform_LogInfo(
            LCD_LOG_TAG,
            "DMA recovery timeout, buffer locked"
        );

        return PROJECT_ERR_TIMEOUT;
    }

    /* ---------- 8. 持续故障限频日志 ---------- */

    uint64_t now_ms = Platform_GetUptimeMs();

    if (now_ms - lcd_dma_fault_log_ms >=
        LCD_DMA_FAULT_LOG_PERIOD_MS)
    {
        lcd_dma_fault_log_ms = now_ms;

        Platform_LogInfo(
            LCD_LOG_TAG,
            "DMA fault persists, waiting for completion"
        );
    }

    return PROJECT_ERR_TIMEOUT;
}

// 获取 LCD DMA 运行统计
ProjectError_t Device_LCD_GetDmaStats(
    DeviceLcdDmaStats_t *out_stats)
{
    if (out_stats == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    *out_stats = lcd_dma_stats;

    return PROJECT_OK;
}

//LCD 矩形颜色填充
ProjectError_t Device_LCD_FillRect(
    int x,
    int y,
    int width,
    int height,
    uint16_t color)
{
    /* ---------- 1. 检查设备状态 ---------- */

    if (!lcd_ready ||
        lcd_dma_state != LCD_DMA_IDLE ||
        lcd_dma_buffer == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 检查矩形窗口边界 ---------- */

    if (x < 0 ||
        y < 0 ||
        width <= 0 ||
        height <= 0 ||
        x >= (int)BSP_LCD_WIDTH ||
        y >= (int)BSP_LCD_HEIGHT ||
        width > (int)BSP_LCD_WIDTH - x ||
        height > (int)BSP_LCD_HEIGHT - y)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 3. RGB565 字节顺序转换 ---------- */

    uint16_t tx_color =
        __builtin_bswap16(color);

    /* ---------- 4. 计算本次需要填充的最大行数 ---------- */

    int buffer_lines = height;

    if (buffer_lines > (int)BSP_LCD_BATCH_LINES)
    {
        buffer_lines = (int)BSP_LCD_BATCH_LINES;
    }

    size_t fill_pixels =
        (size_t)width * (size_t)buffer_lines;

    if (fill_pixels > LCD_DMA_PIXELS)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 5. 填充单块 DMA 缓冲区 ---------- */

    for (size_t i = 0U; i < fill_pixels; i++)
    {
        lcd_dma_buffer[i] = tx_color;
    }

    /* ---------- 6. 按批次传输矩形数据 ---------- */

    for (int row = 0;
         row < height;
         row += (int)BSP_LCD_BATCH_LINES)
    {
        int lines = height - row;

        // 最后一批可能不足 20 行
        if (lines > (int)BSP_LCD_BATCH_LINES)
        {
            lines = (int)BSP_LCD_BATCH_LINES;
        }

        ProjectError_t ret = LCD_SendWindow(
            x,
            y + row,
            width,
            lines
        );

        if (ret != PROJECT_OK)
        {
            return ret;
        }
    }

    return PROJECT_OK;
}

//LCD 全屏颜色填充
ProjectError_t Device_LCD_FillColor(uint16_t color)
{
    return Device_LCD_FillRect(
        0,
        0,
        (int)BSP_LCD_WIDTH,
        (int)BSP_LCD_HEIGHT,
        color
    );
}

