#include "platform_log.h"

#include "service_can.h"
#include "service_data.h"
#include "service_config.h"
#include "service_monitor.h"
#include "app_lvgl.h"
#include "service_offline_cache.h"
#include "service_mock_upload.h"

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

    /* 8. 启动 LVGL 界面任务 */

    ProjectError_t lvgl_ret = App_Lvgl_Start();

    if (lvgl_ret != PROJECT_OK)
    {
        Platform_LogInfo(
            "APP",
            "LVGL task creation failed, CAN remains active"
        );
    }

    /* 9. 启动监控服务 */

    if (Service_Monitor_Start() != PROJECT_OK)
    {
        Platform_LogInfo("APP", "Monitor service start failed");
        return;
    }

    /* 10. 输出任务创建结果 */

    Platform_LogInfo(
        "APP",
        lvgl_ret == PROJECT_OK
            ? "All tasks created successfully"
            : "Core services started without LVGL task"
    );
}
