#ifndef HEALTH_SERVICE_H
#define HEALTH_SERVICE_H

#include <stdint.h>

#include "error_code.h"
#include "bsp_can.h"


/* 节点运行统计 */
typedef struct {
    /* 采样统计 */
    uint32_t sample_generated;       // 成功生成的样本数量
    uint32_t sample_read_errors;     // 采样读取失败次数
    uint32_t report_planned;         // 计划上报的样本数量

    /* 发送统计 */
    uint32_t sample_submitted;       // 采样帧提交成功次数
    uint32_t heartbeat_submitted;    // 心跳帧提交成功次数
    uint32_t response_submitted;     // 配置应答提交成功次数
    uint32_t tx_completed;           // BSP 发送完成累计次数

    /* 发送异常 */
    uint32_t mailbox_timeouts;       // 采样、心跳发送邮箱超时
    uint32_t tx_errors;              // 采样、心跳其他发送或编码错误
    uint32_t response_send_errors;   // 配置应答编码或发送失败

    /* 接收异常 */
    uint32_t rx_queue_drops;         // 接收队列满导致的丢帧
    uint32_t rx_read_errors;         // CAN 外设读取失败次数

    /* CAN 控制器状态 */
    uint32_t can_error;              // 当前 HAL CAN 错误码
    uint32_t last_irq_error;         // 最近一次错误中断记录

    /* CAN 控制器实时状态及恢复统计 */
    BspCanControllerStats_t can_controller;
} HealthStats_t;

/* 初始化健康统计，任务启动前调用一次 */
void health_service_init(void);

/* 记录一次采样操作的结果 */
void health_service_record_sample(ProjectError_t result);

/* 记录一个新样本进入计划上报流程 */
void health_service_record_report(void);

/* 记录采样帧编码及发送结果 */
void health_service_record_sample_tx(ProjectError_t result);

/* 记录心跳帧编码及发送结果 */
void health_service_record_heartbeat_tx(ProjectError_t result);

/* 记录配置应答编码及发送结果 */
void health_service_record_response_tx(ProjectError_t result);

/* 以下两个接口仅在 CAN 接收中断中调用 */
void health_service_record_rx_drop_from_isr(void);
void health_service_record_rx_error_from_isr(void);

/* 获取当前健康统计副本，仅限任务上下文 */
ProjectError_t health_service_get_stats(HealthStats_t *out_stats);

/* 输出周期健康日志，由 CanTxTask 调用 */
void health_service_log(void);

#endif /* HEALTH_SERVICE_H */
