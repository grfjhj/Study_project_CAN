#include "app_lvgl.h"

#include "device_lcd.h"
#include "device_touch.h"
#include "service_data.h"
#include "service_monitor.h"
#include "service_node.h"
#include "service_config.h"
#include "service_offline_cache.h"
#include "platform_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lvgl.h"

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <inttypes.h>
#include <string.h>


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
#define LVGL_COLOR_SAMPLE_VALUE    0xFFFF00U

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

// 页面控件及统计仅由 LvglTask 使用
static lv_obj_t *value_label = NULL;    //	当前采样值标签
static lv_obj_t *sequence_label = NULL; //	当前采样序号标签
static lv_obj_t *source_label = NULL;   //	仪表页的当前数据源标签
static lv_obj_t *node_label = NULL;     //	节点状态标签
static lv_obj_t *freshness_label = NULL;    //采样数据新鲜度标签，如无样本、已过期
static lv_obj_t *cache_label = NULL;    //	离线缓存深度标签

static lv_obj_t *settings_screen = NULL;    //	参数设置页对象
static lv_obj_t *sample_period_dropdown = NULL; //	采样周期下拉框
static lv_obj_t *report_period_dropdown = NULL; //上报周期下拉框
static lv_obj_t *source_dropdown = NULL;    //	数据源下拉框
static lv_obj_t *sample_period_actual_label = NULL; //	实际生效的采样周期标签
static lv_obj_t *report_period_actual_label = NULL; //	实际生效的上报周期标签
static lv_obj_t *source_actual_label = NULL;        //	实际生效的数据源标签
static lv_obj_t *sampling_state_label = NULL;   //	采集启停状态标签
static lv_obj_t *config_feedback_label = NULL;  //配置结果标签，如等待、成功、拒绝、超时、
static uint32_t lvgl_config_request_id = 0U;    //0 表示触屏当前没有等待中的请求

static lv_obj_t *start_button = NULL;
static lv_obj_t *stop_button = NULL;
static lv_obj_t *query_button = NULL;   //查询实际生效参数的按钮

static LvglUiStats_t lvgl_ui_stats = {0};   //	界面运行统计，如快照读取次数和绘制完成次数
static bool lvgl_update_pending = false;    //标记本次界面更新是否还在等待绘制完成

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

static void Lvgl_TouchButtonEvent(lv_event_t *event);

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

// 处理页面导航按钮的短按
static void Lvgl_TouchButtonEvent(lv_event_t *event)
{
    lv_obj_t *target_screen = lv_event_get_user_data(event);

    if (target_screen == NULL || target_screen == lv_screen_active())
    {
        return;
    }

    // 上一页未完成的绘制统计到此结束
    lvgl_update_pending = false;
    lv_screen_load(target_screen);

    Platform_LogInfo(
        LVGL_LOG_TAG,
        target_screen == settings_screen
            ? "Screen: settings"
            : "Screen: dashboard"
    );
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
    lv_obj_remove_flag(back_button, LV_OBJ_FLAG_PRESS_LOCK);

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
            LV_EVENT_SHORT_CLICKED,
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

/* ==================== 创建正式页面 ==================== */
static void Lvgl_StyleScreen(lv_obj_t *screen)
{
    lv_obj_set_style_bg_color(screen, lv_color_hex(LVGL_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(LVGL_COLOR_TEXT), 0);
    lv_obj_set_style_border_width(screen, 0, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *Lvgl_CreateLabel(
    lv_obj_t *parent,
    const char *text,
    int32_t x,
    int32_t y,
    int32_t width)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label == NULL)
    {
        return NULL;
    }

    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_label_set_text(label, text);

    return label;
}

static lv_obj_t *Lvgl_CreateButton(
    lv_obj_t *parent,
    const char *text,
    int32_t x,
    int32_t y,
    int32_t width)
{
    lv_obj_t *button = lv_button_create(parent);
    if (button == NULL)
    {
        return NULL;
    }

    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, 32);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_set_style_radius(button, 6, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(LVGL_COLOR_ACCENT), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x008C73U), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(button, lv_color_hex(LVGL_COLOR_PANEL), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(button, lv_color_hex(LVGL_COLOR_BG), 0);
    lv_obj_set_style_text_color(button, lv_color_hex(LVGL_COLOR_SECONDARY), LV_STATE_DISABLED);

    lv_obj_t *label = lv_label_create(button);
    if (label == NULL)
    {
        lv_obj_delete(button);
        return NULL;
    }

    lv_label_set_text(label, text);
    lv_obj_center(label);

    return button;
}

static ProjectError_t Lvgl_CreateDashboard(lv_obj_t *screen)
{
    Lvgl_StyleScreen(screen);

    lv_obj_t *title = Lvgl_CreateLabel(screen, "Live Dashboard", 12, 16, 178);
    lv_obj_t *settings_button = Lvgl_CreateButton(screen, "Settings", 212, 8, 96);
    lv_obj_t *sample_panel = lv_obj_create(screen);

    if (title == NULL || settings_button == NULL || sample_panel == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_style_text_color(title, lv_color_hex(LVGL_COLOR_ACCENT), 0);

    lv_obj_set_pos(sample_panel, 12, 48);
    lv_obj_set_size(sample_panel, 296, 64);
    lv_obj_set_style_bg_color(sample_panel, lv_color_hex(LVGL_COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(sample_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sample_panel, 0, 0);
    lv_obj_set_style_pad_all(sample_panel, 0, 0);
    lv_obj_set_style_radius(sample_panel, 6, 0);
    lv_obj_remove_flag(sample_panel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *sample_title =
        Lvgl_CreateLabel(sample_panel, "Sample value", 10, 8, 136);

    value_label = Lvgl_CreateLabel(sample_panel, "--", 10, 34, 136);

    lv_obj_t *range_label =
        Lvgl_CreateLabel(sample_panel, "Range: 0-4095", 156, 8, 134);

    sequence_label =
        Lvgl_CreateLabel(sample_panel, "SEQ: --", 156, 34, 134);

    source_label = Lvgl_CreateLabel(screen, "Source: --", 12, 122, 296);
    node_label = Lvgl_CreateLabel(screen, "Node: unknown", 12, 142, 296);
    freshness_label = Lvgl_CreateLabel(screen, "Data: no sample", 12, 162, 296);
    cache_label = Lvgl_CreateLabel(screen, "Cache: --", 12, 182, 296);

    lv_obj_t *network_label =
        Lvgl_CreateLabel(screen, "Network: N/A  IP: --", 12, 208, 196);

    lv_obj_t *ota_label =
        Lvgl_CreateLabel(screen, "OTA: N/A", 220, 208, 88);

    if (sample_title == NULL || value_label == NULL || range_label == NULL ||
        sequence_label == NULL || source_label == NULL || node_label == NULL ||
        freshness_label == NULL || cache_label == NULL ||
        network_label == NULL || ota_label == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_color_t sample_text_color = lv_color_hex(LVGL_COLOR_TEXT);
    lv_obj_set_style_text_color(sample_title, sample_text_color, 0);
    lv_obj_set_style_text_color(range_label, sample_text_color, 0);
    lv_obj_set_style_text_color(sequence_label, sample_text_color, 0);
    lv_obj_set_style_text_color(value_label, lv_color_hex(LVGL_COLOR_SAMPLE_VALUE), 0);

    if (lv_obj_add_event_cb(
            settings_button,
            Lvgl_TouchButtonEvent,
            LV_EVENT_SHORT_CLICKED,
            settings_screen) == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

static const char *Lvgl_ConfigParameterName(uint8_t parameter)
{
    switch (parameter & CAN_CONFIG_PARAM_MASK)
    {
        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:
            return "Sample";

        case CAN_CONFIG_PARAM_REPORT_PERIOD:
            return "Report";

        case CAN_CONFIG_PARAM_SOURCE:
            return "Source";

        case CAN_CONFIG_PARAM_ENABLED:
            return "Sampling";

        default:
            return "Request";
    }
}

static void Lvgl_ShowConfigStatus(uint8_t parameter, const char *status)
{
    const char *operation = Lvgl_ConfigParameterName(parameter);

    if ((parameter & CAN_CONFIG_QUERY_FLAG) != 0U)
    {
        lv_label_set_text_fmt(config_feedback_label, "Query %s: %s",
                              operation, status);
    }
    else
    {
        lv_label_set_text_fmt(config_feedback_label, "Config %s: %s",
                              operation, status);
    }
}

static void Lvgl_SubmitConfig(uint8_t parameter, uint16_t value)
{
    if (lvgl_config_request_id != 0U)
    {
        Lvgl_ShowConfigStatus(parameter, "BUSY");
        return;
    }

    ConfigRequest_t request = {
        .node_id = CAN_ID_F103_NODE,
        .parameter_id = parameter,
        .value = value
    };

    ProjectError_t ret = Service_Config_SubmitTracked(
        &request,
        CONFIG_SOURCE_TOUCH,
        &lvgl_config_request_id
    );

    switch (ret)
    {
        case PROJECT_OK:
            Lvgl_ShowConfigStatus(parameter, "Waiting");
            break;

        case PROJECT_ERR_BUSY:
            Lvgl_ShowConfigStatus(parameter, "BUSY");
            break;

        default:
            Lvgl_ShowConfigStatus(parameter, "Unavailable");
            break;
    }
}

static void Lvgl_ConfigDropdownEvent(lv_event_t *event)
{
    static const uint16_t sample_periods[] = {10U, 20U, 50U, 100U};
    static const uint16_t report_periods[] = {10U, 20U, 50U, 100U, 500U};
    static const uint16_t sources[] = {
        CAN_CONFIG_SOURCE_TRIANGLE,
        CAN_CONFIG_SOURCE_CONSTANT,
        CAN_CONFIG_SOURCE_STEP,
        CAN_CONFIG_SOURCE_NOISE
    };
     lv_obj_t *dropdown = lv_event_get_target_obj(event);
    uint32_t selected = lv_dropdown_get_selected(dropdown);

    if (selected == 0U)
    {
        return;
    }

    // 恢复 Choose，便于重试时再次选择同一项。
    lv_dropdown_set_selected(dropdown, 0U);
    size_t index = selected - 1U;

    if (dropdown == sample_period_dropdown &&
        index < sizeof(sample_periods) / sizeof(sample_periods[0]))
    {
        Lvgl_SubmitConfig(CAN_CONFIG_PARAM_SAMPLE_PERIOD, sample_periods[index]);
    }
    else if (dropdown == report_period_dropdown &&
             index < sizeof(report_periods) / sizeof(report_periods[0]))
    {
        Lvgl_SubmitConfig(CAN_CONFIG_PARAM_REPORT_PERIOD, report_periods[index]);
    }
    else if (dropdown == source_dropdown &&
             index < sizeof(sources) / sizeof(sources[0]))
    {
        Lvgl_SubmitConfig(CAN_CONFIG_PARAM_SOURCE, sources[index]);
    }
}

static void Lvgl_ConfigButtonEvent(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_target_obj(event);

    if (button == start_button)
    {
        Lvgl_SubmitConfig(CAN_CONFIG_PARAM_ENABLED, 1U);
    }
    else if (button == stop_button)
    {
        Lvgl_SubmitConfig(CAN_CONFIG_PARAM_ENABLED, 0U);
    }
    else if (button == query_button)
    {
        Lvgl_SubmitConfig(CAN_CONFIG_QUERY_SAMPLE_PERIOD, 0U);
    }
}

static void Lvgl_UpdateConfigResult(void)
{
    if (lvgl_config_request_id == 0U)
    {
        return;
    }

    ConfigSnapshot_t snapshot = {0};
    if (Service_Config_GetSnapshot(&snapshot) != PROJECT_OK)
    {
        return;
    }

    const ConfigResult_t *result = &snapshot.last_touch_result;
    if (!result->valid || result->request_id != lvgl_config_request_id)
    {
        return;
    }

    lvgl_config_request_id = 0U;

    if (result->state == CONFIG_STATE_SUCCESS)
    {
        if (result->parameter_id >= CAN_CONFIG_QUERY_SAMPLE_PERIOD &&
            result->parameter_id < CAN_CONFIG_QUERY_ENABLED)
        {
            // 四个查询编号连续，本项成功后再提交下一项。
            Lvgl_SubmitConfig((uint8_t)(result->parameter_id + 1U), 0U);
        }
        else if (result->parameter_id == CAN_CONFIG_QUERY_ENABLED)
        {
            lv_label_set_text(config_feedback_label, "Query: Success");
        }
        else
        {
            Lvgl_ShowConfigStatus(result->parameter_id, "Success");
        }

        return;
    }
    const char *status = "Failed";

    if (result->state == CONFIG_STATE_TIMEOUT)
    {
        status = "Timeout";
    }
    else if (result->response_valid &&
             result->result_code != CAN_CONFIG_RESULT_OK)
    {
        status = "Rejected";
    }
    else if (result->error_code == PROJECT_ERR_BUSY)
    {
        status = "BUSY";
    }

    Lvgl_ShowConfigStatus(result->parameter_id, status);

}

static ProjectError_t Lvgl_CreateSettingsScreen(lv_obj_t *screen)
{
    Lvgl_StyleScreen(screen);

    lv_obj_t *title = Lvgl_CreateLabel(screen, "Settings", 12, 16, 100);
    lv_obj_t *back_button = Lvgl_CreateButton(screen, "Back", 228, 8, 80);

    if (title == NULL || back_button == NULL ||
        Lvgl_CreateLabel(screen, "Select", 112, 42, 112) == NULL ||
        Lvgl_CreateLabel(screen, "Actual", 232, 42, 76) == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_style_text_color(title, lv_color_hex(LVGL_COLOR_ACCENT), 0);

    static const struct
    {
        const char *name;
        const char *options;
        int32_t y;
        lv_obj_t **dropdown;
        lv_obj_t **actual_label;
    } rows[] =
    {
        {
            "Sample (ms)", "Choose\n10\n20\n50\n100", 60,
            &sample_period_dropdown, &sample_period_actual_label
        },
        {
            "Report (ms)", "Choose\n10\n20\n50\n100\n500", 94,
            &report_period_dropdown, &report_period_actual_label
        },
        {
            "Data source", "Choose\nTriangle\nConstant\nStep\nPR Noise", 128,
            &source_dropdown, &source_actual_label
        }
    };

    for (size_t i = 0U; i < sizeof(rows) / sizeof(rows[0]); ++i)
    {
        lv_obj_t *name_label =
            Lvgl_CreateLabel(screen, rows[i].name, 12, rows[i].y + 7, 96);

        lv_obj_t *dropdown = lv_dropdown_create(screen);

        lv_obj_t *actual =
            Lvgl_CreateLabel(screen, "--", 232, rows[i].y + 7, 76);

        if (name_label == NULL || dropdown == NULL || actual == NULL)
        {
            return PROJECT_ERR_UNAVAILABLE;
        }

        lv_obj_set_pos(dropdown, 112, rows[i].y);
        lv_obj_set_size(dropdown, 112, 30);
        lv_obj_set_style_pad_left(dropdown, 6, 0);
        lv_obj_set_style_pad_right(dropdown, 6, 0);
        lv_obj_set_style_pad_top(dropdown, 5, 0);
        lv_obj_set_style_pad_bottom(dropdown, 5, 0);
        lv_dropdown_set_options_static(dropdown, rows[i].options);

        *rows[i].dropdown = dropdown;
        *rows[i].actual_label = actual;
    }

    lv_obj_t *adc_label =
        Lvgl_CreateLabel(screen, "ADC: disabled", 12, 163, 136);

    sampling_state_label =
        Lvgl_CreateLabel(screen, "Sampling: --", 166, 163, 142);

    start_button = Lvgl_CreateButton(screen, "Start", 12, 183, 92);
    stop_button = Lvgl_CreateButton(screen, "Stop", 114, 183, 92);
    query_button = Lvgl_CreateButton(screen, "Query", 216, 183, 92);

    config_feedback_label =
        Lvgl_CreateLabel(screen, "Config: --", 12, 219, 296);

    if (adc_label == NULL || sampling_state_label == NULL ||
        start_button == NULL || stop_button == NULL ||
        query_button == NULL || config_feedback_label == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    lv_obj_set_style_text_color(adc_label, lv_color_hex(LVGL_COLOR_SECONDARY), 0);

        if (lv_obj_add_event_cb(
            sample_period_dropdown, Lvgl_ConfigDropdownEvent,
            LV_EVENT_VALUE_CHANGED, NULL) == NULL ||
        lv_obj_add_event_cb(
            report_period_dropdown, Lvgl_ConfigDropdownEvent,
            LV_EVENT_VALUE_CHANGED, NULL) == NULL ||
        lv_obj_add_event_cb(
            source_dropdown, Lvgl_ConfigDropdownEvent,
            LV_EVENT_VALUE_CHANGED, NULL) == NULL ||
        lv_obj_add_event_cb(
            start_button, Lvgl_ConfigButtonEvent,
            LV_EVENT_SHORT_CLICKED, NULL) == NULL ||
        lv_obj_add_event_cb(
            stop_button, Lvgl_ConfigButtonEvent,
            LV_EVENT_SHORT_CLICKED, NULL) == NULL ||
        lv_obj_add_event_cb(
            query_button, Lvgl_ConfigButtonEvent,
            LV_EVENT_SHORT_CLICKED, NULL) == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    if (lv_obj_add_event_cb(
            back_button,
            Lvgl_TouchButtonEvent,
            LV_EVENT_SHORT_CLICKED,
            lvgl_main_screen) == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    return PROJECT_OK;
}

static ProjectError_t Lvgl_CreateWidgets(void)
{
    lvgl_main_screen = lv_screen_active();
    if (lvgl_main_screen == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    settings_screen = lv_obj_create(NULL);
    if (settings_screen == NULL)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    ProjectError_t ret = Lvgl_CreateDashboard(lvgl_main_screen);
    if (ret != PROJECT_OK)
    {
        return ret;
    }

    ret = Lvgl_CreateSettingsScreen(settings_screen);
    if (ret != PROJECT_OK)
    {
        return ret;
    }

    if (!lvgl_touch_calibrated)
    {
        return Lvgl_CreateTouchScreen();
    }

    return PROJECT_OK;
}

/* ==================== 更新 LVGL 界面数据 ==================== */
static void Lvgl_SetDashboardLabel(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0)
    {
        lv_label_set_text(label, text);
        lvgl_update_pending = true;
    }
}

static const char *Lvgl_GetSourceName(uint8_t source)
{
    switch (source)
    {
        case CAN_CONFIG_SOURCE_TRIANGLE:
            return "Triangle";

        case CAN_CONFIG_SOURCE_CONSTANT:
            return "Constant";

        case CAN_CONFIG_SOURCE_STEP:
            return "Step";

        case CAN_CONFIG_SOURCE_NOISE:
            return "PR Noise";

        case CAN_CONFIG_SOURCE_ADC:
            return "ADC";

        default:
            return "--";
    }
}

static void Lvgl_UpdateSettings(void)
{
    static bool displayed = false;
    static uint32_t displayed_version = 0U;

    ConfigConfirmed_t config = {0};

    if (Service_Config_GetConfirmed(&config) != PROJECT_OK)
    {
        // 本轮未取得快照，下个周期重读。
        return;
    }
    if (displayed && displayed_version == config.version)
    {
        return;
    }

    char sample_period[16] = "--";
    char report_period[16] = "--";

     if (config.sample_period_confirmed)
    {
        snprintf(sample_period, sizeof(sample_period), "%u ms",
                 (unsigned int)config.sample_period_ms);
    }

    if (config.report_period_confirmed)
    {
        snprintf(report_period, sizeof(report_period), "%u ms",
                 (unsigned int)config.report_period_ms);
    }
    const char *source = config.data_source_confirmed
        ? Lvgl_GetSourceName(config.data_source)
        : "--";

    const char *sampling = "Sampling: --";
    if (config.sampling_enabled_confirmed)
    {
        sampling = config.sampling_enabled
            ? "Sampling: running"
            : "Sampling: stopped";
    }

    lv_label_set_text(sample_period_actual_label, sample_period);
    lv_label_set_text(report_period_actual_label, report_period);
    lv_label_set_text(source_actual_label, source);
    lv_label_set_text(sampling_state_label, sampling);

    displayed_version = config.version;
    displayed = true;
}

static void Lvgl_UpdateWidgets(void)
{
    DataSnapshot_t sample = {0};
    NodeSnapshot_t node = {0};
    ConfigConfirmed_t config = {0};
    OfflineCacheStats_t cache = {0};

    ProjectError_t sample_ret = Service_Data_GetSnapshot(&sample);
    ProjectError_t node_ret = Service_Node_GetSnapshot(&node);
    ProjectError_t config_ret = Service_Config_GetConfirmed(&config);
    ProjectError_t cache_ret = Service_OfflineCache_GetStats(&cache);

    char text[48];
    lvgl_ui_stats.update_count++;

    // 采样快照保存最近一次收到的值，包括离线前的历史样本。
    switch (sample_ret)
    {
        case PROJECT_OK:
            lvgl_ui_stats.read_count++;

            snprintf(text, sizeof(text), "%u",
                     (unsigned int)sample.record.sample.value);
            Lvgl_SetDashboardLabel(value_label, text);

            snprintf(text, sizeof(text), "SEQ: %05u",
                     (unsigned int)sample.record.sample.sequence);
            Lvgl_SetDashboardLabel(sequence_label, text);
            break;

        case PROJECT_ERR_NO_DATA:
            lvgl_ui_stats.no_data_count++;
            Lvgl_SetDashboardLabel(value_label, "--");
            Lvgl_SetDashboardLabel(sequence_label, "SEQ: --");
            break;

        case PROJECT_ERR_TIMEOUT:
            lvgl_ui_stats.timeout_count++;
            break;

        default:
            lvgl_ui_stats.error_count++;
            break;
    }

    if (node_ret == PROJECT_OK)
    {
        snprintf(text, sizeof(text), "Node: %s",
                 Service_Node_StateToString(node.state));
        Lvgl_SetDashboardLabel(node_label, text);
    }

    if (sample_ret == PROJECT_ERR_NO_DATA)
    {
        Lvgl_SetDashboardLabel(freshness_label, "Data: no sample");
    }
    else if (node_ret == PROJECT_OK &&
             (sample_ret == PROJECT_OK ||
              strcmp(lv_label_get_text(value_label), "--") != 0))
    {
        if (node.state == NODE_STATE_OFFLINE || node.data_stale)
        {
            Lvgl_SetDashboardLabel(freshness_label, "Data: stale");
        }
        else if (sample_ret == PROJECT_OK)
        {
            // 两个快照独立读取，只有接收时间一致时才标为新鲜。
            const char *data_text =
                node.sample_valid &&
                sample.record.rx_time_ms == node.last_sample_ms
                    ? "Data: fresh"
                    : "Data: checking";

            Lvgl_SetDashboardLabel(freshness_label, data_text);
        }
    }

    if (node_ret == PROJECT_OK &&
        (node.state == NODE_STATE_OFFLINE ||
         node.state == NODE_STATE_RECOVERING))
    {
        Lvgl_SetDashboardLabel(source_label, "Source: --");
    }
    else if (config_ret == PROJECT_OK)
    {
        const char *source_name = config.data_source_confirmed
            ? Lvgl_GetSourceName(config.data_source)
            : "--";

        snprintf(text, sizeof(text), "Source: %s", source_name);
        Lvgl_SetDashboardLabel(source_label, text);
    }

    if (cache_ret == PROJECT_OK)
    {
        snprintf(text, sizeof(text), "Cache: %zu / %u",
                 cache.count, (unsigned int)OFFLINE_CACHE_CAPACITY);
        Lvgl_SetDashboardLabel(cache_label, text);
    }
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

    /* ---------- 4. 创建正式页面，未校准时创建诊断页面 ---------- */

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

            Lvgl_UpdateConfigResult();

            lv_obj_t *active_screen = lv_screen_active();

            if (active_screen == lvgl_main_screen)
            {
                Lvgl_UpdateWidgets();
            }
            else if (active_screen == settings_screen)
            {
                Lvgl_UpdateSettings();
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
