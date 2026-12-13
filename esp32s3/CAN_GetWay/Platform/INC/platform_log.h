#ifndef PLATFORM_LOG_H
#define PLATFORM_LOG_H
#include <stdint.h>

uint64_t Platform_GetUptimeMs(void);
void Platform_LogInfo(const char *tag, const char *message);
void Platform_LogCurrentTaskInfo(void);
#endif /* PLATFORM_LOG_H */
