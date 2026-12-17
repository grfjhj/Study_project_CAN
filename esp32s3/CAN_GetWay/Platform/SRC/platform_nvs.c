#include "platform_nvs.h"

#include "platform_log.h"

#include "nvs.h"
#include "nvs_flash.h"
#include "esp_err.h"

#include <stdbool.h>
#include <stdio.h>
/* ==================== 日志参数 ==================== */

#define PLATFORM_NVS_LOG_TAG          "NVS"
#define PLATFORM_NVS_LOG_SIZE         128U

/* ==================== 模块私有变量 ==================== */

static bool nvs_initialized = false;


//记录 NVS 操作错误
static ProjectError_t NVS_HandleError(
    const char *operation,
    esp_err_t error)
{
    char log_buffer[PLATFORM_NVS_LOG_SIZE];

    snprintf(
        log_buffer,
        sizeof(log_buffer),
        "%s failed, err=%s",
        operation,
        esp_err_to_name(error)
    );

    Platform_LogInfo(
        PLATFORM_NVS_LOG_TAG,
        log_buffer
    );

    return PROJECT_ERR_UNAVAILABLE;
}

//初始化 NVS
ProjectError_t Platform_NVS_Init(void)
{
    if (nvs_initialized)
    {
        return PROJECT_OK;
    }

    esp_err_t ret = nvs_flash_init();

    if (ret != ESP_OK)
    {
        /*
         * 初始化异常时保留原分区内容。
         * 禁止自动擦除整个 NVS 分区。
         */
        return NVS_HandleError(
            "NVS initialization",
            ret
        );
    }

    nvs_initialized = true;

    Platform_LogInfo(
        PLATFORM_NVS_LOG_TAG,
        "NVS initialized"
    );

    return PROJECT_OK;
}

//读取固定长度的二进制记录
ProjectError_t Platform_NVS_ReadBlob(
    const char *namespace_name,
    const char *key,
    void *out_data,
    size_t size)
{
      nvs_handle_t handle;

    esp_err_t ret;

    size_t actual_size = 0U;

    /* ---------- 1. 参数检查 ---------- */

    if (namespace_name == NULL ||
        key == NULL ||
        out_data == NULL ||
        size == 0U)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!nvs_initialized)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }
     /* ---------- 2. 只读打开命名空间 ---------- */

    ret = nvs_open(
        namespace_name,
        NVS_READONLY,
        &handle
    );

    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        return PROJECT_ERR_NO_DATA;
    }

    if (ret != ESP_OK)
    {
        return NVS_HandleError(
            "NVS read open",
            ret
        );
    }

    /* ---------- 3. 获取实际记录长度 ---------- */

    ret = nvs_get_blob(
        handle,
        key,
        NULL,
        &actual_size
    );

    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        nvs_close(handle);

        return PROJECT_ERR_NO_DATA;
    }

    if (ret == ESP_ERR_NVS_TYPE_MISMATCH)
    {
        nvs_close(handle);

        return PROJECT_ERR_INVALID_ARG;
    }

    if (ret != ESP_OK)
    {
        nvs_close(handle);

        return NVS_HandleError(
            "NVS record size read",
            ret
        );
    }
     /* ---------- 4. 检查记录长度 ---------- */

    if (actual_size != size)
    {
        nvs_close(handle);

        Platform_LogInfo(
            PLATFORM_NVS_LOG_TAG,
            "Invalid NVS record length"
        );

        return PROJECT_ERR_INVALID_ARG;
    }

    /* ---------- 5. 读取完整记录 ---------- */

    ret = nvs_get_blob(
        handle,
        key,
        out_data,
        &actual_size
    );

    nvs_close(handle);

    if (ret != ESP_OK)
    {
        return NVS_HandleError(
            "NVS blob read",
            ret
        );
    }

    if (actual_size != size)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    return PROJECT_OK;
}

//写入二进制记录并提交
ProjectError_t Platform_NVS_WriteBlob(
    const char *namespace_name,
    const char *key,
    const void *data,
    size_t size)
{
     nvs_handle_t handle;

    esp_err_t ret;

    /* ---------- 1. 参数检查 ---------- */

    if (namespace_name == NULL ||
        key == NULL ||
        data == NULL ||
        size == 0U)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!nvs_initialized)
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    /* ---------- 2. 读写方式打开命名空间 ---------- */

    ret = nvs_open(
        namespace_name,
        NVS_READWRITE,
        &handle
    );

    if (ret != ESP_OK)
    {
        return NVS_HandleError(
            "NVS write open",
            ret
        );
    }

    /* ---------- 3. 写入完整二进制记录 ---------- */

    ret = nvs_set_blob(
        handle,
        key,
        data,
        size
    );

    if (ret != ESP_OK)
    {
        nvs_close(handle);

        return NVS_HandleError(
            "NVS blob write",
            ret
        );
    }

    /* ---------- 4. 提交写入 ---------- */

    ret = nvs_commit(handle);

    nvs_close(handle);

    if (ret != ESP_OK)
    {
        return NVS_HandleError(
            "NVS commit",
            ret
        );
    }

    return PROJECT_OK;
}