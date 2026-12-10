#ifndef BSP_CAN_H
#define BSP_CAN_H

#include <stdint.h>

#include "can_frame.h"
#include "error_code.h"

/* timeout_ms 为 0 时立即返回。 */
ProjectError_t BSP_CAN_Send(const CanFrame_t *frame, uint32_t timeout_ms);
ProjectError_t BSP_CAN_Receive(CanFrame_t *out_frame, uint32_t timeout_ms);

#endif