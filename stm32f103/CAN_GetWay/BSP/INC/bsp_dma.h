#ifndef BSP_DMA_H
#define BSP_DMA_H

#include <stddef.h>
#include <stdint.h>

#include "error_code.h"

/* 采样 DMA 向 buffer 写入数据，sample_count 以样本为单位。 */
ProjectError_t BSP_DMA_Start(uint16_t *buffer, size_t sample_count);
ProjectError_t BSP_DMA_Stop(void);

#endif