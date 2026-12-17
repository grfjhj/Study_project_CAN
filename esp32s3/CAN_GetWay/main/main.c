#include "platform_log.h"

#include "service_can.h"
#include "service_data.h"
#include "service_config.h"
#include "service_monitor.h"
#include "service_mock_ui.h"
#include "service_offline_cache.h"
#include "service_mock_upload.h"

#if DAY12_LCD_TEST
#include "device_lcd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

#define LCD_TEST_TAG         "LCD_TEST"
#define LCD_TEST_PHASE_MS    60000U

static ProjectError_t LCD_Test_Color(void)
{
    static const struct
    {
        uint16_t color;
        const char *name;
    } screens[] = {
        {LCD_COLOR_RED,   "Color test RED"},
        {LCD_COLOR_GREEN, "Color test GREEN"},
        {LCD_COLOR_BLUE,  "Color test BLUE"},
        {LCD_COLOR_BLACK, "Color test BLACK"},
        {LCD_COLOR_WHITE, "Color test WHITE"},
    };

    for (size_t i = 0; i < sizeof(screens) / sizeof(screens[0]); ++i)
    {
        Platform_LogInfo(LCD_TEST_TAG, screens[i].name);
        ProjectError_t ret = Device_LCD_FillColor(screens[i].color);
        if (ret != PROJECT_OK)
        {
            return ret;
        }
        vTaskDelay(pdMS_TO_TICKS(2000U));
    }
    return PROJECT_OK;
}

static ProjectError_t LCD_Test_Rect(void)
{
    uint16_t width, height;
    ProjectError_t ret = Device_LCD_GetSize(&width, &height);
    if (ret != PROJECT_OK)
    {
        return ret;
    }
    if (width != 320U || height != 240U)
    {
        Platform_LogInfo(LCD_TEST_TAG, "Expected landscape 320x240");
        return PROJECT_ERR_INVALID_ARG;
    }

    // 四条单像素边框覆盖最后一行和最后一列，四角颜色用于判断镜像方向。
    const int margin = 10, w = 60, h = 40;
    const int right = width - margin - w;
    const int bottom = height - margin - h;
    const struct
    {
        int x, y, width, height;
        uint16_t color;
    } rects[] = {
        {0, 0, width, 1, LCD_COLOR_WHITE},
        {0, height - 1, width, 1, LCD_COLOR_WHITE},
        {0, 0, 1, height, LCD_COLOR_WHITE},
        {width - 1, 0, 1, height, LCD_COLOR_WHITE},
        {margin, margin, w, h, LCD_COLOR_RED},
        {right, margin, w, h, LCD_COLOR_GREEN},
        {margin, bottom, w, h, LCD_COLOR_BLUE},
        {right, bottom, w, h, LCD_COLOR_WHITE},
    };

    ret = Device_LCD_FillColor(LCD_COLOR_BLACK);
    if (ret != PROJECT_OK)
    {
        return ret;
    }
    for (size_t i = 0; i < sizeof(rects) / sizeof(rects[0]); ++i)
    {
        ret = Device_LCD_FillRect(rects[i].x, rects[i].y,
                                  rects[i].width, rects[i].height,
                                  rects[i].color);
        if (ret != PROJECT_OK)
        {
            return ret;
        }
    }
    return PROJECT_OK;
}

static ProjectError_t LCD_Test_Run(void)
{
    // 同一次启动内采集三个阶段，保持 CAN 业务和主任务的资源占用可比。
    vTaskDelay(pdMS_TO_TICKS(5000U));
    Platform_LogInfo(LCD_TEST_TAG, "Baseline started");
    vTaskDelay(pdMS_TO_TICKS(LCD_TEST_PHASE_MS));
    Platform_LogInfo(LCD_TEST_TAG, "Baseline completed");

    ProjectError_t ret = Device_LCD_Init();
    if (ret != PROJECT_OK)
    {
        return ret;
    }
    ret = Device_LCD_FillColor(LCD_COLOR_BLACK);
    if (ret != PROJECT_OK)
    {
        return ret;
    }
    ret = Device_LCD_BacklightSet(true);
    if (ret != PROJECT_OK)
    {
        return ret;
    }
    ret = LCD_Test_Color();
    if (ret != PROJECT_OK)
    {
        return ret;
    }

    Platform_LogInfo(LCD_TEST_TAG, "Rectangle test started");
    ret = LCD_Test_Rect();
    if (ret != PROJECT_OK)
    {
        return ret;
    }
    vTaskDelay(pdMS_TO_TICKS(3000U));
    Platform_LogInfo(LCD_TEST_TAG, "Rectangle test completed");

    // 重绘同一测试图案，不在每次传输时打印日志。
    Platform_LogInfo(LCD_TEST_TAG, "Continuous refresh started");
    uint64_t start_ms = Platform_GetUptimeMs();
    do
    {
        ret = LCD_Test_Rect();
        if (ret != PROJECT_OK)
        {
            return ret;
        }
    } while (Platform_GetUptimeMs() - start_ms < LCD_TEST_PHASE_MS);

    Platform_LogInfo(LCD_TEST_TAG, "Continuous refresh completed");
    Platform_LogInfo(LCD_TEST_TAG, "Static display started");
    vTaskDelay(pdMS_TO_TICKS(LCD_TEST_PHASE_MS));
    Platform_LogInfo(LCD_TEST_TAG, "Static display completed");
    return PROJECT_OK;
}
#endif

void app_main(void)
{
    ProjectError_t ret;

    /* 1. 系统启动日志 */

    Platform_LogInfo(
        "APP",
        "ESP32-S3 startup complete"
    );

    /* 2. 启动 CAN 服务 */

    ret = Service_CAN_Start();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "APP",
            "CAN service start failed"
        );

        return;
    }

    Platform_LogInfo(
        "APP",
        "CAN service started successfully"
    );

#if DAY08_CACHE_TEST
    /* 压力测试需要对比缓存分配前后的堆空间。 */
    Service_Monitor_LogMemoryInfo();
#endif

    /* 3. 初始化离线缓存 */

    if (Service_OfflineCache_Init() != PROJECT_OK)
    {
        Platform_LogInfo(
            "APP",
            "Offline cache initialization failed"
        );

        return;
    }

    /* 4. 输出缓存初始化后内存信息 */

    Service_Monitor_LogMemoryInfo();

    /* 5. 启动数据处理服务 */

    if (Service_Data_Start() != PROJECT_OK)
    {
        return;
    }

    /* 6. 启动配置服务 */

    if (Service_Config_Start() != PROJECT_OK)
    {
        return;
    }

    /* 7. 启动模拟上传服务 */

    if (Service_MockUpload_Start() != PROJECT_OK)
    {
        return;
    }

    /* 8. 启动模拟界面服务 */

    if (Service_MockUi_Start() != PROJECT_OK)
    {
        return;
    }

    /* 9. 启动监控服务 */

    if (Service_Monitor_Start() != PROJECT_OK)
    {
        return;
    }

    Platform_LogInfo(
        "APP",
        "All tasks created successfully"
    );

#if DAY12_LCD_TEST
    /* 10. 仅在测试构建中执行，显示异常不停止已启动的业务任务。 */
    ret = LCD_Test_Run();
    if (ret != PROJECT_OK)
    {
        char message[80];
        int n = snprintf(message, sizeof(message),
                         "Display test stopped, error=%d; CAN tasks remain active",
                         (int)ret);
        Platform_LogInfo(LCD_TEST_TAG,
                         n > 0 && (size_t)n < sizeof(message)
                             ? message : "Display test stopped");
        return;
    }
    Platform_LogInfo(LCD_TEST_TAG, "Display test sequence completed");
#endif
}
