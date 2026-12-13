/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <stdio.h>
#include <inttypes.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_system.h"


#include "platform_log.h"

#include "service_can.h"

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
    
}
