#include "bsp_spi.h"

#include "driver/spi_master.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_io_spi.h"

#include "platform_log.h"
#include "esp_err.h"

#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>

/* ==================== LCD SPI 硬件参数 ==================== */

// LCD 独占 SPI2，SPI3 预留给 W5500
#define LCD_SPI_HOST               SPI2_HOST

// LCD SPI 总线引脚
#define LCD_SPI_SCLK_GPIO          GPIO_NUM_3
#define LCD_SPI_MOSI_GPIO          GPIO_NUM_45
#define LCD_SPI_MISO_GPIO          GPIO_NUM_46

// LCD SPI 设备控制引脚
#define LCD_SPI_CS_GPIO            GPIO_NUM_14
#define LCD_SPI_DC_GPIO            GPIO_NUM_47

/* ==================== LCD SPI 通信参数 ==================== */

// 初始通信频率 10 MHz
#define LCD_SPI_CLOCK_HZ           (10U * 1000U * 1000U)

// SPI Mode 0
#define LCD_SPI_MODE               0

// 命令及参数位宽
#define LCD_SPI_CMD_BITS           8
#define LCD_SPI_PARAM_BITS         8

// SPI 事务队列深度
#define LCD_SPI_QUEUE_DEPTH        4U

/* ==================== 日志参数 ==================== */

#define BSP_SPI_LOG_TAG            "BSP_SPI"
#define BSP_SPI_LOG_BUFFER_SIZE    128U

/* ==================== 模块私有变量 ==================== */

// 本模块是否已经成功初始化 SPI2 总线
static bool spi2_bus_initialized = false;

// LCD SPI 通信接口句柄
static esp_lcd_panel_io_handle_t lcd_io_handle = NULL;


//SPI 错误处理
static ProjectError_t BSP_SPI_HandleError(
    const char *operation,
    esp_err_t error)
{
    if (error == ESP_OK)
    {
        return PROJECT_OK;
    }

    /* ---------- 1. 输出底层错误信息 ---------- */

    char log_buffer[BSP_SPI_LOG_BUFFER_SIZE];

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
            BSP_SPI_LOG_TAG,
            log_buffer
        );
    }
    else
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "SPI error formatting failed"
        );
    }

    /* ---------- 2. 转换为项目统一错误码 ---------- */

    switch (error)
    {
        case ESP_ERR_INVALID_ARG:
            return PROJECT_ERR_INVALID_ARG;

        case ESP_ERR_INVALID_STATE:
        case ESP_ERR_NOT_FOUND:
            return PROJECT_ERR_BUSY;

        case ESP_ERR_TIMEOUT:
            return PROJECT_ERR_TIMEOUT;

        case ESP_ERR_NO_MEM:
        default:
            return PROJECT_ERR_UNAVAILABLE;
    }
}

static ProjectError_t BSP_SPI2_BusInit(void)
{
    // 防止本模块重复初始化 SPI2 总线
    if (spi2_bus_initialized)
    {
        return PROJECT_OK;
    }

    const spi_bus_config_t bus_cfg =
    {
        .sclk_io_num = LCD_SPI_SCLK_GPIO,
        .mosi_io_num = LCD_SPI_MOSI_GPIO,
        .miso_io_num = LCD_SPI_MISO_GPIO,

        // 不使用 Quad SPI
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,

        // 最大传输长度为 320 × 20 × 2 字节
        .max_transfer_sz = BSP_LCD_MAX_TRANSFER_SIZE,
    };
    /* ---------- 2. 初始化 SPI2 并自动分配 DMA 通道 ---------- */

    esp_err_t ret = spi_bus_initialize(
        LCD_SPI_HOST,
        &bus_cfg,
        SPI_DMA_CH_AUTO
    );

    if (ret != ESP_OK)
    {
        return BSP_SPI_HandleError(
            "SPI2 bus initialization",
            ret
        );
    }

    /* ---------- 3. 记录总线初始化状态 ---------- */

    spi2_bus_initialized = true;

    /* ---------- 4. 输出总线配置信息 ---------- */

    char log_buffer[BSP_SPI_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "SPI2 initialized SCLK=%d MOSI=%d MISO=%d "
        "DMA=AUTO MaxTransfer=%u B",
        (int)LCD_SPI_SCLK_GPIO,
        (int)LCD_SPI_MOSI_GPIO,
        (int)LCD_SPI_MISO_GPIO,
        (unsigned int)BSP_LCD_MAX_TRANSFER_SIZE
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            log_buffer
        );
    }
    else
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "SPI2 initialized, log formatting failed"
        );
    }

    return PROJECT_OK;
}

static ProjectError_t BSP_SPI_LCD_IOInit(void)
{
     /* ---------- 1. 检查 SPI2 总线状态 ---------- */

    if (!spi2_bus_initialized)
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "SPI2 bus is not initialized"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 防止重复创建 LCD IO ---------- */

    if (lcd_io_handle != NULL)
    {
        return PROJECT_OK;
    }

    /* ---------- 3. 配置 LCD SPI 通信参数 ---------- */

    const esp_lcd_panel_io_spi_config_t io_config =
    {
        .cs_gpio_num = LCD_SPI_CS_GPIO,
        .dc_gpio_num = LCD_SPI_DC_GPIO,

        .spi_mode = LCD_SPI_MODE,
        .pclk_hz = LCD_SPI_CLOCK_HZ,

        .lcd_cmd_bits = LCD_SPI_CMD_BITS,
        .lcd_param_bits = LCD_SPI_PARAM_BITS,

        .trans_queue_depth = LCD_SPI_QUEUE_DEPTH,
    };

    /* ---------- 4. 创建 LCD SPI 通信设备 ---------- */

    esp_lcd_panel_io_handle_t new_io = NULL;

    esp_err_t ret = esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)LCD_SPI_HOST,
        &io_config,
        &new_io
    );

    if (ret != ESP_OK)
    {
        return BSP_SPI_HandleError(
            "LCD SPI IO creation",
            ret
        );
    }

    /* ---------- 5. 保存有效通信句柄 ---------- */

    lcd_io_handle = new_io;

    /* ---------- 6. 输出 LCD SPI 配置信息 ---------- */

    char log_buffer[BSP_SPI_LOG_BUFFER_SIZE];

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "LCD IO initialized CS=%d DC=%d "
        "Clock=%u Hz Mode=%d QueueDepth=%u",
        (int)LCD_SPI_CS_GPIO,
        (int)LCD_SPI_DC_GPIO,
        (unsigned int)LCD_SPI_CLOCK_HZ,
        LCD_SPI_MODE,
        (unsigned int)LCD_SPI_QUEUE_DEPTH
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            log_buffer
        );
    }
    else
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "LCD IO initialized, log formatting failed"
        );
    }

    return PROJECT_OK;
}

ProjectError_t BSP_SPI_LCD_Init(void)
{
     ProjectError_t ret;

    /* ---------- 1. 防止重复初始化 ---------- */

    if (spi2_bus_initialized &&
        lcd_io_handle != NULL)
    {
        return PROJECT_OK;
    }

    /* ---------- 2. 检查资源状态一致性 ---------- */

    if (!spi2_bus_initialized &&
        lcd_io_handle != NULL)
    {
        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "Invalid SPI2 bus and LCD IO state"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 3. 初始化 SPI2 总线 ---------- */

    ret = BSP_SPI2_BusInit();

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 4. 创建 LCD SPI IO ---------- */

    ret = BSP_SPI_LCD_IOInit();

    if (ret != PROJECT_OK)
    {
        // IO 创建失败，尝试释放本模块创建的 SPI2 总线
        ProjectError_t cleanup_ret =
            BSP_SPI_LCD_Deinit();

        if (cleanup_ret != PROJECT_OK)
        {
            Platform_LogInfo(
                BSP_SPI_LOG_TAG,
                "SPI2 cleanup failed after LCD IO creation failure"
            );
        }

        // 保留最初的初始化错误
        return ret;
    }

    /* ---------- 5. 初始化完成 ---------- */

    Platform_LogInfo(
        BSP_SPI_LOG_TAG,
        "LCD SPI initialization completed"
    );

    return PROJECT_OK;
}

//获取 LCD SPI IO 句柄 
ProjectError_t BSP_SPI_LCD_GetIO(
    esp_lcd_panel_io_handle_t *out_io)
{
    /* ---------- 1. 检查输出参数 ---------- */

    if (out_io == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    // 获取失败时不得向调用方遗留无效句柄
    *out_io = NULL;

    /* ---------- 2. 检查初始化状态 ---------- */

    if (!spi2_bus_initialized ||
        lcd_io_handle == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 3. 返回已有通信句柄 ---------- */

    *out_io = lcd_io_handle;

    return PROJECT_OK;
}

//LCD SPI 资源释放
ProjectError_t BSP_SPI_LCD_Deinit(void)
{
    esp_err_t ret;

    /* ---------- 1. 删除 LCD SPI IO ---------- */

    if (lcd_io_handle != NULL)
    {
        ret = esp_lcd_panel_io_del(lcd_io_handle);

        if (ret != ESP_OK)
        {
            // IO 删除失败，不能继续释放总线
            return BSP_SPI_HandleError(
                "LCD SPI IO deletion",
                ret
            );
        }

        lcd_io_handle = NULL;

        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "LCD SPI IO released"
        );
    }

    /* ---------- 2. 释放 SPI2 总线 ---------- */

    if (spi2_bus_initialized)
    {
        ret = spi_bus_free(LCD_SPI_HOST);

        if (ret != ESP_OK)
        {
            // 释放失败时保留总线状态
            return BSP_SPI_HandleError(
                "SPI2 bus release",
                ret
            );
        }

        spi2_bus_initialized = false;

        Platform_LogInfo(
            BSP_SPI_LOG_TAG,
            "SPI2 bus released"
        );
    }

    /* ---------- 3. 资源释放完成 ---------- */

    return PROJECT_OK;
}