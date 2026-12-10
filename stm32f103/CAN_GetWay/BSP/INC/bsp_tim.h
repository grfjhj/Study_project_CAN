#ifndef BSP_TIM_H
#define BSP_TIM_H

#include <stdint.h>

#include "error_code.h"

/* 启停采样定时器，period_us 是采样周期。 */
ProjectError_t BSP_TIM_Start(uint32_t period_us);
ProjectError_t BSP_TIM_Stop(void);

#endif