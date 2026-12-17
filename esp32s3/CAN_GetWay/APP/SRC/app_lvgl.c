#include "app_lvgl.h"

#include "device_lcd.h"
#include "device_touch.h"
#include "service_data.h"
#include "service_monitor.h"
#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lvgl.h"

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <inttypes.h>

/* ==================== 任务参数 ==================== */

#define LVGL_TASK_STACK_SIZE       8192U
#define LVGL_TASK_PRIORITY         4U
#define LVGL_TASK_CORE             0

#define LVGL_HANDLER_PERIOD_MS     5U       //	LVGL 内部处理周期
#define LVGL_UPDATE_PERIOD_MS      100U     
#define LVGL_LOG_PERIOD_MS         1000U

/* ==================== 显示参数 ==================== */

#define LVGL_LOG_TAG               "LVGL"
#define LVGL_LOG_BUFFER_SIZE       256U
#define LVGL_BUFFER_LINES          20U

/* ==================== LVGL 触摸参数 ==================== */

// 触摸输入设备读取周期
#define LVGL_TOUCH_READ_PERIOD_MS       20U

// 触摸读取异常日志间隔
#define LVGL_TOUCH_ERROR_LOG_MS         1000U

// 触摸测试页面坐标显示更新周期
#define LVGL_TOUCH_LABEL_PERIOD_MS      50U

// 校准十字标记长度
#define LVGL_TOUCH_CROSS_SIZE           17

// 校准十字标记线宽
#define LVGL_TOUCH_CROSS_WIDTH          3

/* ==================== 界面颜色 ==================== */

#define LVGL_COLOR_BG              0x101820U
#define LVGL_COLOR_PANEL           0x203040U
#define LVGL_COLOR_TEXT            0xFFFFFFU
#define LVGL_COLOR_SECONDARY       0xA0B4C8U
#define LVGL_COLOR_ACCENT          0x00D4AAU
#define LVGL_COLOR_RED             0xFF0000U
#define LVGL_COLOR_GREEN           0x00FF00U
#define LVGL_COLOR_BLUE            0x0000FFU
#define LVGL_COLOR_WHITE           0xFFFFFFU

/* ==================== LVGL 刷新统计 ==================== */

typedef struct
{
    uint32_t flush_count;           //LVGL 刷新回调进入次数
    uint32_t flush_ready_count;     //刷新完成确认次数
    uint32_t flush_success_count;   //DMA 正常传输完成次数
    uint32_t flush_error_count;     //刷新失败次数

} LvglFlushStats_t;

/* ==================== 界面更新统计 ==================== */

typedef struct
{
    uint32_t update_count;
    uint32_t completed_count;
    uint32_t read_count;
    uint32_t no_data_count;
    uint32_t timeout_count;
    uint32_t error_count;

    uint32_t last_update_count;
    uint32_t last_completed_count;
    uint32_t last_flush_count;
    uint64_t last_stats_ms;
} LvglUiStats_t;

/* ==================== 模块私有变量 ==================== */

static TaskHandle_t lvgl_task_handle = NULL;

// LVGL 已注册的 DMA 缓冲区信息
static uint16_t *lvgl_dma_buffer = NULL;

static size_t lvgl_dma_size_bytes = 0U;

// LCD 逻辑分辨率
static uint16_t lvgl_screen_width = 0U;
static uint16_t lvgl_screen_height = 0U;

// 刷新统计
static LvglFlushStats_t lvgl_flush_stats = {0};
// 刷新失败后，在下一轮 LVGL 处理前重新请求绘制
static bool lvgl_redraw_pending = false;

// 动态控件及统计仅由 LvglTask 使用
static lv_obj_t *value_label = NULL;
static lv_obj_t *sequence_label = NULL;
static lv_obj_t *frequency_label = NULL;
static lv_obj_t *dynamic_block = NULL;

static LvglUiStats_t lvgl_ui_stats = {0};
static bool lvgl_update_pending = false;
static uint8_t lvgl_color_index = 0U;

/* ==================== LVGL 触摸相关变量 ==================== */

// LVGL 触摸输入设备
static lv_indev_t *lvgl_touch_indev = NULL;

// 主页面
static lv_obj_t *lvgl_main_screen = NULL;

// 触摸测试页面
static lv_obj_t *lvgl_touch_screen = NULL;

// 触摸坐标显示标签
static lv_obj_t *lvgl_touch_label = NULL;

// 固定校准参数是否有效
static bool lvgl_touch_calibrated = false;

// 最近一次有效的触摸坐标
static lv_point_t lvgl_last_touch_point = {0};

// 当前是否处于有效按压状态
static bool lvgl_touch_pressed = false;


/* ==================== 私有函数声明 ==================== */

static uint32_t Lvgl_TickGet(void);

static ProjectError_t Lvgl_DisplayInit(void);

static ProjectError_t Lvgl_TouchInit(void);

static void Lvgl_TouchReadCallback(
    lv_indev_t *indev,
    lv_indev_data_t *data
);

static ProjectError_t Lvgl_CreateTouchCross(
    lv_obj_t *parent,
    int32_t x,
    int32_t y
);

static ProjectError_t Lvgl_CreateTouchScreen(void);

static void Lvgl_TouchButtonEvent(
    lv_event_t *event
);

static void Lvgl_UpdateTouchLabel(void);

static void Lvgl_FlushCallback(
    lv_display_t *display,
    const lv_area_t *area,
    uint8_t *px_map
);

static ProjectError_t Lvgl_CreateWidgets(void);

static void Lvgl_UpdateWidgets(void);

static void Lvgl_LogStats(void);

static void LvglTask(void *arg);

//LVGL 时基
static uint32_t Lvgl_TickGet(void)
{
    return (uint32_t)Platform_GetUptimeMs();
}

//LVGL 显示设备初始化
static ProjectError_t Lvgl_DisplayInit(void)
{
     ProjectError_t ret;

    uint16_t width = 0U;
    uint16_t height = 0U;

    uint16_t *dma_buffer = NULL;
    size_t dma_size_bytes = 0U;

    char log_buffer[LVGL_LOG_BUFFER_SIZE];
    /* ---------- 1. 记录 LCD 初始化前内存 ---------- */

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "Before LCD initialization"
    );

    Service_Monitor_LogHeapStats();

     /* ---------- 2. 初始化 LCD 及 DMA 资源 ---------- */

    ret = Device_LCD_Init();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LCD initialization failed"
        );

        return ret;
    }

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "After LCD initialization"
    );

    Service_Monitor_LogHeapStats();
     /* ---------- 3. 获取 LCD 逻辑分辨率 ---------- */

    ret = Device_LCD_GetSize(
        &width,
        &height
    );

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LCD resolution acquisition failed"
        );

        return ret;
    }

    if (width == 0U ||
        height == 0U)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Invalid LCD resolution"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 4. 获取已有 DMA 缓冲区 ---------- */

    ret = Device_LCD_GetDmaBuffer(
        &dma_buffer,
        &dma_size_bytes
    );

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "DMA buffer acquisition failed"
        );

        return ret;
    }

    /* ---------- 5. 检查 DMA 缓冲区 ---------- */

    size_t expected_size =
    (size_t)width * LVGL_BUFFER_LINES * sizeof(uint16_t);

    if (dma_buffer == NULL ||
        dma_size_bytes != expected_size ||
        dma_size_bytes > UINT32_MAX ||
        ((uintptr_t)dma_buffer % LV_DRAW_BUF_ALIGN) != 0U)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Invalid DMA buffer size or alignment"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }
    /* ---------- 6. 创建 LVGL 显示对象 ---------- */

    lv_display_t *display = lv_display_create(
        (int32_t)width,
        (int32_t)height
    );

    if (display == NULL)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LVGL display creation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 7. 设置 RGB565 颜色格式 ---------- */

    lv_display_set_color_format(
        display,
        LV_COLOR_FORMAT_RGB565
    );
    /* ---------- 8. 注册单块 DMA 绘图缓冲区 ---------- */

    lv_display_set_buffers(
        display,
        dma_buffer,
        NULL,
        (uint32_t)dma_size_bytes,
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );
    lvgl_dma_buffer = dma_buffer;
    lvgl_dma_size_bytes = dma_size_bytes;

    lvgl_screen_width = width;
    lvgl_screen_height = height;

    /* ---------- 9. 注册局部刷新回调 ---------- */

    lv_display_set_flush_cb(
        display,
        Lvgl_FlushCallback
    );

    /* ---------- 10. 设置默认显示设备 ---------- */

    lv_display_set_default(display);

    /* ---------- 11. 输出显示参数 ---------- */

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Resolution=%ux%u Format=RGB565 "
        "Buffer=%p Size=%zu B "
        "Count=1 Mode=PARTIAL",
        (unsigned int)width,
        (unsigned int)height,
        (void *)dma_buffer,
        dma_size_bytes
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            log_buffer
        );
    }
    else
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Display information formatting failed"
        );
    }

     /* ---------- 12. 记录 LVGL 注册后内存 ---------- */

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "After LVGL buffer registration"
    );

    Service_Monitor_LogHeapStats();

    /* ---------- 13. 开启 LCD 背光 ---------- */

    ret = Device_LCD_BacklightSet(true);

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LCD backlight enable failed"
        );

        lv_display_delete(display);

        return ret;
    }

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "LVGL display initialization completed"
    );

    return PROJECT_OK;
}

//初始化 XPT2046 并注册 LVGL 输入设备
static ProjectError_t Lvgl_TouchInit(void)
{
     ProjectError_t ret;

    /* ---------- 1. 初始化触摸设备 ---------- */

    ret = Device_Touch_Init();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Touch device initialization failed"
        );

        return ret;
    }
    /* ---------- 2. 检查固定校准参数 ---------- */

    lvgl_touch_calibrated =
        Device_Touch_IsCalibrated();

    if (lvgl_touch_calibrated)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Fixed touch calibration configured"
        );
    }
    else
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Touch calibration unavailable, raw sampling mode"
        );
    }
      /* ---------- 3. 获取 LVGL 默认显示设备 ---------- */

    lv_display_t *display = lv_display_get_default();

    if (display == NULL)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Default LVGL display unavailable"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 4. 创建 LVGL 输入设备 ---------- */

    lvgl_touch_indev = lv_indev_create();

    if (lvgl_touch_indev == NULL)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LVGL input device creation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 5. 设置输入设备类型 ---------- */

    lv_indev_set_type(
        lvgl_touch_indev,
        LV_INDEV_TYPE_POINTER
    );

    /* ---------- 6. 绑定当前显示设备 ---------- */

    lv_indev_set_display(
        lvgl_touch_indev,
        display
    );

    /* ---------- 7. 注册触摸读取回调 ---------- */

    lv_indev_set_read_cb(
        lvgl_touch_indev,
        Lvgl_TouchReadCallback
    );

    /* ---------- 8. 设置触摸读取周期 ---------- */

    lv_timer_t *read_timer =
        lv_indev_get_read_timer(lvgl_touch_indev);

    if (read_timer == NULL)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LVGL input read timer unavailable"
        );

        lv_indev_delete(lvgl_touch_indev);

        lvgl_touch_indev = NULL;

        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_timer_set_period(
        read_timer,
        LVGL_TOUCH_READ_PERIOD_MS
    );

    /* ---------- 9. 初始化触摸状态 ---------- */

    lvgl_last_touch_point.x = 0;
    lvgl_last_touch_point.y = 0;

    lvgl_touch_pressed = false;

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "LVGL pointer input initialized, period=20ms"
    );

    return PROJECT_OK;
}

//LVGL 触摸输入设备读取回调
static void Lvgl_TouchReadCallback(
    lv_indev_t *indev,
    lv_indev_data_t *data)
{
    static uint64_t last_error_ms = 0U;
    static bool error_logged = false;

    ProjectError_t ret;

    DeviceTouchPoint_t point = {0};

    /* ---------- 1. 默认返回上一次坐标及松开状态 ---------- */

    data->point = lvgl_last_touch_point;

    data->state = LV_INDEV_STATE_RELEASED;

    data->continue_reading = false;
    /* ---------- 2. 未校准时仅采集原始坐标 ---------- */

    if (!lvgl_touch_calibrated)
    {
        DeviceTouchRaw_t raw = {0};

        ret = Device_Touch_ReadRaw(&raw);

        lvgl_touch_pressed = false;

        if (ret == PROJECT_OK)
        {
            error_logged = false;

            return;
        }
    }
    else
    {
        /* ---------- 3. 读取固定校准后的屏幕坐标 ---------- */

        ret = Device_Touch_ReadPoint(&point);
    }

    /* ---------- 4. 处理触摸读取异常 ---------- */

    if (ret != PROJECT_OK)
    {
        uint64_t now_ms = Platform_GetUptimeMs();

        if (!error_logged ||
            now_ms - last_error_ms >= LVGL_TOUCH_ERROR_LOG_MS)
        {
            char log_buffer[96];

            snprintf(
                log_buffer,
                sizeof(log_buffer),
                "Touch read failed, ret=%d",
                (int)ret
            );

            Platform_LogInfo(
                LVGL_LOG_TAG,
                log_buffer
            );

            last_error_ms = now_ms;
            error_logged = true;
        }

        /* 读取异常时取消正在进行的点击 */
        if (lvgl_touch_pressed)
        {
            lv_indev_wait_release(indev);
        }

        lvgl_touch_pressed = false;

        return;
    }

    error_logged = false;

    /* ---------- 5. 处理正常松开 ---------- */

    if (!point.pressed)
    {
        lvgl_touch_pressed = false;

        return;
    }

    /* ---------- 6. 保存最近一次有效坐标 ---------- */

    lvgl_last_touch_point.x = (int32_t)point.x;

    lvgl_last_touch_point.y = (int32_t)point.y;

    lvgl_touch_pressed = true;

    /* ---------- 7. 输出 LVGL 按压状态 ---------- */

    data->point = lvgl_last_touch_point;

    data->state = LV_INDEV_STATE_PRESSED;
}

//LVGL 局部刷新回调
static void Lvgl_FlushCallback(
    lv_display_t *display,
    const lv_area_t *area,
    uint8_t *px_map)
{
    ProjectError_t ret = PROJECT_ERR_INVALID_ARG;

    /* ---------- 1. 检查显示对象 ---------- */

    if (display == NULL)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Invalid LVGL display"
        );

        return;
    }

    lvgl_flush_stats.flush_count++;
    /* ---------- 2. 检查刷新区域及像素指针 ---------- */

    if (area == NULL ||
        px_map == NULL ||
        lvgl_dma_buffer == NULL ||
        lvgl_dma_size_bytes == 0U)
    {
        goto flush_finish;
    }

    /* ---------- 3. 检查 DMA 缓冲区地址 ---------- */

    if (px_map != (uint8_t *)lvgl_dma_buffer)
    {
        goto flush_finish;
    }

    /* ---------- 4. 检查刷新区域边界 ---------- */

    if (area->x1 < 0 ||
        area->y1 < 0 ||
        area->x2 < area->x1 ||
        area->y2 < area->y1 ||
        area->x2 >= (int32_t)lvgl_screen_width ||
        area->y2 >= (int32_t)lvgl_screen_height)
    {
        goto flush_finish;
    }

    /* ---------- 5. 计算实际刷新宽高 ---------- */

    int width =
        (int)(area->x2 - area->x1 + 1);

    int height =
        (int)(area->y2 - area->y1 + 1);

    size_t pixel_count =
        (size_t)width * (size_t)height;

    /* ---------- 6. 检查像素容量 ---------- */

    if (pixel_count == 0U ||
        pixel_count >
            lvgl_dma_size_bytes / sizeof(uint16_t))
    {
        goto flush_finish;
    }

    /* ---------- 7. RGB565 原地字节序转换 ---------- */

    lv_draw_sw_rgb565_swap(
        px_map,
        (uint32_t)pixel_count
    ); /* ---------- 8. 提交 LCD 局部刷新 ---------- */

    ret = Device_LCD_FlushRect(
        (int)area->x1,
        (int)area->y1,
        width,
        height,
        (const uint16_t *)px_map
    );

    /* ---------- 9. 统一处理刷新结果 ---------- */

flush_finish:

    if (ret == PROJECT_OK)
    {
        lvgl_flush_stats.flush_success_count++;
    }
    else
    {
        lvgl_flush_stats.flush_error_count++;

        // 本次刷新失败，后续重新请求绘制
        lvgl_redraw_pending = true;

        /* 确认 DMA 已停止访问绘图缓冲区 */

        ProjectError_t idle_ret;

        do
        {
            idle_ret = Device_LCD_EnsureBufferIdle();

            if (idle_ret == PROJECT_ERR_UNAVAILABLE)
            {
                // 设备资源异常，避免空循环占用 CPU
                vTaskDelay(pdMS_TO_TICKS(100U));
            }

        } while (idle_ret != PROJECT_OK);
    }

    // 归还缓冲区前记录本次是否为最后一个分块
    bool is_last = lv_display_flush_is_last(display);

    lv_display_flush_ready(display);

    lvgl_flush_stats.flush_ready_count++;

    // 同一轮的多个分块只计一次，失败时等重绘成功再计数
    if (is_last && lvgl_update_pending && !lvgl_redraw_pending)
    {
        lvgl_ui_stats.completed_count++;
        lvgl_update_pending = false;
    }
}

//在指定坐标创建固定校准十字标记
static ProjectError_t Lvgl_CreateTouchCross(
    lv_obj_t *parent,
    int32_t x,
    int32_t y)
{
     if (parent == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 1. 创建横线及竖线 ---------- */

    lv_obj_t *horizontal = lv_obj_create(parent);

    lv_obj_t *vertical = lv_obj_create(parent);

    if (horizontal == NULL || vertical == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 配置横线 ---------- */

    lv_obj_set_size(
        horizontal,
        LVGL_TOUCH_CROSS_SIZE,
        LVGL_TOUCH_CROSS_WIDTH
    );

    lv_obj_set_pos(
        horizontal,
        x - LVGL_TOUCH_CROSS_SIZE / 2,
        y - LVGL_TOUCH_CROSS_WIDTH / 2
    );

    /* ---------- 3. 配置竖线 ---------- */

    lv_obj_set_size(
        vertical,
        LVGL_TOUCH_CROSS_WIDTH,
        LVGL_TOUCH_CROSS_SIZE
    );

    lv_obj_set_pos(
        vertical,
        x - LVGL_TOUCH_CROSS_WIDTH / 2,
        y - LVGL_TOUCH_CROSS_SIZE / 2
    );

    /* ---------- 4. 统一设置标记样式 ---------- */

    lv_obj_t *lines[] = {
        horizontal,
        vertical
    };

    for (size_t i = 0U; i < 2U; i++)
    {
        lv_obj_set_style_bg_color(
            lines[i],
            lv_color_hex(LVGL_COLOR_ACCENT),
            0
        );

        lv_obj_set_style_bg_opa(
            lines[i],
            LV_OPA_COVER,
            0
        );

        lv_obj_set_style_border_width(
            lines[i],
            0,
            0
        );

        lv_obj_set_style_radius(
            lines[i],
            0,
            0
        );

        lv_obj_set_style_pad_all(
            lines[i],
            0,
            0
        );

        lv_obj_remove_flag(
            lines[i],
            LV_OBJ_FLAG_SCROLLABLE
        );

        lv_obj_remove_flag(
            lines[i],
            LV_OBJ_FLAG_CLICKABLE
        );
    }

    return PROJECT_OK;
}

//主页面和触摸测试页面的按钮事件
static void Lvgl_TouchButtonEvent(
    lv_event_t *event)
{
     lv_event_code_t code =
        lv_event_get_code(event);

    lv_obj_t *target_screen =
        (lv_obj_t *)lv_event_get_user_data(event);

    if (target_screen == NULL)
    {
        return;
    }

    bool enter_test =
        (target_screen == lvgl_touch_screen);

    switch (code)
    {
        case LV_EVENT_PRESSED:

            Platform_LogInfo(
                LVGL_LOG_TAG,
                enter_test
                    ? "TOUCH TEST pressed"
                    : "BACK pressed"
            );

            break;

        case LV_EVENT_RELEASED:

            Platform_LogInfo(
                LVGL_LOG_TAG,
                enter_test
                    ? "TOUCH TEST released"
                    : "BACK released"
            );

            break;

        case LV_EVENT_PRESS_LOST:

            Platform_LogInfo(
                LVGL_LOG_TAG,
                enter_test
                    ? "TOUCH TEST press lost"
                    : "BACK press lost"
            );

            break;

        case LV_EVENT_CLICKED:

            Platform_LogInfo(
                LVGL_LOG_TAG,
                enter_test
                    ? "TOUCH TEST clicked"
                    : "BACK clicked"
            );

            /* 切换到已经创建好的目标页面 */
            lv_screen_load(target_screen);

            /* 切页后清除上一页尚未完成的更新标记 */
            lvgl_update_pending = false;

            break;

        default:
            break;
    }
}

//创建触摸测试及固定校准采样页面
static ProjectError_t Lvgl_CreateTouchScreen(void)
{
     ProjectError_t ret;

    /* ---------- 1. 创建独立页面 ---------- */

    lvgl_touch_screen = lv_obj_create(NULL);

    if (lvgl_touch_screen == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_style_bg_color(
        lvgl_touch_screen,
        lv_color_hex(LVGL_COLOR_BG),
        0
    );

    lv_obj_set_style_bg_opa(
        lvgl_touch_screen,
        LV_OPA_COVER,
        0
    );

    lv_obj_set_style_text_color(
        lvgl_touch_screen,
        lv_color_hex(LVGL_COLOR_TEXT),
        0
    );

    lv_obj_set_style_pad_all(
        lvgl_touch_screen,
        0,
        0
    );

    lv_obj_set_style_border_width(
        lvgl_touch_screen,
        0,
        0
    );

    lv_obj_remove_flag(
        lvgl_touch_screen,
        LV_OBJ_FLAG_SCROLLABLE
    );

    /* ---------- 2. 创建页面标题 ---------- */

    lv_obj_t *title =
        lv_label_create(lvgl_touch_screen);

    if (title == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_label_set_text(
        title,
        lvgl_touch_calibrated
            ? "TOUCH TEST"
            : "RAW CALIBRATION"
    );

    lv_obj_set_style_text_color(
        title,
        lv_color_hex(LVGL_COLOR_ACCENT),
        0
    );

    lv_obj_align(
        title,
        LV_ALIGN_TOP_MID,
        0,
        36
    );

    /* ---------- 3. 创建坐标显示标签 ---------- */

    lvgl_touch_label =
        lv_label_create(lvgl_touch_screen);

    if (lvgl_touch_label == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_label_set_text(
        lvgl_touch_label,
        lvgl_touch_calibrated
            ? "X:---  Y:---"
            : "Read raw data from log"
    );

    lv_obj_set_width(
        lvgl_touch_label,
        280
    );

    lv_obj_set_style_text_align(
        lvgl_touch_label,
        LV_TEXT_ALIGN_CENTER,
        0
    );

    lv_obj_align(
        lvgl_touch_label,
        LV_ALIGN_TOP_MID,
        0,
        76
    );

    /* ---------- 4. 定义五个校准位置 ---------- */

    static const lv_point_t points[] =
    {
        { .x = 20,  .y = 20  },
        { .x = 299, .y = 20  },
        { .x = 160, .y = 120 },
        { .x = 20,  .y = 219 },
        { .x = 299, .y = 219 }
    };

    /* ---------- 5. 创建五个十字标记 ---------- */

    for (size_t i = 0U;
         i < sizeof(points) / sizeof(points[0]);
         i++)
    {
        ret = Lvgl_CreateTouchCross(
            lvgl_touch_screen,
            points[i].x,
            points[i].y
        );

        if (ret != PROJECT_OK)
        {
            return ret;
        }
    }

    /* ---------- 6. 未校准时只提供采样标记 ---------- */

    if (!lvgl_touch_calibrated)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Raw calibration screen created"
        );

        return PROJECT_OK;
    }

    /* ---------- 7. 创建返回按钮 ---------- */

    lv_obj_t *back_button =
        lv_button_create(lvgl_touch_screen);

    if (back_button == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_size(
        back_button,
        140,
        36
    );

    lv_obj_set_pos(
        back_button,
        90,
        160
    );

    lv_obj_set_style_bg_color(
        back_button,
        lv_color_hex(LVGL_COLOR_ACCENT),
        LV_STATE_DEFAULT
    );

    lv_obj_set_style_bg_color(
        back_button,
        lv_color_hex(0x008C73U),
        LV_STATE_PRESSED
    );

    lv_obj_set_style_bg_opa(
        back_button,
        LV_OPA_COVER,
        0
    );

    lv_obj_set_style_radius(
        back_button,
        6,
        0
    );

    lv_obj_set_style_shadow_width(
        back_button,
        0,
        0
    );

    lv_obj_set_style_pad_all(
        back_button,
        0,
        0
    );

    /* ---------- 8. 创建返回按钮文字 ---------- */

    lv_obj_t *back_label =
        lv_label_create(back_button);

    if (back_label == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_label_set_text(
        back_label,
        "BACK"
    );

    lv_obj_set_style_text_color(
        back_label,
        lv_color_hex(LVGL_COLOR_BG),
        0
    );

    lv_obj_center(back_label);

    /* ---------- 9. 注册返回按钮事件 ---------- */

    if (lv_obj_add_event_cb(
            back_button,
            Lvgl_TouchButtonEvent,
            LV_EVENT_ALL,
            lvgl_main_screen) == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "Touch test screen created"
    );

    return PROJECT_OK;
}

/* ==================== 创建 LVGL 测试界面 ==================== */

static ProjectError_t Lvgl_CreateWidgets(void)
{
    lv_obj_t *screen = lv_screen_active();

    /* 保存当前主页面 */
    lvgl_main_screen = screen;

    /* 提前创建触摸测试页面，供按钮事件使用 */
    ProjectError_t ret = Lvgl_CreateTouchScreen();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Touch screen creation failed"
        );

        return ret;
    }

    if (screen == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_style_bg_color(screen, lv_color_hex(LVGL_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(LVGL_COLOR_TEXT), 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    /* ---------- 1. 标题和采样面板 ---------- */

    lv_obj_t *title = lv_label_create(screen);
    lv_obj_t *day_label = lv_label_create(screen);
    lv_obj_t *value_panel = lv_obj_create(screen);

    if (title == NULL || day_label == NULL || value_panel == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_label_set_text(title, "CAN GATEWAY");
    lv_obj_set_pos(title, 16, 12);
    lv_obj_set_style_text_color(title, lv_color_hex(LVGL_COLOR_ACCENT), 0);

    lv_label_set_text(day_label, "DAY 14");
    lv_obj_align(day_label, LV_ALIGN_TOP_RIGHT, -16, 12);

    lv_obj_set_pos(value_panel, 16, 38);
    lv_obj_set_size(value_panel, 288, 70);
    lv_obj_set_style_bg_color(value_panel, lv_color_hex(LVGL_COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(value_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(value_panel, 0, 0);
    lv_obj_set_style_radius(value_panel, 6, 0);
    lv_obj_set_style_pad_all(value_panel, 0, 0);
    lv_obj_remove_flag(value_panel, LV_OBJ_FLAG_SCROLLABLE);

    /* ---------- 2. 采样值、序号和完成频率 ---------- */

    lv_obj_t *value_title = lv_label_create(value_panel);
    value_label = lv_label_create(value_panel);
    sequence_label = lv_label_create(screen);
    frequency_label = lv_label_create(screen);

    if (value_title == NULL || value_label == NULL ||
        sequence_label == NULL || frequency_label == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_label_set_text(value_title, "SAMPLE VALUE");
    lv_obj_set_style_text_color(value_title, lv_color_hex(LVGL_COLOR_SECONDARY), 0);
    lv_obj_align(value_title, LV_ALIGN_TOP_MID, 0, 8);

    lv_label_set_text(value_label, "--");
    lv_obj_set_width(value_label, 180);
    lv_obj_set_style_text_align(value_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(value_label, lv_color_hex(LVGL_COLOR_ACCENT), 0);
    lv_obj_align(value_label, LV_ALIGN_TOP_MID, 0, 38);

    lv_label_set_text(sequence_label, "SEQ: --");
    lv_obj_set_width(sequence_label, 150);
    lv_obj_set_pos(sequence_label, 16, 117);

    lv_label_set_text(frequency_label, "0.0 Hz");
    lv_obj_set_width(frequency_label, 125);
    lv_obj_set_style_text_align(frequency_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(frequency_label, lv_color_hex(LVGL_COLOR_ACCENT), 0);
    lv_obj_set_pos(frequency_label, 179, 117);

    /* ---------- 3. RGB 固定色块 ---------- */

    static const uint32_t colors[] =
    {
        LVGL_COLOR_RED, LVGL_COLOR_GREEN, LVGL_COLOR_BLUE
    };

    for (uint32_t i = 0U; i < 3U; i++)
    {
        lv_obj_t *block = lv_obj_create(screen);

        if (block == NULL)
        {
            return PROJECT_ERR_UNAVAILABLE;
        }

        lv_obj_set_pos(block, 16 + (int32_t)i * 98, 144);
        lv_obj_set_size(block, 92, 30);
        lv_obj_set_style_bg_color(block, lv_color_hex(colors[i]), 0);
        lv_obj_set_style_bg_opa(block, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(block, 0, 0);
        lv_obj_set_style_radius(block, 0, 0);
        lv_obj_set_style_pad_all(block, 0, 0);
        lv_obj_remove_flag(block, LV_OBJ_FLAG_SCROLLABLE);
    }

    /* ---------- 4. 测试按钮及动态色块 ---------- */

    lv_obj_t *button = lv_button_create(screen);
    dynamic_block = lv_obj_create(screen);

    if (button == NULL || dynamic_block == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_pos(button, 16, 188);
    lv_obj_set_size(button, 140, 36);
    lv_obj_set_style_bg_color(button, lv_color_hex(LVGL_COLOR_ACCENT), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, 6, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);

    /* 按下时改变按钮背景颜色 */
    lv_obj_set_style_bg_color(
        button,
        lv_color_hex(0x008C73U),
        LV_STATE_PRESSED
    );

    /* 注册触摸测试页面切换事件 */
    if (lv_obj_add_event_cb(
            button,
            Lvgl_TouchButtonEvent,
            LV_EVENT_ALL,
            lvgl_touch_screen) == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_t *button_label = lv_label_create(button);
    if (button_label == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_label_set_text(button_label, "TOUCH TEST");
    lv_obj_set_style_text_color(button_label, lv_color_hex(LVGL_COLOR_BG), 0);
    lv_obj_center(button_label);

    lv_obj_set_pos(dynamic_block, 164, 188);
    lv_obj_set_size(dynamic_block, 140, 36);
    lv_obj_set_style_bg_color(dynamic_block, lv_color_hex(LVGL_COLOR_WHITE), 0);
    lv_obj_set_style_bg_opa(dynamic_block, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dynamic_block, 0, 0);
    lv_obj_set_style_radius(dynamic_block, 0, 0);
    lv_obj_set_style_pad_all(dynamic_block, 0, 0);
    lv_obj_remove_flag(dynamic_block, LV_OBJ_FLAG_SCROLLABLE);

    Platform_LogInfo(LVGL_LOG_TAG, "LVGL widgets created successfully");
    return PROJECT_OK;
}

/* ==================== 更新 LVGL 界面数据 ==================== */

static void Lvgl_UpdateWidgets(void)
{
    DataSnapshot_t snapshot = {0};
    ProjectError_t ret = Service_Data_GetSnapshot(&snapshot);

    // 读取接口已释放快照锁，后续仅访问局部副本
    switch (ret)
    {
        case PROJECT_OK:
            lvgl_ui_stats.read_count++;
            lv_label_set_text_fmt(value_label, "%u",
                                  (unsigned int)snapshot.record.sample.value);
            lv_label_set_text_fmt(sequence_label, "SEQ: %05u",
                                  (unsigned int)snapshot.record.sample.sequence);
            break;

        case PROJECT_ERR_NO_DATA:
            lvgl_ui_stats.no_data_count++;
            lv_label_set_text(value_label, "--");
            lv_label_set_text(sequence_label, "SEQ: --");
            break;

        case PROJECT_ERR_TIMEOUT:
            lvgl_ui_stats.timeout_count++;
            break;

        default:
            lvgl_ui_stats.error_count++;
            break;
    }

    // 采样值不变时也持续产生局部刷新
    static const uint32_t dynamic_colors[] =
    {
        LVGL_COLOR_RED, LVGL_COLOR_GREEN, LVGL_COLOR_BLUE, LVGL_COLOR_WHITE
    };

    lv_obj_set_style_bg_color(
        dynamic_block,
        lv_color_hex(dynamic_colors[lvgl_color_index]),
        0
    );

    lvgl_color_index++;
    if (lvgl_color_index >= sizeof(dynamic_colors) / sizeof(dynamic_colors[0]))
    {
        lvgl_color_index = 0U;
    }

    lvgl_ui_stats.update_count++;
    lvgl_update_pending = true;
}

//更新触摸测试页面的坐标显示
static void Lvgl_UpdateTouchLabel(void)
{
    static uint64_t last_update_ms = 0U;

    static bool last_pressed = false;

    static lv_point_t last_point = {0};

    /* ---------- 1. 检查页面和校准状态 ---------- */

    if (!lvgl_touch_calibrated ||
        lvgl_touch_label == NULL ||
        lv_screen_active() != lvgl_touch_screen)
    {
        last_pressed = false;

        return;
    }

    /* ---------- 2. 限制坐标显示更新频率 ---------- */

    uint64_t now_ms = Platform_GetUptimeMs();

    bool state_changed =
        (last_pressed != lvgl_touch_pressed);

    if (!state_changed &&
        now_ms - last_update_ms <
            LVGL_TOUCH_LABEL_PERIOD_MS)
    {
        return;
    }

    /* ---------- 3. 相同状态和坐标无需重复刷新 ---------- */

    if (!state_changed &&
        last_point.x == lvgl_last_touch_point.x &&
        last_point.y == lvgl_last_touch_point.y)
    {
        return;
    }

     /* ---------- 4. 更新屏幕坐标 ---------- */

    lv_label_set_text_fmt(
        lvgl_touch_label,
        "%s  X:%03d  Y:%03d",
        lvgl_touch_pressed
            ? "PRESS"
            : "RELEASE",
        (int)lvgl_last_touch_point.x,
        (int)lvgl_last_touch_point.y
    );

    /* ---------- 5. 保存最近一次显示状态 ---------- */

    last_point = lvgl_last_touch_point;

    last_pressed = lvgl_touch_pressed;

    last_update_ms = now_ms;
}

/* ==================== LVGL 运行统计 ==================== */

static void Lvgl_LogStats(void)
{
    char log_buffer[LVGL_LOG_BUFFER_SIZE];
    uint64_t now_ms = Platform_GetUptimeMs();
    uint64_t elapsed_ms = now_ms - lvgl_ui_stats.last_stats_ms;

    if (elapsed_ms == 0U)
    {
        return;
    }

    uint32_t update_delta =
        lvgl_ui_stats.update_count - lvgl_ui_stats.last_update_count;
    uint32_t completed_delta =
        lvgl_ui_stats.completed_count - lvgl_ui_stats.last_completed_count;
    uint32_t flush_delta =
        lvgl_flush_stats.flush_count - lvgl_ui_stats.last_flush_count;

    // 按实际统计间隔计算频率，单位为 0.1 Hz
    uint32_t update_hz_x10 = (uint32_t)(
        ((uint64_t)update_delta * 10000U + elapsed_ms / 2U) / elapsed_ms);
    uint32_t completed_hz_x10 = (uint32_t)(
        ((uint64_t)completed_delta * 10000U + elapsed_ms / 2U) / elapsed_ms);
    uint32_t flush_hz_x10 = (uint32_t)(
        ((uint64_t)flush_delta * 10000U + elapsed_ms / 2U) / elapsed_ms);

    lvgl_ui_stats.last_update_count = lvgl_ui_stats.update_count;
    lvgl_ui_stats.last_completed_count = lvgl_ui_stats.completed_count;
    lvgl_ui_stats.last_flush_count = lvgl_flush_stats.flush_count;
    lvgl_ui_stats.last_stats_ms = now_ms;

    lv_label_set_text_fmt(
        frequency_label, "%u.%u Hz",
        (unsigned int)(completed_hz_x10 / 10U),
        (unsigned int)(completed_hz_x10 % 10U)
    );

    int written = snprintf(
        log_buffer, sizeof(log_buffer),
        "UpdateHz=%" PRIu32 ".%" PRIu32
        " CompletedHz=%" PRIu32 ".%" PRIu32
        " Update=%" PRIu32 " Completed=%" PRIu32
        " Read=%" PRIu32 " NoData=%" PRIu32
        " Timeout=%" PRIu32 " Error=%" PRIu32,
        update_hz_x10 / 10U, update_hz_x10 % 10U,
        completed_hz_x10 / 10U, completed_hz_x10 % 10U,
        lvgl_ui_stats.update_count, lvgl_ui_stats.completed_count,
        lvgl_ui_stats.read_count, lvgl_ui_stats.no_data_count,
        lvgl_ui_stats.timeout_count, lvgl_ui_stats.error_count
    );

    Platform_LogInfo(
        "LVGL_UI",
        written > 0 && (size_t)written < sizeof(log_buffer)
            ? log_buffer : "UI statistics formatting failed"
    );

    written = snprintf(
        log_buffer, sizeof(log_buffer),
        "FlushHz=%" PRIu32 ".%" PRIu32
        " Request=%" PRIu32 " Ready=%" PRIu32
        " Success=%" PRIu32 " Error=%" PRIu32,
        flush_hz_x10 / 10U, flush_hz_x10 % 10U,
        lvgl_flush_stats.flush_count, lvgl_flush_stats.flush_ready_count,
        lvgl_flush_stats.flush_success_count, lvgl_flush_stats.flush_error_count
    );

    Platform_LogInfo(
        "LVGL_FLUSH",
        written > 0 && (size_t)written < sizeof(log_buffer)
            ? log_buffer : "Flush statistics formatting failed"
    );

    DeviceLcdDmaStats_t dma_stats = {0};
    if (Device_LCD_GetDmaStats(&dma_stats) != PROJECT_OK)
    {
        Platform_LogInfo("LVGL_DMA", "DMA statistics acquisition failed");
        return;
    }

    written = snprintf(
        log_buffer, sizeof(log_buffer),
        "Submit=%" PRIu32 " SubmitFail=%" PRIu32 " Done=%" PRIu32
        " Timeout=%" PRIu32 " Recovery=%" PRIu32 " RecoveryFail=%" PRIu32
        " LastWait=%" PRIu64 "us MaxWait=%" PRIu64 "us",
        dma_stats.submit_count, dma_stats.submit_fail_count, dma_stats.done_count,
        dma_stats.timeout_count, dma_stats.recovery_count, dma_stats.recovery_fail_count,
        dma_stats.last_wait_us, dma_stats.max_wait_us
    );

    Platform_LogInfo(
        "LVGL_DMA",
        written > 0 && (size_t)written < sizeof(log_buffer)
            ? log_buffer : "DMA statistics formatting failed"
    );
}

//LVGL 界面任务
static void LvglTask(void *arg)
{
    (void)arg;

    ProjectError_t ret;

    Platform_LogCurrentTaskInfo();

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "LVGL task started"
    );

    /* ---------- 1. 初始化 LVGL ---------- */

    lv_init();

    lv_tick_set_cb(Lvgl_TickGet);

    char version_buffer[80];

    int written = snprintf(
        version_buffer,
        sizeof(version_buffer),
        "LVGL %d.%d.%d initialized, tick=1ms",
        LVGL_VERSION_MAJOR,
        LVGL_VERSION_MINOR,
        LVGL_VERSION_PATCH
    );

    if (written > 0 &&
        (size_t)written < sizeof(version_buffer))
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            version_buffer
        );
    }

    /* ---------- 2. 初始化 LCD 与 LVGL 显示设备 ---------- */

    ret = Lvgl_DisplayInit();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LVGL display initialization failed"
        );

        vTaskDelete(NULL);

        return;
    }

    /* ---------- 3. 初始化触摸输入设备 ---------- */

    ret = Lvgl_TouchInit();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LVGL touch initialization failed"
        );

        (void)Device_LCD_BacklightSet(false);

        vTaskDelete(NULL);

        return;
    }

    /* ---------- 4. 创建主页面及触摸测试页面 ---------- */

    ret = Lvgl_CreateWidgets();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LVGL widget creation failed"
        );

        (void)Device_LCD_BacklightSet(false);

        vTaskDelete(NULL);

        return;
    }

    /* ---------- 5. 根据校准状态选择启动页面 ---------- */

    if (!lvgl_touch_calibrated)
    {
        lv_screen_load(lvgl_touch_screen);

        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Raw calibration screen active"
        );
    }
    else
    {
        Platform_LogInfo(
            LVGL_LOG_TAG,
            "Main screen active"
        );
    }

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "LVGL display ready"
    );

    /* ---------- 6. 初始化周期调度参数 ---------- */

    uint64_t now_ms = Platform_GetUptimeMs();

    uint64_t next_update_ms =
        now_ms + LVGL_UPDATE_PERIOD_MS;

    lvgl_ui_stats.last_stats_ms = now_ms;

    const TickType_t handler_period =
        pdMS_TO_TICKS(LVGL_HANDLER_PERIOD_MS);

    /* ---------- 7. LVGL 主循环 ---------- */

    for (;;)
    {
        now_ms = Platform_GetUptimeMs();

        /* 主页面保持原有 100 ms 数据更新周期 */
        if (now_ms >= next_update_ms)
        {
            uint64_t elapsed_periods =
                (now_ms - next_update_ms) /
                LVGL_UPDATE_PERIOD_MS + 1U;

            next_update_ms +=
                elapsed_periods * LVGL_UPDATE_PERIOD_MS;

            if (lv_screen_active() == lvgl_main_screen)
            {
                Lvgl_UpdateWidgets();
            }
        }

        /* LVGL 统一处理输入设备、事件及显示刷新 */
        lv_timer_handler();

        /* 更新触摸测试页面坐标 */
        Lvgl_UpdateTouchLabel();

        /* 保留原有 DMA 异常重绘处理 */
        if (lvgl_redraw_pending)
        {
            lvgl_redraw_pending = false;

            lv_obj_invalidate(lv_screen_active());
        }

        /* 保留原有运行统计 */
        now_ms = Platform_GetUptimeMs();

        if (now_ms - lvgl_ui_stats.last_stats_ms >=
            LVGL_LOG_PERIOD_MS)
        {
            Lvgl_LogStats();
        }

        vTaskDelay(handler_period);
    }
}

//启动 LVGL 应用
ProjectError_t App_Lvgl_Start(void)
{
    // 防止重复创建任务
    if (lvgl_task_handle != NULL)
    {
        return PROJECT_ERR_BUSY;
    }

    BaseType_t task_ret = xTaskCreatePinnedToCore(
        LvglTask,
        "LvglTask",
        LVGL_TASK_STACK_SIZE,
        NULL,
        LVGL_TASK_PRIORITY,
        &lvgl_task_handle,
        LVGL_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        lvgl_task_handle = NULL;

        Platform_LogInfo(
            LVGL_LOG_TAG,
            "LvglTask creation failed"
        );

        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo(
        LVGL_LOG_TAG,
        "LvglTask created"
    );

    return PROJECT_OK;
}