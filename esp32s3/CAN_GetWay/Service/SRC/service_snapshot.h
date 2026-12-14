#ifndef SERVICE_SNAPSHOT_H
#define SERVICE_SNAPSHOT_H

#include "service_data.h"

// 数据服务内部接口。消费者通过 Service_Data_GetSnapshot 获取副本。
ProjectError_t Service_Snapshot_Init(void);
ProjectError_t Service_Snapshot_Update(const DataSampleRecord_t *record);

// 仅在 DataTask 创建失败、消费者尚未启动时调用。
void Service_Snapshot_Deinit(void);

#endif
