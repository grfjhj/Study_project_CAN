#include "bsp_touch.h"

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_err.h"

#include "platform_log.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* ==================== 触摸屏 GPIO 定义 ==================== */

#define TOUCH_CLK_GPIO             GPIO_NUM_42
#define TOUCH_CS_GPIO              GPIO_NUM_0
#define TOUCH_DIN_GPIO             GPIO_NUM_2
#define TOUCH_DO_GPIO              GPIO_NUM_41

/* ==================== 软件 SPI 时序参数 ==================== */

// 软件 SPI 半周期延时
#define TOUCH_SPI_DELAY_US         1U

// ADC 有效数据位宽
#define TOUCH_ADC_MASK             0x0FFFU

// 16 位接收数据的右移位数
#define TOUCH_ADC_SHIFT            3U

/* ==================== 日志参数 ==================== */

#define BSP_TOUCH_LOG_TAG          "BSP_TOUCH"
#define BSP_TOUCH_LOG_BUFFER_SIZE  128U

/* ==================== 模块私有变量 ==================== */

static bool touch_initialized = false;


//记录 GPIO 初始化错误
static ProjectError_t Touch_HandleError(
    const char *operation,
    esp_err_t error)
{
    char log_buffer[BSP_TOUCH_LOG_BUFFER_SIZE];

    snprintf(
        log_buffer,
        sizeof(log_buffer),
        "%s failed, err=%s",
        operation,
        esp_err_to_name(error)
    );

    Platform_LogInfo(
        BSP_TOUCH_LOG_TAG,
        log_buffer
    );

    return PROJECT_ERR_UNAVAILABLE;
}

//设置软件 SPI 空闲电平
static esp_err_t Touch_SetIdle(void)
{
    esp_err_t cs_ret = gpio_set_level(
        TOUCH_CS_GPIO,
        1
    );

    esp_err_t clk_ret = gpio_set_level(
        TOUCH_CLK_GPIO,
        0
    );

    esp_err_t din_ret = gpio_set_level(
        TOUCH_DIN_GPIO,
        0
    );

    if (cs_ret != ESP_OK)
    {
        return cs_ret;
    }

    if (clk_ret != ESP_OK)
    {
        return clk_ret;
    }

    return din_ret;
}

//软件 SPI 发送一个字节，高位先发送
static esp_err_t Touch_WriteByte(uint8_t data)
{
    esp_err_t ret;

    for (uint8_t i = 0U; i < 8U; i++)
    {
        /* 设置当前发送位 */
        ret = gpio_set_level(
            TOUCH_DIN_GPIO,
            (data & 0x80U) ? 1 : 0
        );

        if (ret != ESP_OK)
        {
            return ret;
        }

        esp_rom_delay_us(TOUCH_SPI_DELAY_US);

        /* 上升沿，XPT2046 采样 DIN */
        ret = gpio_set_level(TOUCH_CLK_GPIO, 1);

        if (ret != ESP_OK)
        {
            return ret;
        }

        esp_rom_delay_us(TOUCH_SPI_DELAY_US);

        /* 下降沿 */
        ret = gpio_set_level(TOUCH_CLK_GPIO, 0);

        if (ret != ESP_OK)
        {
            return ret;
        }

        data <<= 1;
    }

    /* 后续时钟期间保持 DIN 为低电平 */
    return gpio_set_level(TOUCH_DIN_GPIO, 0);
}

//软件 SPI 接收 16 位数据，高位先接收
static esp_err_t Touch_ReadWord(uint16_t *out_data)
{
    uint16_t data = 0U;
    esp_err_t ret;

    for (uint8_t i = 0U; i < 16U; i++)
    {
        esp_rom_delay_us(TOUCH_SPI_DELAY_US);

        /* 时钟上升沿 */
        ret = gpio_set_level(TOUCH_CLK_GPIO, 1);

        if (ret != ESP_OK)
        {
            return ret;
        }

        esp_rom_delay_us(TOUCH_SPI_DELAY_US);

        /* 读取当前数据位 */
        data <<= 1;

        if (gpio_get_level(TOUCH_DO_GPIO) != 0)
        {
            data |= 0x01U;
        }

        /* 时钟下降沿，准备下一位 */
        ret = gpio_set_level(TOUCH_CLK_GPIO, 0);

        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    *out_data = data;

    return ESP_OK;
}

//初始化触摸屏软件 SPI
ProjectError_t BSP_Touch_Init(void)
{
      esp_err_t ret;

    if (touch_initialized)
    {
        return PROJECT_OK;
    }

    /* ---------- 1. 预设输出电平 ---------- */

    ret = Touch_SetIdle();

    if (ret != ESP_OK)
    {
        return Touch_HandleError(
            "Touch initial output level",
            ret
        );
    }
    gpio_config_t output_config = {
        .pin_bit_mask =
            (1ULL << TOUCH_CLK_GPIO) |
            (1ULL << TOUCH_CS_GPIO) |
            (1ULL << TOUCH_DIN_GPIO),

        .mode = GPIO_MODE_OUTPUT,

        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,

        .intr_type = GPIO_INTR_DISABLE,
    };

    ret = gpio_config(&output_config);

    if (ret != ESP_OK)
    {
        return Touch_HandleError(
            "Touch output GPIO initialization",
            ret
        );
    }

    /* ---------- 3. 配置输入引脚 ---------- */

    gpio_config_t input_config = {
        .pin_bit_mask = (1ULL << TOUCH_DO_GPIO),

        .mode = GPIO_MODE_INPUT,

        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,

        .intr_type = GPIO_INTR_DISABLE,
    };

    ret = gpio_config(&input_config);

    if (ret != ESP_OK)
    {
        (void)Touch_SetIdle();

        return Touch_HandleError(
            "Touch input GPIO initialization",
            ret
        );
    }

    /* ---------- 4. 确认软件 SPI 空闲电平 ---------- */

    ret = Touch_SetIdle();

    if (ret != ESP_OK)
    {
        return Touch_HandleError(
            "Touch idle level initialization",
            ret
        );
    }

    /* ---------- 5. 初始化完成 ---------- */

    touch_initialized = true;

    Platform_LogInfo(
        BSP_TOUCH_LOG_TAG,
        "Software SPI initialized, CLK=42 CS=0 DIN=2 DO=41"
    );

    return PROJECT_OK;
}

//读取一次 XPT2046 ADC 转换结果
ProjectError_t BSP_Touch_ReadADC(
    uint8_t command,
    uint16_t *out_value)
{
     esp_err_t ret;
    esp_err_t idle_ret;

    uint16_t raw_data = 0U;

    /* ---------- 1. 参数及初始化状态检查 ---------- */

    if (out_value == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!touch_initialized)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 拉低片选，开始通信 ---------- */

    ret = gpio_set_level(TOUCH_CS_GPIO, 0);

    if (ret != ESP_OK)
    {
        goto cleanup;
    }

    esp_rom_delay_us(TOUCH_SPI_DELAY_US);

    /* ---------- 3. 发送 8 位控制命令 ---------- */

    ret = Touch_WriteByte(command);

    if (ret != ESP_OK)
    {
        goto cleanup;
    }

    /* ---------- 4. 读取 16 位转换数据 ---------- */

    ret = Touch_ReadWord(&raw_data);

cleanup:

    /* ---------- 5. 无论成功与否都恢复空闲电平 ---------- */

    idle_ret = Touch_SetIdle();

    if (ret != ESP_OK || idle_ret != ESP_OK)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 6. 提取有效的 12 位 ADC 数据 ---------- */

    *out_value = (uint16_t)(
        (raw_data >> TOUCH_ADC_SHIFT) &
        TOUCH_ADC_MASK
    );

    return PROJECT_OK;
}

