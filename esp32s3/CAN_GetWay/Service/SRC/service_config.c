#include "service_config.h"

#include "platform_log.h"
#include "platform_nvs.h"
#include "service_can_buffer.h"
#include "service_node.h"
#include "can_protocol.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"


#include <stdarg.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ==================== 配置任务参数 ==================== */
#define CONFIG_TASK_STACK_SIZE     4096U
#define CONFIG_TASK_PRIORITY       6U
#define CONFIG_TASK_CORE           0

// 配置应答队列长度
#define CONFIG_RESPONSE_QUEUE_SIZE      16U
// 配置发送结果队列长度
#define CONFIG_TX_RESULT_QUEUE_SIZE     4U
// 配置快照读取超时
#define CONFIG_SNAPSHOT_TIMEOUT_MS      10U
// 等待发送任务反馈的保护超时
#define CONFIG_TX_WAIT_TIMEOUT_MS       1000U
// 日志缓冲区大小
#define CONFIG_LOG_BUFFER_SIZE          192U

/* ==================== NVS 业务配置参数 ==================== */

#define CONFIG_NVS_NAMESPACE            "gateway"
#define CONFIG_NVS_BUSINESS_KEY         "business"
#if DAY14_NVS_FAULT_TEST
#define CONFIG_NVS_KEY                  "d14_fault"
#else
#define CONFIG_NVS_KEY                  CONFIG_NVS_BUSINESS_KEY
#endif

#define CONFIG_NVS_MAGIC                0x43464731UL
#define CONFIG_NVS_VERSION              1U

#define CONFIG_NVS_SAMPLE_VALID         0x01U
#define CONFIG_NVS_REPORT_VALID         0x02U
#define CONFIG_NVS_SOURCE_VALID         0x04U
#define CONFIG_NVS_ENABLED_VALID        0x08U

#define CONFIG_NVS_ALL_VALID            0x0FU

#define CONFIG_NVS_WORD_COUNT           8U

/* ==================== Day14 测试参数 ==================== */

#ifndef DAY14_NVS_SAVE_TEST
#define DAY14_NVS_SAVE_TEST             0
#endif

// 调试日志开关
#define CONFIG_PERIODIC_TEST            (DAY09_CONFIG_TEST || DAY10_CONFIG_FAULT_TEST)
#define CONFIG_DEBUG_LOG_ENABLE         (CONFIG_PERIODIC_TEST || DAY10_CONFIG_TEST)

#if CONFIG_DEBUG_LOG_ENABLE
#define CONFIG_TEST_START_DELAY_MS      3000U
#endif

#if CONFIG_PERIODIC_TEST
#define CONFIG_TEST_INTERVAL_MS         6000U
#endif

#if DAY10_CONFIG_FAULT_TEST
#define CONFIG_FAULT_CASE_COUNT         11U
#endif

/* ==================== Day10 自动化配置测试 ==================== */
#if DAY10_CONFIG_TEST

// 应答完成后的观察时间，独立于应答超时
#define CONFIG_TEST_NORMAL_WAIT_MS      3000U
#define CONFIG_TEST_EFFECT_WAIT_MS      5000U
#define CONFIG_TEST_QUERY_WAIT_MS       1000U

typedef struct
{
    const char *name;
    uint8_t parameter_id;
    uint16_t request_value;
    uint8_t expected_result;    // 预期协议结果码
    uint16_t expected_value;    // 预期实际生效值
    uint32_t observe_ms;
} ConfigTestCase_t;

// 按 CAN 通信协议 A、B 组顺序执行，查询沿用 A 组结束时的配置。
static const ConfigTestCase_t config_test_cases[] =
{
    // 设置采样周期为 10 ms
    {
        .name = "A01",
        .parameter_id = CAN_CONFIG_PARAM_SAMPLE_PERIOD,
        .request_value = 10U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 10U,
        .observe_ms = CONFIG_TEST_NORMAL_WAIT_MS
    },
    // 设置上报周期为 20 ms
    {
        .name = "A02",
        .parameter_id = CAN_CONFIG_PARAM_REPORT_PERIOD,
        .request_value = 20U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 20U,
        .observe_ms = CONFIG_TEST_EFFECT_WAIT_MS
    },
    // 切换至三角波
    {
        .name = "A03",
        .parameter_id = CAN_CONFIG_PARAM_SOURCE,
        .request_value = CAN_CONFIG_SOURCE_TRIANGLE,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = CAN_CONFIG_SOURCE_TRIANGLE,
        .observe_ms = CONFIG_TEST_EFFECT_WAIT_MS
    },
    // ADC 暂不可用，保留三角波
    {
        .name = "A04",
        .parameter_id = CAN_CONFIG_PARAM_SOURCE,
        .request_value = CAN_CONFIG_SOURCE_ADC,
        .expected_result = CAN_CONFIG_RESULT_UNAVAILABLE,
        .expected_value = CAN_CONFIG_SOURCE_TRIANGLE,
        .observe_ms = CONFIG_TEST_NORMAL_WAIT_MS
    },
    // 停止采集
    {
        .name = "A05",
        .parameter_id = CAN_CONFIG_PARAM_ENABLED,
        .request_value = 0U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 0U,
        .observe_ms = CONFIG_TEST_EFFECT_WAIT_MS
    },
    // 恢复采集
    {
        .name = "A06",
        .parameter_id = CAN_CONFIG_PARAM_ENABLED,
        .request_value = 1U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 1U,
        .observe_ms = CONFIG_TEST_EFFECT_WAIT_MS
    },
    // 查询采样周期
    {
        .name = "B01",
        .parameter_id = CAN_CONFIG_QUERY_SAMPLE_PERIOD,
        .request_value = 0U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 10U,
        .observe_ms = CONFIG_TEST_QUERY_WAIT_MS
    },
    // 查询上报周期
    {
        .name = "B02",
        .parameter_id = CAN_CONFIG_QUERY_REPORT_PERIOD,
        .request_value = 0U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 20U,
        .observe_ms = CONFIG_TEST_QUERY_WAIT_MS
    },
    // 查询数据源
    {
        .name = "B03",
        .parameter_id = CAN_CONFIG_QUERY_SOURCE,
        .request_value = 0U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = CAN_CONFIG_SOURCE_TRIANGLE,
        .observe_ms = CONFIG_TEST_QUERY_WAIT_MS
    },
    // 查询采集使能
    {
        .name = "B04",
        .parameter_id = CAN_CONFIG_QUERY_ENABLED,
        .request_value = 0U,
        .expected_result = CAN_CONFIG_RESULT_OK,
        .expected_value = 1U,
        .observe_ms = CONFIG_TEST_QUERY_WAIT_MS
    }
};

#define CONFIG_TEST_CASE_COUNT \
    (sizeof(config_test_cases) / sizeof(config_test_cases[0]))

// 仅由 ConfigTask 推进，每次启动执行一轮。
typedef struct
{
    size_t index;
    uint32_t pass_count;
    uint32_t fail_count;
    uint32_t retry_count;
    uint16_t request_sequence;
    uint64_t next_time_ms;
    bool started;
    bool waiting_result;
    bool finished;
} ConfigTestContext_t;

#endif /* DAY10_CONFIG_TEST */

/* ==================== NVS 业务配置记录 ==================== */

typedef struct
{
    uint32_t magic;                 // 记录标识

    uint16_t version;               // 数据格式版本

    uint16_t valid_mask;            // 已确认参数有效位

    uint16_t sample_period_ms;      // 采样周期

    uint16_t report_period_ms;      // 上报周期

    uint16_t data_source;           // 数据源

    uint16_t sampling_enabled;      // 采集使能

} ConfigNvsRecord_t;

_Static_assert(
    sizeof(ConfigNvsRecord_t) ==
        CONFIG_NVS_WORD_COUNT * sizeof(uint16_t),
    "Unexpected ConfigNvsRecord_t size"
);


/* ==================== NVS 上电恢复阶段 ==================== */

typedef enum
{
    CONFIG_RESTORE_IDLE = 0,

    CONFIG_RESTORE_WAIT_NODE,

    CONFIG_RESTORE_WRITE,

    CONFIG_RESTORE_VERIFY,

    CONFIG_RESTORE_SUCCESS,

    CONFIG_RESTORE_FAILED

} ConfigRestoreStage_t;


/* ==================== 模块私有变量 ==================== */
// 配置任务句柄
static TaskHandle_t config_task_handle = NULL;
// 配置请求队列，仅允许一个待处理请求
static QueueHandle_t request_queue = NULL;
// 配置应答队列
static QueueHandle_t response_queue = NULL;
// CAN 发送结果队列
static QueueHandle_t tx_result_queue = NULL;
// 配置服务共享数据互斥锁
static SemaphoreHandle_t config_mutex = NULL;
// 配置服务运行上下文，仅由 ConfigTask 修改
static ConfigSnapshot_t config_context = {0};
// 对外发布的配置状态快照
static ConfigSnapshot_t config_snapshot = {0};
// 已确认的节点配置
static ConfigConfirmed_t confirmed_config = {0};
// 仅由 ConfigTask 推进，0 表示无待执行的恢复查询。
static uint8_t recovery_query = 0U;

/* ==================== NVS 运行变量 ==================== */

// NVS 是否允许正常进行业务读写
static bool config_nvs_ready = false;

#if DAY14_NVS_SAVE_TEST
// 仅在 NVS 明确返回记录不存在时，允许一次自动保存测试。
static bool nvs_save_test_pending = false;
#endif

// 最近一次成功读取或成功提交的持久化记录
static ConfigNvsRecord_t config_nvs_record = {0};

// 上电恢复进度，仅由 ConfigTask 修改
static ConfigRestoreStage_t restore_stage =
    CONFIG_RESTORE_IDLE;

// 当前恢复的设置参数编号，范围 0x01~0x04
static uint8_t restore_parameter =
    CAN_CONFIG_PARAM_SAMPLE_PERIOD;

// 当前在途请求是否由上电恢复流程发起
static bool restore_request_active = false;

// 当前是否需要阻止普通业务请求插入恢复过程
// 由 config_mutex 保护
static bool restore_reserved = false;

#if DAY14_NVS_FAULT_TEST
// 仅 ConfigTask 使用。0 表示未运行或已结束。
static unsigned int fault_step;
static unsigned int fault_injected;
static const char *fault_reason;
static ConfigNvsRecord_t fault_original;
#endif


// 下一个请求序号
static uint16_t next_request_sequence =
    CONFIG_INITIAL_SEQUENCE;

// 由 config_mutex 保护。0 保留给界面的空闲状态。
static uint32_t next_request_id = 1U;

// 当前请求编码后的 CAN 帧
static CanFrame_t current_request_frame = {0};
// 当前发送等待开始时间
static uint64_t tx_wait_start_ms = 0U;
// 模块初始化完成标志
static bool config_ready = false;
// 请求入口占用标志，由互斥锁保护
static bool request_reserved = false;
// 离线配置失效事件
static bool invalidate_pending = false;
// 保护初始化状态及离线事件
static portMUX_TYPE config_event_lock =
    portMUX_INITIALIZER_UNLOCKED;


static bool Config_HasInvalidateEvent(void);


//日志输出
static void Config_Log(const char *format, ...)
{
    char log_buffer[CONFIG_LOG_BUFFER_SIZE];

    va_list args;

    va_start(args, format);

    int written = vsnprintf(
        log_buffer,
        sizeof(log_buffer),
        format,
        args
    );

    va_end(args);

    if (written < 0 ||
        (size_t)written >= sizeof(log_buffer))
    {
        return;
    }

    Platform_LogInfo("CONFIG", log_buffer);
}

#if CONFIG_DEBUG_LOG_ENABLE

#define CONFIG_DEBUG_LOG(...) \
    Config_Log(__VA_ARGS__)

#else

#define CONFIG_DEBUG_LOG(...) \
    ((void)0)

#endif

//初始化状态检查
static bool Config_IsReady(void)
{
    bool ready;

    portENTER_CRITICAL(&config_event_lock);

    ready = config_ready;

    portEXIT_CRITICAL(&config_event_lock);

    return ready;
}

//状态字符串转换
const char *Service_Config_StateToString(ConfigState_t state)
{
    switch (state)
    {
        case CONFIG_STATE_IDLE:
            return "IDLE";

        case CONFIG_STATE_WAIT_TX:
            return "WAIT_TX";

        case CONFIG_STATE_WAIT_RESPONSE:
            return "WAIT_RESPONSE";

        case CONFIG_STATE_SUCCESS:
            return "SUCCESS";

        case CONFIG_STATE_FAILED:
            return "FAILED";

        case CONFIG_STATE_TIMEOUT:
            return "TIMEOUT";

        default:
            return "INVALID";
    }
}

//参数合法性检查
static bool Config_IsValidRequest(const ConfigRequest_t *request)
{
    if (request == NULL)
    {
        return false;
    }

    // 当前仅支持 F103 节点
    if (request->node_id != CAN_ID_F103_NODE)
    {
        return false;
    }
    switch (request->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
        case CAN_CONFIG_QUERY_REPORT_PERIOD:
        case CAN_CONFIG_QUERY_SOURCE:
        case CAN_CONFIG_QUERY_ENABLED:
            return request->value == 0U;

        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

            return request->value >= 1U &&
                   request->value <= 1000U;

        case CAN_CONFIG_PARAM_REPORT_PERIOD:

            return request->value >= 1U &&
                   request->value <= 10000U;

        case CAN_CONFIG_PARAM_SOURCE:
            return request->value <= CAN_CONFIG_SOURCE_ADC;

        case CAN_CONFIG_PARAM_ENABLED:
            return request->value <= 1U;

        default:
            return false;
    }
}

//获取参数对应的 NVS 有效位
static uint16_t Config_NvsParamMask(
    uint8_t parameter_id)
{
     switch (parameter_id)
    {
        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:
            return CONFIG_NVS_SAMPLE_VALID;

        case CAN_CONFIG_PARAM_REPORT_PERIOD:
            return CONFIG_NVS_REPORT_VALID;

        case CAN_CONFIG_PARAM_SOURCE:
            return CONFIG_NVS_SOURCE_VALID;

        case CAN_CONFIG_PARAM_ENABLED:
            return CONFIG_NVS_ENABLED_VALID;

        default:
            return 0U;
    }
}

//获取持久化记录中的参数值
static uint16_t Config_NvsGetValue(
    const ConfigNvsRecord_t *record,
    uint8_t parameter_id)
{
    switch (parameter_id)
    {
        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:
            return record->sample_period_ms;

        case CAN_CONFIG_PARAM_REPORT_PERIOD:
            return record->report_period_ms;

        case CAN_CONFIG_PARAM_SOURCE:
            return record->data_source;

        case CAN_CONFIG_PARAM_ENABLED:
            return record->sampling_enabled;

        default:
            return 0U;
    }
}

//检查 NVS 业务记录是否合法
static bool Config_NvsIsValid(
    const ConfigNvsRecord_t *record)
{
    if (record == NULL)
    {
        return false;
    }

    /* ---------- 1. 检查记录标识及版本 ---------- */

    if (record->magic != CONFIG_NVS_MAGIC ||
        record->version != CONFIG_NVS_VERSION)
    {
        return false;
    }

    /* ---------- 2. 检查有效标志 ---------- */

    if (record->valid_mask == 0U ||
        (record->valid_mask &
         (uint16_t)(~CONFIG_NVS_ALL_VALID)) != 0U)
    {
        return false;
    }

    /* ---------- 3. 检查所有已保存参数 ---------- */

    for (uint8_t id = CAN_CONFIG_PARAM_SAMPLE_PERIOD;
         id <= CAN_CONFIG_PARAM_ENABLED;
         id++)
    {
        uint16_t mask = Config_NvsParamMask(id);

        if ((record->valid_mask & mask) == 0U)
        {
            continue;
        }

        ConfigRequest_t request = {
            .node_id = CAN_ID_F103_NODE,

            .parameter_id = id,

            .value = Config_NvsGetValue(
                record,
                id
            )
        };

        if (!Config_IsValidRequest(&request))
        {
            return false;
        }
    }

    return true;
}

//初始化 NVS 并读取上次保存的业务配置
static void Config_NvsLoad(const char *key)
{
    ConfigNvsRecord_t record = {0};

    ProjectError_t ret;

#if DAY14_NVS_SAVE_TEST
    nvs_save_test_pending = false;
#endif

    /* ---------- 1. 初始化运行状态 ---------- */

    config_nvs_ready = false;

    config_nvs_record = (ConfigNvsRecord_t){
        .magic = CONFIG_NVS_MAGIC,

        .version = CONFIG_NVS_VERSION,

        .valid_mask = 0U
    };

    restore_stage = CONFIG_RESTORE_IDLE;

    restore_parameter =
        CAN_CONFIG_PARAM_SAMPLE_PERIOD;

    restore_request_active = false;

    /* ---------- 2. 初始化 NVS ---------- */

    ret = Platform_NVS_Init();

    if (ret != PROJECT_OK)
    {
        Config_Log(
            "NVS initialization failed Error=%d",
            (int)ret
        );

        return;
    }

    /* ---------- 3. 读取持久化记录 ---------- */

    ret = Platform_NVS_ReadBlob(
        CONFIG_NVS_NAMESPACE,
        key,
        &record,
        sizeof(record)
    );

    /* ---------- 4. 首次启动或无记录 ---------- */

    if (ret == PROJECT_ERR_NO_DATA)
    {
        config_nvs_ready = true;
#if DAY14_NVS_SAVE_TEST
        nvs_save_test_pending = true;
#endif

        Config_Log(
            "NVS no saved configuration, skip restore"
        );

        return;
    }

    /* ---------- 5. 记录长度或类型异常 ---------- */

    if (ret == PROJECT_ERR_INVALID_ARG)
    {
        config_nvs_ready = true;

        Config_Log(
            "NVS invalid record format, skip restore"
        );

        return;
    }

    /* ---------- 6. 其他存储读取错误 ---------- */

    if (ret != PROJECT_OK)
    {
        Config_Log(
            "NVS read failed Error=%d, writes disabled",
            (int)ret
        );

        return;
    }

    config_nvs_ready = true;

    /* ---------- 7. 检查业务参数合法性 ---------- */

    if (!Config_NvsIsValid(&record))
    {
        Config_Log(
            "NVS invalid business configuration, skip restore"
        );

        return;
    }

    /* ---------- 8. 保存有效目标记录 ---------- */

    config_nvs_record = record;

    restore_stage = CONFIG_RESTORE_WAIT_NODE;

    Config_Log(
        "NVS loaded Mask=0x%02X Sample=%u Report=%u "
        "Source=%u Enabled=%u",
        (unsigned int)record.valid_mask,
        (unsigned int)record.sample_period_ms,
        (unsigned int)record.report_period_ms,
        (unsigned int)record.data_source,
        (unsigned int)record.sampling_enabled
    );

    Config_Log(
        "NVS restore waiting for F103 heartbeat"
    );
}

//保存已经由 F103 成功确认的业务设置
static void Config_NvsSaveConfirmed(
    const ConfigResult_t *result)
{
    if (result == NULL ||
        !config_nvs_ready ||
        !result->valid ||
        !result->response_valid ||
        result->state != CONFIG_STATE_SUCCESS ||
        result->error_code != PROJECT_OK ||
        result->result_code != CAN_CONFIG_RESULT_OK ||
        result->node_id != CAN_ID_F103_NODE)
    {
        return;
    }

    /* ---------- 1. 普通查询不写入 NVS ---------- */

    uint16_t mask =
        Config_NvsParamMask(result->parameter_id);

    if (mask == 0U)
    {
        return;
    }

    /* ---------- 2. 使用实际生效值检查业务范围 ---------- */

    ConfigRequest_t confirmed_request = {
        .node_id = result->node_id,

        .parameter_id = result->parameter_id,

        .value = result->effective_value
    };

    if (!Config_IsValidRequest(&confirmed_request) ||
        result->requested_value != result->effective_value)
    {
        Config_Log(
            "NVS save rejected Param=0x%02X Value=%u",
            (unsigned int)result->parameter_id,
            (unsigned int)result->effective_value
        );

        return;
    }

    /* ---------- 3. 相同配置无需重复写 Flash ---------- */

    if ((config_nvs_record.valid_mask & mask) != 0U &&
        Config_NvsGetValue(
            &config_nvs_record,
            result->parameter_id
        ) == result->effective_value)
    {
        Config_Log(
            "NVS unchanged Param=0x%02X Value=%u",
            (unsigned int)result->parameter_id,
            (unsigned int)result->effective_value
        );

        return;
    }

    /* ---------- 4. 基于上次成功记录构造候选记录 ---------- */

    ConfigNvsRecord_t candidate =
        config_nvs_record;

    switch (result->parameter_id)
    {
        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

            candidate.sample_period_ms =
                result->effective_value;

            break;

        case CAN_CONFIG_PARAM_REPORT_PERIOD:

            candidate.report_period_ms =
                result->effective_value;

            break;

        case CAN_CONFIG_PARAM_SOURCE:

            candidate.data_source =
                result->effective_value;

            break;

        case CAN_CONFIG_PARAM_ENABLED:

            candidate.sampling_enabled =
                result->effective_value;

            break;

        default:
            return;
    }

    candidate.valid_mask |= mask;

    /* ---------- 5. 写入前再次检查完整记录 ---------- */

    if (!Config_NvsIsValid(&candidate))
    {
        Config_Log(
            "NVS candidate validation failed"
        );

        return;
    }

    /* ---------- 6. 提交 NVS ---------- */

    ProjectError_t ret =
        Platform_NVS_WriteBlob(
            CONFIG_NVS_NAMESPACE,
            CONFIG_NVS_KEY,
            &candidate,
            sizeof(candidate)
        );

    if (ret != PROJECT_OK)
    {
        Config_Log(
            "NVS save failed Param=0x%02X Error=%d",
            (unsigned int)result->parameter_id,
            (int)ret
        );

        return;
    }

    /* ---------- 7. 提交成功后更新内存记录 ---------- */

    config_nvs_record = candidate;

    Config_Log(
        "NVS saved Seq=%u Param=0x%02X Value=%u "
        "Mask=0x%02X",
        (unsigned int)result->request_sequence,
        (unsigned int)result->parameter_id,
        (unsigned int)result->effective_value,
        (unsigned int)candidate.valid_mask
    );
}

//控制上电恢复期间的普通请求入口
static void Config_SetRestoreReserved(bool reserved)
{
    if (xSemaphoreTake(
            config_mutex,
            portMAX_DELAY
        ) == pdTRUE)
    {
        restore_reserved = reserved;

        xSemaphoreGive(config_mutex);
    }
}

//结束本轮 NVS 上电恢复
static void Config_RestoreFinish(
    bool success,
    const char *reason)
{
    restore_request_active = false;

    restore_stage = success
        ? CONFIG_RESTORE_SUCCESS
        : CONFIG_RESTORE_FAILED;

#if DAY14_NVS_FAULT_TEST
    fault_reason = reason;
#else
    Config_SetRestoreReserved(false);
#endif

    Config_Log(
        "NVS restore %s Reason=%s",
        success ? "SUCCESS" : "FAILED",
        reason
    );
}

//处理上电恢复内部请求的最终结果
static void Config_RestoreOnResult(
    const ConfigResult_t *result)
{
    restore_request_active = false;

    /* ---------- 1. 检查请求最终结果 ---------- */

    if (!result->valid ||
        !result->response_valid ||
        result->state != CONFIG_STATE_SUCCESS ||
        result->error_code != PROJECT_OK ||
        result->result_code != CAN_CONFIG_RESULT_OK)
    {
        Config_Log(
            "NVS restore request failed "
            "Req=%" PRIu32 " Param=0x%02X State=%s",
            result->request_id,
            (unsigned int)result->parameter_id,
            Service_Config_StateToString(result->state)
        );

        Config_RestoreFinish(
            false,
            "RequestFailed"
        );

        return;
    }

    /* ---------- 2. 恢复设置阶段 ---------- */

    if (restore_stage == CONFIG_RESTORE_WRITE)
    {
        uint16_t expected = Config_NvsGetValue(
            &config_nvs_record,
            restore_parameter
        );

        if (result->parameter_id != restore_parameter ||
            result->effective_value != expected)
        {
            Config_RestoreFinish(
                false,
                "WriteValueMismatch"
            );

            return;
        }

        Config_Log(
            "NVS restore applied Param=0x%02X Value=%u",
            (unsigned int)restore_parameter,
            (unsigned int)result->effective_value
        );

        restore_parameter++;

        return;
    }

    /* ---------- 3. 回读验证阶段 ---------- */

    if (restore_stage == CONFIG_RESTORE_VERIFY)
    {
        uint8_t query_id =
            (uint8_t)(
                restore_parameter |
                CAN_CONFIG_QUERY_FLAG
            );

        if (result->parameter_id != query_id)
        {
            Config_RestoreFinish(
                false,
                "QueryIdMismatch"
            );

            return;
        }

        uint16_t mask =
            Config_NvsParamMask(restore_parameter);

        uint16_t expected =
            Config_NvsGetValue(
                &config_nvs_record,
                restore_parameter
            );

        bool saved =
            (config_nvs_record.valid_mask & mask) != 0U;

        uint16_t actual = result->effective_value;
#if DAY14_NVS_FAULT_TEST
        // 只改变比对副本，保留真实应答、节点快照和 NVS。
        if (fault_step == 3U && saved && actual == expected)
        {
            actual = expected == 1U ? 2U : expected - 1U;
            fault_injected++;
            Config_Log("DAY14 F03 inject mismatch Real=%u Compare=%u",
                       (unsigned int)result->effective_value, (unsigned int)actual);
        }
#endif

        Config_Log(
            "NVS readback Param=0x%02X Actual=%u "
            "Saved=%u Expected=%u",
            (unsigned int)restore_parameter,
            (unsigned int)actual,
            (unsigned int)saved,
            (unsigned int)expected
        );

        /* 仅比较已经保存过的目标参数 */
        if (saved && actual != expected)
        {
            Config_RestoreFinish(
                false,
                "ReadbackMismatch"
            );

            return;
        }

        restore_parameter++;

        if (restore_parameter >
            CAN_CONFIG_PARAM_ENABLED)
        {
            Config_RestoreFinish(
                true,
                "ReadbackMatched"
            );
        }

        return;
    }

    Config_RestoreFinish(
        false,
        "UnexpectedStage"
    );
}




/* ==================== 快照管理 ==================== */
//发布当前配置状态
static void Config_PublishSnapshot(void)
{
    if (xSemaphoreTake(config_mutex, portMAX_DELAY)!= pdTRUE)
    {
        return;
    }

    config_snapshot = config_context;

    xSemaphoreGive(config_mutex);
}

//获取配置服务运行快照
ProjectError_t Service_Config_GetSnapshot(ConfigSnapshot_t *out_snapshot)
{
    if (out_snapshot == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    TickType_t timeout_ticks =
        pdMS_TO_TICKS(CONFIG_SNAPSHOT_TIMEOUT_MS);

    if (timeout_ticks == 0U)
    {
        timeout_ticks = 1U;
    }

    if (xSemaphoreTake(config_mutex, timeout_ticks)
        != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    *out_snapshot = config_snapshot;

    // 普通请求在排队、初始化或上电恢复期间均不能提交。
    out_snapshot->busy = request_reserved ||
                         restore_reserved ||
                         recovery_query != 0U ||
                         Config_HasInvalidateEvent();

    xSemaphoreGive(config_mutex);

    return PROJECT_OK;
}

//获取已确认配置副本
ProjectError_t Service_Config_GetConfirmed(ConfigConfirmed_t *out_confirmed)
{
    if (out_confirmed == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    TickType_t timeout_ticks =
        pdMS_TO_TICKS(CONFIG_SNAPSHOT_TIMEOUT_MS);

    if (timeout_ticks == 0U)
    {
        timeout_ticks = 1U;
    }

    if (xSemaphoreTake(config_mutex, timeout_ticks)
        != pdTRUE)
    {
        return PROJECT_ERR_TIMEOUT;
    }

    // 失效事件尚未处理时，禁止 DataTask 把旧版本应用到新一轮恢复。
    portENTER_CRITICAL(&config_event_lock);
    bool pending = invalidate_pending;
    portEXIT_CRITICAL(&config_event_lock);
    if (pending)
    {
        xSemaphoreGive(config_mutex);
        return PROJECT_ERR_BUSY;
    }
    *out_confirmed = confirmed_config;

    xSemaphoreGive(config_mutex);

    return PROJECT_OK;
}

static const char *Config_SourceToString(ConfigSource_t source)
{
    switch (source)
    {
        case CONFIG_SOURCE_TOUCH:
            return "TOUCH";

        case CONFIG_SOURCE_HOST:
            return "HOST";

        case CONFIG_SOURCE_NODE_RECOVERY:
            return "NODE_RECOVERY";

        case CONFIG_SOURCE_NVS_RESTORE:
            return "NVS_RESTORE";

        default:
            return "LEGACY";
    }
}

//配置请求统一提交入口
static ProjectError_t Config_SubmitRequest(
    const ConfigRequest_t *request,
    ConfigSource_t source,
    uint32_t *out_request_id)
{
    if (out_request_id != NULL)
    {
        *out_request_id = 0U;
    }

    if (!Config_IsValidRequest(request))
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    if (xSemaphoreTake(config_mutex, 0U) != pdTRUE)
    {
        return PROJECT_ERR_BUSY;
    }
    const bool internal_request =
        source == CONFIG_SOURCE_NODE_RECOVERY ||
        source == CONFIG_SOURCE_NVS_RESTORE;

    if (request_reserved || Config_HasInvalidateEvent() ||
        (!internal_request && (restore_reserved || recovery_query != 0U)))
    {
        xSemaphoreGive(config_mutex);
        return PROJECT_ERR_BUSY;
    }

    ConfigRequest_t queued_request = *request;
    queued_request.source = source;
    queued_request.request_id = next_request_id;

    request_reserved = true;

    if (xQueueSend(request_queue, &queued_request, 0U) != pdPASS)
    {
        request_reserved = false;
        xSemaphoreGive(config_mutex);
        return PROJECT_ERR_BUSY;
    }

    if (++next_request_id == 0U)
    {
        next_request_id = 1U;
    }

    if (out_request_id != NULL)
    {
        *out_request_id = queued_request.request_id;
    }

    xSemaphoreGive(config_mutex);
    xTaskNotifyGive(config_task_handle);

    return PROJECT_OK;
}

ProjectError_t Service_Config_Submit(const ConfigRequest_t *request)
{
    return Config_SubmitRequest(request, CONFIG_SOURCE_LEGACY, NULL);
}


//普通业务配置请求提交
ProjectError_t Service_Config_SubmitTracked(
    const ConfigRequest_t *request,
    ConfigSource_t source,
    uint32_t *out_request_id)
{
    if (out_request_id == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (source != CONFIG_SOURCE_TOUCH && source != CONFIG_SOURCE_HOST)
    {
        *out_request_id = 0U;
        return PROJECT_ERR_INVALID_ARG;
    }

    return Config_SubmitRequest(request, source, out_request_id);
}

//配置应答转交
ProjectError_t Service_Config_OnResponse(const ConfigResponseRecord_t *record)
{
    if (record == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 非阻塞方式转交应答副本
    if (xQueueSend(response_queue, record, 0U)
        != pdPASS)
    {
        return PROJECT_ERR_BUSY;
    }

    // 唤醒配置任务
    xTaskNotifyGive(config_task_handle);

    return PROJECT_OK;
}

//CAN 发送结果转交
ProjectError_t Service_Config_OnTxResult(const ConfigTxResult_t *result)
{
    if (result == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }

    if (!Config_IsReady())
    {
        return PROJECT_ERR_UNAVAILABLE;
    }

    // 非阻塞方式转交发送结果
    if (xQueueSend(tx_result_queue, result, 0U)
        != pdPASS)
    {
        return PROJECT_ERR_BUSY;
    }

    // 唤醒配置任务
    xTaskNotifyGive(config_task_handle);

    return PROJECT_OK;
}

//节点配置失效通知
// 由 DataTask 在节点进入离线状态时调用
void Service_Config_OnNodeOffline(void)
{
    if (!Config_IsReady())
    {
        return;
    }

    portENTER_CRITICAL(&config_event_lock);

    invalidate_pending = true;

    portEXIT_CRITICAL(&config_event_lock);

    xTaskNotifyGive(config_task_handle);
}

//处理配置失效事件
static bool Config_HasInvalidateEvent(void)
{
    bool pending;

    portENTER_CRITICAL(&config_event_lock);

    pending = invalidate_pending;

    portEXIT_CRITICAL(&config_event_lock);

    return pending;
}

//清除旧配置确认标志
static void Config_InvalidateConfirmed(void)
{
    if (xSemaphoreTake(config_mutex, portMAX_DELAY)
        != pdTRUE)
    {
        return;
    }

    confirmed_config.sample_period_confirmed = false;

    confirmed_config.report_period_confirmed = false;

    confirmed_config.data_source_confirmed = false;
    confirmed_config.sampling_enabled_confirmed = false;

    confirmed_config.version++;

    recovery_query = CAN_CONFIG_QUERY_SAMPLE_PERIOD;

    portENTER_CRITICAL(&config_event_lock);
    invalidate_pending = false;
    portEXIT_CRITICAL(&config_event_lock);
    xSemaphoreGive(config_mutex);

    Config_Log("Node offline or restarted, configuration invalidated");
}

//已确认配置更新
static void Config_UpdateConfirmed(const CanConfigResponse_t *response)
{
    bool changed = false;

    if (xSemaphoreTake(config_mutex, portMAX_DELAY)
        != pdTRUE)
    {
        return;
    }

    switch (response->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
        case CAN_CONFIG_PARAM_SAMPLE_PERIOD:

            if (!confirmed_config.sample_period_confirmed ||
                confirmed_config.sample_period_ms !=
                    response->effective_period_ms)
            {
                changed = true;
            }

            confirmed_config.sample_period_ms =
                response->effective_period_ms;

            confirmed_config.sample_period_confirmed = true;

            break;

        case CAN_CONFIG_QUERY_REPORT_PERIOD:
        case CAN_CONFIG_PARAM_REPORT_PERIOD:

            if (!confirmed_config.report_period_confirmed ||
                confirmed_config.report_period_ms !=
                    response->effective_period_ms)
            {
                changed = true;
            }

            confirmed_config.report_period_ms =
                response->effective_period_ms;

            confirmed_config.report_period_confirmed = true;

            break;

        case CAN_CONFIG_QUERY_SOURCE:
        case CAN_CONFIG_PARAM_SOURCE:
            changed = !confirmed_config.data_source_confirmed ||
                      confirmed_config.data_source != response->effective_period_ms;
            confirmed_config.data_source = (uint8_t)response->effective_period_ms;
            confirmed_config.data_source_confirmed = true;
            break;

        case CAN_CONFIG_QUERY_ENABLED:
        case CAN_CONFIG_PARAM_ENABLED:
            changed = !confirmed_config.sampling_enabled_confirmed ||
                      confirmed_config.sampling_enabled != (response->effective_period_ms != 0U);
            confirmed_config.sampling_enabled = response->effective_period_ms != 0U;
            confirmed_config.sampling_enabled_confirmed = true;
            break;

        default:
            break;
    }

    // 仅在配置内容或确认状态变化时更新版本号
    if (changed)
    {
        confirmed_config.version++;
    }

    xSemaphoreGive(config_mutex);
}

//请求结束处理
static void Config_FinishRequest(
    ConfigState_t final_state,
    ProjectError_t error_code,
    const ConfigResponseRecord_t *record)
{
    const ConfigRequest_t *request = &config_context.request;

    ConfigResult_t result = {
        .valid = true,
        .source = request->source,
        .request_id = request->request_id,
        .node_id = request->node_id,
        .request_sequence_assigned = config_context.request_sequence_assigned,
        .request_sequence = config_context.request_sequence,
        .parameter_id = request->parameter_id,
        .requested_value = request->value,
        .error_code = error_code,
        .state = final_state,
        .retry_count = config_context.retry_count,
        .complete_time_ms = Platform_GetUptimeMs()
    };

    if (record != NULL)
    {
        result.response_valid = true;
        result.result_code = record->response.result_code;
        result.effective_value = record->response.effective_period_ms;
    }

    config_context.state = final_state;
    config_context.busy = false;
    config_context.last_result = result;

    if (restore_request_active)
    {
        Config_RestoreOnResult(&result);
    }
    else if (!CONFIG_DEBUG_LOG_ENABLE && !Config_HasInvalidateEvent())
    {
        // 保存函数继续检查成功应答、设置操作、实际生效值和变化量。
        Config_NvsSaveConfirmed(&result);
    }

    const bool node_recovery = result.source == CONFIG_SOURCE_NODE_RECOVERY;

    if (node_recovery &&
        restore_stage == CONFIG_RESTORE_WAIT_NODE &&
        final_state != CONFIG_STATE_SUCCESS)
    {
        Config_RestoreFinish(false, "NodeRecoveryQueryFailed");
    }

    if (xSemaphoreTake(config_mutex, portMAX_DELAY) == pdTRUE)
    {
        if (node_recovery && recovery_query != 0U &&
            result.parameter_id == recovery_query)
        {
            if (final_state != CONFIG_STATE_SUCCESS ||
                recovery_query == CAN_CONFIG_QUERY_ENABLED)
            {
                recovery_query = 0U;
            }
            else
            {
                recovery_query++;
            }
        }

        if (result.source == CONFIG_SOURCE_TOUCH)
        {
            config_context.last_touch_result = result;
        }
        else if (result.source == CONFIG_SOURCE_HOST)
        {
            config_context.last_host_result = result;
        }

        config_snapshot = config_context;
        request_reserved = false;
        xSemaphoreGive(config_mutex);
    }

    if (!result.request_sequence_assigned)
    {
        Config_Log(
            "%s Node=%u Seq=unassigned Param=0x%02X"
            " Error=%d Source=%s Req=%" PRIu32,
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.parameter_id,
            (int)result.error_code,
            Config_SourceToString(result.source),
            result.request_id
        );
    }
    else if (result.response_valid)
    {
        Config_Log(
            "%s Node=%u Seq=%u Param=0x%02X"
            " Result=0x%02X Effective=%u Retry=%u Source=%s Req=%" PRIu32,
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.request_sequence,
            (unsigned int)result.parameter_id,
            (unsigned int)result.result_code,
            (unsigned int)result.effective_value,
            (unsigned int)result.retry_count,
            Config_SourceToString(result.source),
            result.request_id
        );
    }
    else
    {
        Config_Log(
            "%s Node=%u Seq=%u Param=0x%02X"
            " Error=%d Retry=%u Source=%s Req=%" PRIu32,
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.request_sequence,
            (unsigned int)result.parameter_id,
            (int)result.error_code,
            (unsigned int)result.retry_count,
            Config_SourceToString(result.source),
            result.request_id
        );
    }
}

//配置请求发送
static void Config_SendCurrentRequest(void)
{
    // 保存本次提交时间
    tx_wait_start_ms = Platform_GetUptimeMs();

    // 进入等待发送结果状态
    config_context.state = CONFIG_STATE_WAIT_TX;

    Config_PublishSnapshot();

    // 提交已经编码完成的请求帧
    ProjectError_t ret = Service_CAN_PushTx(
        &current_request_frame
    );

    // TX 环形缓冲区提交失败
    if (ret != PROJECT_OK)
    {
        Config_Log(
            "TX enqueue failed Seq=%u Error=%d",
            (unsigned int)config_context.request_sequence,
            (int)ret
        );

        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            ret,
            NULL
        );

        return;
    }

    Config_Log(
        "Submit Node=%u Seq=%u Param=0x%02X"
        " Value=%u Retry=%u",
        (unsigned int)config_context.request.node_id,
        (unsigned int)config_context.request_sequence,
        (unsigned int)config_context.request.parameter_id,
        (unsigned int)config_context.request.value,
        (unsigned int)config_context.retry_count
    );
}


//新请求处理
static void Config_StartRequest(const ConfigRequest_t *request)
{
    CanConfigRequest_t protocol_request = {0};

    // 1. 保存当前请求内容
    config_context.request = *request;

    config_context.busy = true;

    config_context.state = CONFIG_STATE_WAIT_TX;

    // 2. 清除上一笔请求的序号和重试记录
    config_context.request_sequence_assigned = false;
    config_context.request_sequence = 0U;
    config_context.retry_count = 0U;

    // 3. 保存首次提交时间
    config_context.submit_time_ms =
        Platform_GetUptimeMs();

    config_context.last_tx_time_ms = 0U;

    if (Config_HasInvalidateEvent() ||
        (recovery_query != 0U &&
         request->source != CONFIG_SOURCE_NODE_RECOVERY))
    {
        Config_FinishRequest(CONFIG_STATE_FAILED, PROJECT_ERR_BUSY, NULL);
        return;
    }

    // 4. 检查通过后分配 CAN 序号，uint16_t 自然回绕。
    config_context.request_sequence = next_request_sequence++;
    config_context.request_sequence_assigned = true;

    Config_Log(
        "START Node=%u Seq=%u Param=0x%02X Source=%s Req=%" PRIu32
        " Value=%u",
        (unsigned int)request->node_id,
        (unsigned int)config_context.request_sequence,
        (unsigned int)request->parameter_id,
        Config_SourceToString(request->source),
        request->request_id,
        (unsigned int)request->value
    );

    // 5. 构造公共协议请求结构
    protocol_request.request_sequence =
        config_context.request_sequence;

    protocol_request.parameter_id =
        request->parameter_id;

    protocol_request.period_ms =
        request->value;

    // 6. 编码配置请求
    ProjectError_t ret =
        can_protocol_encode_config_request(
            &protocol_request,
            &current_request_frame
        );

    if (ret != PROJECT_OK)
    {
        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            ret,
            NULL
        );

        return;
    }

    // 7. 发送首次请求
    Config_SendCurrentRequest();

}

//发送结果处理
static void Config_HandleTxResult(const ConfigTxResult_t *result)
{
    // 当前没有等待发送结果的请求
    if (config_context.state != CONFIG_STATE_WAIT_TX)
    {
        CONFIG_DEBUG_LOG(
            "Unexpected TX result Seq=%u",
            (unsigned int)result->request_sequence
        );

        return;
    }
    // 校验节点号、请求序号及参数编号
    if (result->node_id !=
            config_context.request.node_id ||
        result->request_sequence !=
            config_context.request_sequence ||
        result->parameter_id !=
            config_context.request.parameter_id)
    {
        CONFIG_DEBUG_LOG(
            "TX result mismatch Seq=%u",
            (unsigned int)result->request_sequence
        );

        return;
    }

    // 拒绝早于本轮提交时间的旧发送反馈
    if (result->tx_time_ms < tx_wait_start_ms)
    {
        return;
    }
    // 发送接口提交失败
    if (result->result != PROJECT_OK)
    {
        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            result->result,
            NULL
        );

        return;
    }

    // 保存发送接口提交成功时间
    config_context.last_tx_time_ms =
        result->tx_time_ms;

    // 进入等待应答状态
    config_context.state =
        CONFIG_STATE_WAIT_RESPONSE;

    Config_PublishSnapshot();

    Config_Log(
        "TX accepted Seq=%u Retry=%u",
        (unsigned int)config_context.request_sequence,
        (unsigned int)config_context.retry_count
    );
}

//历史应答判断
static bool Config_IsLastResultResponse(const ConfigResponseRecord_t *record)
{
    const ConfigResult_t *last =
        &config_context.last_result;

    if (!last->valid || !last->request_sequence_assigned)
    {
        return false;
    }

    return record->node_id == last->node_id &&
           record->response.request_sequence ==
               last->request_sequence &&
           record->response.parameter_id ==
               last->parameter_id;
}

//处理重复或迟到应答
static void Config_LogIgnoredResponse(const ConfigResponseRecord_t *record)
{
    if (Config_IsLastResultResponse(record))
    {
        if (config_context.last_result.response_valid)
        {
            CONFIG_DEBUG_LOG(
                "Duplicate response Seq=%u",
                (unsigned int)
                    record->response.request_sequence
            );
        }
        else
        {
            CONFIG_DEBUG_LOG(
                "Late response Seq=%u",
                (unsigned int)
                    record->response.request_sequence
            );
        }
    }
    else
    {
        CONFIG_DEBUG_LOG(
            "Unmatched response Seq=%u",
            (unsigned int)
                record->response.request_sequence
        );
    }
}


// 查询的请求值固定为零，应答按参数范围校验。
static bool Config_IsValidEffectiveValue(const CanConfigResponse_t *response)
{
    uint16_t value = response->effective_period_ms;
    switch (response->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
            return value >= 1U && value <= 1000U;
        case CAN_CONFIG_QUERY_REPORT_PERIOD:
            return value >= 1U && value <= 10000U;
        case CAN_CONFIG_QUERY_SOURCE:
            return value <= 4U;
        case CAN_CONFIG_QUERY_ENABLED:
            return value <= 1U;
        default:
            return value == config_context.request.value;
    }
}

//配置应答处理
static void Config_HandleResponse(const ConfigResponseRecord_t *record)
{
     const CanConfigResponse_t *response =
        &record->response;

    // 1. 当前没有等待应答的请求
    if (config_context.state !=
        CONFIG_STATE_WAIT_RESPONSE)
    {
        Config_LogIgnoredResponse(record);

        return;
    }

    // 2. 匹配节点号
    if (record->node_id !=
        config_context.request.node_id)
    {
        CONFIG_DEBUG_LOG(
            "Node mismatch Expected=%u Received=%u",
            (unsigned int)config_context.request.node_id,
            (unsigned int)record->node_id
        );

        return;
    }

    // 3. 匹配请求序号
    if (response->request_sequence !=
        config_context.request_sequence)
    {
        Config_LogIgnoredResponse(record);

        return;
    }

    // 4. 匹配参数编号
    if (response->parameter_id !=
        config_context.request.parameter_id)
    {
        CONFIG_DEBUG_LOG(
            "Parameter mismatch Expected=0x%02X"
            " Received=0x%02X",
            (unsigned int)
                config_context.request.parameter_id,
            (unsigned int)
                response->parameter_id
        );

        return;
    }

    // 5. 拒绝早于本轮发送时间的应答
    if (record->rx_time_ms <
        config_context.last_tx_time_ms)
    {
        CONFIG_DEBUG_LOG(
            "Old response Seq=%u",
            (unsigned int)response->request_sequence
        );

        return;
    }

    // 6. 判断应答是否超出有效等待窗口
    uint64_t elapsed_ms =
        record->rx_time_ms -
        config_context.last_tx_time_ms;

    if (elapsed_ms >= CONFIG_RESPONSE_TIMEOUT_MS)
    {
        CONFIG_DEBUG_LOG(
            "Late response Seq=%u Age=%" PRIu64 "ms",
            (unsigned int)response->request_sequence,
            elapsed_ms
        );

        return;
    }

#if DAY14_NVS_FAULT_TEST
    // 仅对当前恢复设置的真实、有效应答注入故障。
    ConfigResponseRecord_t simulated;
    if (restore_request_active && restore_stage == CONFIG_RESTORE_WRITE &&
        response->parameter_id == CAN_CONFIG_PARAM_REPORT_PERIOD &&
        response->result_code == CAN_CONFIG_RESULT_OK &&
        Config_IsValidEffectiveValue(response))
    {
        if (fault_step == 1U)
        {
            simulated = *record;
            simulated.response.result_code = CAN_CONFIG_RESULT_UNAVAILABLE;
            record = &simulated;
            response = &record->response;
            fault_injected++;
            Config_Log("DAY14 F01 inject rejection Seq=%u",
                       (unsigned int)response->request_sequence);
        }
        else if (fault_step == 2U)
        {
            // 重复应答不能代替下一轮的有效应答。
            fault_injected |= 1U << config_context.retry_count;
            Config_Log("DAY14 F02 drop Seq=%u Retry=%u",
                       (unsigned int)response->request_sequence,
                       (unsigned int)config_context.retry_count);
            return;
        }
    }
#endif

    // 7. 检查节点返回的协议结果码
    switch (response->result_code)
    {
        case CAN_CONFIG_RESULT_OK:

            if (!Config_IsValidEffectiveValue(response))
            {
                Config_Log(
                    "Invalid effective value"
                    " Seq=%u Param=0x%02X Received=%u",
                    (unsigned int)
                        response->request_sequence,
                    (unsigned int)
                        config_context.request.parameter_id,
                    (unsigned int)
                        response->effective_period_ms
                );

                return;
            }

            // 更新已确认配置
            Config_UpdateConfirmed(response);

            // 结束本次请求
            Config_FinishRequest(
                CONFIG_STATE_SUCCESS,
                PROJECT_OK,
                record
            );

            break;

        case CAN_CONFIG_RESULT_UNKNOWN_PARAM:

            // 未知参数应答的生效值应为 0
            if (response->effective_period_ms != 0U)
            {
                CONFIG_DEBUG_LOG(
                    "Invalid unknown-param response"
                );

                return;
            }

            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_OK,
                record
            );

            break;

        case CAN_CONFIG_RESULT_UNAVAILABLE:
        case CAN_CONFIG_RESULT_PERIOD_RANGE:

            // 明确拒绝配置，不进行超时重试
            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_OK,
                record
            );

            break;

        default:

            // 未定义结果码不能完成当前请求
            Config_Log(
                "Invalid result code Seq=%u Code=0x%02X",
                (unsigned int)
                    response->request_sequence,
                (unsigned int)
                    response->result_code
            );

            break;
    }
}

//超时与重试处理
static void Config_CheckTimeout(uint64_t now_ms)
{
    // 当前没有在途请求
    if (!config_context.busy)
    {
        return;
    }
    // 1. 等待 CAN 发送结果超时
    if (config_context.state == CONFIG_STATE_WAIT_TX)
    {
        if (now_ms >= tx_wait_start_ms &&
            now_ms - tx_wait_start_ms >=
                CONFIG_TX_WAIT_TIMEOUT_MS)
        {
            Config_Log(
                "TX feedback timeout Seq=%u",
                (unsigned int)
                    config_context.request_sequence
            );

            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_ERR_TIMEOUT,
                NULL
            );
        }

        return;
    }

    // 2. 当前未处于等待应答状态
    if (config_context.state !=
        CONFIG_STATE_WAIT_RESPONSE)
    {
        return;
    }

    // 3. 防止时间差下溢
    if (now_ms < config_context.last_tx_time_ms)
    {
        return;
    }

    uint64_t elapsed_ms =
        now_ms - config_context.last_tx_time_ms;

    // 4. 尚未达到应答超时时间
    if (elapsed_ms < CONFIG_RESPONSE_TIMEOUT_MS)
    {
        return;
    }

    // 5. 尚未耗尽重试次数
    if (config_context.retry_count <
        CONFIG_MAX_RETRY_COUNT)
    {
        config_context.retry_count++;

        Config_Log(
            "Response timeout Seq=%u Retry=%u/%u",
            (unsigned int)
                config_context.request_sequence,
            (unsigned int)
                config_context.retry_count,
            (unsigned int)
                CONFIG_MAX_RETRY_COUNT
        );

        // 复用原始请求帧，保持请求序号不变
        Config_SendCurrentRequest();

        return;
    }

    // 6. 重试次数已经耗尽
    Config_FinishRequest(
        CONFIG_STATE_TIMEOUT,
        PROJECT_ERR_TIMEOUT,
        NULL
    );
}

#if DAY10_CONFIG_TEST

static void ConfigTest_Finish(
    ConfigTestContext_t *test,
    const char *abort_reason)
{
    if (test->finished)
    {
        return;
    }

    test->finished = true;
    test->waiting_result = false;
    size_t executed = test->pass_count + test->fail_count;

    if (abort_reason != NULL)
    {
        Config_Log("CONFIG_TEST ABORT Index=%zu Reason=%s",
                   test->index, abort_reason);
    }

    Config_Log(
        "CONFIG_TEST SUMMARY Total=%zu Executed=%zu Pass=%" PRIu32
        " Fail=%" PRIu32 " Skipped=%zu Retry=%" PRIu32,
        CONFIG_TEST_CASE_COUNT, executed, test->pass_count,
        test->fail_count, CONFIG_TEST_CASE_COUNT - executed, test->retry_count
    );
}

static bool ConfigTest_CheckResult(
    const ConfigTestCase_t *test_case,
    uint16_t request_sequence,
    const ConfigResult_t *result)
{
    // A04 的预期结果是节点明确拒绝 ADC，且保留三角波。
    ConfigState_t expected_state =
        test_case->expected_result == CAN_CONFIG_RESULT_OK
            ? CONFIG_STATE_SUCCESS : CONFIG_STATE_FAILED;

    return result->valid &&
           result->node_id == CAN_ID_F103_NODE &&
           result->request_sequence == request_sequence &&
           result->parameter_id == test_case->parameter_id &&
           result->requested_value == test_case->request_value &&
           result->response_valid &&
           result->error_code == PROJECT_OK &&
           result->result_code == test_case->expected_result &&
           result->effective_value == test_case->expected_value &&
           result->state == expected_state;
}

// 每次只推进当前步骤，观察期间仍由原任务处理 CAN 事件及超时。
static void ConfigTest_Process(ConfigTestContext_t *test, uint64_t now_ms)
{
    if (test->finished || config_context.busy || now_ms < test->next_time_ms)
    {
        return;
    }

    if (test->index >= CONFIG_TEST_CASE_COUNT)
    {
        ConfigTest_Finish(test, NULL);
        return;
    }

    const ConfigTestCase_t *test_case = &config_test_cases[test->index];
    if (test->waiting_result)
    {
        const ConfigResult_t *result = &config_context.last_result;
        if (!result->valid || !result->request_sequence_assigned ||
            result->request_sequence != test->request_sequence)
        {
            ConfigTest_Finish(test, "RequestSequenceMismatch");
            return;
        }

        test->retry_count += result->retry_count;
        Config_Log(
            "CONFIG_TEST RESULT %s Seq=%u Param=0x%02X State=%s "
            "Response=%u Result=0x%02X Effective=%u Retry=%u Error=%d",
            test_case->name, (unsigned int)result->request_sequence,
            (unsigned int)result->parameter_id,
            Service_Config_StateToString(result->state),
            (unsigned int)result->response_valid,
            (unsigned int)result->result_code,
            (unsigned int)result->effective_value,
            (unsigned int)result->retry_count, (int)result->error_code
        );

        if (ConfigTest_CheckResult(test_case, test->request_sequence, result))
        {
            test->pass_count++;
            Config_Log("CONFIG_TEST PASS %s", test_case->name);
        }
        else
        {
            test->fail_count++;
            Config_Log(
                "CONFIG_TEST FAIL %s ExpectedResult=0x%02X ActualResult=0x%02X "
                "ExpectedValue=%u ActualValue=%u",
                test_case->name, (unsigned int)test_case->expected_result,
                (unsigned int)result->result_code,
                (unsigned int)test_case->expected_value,
                (unsigned int)result->effective_value
            );
        }

        // 没有有效应答时无法确认后续用例依赖的节点配置。
        if (!result->response_valid)
        {
            ConfigTest_Finish(test, "NoValidResponse");
            return;
        }

        test->waiting_result = false;
        test->next_time_ms = now_ms + test_case->observe_ms;
        test->index++;
        return;
    }

    NodeSnapshot_t node = {0};
    if (recovery_query != 0U || Service_Node_GetSnapshot(&node) != PROJECT_OK)
    {
        return;
    }

    if (node.state != NODE_STATE_ONLINE)
    {
        if (test->started)
        {
            ConfigTest_Finish(test, "NodeNotOnline");
        }
        return;
    }

    if (!test->started)
    {
        test->started = true;
        Config_Log("CONFIG_TEST START Total=%zu", CONFIG_TEST_CASE_COUNT);
    }

    const ConfigRequest_t request = {
        .node_id = CAN_ID_F103_NODE,
        .parameter_id = test_case->parameter_id,
        .value = test_case->request_value
    };
    ProjectError_t ret = Service_Config_Submit(&request);
    if (ret == PROJECT_ERR_BUSY)
    {
        return;
    }
    if (ret != PROJECT_OK)
    {
        test->fail_count++;
        Config_Log("CONFIG_TEST FAIL %s SubmitError=%d", test_case->name, (int)ret);
        ConfigTest_Finish(test, "SubmitFailed");
        return;
    }

    // 入口已独占，随后的 Config_StartRequest 在本任务内分配该序号。
    test->request_sequence = next_request_sequence;
    test->waiting_result = true;
    Config_Log(
        "CONFIG_TEST REQUEST %s Seq=%u Param=0x%02X Value=%u",
        test_case->name, (unsigned int)test->request_sequence,
        (unsigned int)request.parameter_id, (unsigned int)request.value
    );
}

#endif /* DAY10_CONFIG_TEST */

#if DAY14_NVS_FAULT_TEST
// 正式键只读。所有写入均使用独立的测试键。
static bool Config_FaultRecordMatches(const char *key,
                                      const ConfigNvsRecord_t *expected)
{
    ConfigNvsRecord_t got = {0};
    return Platform_NVS_ReadBlob(CONFIG_NVS_NAMESPACE, key, &got, sizeof(got))
               == PROJECT_OK &&
           memcmp(&got, expected, sizeof(got)) == 0;
}

static void Config_FaultStop(bool passed)
{
    fault_step = 0U;
    restore_stage = CONFIG_RESTORE_IDLE;
    restore_request_active = false;
    config_nvs_ready = false;
    Config_SetRestoreReserved(false);
    Config_Log("DAY14 E01-E05 F01-F03 %s", passed ? "PASS" : "FAIL");
}

static bool Config_FaultPrepare(void)
{
    // 使用本次 B 组已保存的 50 ms 记录。其他记录不自动下发。
    if (Platform_NVS_Init() != PROJECT_OK ||
        Platform_NVS_ReadBlob(CONFIG_NVS_NAMESPACE, CONFIG_NVS_BUSINESS_KEY,
                              &fault_original, sizeof(fault_original)) != PROJECT_OK ||
        !Config_NvsIsValid(&fault_original) ||
        fault_original.valid_mask != CONFIG_NVS_REPORT_VALID ||
        fault_original.report_period_ms != 50U)
    {
        Config_Log("DAY14 missing B baseline Mask=0x02 Report=50, abort");
        return false;
    }

    for (unsigned int i = 1U; i <= 5U; i++)
    {
        ConfigNvsRecord_t bad = fault_original;
        const char *key = CONFIG_NVS_KEY;
        switch (i)
        {
            case 1U: key = "d14_missing"; break;
            case 2U: bad.magic ^= 1U; break;
            case 3U: bad.version++; break;
            case 4U: bad.valid_mask |= 0x10U; break;
            case 5U: bad.report_period_ms = 10001U; break;
        }

        if (i == 1U)
        {
            ConfigNvsRecord_t unused;
            if (Platform_NVS_ReadBlob(CONFIG_NVS_NAMESPACE, key, &unused,
                                      sizeof(unused)) != PROJECT_ERR_NO_DATA)
            {
                Config_Log("DAY14 E01 missing-key precondition failed");
                return false;
            }
        }
        else if (Platform_NVS_WriteBlob(CONFIG_NVS_NAMESPACE, key,
                                        &bad, sizeof(bad)) != PROJECT_OK ||
                 !Config_FaultRecordMatches(key, &bad))
        {
            Config_Log("DAY14 E%02u fixture failed", i);
            return false;
        }

        Config_NvsLoad(key);
        if (!config_nvs_ready || restore_stage != CONFIG_RESTORE_IDLE ||
            config_nvs_record.valid_mask != 0U ||
            !Config_FaultRecordMatches(CONFIG_NVS_BUSINESS_KEY, &fault_original))
        {
            Config_Log("DAY14 E%02u FAIL", i);
            return false;
        }
        Config_Log("DAY14 E%02u PASS Restore=skipped Business=unchanged", i);
    }

    if (Platform_NVS_WriteBlob(CONFIG_NVS_NAMESPACE, CONFIG_NVS_KEY,
                               &fault_original, sizeof(fault_original)) != PROJECT_OK)
    {
        Config_Log("DAY14 F fixture write failed");
        return false;
    }
    return true;
}

static void Config_FaultStart(unsigned int step)
{
    fault_step = step;
    fault_reason = NULL;
    fault_injected = 0U;
    Config_NvsLoad(CONFIG_NVS_KEY);
    if (restore_stage != CONFIG_RESTORE_WAIT_NODE ||
        memcmp(&config_nvs_record, &fault_original, sizeof(fault_original)) != 0)
    {
        Config_Log("DAY14 F%02u fixture load failed", step);
        Config_FaultStop(false);
        return;
    }
    Config_Log("DAY14 F%02u START", step);
}

// 在请求结果发布后判定，避免从应答处理函数中递归发起新请求。
static void Config_FaultProcess(void)
{
    if (fault_step == 0U || fault_reason == NULL || config_context.busy)
    {
        return;
    }

    const ConfigResult_t *r = &config_context.last_result;
    bool passed = restore_stage == CONFIG_RESTORE_FAILED && r->valid &&
                  Config_FaultRecordMatches(CONFIG_NVS_BUSINESS_KEY, &fault_original) &&
                  Config_FaultRecordMatches(CONFIG_NVS_KEY, &fault_original);
    if (fault_step == 1U)
    {
        passed = passed && !strcmp(fault_reason, "RequestFailed") &&
                 fault_injected == 1U && r->state == CONFIG_STATE_FAILED &&
                 r->parameter_id == CAN_CONFIG_PARAM_REPORT_PERIOD &&
                 r->response_valid && r->result_code == CAN_CONFIG_RESULT_UNAVAILABLE &&
                 r->retry_count == 0U;
    }
    else if (fault_step == 2U)
    {
        passed = passed && !strcmp(fault_reason, "RequestFailed") &&
                 fault_injected == 0x0FU && r->state == CONFIG_STATE_TIMEOUT &&
                 r->parameter_id == CAN_CONFIG_PARAM_REPORT_PERIOD &&
                 !r->response_valid && r->error_code == PROJECT_ERR_TIMEOUT &&
                 r->retry_count == 3U;
    }
    else
    {
        passed = passed && !strcmp(fault_reason, "ReadbackMismatch") &&
                 fault_injected == 1U && r->state == CONFIG_STATE_SUCCESS &&
                 r->parameter_id == CAN_CONFIG_QUERY_REPORT_PERIOD &&
                 r->response_valid && r->effective_value == 50U;
    }

    Config_Log("DAY14 F%02u %s Reason=%s Retry=%u", fault_step,
               passed ? "PASS" : "FAIL", fault_reason, (unsigned int)r->retry_count);
    if (!passed || fault_step == 3U)
    {
        Config_FaultStop(passed);
        return;
    }
    Config_FaultStart(fault_step + 1U);
}
#endif

//推进 NVS 上电恢复流程
static void Config_RestoreProcess(void)
{
    NodeSnapshot_t node = {0};

    ConfigRequest_t request = {0};

    ProjectError_t ret;

    /* ---------- 1. 检查是否存在待恢复记录 ---------- */

    if (restore_stage == CONFIG_RESTORE_IDLE ||
        restore_stage == CONFIG_RESTORE_SUCCESS ||
        restore_stage == CONFIG_RESTORE_FAILED)
    {
        return;
    }

    /* ---------- 2. 等待当前请求完成 ---------- */

    if (config_context.busy ||
        restore_request_active ||
        recovery_query != 0U ||
        Config_HasInvalidateEvent())
    {
        return;
    }

    /* ---------- 3. 获取节点状态 ---------- */

    ret = Service_Node_GetSnapshot(&node);

    if (ret != PROJECT_OK)
    {
        return;
    }

    /* ---------- 4. 等待有效心跳及原有节点恢复完成 ---------- */

    if (!node.heartbeat_valid ||
        (node.state != NODE_STATE_ONLINE &&
         node.state != NODE_STATE_STALE))
    {
        return;
    }

    /* ---------- 5. 启动上电恢复 ---------- */

    if (restore_stage == CONFIG_RESTORE_WAIT_NODE)
    {
        restore_stage = CONFIG_RESTORE_WRITE;

        restore_parameter =
            CAN_CONFIG_PARAM_SAMPLE_PERIOD;

        Config_Log(
            "NVS restore started Mask=0x%02X",
            (unsigned int)config_nvs_record.valid_mask
        );
    }

    /* ---------- 6. 查找下一项已保存参数 ---------- */

    if (restore_stage == CONFIG_RESTORE_WRITE)
    {
        while (restore_parameter <=
               CAN_CONFIG_PARAM_ENABLED)
        {
            uint16_t mask =
                Config_NvsParamMask(
                    restore_parameter
                );

            if ((config_nvs_record.valid_mask & mask) != 0U)
            {
                break;
            }

            restore_parameter++;
        }

        /* 所有已保存参数下发完成 */
        if (restore_parameter >
            CAN_CONFIG_PARAM_ENABLED)
        {
            restore_stage =
                CONFIG_RESTORE_VERIFY;

            restore_parameter =
                CAN_CONFIG_PARAM_SAMPLE_PERIOD;

            Config_Log(
                "NVS restore write complete, begin readback"
            );
        }
    }

    /* ---------- 7. 构造本次配置请求 ---------- */

    request.node_id = CAN_ID_F103_NODE;

    if (restore_stage == CONFIG_RESTORE_WRITE)
    {
        request.parameter_id =
            restore_parameter;

        request.value =
            Config_NvsGetValue(
                &config_nvs_record,
                restore_parameter
            );
    }
    else if (restore_stage == CONFIG_RESTORE_VERIFY)
    {
        request.parameter_id =
            (uint8_t)(
                restore_parameter |
                CAN_CONFIG_QUERY_FLAG
            );

        request.value = 0U;
    }
    else
    {
        return;
    }

    /* ---------- 8. 复用现有配置请求入口 ---------- */

    ret = Config_SubmitRequest(&request, CONFIG_SOURCE_NVS_RESTORE, NULL);

    if (ret == PROJECT_ERR_BUSY)
    {
        /* 当前入口被占用，下一轮再检查 */
        return;
    }

    if (ret != PROJECT_OK)
    {
        Config_RestoreFinish(
            false,
            "SubmitFailed"
        );

        return;
    }

    /* ---------- 9. 标记当前请求属于内部恢复 ---------- */

    restore_request_active = true;

    Config_Log(
        "NVS restore submit Param=0x%02X Value=%u",
        (unsigned int)request.parameter_id,
        (unsigned int)request.value
    );
}

#if DAY14_NVS_SAVE_TEST

/**
 * @brief Day14 NVS 保存测试
 *
 * @note 记录不存在时提交一次。无效记录保留供排查。
 */
static void Config_NvsSaveTestProcess(void)
{
    NodeSnapshot_t node = {0};

    if (!nvs_save_test_pending ||
        !config_nvs_ready ||
        config_nvs_record.valid_mask != 0U ||
        restore_stage != CONFIG_RESTORE_IDLE ||
        recovery_query != 0U ||
        config_context.busy ||
        Config_HasInvalidateEvent())
    {
        return;
    }

    if (Service_Node_GetSnapshot(&node) != PROJECT_OK)
    {
        return;
    }

    if (!node.heartbeat_valid ||
        (node.state != NODE_STATE_ONLINE &&
         node.state != NODE_STATE_STALE))
    {
        return;
    }

    const ConfigRequest_t request = {
        .node_id = CAN_ID_F103_NODE,

        .parameter_id =
            CAN_CONFIG_PARAM_REPORT_PERIOD,

        .value = 50U
    };

    ProjectError_t ret =
        Service_Config_Submit(&request);

    if (ret == PROJECT_OK)
    {
        nvs_save_test_pending = false;

        Config_Log(
            "DAY14 NVS test submitted Report=50ms"
        );
    }
    else if (ret != PROJECT_ERR_BUSY)
    {
        nvs_save_test_pending = false;

        Config_Log(
            "DAY14 NVS test submit failed Error=%d",
            (int)ret
        );
    }
}

#endif


//配置服务任务
static void ConfigTask(void *arg)
{
    ConfigRequest_t request = {0};

    ConfigTxResult_t tx_result = {0};

    ConfigResponseRecord_t response_record = {0};

    (void)arg;

    TickType_t wait_ticks =
        pdMS_TO_TICKS(CONFIG_CHECK_PERIOD_MS);

    if (wait_ticks == 0U)
    {
        wait_ticks = 1U;
    }

    Platform_LogCurrentTaskInfo();

#if DAY14_NVS_FAULT_TEST
    if (Config_FaultPrepare())
    {
        Config_FaultStart(1U);
    }
    else
    {
        Config_FaultStop(false);
    }
#else
    /* 历史自动化测试不执行正式 NVS 恢复 */
    if (!CONFIG_DEBUG_LOG_ENABLE)
    {
        Config_NvsLoad(CONFIG_NVS_KEY);
    }
    Config_SetRestoreReserved(restore_stage == CONFIG_RESTORE_WAIT_NODE);
#endif

#if DAY10_CONFIG_TEST
    ConfigTestContext_t day10_test = {
        .next_time_ms = Platform_GetUptimeMs() + CONFIG_TEST_START_DELAY_MS
    };
    Config_Log("CONFIG_TEST DAY10 enabled Total=%zu", CONFIG_TEST_CASE_COUNT);
#endif

#if CONFIG_PERIODIC_TEST
    const ConfigRequest_t test_request = {
        .node_id = CAN_ID_F103_NODE,
        .parameter_id = CAN_CONFIG_PARAM_REPORT_PERIOD,
#if DAY10_CONFIG_FAULT_TEST
        .value = 20U
#else
        .value = 10U
#endif
    };
    uint64_t next_test_ms = Platform_GetUptimeMs() + CONFIG_TEST_START_DELAY_MS;
#if DAY10_CONFIG_FAULT_TEST
    unsigned int fault_case = 0U;
    Config_Log("DAY10_CONFIG_FAULT_TEST enabled: D01-D11 report=20ms interval=6000ms");
#else
    Config_Log("DAY09_CONFIG_TEST enabled: report=10ms interval=6000ms");
#endif
#endif

    for(;;)
    {
        // 1. 处理节点离线事件
        if (Config_HasInvalidateEvent())
        {
#if DAY10_CONFIG_TEST
            if (day10_test.started && !day10_test.finished)
            {
                ConfigTest_Finish(&day10_test, "NodeOfflineOrRestarted");
            }
#endif

            /* 节点离线时终止已开始的 NVS 恢复 */
            if (restore_stage == CONFIG_RESTORE_WRITE ||
                restore_stage == CONFIG_RESTORE_VERIFY)
            {
                Config_RestoreFinish(
                    false,
                    "NodeOffline"
                );
            }

            // 离线时原有在途配置失去确认基础
            if (config_context.busy)
            {
                Config_FinishRequest(
                    CONFIG_STATE_FAILED,
                    PROJECT_ERR_UNAVAILABLE,
                    NULL
                );
            }
            Config_InvalidateConfirmed();
        }
        // 2. 处理 CAN 发送结果
        while (xQueueReceive(
                   tx_result_queue,
                   &tx_result,
                   0U
               ) == pdPASS)
        {
            Config_HandleTxResult(&tx_result);
        }
        // 3. 优先处理已收到的配置应答
        // WAIT_TX 期间暂时保留应答，等待发送反馈
        if (config_context.state != CONFIG_STATE_WAIT_TX)
        {
            for (uint32_t i = 0U;
                 i < CONFIG_RESPONSE_QUEUE_SIZE;
                 i++)
            {
                if (xQueueReceive(
                        response_queue,
                        &response_record,
                        0U
                    ) != pdPASS)
                {
                    break;
                }

                Config_HandleResponse(&response_record);
            }
        }
        // 4. 检查发送超时及应答超时
        uint64_t now_ms = Platform_GetUptimeMs();

        Config_CheckTimeout(now_ms);

        // 心跳恢复后逐项确认，沿用正式请求的互斥、匹配与超时机制。
        NodeSnapshot_t node = {0};
        bool need_snapshot = recovery_query != 0U && !config_context.busy;
#if CONFIG_PERIODIC_TEST
        need_snapshot = need_snapshot || now_ms >= next_test_ms;
#endif
        if (need_snapshot && Service_Node_GetSnapshot(&node) == PROJECT_OK &&
            node.state == NODE_STATE_RECOVERING && recovery_query != 0U &&
            !config_context.busy)
        {
            const ConfigRequest_t query = {
                .node_id = CAN_ID_F103_NODE,
                .parameter_id = recovery_query,
                .value = 0U
            };
            (void)Config_SubmitRequest(&query, CONFIG_SOURCE_NODE_RECOVERY, NULL);
        }

#if CONFIG_PERIODIC_TEST
        // 无有效心跳或正在恢复时，不发送周期测试请求。
        if (now_ms >= next_test_ms &&
            (node.state == NODE_STATE_ONLINE || node.state == NODE_STATE_STALE))
        {
            next_test_ms = now_ms + CONFIG_TEST_INTERVAL_MS;
            ProjectError_t ret = Service_Config_Submit(&test_request);
            if (ret != PROJECT_OK)
            {
                Config_Log("Periodic request skipped Error=%d", (int)ret);
            }
#if DAY10_CONFIG_FAULT_TEST
            else
            {
                // 仅计新请求。重试由正式配置服务处理，保持原序号。
                fault_case++;
                Config_Log("CONFIG_FAULT D%02u Seq=%u", fault_case,
                           (unsigned int)next_request_sequence);
                if (fault_case == CONFIG_FAULT_CASE_COUNT)
                {
                    next_test_ms = UINT64_MAX;
                }
            }
#endif
        }
#endif

#if DAY10_CONFIG_TEST
        ConfigTest_Process(&day10_test, now_ms);
#endif

        /* ---------- 推进 NVS 上电恢复 ---------- */
#if DAY14_NVS_FAULT_TEST
        Config_FaultProcess();
#endif
        if (!CONFIG_DEBUG_LOG_ENABLE)
        {
            Config_RestoreProcess();
        }

#if DAY14_NVS_SAVE_TEST
        Config_NvsSaveTestProcess();
#endif


        // 5. 当前没有正在处理的请求
        if (!config_context.busy)
        {
            if (xQueueReceive(
                    request_queue,
                    &request,
                    0U
                ) == pdPASS)
            {
                Config_StartRequest(&request);
            }
        }

        // 6. 等待事件通知或周期检查
        ulTaskNotifyTake(
            pdTRUE,
            wait_ticks
        );
    }
}

//初始化失败资源释放
static void Config_ReleaseResources(void)
{
    if (request_queue != NULL)
    {
        vQueueDelete(request_queue);

        request_queue = NULL;
    }

    if (response_queue != NULL)
    {
        vQueueDelete(response_queue);

        response_queue = NULL;
    }

    if (tx_result_queue != NULL)
    {
        vQueueDelete(tx_result_queue);

        tx_result_queue = NULL;
    }

    if (config_mutex != NULL)
    {
        vSemaphoreDelete(config_mutex);

        config_mutex = NULL;
    }

    config_task_handle = NULL;
}

//配置服务启动
ProjectError_t Service_Config_Start(void)
{
    // 1. 防止重复启动
    if (config_task_handle != NULL ||
        Config_IsReady())
    {
        return PROJECT_ERR_BUSY;
    }

    // 2. 初始化运行上下文
    config_context = (ConfigSnapshot_t){0};

    config_context.state = CONFIG_STATE_IDLE;

    config_context.busy = false;

    config_snapshot = config_context;

    // 3. 初始化配置参考值
    confirmed_config = (ConfigConfirmed_t){0};

    confirmed_config.sample_period_ms =
        NODE_DEFAULT_SAMPLE_PERIOD_MS;

    confirmed_config.report_period_ms =
        NODE_DEFAULT_REPORT_PERIOD_MS;

    confirmed_config.sampling_enabled = true;

    // 默认参考值尚未得到节点确认
    confirmed_config.sample_period_confirmed = false;

    confirmed_config.report_period_confirmed = false;

    confirmed_config.data_source_confirmed = false;
    confirmed_config.sampling_enabled_confirmed = false;

    confirmed_config.version = 0U;

    // 4. 初始化请求管理变量
    next_request_sequence =
        CONFIG_INITIAL_SEQUENCE;

    next_request_id = 1U;

    current_request_frame = (CanFrame_t){0};

    tx_wait_start_ms = 0U;

    request_reserved = false;

    /* NVS 初始化及恢复状态 */

    config_nvs_ready = false;

    config_nvs_record = (ConfigNvsRecord_t){0};

    restore_stage = CONFIG_RESTORE_IDLE;

    restore_parameter =
        CAN_CONFIG_PARAM_SAMPLE_PERIOD;

    restore_request_active = false;

    /* NVS 初始读取完成前暂时禁止普通请求 */
    restore_reserved = true;

    recovery_query = 0U;
    invalidate_pending = false;

    // 5. 创建配置服务互斥锁
    config_mutex = xSemaphoreCreateMutex();

    if (config_mutex == NULL)
    {
        goto init_failed;
    }

    // 6. 创建请求队列
    request_queue = xQueueCreate(
        1U,
        sizeof(ConfigRequest_t)
    );

    if (request_queue == NULL)
    {
        goto init_failed;
    }

    // 7. 创建配置应答队列
    response_queue = xQueueCreate(
        CONFIG_RESPONSE_QUEUE_SIZE,
        sizeof(ConfigResponseRecord_t)
    );

    if (response_queue == NULL)
    {
        goto init_failed;
    }

    // 8. 创建发送结果队列
    tx_result_queue = xQueueCreate(
        CONFIG_TX_RESULT_QUEUE_SIZE,
        sizeof(ConfigTxResult_t)
    );

    if (tx_result_queue == NULL)
    {
        goto init_failed;
    }

    // 9. 创建配置服务任务
    BaseType_t task_ret = xTaskCreatePinnedToCore(
        ConfigTask,
        "ConfigTask",
        CONFIG_TASK_STACK_SIZE,
        NULL,
        CONFIG_TASK_PRIORITY,
        &config_task_handle,
        CONFIG_TASK_CORE
    );

    if (task_ret != pdPASS)
    {
        goto init_failed;
    }

    // 10. 发布初始化完成状态
    portENTER_CRITICAL(&config_event_lock);

    config_ready = true;

    portEXIT_CRITICAL(&config_event_lock);

    Platform_LogInfo(
        "APP",
        "ConfigTask created"
    );

    return PROJECT_OK;

init_failed:

    Config_ReleaseResources();

    Platform_LogInfo(
        "APP",
        "Config service initialization failed"
    );

    return PROJECT_ERR_UNAVAILABLE;
}
