#include "platform_log.h"
#include "service_can.h"
#include "service_data.h"
#include "service_config.h"
#include "service_monitor.h"

void app_main(void)
{
    ProjectError_t ret;

    /* 1. 系统启动日志 */
    Platform_LogInfo("APP", "ESP32-S3 startup complete");

    /* 2. 启动 CAN 服务 */
    ret = Service_CAN_Start();

    if (ret != PROJECT_OK)
    {
        Platform_LogInfo("APP", "CAN service start failed");
        return;
    }

    Platform_LogInfo("APP", "CAN service started successfully");

    if (Service_Data_Start() != PROJECT_OK)
    {
        return;
    }

    if (Service_Config_Start() != PROJECT_OK)
    {
        return;
    }

    if (Service_Monitor_Start() != PROJECT_OK)
    {
        return;
    }

    Platform_LogInfo("APP", "All tasks created successfully");
}
