#ifndef SERVICE_MONITOR_H
#define SERVICE_MONITOR_H

#include "error_code.h"

// 启动时记录数据服务分配内存前的堆空间。
void Service_Monitor_LogMemoryInfo(void);

ProjectError_t Service_Monitor_Start(void);

#endif /* SERVICE_MONITOR_H */
