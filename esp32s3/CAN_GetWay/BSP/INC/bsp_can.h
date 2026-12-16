#ifndef BSP_CAN_H
#define BSP_CAN_H

#include <stdint.h>

#include "can_frame.h"
#include "error_code.h"

//CAN 控制器运行状态
typedef enum
{
    BSP_CAN_STATE_STOPPED = 0,  // 已停止
    BSP_CAN_STATE_RUNNING,      // 正常运行
    BSP_CAN_STATE_BUS_OFF,      // 总线关闭
    BSP_CAN_STATE_RECOVERING    // 正在恢复
} BspCanState_t;

//CAN 控制器错误计数及异常统计信息
typedef struct
{
    /* 当前错误计数器 */
    uint32_t tx_error_counter;     // 发送错误计数器 TEC
    uint32_t rx_error_counter;     // 接收错误计数器 REC

    /* 累计异常统计 */
    uint32_t tx_failed_count;      // 发送失败次数
    uint32_t rx_missed_count;      // 接收报文丢失次数
    uint32_t rx_overrun_count;     // 接收 FIFO 溢出次数
    uint32_t bus_error_count;      // 总线错误次数
} BspCanErrorInfo_t;

//安装并初始化驱动，完成后处于停止状态
ProjectError_t BSP_CAN_Init(void);
//启动 CAN 控制器
ProjectError_t BSP_CAN_Start(void);
//停止控制器，保留驱动资源
ProjectError_t BSP_CAN_Stop(void);
//	提交发送请求、超时单位、非阻塞行为
ProjectError_t BSP_CAN_Send(const CanFrame_t *frame,
                            uint32_t timeout_ms);
//接收一帧报文、超时单位、非阻塞行为
ProjectError_t BSP_CAN_Receive(CanFrame_t *out_frame,
                               uint32_t timeout_ms);
//输出当前控制器状态                               
ProjectError_t BSP_CAN_GetState(BspCanState_t *out_state);  
//输出当前错误计数及累计异常信息
ProjectError_t BSP_CAN_GetError(BspCanErrorInfo_t *out_error);
// 发起 Bus-Off 恢复，完成后控制器进入 STOPPED
ProjectError_t BSP_CAN_InitiateRecovery(void);


#endif

