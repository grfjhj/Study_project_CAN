#include "platform_log.h"

#include <inttypes.h>
#include <stdio.h>

#include "main.h"

extern UART_HandleTypeDef huart1;

uint64_t Platform_GetUptimeMs(void)
{
    return (uint64_t)HAL_GetTick();
}


void Platform_LogInfo(const char *tag, const char *message)
{
    char line[128];
    int length = snprintf(line, sizeof(line), "[%" PRIu32 " ms] %s: %s\r\n",
                      (uint32_t)Platform_GetUptimeMs(), tag, message);

    if (length <= 0 || (size_t)length >= sizeof(line)) {
        return;
    }

    HAL_UART_Transmit(&huart1, (uint8_t *)line, (uint16_t)length, 100U);
}