#ifndef BSP_CAN_H
#define BSP_CAN_H

#include <stdint.h>
#include <stdbool.h>

#include "can_frame.h"
#include "error_code.h"

/* ==================== CAN 控制器状态及恢复统计 ==================== */

typedef struct
{
    // 发送错误计数器可读低8位
    uint8_t tec;

    // 接收错误计数器
    uint8_t rec;

    // 错误警告状态
    bool error_warning;

    // 错误被动状态
    bool error_passive;

    // 当前是否处于 Bus-Off
    bool bus_off;

    // 累计观察到的 Bus-Off 次数
    uint32_t bus_off_count;

    // 累计确认恢复次数
    uint32_t recovery_count;

} BspCanControllerStats_t;

ProjectError_t BSP_CAN_Init(void);
ProjectError_t BSP_CAN_Start(void);
ProjectError_t BSP_CAN_Stop(void);

/* timeout_ms 为 0 时立即返回。非零等待用于调度器启动后的任务上下文。 */
ProjectError_t BSP_CAN_Send(const CanFrame_t *frame, uint32_t timeout_ms);
ProjectError_t BSP_CAN_Receive(CanFrame_t *out_frame, uint32_t timeout_ms);

uint32_t BSP_CAN_GetFreeMailboxCount(void);
uint32_t BSP_CAN_GetTxCompleteCount(void);
uint32_t BSP_CAN_GetState(void);       /* HAL_CAN_StateTypeDef 的数值 */
uint32_t BSP_CAN_GetError(void);       /* HAL_CAN_ERROR_* 位掩码 */
uint32_t BSP_CAN_GetLastIrqError(void);

// 获取当前 CAN 控制器状态及恢复统计，仅限任务上下文
ProjectError_t BSP_CAN_GetControllerStats(
    BspCanControllerStats_t *out_stats
);

/* 可由接收方实现。此函数在中断上下文执行。 */
void BSP_CAN_OnRxPendingFromISR(void);

#endif