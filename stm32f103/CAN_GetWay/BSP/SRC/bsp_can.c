#include "bsp_can.h"

#include "can_id.h"
#include "main.h"
#include "FreeRTOS.h"
#include "task.h"

extern CAN_HandleTypeDef hcan;

static volatile uint32_t tx_complete_count;
static volatile uint32_t last_irq_error;

static const uint32_t can_notifications =
    CAN_IT_TX_MAILBOX_EMPTY     |
    CAN_IT_RX_FIFO0_MSG_PENDING |
    CAN_IT_RX_FIFO0_OVERRUN     |
    CAN_IT_ERROR_WARNING        |
    CAN_IT_ERROR_PASSIVE        |
    CAN_IT_BUSOFF               |
    CAN_IT_LAST_ERROR_CODE      |
    CAN_IT_ERROR;

static uint16_t filter_std_data_id(CanId_t id)
{
    return (uint16_t)(id << 5U);
}