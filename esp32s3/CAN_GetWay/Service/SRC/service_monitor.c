#include "service_monitor.h"

#include "bsp_can.h"
#include "platform_log.h"
#include "service_can.h"
#include "service_can_buffer.h"
#include "service_data.h"
#include "service_offline_cache.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>

/* ==================== 任务参数 ==================== */

#define MONITOR_TASK_STACK_SIZE    4096U
#define MONITOR_TASK_PRIORITY      3U
#define MONITOR_TASK_CORE          tskNO_AFFINITY

#define MONITOR_LOG_PERIOD_MS      1000U
#define MONITOR_LOG_BUFFER_SIZE    192U

/* ==================== 系统资源监控参数 ==================== */

// 最多采集的 FreeRTOS 任务数量
#define MONITOR_MAX_TASKS          32U

// CPU 使用率采用千分比计算，1000 表示 100.0%
#define MONITOR_CPU_SCALE          1000U


/* ==================== 模块私有变量 ==================== */

static TaskHandle_t monitor_task_handle = NULL;

// 任务状态采集缓冲区，避免占用 MonitorTask 栈空间
static TaskStatus_t monitor_task_status[MONITOR_MAX_TASKS];


static void Monitor_LogSnapshot(
    const DataSnapshot_t *snapshot,
    uint32_t read_count,
    uint32_t timeout_count)
{
    char log_buffer[MONITOR_LOG_BUFFER_SIZE];

    // 使用局部快照副本
    const DataSampleRecord_t *record =
        &snapshot->record;

    // 获取当前 ESP32 运行时间
    uint64_t now_ms = Platform_GetUptimeMs();

    // 计算数据年龄
    uint64_t age_ms = now_ms - record->rx_time_ms;

    int written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Read=%" PRIu32
        " Timeout=%" PRIu32
        " Seq=%" PRIu16
        " Value=%" PRIu16
        " Uptime=%" PRIu32 "ms"
        " RxTime=%" PRIu64 "ms"
        " Age=%" PRIu64 "ms",
        read_count,
        timeout_count,
        record->sample.sequence,
        record->sample.value,
        record->sample.uptime_ms,
        record->rx_time_ms,
        age_ms
    );

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("MONITOR", log_buffer);
}


static void __attribute__((format(printf, 2, 3)))
Monitor_LogFormat(const char *tag, const char *format, ...)
{
    char log_buffer[MONITOR_LOG_BUFFER_SIZE];
    va_list args;

    va_start(args, format);
    int written = vsnprintf(log_buffer, sizeof(log_buffer), format, args);
    va_end(args);

    if (written < 0 || (size_t)written >= sizeof(log_buffer))
    {
        Platform_LogInfo(tag, "Statistics formatting failed");
        return;
    }

    Platform_LogInfo(tag, log_buffer);
}

// 将 CAN 控制器状态转换为日志字符串
static const char *Monitor_CanStateToString(
    BspCanState_t state)
{
    switch (state)
    {
        case BSP_CAN_STATE_STOPPED:
            return "STOPPED";

        case BSP_CAN_STATE_RUNNING:
            return "RUNNING";

        case BSP_CAN_STATE_BUS_OFF:
            return "BUS_OFF";

        case BSP_CAN_STATE_RECOVERING:
            return "RECOVERING";

        default:
            return "UNKNOWN";
    }
}

// 驱动接受发送请求与控制器实际发送失败分别统计
static void Monitor_LogCanStats(void)
{
    CanStats_t stats = {0};
    if (Service_CAN_GetStats(&stats) != PROJECT_OK)
    {
        Platform_LogInfo("CAN_STAT", "Get CAN statistics failed");
        return;
    }

    Monitor_LogFormat(
        "CAN_RX_STAT",
        "RX=%" PRIu32 " Invalid=%" PRIu32 " Error=%" PRIu32,
        stats.rx_success_count, stats.rx_invalid_count, stats.rx_error_count
    );
    Monitor_LogFormat(
        "CAN_TX_STAT",
        "Submit=%" PRIu32 " Busy=%" PRIu32 " Timeout=%" PRIu32
        " Invalid=%" PRIu32 " Unavailable=%" PRIu32 " Other=%" PRIu32,
        stats.tx_submit_count, stats.tx_busy_count, stats.tx_timeout_count,
        stats.tx_invalid_count, stats.tx_unavailable_count, stats.tx_other_error_count
    );
    Monitor_LogFormat(
        "CAN_TX_STAT", "ConfigTxReject=%" PRIu32,
        stats.config_tx_result_reject_count
    );
    // CAN 控制器恢复累计统计
    Monitor_LogFormat(
        "CAN_RECOVERY",
        "BusOff=%" PRIu32
        " Request=%" PRIu32
        " Success=%" PRIu32
        " Fail=%" PRIu32
        " Timeout=%" PRIu32,
        stats.bus_off_count,
        stats.recovery_request_count,
        stats.recovery_success_count,
        stats.recovery_fail_count,
        stats.recovery_timeout_count
    );
}

static void Monitor_LogBufferStats(void)
{
    CanBufferStats_t stats = {0};
    if (Service_CAN_GetBufferStats(&stats) != PROJECT_OK)
    {
        Platform_LogInfo("CAN_BUFFER", "Get buffer statistics failed");
        return;
    }

    Monitor_LogFormat(
        "CAN_BUFFER", "RX_Reject=%" PRIu32 " TX_Reject=%" PRIu32,
        stats.rx_reject_count, stats.tx_reject_count
    );
}

static void Monitor_LogControllerStats(void)
{
    BspCanErrorInfo_t error_info = {0};

    BspCanState_t state;

    const char *state_name = "UNKNOWN";

    // 1. 获取控制器运行状态
    if (BSP_CAN_GetState(&state) == PROJECT_OK)
    {
        state_name = Monitor_CanStateToString(state);
    }

    // 2. 获取控制器错误统计
    if (BSP_CAN_GetError(&error_info) != PROJECT_OK)
    {
        Monitor_LogFormat(
            "CAN_CTRL",
            "State=%s Get controller statistics failed",
            state_name
        );

        return;
    }

    // 3. 输出控制器状态及错误计数器
    Monitor_LogFormat(
        "CAN_CTRL",
        "State=%s TEC=%" PRIu32 " REC=%" PRIu32,
        state_name,
        error_info.tx_error_counter,
        error_info.rx_error_counter
    );

    // 4. 输出控制器累计异常统计
    Monitor_LogFormat(
        "CAN_CTRL",
        "TX_Failed=%" PRIu32
        " RX_Missed=%" PRIu32
        " RX_Overrun=%" PRIu32
        " BusError=%" PRIu32,
        error_info.tx_failed_count,
        error_info.rx_missed_count,
        error_info.rx_overrun_count,
        error_info.bus_error_count
    );
}

static void Monitor_LogDataStats(void)
{
    DataStats_t stats = {0};
    if (Service_Data_GetStats(&stats) != PROJECT_OK)
    {
        Platform_LogInfo("DATA_STAT", "Get data statistics failed");
        return;
    }

    Monitor_LogFormat(
        "DATA_STAT",
        "RX=%" PRIu32 " Valid=%" PRIu32 " Invalid=%" PRIu32 " Duplicate=%" PRIu32,
        stats.rx_count, stats.sample_valid_count,
        stats.sample_invalid_count, stats.sample_duplicate_count
    );
    Monitor_LogFormat(
        "DATA_STAT",
        "HB=%" PRIu32 " Config=%" PRIu32 " ConfigReject=%" PRIu32
        " OtherInvalid=%" PRIu32 " Unknown=%" PRIu32,
        stats.heartbeat_count, stats.config_response_count,
        stats.config_response_reject_count, stats.other_invalid_count,
        stats.unknown_count
    );
    // DownsampleGap 是 Gap 的子集，不能相加作为丢帧数
    Monitor_LogFormat(
        "DATA_SEQ",
        "GapEvent=%" PRIu32 " Gap=%" PRIu32
        " DownsampleGap=%" PRIu32 " SeqWrap=%" PRIu32,
        stats.sample_gap_event_count, stats.sample_gap_count,
        stats.downsample_gap_count, stats.sample_sequence_wrap_count
    );
    Monitor_LogFormat(
        "DATA_NODE",
        "SampleWrap=%" PRIu32 " HeartbeatWrap=%" PRIu32
        " Restart=%" PRIu32 " BaselineReset=%" PRIu32,
        stats.sample_uptime_wrap_count, stats.heartbeat_uptime_wrap_count,
        stats.node_restart_count, stats.baseline_reset_count
    );
}

//CPU 负载统计
static void Monitor_LogCpuStats(
    uint64_t total_time,
    uint64_t idle0_time,
    uint64_t idle1_time,
    bool valid)
{
    // 上一次采集的运行时间
    static uint64_t last_total_time = 0U;
    static uint64_t last_idle0_time = 0U;
    static uint64_t last_idle1_time = 0U;

    // 是否已经建立有效统计基准
    static bool baseline_valid = false;

    /* ---------- 1. 检查本次采集结果 ---------- */

    if (!valid)
    {
        baseline_valid = false;

        Platform_LogInfo(
            "SYS_CPU",
            "CPU statistics unavailable"
        );

        return;
    }

    /* ---------- 2. 首次采集建立基准 ---------- */

    if (!baseline_valid)
    {
        last_total_time = total_time;
        last_idle0_time = idle0_time;
        last_idle1_time = idle1_time;

        baseline_valid = true;

        Platform_LogInfo(
            "SYS_CPU",
            "CPU baseline initialized"
        );

        return;
    }

    /* ---------- 3. 计算相邻两次采集的时间差 ---------- */

    uint64_t total_delta =
        total_time - last_total_time;

    uint64_t idle0_delta =
        idle0_time - last_idle0_time;

    uint64_t idle1_delta =
        idle1_time - last_idle1_time;

    /* ---------- 4. 更新下一次统计基准 ---------- */

    last_total_time = total_time;
    last_idle0_time = idle0_time;
    last_idle1_time = idle1_time;

    /* ---------- 5. 检查时间差有效性 ---------- */

    if (total_delta == 0U ||
        idle0_delta > total_delta ||
        idle1_delta > total_delta)
    {
        Platform_LogInfo(
            "SYS_CPU",
            "Invalid CPU statistics interval"
        );

        return;
    }

    /* ---------- 6. 计算各核心 CPU 使用率 ---------- */

    uint32_t core0_load = (uint32_t)(
        ((total_delta - idle0_delta) *
         MONITOR_CPU_SCALE) / total_delta
    );

    uint32_t core1_load = (uint32_t)(
        ((total_delta - idle1_delta) *
         MONITOR_CPU_SCALE) / total_delta
    );

    /* ---------- 7. 计算双核平均使用率 ---------- */

    uint32_t average_load =
        (core0_load + core1_load) / 2U;

    /* ---------- 8. 输出统计结果 ---------- */

    Monitor_LogFormat(
        "SYS_CPU",
        "Core0=%" PRIu32 ".%" PRIu32 "%% "
        "Core1=%" PRIu32 ".%" PRIu32 "%% "
        "Avg=%" PRIu32 ".%" PRIu32 "%%",
        core0_load / 10U,
        core0_load % 10U,
        core1_load / 10U,
        core1_load % 10U,
        average_load / 10U,
        average_load % 10U
    );
}

static void Monitor_LogTaskStats(void)
{
    // FreeRTOS 运行时间统计时钟
    configRUN_TIME_COUNTER_TYPE total_time = 0U;

    // 两个核心的空闲任务累计运行时间
    uint64_t idle0_time = 0U;
    uint64_t idle1_time = 0U;

    bool idle0_found = false;
    bool idle1_found = false;

    // 关键任务历史最小剩余栈空间，单位 B
    // -1 表示本次未找到对应任务
    int32_t can_rx_stack = -1;
    int32_t can_tx_stack = -1;
    int32_t data_stack = -1;
    int32_t config_stack = -1;

    int32_t mock_ui_stack = -1;
    int32_t mock_upload_stack = -1;
    int32_t monitor_stack = -1;

    /* ---------- 1. 获取两个核心的空闲任务句柄 ---------- */

    TaskHandle_t idle0_handle =
        xTaskGetIdleTaskHandleForCore(0);

    TaskHandle_t idle1_handle =
        xTaskGetIdleTaskHandleForCore(1);

    /* ---------- 2. 获取系统任务状态 ---------- */

    UBaseType_t task_count = uxTaskGetSystemState(
        monitor_task_status,
        MONITOR_MAX_TASKS,
        &total_time
    );

    /* ---------- 3. 检查任务状态采集结果 ---------- */

    if (task_count == 0U)
    {
        Monitor_LogFormat(
            "SYS_STACK",
            "Get task state failed Tasks=%u Capacity=%u",
            (unsigned int)uxTaskGetNumberOfTasks(),
            (unsigned int)MONITOR_MAX_TASKS
        );

        Monitor_LogCpuStats(0U, 0U, 0U, false);

        return;
    }

    /* ---------- 4. 遍历任务状态 ---------- */

    for (UBaseType_t i = 0U; i < task_count; i++)
    {
        const TaskStatus_t *task =
            &monitor_task_status[i];

        /* 获取 Core 0 空闲任务累计运行时间 */

        if (task->xHandle == idle0_handle)
        {
            idle0_time = task->ulRunTimeCounter;
            idle0_found = true;

            continue;
        }

        /* 获取 Core 1 空闲任务累计运行时间 */

        if (task->xHandle == idle1_handle)
        {
            idle1_time = task->ulRunTimeCounter;
            idle1_found = true;

            continue;
        }

        /* 获取任务栈历史最小剩余空间 */

        int32_t stack_free =
            (int32_t)task->usStackHighWaterMark;

        const char *task_name =
            task->pcTaskName;

        if (task_name == NULL)
        {
            continue;
        }

        if (strcmp(task_name, "CanRxTask") == 0)
        {
            can_rx_stack = stack_free;
        }
        else if (strcmp(task_name, "CanTxTask") == 0)
        {
            can_tx_stack = stack_free;
        }
        else if (strcmp(task_name, "DataTask") == 0)
        {
            data_stack = stack_free;
        }
        else if (strcmp(task_name, "ConfigTask") == 0)
        {
            config_stack = stack_free;
        }
        else if (strcmp(task_name, "MockUiTask") == 0)
        {
            mock_ui_stack = stack_free;
        }
        else if (strcmp(task_name, "MockUploadTask") == 0 ||
                 strcmp(task_name, "MockUploadTest") == 0)
        {
            mock_upload_stack = stack_free;
        }
        else if (strcmp(task_name, "MonitorTask") == 0)
        {
            monitor_stack = stack_free;
        }
    }

    /* ---------- 5. 输出 CAN 及数据任务栈统计 ---------- */

    Monitor_LogFormat(
        "SYS_STACK",
        "Tasks=%u "
        "CanRx=%" PRId32 " "
        "CanTx=%" PRId32 " "
        "Data=%" PRId32 " "
        "Config=%" PRId32 " B",
        (unsigned int)task_count,
        can_rx_stack,
        can_tx_stack,
        data_stack,
        config_stack
    );

    /* ---------- 6. 输出其他业务任务栈统计 ---------- */

    Monitor_LogFormat(
        "SYS_STACK",
        "MockUi=%" PRId32 " "
        "MockUpload=%" PRId32 " "
        "Monitor=%" PRId32 " B",
        mock_ui_stack,
        mock_upload_stack,
        monitor_stack
    );

    /* ---------- 7. 使用本次采集结果计算 CPU 负载 ---------- */

    Monitor_LogCpuStats(
        total_time,
        idle0_time,
        idle1_time,
        idle0_found && idle1_found
    );
}

static void MonitorTask(void *arg)
{
    (void)arg;

    // MonitorTask 独立快照副本
    DataSnapshot_t snapshot = {0};

    // MonitorTask 独立统计
    uint32_t read_count = 0U;
    uint32_t timeout_count = 0U;

    // 固定周期运行参数
    TickType_t last_wake_time = xTaskGetTickCount();

    const TickType_t monitor_period =
        pdMS_TO_TICKS(MONITOR_LOG_PERIOD_MS);
    for (;;)
    {
        // 1. 输出当前任务运行信息
        Platform_LogCurrentTaskInfo();

        // 2. 获取最新快照副本
        ProjectError_t ret =
            Service_Data_GetSnapshot(&snapshot);

        // 3. 处理快照读取结果
        switch (ret)
        {
            case PROJECT_OK:

                // 成功读取有效快照
                read_count++;

                Monitor_LogSnapshot(
                    &snapshot,
                    read_count,
                    timeout_count
                );

                break;

            case PROJECT_ERR_NO_DATA:

                // 尚未收到有效采样
                Platform_LogInfo(
                    "MONITOR",
                    "Waiting for valid sample"
                );

                break;

            case PROJECT_ERR_TIMEOUT:

                // 获取互斥锁超时
                timeout_count++;

                Platform_LogInfo(
                    "MONITOR",
                    "Snapshot read timeout"
                );

                break;

            default:

                // 其他读取异常
                Platform_LogInfo(
                    "MONITOR",
                    "Get snapshot failed"
                );

                break;
        }
        // 4. 无有效采样时也输出通信统计
        Monitor_LogCanStats();
        Monitor_LogBufferStats();
        Monitor_LogControllerStats();
        Monitor_LogDataStats();

        // 5. 输出离线缓存统计
        Service_OfflineCache_LogStats();

        // 6. 输出内部 RAM 和 PSRAM 统计
        Service_Monitor_LogHeapStats();

        // 7. 输出任务栈余量及双核 CPU 负载
        Monitor_LogTaskStats();

        // 8. 保持固定监控周期
        vTaskDelayUntil(&last_wake_time, monitor_period);
    }
}

ProjectError_t Service_Monitor_Start(void)
{
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        MonitorTask,
        "MonitorTask",
        MONITOR_TASK_STACK_SIZE,
        NULL,
        MONITOR_TASK_PRIORITY,
        &monitor_task_handle,
        MONITOR_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        Platform_LogInfo("APP", "MonitorTask creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }

    Platform_LogInfo("APP", "MonitorTask created");
    return PROJECT_OK;
}
