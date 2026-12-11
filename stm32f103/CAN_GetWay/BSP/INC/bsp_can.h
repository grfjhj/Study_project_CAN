#ifndef BSP_CAN_H
#define BSP_CAN_H

#include <stdint.h>

#include "can_frame.h"
#include "error_code.h"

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

/* 可由接收方实现。此函数在中断上下文执行。 */
void BSP_CAN_OnRxPendingFromISR(void);

#endif