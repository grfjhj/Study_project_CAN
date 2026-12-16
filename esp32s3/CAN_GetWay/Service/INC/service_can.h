#ifndef SERVICE_CAN_H
#define SERVICE_CAN_H

#include "error_code.h"

#include <stdint.h>


/* ==================== CAN 收发统计 ==================== */

typedef struct
{
    /* ---------- CAN 接收统计 ---------- */

    // BSP 接收成功次数
    uint32_t rx_success_count;

    // 非法接收报文次数
    uint32_t rx_invalid_count;

    // CAN 接收异常次数
    uint32_t rx_error_count;


    /* ---------- CAN 发送统计 ---------- */

    // 驱动接受发送请求次数
    uint32_t tx_submit_count;

    // 发送资源忙次数
    uint32_t tx_busy_count;

    // 发送接口超时次数
    uint32_t tx_timeout_count;

    // 发送参数错误次数
    uint32_t tx_invalid_count;

    // CAN 控制器不可用次数
    uint32_t tx_unavailable_count;

    // 其他发送异常次数
    uint32_t tx_other_error_count;


    /* ---------- 配置发送反馈统计 ---------- */

    // 配置发送结果队列拒绝次数
    uint32_t config_tx_result_reject_count;

    /* ---------- CAN 控制器恢复统计 ---------- */

    // 独立 Bus-Off 故障发生次数
    uint32_t bus_off_count;

    // 成功发起恢复请求次数
    uint32_t recovery_request_count;

    // 控制器恢复并重新启动成功次数
    uint32_t recovery_success_count;

    // 发起恢复或重新启动失败次数
    uint32_t recovery_fail_count;

    // 恢复等待超时次数
    uint32_t recovery_timeout_count;

} CanStats_t;


/* ==================== CAN 服务启动 ==================== */

// 初始化 CAN 控制器并启动收发任务
ProjectError_t Service_CAN_Start(void);


/* ==================== CAN 统计查询 ==================== */

// 获取 CAN 收发统计副本
ProjectError_t Service_CAN_GetStats(
    CanStats_t *out_stats
);


#endif /* SERVICE_CAN_H */