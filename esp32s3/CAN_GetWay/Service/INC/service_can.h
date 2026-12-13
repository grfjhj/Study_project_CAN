#ifndef SERVICE_CAN_H
#define SERVICE_CAN_H

#include "error_code.h"

/* 初始化 CAN 控制器并启动收发任务，成功时返回 PROJECT_OK。 */
ProjectError_t Service_CAN_Start(void);

#endif /* SERVICE_CAN_H */
