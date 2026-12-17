#ifndef SERVICE_MONITOR_H
#define SERVICE_MONITOR_H

#include "error_code.h"

// 启动时记录数据服务分配内存前的堆空间。
void Service_Monitor_LogMemoryInfo(void);

// 周期输出内部 RAM 和 PSRAM 的运行期间堆内存统计
void Service_Monitor_LogHeapStats(void);

ProjectError_t Service_Monitor_Start(void);

#endif /* SERVICE_MONITOR_H */
