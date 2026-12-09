#ifndef CAN_FRAME_H
#define CAN_FRAME_H

#include <stdint.h>

#include "project_types.h"

#define CAN_FRAME_MAX_DATA_LEN 8U   //固定预留经典 CAN 的最大载荷空间

typedef struct {
    CanId_t id;
    uint8_t len;
    uint8_t data[CAN_FRAME_MAX_DATA_LEN];
} CanFrame_t;

#endif /* CAN_FRAME_H */