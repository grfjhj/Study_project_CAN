#include "device_touch.h"
#include "device_lcd.h"

#include "bsp_touch.h"
#include "platform_log.h"

#include <stddef.h>
#include <stdio.h>

/* ==================== XPT2046 控制命令 ==================== */

// 12 位转换、差分模式、转换完成后掉电
#define TOUCH_CMD_X                 0xD0U
#define TOUCH_CMD_Y                 0x90U
#define TOUCH_CMD_Z1                0xB0U
#define TOUCH_CMD_Z2                0xC0U

/* ==================== ADC 参数 ==================== */

#define TOUCH_ADC_MAX               4095U

/* ==================== 固定触摸校准参数 ==================== */

// 是否交换原始 X、Y 轴
// 0：不交换
// 1：交换
#define TOUCH_SWAP_XY               0

// 校准采样点距离屏幕边缘的像素数
#define TOUCH_CAL_INSET             20

// 屏幕左侧校准位置对应的 ADC 原始值
#define TOUCH_CAL_X_LEFT            563

// 屏幕右侧校准位置对应的 ADC 原始值
#define TOUCH_CAL_X_RIGHT           3571

// 屏幕顶部校准位置对应的 ADC 原始值
#define TOUCH_CAL_Y_TOP             3532

// 屏幕底部校准位置对应的 ADC 原始值
#define TOUCH_CAL_Y_BOTTOM          559

/* ==================== 校准参数检查 ==================== */

#if (TOUCH_SWAP_XY != 0) && (TOUCH_SWAP_XY != 1)
#error "TOUCH_SWAP_XY must be 0 or 1"
#endif

#if (TOUCH_CAL_INSET < 0)
#error "TOUCH_CAL_INSET must not be negative"
#endif


/* ==================== 中值滤波参数 ==================== */

// 必须为非零奇数
#define TOUCH_SAMPLE_COUNT          5U

#if (TOUCH_SAMPLE_COUNT == 0U) || ((TOUCH_SAMPLE_COUNT % 2U) == 0U)
#error "TOUCH_SAMPLE_COUNT must be a positive odd number"
#endif

/* ==================== 触摸检测参数 ==================== */

// 按下阈值，后续根据本屏实测调整
#define TOUCH_PRESS_THRESHOLD       400U

// 松开阈值，低于按下阈值以减少状态抖动
#define TOUCH_RELEASE_THRESHOLD     200U

#if TOUCH_RELEASE_THRESHOLD >= TOUCH_PRESS_THRESHOLD
#error "Touch release threshold must be lower than press threshold"
#endif

/* ==================== 调试日志参数 ==================== */

#define TOUCH_LOG_TAG               "DEVICE_TOUCH"
#define TOUCH_LOG_BUFFER_SIZE       160U

// 1：开启原始触摸调试日志
// 0：关闭原始触摸调试日志
#define TOUCH_RAW_DEBUG_ENABLE      1

// 原始数据日志最小输出间隔
#define TOUCH_RAW_LOG_PERIOD_MS     200U

// 1：开启映射坐标调试日志
// 0：关闭映射坐标调试日志
#define TOUCH_POINT_DEBUG_ENABLE    1

// 映射坐标日志最小输出间隔
#define TOUCH_POINT_LOG_PERIOD_MS   200U

/* ==================== 模块私有变量 ==================== */

// 设备初始化状态
static bool touch_initialized = false;

// 上一次有效的按压状态
static bool touch_pressed = false;

//判断当前触摸状态
static ProjectError_t Touch_IsPressed(
    bool previous_pressed,
    bool *out_pressed,
    uint16_t *out_z1,
    uint16_t *out_z2)
{
      ProjectError_t ret;

    uint16_t z1 = 0U;
    uint16_t z2 = 0U;

    /* ---------- 1. 读取 Z1 ---------- */

    ret = BSP_Touch_ReadADC(
        TOUCH_CMD_Z1,
        &z1
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 2. 读取 Z2 ---------- */

    ret = BSP_Touch_ReadADC(
        TOUCH_CMD_Z2,
        &z2
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 3. 输出原始压力通道数据 ---------- */

    *out_z1 = z1;
    *out_z2 = z2;

    /* ---------- 4. 排除明显异常的采样结果 ---------- */

    if (z1 == 0U ||
        z1 >= TOUCH_ADC_MAX ||
        z2 == 0U ||
        z2 < z1)
    {
        *out_pressed = false;

        return PROJECT_OK;
    }

    /* ---------- 5. 计算触摸强度 ---------- */

    uint32_t pressure =
        (uint32_t)z1 +
        TOUCH_ADC_MAX -
        (uint32_t)z2;

    /* ---------- 6. 根据上一次状态选择判断阈值 ---------- */

    uint32_t threshold = previous_pressed
        ? TOUCH_RELEASE_THRESHOLD
        : TOUCH_PRESS_THRESHOLD;

    *out_pressed = (pressure >= threshold);

    return PROJECT_OK;
}

//对固定数量的采样数据进行插入排序并返回中值
static uint16_t Touch_GetMedian(
    uint16_t samples[TOUCH_SAMPLE_COUNT])
{
     for (size_t i = 1U; i < TOUCH_SAMPLE_COUNT; i++)
    {
        uint16_t current = samples[i];

        size_t j = i;

        while (j > 0U && samples[j - 1U] > current)
        {
            samples[j] = samples[j - 1U];

            j--;
        }

        samples[j] = current;
    }

    return samples[TOUCH_SAMPLE_COUNT / 2U];
}

//将单轴 ADC 原始值映射到屏幕像素坐标
static ProjectError_t Touch_MapAxis(
    uint16_t raw_value,
    int32_t raw_start,
    int32_t raw_end,
    uint16_t screen_size,
    uint16_t *out_pixel)
{
    /* ---------- 1. 检查输出指针 ---------- */

    if (out_pixel == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 2. 检查校准参数 ---------- */

    if (raw_start < 0 ||
        raw_end < 0 ||
        raw_start > (int32_t)TOUCH_ADC_MAX ||
        raw_end > (int32_t)TOUCH_ADC_MAX ||
        raw_start == raw_end)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }
     /* ---------- 3. 计算屏幕坐标范围 ---------- */

    int32_t pixel_max = (int32_t)screen_size - 1;

    int32_t pixel_start = TOUCH_CAL_INSET;

    int32_t pixel_end = pixel_max - TOUCH_CAL_INSET;

    if (pixel_end <= pixel_start)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 4. 计算 ADC 范围和像素范围 ---------- */

    int32_t raw_range = raw_end - raw_start;

    int32_t pixel_range = pixel_end - pixel_start;

    /* ---------- 5. 线性映射 ---------- */

    int32_t pixel =
        pixel_start +
        ((int32_t)raw_value - raw_start) *
        pixel_range / raw_range;

    /* ---------- 6. 坐标边界限制 ---------- */

    if (pixel < 0)
    {
        pixel = 0;
    }
    else if (pixel > pixel_max)
    {
        pixel = pixel_max;
    }

    /* ---------- 7. 输出映射结果 ---------- */

    *out_pixel = (uint16_t)pixel;

    return PROJECT_OK;
}


//输出原始触摸调试日志
static void Touch_LogRaw(
    const DeviceTouchRaw_t *raw,
    uint16_t z1,
    uint16_t z2)
{
    #if TOUCH_RAW_DEBUG_ENABLE

    static bool log_started = false;
    static bool last_pressed = false;

    static uint64_t last_log_ms = 0U;

    uint64_t now_ms = Platform_GetUptimeMs();

    bool state_changed =
        (raw->pressed != last_pressed);

    /* 状态变化时立即输出，其余情况限频输出 */
    if (log_started &&
        !state_changed &&
        (now_ms - last_log_ms < TOUCH_RAW_LOG_PERIOD_MS))
    {
        return;
    }

    uint32_t pressure =
        (uint32_t)z1 +
        TOUCH_ADC_MAX -
        (uint32_t)z2;

    char log_buffer[TOUCH_LOG_BUFFER_SIZE];

    snprintf(
        log_buffer,
        sizeof(log_buffer),
        "pressed=%u raw_x=%u raw_y=%u "
        "z1=%u z2=%u pressure=%u",
        (unsigned int)raw->pressed,
        (unsigned int)raw->raw_x,
        (unsigned int)raw->raw_y,
        (unsigned int)z1,
        (unsigned int)z2,
        (unsigned int)pressure
    );

    Platform_LogInfo(
        TOUCH_LOG_TAG,
        log_buffer
    );

    last_pressed = raw->pressed;
    last_log_ms = now_ms;
    log_started = true;

#else

    (void)raw;
    (void)z1;
    (void)z2;

#endif
}

//输出触摸原始坐标及映射坐标
static void Touch_LogPoint(
    const DeviceTouchRaw_t *raw,
    const DeviceTouchPoint_t *point)
{
    #if TOUCH_POINT_DEBUG_ENABLE

    static bool log_started = false;
    static bool last_pressed = false;

    static uint64_t last_log_ms = 0U;

    uint64_t now_ms = Platform_GetUptimeMs();

    bool state_changed =
        (point->pressed != last_pressed);

    /* ---------- 1. 状态变化立即输出 ---------- */

    if (!state_changed)
    {
        if (!point->pressed)
        {
            return;
        }

        if (log_started &&
            (now_ms - last_log_ms <
             TOUCH_POINT_LOG_PERIOD_MS))
        {
            return;
        }
    }

    /* ---------- 2. 输出坐标日志 ---------- */

    char log_buffer[TOUCH_LOG_BUFFER_SIZE];

    snprintf(
        log_buffer,
        sizeof(log_buffer),
        "pressed=%u raw=(%u,%u) point=(%u,%u)",
        (unsigned int)point->pressed,
        (unsigned int)raw->raw_x,
        (unsigned int)raw->raw_y,
        (unsigned int)point->x,
        (unsigned int)point->y
    );

    Platform_LogInfo(
        TOUCH_LOG_TAG,
        log_buffer
    );

    /* ---------- 3. 更新日志状态 ---------- */

    last_pressed = point->pressed;
    last_log_ms = now_ms;
    log_started = true;

#else

    (void)raw;
    (void)point;

#endif
}

//初始化 XPT2046 触摸设备
ProjectError_t Device_Touch_Init(void)
{
    ProjectError_t ret;

    if (touch_initialized)
    {
        return PROJECT_OK;
    }

    /* ---------- 1. 初始化底层软件 SPI ---------- */

    ret = BSP_Touch_Init();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            TOUCH_LOG_TAG,
            "BSP touch initialization failed"
        );

        return ret;
    }

    /* ---------- 2. 初始化触摸状态 ---------- */

    touch_pressed = false;

    touch_initialized = true;

    /* ---------- 3. 输出初始化日志 ---------- */

    Platform_LogInfo(
        TOUCH_LOG_TAG,
        "XPT2046 initialized, 12-bit ADC, polling mode"
    );

    return PROJECT_OK;
}

//读取触摸状态以及滤波后的原始坐标
ProjectError_t Device_Touch_ReadRaw(
    DeviceTouchRaw_t *out_raw)
{
    ProjectError_t ret;

    bool pressed = false;

    uint16_t z1 = 0U;
    uint16_t z2 = 0U;

    uint16_t x_samples[TOUCH_SAMPLE_COUNT];
    uint16_t y_samples[TOUCH_SAMPLE_COUNT];

    /* ---------- 1. 检查输出指针 ---------- */

    if (out_raw == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 默认输出松开状态，防止沿用上一次坐标 */
    *out_raw = (DeviceTouchRaw_t){0};

    /* ---------- 2. 检查初始化状态 ---------- */

    if (!touch_initialized)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 3. 第一次检查触摸状态 ---------- */

    ret = Touch_IsPressed(
        touch_pressed,
        &pressed,
        &z1,
        &z2
    );

    if (ret != PROJECT_OK)
    {
        goto read_failed;
    }

    /* ---------- 4. 未按下时直接返回 ---------- */

    if (!pressed)
    {
        touch_pressed = false;

        Touch_LogRaw(
            out_raw,
            z1,
            z2
        );

        return PROJECT_OK;
    }

    /* ---------- 5. 连续读取 5 组 X、Y 坐标 ---------- */

    for (size_t i = 0U; i < TOUCH_SAMPLE_COUNT; i++)
    {
        ret = BSP_Touch_ReadADC(
            TOUCH_CMD_X,
            &x_samples[i]
        );

        if (ret != PROJECT_OK)
        {
            goto read_failed;
        }

        ret = BSP_Touch_ReadADC(
            TOUCH_CMD_Y,
            &y_samples[i]
        );

        if (ret != PROJECT_OK)
        {
            goto read_failed;
        }
    }

    /* ---------- 6. 分别计算 X、Y 中值 ---------- */

    uint16_t raw_x = Touch_GetMedian(x_samples);

    uint16_t raw_y = Touch_GetMedian(y_samples);

    /* ---------- 7. 再次确认触摸状态 ---------- */

    ret = Touch_IsPressed(
        true,
        &pressed,
        &z1,
        &z2
    );

    if (ret != PROJECT_OK)
    {
        goto read_failed;
    }

    /* 采样过程中已经松开，丢弃本次坐标 */
    if (!pressed)
    {
        touch_pressed = false;

        Touch_LogRaw(
            out_raw,
            z1,
            z2
        );

        return PROJECT_OK;
    }

    /* ---------- 8. 更新有效触摸结果 ---------- */

    touch_pressed = true;

    out_raw->pressed = true;
    out_raw->raw_x = raw_x;
    out_raw->raw_y = raw_y;

    /* ---------- 9. 输出调试日志 ---------- */

    Touch_LogRaw(
        out_raw,
        z1,
        z2
    );

    return PROJECT_OK;

read_failed:

    /* 底层读取失败，清除历史按压状态 */
    touch_pressed = false;

    return ret;
}

//读取经过固定校准的横屏触摸坐标
ProjectError_t Device_Touch_ReadPoint(
    DeviceTouchPoint_t *out_point)
{
    ProjectError_t ret;

    DeviceTouchRaw_t raw = {0};

    uint16_t width = 0U;
    uint16_t height = 0U;

    uint16_t raw_x = 0U;
    uint16_t raw_y = 0U;

    uint16_t pixel_x = 0U;
    uint16_t pixel_y = 0U;

    /* ---------- 1. 检查输出指针 ---------- */

    if (out_point == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* 默认输出松开状态 */
    *out_point = (DeviceTouchPoint_t){0};

    /* ---------- 2. 读取滤波后的原始坐标 ---------- */

    ret = Device_Touch_ReadRaw(&raw);

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 3. 未按下时直接返回 ---------- */

    if (!raw.pressed)
    {
        Touch_LogPoint(
            &raw,
            out_point
        );

        return PROJECT_OK;
    }

    /* ---------- 4. 获取当前 LCD 尺寸 ---------- */

    ret = Device_LCD_GetSize(
        &width,
        &height
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }
    /* ---------- 5. 根据横屏方向交换坐标轴 ---------- */

#if TOUCH_SWAP_XY

    raw_x = raw.raw_y;
    raw_y = raw.raw_x;

#else

    raw_x = raw.raw_x;
    raw_y = raw.raw_y;

#endif

    /* ---------- 6. 映射 X 坐标 ---------- */

    ret = Touch_MapAxis(
        raw_x,
        TOUCH_CAL_X_LEFT,
        TOUCH_CAL_X_RIGHT,
        width,
        &pixel_x
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 7. 映射 Y 坐标 ---------- */

    ret = Touch_MapAxis(
        raw_y,
        TOUCH_CAL_Y_TOP,
        TOUCH_CAL_Y_BOTTOM,
        height,
        &pixel_y
    );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    /* ---------- 8. 统一更新有效坐标 ---------- */

    out_point->pressed = true;

    out_point->x = pixel_x;
    out_point->y = pixel_y;

    /* ---------- 9. 输出映射坐标日志 ---------- */

    Touch_LogPoint(
        &raw,
        out_point
    );

    return PROJECT_OK;
}

//判断固定触摸校准参数是否已配置
bool Device_Touch_IsCalibrated(void)
{
    /* ---------- 1. 检查 X 轴校准参数 ---------- */

    if (TOUCH_CAL_X_LEFT < 0 ||
        TOUCH_CAL_X_RIGHT < 0 ||
        TOUCH_CAL_X_LEFT > (int32_t)TOUCH_ADC_MAX ||
        TOUCH_CAL_X_RIGHT > (int32_t)TOUCH_ADC_MAX ||
        TOUCH_CAL_X_LEFT == TOUCH_CAL_X_RIGHT)
    {
        return false;
    }

    /* ---------- 2. 检查 Y 轴校准参数 ---------- */

    if (TOUCH_CAL_Y_TOP < 0 ||
        TOUCH_CAL_Y_BOTTOM < 0 ||
        TOUCH_CAL_Y_TOP > (int32_t)TOUCH_ADC_MAX ||
        TOUCH_CAL_Y_BOTTOM > (int32_t)TOUCH_ADC_MAX ||
        TOUCH_CAL_Y_TOP == TOUCH_CAL_Y_BOTTOM)
    {
        return false;
    }

    return true;
}