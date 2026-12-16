#include "health_service.h"

#include <stddef.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bsp_can.h"
#include "platform_log.h"

static volatile HealthStats_t health_stats;

void health_service_init(void)
{
    health_stats = (HealthStats_t){0};
}

void health_service_record_sample(ProjectError_t result)
{
    if (result == PROJECT_OK) {
        ++health_stats.sample_generated;
    }
    else if (result != PROJECT_ERR_NO_DATA) {
        ++health_stats.sample_read_errors;
    }
}

void health_service_record_report(void)
{
    ++health_stats.report_planned;
}

void health_service_record_sample_tx(ProjectError_t result)
{
    if (result == PROJECT_OK) {
        ++health_stats.sample_submitted;
    }
    else if (result == PROJECT_ERR_TIMEOUT) {
        ++health_stats.mailbox_timeouts;
    }
    else {
        ++health_stats.tx_errors;
    }
}

void health_service_record_heartbeat_tx(ProjectError_t result)
{
    if (result == PROJECT_OK) {
        ++health_stats.heartbeat_submitted;
    }
    else if (result == PROJECT_ERR_TIMEOUT) {
        ++health_stats.mailbox_timeouts;
    }
    else {
        ++health_stats.tx_errors;
    }
}

void health_service_record_response_tx(ProjectError_t result)
{
    if (result == PROJECT_OK) {
        ++health_stats.response_submitted;
    }
    else {
        ++health_stats.response_send_errors;
    }
}

void health_service_record_rx_drop_from_isr(void)
{
    ++health_stats.rx_queue_drops;
}

void health_service_record_rx_error_from_isr(void)
{
    ++health_stats.rx_read_errors;
}

ProjectError_t health_service_get_stats(HealthStats_t *out_stats)
{
    if (out_stats == NULL) {
        return PROJECT_ERR_INVALID_ARG;
    }

    HealthStats_t snapshot;

    taskENTER_CRITICAL();

    snapshot = health_stats;
    snapshot.tx_completed = BSP_CAN_GetTxCompleteCount();
    snapshot.can_error = BSP_CAN_GetError();
    snapshot.last_irq_error = BSP_CAN_GetLastIrqError();

    taskEXIT_CRITICAL();

    ProjectError_t ret =
        BSP_CAN_GetControllerStats(
            &snapshot.can_controller
        );

    if (ret != PROJECT_OK)
    {
        return ret;
    }

    *out_stats = snapshot;

    return PROJECT_OK;
}

// 输出 CAN 控制器状态及恢复统计
static void health_log_can_controller(
    const BspCanControllerStats_t *stats)
{
    char message[104];

    int length;

    // 1. 输出错误计数器及控制器状态
    length = snprintf(
        message,
        sizeof(message),
        "TEC=%u REC=%u Warning=%u Passive=%u BusOff=%u",
        (unsigned int)stats->tec,
        (unsigned int)stats->rec,
        (unsigned int)stats->error_warning,
        (unsigned int)stats->error_passive,
        (unsigned int)stats->bus_off
    );

    if (length > 0 &&
        (size_t)length < sizeof(message))
    {
        Platform_LogInfo("CAN_CTRL", message);
    }

    // 2. 输出 Bus-Off 及恢复累计次数
    length = snprintf(
        message,
        sizeof(message),
        "BusOffCount=%lu RecoveryCount=%lu",
        (unsigned long)stats->bus_off_count,
        (unsigned long)stats->recovery_count
    );

    if (length > 0 &&
        (size_t)length < sizeof(message))
    {
        Platform_LogInfo("CAN_RECOVERY", message);
    }
}

void health_service_log(void)
{
    static HealthStats_t last_stats;
    // 首次输出控制器初始状态
    static bool controller_log_initialized = false;

    HealthStats_t stats;

    if (health_service_get_stats(&stats) != PROJECT_OK) {
        return;
    }

    char message[104];
    int length;

    /* 每秒输出一次正常运行统计 */
    length = snprintf(
        message,
        sizeof(message),
        "gen=%lu plan=%lu tx=%lu hb=%lu rsp=%lu done=%lu",
        (unsigned long)stats.sample_generated,
        (unsigned long)stats.report_planned,
        (unsigned long)stats.sample_submitted,
        (unsigned long)stats.heartbeat_submitted,
        (unsigned long)stats.response_submitted,
        (unsigned long)stats.tx_completed);

    if (length > 0 && (size_t)length < sizeof(message)) {
        Platform_LogInfo("Health", message);
    }

    /* 采样或发送异常计数发生变化时输出 */
    if (stats.sample_read_errors != last_stats.sample_read_errors ||
        stats.mailbox_timeouts != last_stats.mailbox_timeouts ||
        stats.tx_errors != last_stats.tx_errors ||
        stats.response_send_errors != last_stats.response_send_errors) {

        length = snprintf(
            message,
            sizeof(message),
            "read_err=%lu mb_timeout=%lu tx_err=%lu rsp_err=%lu",
            (unsigned long)stats.sample_read_errors,
            (unsigned long)stats.mailbox_timeouts,
            (unsigned long)stats.tx_errors,
            (unsigned long)stats.response_send_errors);

        if (length > 0 && (size_t)length < sizeof(message)) {
            Platform_LogInfo("TxErr", message);
        }
    }

    /* 接收异常或 CAN 控制器错误发生变化时输出 */
    if (stats.rx_queue_drops != last_stats.rx_queue_drops ||
        stats.rx_read_errors != last_stats.rx_read_errors ||
        stats.can_error != last_stats.can_error ||
        stats.last_irq_error != last_stats.last_irq_error) {

        length = snprintf(
            message,
            sizeof(message),
            "rx_drop=%lu rx_err=%lu can=0x%08lX irq=0x%08lX",
            (unsigned long)stats.rx_queue_drops,
            (unsigned long)stats.rx_read_errors,
            (unsigned long)stats.can_error,
            (unsigned long)stats.last_irq_error);

        if (length > 0 && (size_t)length < sizeof(message)) {
            Platform_LogInfo("CanErr", message);
        }
    }

    /* 保存本次统计，供下一次日志输出时比较 */
    /* CAN 控制器状态或恢复统计发生变化时输出 */

    const BspCanControllerStats_t *current =
        &stats.can_controller;

    const BspCanControllerStats_t *previous =
        &last_stats.can_controller;

    if (!controller_log_initialized ||
        current->tec != previous->tec ||
        current->rec != previous->rec ||
        current->error_warning != previous->error_warning ||
        current->error_passive != previous->error_passive ||
        current->bus_off != previous->bus_off ||
        current->bus_off_count != previous->bus_off_count ||
        current->recovery_count != previous->recovery_count)
    {
        health_log_can_controller(current);

        controller_log_initialized = true;
    }
    last_stats = stats;
}