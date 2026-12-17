#ifndef BSP_TOUCH_H
#define BSP_TOUCH_H

#include <stdint.h>

#include "error_code.h"

//初始化触摸屏软件 SPI 引脚
ProjectError_t BSP_Touch_Init(void);

//发送控制命令并读取一次 ADC 转换结果
ProjectError_t BSP_Touch_ReadADC(
    uint8_t command,
    uint16_t *out_value
);

#endif /* BSP_TOUCH_H */